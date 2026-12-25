#if defined(_WIN32)

// 先 winsock2 再其它，避免 windows.h 抢先定义 winsock 符号
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include <base/types.h>
#include <base/time.h>
#include <game/client/music_cdp.h>

namespace
{
	constexpr int CDP_PORT = 9222;
	constexpr long long POLL_MS = 100;
	constexpr long long RETRY_MS = 3000;
	constexpr int SOCK_TIMEOUT_MS = 1200;

	// 主线程 → 后台线程的命令队列：只保留最后一条，点按钮够用了
	std::mutex g_CmdMutex;
	std::string g_CmdJs;
	bool g_CmdPending = false;

	// 速率学习用的样本点
	struct PosSample
	{
		long long m_PosMs;
		long long m_TickMs;
	};

	long long NowMs()
	{
		return (long long)(time_get() * 1000.0 / (double)time_freq());
	}

	// ---------- 极简字符串工具（不依赖 ddnet 的 base/str，独立测试也好编译）----------
	int StrLength(const char *p)
	{
		int Len = 0;
		while(p[Len])
			Len++;
		return Len;
	}

	void StrCopy(char *pDst, const char *pSrc, int Size)
	{
		int i = 0;
		while(pSrc[i] && i < Size - 1)
		{
			pDst[i] = pSrc[i];
			i++;
		}
		pDst[i] = 0;
	}

	const char *StrFind(const char *pHaystack, const char *pNeedle)
	{
		if(!pNeedle[0])
			return pHaystack;
		for(const char *p = pHaystack; *p; p++)
		{
			const char *a = p;
			const char *b = pNeedle;
			while(*a && *b && *a == *b)
			{
				a++;
				b++;
			}
			if(!*b)
				return p;
		}
		return nullptr;
	}

	bool StrCompNum(const char *a, const char *b, int Num)
	{
		for(int i = 0; i < Num; i++)
		{
			if(a[i] != b[i])
				return false;
			if(!a[i])
				return true;
		}
		return true;
	}

	// ---------- SHA1（WebSocket 握手要用）----------
	struct SSha1Ctx
	{
		unsigned int m_State[5];
		unsigned long long m_Count;
		unsigned char m_aBuf[64];
	};

	void Sha1Init(SSha1Ctx *pCtx)
	{
		pCtx->m_State[0] = 0x67452301;
		pCtx->m_State[1] = 0xEFCDAB89;
		pCtx->m_State[2] = 0x98BADCFE;
		pCtx->m_State[3] = 0x10325476;
		pCtx->m_State[4] = 0xC3D2E1F0;
		pCtx->m_Count = 0;
	}

	static unsigned int Rol(unsigned int V, int N) { return (V << N) | (V >> (32 - N)); }

	void Sha1Block(unsigned int *pState, const unsigned char *pChunk)
	{
		unsigned int W[80];
		for(int i = 0; i < 16; i++)
			W[i] = ((unsigned int)pChunk[i * 4] << 24) | ((unsigned int)pChunk[i * 4 + 1] << 16) |
			       ((unsigned int)pChunk[i * 4 + 2] << 8) | (unsigned int)pChunk[i * 4 + 3];
		for(int i = 16; i < 80; i++)
			W[i] = Rol(W[i - 3] ^ W[i - 8] ^ W[i - 14] ^ W[i - 16], 1);

		unsigned int a = pState[0], b = pState[1], c = pState[2], d = pState[3], e = pState[4];
		for(int i = 0; i < 80; i++)
		{
			unsigned int F, K;
			if(i < 20)
			{
				F = (b & c) | ((~b) & d);
				K = 0x5A827999;
			}
			else if(i < 40)
			{
				F = b ^ c ^ d;
				K = 0x6ED9EBA1;
			}
			else if(i < 60)
			{
				F = (b & c) | (b & d) | (c & d);
				K = 0x8F1BBCDC;
			}
			else
			{
				F = b ^ c ^ d;
				K = 0xCA62C1D6;
			}
			unsigned int T = Rol(a, 5) + F + e + K + W[i];
			e = d;
			d = c;
			c = Rol(b, 30);
			b = a;
			a = T;
		}
		pState[0] += a;
		pState[1] += b;
		pState[2] += c;
		pState[3] += d;
		pState[4] += e;
	}

	void Sha1(const unsigned char *pData, int Len, unsigned char *pOut)
	{
		SSha1Ctx Ctx;
		Sha1Init(&Ctx);
		const unsigned char *p = pData;
		int Left = Len;
		while(Left >= 64)
		{
			Sha1Block(Ctx.m_State, p);
			p += 64;
			Left -= 64;
		}
		unsigned char aTail[64] = {0};
		for(int i = 0; i < Left; i++)
			aTail[i] = p[i];
		aTail[Left] = 0x80;
		if(Left >= 56)
		{
			Sha1Block(Ctx.m_State, aTail);
			for(int i = 0; i < 64; i++)
				aTail[i] = 0;
		}
		// 长度按 64 位大端写（这里只处理短消息，长度不超过 2^32 位）
		unsigned long long Bits = (unsigned long long)Len * 8ULL;
		for(int i = 0; i < 8; i++)
			aTail[63 - i] = (unsigned char)((Bits >> (i * 8)) & 0xff);
		Sha1Block(Ctx.m_State, aTail);

		for(int i = 0; i < 5; i++)
		{
			pOut[i * 4 + 0] = (unsigned char)((Ctx.m_State[i] >> 24) & 0xff);
			pOut[i * 4 + 1] = (unsigned char)((Ctx.m_State[i] >> 16) & 0xff);
			pOut[i * 4 + 2] = (unsigned char)((Ctx.m_State[i] >> 8) & 0xff);
			pOut[i * 4 + 3] = (unsigned char)(Ctx.m_State[i] & 0xff);
		}
	}

	void Base64(const unsigned char *pIn, int Len, char *pOut)
	{
		static const char s_aAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		int Out = 0;
		for(int i = 0; i < Len; i += 3)
		{
			unsigned int V = (unsigned int)pIn[i] << 16;
			if(i + 1 < Len)
				V |= (unsigned int)pIn[i + 1] << 8;
			if(i + 2 < Len)
				V |= (unsigned int)pIn[i + 2];
			pOut[Out++] = s_aAlphabet[(V >> 18) & 0x3f];
			pOut[Out++] = s_aAlphabet[(V >> 12) & 0x3f];
			pOut[Out++] = i + 1 < Len ? s_aAlphabet[(V >> 6) & 0x3f] : '=';
			pOut[Out++] = i + 2 < Len ? s_aAlphabet[V & 0x3f] : '=';
		}
		pOut[Out] = 0;
	}

	// ---------- 原始 socket 小工具 ----------
	SOCKET ConnectLocal(int Port)
	{
		SOCKET S = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if(S == INVALID_SOCKET)
			return INVALID_SOCKET;
		DWORD Timeout = SOCK_TIMEOUT_MS;
		setsockopt(S, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
		setsockopt(S, SOL_SOCKET, SO_SNDTIMEO, (const char *)&Timeout, sizeof(Timeout));

		sockaddr_in Addr{};
		Addr.sin_family = AF_INET;
		Addr.sin_port = htons((unsigned short)Port);
		Addr.sin_addr.s_addr = inet_addr("127.0.0.1");
		if(connect(S, (sockaddr *)&Addr, sizeof(Addr)) != 0)
		{
			closesocket(S);
			return INVALID_SOCKET;
		}
		return S;
	}

	bool SendAll(SOCKET S, const void *pData, int Len)
	{
		const char *p = (const char *)pData;
		while(Len > 0)
		{
			int Sent = (int)send(S, p, Len, 0);
			if(Sent <= 0)
				return false;
			p += Sent;
			Len -= Sent;
		}
		return true;
	}

	// HTTP GET 拿一段响应（不用分块解析，直接把能读到的都读进缓冲）
	bool HttpGet(int Port, const char *pPath, char *pOut, int OutSize, int *pBodyOffset)
	{
		SOCKET S = ConnectLocal(Port);
		if(S == INVALID_SOCKET)
			return false;
		char aReq[256];
		snprintf(aReq, sizeof(aReq), "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nConnection: close\r\n\r\n", pPath, Port);
		bool Ok = SendAll(S, aReq, StrLength(aReq));
		int Total = 0;
		if(Ok)
		{
			while(Total < OutSize - 1)
			{
				int Got = (int)recv(S, pOut + Total, OutSize - 1 - Total, 0);
				if(Got <= 0)
					break;
				Total += Got;
			}
		}
		pOut[Total] = 0;
		closesocket(S);

		*pBodyOffset = 0;
		if(Total > 0)
		{
			const char *pBody = StrFind(pOut, "\r\n\r\n");
			if(pBody)
				*pBodyOffset = (int)(pBody - pOut) + 4;
		}
		return Ok && Total > 0;
	}

	// ---------- WebSocket 客户端（够用就行，只收文本帧）----------
	bool WsHandshake(SOCKET S, const char *pPath)
	{
		unsigned char aRaw[16];
		for(int i = 0; i < 16; i++)
			aRaw[i] = (unsigned char)(rand() & 0xff);
		char aKey[32];
		Base64(aRaw, 16, aKey);

		char aReq[512];
		snprintf(aReq, sizeof(aReq),
			"GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
			"Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
			pPath, CDP_PORT, aKey);
		if(!SendAll(S, aReq, StrLength(aReq)))
			return false;

		char aResp[1024];
		int Total = 0;
		while(Total < (int)sizeof(aResp) - 1)
		{
			// 一次只读 1 字节：Chrome 可能在握手响应之后紧接着把首帧数据一起送来，
			// 若这里把两者全读进 aResp，后面的 WebSocket 正文就会丢掉首帧、永远错位。
			int Got = (int)recv(S, aResp + Total, 1, 0);
			if(Got <= 0)
				return false;
			Total += Got;
			aResp[Total] = 0;
			if(StrFind(aResp, "\r\n\r\n"))
				return StrFind(aResp, "101") != nullptr;
		}
		return false;
	}

	bool WsSendText(SOCKET S, const char *pText)
	{
		int Len = StrLength(pText);
		unsigned char aHead[8];
		int HeadLen = 2;
		aHead[0] = 0x81; // FIN + text
		if(Len < 126)
			aHead[1] = (unsigned char)(0x80 | Len);
		else
		{
			aHead[1] = 0x80 | 126;
			aHead[2] = (unsigned char)(Len >> 8);
			aHead[3] = (unsigned char)(Len & 0xff);
			HeadLen = 4;
		}
		unsigned char aMask[4];
		for(int i = 0; i < 4; i++)
			aMask[i] = (unsigned char)(rand() & 0xff);
		for(int i = 0; i < 4; i++)
			aHead[HeadLen + i] = aMask[i];
		if(!SendAll(S, aHead, HeadLen + 4))
			return false;

		// 负载要掩码
		char *pMasked = (char *)malloc((size_t)Len + 1);
		for(int i = 0; i < Len; i++)
			pMasked[i] = (char)(pText[i] ^ aMask[i % 4]);
		bool Ok = SendAll(S, pMasked, Len);
		free(pMasked);
		return Ok;
	}

	bool RecvAll(SOCKET S, void *pOut, int Len)
	{
		int Total = 0;
		while(Total < Len)
		{
			const int Got = (int)recv(S, (char *)pOut + Total, Len - Total, 0);
			if(Got <= 0)
				return false;
			Total += Got;
		}
		return true;
	}

	// 回应服务端的 ping。浏览器的调试端口偶尔会 ping，而 CDP 的回复也可能被拆成多帧；
	// 旧实现只收第一帧、遇到控制帧就直接断开，于是只要碰上就永远退回 SMTC / 彩虹文字。
	bool WsSendControl(SOCKET S, int Op, const unsigned char *pData, int Len)
	{
		unsigned char aHead[6];
		aHead[0] = (unsigned char)(0x80 | Op);
		aHead[1] = (unsigned char)(0x80 | Len);
		for(int i = 0; i < 4; i++)
			aHead[2 + i] = (unsigned char)(rand() & 0xff);
		unsigned char aMasked[125];
		for(int i = 0; i < Len; i++)
			aMasked[i] = (unsigned char)(pData[i] ^ aHead[2 + (i % 4)]);
		return SendAll(S, (const char *)aHead, 6) && SendAll(S, (const char *)aMasked, Len);
	}

	bool WsRecvText(SOCKET S, char *pOut, int OutSize)
	{
		int Total = 0;
		bool Started = false;
		for(int Frames = 0; Frames < 256; Frames++)
		{
			unsigned char aHead[8];
			if(!RecvAll(S, aHead, 2))
				return false;
			const bool Fin = (aHead[0] & 0x80) != 0;
			const int Op = aHead[0] & 0x0f;
			const bool Masked = (aHead[1] & 0x80) != 0;
			unsigned long long Payload = aHead[1] & 0x7f;
			if(Payload == 126)
			{
				unsigned char aExt[2];
				if(!RecvAll(S, aExt, 2))
					return false;
				Payload = ((unsigned long long)aExt[0] << 8) | aExt[1];
			}
			else if(Payload == 127)
			{
				unsigned char aExt[8];
				if(!RecvAll(S, aExt, 8))
					return false;
				Payload = 0;
				for(int i = 0; i < 8; i++)
					Payload = (Payload << 8) | aExt[i];
			}
			unsigned char aMask[4] = {0, 0, 0, 0};
			if(Masked && !RecvAll(S, aMask, 4))
				return false;

			// 浏览器 → 客户端的帧通常不加掩码；控制帧（ping/pong/close）单独处理。
			if(Op == 8)
				return false;
			if(Op == 9 || Op == 10)
			{
				if(Payload > 125)
					return false;
				unsigned char aCtrl[125];
				if(Payload > 0 && !RecvAll(S, aCtrl, (int)Payload))
					return false;
				if(Masked)
				for(unsigned long long i = 0; i < Payload; i++)
					aCtrl[i] ^= aMask[i % 4];
				if(Op == 9 && !WsSendControl(S, 10, aCtrl, (int)Payload))
					return false;
				continue;
			}
			if(Op == 1)
			{
				if(Started)
					return false;
				Started = true;
			}
			else if(Op == 0)
			{
				if(!Started)
					return false;
			}
			else
				return false;

			if(Payload > (unsigned long long)(OutSize - 1 - Total))
				return false;
			if(Payload > 0 && !RecvAll(S, pOut + Total, (int)Payload))
				return false;
			if(Masked)
				for(unsigned long long i = 0; i < Payload; i++)
					pOut[Total + (int)i] ^= aMask[i % 4];
			Total += (int)Payload;
			if(Fin)
			{
				if(!Started)
					return false;
				pOut[Total] = 0;
				return true;
			}
		}
		return false;
	}

	// CDP 可能先推送调试事件（或者上一轮留下的响应），按 id 找到本次命令的结果再返回。
	bool WsRecvResponse(SOCKET S, const char *pId, char *pOut, int OutSize)
	{
		for(int Tries = 0; Tries < 16; Tries++)
		{
			if(!WsRecvText(S, pOut, OutSize))
				return false;
			const char *pIdPos = StrFind(pOut, "\"id\":");
			if(!pIdPos)
				continue;
			pIdPos += 5;
			const int IdLen = StrLength(pId);
			if(StrCompNum(pIdPos, pId, IdLen) && (pIdPos[IdLen] == ',' || pIdPos[IdLen] == '}'))
				return true;
		}
		return false;
	}

	// ---------- 全局状态 ----------
	struct SGlobal
	{
		std::mutex m_Mutex;
		SMusicCdpState m_Snap;
		char m_aDiag[128] = "cdp: 未启动";
	};

	SGlobal g_Global;
	std::thread g_Thread;
	std::atomic<bool> g_Running{false};

	void SetDiag(const char *pText)
	{
		std::lock_guard<std::mutex> Lock(g_Global.m_Mutex);
		StrCopy(g_Global.m_aDiag, pText, sizeof(g_Global.m_aDiag));
	}

	// 打开调试通道：拿页面列表 -> 取出 webSocketDebuggerUrl -> 握手
	SOCKET OpenChannel(char *pPathOut, int PathSize)
	{
		static char s_aBuf[16384];
		int BodyOffset = 0;
		if(!HttpGet(CDP_PORT, "/json/list", s_aBuf, sizeof(s_aBuf), &BodyOffset))
		{
			SetDiag("cdp: /json/list 连接失败");
			return INVALID_SOCKET;
		}

		const char *pKey = StrFind(s_aBuf, "webSocketDebuggerUrl");
		if(!pKey)
		{
			SetDiag("cdp: 响应里没有 webSocketDebuggerUrl");
			return INVALID_SOCKET;
		}
		const char *pStart = StrFind(pKey, "ws://");
		if(!pStart)
			return INVALID_SOCKET;
		const char *pSlash = StrFind(pStart, "/devtools/");
		if(!pSlash)
		{
			SetDiag("cdp: URL 里没有 /devtools/");
			return INVALID_SOCKET;
		}
		const char *pEnd = pSlash;
		while(*pEnd && *pEnd != '"' && *pEnd != '\\')
			pEnd++;
		const int PathLen = (int)(pEnd - pSlash);
		if(PathLen <= 0 || PathLen >= PathSize)
			return INVALID_SOCKET;
		StrCopy(pPathOut, pSlash, PathLen + 1);

		SOCKET S = ConnectLocal(CDP_PORT);
		if(S == INVALID_SOCKET)
			return INVALID_SOCKET;
		if(!WsHandshake(S, pPathOut))
		{
			SetDiag("cdp: WebSocket 握手失败");
			closesocket(S);
			return INVALID_SOCKET;
		}
		return S;
	}

	// 把 CDP 返回的 JSON 字符串反转义成 UTF-8：\u4e2d 这样的序列要真正变成汉字，
	// 否则灵动岛上就会显示成 "\u5236\u4f5c\u4eba" 这种原始转义串。
	void JsonUnescape(const char *pIn, char *pOut, int OutSize)
	{
		int o = 0;
		for(const char *p = pIn; *p && o < OutSize - 1;)
		{
			if(*p != '\\' || !p[1])
			{
				pOut[o++] = *p++;
				continue;
			}
			p++; // 跳过反斜杠
			if(*p == 'u')
			{
				auto Hex4 = [](const char *p4, unsigned int *pOut) {
					unsigned int Code = 0;
					for(int k = 0; k < 4; k++)
					{
						const char C = p4[k];
						unsigned int V;
						if(C >= '0' && C <= '9')
							V = (unsigned int)(C - '0');
						else if(C >= 'a' && C <= 'f')
							V = (unsigned int)(C - 'a' + 10);
						else if(C >= 'A' && C <= 'F')
							V = (unsigned int)(C - 'A' + 10);
						else
							return false;
						Code = Code * 16 + V;
					}
					*pOut = Code;
					return true;
				};

				unsigned int Code = 0;
				if(Hex4(p + 1, &Code))
				{
					p += 5;
					// UTF-16 代理对（emoji 之类）合成为一个码点
					if(Code >= 0xD800 && Code <= 0xDBFF && p[0] == '\\' && p[1] == 'u')
					{
						unsigned int Low = 0;
						if(Hex4(p + 2, &Low) && Low >= 0xDC00 && Low <= 0xDFFF)
						{
							Code = 0x10000u + ((Code - 0xD800u) << 10) + (Low - 0xDC00u);
							p += 6;
						}
					}

					if(Code < 0x80)
						pOut[o++] = (char)Code;
					else if(Code < 0x800)
					{
						pOut[o++] = (char)(0xC0 | (Code >> 6));
						pOut[o++] = (char)(0x80 | (Code & 0x3F));
					}
					else if(Code < 0x10000)
					{
						pOut[o++] = (char)(0xE0 | (Code >> 12));
						pOut[o++] = (char)(0x80 | ((Code >> 6) & 0x3F));
						pOut[o++] = (char)(0x80 | (Code & 0x3F));
					}
					else
					{
						pOut[o++] = (char)(0xF0 | (Code >> 18));
						pOut[o++] = (char)(0x80 | ((Code >> 12) & 0x3F));
						pOut[o++] = (char)(0x80 | ((Code >> 6) & 0x3F));
						pOut[o++] = (char)(0x80 | (Code & 0x3F));
					}
					continue;
				}
			}
			// \n \t \" \\ 之类的一级转义
			switch(*p)
			{
			case 'n': pOut[o++] = '\n'; break;
			case 't': pOut[o++] = '\t'; break;
			case 'r': pOut[o++] = '\r'; break;
			default: pOut[o++] = *p; break;
			}
			if(*p)
				p++;
		}
		pOut[o] = 0;
	}

	// 发一句 JS 并吃掉它的响应，保证后面的 ReadPosition 读到的仍是自己那条回复
	bool RunCommand(SOCKET S, const char *pJs)
	{
		char aMsg[2048];
		snprintf(aMsg, sizeof(aMsg),
			"{\"id\":2,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"%s\",\"returnByValue\":true}}",
			pJs);
		if(!WsSendText(S, aMsg))
			return false;
		static char s_aResp[2048];
		return WsRecvResponse(S, "2", s_aResp, sizeof(s_aResp));
	}

	// 读进度滑条 + 歌词当前句：value=当前秒数，max=总秒数；
	// 再顺手取 ul.lyric 里带 current 的那一行 —— 那是网易云自己高亮的一句，
	// 和音频严格对齐，比我们自己按 LRC 时间轴去算是准的。
	bool ReadPosition(SOCKET S, long long *pPosMs, long long *pDurMs, char *pCurLine, int CurSize, char *pNextLine, int NextSize, char *pCoverUrl, int CoverSize, char *pSongId, int SongSize)
	{
		static const char s_aExpr[] =
			// 第 5 段是播放器当前显示的那张封面（网易云自己已经加载好的图），
			// 直接从 DOM 里取，比拿歌名去搜索接口碰运气稳得多。
			"(()=>{const s=document.querySelector('input[type=range]');"
			"const ul=document.querySelector('ul.lyric');const lis=ul?ul.children:[];"
			"let c='',n='';for(let i=0;i<lis.length;i++){"
			// textContent 会把双语行的原文+译文直接拼成一串；innerText 有换行，只取第一行=原文。
			// 注意：这段 JS 会直接放进 JSON 的 expression 字段，JS 的 \n 转义在这里必须写成 C++ 的 \\\\n。
			"if((' '+lis[i].className+' ').indexOf(' current ')>=0){c=(lis[i].innerText||lis[i].textContent||'').trim().split('\\\\n')[0];"
			"if(i+1<lis.length)n=(lis[i+1].innerText||lis[i+1].textContent||'').trim().split('\\\\n')[0];break}}"
			"const clean=t=>(t||'').split('|').join('/').trim().slice(0,120);"
			// 取「面积最大的那张 126.net 图」当封面：新版客户端把播放条换成了
			// CSS Modules 的哈希 class，老的 .m-playbar 已经不存在；而页面上还有
			// 表情包、头像、推荐位等一堆 126.net 小图，取第一个必然抓错。
			// 当前封面（Cover_xxx 容器里那张）是页面上最大的 126.net 图。
			// 另外这些图的 src 是 orpheus://cache/?http://... 的 CEF 缓存键，
			// 直接拿去下载会失败，必须把前缀剥掉只留真实 CDN 地址。
			"let cu='',ba=0;const im=document.images;"
			"for(let i=0;i<im.length;i++){let v=im[i].currentSrc||im[i].src||'';"
			"if(v.indexOf('126.net')<0&&v.indexOf('qqmusic')<0&&v.indexOf('y.qq.com')<0)continue;"
			"const hi=v.indexOf('http');if(v.indexOf('orpheus://')===0&&hi>0)v=v.slice(hi);"
			"if(v.indexOf('http')!==0)continue;"
			// 客户端默认只放行 HTTPS（http_allow_insecure=0），http 会直接被拒，这里先升级
			"if(v.indexOf('http://')===0)v='https://'+v.slice(7);"
			// 原始地址带 thumbnail/type=webp，下回来是 WebP，WIC 不一定解得开；
			// 只留路径再要一张 100x100 的 JPG，体积和解码都更稳。
			"const qi=v.indexOf('?');if(qi>0)v=v.slice(0,qi);"
			"if(v.indexOf('126.net')>=0)v+='?param=100y100';"
			"const ar=im[i].width*im[i].height;if(ar>ba){ba=ar;cu=v.slice(0,300)}}"
			// 第 6 段：当前歌曲的网易云 id。播放器链接里带 song?id=xxx，
			// 用 id 去 song/detail 拿封面比拿歌名去搜准得多，也不依赖 CEF 缓存键。
			// 必须先找底部播放条里的链接：整页第一个 song?id= 往往是播放列表里的某一首，
			// 拿它当「当前歌曲」就会一首歌封面用到天荒地老。
			"let sid='';const sels=['.m-playbar a[href*=song]','#g_player a[href*=song]','.m-playbar a[href]','#g_player a[href]'];"
			"for(let q=0;q<sels.length&&!sid;q++){const a=document.querySelector(sels[q]);if(!a)continue;"
			"const h=a.getAttribute('href')||'';const k=h.indexOf('id=');"
			"if(k>=0){const t=h.slice(k+3).split('&')[0];if(t&&t.length<20){const d=t.replace(/[0-9]/g,'');if(d.length===0)sid=t}}}"
			"if(!sid){const loc=location.href+' '+(location.hash||'');const k=loc.indexOf('id=');"
			"if(k>=0){const t=loc.slice(k+3).split('&')[0].split(' ')[0];if(t&&t.length<20&&t.replace(/[0-9]/g,'').length===0)sid=t}}"
			"if(!sid){const as=document.querySelectorAll('a[href]');"
			"for(let i=0;i<as.length;i++){const h=as[i].getAttribute('href')||'';const k=h.indexOf('song?id=');"
			"if(k>=0){const t=h.slice(k+8).split('&')[0];if(t&&t.length<20&&t.replace(/[0-9]/g,'').length===0){sid=t;break}}}}"
			"return (s?s.value:'NONE')+'|'+(s?s.max:'0')+'|'+clean(c)+'|'+clean(n)+'|'+cu+'|'+sid})()";
		char aMsg[256 + (int)sizeof(s_aExpr) * 2];
		snprintf(aMsg, sizeof(aMsg),
			"{\"id\":1,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"%s\",\"returnByValue\":true}}",
			s_aExpr);
		if(!WsSendText(S, aMsg))
			return false;

		static char s_aResp[8192];
		if(!WsRecvResponse(S, "1", s_aResp, sizeof(s_aResp)))
			return false;

		const char *pValue = StrFind(s_aResp, "\"value\":\"");
		if(!pValue)
			return false;
		pValue += StrLength("\"value\":\"");
		if(StrCompNum(pValue, "NONE", 4))
			return false;

		char aRaw[1024];
		int i = 0;
		while(pValue[i] && i < (int)sizeof(aRaw) - 1)
		{
			if(pValue[i] == '\\' && pValue[i + 1])
			{
				// 保留转义序列原样，交给下面的 JsonUnescape 统一解码
				aRaw[i] = pValue[i];
				aRaw[i + 1] = pValue[i + 1];
				i += 2;
				continue;
			}
			if(pValue[i] == '"')
				break;
			aRaw[i] = pValue[i];
			i++;
		}
		aRaw[i] = 0;

		// CDP 返回的字符串是 JSON 编码，中文都是 \u5236 这种转义，必须解码成 UTF-8
		char aValue[1024];
		JsonUnescape(aRaw, aValue, sizeof(aValue));

		if(StrCompNum(aValue, "NONE", 4))
			return false;

		const char *pBar = StrFind(aValue, "|");
		if(!pBar)
			return false;
		// atof 遇到 '|' 就会停下，正好拿到秒数；总时长取 '|' 之后那段
		const double Sec = atof(aValue);
		const double Dur = atof(pBar + 1);
		if(Sec < 0 || Dur <= 0)
			return false;
		*pPosMs = (long long)(Sec * 1000.0);
		*pDurMs = (long long)(Dur * 1000.0);

		// 第 3、4 段是歌词当前句和下一句（没有歌词就留空）
		if(pCurLine && CurSize > 0)
			pCurLine[0] = 0;
		if(pNextLine && NextSize > 0)
			pNextLine[0] = 0;
		if(pCoverUrl && CoverSize > 0)
			pCoverUrl[0] = 0;
		if(pSongId && SongSize > 0)
			pSongId[0] = 0;
		const char *pCur = StrFind(pBar + 1, "|");
		if(pCur)
		{
			pCur++;
			const char *pNext = StrFind(pCur, "|");
			const int CurLen = pNext ? (int)(pNext - pCur) : StrLength(pCur);
			if(pCurLine && CurSize > 1 && CurLen < CurSize)
			{
				for(int k = 0; k < CurLen; k++)
					pCurLine[k] = pCur[k];
				pCurLine[CurLen] = 0;
			}
			if(pNext && pNextLine && NextSize > 1)
			{
				const char *pNext2 = pNext + 1;
				const int NextLen = StrLength(pNext2);
				if(NextLen < NextSize)
				{
					for(int k = 0; k < NextLen; k++)
						pNextLine[k] = pNext2[k];
					pNextLine[NextLen] = 0;
				}
			}
			// 第 5 段：封面地址（可能拿不到），第 6 段：歌曲 id
			if(pNext)
			{
				const char *pCover = StrFind(pNext + 1, "|");
				if(pCover && pCoverUrl && CoverSize > 1)
				{
					const char *pCoverStart = pCover + 1;
					const char *pCoverEnd = StrFind(pCoverStart, "|");
					const int CoverLen = pCoverEnd ? (int)(pCoverEnd - pCoverStart) : StrLength(pCoverStart);
					if(CoverLen > 0 && CoverLen < CoverSize)
					{
						for(int k = 0; k < CoverLen; k++)
							pCoverUrl[k] = pCoverStart[k];
						pCoverUrl[CoverLen] = 0;
					}
					if(pCoverEnd && pSongId && SongSize > 1)
					{
						const char *pSid = pCoverEnd + 1;
						const int SidLen = StrLength(pSid);
						if(SidLen > 0 && SidLen < SongSize)
						{
							for(int k = 0; k < SidLen; k++)
								pSongId[k] = pSid[k];
							pSongId[SidLen] = 0;
						}
					}
				}
			}
		}
		// 兜底：任何一段里残留的 '|' 都截掉，封面地址再长也绝不会漏进歌词里显示出来
		for(int k = 0; pCurLine[k] && k + 1 < CurSize; k++)
		{
			if(pCurLine[k] == '|')
			{
				pCurLine[k] = 0;
				break;
			}
		}
		for(int k = 0; pNextLine && pNextLine[k] && k + 1 < NextSize; k++)
		{
			if(pNextLine[k] == '|')
			{
				pNextLine[k] = 0;
				break;
			}
		}
		return true;
	}

	void WorkerLoop()
	{
		WSADATA WsaData;
		WSAStartup(MAKEWORD(2, 2), &WsaData);

		SOCKET S = INVALID_SOCKET;
		char aPath[256] = "";
		long long LastPos = -1;
		long long LastRetry = 0;

		// 网易云播放条上的数值大约每秒才刷新一次，读到它的时候，它可能已经「旧」了半秒。
		// 所以时间锚点不能取「读到的时刻」，而取「首次发现它变化的时刻」：
		// 这样外推出去的误差只取决于我们的轮询间隔（200ms），而不是界面的刷新间隔。
		// 网易云这个时间轴还有个系统性的比例偏差：它的数值不是跟着音频走，
		// 而是「每秒加一」的近似计时，实测 22 秒里只走了 21.8 秒（约 1.5%），
					// 一首四分钟的歌能累积到四秒多的差距。这里实时量出它的速率并换算回真实时间。
		long long PrevRawPos = -1;
		long long ChangeTickNs = 0;
		long long ChangeTickMs = 0;

		// 速率学习用的样本（位置, 时刻），只收「数值发生变化」的点
		PosSample Samples[64];
		int SampleCount = 0;
		double RateScale = 1.0;
		bool RateTrusted = false;

		while(g_Running)
		{
			const long long Now = NowMs();
			if(S == INVALID_SOCKET)
			{
				if(Now - LastRetry >= RETRY_MS)
				{
					LastRetry = Now;
					S = OpenChannel(aPath, sizeof(aPath));
					// 失败原因由 OpenChannel 自己写进 diag，这里不要覆盖
					if(S != INVALID_SOCKET)
						SetDiag("cdp: 已连接");
				}
			}

			if(S != INVALID_SOCKET)
			{
				// 先处理待发的控制命令（上一首/下一首/播放暂停）
				{
					bool HasCmd = false;
					std::string CmdJs;
					{
						std::lock_guard<std::mutex> CmdLock(g_CmdMutex);
						if(g_CmdPending)
						{
							HasCmd = true;
							CmdJs = g_CmdJs;
							g_CmdPending = false;
						}
					}
					if(HasCmd && !RunCommand(S, CmdJs.c_str()))
					{
						// 命令没收到回复，流可能已经错位/断开；下一轮重连。
						closesocket(S);
						S = INVALID_SOCKET;
						LastPos = -1;
						std::lock_guard<std::mutex> Lock(g_Global.m_Mutex);
						g_Global.m_Snap.m_Valid = false;
						StrCopy(g_Global.m_aDiag, "cdp: 命令无响应", sizeof(g_Global.m_aDiag));
					}
				}

				long long PosMs = 0, DurMs = 0;
				char aCurLine[256] = "";
				char aNextLine[256] = "";
				char aCoverUrl[512] = "";
				char aSongId[32] = "";
				if(ReadPosition(S, &PosMs, &DurMs, aCurLine, sizeof(aCurLine), aNextLine, sizeof(aNextLine), aCoverUrl, sizeof(aCoverUrl), aSongId, sizeof(aSongId)))
				{
					const long long ReadTick = NowMs();
					// 发布给主线程的时间戳必须用 time_get() 的纳秒单位，主线程据此外推
					const long long ReadTickNs = (long long)time_get();

					// 数值变了（或第一次读到）就重新锚定时间点
					if(PosMs != PrevRawPos || ChangeTickMs == 0)
					{
						// 顺手收一个样本，用来量「这个时间轴走得有多快」
						if(SampleCount > 0)
						{
							const long long PrevPosMs = Samples[SampleCount - 1].m_PosMs;
							const long long PrevTk = Samples[SampleCount - 1].m_TickMs;
							// 拖动进度条/换歌会让位置跳很大，这批样本作废（速率本身还留着）
							if(ReadTick - PrevTk > 500 && (PosMs - PrevPosMs < -3000 || PosMs - PrevPosMs > (ReadTick - PrevTk) + 3000))
								SampleCount = 0;
						}
						if(SampleCount == 64)
						{
							for(int i = 1; i < 64; i++)
								Samples[i - 1] = Samples[i];
							SampleCount = 63;
						}
						Samples[SampleCount].m_PosMs = PosMs;
						Samples[SampleCount].m_TickMs = ReadTick;
						SampleCount++;

						// 攒够 60 秒才敢信：速率 = 数值走了多少 / 墙上时间走了多少
						// （滑条刻度是总时长的 1/1000，短窗口的量化噪声很大，别急着下结论）
						if(SampleCount >= 6 && Samples[SampleCount - 1].m_TickMs - Samples[0].m_TickMs >= 60000)
						{
							const double Span = (double)(Samples[SampleCount - 1].m_TickMs - Samples[0].m_TickMs);
							const double Delta = (double)(Samples[SampleCount - 1].m_PosMs - Samples[0].m_PosMs);
							if(Span > 0 && Delta > 0)
							{
								const double Raw = Delta / Span;
								if(Raw > 0.80 && Raw < 1.10)
								{
									RateScale = RateScale * 0.8 + Raw * 0.2;
									RateTrusted = true;
								}
							}
						}

						PrevRawPos = PosMs;
						ChangeTickMs = ReadTick;
						ChangeTickNs = ReadTickNs;
					}

					// 换算成真实播放时间；比例偏差是累积的，所以按比例回推而不是加固定补偿
					long long CorrectedMs = PosMs;
					if(RateTrusted && RateScale > 0.8 && RateScale < 0.98)
						CorrectedMs = (long long)((double)PosMs / RateScale);

					// 滑条只有总时长的 1/1000（307 秒的歌约 0.3 秒一格），读到的数值是截断的，
					// 真实位置平均落在这一格的正中间：补半格，把系统性偏慢抵掉。
					if(DurMs > 0)
						CorrectedMs += DurMs / 2000;

					std::lock_guard<std::mutex> Lock(g_Global.m_Mutex);
					SMusicCdpState &Snap = g_Global.m_Snap;
					Snap.m_Valid = true;
					Snap.m_PosMs = CorrectedMs;
					Snap.m_DurMs = DurMs;
					// 锚点往前挪到「数值变化那一刻」，主线程从这里外推
					Snap.m_Tick = ChangeTickNs;
					Snap.m_ReadTick = ReadTickNs;
					// 播放/暂停判定：这个数值大约每秒才跳一次，所以「多久没跳过」才算暂停，
					// 阈值要大于刷新间隔（2.2 秒），否则正常播放会被误判成暂停、进度条跟着冻一下。
					Snap.m_Playing = (ReadTick - ChangeTickMs) < 2200;
					StrCopy(Snap.m_aCurLine, aCurLine, sizeof(Snap.m_aCurLine));
					StrCopy(Snap.m_aNextLine, aNextLine, sizeof(Snap.m_aNextLine));
					StrCopy(Snap.m_aCoverUrl, aCoverUrl, sizeof(Snap.m_aCoverUrl));
					StrCopy(Snap.m_aSongId, aSongId, sizeof(Snap.m_aSongId));
					LastPos = PosMs;
				}
				else
				{
					// 页面切了/网易云重启了，连接失效：下一次重连
					closesocket(S);
					S = INVALID_SOCKET;
					LastPos = -1;
					std::lock_guard<std::mutex> Lock(g_Global.m_Mutex);
					g_Global.m_Snap.m_Valid = false;
					StrCopy(g_Global.m_aDiag, "cdp: 连接断开", sizeof(g_Global.m_aDiag));
				}
			}

			// 分片 sleep，停止时能及时退出
			for(int i = 0; i < (int)(POLL_MS / 50) && g_Running; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}

		if(S != INVALID_SOCKET)
			closesocket(S);
		WSACleanup();
	}
} // namespace

void MusicCdpStart()
{
	if(g_Running.exchange(true))
		return;
	g_Thread = std::thread(WorkerLoop);
}

void MusicCdpStop()
{
	if(!g_Running.exchange(false))
		return;
	if(g_Thread.joinable())
		g_Thread.join();
}

bool MusicCdpGet(SMusicCdpState *pOut)
{
	std::lock_guard<std::mutex> Lock(g_Global.m_Mutex);
	*pOut = g_Global.m_Snap;
	return pOut->m_Valid;
}

const char *MusicCdpDiag()
{
	// 不加锁返回：调用方只用来打日志，读到半旧字符串也无所谓
	return g_Global.m_aDiag;
}

void MusicCdpCommand(const char *pJs)
{
	if(!pJs || !pJs[0])
		return;
	std::lock_guard<std::mutex> Lock(g_CmdMutex);
	g_CmdJs = pJs;
	g_CmdPending = true;
}

namespace
{
	std::atomic<bool> g_EnsurePortRunning(false);

	// 带调试端口重启网易云的实际工作（跑在后台线程里）
	void EnsurePortProc()
	{
		const wchar_t *pExe = L"cloudmusic.exe";
		DWORD aPids[16] = {0};
		int PidCount = 0;

		HANDLE Snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if(Snap == INVALID_HANDLE_VALUE)
			return;
		PROCESSENTRY32W Pe;
		Pe.dwSize = sizeof(Pe);
		if(Process32FirstW(Snap, &Pe))
		{
			do
			{
				if(_wcsicmp(Pe.szExeFile, pExe) == 0)
				{
					if(PidCount < 16)
						aPids[PidCount++] = Pe.th32ProcessID;
				}
			} while(Process32NextW(Snap, &Pe));
		}
		CloseHandle(Snap);

		if(PidCount == 0)
			return; // 没有在跑，说明不是「没开端口」的情况，别乱启动

		// 从运行中的进程拿可执行路径，避免硬编码安装目录
		wchar_t aPath[MAX_PATH] = L"";
		DWORD PathLen = MAX_PATH;
		HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, aPids[0]);
		if(hProc)
		{
			QueryFullProcessImageNameW(hProc, 0, aPath, &PathLen);
			CloseHandle(hProc);
		}
		if(aPath[0] == 0)
			return;

		// 结束所有 cloudmusic.exe（它有多进程）
		for(int i = 0; i < PidCount; i++)
		{
			HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, aPids[i]);
			if(h)
			{
				TerminateProcess(h, 0);
				CloseHandle(h);
			}
		}

		// 等它退干净，再用带端口的方式拉起
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));

		wchar_t aCmd[MAX_PATH + 64];
		swprintf(aCmd, MAX_PATH + 63, L"\"%ls\" --remote-debugging-port=%d", aPath, CDP_PORT);

		STARTUPINFOW Si;
		PROCESS_INFORMATION Pi;
		ZeroMemory(&Si, sizeof(Si));
		Si.cb = sizeof(Si);
		ZeroMemory(&Pi, sizeof(Pi));
		if(CreateProcessW(NULL, aCmd, NULL, NULL, FALSE, 0, NULL, NULL, &Si, &Pi))
		{
			CloseHandle(Pi.hThread);
			CloseHandle(Pi.hProcess);
			SetDiag("cdp: 已带调试端口重启网易云");
		}
		else
			SetDiag("cdp: 重启网易云失败");
	}
}

void MusicCdpEnsurePort()
{
	// 同一时间只允许一个重启动作，避免连点/多帧重复触发
	if(g_EnsurePortRunning.exchange(true))
		return;
	std::thread([]() {
		EnsurePortProc();
		// 重启后给 CEF 一点时间起来，节流窗口由调用方控制
		std::this_thread::sleep_for(std::chrono::milliseconds(3000));
		g_EnsurePortRunning = false;
	}).detach();
}

bool MusicCdpIsRestarting()
{
	return g_EnsurePortRunning.load();
}

#else // 非 Windows

#include <game/client/music_cdp.h>

void MusicCdpStart() {}
void MusicCdpStop() {}
bool MusicCdpGet(SMusicCdpState *pOut)
{
	*pOut = SMusicCdpState();
	return false;
}
const char *MusicCdpDiag()
{
	return "cdp: unsupported";
}

void MusicCdpEnsurePort() {}
bool MusicCdpIsRestarting() { return false; }
void MusicCdpCommand(const char *) {}

#endif
