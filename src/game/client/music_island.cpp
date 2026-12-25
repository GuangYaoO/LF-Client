/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "music_island.h"

#include <base/color.h>
#include <base/io.h>
#include <base/mem.h>
#include <base/net.h>
#include <base/str.h>
#include <base/time.h>
#include <base/types.h>
#include <base/windows.h>

#include <engine/client.h>
#include <engine/font_icons.h>
#include <engine/graphics.h>
#include <engine/http.h>
#include <engine/input.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/shared/json.h>
#include <engine/storage.h>
#include <engine/textrender.h>

#include <game/client/components/chat.h>
#include <game/client/gameclient.h>
#include <game/client/music_cdp.h>
#include <game/client/music_ocr.h>
#include <game/client/qrc.h>
#include <game/client/render.h>
#include <game/client/smtc.h>
#include <game/client/wic_image.h>

#include <generated/protocol.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <vector>

#include <SDL.h>

#if defined(CONF_FAMILY_WINDOWS)
#include <windows.h>
#endif

#if defined(CONF_FAMILY_WINDOWS)
// 直接读网易云主窗口标题（"歌名 - 歌手"），不依赖外部脚本。
// 用静态变量存找到的标题，EnumWindows 回调里只做筛选。
const char *CMusicIsland::NeteaseNowPlayingTitle()
{
	static char s_aTitle[256] = "";
	static int64_t s_LastRead = 0;
	// 500ms 内复用上次结果。EnumWindows 会遍历所有顶层窗口、每个窗口开一次进程句柄，
	// 每帧都跑等于每秒几十万次系统调用，窗口多时会直接拖慢帧时间。
	// 换歌检测晚半秒没有感知，用这个换掉每帧的开销。
	if(s_LastRead != 0 && time_get() - s_LastRead < time_freq() / 2)
		return s_aTitle;
	s_LastRead = time_get();
	s_aTitle[0] = 0;

	struct SFindCtx
	{
		char m_aBuf[256];
		bool m_Found;
	};
	SFindCtx Ctx;
	Ctx.m_aBuf[0] = 0;
	Ctx.m_Found = false;

	auto Callback = [](HWND hwnd, LPARAM lParam) -> BOOL {
		SFindCtx *pCtx = reinterpret_cast<SFindCtx *>(lParam);
		if(!IsWindowVisible(hwnd))
			return TRUE;
		const int Len = GetWindowTextLengthW(hwnd);
		if(Len <= 0 || Len >= 256)
			return TRUE;
		// 按进程名过滤，只认 cloudmusic.exe
		DWORD Pid = 0;
		GetWindowThreadProcessId(hwnd, &Pid);
		HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid);
		if(!hProc)
			return TRUE;
		wchar_t aPath[260];
		DWORD Size = 260;
		bool bIsNetease = false;
		if(QueryFullProcessImageNameW(hProc, 0, aPath, &Size))
		{
			std::wstring WPath(aPath);
			const size_t Slash = WPath.find_last_of(L"\\/");
			const std::wstring Name = Slash == std::wstring::npos ? WPath : WPath.substr(Slash + 1);
			bIsNetease = (Name == L"cloudmusic.exe");
		}
		CloseHandle(hProc);
		if(!bIsNetease)
			return TRUE;
		wchar_t aTitle[256];
		GetWindowTextW(hwnd, aTitle, 256);
		const std::wstring WTitle(aTitle);
		if(WTitle.find(L" - ") == std::wstring::npos)
			return TRUE;
		auto Utf8 = windows_wide_to_utf8(aTitle);
		if(Utf8.has_value() && !Utf8.value().empty())
		{
			str_copy(pCtx->m_aBuf, Utf8.value().c_str(), sizeof(pCtx->m_aBuf));
			pCtx->m_Found = true;
			return FALSE; // 找到就停
		}
		return TRUE;
	};

	EnumWindows(Callback, reinterpret_cast<LPARAM>(&Ctx));
	if(Ctx.m_Found)
		str_copy(s_aTitle, Ctx.m_aBuf, sizeof(s_aTitle));
	return s_aTitle;
}
#endif


// ---- 「开词提示」小窗：点「词」从关→开时先弹出来，提示先校准再开 ---
static bool s_LyricAskOpen = false;
static int64_t s_LyricAskOpenTime = 0; // 弹窗出现的时刻，用来算 3.5 秒自动收
static void LyricAskClose(bool bEnable);

// ---- 逐句歌词：按歌名联网抓 LRC，按进度对齐 ----
static std::vector<SLyricLine> s_vLyricLines;
static char s_aLyricSong[256] = "";   // 已抓到歌词对应的「歌名 - 歌手」键
static char s_aLyricTitle[256] = "";  // 当前这首歌的纯歌名（搜索用）
static char s_aLyricArtist[128] = ""; // 当前这首歌的歌手（校验用）
static bool s_bUseQQSource = false;   // 当前播放器是 QQ音乐：歌词改走 QQ 自己的库（同源不漂）
static char s_aQQMid[64] = "";        // QQ 的 songmid
static char s_aQQAlbumMid[64] = "";   // QQ 的 albummid（拼封面地址用）
static char s_aCurLyric[256] = "";    // 当前显示行
static int s_LyricStage = 0;          // 0=空闲 1=搜歌中 2=取词中
static int64_t s_LyricReqStart = 0;
static std::shared_ptr<IHttpRequest> s_pLyricReq;
static IHttp *s_pLyricHttp = nullptr;
static char s_aLyricId[32] = "";
static char s_aLyricDiag[128] = "init";
// QQ QRC 逐字歌词（每个字都有时间戳，才能做到「唱到哪个字亮哪个字」）
static std::vector<SQrcLine> s_vQrcLines;
static int s_QQSongId = 0; // QQ 数字 songid，QRC 接口要用它而不是 songmid
static bool s_QQSearchNoArtist = false; // 带歌手搜不到时，回退成只搜歌名再试一次
static bool s_bNeteaseFallback = false; // QQ 库这条路走死了，这首歌改用网易云的 LRC 兜底

static void AutoLog(const char *pText); // 封面诊断用（定义在文件后部）
// 专辑封面：detail 拿 picUrl -> 下载 JPG -> WIC 解码 -> 纹理
static std::shared_ptr<IHttpRequest> s_pCoverReq;
static int s_CoverStage = 0; // 0=空闲 1=detail 2=图片
static int64_t s_CoverReqStart = 0;
static IGraphics::CTextureHandle s_CoverTex;
static bool s_CoverTexValid = false;
// 圆形封面：把同一张封面按圆周裁掉 alpha，专供折叠态的小转盘用
static IGraphics::CTextureHandle s_CoverCircleTex;
static bool s_CoverCircleValid = false;
// 呼吸光晕：内边界是胶囊本身（圆角 R），向外扩 M 的一圈柔边环。
// 九宫格贴图没法同时表达「固定的内圆角 + 可变的厚度」——角块是整块等比缩放的，
// 范围一小，环的内圆角半径也跟着缩，一旦小于胶囊自己的圆角，整圈圆角就躲到胶囊
// 底下被盖住，只剩四条直边露在外面，看着就是一块矩形。所以改成按当前范围现烘。
static IGraphics::CTextureHandle s_IslandGlowTex;
static int s_IslandGlowKey = -1;      // 已经烘好的范围（0..100），-1 = 还没烘
static int s_IslandGlowCorner = 0;    // 角块边长（texel）
static int s_IslandGlowCornerUI = 0;  // 角块边长（UI px），绘制时角块的尺寸
static int s_IslandGlowMid = 0;       // 直边那一段的长度（texel）
static int s_IslandGlowSize = 0;      // 整张贴图的边长（texel）

// 按当前范围烘一张九宫格：alpha 只跟「到胶囊边界的距离 d」有关。
// 14 层是叠合的（1-Π(1-a)），不是把 a 相加——直接相加里圈会亮三成，看着是一道硬亮边。
static void BakeIslandGlow(IGraphics *pGfx, float RangeScale, int Key)
{
	const int SPP = 4;                     // 每个 UI px 用几个 texel
	const float R = 23.0f;                 // 内边界圆角半径，和胶囊一致
	const float M = 18.0f * RangeScale;    // 往外扩多少（就是滑条调的「范围」）
	const int Corner = (int)((R + M) * SPP + 0.5f);
	const int Mid = 8 * SPP;               // 直边只烘一小截，画的时候拉伸
	const int Size = Corner * 2 + Mid;

	float aLayer[14];
	for(int i = 0; i < 14; i++)
	{
		const float T = (float)i / 13.0f;
		aLayer[i] = 0.075f * (1.0f - T) * (1.0f - T) * 1.2f;
	}

	CImageInfo Image;
	Image.m_Width = Size;
	Image.m_Height = Size;
	Image.m_Format = CImageInfo::FORMAT_RGBA;
	Image.Allocate();
	uint8_t *pData = Image.m_pData;
	mem_zero(pData, (size_t)Size * Size * 4);

	const float Cmax = R + M;              // 角块在 UI 里的边长
	for(int y = 0; y < Size; y++)
		for(int x = 0; x < Size; x++)
		{
			const bool Left = x < Corner, Right = x >= Corner + Mid;
			const bool TopSide = y < Corner, BottomSide = y >= Corner + Mid;
			float d;
			if((Left || Right) && (TopSide || BottomSide))
			{
				// 角块：取到「圆弧中心」的距离再减内半径，外沿正好落在 d=M
				const float ux = (Left ? (float)x : (float)(Size - 1 - x)) / SPP;
				const float uy = (TopSide ? (float)y : (float)(Size - 1 - y)) / SPP;
				const float dx = Cmax - ux, dy = Cmax - uy;
				d = sqrtf(dx * dx + dy * dy) - R;
			}
			else if(Left || Right)
			{
				const float ux = (Left ? (float)x : (float)(Size - 1 - x)) / SPP;
				d = M - ux;
			}
			else if(TopSide || BottomSide)
			{
				const float uy = (TopSide ? (float)y : (float)(Size - 1 - y)) / SPP;
				d = M - uy;
			}
			else
				d = 0.0f;   // 中间整片：贴着胶囊，画在最里面

			// 胶囊里面（d<=0）就是最亮的那一层，不能当 0 处理，否则中间整片是透明的
			if(d < 0.0f)
				d = 0.0f;
			float Keep = 1.0f;
			{
				for(int i = 0; i < 14; i++)
				{
					const float Spread = M * (2.5f + 0.62f * i) / 10.56f;
					if(d <= Spread)
						Keep *= (1.0f - aLayer[i]);
				}
			}

			uint8_t *p = pData + ((size_t)y * Size + x) * 4;
			p[0] = 255;
			p[1] = 255;
			p[2] = 255;
			p[3] = (uint8_t)(std::clamp(1.0f - Keep, 0.0f, 1.0f) * 255.0f + 0.5f);
		}

	if(s_IslandGlowTex.IsValid())
		pGfx->UnloadTexture(&s_IslandGlowTex);
	s_IslandGlowTex = pGfx->LoadTextureRawMove(Image, 0);
	s_IslandGlowKey = Key;
	s_IslandGlowCorner = Corner;
	s_IslandGlowCornerUI = (int)(Cmax + 0.5f);
	s_IslandGlowMid = Mid;
	s_IslandGlowSize = Size;
}
static float s_CoverAngle = 0.0f; // 当前旋转角（弧度）
static char s_aCoverSong[256] = "";
static int64_t s_SongDurationMs = 0;
static char s_aCoverPendingId[32] = "";
static char s_aCoverPendingName[256] = "";
static bool s_CoverPendingQQ = false; // 待重试的这份封面走 QQ 直连图床
static char s_aCoverUrlLast[512] = ""; // 最近一次从 CDP 拿到的封面地址（判重）
static char s_aCoverSongIdLast[32] = ""; // 最近一次「认下来的」歌曲 id（判重）
static char s_aCoverSongIdSeen[32] = ""; // 正在观察中的歌曲 id（换歌瞬间 DOM 还是旧的，要连续读到才认）
static int s_CoverSongIdSeenCount = 0;
static int64_t s_CoverSongIdSeenSince = 0; // 这个 id 是从什么时候开始被连续读到的（按时间确认用）
static bool s_CoverDirectActive = false; // 当前这次封面抓取走的是 CDP 直连地址
static double s_CoverStaleAt = 0.0;    // 换歌后旧图还能挂多久（避免一闪就空白）
// 当前识别到的纯歌名。挪到文件作用域是为了让封面抓取知道「这张封面是给哪首歌的」，
// 避免用搜索结果里的歌名去和播放器标题比，比不一致就把刚下好的封面当成旧图卸掉。
static char s_aLastTitle[256] = "";
static char s_aCoverLastId[32] = "";     // 最近一次抓取的 song id（重试用）
static int s_CoverTries = 0;             // 已失败次数（退避用）
static int64_t s_CoverRetryAt = 0;       // 下次允许重试的时间点

// 总时长的兜底：CDP（页面不在地词页/没连上）、SMTC（QQ 没开系统媒体会话）、
// song/detail（歌名对不上被拒）三条路都可能拿不到时长，这时用歌词最后一句的时刻 + 4 秒估算，
// 否则进度条和时间整块不画，看上去就是「没有进度条」。
static int64_t EffectiveSongDurationMs()
{
	if(s_SongDurationMs > 0)
		return s_SongDurationMs;
	if(s_vLyricLines.size() >= 2)
		return s_vLyricLines.back().m_TimeMs + 4000;
	return 0;
}
static bool s_CoverCacheQQ = false;      // 当前这份封面来自 QQ（缓存文件名前缀不同）
static bool s_IsPlaying = false;

// ---- 封面磁盘缓存 ----
// 网易/QQ 图床偶尔会超时或返回坏图，一失败整张封面就没了；DEMO 重播、同曲循环播放时
// 也没必要每次都重新下载。抓到的 JPEG 原样存到 %APPDATA%\DDNet\cover_cache，
// 下次同曲直接读盘解码，秒出图，也不再受网络波动影响。
// 歌名指纹：缓存文件名带上它，等于给「id → 封面」再加一道歌名校验。
// 只按 id 存的话，id 抓错（换歌瞬间读到上一首的链接）会直接命中别人的封面，
// 而且因为是缓存命中，detail 那条歌名校验根本不会跑。
static uint32_t CoverNameHash(const char *pName)
{
	uint32_t Hash = 2166136261u;
	for(const char *p = pName; p && *p; p++)
	{
		Hash ^= (uint8_t)*p;
		Hash *= 16777619u;
	}
	return Hash;
}

static void CoverCachePath(const char *pKey, bool QQ, char *pOut, size_t OutSize)
{
	if(s_aCoverSong[0])
		str_format(pOut, OutSize, "cover_cache/%c%s_%08x.jpg", QQ ? 'q' : 'n', pKey, CoverNameHash(s_aCoverSong));
	else
		str_format(pOut, OutSize, "cover_cache/%c%s.jpg", QQ ? 'q' : 'n', pKey);
}

// 把 RGBA 数据变成两张纹理：原图和按圆周裁掉 alpha 的圆图。
// 抓取成功和读缓存两条路都走这里，保证两种情况下画面完全一致。
static bool ApplyCoverRgba(IGraphics *pGfx, const std::vector<uint8_t> &vRgba, int ImgW, int ImgH)
{
	if(ImgW <= 0 || ImgH <= 0 || vRgba.size() < (size_t)ImgW * ImgH * 4)
		return false;

	CImageInfo Image;
	Image.m_Width = ImgW;
	Image.m_Height = ImgH;
	Image.m_Format = CImageInfo::FORMAT_RGBA;
	Image.Allocate();
	mem_copy(Image.m_pData, vRgba.data(), (size_t)ImgW * ImgH * 4);
	if(s_CoverTexValid)
		pGfx->UnloadTexture(&s_CoverTex);
	s_CoverTex = pGfx->LoadTextureRawMove(Image, 0);
	s_CoverTexValid = true;
	// 新图已经生效：把「封面所属歌名」对齐到当前歌名。
	// 缓存命中走的也是这个函数，所以对齐必须放在这里——放在调用方的话，
	// 「换歌后旧图最多挂 3 秒」的清理逻辑会把刚显示的图当成旧图卸掉。
	if(s_aLastTitle[0])
		str_copy(s_aCoverSong, s_aLastTitle, sizeof(s_aCoverSong));
	s_CoverStaleAt = 0.0;

	// 同一张图再裁一份圆的：中心为圆、圆外 alpha 清零、边缘 1.5px 抗锯齿
	std::vector<uint8_t> vCircle = vRgba;
	const float Cx = ImgW / 2.0f;
	const float Cy = ImgH / 2.0f;
	const float R = (float)std::min(ImgW, ImgH) / 2.0f;
	for(int y = 0; y < ImgH; y++)
	{
		for(int x = 0; x < ImgW; x++)
		{
			const float dx = (float)x + 0.5f - Cx;
			const float dy = (float)y + 0.5f - Cy;
			const float d = sqrtf(dx * dx + dy * dy);
			const float Factor = std::clamp((R - d) / 1.5f, 0.0f, 1.0f);
			const size_t Idx = ((size_t)y * ImgW + x) * 4 + 3;
			vCircle[Idx] = (uint8_t)((float)vCircle[Idx] * Factor);
		}
	}
	CImageInfo CircleImg;
	CircleImg.m_Width = ImgW;
	CircleImg.m_Height = ImgH;
	CircleImg.m_Format = CImageInfo::FORMAT_RGBA;
	CircleImg.Allocate();
	mem_copy(CircleImg.m_pData, vCircle.data(), vCircle.size());
	if(s_CoverCircleValid)
		pGfx->UnloadTexture(&s_CoverCircleTex);
	s_CoverCircleTex = pGfx->LoadTextureRawMove(CircleImg, 0);
	s_CoverCircleValid = true;
	return true;
}

static void CoverCacheSave(IStorage *pStorage, const char *pKey, bool QQ, const unsigned char *pData, size_t Len)
{
	if(!pStorage || !pKey[0] || !pData || Len == 0)
		return;
	static bool s_FolderReady = false;
	if(!s_FolderReady)
	{
		pStorage->CreateFolder("cover_cache", IStorage::TYPE_SAVE);
		s_FolderReady = true;
	}
	char aPath[128];
	CoverCachePath(pKey, QQ, aPath, sizeof(aPath));
	IOHANDLE File = pStorage->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	io_write(File, pData, Len);
	io_close(File);
}

static bool CoverCacheLoad(IStorage *pStorage, IGraphics *pGfx, const char *pKey, bool QQ)
{
	if(!pStorage || !pKey[0])
		return false;
	char aPath[128];
	CoverCachePath(pKey, QQ, aPath, sizeof(aPath));
	IOHANDLE File = pStorage->OpenFile(aPath, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return false;
	const int Len = io_length(File);
	if(Len <= 0 || Len > 8 * 1024 * 1024)
	{
		io_close(File);
		return false;
	}
	std::vector<unsigned char> vData((size_t)Len);
	const bool ReadOk = io_read(File, vData.data(), (size_t)Len) == (size_t)Len;
	io_close(File);
	if(!ReadOk)
		return false;
	std::vector<uint8_t> vRgba;
	int ImgW = 0, ImgH = 0;
	if(!WicImageToRgba(vData.data(), vData.size(), vRgba, ImgW, ImgH))
	{
		// 缓存坏了（下载中断写了半张图），删掉让它重新联网抓
		pStorage->RemoveFile(aPath, IStorage::TYPE_SAVE);
		return false;
	}
	return ApplyCoverRgba(pGfx, vRgba, ImgW, ImgH);
}

// ---- 播放位置的跨进程记忆 ----
// 网易云 PC 版既不注册系统媒体会话（SMTC 会话数恒为 0），也没有本地 HTTP 接口，
// 所以「客户端是在歌播到一半才起动」时拿不到真实进度。
// 折中：把最近一次已知的 (歌名, 位置, 系统时间) 落盘，下次识别到同一首歌时用
// 「存档位置 + 两次之间的墙钟差」当起点。暂停/拖动会让这个估算偏掉，但总比从 0 开始强。
static int64_t WallClockMs()
{
	return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch())
		.count();
}

static void IslandStatePath(char *pBuf, size_t BufSize)
{
	const char *pBase = getenv("APPDATA");
	if(pBase && pBase[0])
		str_format(pBuf, BufSize, "%s\\DDNet\\island_music_state.txt", pBase);
	else
		pBuf[0] = 0;
}

// 找到同一首歌的存档位置；没有就返回 -1
static int64_t LoadSavedPosition(const char *pTitle)
{
	char aPath[512] = "";
	IslandStatePath(aPath, sizeof(aPath));
	if(!aPath[0])
		return -1;
	FILE *pFile = fopen(aPath, "rb");
	if(!pFile)
		return -1;
	char aLine[512] = "";
	int64_t PosMs = 0, WallMs = 0;
	int Playing = 0;
	char aTitle[256] = "";
	int64_t Result = -1;
	while(fgets(aLine, sizeof(aLine), pFile))
	{
		aTitle[0] = 0;
		if(sscanf(aLine, "%255[^\t]\t%lld\t%lld\t%d", aTitle, (long long *)&PosMs, (long long *)&WallMs, &Playing) < 3)
			continue;
		if(str_comp(aTitle, pTitle) != 0 || WallMs <= 0 || PosMs < 0)
			continue;
		const int64_t Delta = WallClockMs() - WallMs;
		// 超过 3 小时就当不是同一轮播放了
		if(Delta < 0 || Delta > 3LL * 3600 * 1000)
			continue;
		Result = PosMs + (Playing ? Delta : 0);
		break;
	}
	fclose(pFile);
	return Result;
}

static void SavePlaybackState(const char *pTitle, int64_t PosMs, bool Playing)
{
	char aPath[512] = "";
	IslandStatePath(aPath, sizeof(aPath));
	if(!aPath[0] || !pTitle[0])
		return;
	FILE *pFile = fopen(aPath, "wb");
	if(!pFile)
		return;
	fprintf(pFile, "%s\t%lld\t%lld\t%d\n", pTitle, (long long)PosMs, (long long)WallClockMs(), Playing ? 1 : 0);
	fclose(pFile);
}

// OCR 排查日志：%APPDATA%\DDNet\island_ocr.log，超过 512KB 自动轮换一份
static void OcrLog(const char *pFmt, ...)
{
	static char s_aPath[520] = "";
	if(!s_aPath[0])
	{
		const char *pBase = getenv("APPDATA");
		if(pBase && pBase[0])
			str_format(s_aPath, sizeof(s_aPath), "%s\\DDNet\\island_ocr.log", pBase);
		else
			str_copy(s_aPath, "island_ocr.log", sizeof(s_aPath));
	}
	FILE *pFile = fopen(s_aPath, "ab");
	if(!pFile)
		return;
	va_list Args;
	va_start(Args, pFmt);
	vfprintf(pFile, pFmt, Args);
	va_end(Args);
	fclose(pFile);
}

// 歌词缓存：循环播放/切回上一首时直接命中，不用再搜一遍
struct SLyricCacheEntry
{
	char m_aTitle[256];
	char m_aId[32];
	std::vector<SLyricLine> m_vLines;
};
static std::vector<SLyricCacheEntry> s_vLyricCache;

// 解析 LRC 文本：[mm:ss.xx]歌词
void CMusicIsland::ParseLrc(const char *pText, std::vector<SLyricLine> *pOut)
{
	pOut->clear();
	if(!pText)
		return;
	const char *pLine = pText;
	while(*pLine)
	{
		const char *pEnd = str_find(pLine, "\n");
		if(!pEnd)
			pEnd = pLine + str_length(pLine);
		char aLine[512];
		const size_t Len = std::min<size_t>(pEnd - pLine, sizeof(aLine) - 1);
		str_copy(aLine, pLine, Len + 1);
		aLine[Len] = 0;

		// 可能有多个 [mm:ss.xx] 时间戳前缀，取最后一个的时间配文本
		int BestMs = -1;
		const char *pScan = aLine;
		while(*pScan == '[')
		{
			const char *pClose = str_find(pScan, "]");
			if(!pClose)
				break;
			int Mm = 0, Ss = 0, Cs = 0;
			if(sscanf(pScan + 1, "%d:%d.%d", &Mm, &Ss, &Cs) >= 2)
				BestMs = (Mm * 60 + Ss) * 1000 + Cs * 10;
			pScan = pClose + 1;
		}
		if(BestMs >= 0 && *pScan)
		{
			// 跳过首尾空白
			while(*pScan == ' ' || *pScan == '\t')
				pScan++;
			SLyricLine Line = {};
			Line.m_TimeMs = BestMs;
			str_copy(Line.m_aText, pScan, sizeof(Line.m_aText));
			pOut->push_back(Line);
		}
		pLine = *pEnd ? pEnd + 1 : pEnd;
	}
	// 按时间排序
	std::sort(pOut->begin(), pOut->end(), [](const SLyricLine &a, const SLyricLine &b) {
		return a.m_TimeMs < b.m_TimeMs;
	});
}

// 把网易云 tlyric 的译文按时间戳并入主歌词。译文和原文来自同一首歌、
// 同一条时间轴；留 100ms 容差兜住个别接口只保留两位小数的差异。
static void MergeLrcTranslations(std::vector<SLyricLine> *pLines, const std::vector<SLyricLine> &vTrans)
{
	for(SLyricLine &Line : *pLines)
	{
		Line.m_aTrans[0] = 0;
		const SLyricLine *pBest = nullptr;
		int BestDiff = 101;
		for(const SLyricLine &T : vTrans)
		{
			const int Diff = abs(T.m_TimeMs - Line.m_TimeMs);
			if(Diff < BestDiff)
			{
				BestDiff = Diff;
				pBest = &T;
				if(!Diff)
					break;
			}
		}
		if(pBest && pBest->m_aText[0] && str_comp(pBest->m_aText, Line.m_aText) != 0)
			str_copy(Line.m_aTrans, pBest->m_aText, sizeof(Line.m_aTrans));
	}
}

// ---- OCR 校正：把「网易云界面上看到的歌词句」换回真实播放位置 ----
// 网易云不注册媒体会话，但它的「正在播放」页会把歌词画在窗口上。
// 后台线程抓窗口 + OCR 得到若干行文字，这里把它们和 LRC 做模糊匹配，
// 再用「哪一行最亮」（网易云把当前句渲染成白色、其它句是暗灰）判断当前句。

// 归一化：只留汉字和字母数字，去掉空格与标点（OCR 常在汉字之间插空格，还会认错个别字）
static void NormalizeLyricText(const char *pIn, char *pOut, size_t OutSize)
{
	size_t Out = 0;
	const unsigned char *p = (const unsigned char *)pIn;
	while(*p && Out + 1 < OutSize)
	{
		if(*p < 0x80)
		{
			if((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))
				pOut[Out++] = (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p);
			p++;
			continue;
		}
		// UTF-8 多字节：只在「CJK 统一汉字」范围内保留
		unsigned int Cp = 0;
		int Len = 0;
		if((*p & 0xE0) == 0xC0)
		{
			Cp = *p & 0x1F;
			Len = 1;
		}
		else if((*p & 0xF0) == 0xE0)
		{
			Cp = *p & 0x0F;
			Len = 2;
		}
		else if((*p & 0xF8) == 0xF0)
		{
			Cp = *p & 0x07;
			Len = 3;
		}
		else
		{
			p++;
			continue;
		}
		unsigned int Acc = Cp;
		bool Ok = true;
		int i;
		for(i = 1; i <= Len; i++)
		{
			if((p[i] & 0xC0) != 0x80)
			{
				Ok = false;
				break;
			}
			Acc = (Acc << 6) | (p[i] & 0x3F);
		}
		if(!Ok)
		{
			p++;
			continue;
		}
		if((Acc >= 0x4E00 && Acc <= 0x9FFF) || (Acc >= 0x3400 && Acc <= 0x4DBF))
		{
			for(int k = 0; k <= Len && Out + 1 < OutSize; k++)
				pOut[Out++] = p[k];
		}
		p += Len + 1;
	}
	pOut[Out] = 0;
}

// 去掉歌名里的括号补充说明：`蜀绣（春晚版）` -> `蜀绣`，`Title (Live)` -> `Title`。
// 只用于搜索关键词和宽松匹配，不动显示用的歌名。
static void StripBrackets(const char *pIn, char *pOut, size_t OutSize)
{
	size_t Out = 0;
	bool bInBracket = false;
	for(const char *p = pIn; *p && Out + 1 < OutSize; p++)
	{
		// 全角/半角括号、方括号、书名号都算补充说明
		if(*p == '(' || *p == ')' || *p == '[' || *p == ']' || *p == '{' || *p == '}')
		{
			bInBracket = (*p == '(' || *p == '[' || *p == '{');
			continue;
		}
		// UTF-8 三字节的全角括号（FF08/FF09 等）：直接跳过并切换状态
		if((unsigned char)*p == 0xEF && (unsigned char)p[1] == 0xBC)
		{
			const unsigned char c3 = (unsigned char)p[2];
			if(c3 == 0x88 || c3 == 0xBB) // （ 或 【
			{
				bInBracket = true;
				p += 2;
				continue;
			}
			if(c3 == 0x89 || c3 == 0xBD) // ） 或 】
			{
				bInBracket = false;
				p += 2;
				continue;
			}
		}
		if(bInBracket)
			continue;
		pOut[Out++] = *p;
	}
	pOut[Out] = 0;
	// 去掉尾部空格
	while(Out > 0 && (pOut[Out - 1] == ' ' || pOut[Out - 1] == '\t'))
		pOut[--Out] = 0;
}

static int LcsLength(const char *pA, const char *pB)
{
	const int NA = (int)str_length(pA);
	const int NB = (int)str_length(pB);
	if(NA == 0 || NB == 0)
		return 0;
	static int s_aPrev[512], s_aCur[512];
	if(NA >= 512 || NB >= 512)
		return 0;
	for(int j = 0; j <= NB; j++)
		s_aPrev[j] = 0;
	for(int i = 1; i <= NA; i++)
	{
		s_aCur[0] = 0;
		for(int j = 1; j <= NB; j++)
		{
			if(pA[i - 1] == pB[j - 1])
				s_aCur[j] = s_aPrev[j - 1] + 1;
			else
				s_aCur[j] = s_aCur[j - 1] > s_aPrev[j] ? s_aCur[j - 1] : s_aPrev[j];
		}
		for(int j = 0; j <= NB; j++)
			s_aPrev[j] = s_aCur[j];
	}
	return s_aPrev[NB];
}

// 返回 -1 表示没匹配上；否则返回 LRC 行下标，*pOutHits 是命中字符数
static int MatchOcrLineToLrc(const char *pOcrText, int *pOutHits)
{
	char aNeedle[512];
	NormalizeLyricText(pOcrText, aNeedle, sizeof(aNeedle));
	const int NeedleLen = (int)str_length(aNeedle);
	// 太短的行（首页栏目名、歌曲名里的两三个字）没有区分度，直接不要
	if(NeedleLen < 4)
		return -1;

	// 门槛要硬：至少要 4 个字对上、且命中率不低于 75%。
	// 放宽了就会出现「首页栏目名刚好和某句歌词撞上几个字」，位置就被乱拽。
	const int MinHits = 4;
	int BestIdx = -1;
	int BestHits = 0;
	for(size_t i = 0; i < s_vLyricLines.size(); i++)
	{
		char aHay[512];
		NormalizeLyricText(s_vLyricLines[i].m_aText, aHay, sizeof(aHay));
		const int Hits = LcsLength(aNeedle, aHay);
		const int HayLen = (int)str_length(aHay);
		const int Shorter = NeedleLen < HayLen ? NeedleLen : HayLen;
		if(Hits < MinHits || Hits * 4 < Shorter * 3)
			continue;
		if(Hits > BestHits)
		{
			BestHits = Hits;
			BestIdx = (int)i;
		}
	}
	if(pOutHits)
		*pOutHits = BestHits;
	return BestIdx;
}

void CMusicIsland::LyricSearchRequest(const char *pTitle)
{
	char aEscaped[512];
	// 直接标准 URL 编码整串「歌名 - 歌手」，空格变成 %20。
	// 不要先把空格换成 + 再编码，那样 + 变成 %2B 网易云搜不到。
	EscapeUrl(aEscaped, sizeof(aEscaped), pTitle);
	char aUrl[1024];
	str_format(aUrl, sizeof(aUrl), "https://music.163.com/api/search/get/web?s=%s&type=1&limit=3", aEscaped);

	s_pLyricReq = HttpGet(aUrl);
	s_pLyricReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pLyricReq->WriteToMemory();
	if(s_pLyricHttp)
		s_pLyricHttp->Run(s_pLyricReq);
	s_LyricStage = 1;
	s_LyricReqStart = time_get();
}

void CMusicIsland::LyricFetchRequest(const char *pId)
{
	char aUrl[512];
	str_format(aUrl, sizeof(aUrl), "https://music.163.com/api/song/lyric?id=%s&lv=1&tv=1", pId);
	s_pLyricReq = HttpGet(aUrl);
	s_pLyricReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pLyricReq->WriteToMemory();
	if(s_pLyricHttp)
		s_pLyricHttp->Run(s_pLyricReq);
	s_LyricStage = 2;
	s_LyricReqStart = time_get();
}

// QQ音乐是当前播放器时改用它自己的歌词库：跟音频同源，时间轴不会和别家版本漂
void CMusicIsland::LyricSearchQQ(const char *pTitle)
{
	char aEscaped[512];
	// 搜索词去掉「（春晚版）」「(Live)」这类后缀：QQ 库里存的往往是不带后缀的原名，
	// 带后缀搜出来的结果页匹配不上，最后就成了没有歌词也没有封面。
	char aClean[256];
	StripBrackets(pTitle, aClean, sizeof(aClean));
	const char *pQuery = aClean[0] ? aClean : pTitle;
	// 只搜歌名时，同名的翻唱/版本会挤在前面（比如「胆小鬼」前十首没有梁咏琪那版）；
	// 带上歌手一起搜，官方版基本都在第一条。
	char aQuery[384];
	if(!s_QQSearchNoArtist && s_aLyricArtist[0])
		str_format(aQuery, sizeof(aQuery), "%s %s", pQuery, s_aLyricArtist);
	else
		str_copy(aQuery, pQuery, sizeof(aQuery));
	EscapeUrl(aEscaped, sizeof(aEscaped), aQuery);
	char aUrl[1280];
	str_format(aUrl, sizeof(aUrl), "https://c.y.qq.com/soso/fcgi-bin/client_search_cp?p=1&n=30&w=%s&format=json", aEscaped);

	s_pLyricReq = HttpGet(aUrl);
	s_pLyricReq->Timeout(CTimeout{10000, 0, 8192, 10});
	// QQ 的接口不带 Referer 会拒，UA 也顺手给一个像浏览器的
	s_pLyricReq->HeaderString("Referer", "https://y.qq.com/");
	s_pLyricReq->HeaderString("User-Agent", "Mozilla/5.0");
	s_pLyricReq->WriteToMemory();
	if(s_pLyricHttp)
		s_pLyricHttp->Run(s_pLyricReq);
	s_LyricStage = 3;
	s_LyricReqStart = time_get();
}

void CMusicIsland::LyricFetchQQ(const char *pSongMid)
{
	char aUrl[700];
	str_format(aUrl, sizeof(aUrl), "https://c.y.qq.com/lyric/fcgi-bin/fcg_query_lyric_new.fcg?songmid=%s&format=json&nobase64=1&g_tk=5381", pSongMid);
	s_pLyricReq = HttpGet(aUrl);
	s_pLyricReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pLyricReq->HeaderString("Referer", "https://y.qq.com/portal/player.html");
	s_pLyricReq->HeaderString("User-Agent", "Mozilla/5.0");
	s_pLyricReq->WriteToMemory();
	if(s_pLyricHttp)
		s_pLyricHttp->Run(s_pLyricReq);
	s_LyricStage = 4;
	s_LyricReqStart = time_get();
}

// QRC 逐字歌词：lyric_download.fcg 只认数字 songid，传 songmid 只会拿到空壳
void CMusicIsland::LyricFetchQrc(int SongId)
{
	char aUrl[700];
	str_format(aUrl, sizeof(aUrl), "https://c.y.qq.com/qqmusic/fcgi-bin/lyric_download.fcg?version=15&miniversion=82&lrctype=4&musicid=%d", SongId);
	s_pLyricReq = HttpGet(aUrl);
	s_pLyricReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pLyricReq->HeaderString("Referer", "https://y.qq.com/portal/player.html");
	s_pLyricReq->HeaderString("User-Agent", "Mozilla/5.0");
	s_pLyricReq->WriteToMemory();
	if(s_pLyricHttp)
		s_pLyricHttp->Run(s_pLyricReq);
	s_LyricStage = 5;
	s_LyricReqStart = time_get();
}

// QQ 那条链路走死（搜不到 / QRC 解不开 / 库里没词）时，最后用网易云的 LRC 兜底。
// 每首歌只试一次，避免来回死循环；没有网易云 ID 也不会再触发。
void CMusicIsland::StartFallback163()
{
	s_pLyricReq = nullptr;
	if(s_bNeteaseFallback || !s_aLyricTitle[0])
	{
		s_LyricStage = 0;
		return;
	}
	s_bNeteaseFallback = true;
	s_vQrcLines.clear();
	s_vLyricLines.clear();
	LyricSearchRequest(s_aLyricTitle);
	str_copy(s_aLyricDiag, "163-fallback", sizeof(s_aLyricDiag));
}

// 开始抓封面：先请求 detail 接口拿 picUrl
void CMusicIsland::StartCoverFetch(const char *pSongId, const char *pSongName)
{
#if defined(CONF_FAMILY_WINDOWS)
	if(!s_pLyricHttp || !pSongId[0])
		return;
	s_CoverCacheQQ = false;
	s_CoverDirectActive = false;
	// 换歌才清零重试计数和时长；同一首歌的重试继续累计，也不该把已经拿到的时长抹掉。
	// 时长清零必须留在这里：走到下面缓存命中会直接 return，不会再去请求 detail，
	// 若在那之后才清零，缓存命中的歌就永远没有总时长了。
	if(str_comp(s_aCoverLastId, pSongId) != 0)
	{
		str_copy(s_aCoverLastId, pSongId, sizeof(s_aCoverLastId));
		s_CoverTries = 0;
		s_CoverRetryAt = 0;
		s_SongDurationMs = 0;
	}
	if(s_pCoverReq)
	{
		s_pCoverReq->Abort();
		s_pCoverReq = nullptr;
	}
	if(str_comp(s_aCoverLastId, pSongId) == 0 && s_CoverTexValid)
		return; // 这张封面已经拿到了，别重复抓
	// 这里刻意不卸旧图：新图下来之前让上一张继续挂着。
	// 原来在这里 UnloadTexture，换歌时会「先闪一下空白、两三秒后才回来」——
	// 因为请求要时间，这中间纹理是空的。真正的替换在 ApplyCoverRgba 里做，
	// 那里是「加载新纹理 → 卸旧纹理」同一帧完成，不会闪。
	str_copy(s_aCoverSong, s_aLastTitle[0] ? s_aLastTitle : pSongName, sizeof(s_aCoverSong));
	// 先看磁盘缓存：同曲第二次播放（或断网时）就能秒出图
	if(CoverCacheLoad(Storage(), Graphics(), pSongId, false))
	{
		s_CoverStage = 0;
		s_CoverTries = 0;
		AutoLog("COVER cache hit");
		return;
	}
	char aUrl[512];
	str_format(aUrl, sizeof(aUrl), "https://music.163.com/api/song/detail?ids=[%s]", pSongId);
	{
		char aDiag[160];
		str_format(aDiag, sizeof(aDiag), "COVER start songid=%s", pSongId);
		AutoLog(aDiag);
	}
	s_pCoverReq = HttpGet(aUrl);
	s_pCoverReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pCoverReq->WriteToMemory();
	s_pLyricHttp->Run(s_pCoverReq);
	s_CoverStage = 1;
	s_CoverReqStart = time_get();
#else
	(void)pSongId; (void)pSongName;
#endif
}

// QQ音乐的歌在网易云多半搜不到，封面也就在那边拿不到。
// QQ 的封面地址是公开规律：T002 系列图床 + albummid，直接拼出来当 picUrl 用
void CMusicIsland::StartCoverFetchQQ(const char *pAlbumMid)
{
#if defined(CONF_FAMILY_WINDOWS)
	if(!s_pLyricHttp || !pAlbumMid[0])
		return;
	s_CoverCacheQQ = true;
	s_CoverDirectActive = false;
	if(str_comp(s_aCoverLastId, pAlbumMid) == 0 && s_CoverTexValid)
		return; // 同一张专辑已经取到了
	str_copy(s_aCoverLastId, pAlbumMid, sizeof(s_aCoverLastId));
	s_CoverTries = 0;
	s_CoverRetryAt = 0;
	if(s_pCoverReq)
	{
		s_pCoverReq->Abort();
		s_pCoverReq = nullptr;
	}
	// 同 StartCoverFetch：不提前卸旧图，避免换歌时闪空白；替换在 ApplyCoverRgba 里做
	str_copy(s_aCoverSong, s_aLastTitle[0] ? s_aLastTitle : s_aLyricTitle, sizeof(s_aCoverSong));
	// QQ 专辑封面同样先查缓存
	if(CoverCacheLoad(Storage(), Graphics(), pAlbumMid, true))
	{
		s_CoverStage = 0;
		s_CoverTries = 0;
		AutoLog("COVER cache hit (qq)");
		return;
	}
	char aUrl[600];
	str_format(aUrl, sizeof(aUrl), "https://y.qq.com/music/photo_new/T002R300x300M000%s.jpg", pAlbumMid);
	s_pCoverReq = HttpGet(aUrl);
	s_pCoverReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pCoverReq->WriteToMemory();
	s_pLyricHttp->Run(s_pCoverReq);
	s_CoverStage = 2; // 直接进下载阶段，跳过 detail
	s_CoverReqStart = time_get();
	(void)pAlbumMid;
#else
	(void)pAlbumMid;
#endif
}

// 每帧推进封面抓取：detail -> picUrl -> 下载JPG -> WIC解码 -> 纹理
void CMusicIsland::StartCoverFetchDirect(const char *pUrl, const char *pSongName)
{
#if defined(CONF_FAMILY_WINDOWS)
	if(!s_pLyricHttp || !pUrl[0])
		return;
	// 缓存 key 用地址的哈希：图床地址里带随机串，不能直接当文件名
	unsigned int Hash = 2166136261u;
	for(const char *p = pUrl; *p; p++)
	{
		Hash ^= (unsigned char)*p;
		Hash *= 16777619u;
	}
	char aKey[32];
	str_format(aKey, sizeof(aKey), "cdp%08x", Hash);
	s_CoverCacheQQ = false;
	s_CoverDirectActive = true;
	if(str_comp(s_aCoverLastId, aKey) == 0 && s_CoverTexValid)
		return; // 这张已经在显示了
	str_copy(s_aCoverLastId, aKey, sizeof(s_aCoverLastId));
	s_CoverTries = 0;
	s_CoverRetryAt = 0;
	if(s_pCoverReq)
	{
		s_pCoverReq->Abort();
		s_pCoverReq = nullptr;
	}
	// 这里刻意不卸旧图：新图没下来之前让上一张继续挂着，避免换歌闪一下空白
	str_copy(s_aCoverSong, pSongName[0] ? pSongName : s_aLastTitle, sizeof(s_aCoverSong));
	if(CoverCacheLoad(Storage(), Graphics(), aKey, false))
	{
		s_CoverStage = 0;
		s_CoverTries = 0;
		AutoLog("COVER cache hit (cdp)");
		return;
	}
	// 地址可能自带 ?param=... 之类参数，先砍掉再统一换成小图
	char aPlain[512];
	str_copy(aPlain, pUrl, sizeof(aPlain));
	// 网易云给的是 CEF 自己的缓存协议：orpheus://cache/?<真实 https 地址>?<imageView 之类参数>，
	// 前缀不是 http，直接拿去下载必然失败，先把它剥掉。
	const char *pOrpheus = "orpheus://cache/?";
	if(str_startswith(aPlain, pOrpheus))
	{
		char aInner[512];
		str_copy(aInner, aPlain + str_length(pOrpheus), sizeof(aInner));
		str_copy(aPlain, aInner, sizeof(aPlain));
	}
	if(!str_startswith(aPlain, "http://") && !str_startswith(aPlain, "https://"))
	{
		// 还是拿不到可下载的地址：不占用判重标记，稍后再从 CDP 重新读一次
		s_aCoverLastId[0] = 0;
		s_CoverDirectActive = false;
		s_aCoverUrlLast[0] = 0;
		s_CoverRetryAt = time_get() + (int64_t)(time_freq() * 5);
		char aBad[96];
		str_format(aBad, sizeof(aBad), "COVER cdp url 不可下载: %.40s", pUrl);
		AutoLog(aBad);
		return;
	}
	// 图床给的地址可能是 http，而 DDNet 的 HTTP 客户端默认只放行 HTTPS
	// （http_allow_insecure 默认 0），http 会直接返回 CURLE_UNSUPPORTED_PROTOCOL，
	// 表现就是每帧 state=-1 失败重试。这里统一升级成 https，不依赖用户去改全局开关。
	if(str_startswith(aPlain, "http://"))
	{
		char aHttps[600];
		str_format(aHttps, sizeof(aHttps), "https://%s", aPlain + 7);
		str_copy(aPlain, aHttps, sizeof(aPlain));
	}
	char *pQ = (char *)str_find(aPlain, "?");
	if(pQ)
		*pQ = 0;
	char aUrl[600];
	str_format(aUrl, sizeof(aUrl), "%s?param=100y100", aPlain);
	{
		char aDiag[200];
		str_format(aDiag, sizeof(aDiag), "COVER start (cdp) %.120s", aPlain);
		AutoLog(aDiag);
	}
	s_pCoverReq = HttpGet(aUrl);
	s_pCoverReq->Timeout(CTimeout{10000, 0, 8192, 10});
	s_pCoverReq->WriteToMemory();
	s_pLyricHttp->Run(s_pCoverReq);
	s_CoverStage = 2; // 直接下载阶段
	s_CoverReqStart = time_get();
#else
	(void)pUrl;
	(void)pSongName;
#endif
}

// 每帧推进封面抓取：detail -> picUrl -> 下载JPG -> WIC解码 -> 纹理
void CMusicIsland::UpdateCover()
{
#if defined(CONF_FAMILY_WINDOWS)
	if(s_CoverStage == 0 || !s_pCoverReq)
		return;
	if(!s_pCoverReq->Done())
	{
		if(time_get() - s_CoverReqStart > time_freq() * 15)
		{
			char aDiag[160];
			str_format(aDiag, sizeof(aDiag), "COVER timeout stage=%d", s_CoverStage);
			AutoLog(aDiag);
			s_pCoverReq->Abort();
			// 超时也算失败，要走退避重试；原来这里只是清状态，封面就永久空了
			CoverFailed();
		}
		return;
	}
	// Done() 对失败请求也返回 true（状态是 ERROR/ABORTED），这时候调用 Result()/ResultJson()
	// 会踩 http.cpp 里的 dbg_assert(State()==DONE) 直接弹断言。必须先判状态。
	if(s_pCoverReq->State() != EHttpState::DONE)
	{
		char aDiag[160];
		str_format(aDiag, sizeof(aDiag), "COVER http state=%d stage=%d", (int)s_pCoverReq->State(), s_CoverStage);
		AutoLog(aDiag);
		CoverFailed();
		return;
	}
	if(s_CoverStage == 1)
	{
		// 解析 detail 拿 album.picUrl
		char aPicUrl[512];
		aPicUrl[0] = 0;
		char aDetailName[256] = "";
		json_value *pJson = s_pCoverReq->ResultJson();
		if(pJson)
		{
			const json_value *pSongs = json_object_get(pJson, "songs");
			if(pSongs && json_array_length(pSongs) > 0)
			{
			const json_value *pSong0 = json_array_get(pSongs, 0);
			const json_value *pName = json_object_get(pSong0, "name");
			if(pName && pName->type == json_string)
				str_copy(aDetailName, pName->u.string.ptr, sizeof(aDetailName));
			const json_value *pAlbum = json_object_get(pSong0, "album");
			const json_value *pPic = pAlbum ? json_object_get(pAlbum, "picUrl") : nullptr;
			const char *pStr = pPic ? json_string_get(pPic) : nullptr;
			if(pStr)
				str_copy(aPicUrl, pStr, sizeof(aPicUrl));
			// 顺便取歌曲时长（毫秒）
			const json_value *pDur = json_object_get(pSong0, "duration");
			if(pDur)
				s_SongDurationMs = (int64_t)pDur->u.integer;
			}
			json_value_free(pJson);
		}
		{
			char aDiag[400];
			str_format(aDiag, sizeof(aDiag), "COVER detail json=%d pic=%s name=%s title=%s", pJson ? 1 : 0, aPicUrl[0] ? aPicUrl : "(empty)", aDetailName[0] ? aDetailName : "(none)", s_aCoverSong);
			AutoLog(aDiag);
		}

		// 拿到的封面如果不是当前这首（id 抓错/搜错），宁可不换图也别贴错专辑
		if(aDetailName[0] && s_aCoverSong[0])
		{
			char aWant[256] = "", aGot[256] = "";
			NormalizeLyricText(s_aCoverSong, aWant, sizeof(aWant));
			NormalizeLyricText(aDetailName, aGot, sizeof(aGot));
			// 只要两边的歌名互相都不包含，就当成抓错了 id（包含关系放宽到「(Live)」「Remix」这类后缀）
			if(aWant[0] && aGot[0] && str_find(aGot, aWant) == nullptr && str_find(aWant, aGot) == nullptr)
			{
				char aDiag[400];
				str_format(aDiag, sizeof(aDiag), "COVER id mismatch id=%s detail=%s title=%s", s_aCoverLastId, aDetailName, s_aCoverSong);
				AutoLog(aDiag);
				s_pCoverReq = nullptr;
				s_aCoverLastId[0] = 0;
				s_aCoverSongIdLast[0] = 0; // 允许重新抓，但 30 秒内不重试，别把接口打爆
				s_CoverRetryAt = time_get() + (int64_t)(time_freq() * 30);
				CoverFailed();
				return;
			}
		}
		s_pCoverReq = nullptr;
		if(!aPicUrl[0])
		{
			// detail 里没封面地址：可能是版权区/接口变了，退避重试
			CoverFailed();
			return;
		}
		// 加缩略图参数，下载小图
		char aUrl[600];
		str_format(aUrl, sizeof(aUrl), "%s?param=100y100", aPicUrl);
		s_pCoverReq = HttpGet(aUrl);
		s_pCoverReq->Timeout(CTimeout{10000, 0, 8192, 10});
		s_pCoverReq->WriteToMemory();
		s_pLyricHttp->Run(s_pCoverReq);
		s_CoverStage = 2;
		s_CoverReqStart = time_get();
	}
	else if(s_CoverStage == 2)
	{
		unsigned char *pImgData = nullptr;
		size_t ImgLen = 0;
		s_pCoverReq->Result(&pImgData, &ImgLen);
		if(pImgData && ImgLen > 0)
		{
			std::vector<uint8_t> vRgba;
			int ImgW = 0, ImgH = 0;
			if(WicImageToRgba(pImgData, ImgLen, vRgba, ImgW, ImgH) && ImgW > 0 && ImgH > 0)
			{
				if(ApplyCoverRgba(Graphics(), vRgba, ImgW, ImgH))
				{
					s_CoverTries = 0;
					// 新图已经显示：把「封面所属歌名」对齐到当前歌名。
					// 否则下面那段「换歌后旧图最多挂 3 秒」的清理逻辑会把它当成旧图卸掉，
					// 表现就是「闪一下 → 空白两三秒 → 又回来」。
					str_copy(s_aCoverSong, s_aLastTitle, sizeof(s_aCoverSong));
					s_CoverStaleAt = 0.0;
					// 存盘，下次同曲直接用缓存，不再依赖网络
					CoverCacheSave(Storage(), s_aCoverLastId, s_CoverCacheQQ, pImgData, ImgLen);
					char aDiag[160];
					str_format(aDiag, sizeof(aDiag), "COVER ok w=%d h=%d bytes=%d", ImgW, ImgH, (int)ImgLen);
					AutoLog(aDiag);
				}
				else
				{
					AutoLog("COVER apply FAILED");
					CoverFailed();
				}
			}
			else
			{
				char aDiag[160];
				str_format(aDiag, sizeof(aDiag), "COVER decode FAILED bytes=%d", (int)ImgLen);
				AutoLog(aDiag);
				CoverFailed();
			}
		}
		else
		{
			AutoLog("COVER download empty");
			CoverFailed();
		}
		s_pCoverReq = nullptr;
		s_CoverStage = 0;
	}
#endif
}

// 封面抓取失败：退避重试（2s、4s、6s…封顶 30s），不限总次数。
// 一首歌一直播下去就一直试，网络恢复/图床恢复后封面自己会出来。
void CMusicIsland::CoverFailed()
{
	s_CoverStage = 0;
	s_pCoverReq = nullptr;
	if(s_CoverDirectActive)
	{
		// 直连封面失败（图床 403/断网）：那份 key 是地址哈希，不能拿去走网易云 detail。
		// 先重试一次；连试两次还不行就放弃直连，交回原来的「歌名→搜索」链路兜底。
		s_CoverDirectActive = false;
		s_aCoverLastId[0] = 0;
		s_CoverTries++;
		if(s_CoverTries >= 2)
		{
			s_CoverTries = 0;
			// 判重标记也要清：否则下一首换了地址也触发不了，封面会一直停在上一张。
			// 但必须留退避，否则会变成「每帧重抓一次」的死循环（日志里一秒几十条）。
			s_aCoverUrlLast[0] = 0;
			s_CoverRetryAt = time_get() + (int64_t)(time_freq() * 5);
			str_copy(s_aLyricDiag, "COVER fallback search", sizeof(s_aLyricDiag));
			return;
		}
		s_aCoverUrlLast[0] = 0;
		s_CoverRetryAt = time_get() + (int64_t)(time_freq() * 2);
		str_copy(s_aLyricDiag, "COVER-RETRY-DIRECT", sizeof(s_aLyricDiag));
		return;
	}
	if(s_aCoverLastId[0] == 0)
		return;
	s_CoverTries++;
	// 前几次快一点，之后放慢，避免一直刷接口
	int DelaySec = 2 * s_CoverTries;
	if(DelaySec > 6)
		DelaySec = 6;
	if(s_CoverTries >= 8)
		DelaySec = 30;
	s_CoverRetryAt = time_get() + (int64_t)(time_freq() * DelaySec);
	str_copy(s_aCoverPendingId, s_aCoverLastId, sizeof(s_aCoverPendingId));
	str_copy(s_aCoverPendingName, s_aCoverSong, sizeof(s_aCoverPendingName));
	s_CoverPendingQQ = s_CoverCacheQQ;
	str_format(s_aLyricDiag, sizeof(s_aLyricDiag), "COVER-RETRY-%d", s_CoverTries);
}

// 每帧调用：推进抓取状态机 + 按进度找当前句
// 注意：即使关了「显示歌词」，这里也要跑——歌词搜索返回的 song id
// 是封面抓取的唯一来源，关掉歌词不该连带关掉封面。
static void UnescapeHtml(const char *pIn, char *pOut, size_t OutSize)
{
	size_t Out = 0;
	const char *p = pIn;
	while(*p && Out + 1 < OutSize)
	{
		if(*p == '&')
		{
			if(str_startswith(p, "&amp;"))
			{
				pOut[Out++] = '&';
				p += 5;
				continue;
			}
			if(str_startswith(p, "&lt;"))
			{
				pOut[Out++] = '<';
				p += 4;
				continue;
			}
			if(str_startswith(p, "&gt;"))
			{
				pOut[Out++] = '>';
				p += 4;
				continue;
			}
			if(str_startswith(p, "&quot;"))
			{
				pOut[Out++] = '"';
				p += 6;
				continue;
			}
			if(str_startswith(p, "&apos;") || str_startswith(p, "&#39;"))
			{
				pOut[Out++] = '\'';
				p += str_startswith(p, "&apos;") ? 6 : 5;
				continue;
			}
		}
		pOut[Out++] = *p++;
	}
	pOut[Out] = 0;
}

void CMusicIsland::UpdateLyricState(const char *pTitle, const char *pArtist, int ElapsedSec)
{
	if(!g_Config.m_ClIslandLyric && !g_Config.m_ClIslandNowPlaying && !g_Config.m_ClDynamicIsland)
		return;

	// 缓存/状态机的键用「歌名 - 歌手」：同名不同歌手的翻唱才不会互相覆盖
	char aKey[384];
	str_format(aKey, sizeof(aKey), "%s - %s", pTitle, pArtist);

	// 换歌：先看本地缓存（切回上一首不用再联网搜），没命中才发请求
	// 网易云被自动/手动重启时，歌词数据会被作废，但歌名没变；
	// 这时如果只比对歌名，会被误判成「这首已经抓过了」而不再抓，表现就是
	// 重启后同一首歌一直只有底部一行、没有两行歌词。清掉键让它重抓一次。
	if(pTitle[0] && str_comp(aKey, s_aLyricSong) == 0 && s_vLyricLines.empty() && s_vQrcLines.empty() &&
		s_LyricStage == 0 && s_pLyricReq == nullptr && !s_aCurLyric[0])
		s_aLyricSong[0] = 0;

	if(pTitle[0] && str_comp(aKey, s_aLyricSong) != 0)
	{
		s_vLyricLines.clear();
		s_vQrcLines.clear();
		s_QQSongId = 0;
		s_QQSearchNoArtist = false;
		s_bNeteaseFallback = false;
		s_aCurLyric[0] = 0;
		s_aLyricId[0] = 0;
		s_LyricStage = 0;
		if(s_pLyricReq)
		{
			s_pLyricReq->Abort();
			s_pLyricReq = nullptr;
		}
		str_copy(s_aLyricSong, aKey, sizeof(s_aLyricSong));
		str_copy(s_aLyricTitle, pTitle, sizeof(s_aLyricTitle));
		str_copy(s_aLyricArtist, pArtist, sizeof(s_aLyricArtist));

		bool Cached = false;
		for(const SLyricCacheEntry &Entry : s_vLyricCache)
		{
			if(str_comp(Entry.m_aTitle, aKey) != 0)
				continue;
			s_vLyricLines = Entry.m_vLines;
			str_copy(s_aLyricId, Entry.m_aId, sizeof(s_aLyricId));
			// 缓存里有 song id，顺手把封面也补上
			if(str_comp(s_aCoverLastId, Entry.m_aId) != 0)
			{
				str_copy(s_aCoverPendingId, Entry.m_aId, sizeof(s_aCoverPendingId));
				str_copy(s_aCoverPendingName, pTitle, sizeof(s_aCoverPendingName));
				s_CoverRetryAt = 0;
			}
			str_copy(s_aLyricDiag, "cache-hit", sizeof(s_aLyricDiag));
			Cached = true;
			break;
		}

		if(!Cached)
		{
			// 只用纯歌名去搜：带上「- 歌手」反而会让搜索跑偏
			if(s_bUseQQSource)
				LyricSearchQQ(pTitle);
			else
				LyricSearchRequest(pTitle);
			str_copy(s_aLyricDiag, "search-sent", sizeof(s_aLyricDiag));
		}
	}

	if(!pTitle[0])
		return;

	// 状态机：空闲→搜歌→取词
	if(s_LyricStage != 0 && s_pLyricReq)
	{
		if(s_pLyricReq->Done())
		{
			json_value *pJson = s_pLyricReq->ResultJson();
			if(s_LyricStage == 1)
			{
				if(pJson)
				{
					// 网易云搜索结果结构：{"result":{"songs":[...]}}
					const json_value *pResult = json_object_get(pJson, "result");
					const json_value *pSongs = pResult ? json_object_get(pResult, "songs") : nullptr;
					if(pSongs && json_array_length(pSongs) > 0)
					{
						// 歌名、歌手、时长三样全对上，才认作「同一首歌」。
						// 网易云没有这首歌时，搜索会返回一堆无关结果（实测搜「黑夜慢慢散开」
						// 回来的是《去流浪》），以前盲取第一条就会把别人的歌词贴上来，
						// 表现就是「每句都跟这首歌没关系」。
						const long long WantDur = (long long)s_SongDurationMs;
						char aWantTitle[256] = "";
						char aWantArtist[128] = "";
						NormalizeLyricText(s_aLyricTitle, aWantTitle, sizeof(aWantTitle));
						NormalizeLyricText(s_aLyricArtist, aWantArtist, sizeof(aWantArtist));

						long long BestId = 0;
						long long BestScore = -1;
						for(int i = 0; i < (int)json_array_length(pSongs); i++)
						{
							const json_value *pSong = json_array_get(pSongs, i);
							if(!pSong)
								continue;
							const json_value *pId = json_object_get(pSong, "id");
							const json_value *pName = json_object_get(pSong, "name");
							const json_value *pDt = json_object_get(pSong, "dt");
							const json_value *pArtists = json_object_get(pSong, "artists");
							if(!pId || !pName || pName->type != json_string)
								continue;

							char aName[256] = "";
							NormalizeLyricText(pName->u.string.ptr, aName, sizeof(aName));
							if(aWantTitle[0] && aName[0] && str_find(aName, aWantTitle) == nullptr && str_find(aWantTitle, aName) == nullptr)
								continue; // 歌名要能互相包含（去掉括号后缀、Live 之类的差别）

							if(aWantArtist[0])
							{
								char aArtist[128] = "";
								if(pArtists && json_array_length(pArtists) > 0)
								{
									const json_value *pA0 = json_array_get(pArtists, 0);
									const json_value *pAName = pA0 ? json_object_get(pA0, "name") : nullptr;
									if(pAName && pAName->type == json_string)
										NormalizeLyricText(pAName->u.string.ptr, aArtist, sizeof(aArtist));
								}
								if(!aArtist[0] || (str_find(aArtist, aWantArtist) == nullptr && str_find(aWantArtist, aArtist) == nullptr))
									continue; // 歌手对不上就是另一首歌（翻唱/同名曲）
							}

							const long long Id = (long long)pId->u.integer;
							const long long Dt = pDt ? (long long)pDt->u.integer : 0;
							long long Score = 10000;
							if(WantDur > 0 && Dt > 0)
							{
								const long long Diff = Dt > WantDur ? Dt - WantDur : WantDur - Dt;
								// 差 8 秒以上才算别的版本（现场版/翻唱时长差得比较多，别一刀切）
								if(Diff > 8000)
									continue;
								Score = Diff;
							}
							if(BestScore < 0 || Score < BestScore)
							{
								BestScore = Score;
								BestId = Id;
							}
						}
						if(BestId > 0)
						{
							// song id 可能超过 int 范围，直接读 json_int_t(64位) 字段
							str_format(s_aLyricId, sizeof(s_aLyricId), "%lld", BestId);
							s_pLyricReq = nullptr;
							LyricFetchRequest(s_aLyricId);
							// 触发封面抓取（在成员上下文里执行）
							str_copy(s_aCoverPendingId, s_aLyricId, sizeof(s_aCoverPendingId));
							str_copy(s_aCoverPendingName, s_aLyricTitle, sizeof(s_aCoverPendingName));
							str_copy(s_aLyricDiag, "fetch-sent", sizeof(s_aLyricDiag));
						}
						else
						{
							// 一首都对不上：宁可不出歌词，也不要贴别人的
							str_copy(s_aLyricDiag, "no-match", sizeof(s_aLyricDiag));
							s_LyricStage = 0;
							s_pLyricReq = nullptr;
						}
					}
					else
					{
						str_copy(s_aLyricDiag, "no-songs", sizeof(s_aLyricDiag));
						s_LyricStage = 0;
						s_pLyricReq = nullptr;
					}
				}
				else
				{
					str_copy(s_aLyricDiag, "search-json-null", sizeof(s_aLyricDiag));
					s_LyricStage = 0;
					s_pLyricReq = nullptr;
				}
			}
			else if(s_LyricStage == 2)
			{
				if(pJson)
				{
					const json_value *pLrc = json_object_get(pJson, "lrc");
					const json_value *pLyric = pLrc ? json_object_get(pLrc, "lyric") : nullptr;
					if(pLyric)
					{
						ParseLrc(json_string_get(pLyric), &s_vLyricLines);
						const json_value *pTlrc = json_object_get(pJson, "tlyric");
						const json_value *pTrans = pTlrc ? json_object_get(pTlrc, "lyric") : nullptr;
						if(pTrans && pTrans->type == json_string && pTrans->u.string.ptr && pTrans->u.string.length > 0)
						{
							std::vector<SLyricLine> vTrans;
							ParseLrc(pTrans->u.string.ptr, &vTrans);
							MergeLrcTranslations(&s_vLyricLines, vTrans);
						}
						str_format(s_aLyricDiag, sizeof(s_aLyricDiag), "GOTLRC-%d", (int)s_vLyricLines.size());

						// 歌词既然按 song id 取到了，封面就顺手用同一个 id 抓：
						// 有些歌 CDP 那一侧根本拿不到 id，只剩这条链可用。
						if(!s_CoverCacheQQ && s_aLyricId[0] && str_comp(s_aCoverLastId, s_aLyricId) != 0)
						{
							str_copy(s_aCoverPendingId, s_aLyricId, sizeof(s_aCoverPendingId));
							str_copy(s_aCoverPendingName, s_aLyricTitle, sizeof(s_aCoverPendingName));
							s_CoverRetryAt = 0;
						}

						// 写进缓存：同名覆盖，最多留 5 首
						SLyricCacheEntry Entry;
						str_copy(Entry.m_aTitle, s_aLyricSong, sizeof(Entry.m_aTitle));
						str_copy(Entry.m_aId, s_aLyricId, sizeof(Entry.m_aId));
						Entry.m_vLines = s_vLyricLines;
						bool Replaced = false;
						for(SLyricCacheEntry &Old : s_vLyricCache)
						{
							if(str_comp(Old.m_aTitle, Entry.m_aTitle) == 0)
							{
								Old = Entry;
								Replaced = true;
								break;
							}
						}
						if(!Replaced)
						{
							if(s_vLyricCache.size() >= 5)
								s_vLyricCache.erase(s_vLyricCache.begin());
							s_vLyricCache.push_back(Entry);
						}
					}
					else
						str_copy(s_aLyricDiag, "no-lyric-field", sizeof(s_aLyricDiag));
				}
				else
					str_copy(s_aLyricDiag, "fetch-json-null", sizeof(s_aLyricDiag));
				s_LyricStage = 0;
				s_pLyricReq = nullptr;
				}
				else if(s_LyricStage == 3)
				{
					// QQ 搜索结果：{"data":{"song":{"list":[{songmid,songname,interval,singer[]}]}}}
					if(pJson)
					{
						const json_value *pData = json_object_get(pJson, "data");
						const json_value *pSongObj = pData ? json_object_get(pData, "song") : nullptr;
						const json_value *pList = pSongObj ? json_object_get(pSongObj, "list") : nullptr;
						if(pList && json_array_length(pList) > 0)
						{
							const long long WantDur = (long long)s_SongDurationMs;
							char aWantTitle[256] = "";
							char aWantArtist[128] = "";
							NormalizeLyricText(s_aLyricTitle, aWantTitle, sizeof(aWantTitle));
							NormalizeLyricText(s_aLyricArtist, aWantArtist, sizeof(aWantArtist));

							char aBestMid[64] = "";
							char aBestAlbumMid[64] = "";
							int aBestSongId = -1;
							long long BestScore = -1;
							for(int i = 0; i < (int)json_array_length(pList); i++)
							{
								const json_value *pItem = json_array_get(pList, i);
								if(!pItem)
									continue;
								const json_value *pMid = json_object_get(pItem, "songmid");
								const json_value *pName = json_object_get(pItem, "songname");
								const json_value *pInterval = json_object_get(pItem, "interval");
								const json_value *pSinger = json_object_get(pItem, "singer");
								if(!pMid || pMid->type != json_string || !pName || pName->type != json_string)
									continue;

								char aName[256] = "";
								NormalizeLyricText(pName->u.string.ptr, aName, sizeof(aName));
								const bool bExact = aWantTitle[0] && str_comp(aName, aWantTitle) == 0;
								bool bClose = false;
								if(!bExact && aWantTitle[0] && aName[0])
								{
									// 「（春晚版）」「(Live)」这类版本后缀会让歌名对不上：
									// 退一步要求一方包含另一方，且短的那边不短于长的一半，防止「爱」这种词乱命中
									const int LenA = str_length(aName);
									const int LenW = str_length(aWantTitle);
									const char *pLong = LenA >= LenW ? aName : aWantTitle;
									const char *pShort = LenA >= LenW ? aWantTitle : aName;
									const int LenShort = std::min(LenA, LenW);
									if(LenShort >= 2 && LenShort * 2 >= (int)str_length(pLong) &&
										str_find(pLong, pShort) != nullptr)
										bClose = true;
								}
								if(!bExact && !bClose)
									continue;

								if(aWantArtist[0])
								{
									char aArtist[128] = "";
									if(pSinger && json_array_length(pSinger) > 0)
									{
										const json_value *pS0 = json_array_get(pSinger, 0);
										const json_value *pSName = pS0 ? json_object_get(pS0, "name") : nullptr;
										if(pSName && pSName->type == json_string)
											NormalizeLyricText(pSName->u.string.ptr, aArtist, sizeof(aArtist));
									}
									if(!aArtist[0] || (str_find(aArtist, aWantArtist) == nullptr && str_find(aWantArtist, aArtist) == nullptr))
										continue;
								}

								const long long IntervalSec = pInterval ? (long long)pInterval->u.integer : 0;
								long long Score = 10000;
								// 精确同名的优先；靠包含关系命中的加 1000 罚分，排在后面
								if(!bExact)
									Score = 11000;
								if(WantDur > 0 && IntervalSec > 0)
								{
									long long Diff = IntervalSec * 1000 - WantDur;
									if(Diff < 0)
										Diff = -Diff;
									if(Diff > 4000)
										continue;
									Score = Diff;
								}
								if(BestScore < 0 || Score < BestScore)
								{
									BestScore = Score;
									str_copy(aBestMid, pMid->u.string.ptr, sizeof(aBestMid));
									// 顺手记下 albummid，封面靠它拼地址
									const json_value *pAlbum = json_object_get(pItem, "albummid");
									if(pAlbum && pAlbum->type == json_string)
										str_copy(aBestAlbumMid, pAlbum->u.string.ptr, sizeof(aBestAlbumMid));
									// 数字 songid 是 QRC 逐字歌词的唯一钥匙
									const json_value *pSongId = json_object_get(pItem, "songid");
									if(pSongId && pSongId->type == json_integer)
										aBestSongId = (int)pSongId->u.integer;
									else
										aBestSongId = -1;
								}
							}
							if(aBestMid[0])
							{
								str_copy(s_aQQMid, aBestMid, sizeof(s_aQQMid));
								str_copy(s_aQQAlbumMid, aBestAlbumMid, sizeof(s_aQQAlbumMid));
								str_copy(s_aLyricId, aBestMid, sizeof(s_aLyricId));
								s_pLyricReq = nullptr;
								s_QQSongId = aBestSongId;
								// 先拿 QRC（逐字）；拿不到再退逐行 LRC
								if(s_QQSongId > 0)
								{
									LyricFetchQrc(s_QQSongId);
									str_copy(s_aLyricDiag, "qrc-fetch", sizeof(s_aLyricDiag));
								}
								else
								{
									LyricFetchQQ(aBestMid);
									str_copy(s_aLyricDiag, "qq-fetch", sizeof(s_aLyricDiag));
								}
							}
							else
							{
								// 带歌手搜也没匹上：回退成只搜歌名再试一次，还不中才放弃
								if(!s_QQSearchNoArtist)
								{
									s_QQSearchNoArtist = true;
									s_pLyricReq = nullptr;
									LyricSearchQQ(s_aLyricTitle);
									str_copy(s_aLyricDiag, "qq-retry-plain", sizeof(s_aLyricDiag));
								}
								else
								{
									str_copy(s_aLyricDiag, "qq-no-match", sizeof(s_aLyricDiag));
									StartFallback163();
								}
							}
						}
						else
						{
							if(!s_QQSearchNoArtist)
							{
								s_QQSearchNoArtist = true;
								s_pLyricReq = nullptr;
								LyricSearchQQ(s_aLyricTitle);
								str_copy(s_aLyricDiag, "qq-retry-plain", sizeof(s_aLyricDiag));
							}
							else
							{
								str_copy(s_aLyricDiag, "qq-no-songs", sizeof(s_aLyricDiag));
								StartFallback163();
							}
						}
					}
					else
					{
						str_copy(s_aLyricDiag, "qq-json-null", sizeof(s_aLyricDiag));
						StartFallback163();
					}
				}
				else if(s_LyricStage == 5)
				{
					// QRC：返回 XML，里面一段 CDATA 十六进制密文；
					// 先按 QQ 私有 3DES 解出 zlib 流，再解压成 QRC 逐字歌词 XML。
					bool Ok = false;
					unsigned char *pData = nullptr;
					size_t DataLen = 0;
					s_pLyricReq->Result(&pData, &DataLen);
					if(pData && DataLen > 0)
					{
						std::string Xml((const char *)pData, DataLen);
						// 响应里可能有好几段 <content><![CDATA[hex]]></content>，
						// 逐个试，取第一个能解开并解析成功的（通常是原词那一段）
						for(const char *pSearch = Xml.c_str(); pSearch;)
						{
							const char *pCdata = strstr(pSearch, "<![CDATA[");
							if(!pCdata)
								break;
							const char *pCdataEnd = strstr(pCdata, "]]>");
							if(!pCdataEnd)
								break;
							pSearch = pCdataEnd + 3;
							if(pCdataEnd <= pCdata + 9)
								continue;
							const std::string Hex(pCdata + 9, pCdataEnd);
							std::string QrcXml;
							std::vector<SQrcLine> Lines;
							if(!QrcDecryptHexToXml(Hex, &QrcXml) || !QrcParseXml(QrcXml.c_str(), &Lines) || Lines.empty())
								continue;
							s_vQrcLines = Lines;
							s_vLyricLines.clear();
							for(const SQrcLine &Line : s_vQrcLines)
							{
								SLyricLine L = {};
								L.m_TimeMs = Line.m_StartMs;
								str_copy(L.m_aText, Line.m_Text.c_str(), sizeof(L.m_aText));
								s_vLyricLines.push_back(L);
							}
							Ok = true;
							str_format(s_aLyricDiag, sizeof(s_aLyricDiag), "QRC-%d行", (int)s_vQrcLines.size());
							break;
						}
					}
					if(Ok)
					{
						s_pLyricReq = nullptr;
						s_LyricStage = 0;
						if(s_aQQAlbumMid[0])
							StartCoverFetchQQ(s_aQQAlbumMid);
						else if(s_aLyricId[0] && str_comp(s_aCoverLastId, s_aLyricId) != 0)
						{
							str_copy(s_aCoverPendingId, s_aLyricId, sizeof(s_aCoverPendingId));
							str_copy(s_aCoverPendingName, s_aLyricTitle, sizeof(s_aCoverPendingName));
							s_CoverRetryAt = 0;
						}
					}
					else
					{
						// QRC 拿不到/解密失败：退回逐行 LRC，宁可只显示整行也不空着
						str_copy(s_aLyricDiag, "qrc-fail", sizeof(s_aLyricDiag));
						s_pLyricReq = nullptr;
						if(s_aQQMid[0])
							LyricFetchQQ(s_aQQMid);
						else
							StartFallback163();
					}
				}
				else if(s_LyricStage == 4)
				{
					// QQ 歌词：{"lyric":"[ti:..]\n[00:12.34]...."}，HTML 实体要先还原
					bool Ok = false;
					if(pJson)
					{
						const json_value *pLyric = json_object_get(pJson, "lyric");
						if(pLyric && pLyric->type == json_string)
						{
							char aText[8192];
							UnescapeHtml(pLyric->u.string.ptr, aText, sizeof(aText));
							std::vector<SLyricLine> Lines;
							ParseLrc(aText, &Lines);
							if(!Lines.empty())
							{
								s_vLyricLines = Lines;
								Ok = true;
							}
							else
								str_copy(s_aLyricDiag, "qq-no-lyric", sizeof(s_aLyricDiag));
						}
						else
							str_copy(s_aLyricDiag, "qq-fetch-null", sizeof(s_aLyricDiag));
					}
					else
						str_copy(s_aLyricDiag, "qq-fetch-null", sizeof(s_aLyricDiag));
					if(Ok)
					{
						str_format(s_aLyricDiag, sizeof(s_aLyricDiag), "QQLRC-%d", (int)s_vLyricLines.size());
						// 缓存：同名覆盖，最多留 5 首
						SLyricCacheEntry Entry;
						str_copy(Entry.m_aTitle, s_aLyricSong, sizeof(Entry.m_aTitle));
						str_copy(Entry.m_aId, s_aLyricId, sizeof(Entry.m_aId));
						Entry.m_vLines = s_vLyricLines;
						bool Replaced = false;
						for(SLyricCacheEntry &Old : s_vLyricCache)
						{
							if(str_comp(Old.m_aTitle, Entry.m_aTitle) == 0)
							{
								Old = Entry;
								Replaced = true;
								break;
							}
						}
						if(!Replaced)
						{
							if(s_vLyricCache.size() >= 5)
								s_vLyricCache.erase(s_vLyricCache.begin());
							s_vLyricCache.push_back(Entry);
						}
					}
					// 歌词到手后顺手用记下的 albummid 去抓封面（网易云那边搜不到这首歌）
					if(s_aQQAlbumMid[0])
						StartCoverFetchQQ(s_aQQAlbumMid);
					s_pLyricReq = nullptr;
					if(Ok)
						s_LyricStage = 0;
					else
						StartFallback163(); // QQ 库里这首没有词，最后再试一次网易云
				}
			// ResultJson 每次都会新建一棵树，必须释放，否则换歌越多内存涨越多
			if(pJson)
				json_value_free(pJson);
		}
		else if(time_get() - s_LyricReqStart > time_freq() * 15)
		{
			// 超时
			str_copy(s_aLyricDiag, "TIMEOUT", sizeof(s_aLyricDiag));
			if(s_pLyricReq)
				s_pLyricReq->Abort();
			StartFallback163();
		}
	}

	// 按进度（毫秒）找当前句
	if(!s_vLyricLines.empty())
	{
		const int NowMs = ElapsedSec * 1000;
		const char *pFound = "";
		for(const SLyricLine &Line : s_vLyricLines)
		{
			if(Line.m_TimeMs <= NowMs)
				pFound = Line.m_aText;
			else
				break;
		}
		str_copy(s_aCurLyric, pFound, sizeof(s_aCurLyric));
	}
}


// ---- 按 H 弹出的网易云迷你播放器（鼠标可点按钮控制播放）----
static bool s_MusicPlayerOpen = false;
static bool s_HWasDown = false;



// 用 Windows 媒体键控制网易云（实测 keybd_event 有效，WM_APPCOMMAND 无效）
// Vk: VK_MEDIA_NEXT_TRACK=0xB0 PREV=0xB1 PLAY_PAUSE=0xB3
static void SendMediaCommand(unsigned char Vk)
{
#if defined(CONF_FAMILY_WINDOWS)
	keybd_event(Vk, 0, 0, 0);
	keybd_event(Vk, 0, KEYEVENTF_KEYUP, 0);
#else
	(void)Vk;
#endif
}

// 取系统绝对鼠标位置，转换到 HUD 逻辑坐标（300 高）。
// 游戏中 Ui()->MousePos() 不更新，必须用 NativeMousePos。
vec2 CMusicIsland::IslandMousePos(float Width, float Height)
{
	const vec2 Native = Input()->NativeMousePos();
	const vec2 Win = vec2(Graphics()->WindowWidth(), Graphics()->WindowHeight());
	return vec2(Native.x / Win.x * Width, Native.y / Win.y * Height);
}

// 抗锯齿胶囊底图（定义在文件后面，先声明）
static void DrawCapsuleAA(IGraphics *pGfx, float x, float y, float w, float h, const ColorRGBA &Color);

// ---- 光斑辉光（Bloom 的轻量替代）----
// 真正的 Bloom 要把画面渲进离屏 FBO 再做模糊，代价是一整次全屏读写 + 一条可切换的质量档位。
// 这里只做「元素级辉光」：一张 128x128 的径向衰减贴图，alpha=(1-d)^2，中心 1、边缘 0，
// 用加法叠在深色底上，一个 quad 就完事，不碰渲染管线，也不会影响其他 UI。
// 只往深色底（卡片、封面周围）上叠；叠在亮背景或白字上会过曝。
static IGraphics::CTextureHandle s_GlowSoftTex;
static bool s_GlowSoftTried = false;

static void EnsureGlowSoft(IGraphics *pGfx)
{
	if(s_GlowSoftTried)
		return;
	s_GlowSoftTried = true;
	const int N = 128;
	CImageInfo Image;
	Image.m_Width = N;
	Image.m_Height = N;
	Image.m_Format = CImageInfo::FORMAT_RGBA;
	Image.Allocate();
	uint8_t *pData = Image.m_pData;
	for(int y = 0; y < N; y++)
		for(int x = 0; x < N; x++)
		{
			const float dx = (x + 0.5f) / N * 2.0f - 1.0f;
			const float dy = (y + 0.5f) / N * 2.0f - 1.0f;
			const float d = sqrtf(dx * dx + dy * dy);
			const float a = std::clamp(1.0f - d, 0.0f, 1.0f);
			uint8_t *p = pData + ((size_t)y * N + x) * 4;
			p[0] = 255;
			p[1] = 255;
			p[2] = 255;
			p[3] = (uint8_t)(a * a * 255.0f + 0.5f);
		}
	s_GlowSoftTex = pGfx->LoadTextureRawMove(Image, 0);
}

static void DrawSoftGlow(IGraphics *pGfx, const ColorRGBA &Color, float x, float y, float w, float h)
{
	EnsureGlowSoft(pGfx);
	if(!s_GlowSoftTex.IsValid())
		return;
	pGfx->WrapClamp();
	pGfx->TextureSet(s_GlowSoftTex);
	pGfx->BlendAdditive();
	pGfx->QuadsBegin();
	pGfx->SetColor(Color.r, Color.g, Color.b, Color.a);
	const IGraphics::CQuadItem Quad(x, y, w, h);
	pGfx->QuadsDrawTL(&Quad, 1);
	pGfx->QuadsEnd();
	pGfx->BlendNormal();
	pGfx->WrapNormal();
}

// 画一个圆形图标按钮，返回是否被点击。bAccent=播放键用网易云红高亮
// 画一个圆形图标按钮，返回是否被点击。
// bAccent=播放键：用低饱和红（#C8343A 一类），不做亮红。
// 悬停/按下都带 0.12s 缓动，图标按字形光学中心微调。
bool CMusicIsland::DrawMusicButton(float Width, float Height, float X, float Y, float W, float H, const char *pIcon, bool Clicked, bool bAccent, float Alpha)
{
	static int s_aCallCount = 0;
	static float s_aHover[8] = {0.0f};
	static float s_aPress[8] = {0.0f};
	const int Slot = s_aCallCount % 3;
	s_aCallCount++;

	const vec2 Mouse = IslandMousePos(Width, Height);
	const bool Hovered = Mouse.x >= X && Mouse.x <= X + W && Mouse.y >= Y && Mouse.y <= Y + H;
	const bool Down = Input()->KeyIsPressed(KEY_MOUSE_1) && Hovered;
	const float Step = Client()->RenderFrameTime() / 0.12f;
	s_aHover[Slot] = Hovered ? std::min(1.0f, s_aHover[Slot] + Step) : std::max(0.0f, s_aHover[Slot] - Step);
	s_aPress[Slot] = Down ? std::min(1.0f, s_aPress[Slot] + Step) : std::max(0.0f, s_aPress[Slot] - Step);
	const float Hov = s_aHover[Slot];
	const float Prs = s_aPress[Slot];

	ColorRGBA Bg;
	if(bAccent)
	{
		Bg = ColorRGBA(0.78f + 0.10f * Hov, 0.20f + 0.04f * Hov, 0.23f + 0.04f * Hov, (0.92f - 0.10f * Prs) * Alpha);
	}
	else
	{
		const float Grey = 0.12f + 0.10f * Hov;
		Bg = ColorRGBA(Grey, Grey, Grey + 0.01f, (0.84f + 0.12f * Hov - 0.16f * Prs) * Alpha);
	}
	DrawCapsuleAA(Graphics(), X, Y, W, H, Bg);
	DrawCapsuleAA(Graphics(), X + 0.5f, Y + 0.5f, W - 1.0f, H - 1.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.05f * Alpha));

	TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
	float IcoDx = 0.0f;
	if(str_comp(pIcon, FontIcon::PLAY) == 0)
		IcoDx = 0.4f * H / 14.0f;
	else if(str_comp(pIcon, FontIcon::BACKWARD_STEP) == 0)
		IcoDx = 0.2f * H / 14.0f;
	else if(str_comp(pIcon, FontIcon::FORWARD_STEP) == 0)
		IcoDx = -0.2f * H / 14.0f;
	const float IcoDy = 0.6f * Prs;

	const float IconSize = H * 0.55f;
	const float Tw = TextRender()->TextWidth(IconSize, pIcon, -1, -1.0f);
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, (0.94f + 0.06f * Hov) * Alpha);
	// 原来这里是 -1.0：字形按字体 baseline 排，图标整体看着偏上；+0.6 又偏下了一点，取 0.0
	TextRender()->Text(X + (W - Tw) / 2.0f + IcoDx, Y + (H - IconSize) / 2.0f + IcoDy, IconSize, pIcon, -1.0f);
	TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
	return Hovered && Clicked;
}

// 灵动岛展开进度（0=顶部信息条，1=下滑后的音乐控制条）
bool g_MusicPlayerActive = false; // controls.cpp uses this to freeze game input
static float s_IslandAnimT = 0.0f;  // 线性时间参数 0..1
static float s_IslandExpand = 0.0f; // 缓动后的实际进度
static bool s_bSpaceToggle = false; // 展开态空格请求：下一帧 Render 里执行播放/暂停
// ⑦ 折叠态「信息条 ↔ 歌曲卡」过渡参数（2 秒防抖）
static float s_SongAnimT = 0.0f;
static bool s_bSongTarget = false;
static double s_SongSeenAt = 0.0;
static double s_SongLostAt = 0.0;
// ⑤ 别人 /swap 我的小胶囊：谁 + 截止时间
static char s_aSwapFrom[64] = "";
static double s_aSwapUntil = 0.0;
// ⑤b 对方取消换位后的提示胶囊：谁 + 消失时间
static char s_aSwapCancelFrom[64] = "";
static double s_aSwapCancelUntil = 0.0;
// 自动化功能快捷键按下后，左边弹出的「开 / 关」提示
static char s_aAutoToastText[128] = "";
static bool s_AutoToastOn = true;
static double s_AutoToastUntil = 0.0;

// time_get() 返回的是纳秒计数，不是秒；这里统一换成秒单位的时钟，
// 否则 30 秒倒计时会按 30 纳秒算，弹出后一帧就消失。
static double IslandNowSec() { return (double)time_get() / (double)time_freq(); }

void MusicIslandNotifyFeatureToggle(const char *pLabel, bool On)
{
	if(pLabel == nullptr || pLabel[0] == 0)
		return;
	str_format(s_aAutoToastText, sizeof(s_aAutoToastText), "%s %s", pLabel, On ? "已开启" : "已关闭");
	s_AutoToastOn = On;
	s_AutoToastUntil = IslandNowSec() + 2.0;
}

// 服务端消息里的名字常带前导「*** 」和颜色控制字节（渲染成方框），
// 显示前先洗一遍：去掉前导星号/空格、丢掉控制字符，只留能看的部分。
static std::string SanitizeSwapName(const char *pName)
{
	std::string Out;
	if(!pName)
		return Out;
	const char *p = pName;
	while(*p == '*' || *p == ' ')
		p++;
	for(; *p; p++)
	{
		const unsigned char c = (unsigned char)*p;
		// 只丢 C0 控制字符；0x80 以上是 UTF-8 中文的后续字节，丢了名字就变成一排方块
		if(c < 0x20 || c == 0x7F)
			continue;
		Out.push_back(*p);
	}
	return Out;
}


void MusicIslandNotifySwap(const char *pFromName, int Seconds)
{
	if(!pFromName || !pFromName[0] || Seconds <= 0)
		return;
	str_copy(s_aSwapFrom, SanitizeSwapName(pFromName).c_str(), sizeof(s_aSwapFrom));
	s_aSwapUntil = IslandNowSec() + Seconds;
	// 来了新的换位请求，旧的「已取消」提示就没意义了
	s_aSwapCancelFrom[0] = 0;
}

// 对方 /cancelswap：把倒计时胶囊立刻收掉，换成一条「取消了」的提示，
// 否则请求胶囊会一直倒数到时间结束，看着像还能换。
void MusicIslandNotifySwapCancel(const char *pFromName)
{
	if(!pFromName || !pFromName[0])
		return;
	str_copy(s_aSwapCancelFrom, SanitizeSwapName(pFromName).c_str(), sizeof(s_aSwapCancelFrom));
	s_aSwapCancelUntil = IslandNowSec() + 4.0;
	s_aSwapFrom[0] = 0;
	s_aSwapUntil = 0.0;
}

// 小胶囊绘制：两种提示共用一个样式，只换左侧竖条颜色和文字色，保证视觉一致。
// 自由函数里没有 CComponent 的 TextRender()，所以把 ITextRender 传进来。
static void DrawSwapCapsule(IGraphics *pGraphics, ITextRender *pTextRender, float X, float Y, const char *pText, ColorRGBA BarColor, ColorRGBA TextColor, float Alpha){
	const float Size = 6.0f;
	const float TextW = pTextRender->TextWidth(Size, pText, -1, -1.0f);
	const float PopH = 17.0f;
	const float PopW = TextW + 20.0f;
	DrawCapsuleAA(pGraphics, X, Y, PopW, PopH, ColorRGBA(0.08f, 0.08f, 0.09f, 0.72f * Alpha));
	DrawCapsuleAA(pGraphics, X + 0.5f, Y + 0.5f, PopW - 1.0f, PopH - 1.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.05f * Alpha));
	pGraphics->DrawRect(X + 6.0f, Y + 4.0f, 2.0f, PopH - 8.0f, ColorRGBA(BarColor.r, BarColor.g, BarColor.b, BarColor.a * Alpha), IGraphics::CORNER_ALL, 1.0f);
	pTextRender->TextColor(TextColor.r, TextColor.g, TextColor.b, Alpha);
	pTextRender->Text(X + 12.0f, Y + (PopH - Size) / 2.0f - 1.0f, Size, pText, -1.0f);
	pTextRender->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
}

void CMusicIsland::RenderSwapPopup(float Width, float Height)
{
	// 贴在聊天区上方一点，不压聊天字
	const float X = 10.0f;
	const float Y = Height - 205.0f;

	// 自动化功能快捷键按下后的开关提示：屏幕左边一条独立的小胶囊，2 秒后自己淡出
	if(s_aAutoToastText[0] != 0)
	{
		const double Remaining = s_AutoToastUntil - IslandNowSec();
		if(Remaining <= 0.0)
			s_aAutoToastText[0] = 0;
		else
		{
			const float A = Remaining < 0.6 ? (float)(Remaining / 0.6) : 1.0f;
			const bool bOn = s_AutoToastOn;
			const ColorRGBA Bar = bOn ? ColorRGBA(0.30f, 0.85f, 0.55f, 1.0f) : ColorRGBA(0.62f, 0.64f, 0.70f, 1.0f);
			const ColorRGBA Txt = bOn ? ColorRGBA(0.82f, 1.0f, 0.88f, 1.0f) : ColorRGBA(0.88f, 0.90f, 0.95f, 1.0f);
			DrawSwapCapsule(Graphics(), TextRender(), X, Y - 22.0f, s_aAutoToastText, Bar, Txt, A);
		}
	}

	if(s_aSwapCancelFrom[0] != 0)
	{
		const double Remaining = s_aSwapCancelUntil - IslandNowSec();
		if(Remaining <= 0.0)
			s_aSwapCancelFrom[0] = 0;
		else
		{
			char aBuf[160];
			str_format(aBuf, sizeof(aBuf), "%s 取消了换位", s_aSwapCancelFrom);
			// 最后一秒淡出
			const float A = Remaining < 1.0 ? (float)Remaining : 1.0f;
			DrawSwapCapsule(Graphics(), TextRender(), X, Y, aBuf, ColorRGBA(0.95f, 0.62f, 0.20f, 1.0f), ColorRGBA(1.0f, 0.92f, 0.80f, 1.0f), A);
		}
	}

	if(s_aSwapFrom[0] == 0)
		return;
	const double Remaining = s_aSwapUntil - IslandNowSec();
	if(Remaining <= 0.0)
	{
		s_aSwapFrom[0] = 0;
		return;
	}
	char aBuf[160];
	str_format(aBuf, sizeof(aBuf), "%s 想和你换位 · %d 秒", s_aSwapFrom, (int)Remaining + 1);
	// 最后一秒淡出
	const float A = Remaining < 1.0 ? (float)Remaining : 1.0f;
	// 左边一条低饱和红竖条，一眼分清「这是提示，不是聊天」
	DrawSwapCapsule(Graphics(), TextRender(), X, Y, aBuf, ColorRGBA(0.90f, 0.28f, 0.30f, 1.0f), ColorRGBA(1.0f, 0.90f, 0.90f, 1.0f), A);
}

void CMusicIsland::UpdateOpenState()
{
	// 自动化功能每帧轮询（被勾住 / 长按 shift / 好友进服问候）
	UpdateAutoFeatures();

	// 不在游戏里（菜单/断线/退出）就强制收起，否则鼠标一直锁在 HUD 上，
	// 菜单点不动、也回不到相对鼠标模式。
	const int State = Client()->State();
	if((State != IClient::STATE_ONLINE && State != IClient::STATE_DEMOPLAYBACK) && s_MusicPlayerOpen)
		ForceClose();

	// 开关键边沿切换：按下时解锁鼠标，收起时锁回游戏
	// 键位来自 cl_dynamic_island_key（设置里「其他 → 灵动岛 → 开关键」可改）；
	// 收到 0（解绑）、鼠标/手柄键、越界值时一律退回 H，避免误触一直弹岛屿。
	// 正在聊天/打字/开菜单时不吃这个键 —— 这时候它是字，不是快捷键
	const int IslandKey = (g_Config.m_ClDynamicIslandKey > KEY_FIRST && g_Config.m_ClDynamicIslandKey < KEY_MOUSE_1) ?
		g_Config.m_ClDynamicIslandKey :
		KEY_H;
	const bool bTyping = GameClient()->m_Chat.IsActive() ||
		GameClient()->m_GameConsole.IsActive() ||
		GameClient()->m_Menus.IsActive();
	const bool HDown = bTyping ? false : Input()->KeyIsPressed(IslandKey);
	if(HDown && !s_HWasDown)
		SetOpen(!s_MusicPlayerOpen);
	s_HWasDown = HDown;

	// ESC 先收起卡面：卡展开时把这次 ESC 吃掉，不然会同时弹出游戏菜单，
	// 菜单和卡面叠在一起就是之前的错位 bug。HUD 在 menus 之前渲染，所以这里
	// ConsumeHotkey 能抢在菜单判断之前把热键清掉。
	if(s_MusicPlayerOpen && !bTyping && Ui()->ConsumeHotkey(CUi::HOTKEY_ESCAPE))
		SetOpen(false);

	// ② 展开时按空格 = 播放/暂停。卡面打开时 controls.cpp 已经把跳跃等游戏输入
	// 冻住了（g_MusicPlayerActive），所以这里吃掉空格不会顺带让人跳一下。
	static bool s_SpaceWasDown = false;
	const bool SpaceDown = (s_MusicPlayerOpen && !bTyping) ? Input()->KeyIsPressed(KEY_SPACE) : false;
	if(SpaceDown && !s_SpaceWasDown)
		s_bSpaceToggle = true;
	s_SpaceWasDown = SpaceDown;

	// 歌词微调：跨进程读 SMTC 位置必然带 0.1~0.3 秒误差，
	// 用 [ / ] 各挪 100ms（按住 Shift 挪 500ms），调好一次存进 cfg
	if(!bTyping)
	{
		static bool s_LyricTrimWasDown[2] = {false, false};
		const bool LeftDown = Input()->KeyIsPressed(KEY_LEFTBRACKET);
		const bool RightDown = Input()->KeyIsPressed(KEY_RIGHTBRACKET);
		const bool ShiftDown = Input()->KeyIsPressed(KEY_LSHIFT) || Input()->KeyIsPressed(KEY_RSHIFT);
		const int Step = ShiftDown ? 500 : 100;
		if(LeftDown && !s_LyricTrimWasDown[0])
			g_Config.m_ClIslandLyricOffsetMs = std::min(5000, g_Config.m_ClIslandLyricOffsetMs + Step); // [ = 歌词提前
		if(RightDown && !s_LyricTrimWasDown[1])
			g_Config.m_ClIslandLyricOffsetMs = std::max(-5000, g_Config.m_ClIslandLyricOffsetMs - Step); // ] = 歌词延后
		s_LyricTrimWasDown[0] = LeftDown;
		s_LyricTrimWasDown[1] = RightDown;
	}

	// 时间参数线性推进（约 0.35 秒走完），再映射成缓动曲线
	const float Target = s_MusicPlayerOpen ? 1.0f : 0.0f;
	const float Step = Client()->RenderFrameTime() / 0.35f;
	if(s_IslandAnimT < Target)
		s_IslandAnimT = std::min(s_IslandAnimT + Step, Target);
	else if(s_IslandAnimT > Target)
		s_IslandAnimT = std::max(s_IslandAnimT - Step, Target);
	const float T = s_IslandAnimT;
	// 展开 ease-out（先快后慢），收起 ease-in（先慢后快）
	s_IslandExpand = s_MusicPlayerOpen ? (1.0f - (1.0f - T) * (1.0f - T) * (1.0f - T)) : (T * T * T);
}

// 引擎的 DrawRect 圆角是硬边：圆角只是几段直线折出来的多边形，也没有像素羽化，
// 半径一大（胶囊半径 27）就一眼能看见锯齿。这里自己算「到胶囊边界的距离」，
// 按 1 像素宽度做羽化，生成一张带 alpha 的胶囊底图，再当纹理铺上去；
// 纹理是 GL_LINEAR 采样的，边缘自然就平滑了。
static const int MAX_CAPSULE_CACHE = 8;
static IGraphics::CTextureHandle s_aCapsuleTex[MAX_CAPSULE_CACHE];
static int s_aCapsuleW[MAX_CAPSULE_CACHE];
static int s_aCapsuleH[MAX_CAPSULE_CACHE];
// 贴图底色：quad.frag 是 TexColor * QuadColor，底色 0 的话不管传什么颜色都画成黑。
// 纯黑的胶囊（岛体、深色底）保持 0，渲染结果和以前逐像素一致；有色的一律用白底。
static bool s_aCapsuleWhite[MAX_CAPSULE_CACHE];
static int s_CapsuleNextSlot = 0;

static void DrawCapsuleAA(IGraphics *pGfx, float x, float y, float w, float h, const ColorRGBA &Color)
{
	const int W = (int)roundf(w);
	const int H = (int)roundf(h);
	if(W < 4 || H < 4)
	{
		pGfx->DrawRect(x, y, w, h, Color, IGraphics::CORNER_ALL, h / 2.0f);
		return;
	}

	// HUD 是 300 高的虚拟坐标系，1 个单位 = 屏幕高度 / 300 个真实像素。
	// 纹理必须按「真实像素」密度生成，否则会被放大 3 倍多，变成一团糊。
	const float PixelScale = pGfx->ScreenHeight() / 300.0f;
	// 8 像素量化：展开动画里高度每帧都在变，量化后只在跨档时重建纹理，避免每帧重建+上传
	const int TexW = std::min(((int)roundf(w * PixelScale) + 7) / 8 * 8, 4096);
	const int TexH = std::min(((int)roundf(h * PixelScale) + 7) / 8 * 8, 2048);
	if(TexW < 8 || TexH < 8)
	{
		pGfx->DrawRect(x, y, w, h, Color, IGraphics::CORNER_ALL, h / 2.0f);
		return;
	}

	// 颜色不是纯黑就必须用白底贴图，否则 FragClr = TexColor*QuadColor 会把颜色乘成黑
	const bool WhiteTex = Color.r > 0.02f || Color.g > 0.02f || Color.b > 0.02f;

	// 按尺寸找缓存槽（按钮 16px 和胶囊 232x55 会同时用到，不能来回重建）
	int Found = -1;
	for(int i = 0; i < MAX_CAPSULE_CACHE; i++)
	{
		if(s_aCapsuleTex[i].IsValid() && s_aCapsuleW[i] == TexW && s_aCapsuleH[i] == TexH && s_aCapsuleWhite[i] == WhiteTex)
		{
			Found = i;
			break;
		}
	}
	if(Found < 0)
	{
		Found = s_CapsuleNextSlot;
		s_CapsuleNextSlot = (s_CapsuleNextSlot + 1) % MAX_CAPSULE_CACHE;
		if(s_aCapsuleTex[Found].IsValid())
			pGfx->UnloadTexture(&s_aCapsuleTex[Found]);

		CImageInfo Img;
		Img.m_Width = TexW;
		Img.m_Height = TexH;
		Img.m_Format = CImageInfo::FORMAT_RGBA;
		Img.Allocate();

		uint8_t *pData = Img.m_pData;
		const float R = TexH / 2.0f;
		const float CxL = R;
		const float CxR = TexW - R;
		const float Cy = TexH / 2.0f;
		for(int py = 0; py < TexH; py++)
		{
			for(int px = 0; px < TexW; px++)
			{
				const float fx = px + 0.5f;
				const float fy = py + 0.5f;
				float d; // 到边界的距离，内部为负、外部为正
				if(fx > CxL && fx < CxR)
				{
					d = fabsf(fy - Cy) - R;
				}
				else
				{
					const float cx = fx < CxL ? CxL : CxR;
					const float dx = fx - cx;
					const float dy = fy - Cy;
					d = sqrtf(dx * dx + dy * dy) - R;
				}
				// 羽化宽度固定 1 个真实像素：边缘正好是屏幕上 1px 的过渡
				const float a = std::clamp(0.5f - d, 0.0f, 1.0f);
				const int i = (py * TexW + px) * 4;
				const uint8_t Base = WhiteTex ? 255 : 0;
				pData[i + 0] = Base;
				pData[i + 1] = Base;
				pData[i + 2] = Base;
				pData[i + 3] = (uint8_t)(a * 255.0f + 0.5f);
			}
		}
		s_aCapsuleTex[Found] = pGfx->LoadTextureRawMove(Img, 0);
		s_aCapsuleW[Found] = TexW;
		s_aCapsuleH[Found] = TexH;
		s_aCapsuleWhite[Found] = WhiteTex;
	}

	if(!s_aCapsuleTex[Found].IsValid())
	{
		pGfx->DrawRect(x, y, w, h, Color, IGraphics::CORNER_ALL, h / 2.0f);
		return;
	}

	pGfx->WrapClamp();
	pGfx->TextureSet(s_aCapsuleTex[Found]);
	pGfx->BlendNormal();
	pGfx->QuadsBegin();
	pGfx->SetColor(Color.r, Color.g, Color.b, Color.a);
	const IGraphics::CQuadItem Quad(x, y, w, h);
	pGfx->QuadsDrawTL(&Quad, 1);
	pGfx->QuadsEnd();
	pGfx->WrapNormal();
}

static float s_IslandRightEdge = 0.0f;

float CMusicIsland::IslandRightEdge()
{
	return s_IslandRightEdge;
}

// ---- 逐字歌词的柔和渲染 ----
// 原来的画法是「算已唱字节数 -> 截断 -> 整段一次性加亮」，字与字交界是硬跳，
// 看上去一格一格亮。这里改成每个字按自己的时间窗淡入：亮度用 smoothstep 连续过渡，
// 伪加粗的层数和偏移量也跟着亮度走，推进的就是一条平滑的光带，而不是一堆台阶。
static void LyricSplitChars(const std::string &Text, std::vector<std::string> *pOut)
{
	pOut->clear();
	size_t i = 0;
	while(i < Text.size())
	{
		const unsigned char C = (unsigned char)Text[i];
		size_t Len = 1;
		if(C >= 0xF0)
			Len = 4;
		else if(C >= 0xE0)
			Len = 3;
		else if(C >= 0xC0)
			Len = 2;
		if(i + Len > Text.size())
			Len = 1;
		pOut->push_back(Text.substr(i, Len));
		i += Len;
	}
}
static void LyricDrawSoft(ITextRender *pText, const std::vector<std::string> &vChars, const std::vector<double> &vStartMs, const std::vector<double> &vDurMs, float BaseX, float BaseY, float Size, double NowMs)
{
	const ColorRGBA Dim(0.60f, 0.50f, 0.78f, 0.78f);
	const ColorRGBA Lit(1.00f, 0.90f, 0.42f, 1.00f);
	std::string Prefix;
	for(size_t i = 0; i < vChars.size() && i < vStartMs.size() && i < vDurMs.size(); i++)
	{
		const double Dur = vDurMs[i] > 1.0 ? vDurMs[i] : 120.0;
		// 淡入窗口取字时长的六成，夹在 60~180ms：太短会闪，太长会糊
		const double Fade = std::clamp(Dur * 0.6, 60.0, 180.0);
		const double T = std::clamp((NowMs - vStartMs[i]) / Fade, 0.0, 1.0);
		const double E = T * T * (3.0 - 2.0 * T);
		const float Mix = (float)E;
		const ColorRGBA Col(
			Dim.r + (Lit.r - Dim.r) * Mix,
			Dim.g + (Lit.g - Dim.g) * Mix,
			Dim.b + (Lit.b - Dim.b) * Mix,
			Dim.a + (Lit.a - Dim.a) * Mix);
		const float X = BaseX + pText->TextWidth(Size, Prefix.c_str(), -1, -1.0f);
		pText->TextColor(Col);
		pText->Text(X, BaseY, Size, vChars[i].c_str(), -1.0f);
		// 伪加粗：越亮偏移越大，字重也是连续长上去的
		if(Mix > 0.03f)
		{
			const float Reach = 0.09f * Mix;
			pText->TextColor(ColorRGBA(Lit.r, Lit.g, Lit.b, Lit.a * Mix));
			for(float Dx = -Reach; Dx <= Reach + 0.001f; Dx += 0.09f)
			{
				if(Dx > -0.001f && Dx < 0.001f)
					continue;
				pText->Text(X + Dx, BaseY, Size, vChars[i].c_str(), -1.0f);
			}
		}
		Prefix += vChars[i];
	}
}

// 每帧都要量的那几段文字（时间、帧率、人数、延迟）以前是一帧量好几遍，
// TextWidth 要逐个字形查表，叠起来就是白白吃掉的 CPU。这里按「字号+内容」缓存，
// 内容不变就不再重算。表很小，命中率接近 100%（除了 fps 和秒数每秒变一次）。
static float MeasureTextCached(ITextRender *pText, float Size, const char *pStr)
{
	static const int NUM = 16;
	static char aKeys[NUM][64];
	static float aWidths[NUM];
	static int s_Next = 0;
	if(!pText || !pStr || !pStr[0])
		return 0.0f;
	char aKey[64];
	str_format(aKey, sizeof(aKey), "%g|%s", Size, pStr);
	for(int i = 0; i < NUM; i++)
	{
		if(aKeys[i][0] && str_comp(aKeys[i], aKey) == 0)
			return aWidths[i];
	}
	const float W = pText->TextWidth(Size, pStr, -1, -1.0f);
	str_copy(aKeys[s_Next], aKey, sizeof(aKeys[0]));
	aWidths[s_Next] = W;
	s_Next = (s_Next + 1) % NUM;
	return W;
}

void CMusicIsland::Render(float Width, float Height)
{
	s_pLyricHttp = Http();
	// 封面：处理 pending 触发 + 推进抓取状态机
	// s_CoverRetryAt 是失败退避的时间点，没到点就先不重试。
	if(s_aCoverPendingId[0] && time_get() >= s_CoverRetryAt)
	{
		if(s_CoverPendingQQ)
			StartCoverFetchQQ(s_aCoverPendingId);
		else
			StartCoverFetch(s_aCoverPendingId, s_aCoverPendingName);
		s_aCoverPendingId[0] = 0;
	}
	UpdateCover();

	// 兜底看门狗：换歌之后 8 秒还没换上封面，只要有可用的 song id 就再抓一次。
	// 不管前面哪条触发路断了（CDP 没 id、搜索没命中、pending 被吞），这里都能把图补上。
	{
		static int64_t s_NextCoverWatchdog = 0;
		if(s_CoverStage == 0 && !s_pCoverReq && time_get() >= s_NextCoverWatchdog)
		{
			s_NextCoverWatchdog = time_get() + (int64_t)(time_freq() * 8);
			const bool SongChanged = s_aCoverSong[0] && str_comp(s_aCoverSong, s_aLastTitle) != 0;
			if(!s_CoverTexValid || SongChanged)
			{
				// 只清判重标记，让「CDP 封面地址」那条路在下一帧重抓。
				// 不再用 songId 兜底：新版页面没有 song?id= 链接，这里的 id 多半来自歌词搜索，
				// 指向的是同名的另一个版本；而且那条路还会先卸旧图，换歌时就变成「闪一下、空白两三秒」。
				s_aCoverUrlLast[0] = 0;
				s_aCoverSongIdLast[0] = 0;
				char aDiag[220];
				str_format(aDiag, sizeof(aDiag), "COVER watchdog 重置判重 title=%s tex=%d", s_aLastTitle, s_CoverTexValid ? 1 : 0);
				AutoLog(aDiag);
			}
		}
	}
	if(!g_Config.m_ClDynamicIsland)
		return;

	// 常驻显示：不再用快捷键切换隐藏。
	// 原本单独显示的游戏计时和本地时间由 OnRender 里按开关关闭，
	// 时间统一收进这个胶囊。

	// 城市时间：HH:MM:SS
	char aClock[16];
	str_timestamp_format(aClock, sizeof(aClock), "%H:%M:%S");

	// 游戏时间：复用顶部计时器的算法
	char aGameTime[32];
	aGameTime[0] = 0;
	if(!(GameClient()->m_Snap.m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_SUDDENDEATH))
	{
		int Time = 0;
		if(GameClient()->m_Snap.m_pGameInfoObj->m_TimeLimit && (GameClient()->m_Snap.m_pGameInfoObj->m_WarmupTimer <= 0))
			Time = GameClient()->m_Snap.m_pGameInfoObj->m_TimeLimit * 60 - ((Client()->GameTick(g_Config.m_ClDummy) - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick) / Client()->GameTickSpeed());
		else if(GameClient()->m_Snap.m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_RACETIME)
			Time = (Client()->GameTick(g_Config.m_ClDummy) + GameClient()->m_Snap.m_pGameInfoObj->m_WarmupTimer) / Client()->GameTickSpeed();
		else
			Time = (Client()->GameTick(g_Config.m_ClDummy) - GameClient()->m_Snap.m_pGameInfoObj->m_RoundStartTick) / Client()->GameTickSpeed();
		str_time((int64_t)Time * 100, ETimeFormat::DAYS, aGameTime, sizeof(aGameTime));
	}

	// 延迟
	char aPing[16];
	aPing[0] = 0;
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId >= 0 && GameClient()->m_Snap.m_apPlayerInfos[LocalId])
		str_format(aPing, sizeof(aPing), "%dms", GameClient()->m_Snap.m_apPlayerInfos[LocalId]->m_Latency);

	// FPS / 预测时间 / 镜像状态：顶部信息条已经不显示了，这里不再计算

	// ---- 网易云正在播放：优先用系统媒体会话（SMTC）拿真实进度/歌名/歌手 ----
	// SMTC 不可用（未注册媒体会话、被系统关了）时退回「窗口标题 + 自计时」。
	static char s_aNowPlaying[300] = "";
	static char s_aLastArtist[128] = "";
	static char s_aTitleLine[400] = "";   // 展示用：「歌名 - 歌手」
	static int64_t s_LastNpRead = 0;
	static int64_t s_PosMs = 0;   // 最近一次采样的播放位置（毫秒）
	static int64_t s_PosTick = 0; // 该次采样对应的 time_get()
	static bool s_bPlaying = false;
	static char s_aLastSongForPos[256] = ""; // 只有它变化时才重置进度（用于 SMTC 无时间轴的情况）

	// 播放器上报位置的滞后估计：SMTC 的 Position 只在自己刷新时更新，
	// 读到的值天生落后零点几秒，测出平均值后补进去，歌词才不会整体偏晚
	static double s_LagCompMs = 0.0;
	static int64_t s_LagLastPosMs = -1;
	static int64_t s_LagLastTick = 0;
	static bool s_LagLastPlaying = false;

	// OCR 校正用的状态
	static int s_OcrSeenIdx = -1;    // 连续观测到的同一句
	static int64_t s_OcrSeenSince = 0; // 这一句是从什么时候开始一直看到的
	static int s_OcrPendIdx = -1;    // 待确认的候选句
	static int s_OcrPendCount = 0;   // 候选句被连续看到的次数
	static int s_OcrAppliedIdx = -1; // 上次真正应用的行
	static int64_t s_OcrLastApply = 0;
	static bool s_OcrStale = false;  // 画面疑似卡死

	// 网易云滑条读到的位置天生慢零点几秒（数值按 1/1000 截断、界面刷新也滞后）。
	// 用网易云自己高亮的那句歌词当锚点，量出这个偏差补回去。
	static double s_CdpBiasMs = 0.0;
	static char s_aCdpAnchorLine[256] = "";

	const SSmtcPlayback *pSmtc = SmtcGetPlayback();

	// CDP（网易云内建 CEF 的调试通道）能给出毫秒级位置，优先用它。
	// 数据超过 3 秒没更新就当失效（网易云关了 / 端口没开）。
	SMusicCdpState Cdp;
	const bool CdpGot = MusicCdpGet(&Cdp);
	// 数据是否过期要用「最近一次读到」的时刻判断；m_Tick 只是外推锚点，
	// 暂停时它会一直不动，用它会误判成失效、退回本机计时器（那样就会越走越偏）
	const long long CdpFreshTick = Cdp.m_ReadTick > 0 ? Cdp.m_ReadTick : Cdp.m_Tick;
	const bool CdpOk = CdpGot && Cdp.m_Valid && CdpFreshTick > 0 && time_get() - CdpFreshTick < time_freq() * 3;

	// 网易云那根滑条数字天生比音频慢 0.3 秒左右。刚连上 CDP 时锚点还没量出来，
	// 先给一个 300ms 的初值，别让「刚进游戏这一首」整段歌词都落后，后面再用锚点微调。
	{
		static bool s_bCdpBiasInit = false;
		if(CdpOk && !s_bCdpBiasInit)
		{
			s_bCdpBiasInit = true;
			s_CdpBiasMs = 300.0;
		}
	}

	// 哪个播放器上报了完整时间轴（Position + EndTime），就用它的毫秒时钟；
	// QQ音乐 / 汽水 / Spotify 都属于这类，精度远好于网易云页面那根 0.3 秒粒度的滑条。
	const bool SmtcPosOk = pSmtc->m_Valid && pSmtc->m_HasPosition && pSmtc->m_DurationMs > 0;
	const bool SmtcIsNetease = SmtcPosOk &&
		(str_find_nocase(pSmtc->m_aSource, "cloudmusic") != nullptr || str_find_nocase(pSmtc->m_aSource, "netease") != nullptr);

#if defined(CONF_FAMILY_WINDOWS)
	// 网易云是普通启动（没带调试端口）时，读不到精确位置和歌词。
	// 这里自动用带端口的方式重启它一次：不改网易云任何文件，只是结束进程再拉起。
	{
		static int64_t s_CdpDownSince = 0;
		static int64_t s_LastEnsure = 0;
		if(CdpOk)
			s_CdpDownSince = 0;
		else
		{
			const int64_t NowTick = time_get();
			if(s_CdpDownSince == 0)
				s_CdpDownSince = NowTick;
			else if(g_Config.m_ClIslandCdpAutorelaunch &&
				NowTick - s_CdpDownSince > (int64_t)(time_freq() * 8) &&
				(s_LastEnsure == 0 || NowTick - s_LastEnsure > (int64_t)(time_freq() * 180)))
			{
				s_LastEnsure = NowTick;
				s_CdpDownSince = NowTick;
				MusicCdpEnsurePort();
			}
		}
	}
#endif

	// 后台轮询线程只在第一次渲染时起，没开端口时它自己会空转重试，代价很低
	{
		static bool s_CdpStarted = false;
		if(!s_CdpStarted)
		{
			s_CdpStarted = true;
			MusicCdpStart();
		}
	}

	if(CdpOk)
	{
#if defined(CONF_FAMILY_WINDOWS)
		// 歌名/歌手照旧从 SMTC 拿，SMTC 没开就退回窗口标题
		const char *pTitle = pSmtc->m_Valid && pSmtc->m_aTitle[0] ? pSmtc->m_aTitle : NeteaseNowPlayingTitle();
#else
		const char *pTitle = pSmtc->m_Valid ? pSmtc->m_aTitle : "";
#endif
		if(pTitle && pTitle[0] && str_comp(pTitle, s_aLastTitle) != 0)
		{
			str_copy(s_aLastTitle, pTitle, sizeof(s_aLastTitle));
			// 换歌：封面判重标记清零。CDP 那边的地址如果没跟着变（页面还没重绘、
			// 或者连接正好断着），不清这个就会一直挂着上一首的封面不换。
			s_aCoverUrlLast[0] = 0;
			{
				// 换歌时把三个来源都记一行：CDP 的 id、CDP 的图地址、歌词搜索的状态。
				// 哪一边空了，一眼就能看出封面是从哪条路断的。
				char aDiag[512];
				str_format(aDiag, sizeof(aDiag), "SONG title=%s artist=%s lyr=%s sid=%s url=%d", pTitle, pSmtc->m_aArtist, s_aLyricDiag, Cdp.m_aSongId[0] ? Cdp.m_aSongId : "(none)", Cdp.m_aCoverUrl[0] ? 1 : 0);
				AutoLog(aDiag);
			}
			s_OcrSeenIdx = -1;
			s_OcrSeenSince = 0;
			s_OcrPendIdx = -1;
			s_OcrPendCount = 0;
			s_OcrAppliedIdx = -1;
			s_OcrLastApply = 0;
			s_OcrStale = false;
		}
		if(pSmtc->m_Valid && str_comp(pSmtc->m_aArtist, s_aLastArtist) != 0)
			str_copy(s_aLastArtist, pSmtc->m_aArtist, sizeof(s_aLastArtist));
		if(s_aLastArtist[0])
			str_format(s_aTitleLine, sizeof(s_aTitleLine), "%s - %s", s_aLastTitle, s_aLastArtist);
		else
			str_copy(s_aTitleLine, s_aLastTitle, sizeof(s_aTitleLine));

		// 位置/时长/播放状态全部以 CDP 为准（毫秒级，拖动进度条也能立刻反映）
		s_PosMs = Cdp.m_PosMs;
		s_PosTick = Cdp.m_Tick > 0 ? Cdp.m_Tick : time_get();
		if(Cdp.m_DurMs > 0)
			s_SongDurationMs = Cdp.m_DurMs;
		s_bPlaying = Cdp.m_Playing;
		s_IsPlaying = Cdp.m_Playing;

		// 封面优先用 CDP 直接读到的封面 URL：那是网易云页面当前显示的那张图，换歌同步更新。
		// 走 songId + song/detail 看着更"精确"，但同名不同版本（电影版/精选集/现场版）
		// 会拿到另一版的封面，而歌名校验对这种情况完全无效——歌名本来就一样。
		if(Cdp.m_aCoverUrl[0] && str_comp(s_aCoverUrlLast, Cdp.m_aCoverUrl) != 0 && time_get() >= s_CoverRetryAt)
		{
			str_copy(s_aCoverUrlLast, Cdp.m_aCoverUrl, sizeof(s_aCoverUrlLast));
			char aDiag[360];
			str_format(aDiag, sizeof(aDiag), "COVER url title=%s url=%s", s_aLastTitle, Cdp.m_aCoverUrl);
			AutoLog(aDiag);
			StartCoverFetchDirect(Cdp.m_aCoverUrl, s_aLastTitle);
		}
		// 页面没给封面地址时才退回 songId：id 精确，不靠歌名搜索碰运气，
		// 也不碰那个 CEF 缓存键（orpheus://cache/?...，CDN 上根本不存在这个对象）。
		// 换歌那一两帧里 DOM 还挂着上一首的链接，所以一个 id 要连续读到并稳定一段时间才认，
		// 否则就会「A 的图刚换上又被弹回上一首」，表现成隔一首才对一次。
		else if(Cdp.m_aSongId[0])
		{
			if(str_comp(s_aCoverSongIdSeen, Cdp.m_aSongId) != 0)
			{
				str_copy(s_aCoverSongIdSeen, Cdp.m_aSongId, sizeof(s_aCoverSongIdSeen));
				s_CoverSongIdSeenSince = time_get();
				s_CoverSongIdSeenCount = 1;
			}
			else if(s_CoverSongIdSeenCount < 8)
				s_CoverSongIdSeenCount++;

			// 必须同时满足「读到 3 次」和「持续 300ms」：CDP 每 100ms 才采一次样，
			// 而 OnUpdate 一帧才 2ms，只按帧计数的话三次只跨几毫秒，换歌瞬间的旧链接照样能混过去。
			const bool IdStable = s_CoverSongIdSeenCount >= 3 &&
				time_get() - s_CoverSongIdSeenSince >= (int64_t)(time_freq() * 0.3);
			if(IdStable && str_comp(s_aCoverSongIdLast, Cdp.m_aSongId) != 0 && time_get() >= s_CoverRetryAt)
			{
				str_copy(s_aCoverSongIdLast, Cdp.m_aSongId, sizeof(s_aCoverSongIdLast));
				char aDiag[200];
				str_format(aDiag, sizeof(aDiag), "COVER songid=%s title=%s", Cdp.m_aSongId, s_aLastTitle);
				AutoLog(aDiag);
				StartCoverFetch(Cdp.m_aSongId, s_aLastTitle);
			}
		}

		// 用「网易云自己高亮的那一句」当锚点：它和音频严格对齐，
		// 每换一句就量一下「这句应该开始的时刻」和「我们读到位置的差」，滑动平均后补回去。
		if(Cdp.m_aCurLine[0] && str_comp(Cdp.m_aCurLine, s_aCdpAnchorLine) != 0)
		{
			str_copy(s_aCdpAnchorLine, Cdp.m_aCurLine, sizeof(s_aCdpAnchorLine));
			int AnchorStart = -1;
			char aAnchor[256], aLine[256];
			NormalizeLyricText(Cdp.m_aCurLine, aAnchor, sizeof(aAnchor));
			for(const SLyricLine &Line : s_vLyricLines)
			{
				if(!Line.m_aText[0])
					continue;
				if(str_comp(Line.m_aText, Cdp.m_aCurLine) == 0)
				{
					AnchorStart = Line.m_TimeMs;
					break;
				}
				NormalizeLyricText(Line.m_aText, aLine, sizeof(aLine));
				if(str_comp(aLine, aAnchor) == 0)
				{
					AnchorStart = Line.m_TimeMs;
					break;
				}
			}
			if(AnchorStart >= 0)
			{
				double Extrap = (double)Cdp.m_PosMs;
				if(Cdp.m_Tick > 0)
					Extrap += (double)(time_get() - Cdp.m_Tick) * 1000.0 / (double)time_freq();
				const double Diff = (double)AnchorStart - Extrap;
				// 拖动进度条/换歌会给出离谱的差值，只吸收合理区间
				if(Diff > -900.0 && Diff < 2500.0)
					s_CdpBiasMs = s_CdpBiasMs * 0.7 + std::clamp(Diff, 0.0, 2000.0) * 0.3;
			}
		}
		if(!Cdp.m_aCurLine[0])
			s_aCdpAnchorLine[0] = 0;

		// 有更准的来源就覆盖：SMTC 时间轴是毫秒级连续量，CDP 只是 0.3 秒粒度的界面数字
		if(SmtcPosOk)
		{
			// 播放器上报的 Position 是按它自己的刷新周期给的（QQ 大约 1 秒一次），
			// 我们每次读到的值通常已经「旧」了点几秒，歌词就会整体偏晚。
			// 这里用「上次锚点的外推值 vs 新上报值」量出这段滞后，取滑动平均后补回去。
			// 只吸收 0 ~ 1.2 秒的滞后（拖动进度条/暂停造成的巨大跳变会被过滤掉）。
			const int64_t NewPosMs = pSmtc->m_PositionMs;
			const int64_t NewTick = pSmtc->m_ReadTime > 0 ? pSmtc->m_ReadTime : time_get();
			if(s_LagLastPosMs >= 0 && s_LagLastPlaying && pSmtc->m_Playing &&
				NewPosMs != s_LagLastPosMs && NewTick > s_LagLastTick)
			{
				const double ElapsedMs = (NewTick - s_LagLastTick) * 1000.0 / (double)time_freq();
				const double PredMs = (double)s_LagLastPosMs + ElapsedMs;
				const double ObsLag = PredMs - (double)NewPosMs;
				if(ObsLag > -300.0 && ObsLag < 1500.0)
				{
					const double Clamped = std::max(0.0, std::min(1200.0, ObsLag));
					s_LagCompMs = s_LagCompMs * 0.75 + Clamped * 0.25;
				}
			}
			s_LagLastPosMs = NewPosMs;
			s_LagLastTick = NewTick;
			s_LagLastPlaying = pSmtc->m_Playing;

			s_PosMs = pSmtc->m_PositionMs;
			s_PosTick = pSmtc->m_ReadTime > 0 ? pSmtc->m_ReadTime : time_get();
			s_SongDurationMs = pSmtc->m_DurationMs;
			s_bPlaying = pSmtc->m_Playing;
			s_IsPlaying = pSmtc->m_Playing;
		}
	}
	else if(pSmtc->m_Valid)
	{
#if defined(CONF_FAMILY_WINDOWS)
		// 媒体属性偶尔拿不到（网易云还没推），退回窗口标题。
		const char *pTitle = pSmtc->m_aTitle[0] ? pSmtc->m_aTitle : NeteaseNowPlayingTitle();
#else
		const char *pTitle = pSmtc->m_aTitle;
#endif
		if(pTitle && pTitle[0] && str_comp(pTitle, s_aLastTitle) != 0)
		{
			str_copy(s_aLastTitle, pTitle, sizeof(s_aLastTitle));
			// 换歌：封面判重标记清零（同上）
			s_aCoverUrlLast[0] = 0;
			// 换歌：OCR 的判定状态要重来
			s_OcrSeenIdx = -1;
			s_OcrSeenSince = 0;
			s_OcrPendIdx = -1;
			s_OcrPendCount = 0;
			s_OcrAppliedIdx = -1;
			s_OcrLastApply = 0;
			s_OcrStale = false;
		}
		if(str_comp(pSmtc->m_aArtist, s_aLastArtist) != 0)
			str_copy(s_aLastArtist, pSmtc->m_aArtist, sizeof(s_aLastArtist));

		if(s_aLastArtist[0])
			str_format(s_aTitleLine, sizeof(s_aTitleLine), "%s - %s", s_aLastTitle, s_aLastArtist);
		else
			str_copy(s_aTitleLine, s_aLastTitle, sizeof(s_aTitleLine));

		if(pSmtc->m_DurationMs > 0)
			s_SongDurationMs = pSmtc->m_DurationMs;

		if(pSmtc->m_HasPosition)
		{
			// 采样基准：位置 + 采样时刻。后面每帧据此外推，播放中进度才走得动
			s_PosMs = pSmtc->m_PositionMs;
			s_PosTick = pSmtc->m_ReadTime > 0 ? pSmtc->m_ReadTime : time_get();
			s_bPlaying = pSmtc->m_Playing;
			s_IsPlaying = pSmtc->m_Playing;
		}
		else
		{
			// 会话存在但不带时间轴（网易云原生 SMTC 就是这样，只有歌名歌手）：
			// 位置不能信它那个恒为 0 的值，只能靠本机计时器和 OCR 校正。
			// 只有「换歌」这一刻才重置位置，否则歌词和进度条会被每秒拽回开头。
			const bool SongChanged = pTitle && pTitle[0] && str_comp(pTitle, s_aLastSongForPos) != 0;
			if(SongChanged)
			{
				str_copy(s_aLastSongForPos, pTitle ? pTitle : "", sizeof(s_aLastSongForPos));
				const int64_t SavedPos = pTitle && pTitle[0] ? LoadSavedPosition(pTitle) : -1;
				s_PosMs = SavedPos > 0 ? SavedPos : 0;
				if(s_SongDurationMs > 0 && s_PosMs > s_SongDurationMs)
					s_PosMs = 0;
				s_PosTick = time_get();
			}
			s_bPlaying = pSmtc->m_Playing;
			s_IsPlaying = pSmtc->m_Playing;
		}
	}
	else
	{
		// 没有 SMTC（网易云多数版本根本不注册媒体会话）：每秒读一次窗口标题。
		// 注意这里不再看 cl_island_nowplaying——那个配置只管「显示不显示」，不能让进度/歌词停摆。
		if(time_get() - s_LastNpRead > time_freq())
		{
			s_LastNpRead = time_get();
#if defined(CONF_FAMILY_WINDOWS)
			const char *pTitle = NeteaseNowPlayingTitle();
#else
			const char *pTitle = "";
#endif
			if(pTitle[0] && str_comp(pTitle, s_aLastTitle) != 0)
			{
				// 换歌：优先用上次存档估算的进度，没有就从 0 开始
				str_copy(s_aLastTitle, pTitle, sizeof(s_aLastTitle));
				str_copy(s_aTitleLine, pTitle, sizeof(s_aTitleLine));
				s_aLastArtist[0] = 0;
				// 换歌：OCR 的判定状态要重来
				s_OcrSeenIdx = -1;
				s_OcrSeenSince = 0;
				s_OcrPendIdx = -1;
				s_OcrPendCount = 0;
				s_OcrAppliedIdx = -1;
				s_OcrLastApply = 0;
				s_OcrStale = false;
				const int64_t SavedPos = LoadSavedPosition(pTitle);
				s_PosMs = SavedPos > 0 ? SavedPos : 0;
				if(s_SongDurationMs > 0 && s_PosMs > s_SongDurationMs)
					s_PosMs = 0;
				s_PosTick = time_get();
				s_bPlaying = true; // 换歌通常意味着开始播放
				s_IsPlaying = true;
			}
			else if(!pTitle[0])
			{
				// 标题都读不到（网易云关了）：清屏并停表
				s_aLastTitle[0] = 0;
				s_aTitleLine[0] = 0;
				s_PosMs = 0;
				s_bPlaying = false;
				s_IsPlaying = false;
			}
		}
	}

	// 统一推进：采样位置 + 播放中经过的时间。必须是「跨帧保持」的量，
	// 否则每秒只有一帧算得出来，进度条和歌词就会像冻住一样。
	int64_t PosMs = s_PosMs;
	if(s_bPlaying && s_PosTick > 0)
		PosMs += (int64_t)((time_get() - s_PosTick) * 1000.0 / (double)time_freq());
	// 手动偏移：CDP 读到的是网易云界面上的数字，界面本身总比音频慢一点点，
	// 这里留一个可调量给用户按听感校准（正数=把进度往前挪，听感上就不落后了）
	if(s_bPlaying)
		PosMs += g_Config.m_ClIslandMusicOffsetMs;
	// 补偿只能加一次：CDP 模式下位置本来就来自网易云滑条（再叠 SMTC 那套
	// 延迟补偿就会多补 0.5~1 秒，歌词整体跑偏）。谁在供位置，就补谁的偏差。
	if(CdpOk && s_bPlaying)
		PosMs += (int64_t)s_CdpBiasMs;
	else if(SmtcPosOk && s_bPlaying)
		PosMs += (int64_t)s_LagCompMs;
	if(PosMs < 0)
		PosMs = 0;
	// 截断要和显示用同一个口径：显示走 EffectiveSongDurationMs（含歌词兜底），
	// 这里若只认 s_SongDurationMs，总时长未知时进度会一路超过末尾，显示成「05:30 / 04:00」。
	const int64_t EffDurMs = EffectiveSongDurationMs();
	if(EffDurMs > 0 && PosMs > EffDurMs)
		PosMs = EffDurMs;

	// ---- OCR 校正：从网易云界面反推真实播放位置 ----
	// 只在没有 SMTC（绝大多数网易云版本都是这样）时才有意义：抓到的歌词句标定一次，
	// 之后照样用「本机计时器」外推，所以只会在句首对齐，不用每帧都算。
	// 只有「SMTC 真的带时间轴」时才不需要 OCR 校正；
	// 会话存在但位置恒为 0 的（网易云原生 SMTC）照样得靠 OCR。
	// CDP 已给出精确位置时，OCR 那条路就完全没必要跑了
	if(!CdpOk && !(pSmtc->m_Valid && pSmtc->m_HasPosition) && g_Config.m_ClIslandOcr)
	{
		static bool s_OcrStarted = false;
		if(!s_OcrStarted)
		{
			s_OcrStarted = true;
			MusicOcrStart();
		}

		// 只有「在放歌 + 有 LRC」才值得抓图，其余时候让后台线程歇着
		MusicOcrSetWant(s_aLastTitle[0] != 0 && !s_vLyricLines.empty() && s_bPlaying);

		SMusicOcrSnapshot Ocr;
		static int64_t s_LastOcrLog = 0;
		if(MusicOcrTake(&Ocr) && Ocr.m_bOk && Ocr.m_NumLines > 0)
		{
			// 逐行和 LRC 做模糊匹配；命中的行里，「当前句」在网易云里是白色大字，
			// 其它句是暗灰小字，所以用「亮度 + 字高」一起打分挑出来。
			int BestIdx = -1;
			int BestWeight = -1;
			int BestHits = 0;
			int SecondWeight = -1;
			int MatchedLines = 0;
			const int64_t Now = time_get();
			for(int i = 0; i < Ocr.m_NumLines; i++)
			{
				int Hits = 0;
				const int Idx = MatchOcrLineToLrc(Ocr.m_aLines[i].m_aText, &Hits);
				if(Idx < 0)
					continue;
				MatchedLines++;
				const int Weight = Ocr.m_aLines[i].m_Bright + Ocr.m_aLines[i].m_H * 2;
				if(Weight > BestWeight)
				{
					SecondWeight = BestWeight;
					BestWeight = Weight;
					BestHits = Hits;
					BestIdx = Idx;
				}
				else if(Weight > SecondWeight)
				{
					SecondWeight = Weight;
				}
			}

			// 排查日志：每次快照把读到的行和打分都记下来（1.5 秒一条，够用又不吵）
			if(Now - s_LastOcrLog > time_freq() * 2)
			{
				s_LastOcrLog = Now;
				OcrLog("SNAP t=%lld pos=%lld lines=%d matched=%d best=%d/%d(w=%d) second=%d\n",
					(long long)(Now / 1000000), (long long)PosMs, Ocr.m_NumLines, MatchedLines, BestIdx, BestHits, BestWeight, SecondWeight);
				for(int i = 0; i < Ocr.m_NumLines && i < 16; i++)
					OcrLog("  L%02d y=%4d h=%3d b=%3d %s\n", i, Ocr.m_aLines[i].m_Y, Ocr.m_aLines[i].m_H,
						Ocr.m_aLines[i].m_Bright, Ocr.m_aLines[i].m_aText);
			}

			if(BestIdx >= 0)
			{
				// 当前句通常比其它行亮/大，但网易云各句亮度差没那么大，
				// 1.5 倍太严会导致 ClearWinner 永远为 false、从不校正；放宽到 1.1 倍。
				const bool ClearWinner = SecondWeight < 0 || BestWeight > SecondWeight * 11 / 10;
				// 歌词页上一定同时有好几句歌词能对上；只对上 1 行说明抓到的是首页/歌单页之类
				// 根本不含歌词的画面，这时候千万别采信。
				const bool LooksLikeLyricPage = MatchedLines >= 2;

				if(!LooksLikeLyricPage)
				{
					OcrLog("NOTLYRIC matched=%d (抓到的不像歌词页，跳过)\n", MatchedLines);
				}

				// 1. 连续看到同一句多久了：用来判断「界面是不是根本没在刷新」
				if(BestIdx != s_OcrSeenIdx)
				{
					s_OcrSeenIdx = BestIdx;
					s_OcrSeenSince = Now;
					s_OcrStale = false; // 换句了，说明画面是活的
				}
				else if(Now - s_OcrSeenSince > time_freq() * 45)
				{
					// 45 秒没换过句，基本可以断定画面是死的（被遮挡 / 播放器暂停不重绘）
					s_OcrStale = true;
				}

				// 2. 候选句必须连续被两次快照认成同一句才采信：单帧结论一律丢掉
				if(BestIdx != s_OcrPendIdx)
				{
					s_OcrPendIdx = BestIdx;
					s_OcrPendCount = 1;
				}
				else if(s_OcrPendCount < 3)
				{
					s_OcrPendCount++;
				}

				if(!s_OcrStale && ClearWinner && LooksLikeLyricPage && s_OcrPendCount >= 2 && Now - s_OcrLastApply > time_freq() * 3)
				{
					// 这句话在 LRC 里占的时间区间：[本句时间, 下一句时间)
					const int64_t LineStart = s_vLyricLines[BestIdx].m_TimeMs;
					const int64_t LineEnd = (BestIdx + 1 < (int)s_vLyricLines.size()) ? s_vLyricLines[BestIdx + 1].m_TimeMs : LineStart + 12000;
					// 抓图到现在已经过去的时间要补上，误差才不会累积
					const int64_t OcrPos = LineStart + (int64_t)((Now - Ocr.m_Tick) * 1000.0 / (double)time_freq());

					if(s_OcrAppliedIdx < 0)
					{
						// 本首歌第一次对齐：这时候我们完全不知道播到哪，直接接受
						if(OcrPos - PosMs > 1500 || PosMs - OcrPos > 4000)
						{
							OcrLog("ALIGN idx=%d t=%lld from=%lld to=%lld\n", BestIdx, (long long)LineStart, (long long)PosMs, (long long)OcrPos);
							s_PosMs = OcrPos;
							s_PosTick = Now;
							PosMs = OcrPos;
						}
						s_OcrAppliedIdx = BestIdx;
						s_OcrLastApply = Now;
					}
					else
					{
						// 之后只做「越界纠正」：我们的位置只要还落在这一句的时间区间里就不碰它，
						// 让它按本机计时器平滑走。硬回接到句首会变成「掐头」，听感上就是忽快忽慢。
						int64_t Target = -1;
						const char *pReason = "";
						if(PosMs < LineStart - 2000)
						{
							Target = LineStart;
							pReason = "late";
						}
						else if(PosMs > LineEnd + 3000)
						{
							Target = LineEnd;
							pReason = "early";
						}

						if(Target >= 0 && (s_SongDurationMs <= 0 || Target <= s_SongDurationMs))
						{
							OcrLog("FIX idx=%d window=[%lld,%lld) pos=%lld -> %lld (%s)\n", BestIdx,
								(long long)LineStart, (long long)LineEnd, (long long)PosMs, (long long)Target, pReason);
							s_PosMs = Target;
							s_PosTick = Now;
							PosMs = Target;
							s_OcrAppliedIdx = BestIdx;
							s_OcrLastApply = Now;
						}
					}
				}
			}
		}
	}

	const int Elapsed = (int)(PosMs / 1000);
	// 歌词单独的可调偏移：某些歌的 LRC 时间轴本身和音频差几秒（不同版本/不同录音），
	// 那是「歌词对不上」而不是「时钟不准」，得单独挪，不能拖累进度条
	const int LyricElapsed = Elapsed + g_Config.m_ClIslandLyricOffsetMs / 1000;

	// 每 2 秒落盘一次，给「下次起动客户端」留个锚点
	static int64_t s_LastStateSave = 0;
	if(s_aLastTitle[0] && time_get() - s_LastStateSave > time_freq() * 2)
	{
		s_LastStateSave = time_get();
		SavePlaybackState(s_aLastTitle, PosMs, s_bPlaying);
	}

	if(s_aTitleLine[0])
	{
		const int Mm = Elapsed / 60;
		const int Ss = Elapsed % 60;
		str_format(s_aNowPlaying, sizeof(s_aNowPlaying), "%s | %02d:%02d", s_aTitleLine, Mm, Ss);
	}
	else
		s_aNowPlaying[0] = 0;

	// 逐句歌词：每帧推进抓取状态机并按进度找当前句
	// 搜歌词用「歌名 - 歌手」而不是纯歌名：装了 InfLink 之后 SMTC 只给歌名，
	// 光靠歌名容易搜到同名的另一首（翻唱/纯音乐），歌手一起带上才准。
	if(g_Config.m_ClIslandLyric)
	{
		// 先跑自己的 LRC 流程（封面和 song id 都靠它），
		// 再用网易云高亮的那句覆盖 —— 它天生和音频对齐，我们那份只当兜底。
		// 当前播放器是 QQ音乐就改用它自己的歌词库（同源，时间轴不会和别家版本漂）
		{
			static bool s_bLastQQSource = false;
			const bool bDetectedQQ = SmtcPosOk && str_find_nocase(pSmtc->m_aSource, "qqmusic") != nullptr;
			// 展开卡片上那两颗「网易 / QQ」小胶囊点了会写这个配置：0=自动（跟着正在放的播放器），1=强制网易，2=强制 QQ
			const int SrcMode = g_Config.m_ClIslandLyricSource;
			// 手动选定播放器时，SMTC 也只听那一个：两个播放器同时开着才不会跟错
			static int s_LastPrefSrc = -1;
			if(s_LastPrefSrc != SrcMode)
			{
				s_LastPrefSrc = SrcMode;
				SmtcSetPreferredSource(SrcMode);
			}
			const bool bWantQQ = SrcMode == 2 ? true : (SrcMode == 1 ? false : bDetectedQQ);
			s_bLastQQSource = bDetectedQQ;
			if(bWantQQ != s_bUseQQSource)
			{
				s_bUseQQSource = bWantQQ;
				s_vQrcLines.clear();
				s_QQSearchNoArtist = false;
				s_bNeteaseFallback = false;
				// 源变了就作废已抓到的歌词，下一轮重新按新源取
				s_aLyricSong[0] = 0;
				s_vLyricLines.clear();
				s_aCurLyric[0] = 0;
				s_LyricStage = 0;
				if(s_pLyricReq)
				{
					s_pLyricReq->Abort();
					s_pLyricReq = nullptr;
				}
			}
		}

		UpdateLyricState(s_aLastTitle, s_aLastArtist, LyricElapsed);
		// 只有在放网易云时才取它页面上的高亮句；换成 QQ音乐/汽水时，
		// 网易云页面可能还停在上一首，取到的会是错的歌词。
		if(CdpOk && Cdp.m_aCurLine[0] && (!SmtcPosOk || SmtcIsNetease))
			str_copy(s_aCurLyric, Cdp.m_aCurLine, sizeof(s_aCurLyric));
	}

	const char *apNowPlaying = "";
	if(g_Config.m_ClIslandLyric && s_aCurLyric[0])
		apNowPlaying = s_aCurLyric;
	else if(g_Config.m_ClIslandNowPlaying && s_aNowPlaying[0])
		apNowPlaying = s_aNowPlaying;

	// ===== 绘制：同一胶囊在 顶部信息条 <-> 下滑音乐控制条 之间变形 =====
	const float E = s_IslandExpand; // 0=信息条 1=播放器
	// ⑦ 折叠态「信息条 ↔ 歌曲卡」自动过渡：
	// 没播放器时只有一条窄信息条；检测到歌连续存在 2 秒才撑开成歌曲卡，
	// 歌消失 2 秒后再收回去，避免切歌/短暂断流时岛在两种高度之间乱抖。
	const bool bHasSongNow = s_aTitleLine[0] != 0;
	if(bHasSongNow)
	{
		if(s_SongSeenAt <= 0.0)
			s_SongSeenAt = IslandNowSec();
		if(!s_bSongTarget && IslandNowSec() - s_SongSeenAt > 2.0)
			s_bSongTarget = true;
		s_SongLostAt = 0.0;
	}
	else
	{
		s_SongSeenAt = 0.0;
		if(s_bSongTarget)
		{
			if(s_SongLostAt <= 0.0)
				s_SongLostAt = IslandNowSec();
			else if(IslandNowSec() - s_SongLostAt > 2.0)
			{
				s_bSongTarget = false;
				s_SongLostAt = 0.0;
			}
		}
	}
	const float SongStep = Client()->RenderFrameTime() / 0.35f;
	s_SongAnimT = s_bSongTarget ? std::min(1.0f, s_SongAnimT + SongStep) : std::max(0.0f, s_SongAnimT - SongStep);
	const float S = s_SongAnimT * s_SongAnimT * (3.0f - 2.0f * s_SongAnimT); // smoothstep
	const float H0 = 17.0f + 13.0f * S;
	const float IslandH = H0 + (46.0f - H0) * E;
	const float Pad = 8.0f;
	const float Gap = 8.0f;

	// 换歌后旧封面先保留一会儿：新图没下来之前别闪成空白。
	// 原来没有抓取时只留 3 秒，但 SMTC 的歌名和 CDP 的封面地址有时序差——
	// 新图已经显示、歌名还没切过来的那几秒里，这段逻辑会把刚显示的新图当成旧图卸掉，
	// 表现就是「闪一下又回来」。放宽到 30 秒，足够覆盖这个时间差；
	// 真的抓不到封面时 30 秒后照样会撤掉，不会永远挂着上一首。
	if((s_CoverTexValid || s_CoverCircleValid) && str_comp(s_aCoverSong, s_aLastTitle) != 0)
	{
		const double KeepSec = 30.0;
		if(s_CoverStaleAt <= 0.0)
		{
			s_CoverStaleAt = IslandNowSec();
		}
		else if(IslandNowSec() - s_CoverStaleAt > KeepSec)
		{
			if(s_CoverTexValid)
				Graphics()->UnloadTexture(&s_CoverTex);
			if(s_CoverCircleValid)
				Graphics()->UnloadTexture(&s_CoverCircleTex);
			s_CoverTexValid = false;
			s_CoverCircleValid = false;
			s_CoverStaleAt = 0.0;
		}
	}
	else
	{
		s_CoverStaleAt = 0.0;
	}

	// 圆形封面：折叠态小转盘和展开态大封面共用同一个角度，播放才转，暂停定格
	if(s_bPlaying)
	{
		s_CoverAngle += Client()->RenderFrameTime() * 0.7f;
		if(s_CoverAngle > 6.2831853f)
			s_CoverAngle -= 6.2831853f;
	}

	// 折叠行用的两段文字：歌曲时间（总时长未知就留空）
	const int64_t SongDurMs = EffectiveSongDurationMs();
	const int SongNowSec = (int)(PosMs / 1000);
	const int SongDurSec = (int)(SongDurMs / 1000);
	char aSongTime[64] = "";
	if(SongDurMs > 0)
		str_format(aSongTime, sizeof(aSongTime), "%02d:%02d / %02d:%02d", SongNowSec / 60, SongNowSec % 60, SongDurSec / 60, SongDurSec % 60);

	const float FontSize = 6.0f;
	// 顶部五项：现实时间、闯关时间、帧率、在线人数、延迟
	char aFps[32] = "";
	if(Client()->FrameTimeAverage() > 0.0f)
	{
		const int Fps = round_to_int(1.0f / Client()->FrameTimeAverage());
		str_format(aFps, sizeof(aFps), "%dfps", Fps);
	}
	char aPlayers[32] = "";
	const int NumPlayers = GameClient()->m_Snap.m_NumPlayers;
	if(NumPlayers > 0)
		str_format(aPlayers, sizeof(aPlayers), "%d人", NumPlayers);
	const char *apParts[] = {aClock, aGameTime, aFps, aPlayers, aPing};
	const int NumParts = 5;
	float aWidths[5];
	float TotalText = 0.0f;
	for(int i = 0; i < NumParts; i++)
	{
		aWidths[i] = apParts[i][0] ? MeasureTextCached(TextRender(), FontSize, apParts[i]) : 0.0f;
		// 帧率会在 3/4 位之间跳（999 ↔ 1000），按最宽的「0000fps」占位，
		// 不然整条信息条会一帧短一帧长，看着一直在抖
		if(i == 2 && aWidths[i] > 0.0f)
			aWidths[i] = std::max(aWidths[i], MeasureTextCached(TextRender(), FontSize, "0000fps"));
		TotalText += aWidths[i];
	}
	int VisParts = 0;
	for(int i = 0; i < NumParts; i++)
		if(aWidths[i] > 0.0f)
			VisParts++;
	const float InfoW = TotalText + Gap * (VisParts > 0 ? VisParts - 1 : 0) + Pad * 2.0f + 8.0f;

	const float PlayerW = 232.0f;
	const float CoverD = 19.0f; // 折叠态小转盘的直径（贴左边、竖直居中）
	// 折叠态也容得下「歌名 + 时间」，不够宽就把胶囊放宽（上限仍是展开时的宽度）
	// 有歌时就固定成展开态同样的长度：歌名长短、切歌都不再让岛左右伸缩，只有展开时变高
	float CompactW = InfoW;
	// 宽度跟着同一个 0..1 参数走：开播放器时岛慢慢变宽，关掉时慢慢缩回信息条
	CompactW = InfoW + (PlayerW - InfoW) * S;
	const float IslandW = CompactW + (PlayerW - CompactW) * E;
	const float Left = Width / 2.0f - IslandW / 2.0f;
	s_IslandRightEdge = Left + IslandW;
	// 贴到屏幕最上沿并水平居中
	const float Top = 4.0f * E;

	// 灵动岛同款样式：纯黑半透明圆角，折叠/展开一致
	// 注意：呼吸灯的每层是「实心圆角矩形」，整片盖在岛区域上（不是只在岛外），
	// 所以岛底的不透明度必须够高，否则光晕的明暗会透进岛里、看着像岛自己在呼吸。
	// 0.80/0.96 下透光只有 4%~20%，仍保留玻璃感但明暗透不出来。
	// 折叠态更透（能看见底下的地图），展开态保持接近实心的黑卡片
	const float Alpha = 0.64f + 0.32f * E;
	// 玻璃感：先用 1px 宽的极淡白描边垫底，再在里面盖主体，
	// 边缘就成了一圈很淡的「内描边」，复杂地图上也不会糊边。
	// 呼吸灯：岛外围一圈随节奏明暗的光晕（2.6 秒一次呼吸）
	// 用很多层很薄、很淡的胶囊叠出连续的渐变，而不是几层明显的环
	// 开关和颜色都在「其他 → 灵动岛」里改（cl_island_glow / cl_island_glow_color）
	// 点「重启」会先结束网易云进程再带调试端口拉起，中间这几秒系统媒体会话断掉、歌名为空。
	// 原来一没歌名就整块不画，看着就是「点完重启辉光没了」。这里给一段宽限，末端 3 秒淡出。
	static double s_GlowHoldUntil = 0.0;
	// 只有「正在重启网易云」才给长宽限；直接退出音乐软件的话不许赖着不走
	if(bHasSongNow)
		s_GlowHoldUntil = IslandNowSec() + 3.0;
	if(MusicCdpIsRestarting())
		s_GlowHoldUntil = IslandNowSec() + 25.0;
	const float GlowHoldA = bHasSongNow ? 1.0f : std::clamp((float)((s_GlowHoldUntil - IslandNowSec()) / 3.0), 0.0f, 1.0f);
	if(g_Config.m_ClIslandGlow && (bHasSongNow || GlowHoldA > 0.0f))
	{
		const ColorRGBA GlowBase = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClIslandGlowColor, false));
		const float BreathTime = (float)((double)time_get() / (double)time_freq());
		const float BreathSpeed = 2.0f * 3.14159265f / 2.6f;
		// 滑条控制的是「范围」：整圈光晕往外扩多少，亮度曲线不动。
		// 所以拉小不会变暗、拉大也不会变亮，只是厚度变。
		const float RangeScale = std::clamp((float)g_Config.m_ClIslandGlowStrength / 100.0f, 0.0f, 1.0f);
		// 呼吸只叠在亮度上。14 层是一层盖一层叠上去的，合成 alpha 是 1-Π(1-a)，
		// 不是把 a 相加——直接乘系数会让里圈偏亮三成（0.727 对 0.535），
		// 看着就是一道「内深外浅」的硬亮边。这里按里圈（d=0）反算真正的叠合比。
		const float Breath = 0.5f + 0.5f * sinf(BreathTime * BreathSpeed + 1.2f);
		const float Phase = (0.020f + 0.055f * Breath) / 0.075f;
		float KeepNow = 1.0f, KeepFull = 1.0f;
		for(int i = 0; i < 14; i++)
		{
			const float Ti = (float)i / 13.0f;
			const float LayerMax = 0.075f * (1.0f - Ti) * (1.0f - Ti) * 1.2f;
			KeepFull *= (1.0f - LayerMax);
			KeepNow *= (1.0f - LayerMax * Phase);
		}
		const float GlowA = (1.0f - KeepNow) / (1.0f - KeepFull);

		// 开播放器那 0.35 秒里岛会先变宽变高，光晕这时候不该抢戏：等变换基本做完再淡进来
		const float GlowFade = bHasSongNow ? std::clamp((S - 0.82f) / 0.18f, 0.0f, 1.0f) : 1.0f;
		// 烘贴图时按「岛高 46、内圆角 R=23」做的。岛矮的时候（折叠信息条 17、只带歌名 30）
		// 如果还按 46 的尺寸画，环的内圆角 23 会比胶囊自己的圆角大一圈，光晕看着忽胖忽瘦。
		// 按岛高等比缩放角块，内圆角就恒等于 IslandH/2，任何高度下都贴着胶囊
		const float kScale = IslandH / 46.0f;
		if(RangeScale >= 0.12f)
		{
			const int Key = (int)(RangeScale * 100.0f + 0.5f);
			if(Key != s_IslandGlowKey || !s_IslandGlowTex.IsValid())
				BakeIslandGlow(Graphics(), (float)Key / 100.0f, Key);

			if(s_IslandGlowTex.IsValid())
			{
				const float Margin = 18.0f * RangeScale * kScale;
				const float GlowX = Left - Margin;
				const float GlowY = Top - Margin;
				const float GlowW = IslandW + Margin * 2.0f;
				const float GlowH = IslandH + Margin * 2.0f;
				// 角块固定画成烘好时的大小（R+M），中段拉长——这样环的内圆角半径
				// 永远等于胶囊自己的 23，范围再小也不会缩进胶囊里面去
				float IC = (float)s_IslandGlowCornerUI * kScale;
				const float HalfMin = std::min(GlowW, GlowH) * 0.5f;
				if(IC > HalfMin)
					IC = HalfMin;

				const float N = (float)s_IslandGlowSize;
				const float T = 0.5f / N;   // UV 向内缩半个 texel，避免切片边界露细缝
				const float B[4] = {0.0f, (float)s_IslandGlowCorner, (float)(s_IslandGlowCorner + s_IslandGlowMid), N};
				float auLo[3], auHi[3];
				for(int k = 0; k < 3; k++)
				{
					auLo[k] = B[k] / N + T;
					auHi[k] = B[k + 1] / N - T;
				}
				const float ax[4] = {GlowX, GlowX + IC, GlowX + GlowW - IC, GlowX + GlowW};
				const float ay[4] = {GlowY, GlowY + IC, GlowY + GlowH - IC, GlowY + GlowH};

				Graphics()->WrapClamp();
				Graphics()->TextureSet(s_IslandGlowTex);
				Graphics()->BlendNormal();
				Graphics()->QuadsBegin();
				Graphics()->SetColor(GlowBase.r, GlowBase.g, GlowBase.b, GlowA * GlowFade * GlowHoldA);
				// 依次拼 9 块：每次只换 UV 和四个角点，顶点追加到同一个缓冲，
				// 真正提交在 QuadsEnd() -> FlushVertices()，所以这里仍然只有一条 draw
				for(int iy = 0; iy < 3; iy++)
					for(int ix = 0; ix < 3; ix++)
					{
						Graphics()->QuadsSetSubsetFree(auLo[ix], auLo[iy], auHi[ix], auLo[iy], auLo[ix], auHi[iy], auHi[ix], auHi[iy]);
						const IGraphics::CFreeformItem Item(ax[ix], ay[iy], ax[ix + 1], ay[iy], ax[ix], ay[iy + 1], ax[ix + 1], ay[iy + 1]);
						Graphics()->QuadsDrawFreeform(&Item, 1);
					}
				Graphics()->QuadsEnd();
				Graphics()->WrapNormal();
			}
		}
	}
	// 这圈高光不能用 DrawCapsuleAA：它生成的贴图 RGB 是 0，而 quad.frag 是 TexColor*QuadColor，
	// 白描边会被画成半透明黑，在亮起来的光晕上压出一条暗线（范围越大越明显）。
	// DrawRect 走白色贴图，颜色是真的。
	Graphics()->DrawRect(Left, Top, IslandW, IslandH, ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f + 0.06f * E), IGraphics::CORNER_ALL, IslandH / 2.0f);
	DrawCapsuleAA(Graphics(), Left + 1.0f, Top + 1.0f, IslandW - 2.0f, IslandH - 2.0f, ColorRGBA(0.0f, 0.0f, 0.0f, Alpha));

	if(E < 0.99f)
	{
		// 不再画左上角那个小方点：和圆形封面挤在一起很难看
	}

	if(E < 0.99f)
	{
		// 胶囊被歌曲信息撑宽后，这三项改为整体居中；但左边要让开圆形封面，不能压上去
		const float TextTotal = TotalText + Gap * (VisParts > 1 ? VisParts - 1 : 0);
		// 没歌时（折叠条只有信息）左边不再留封面位，否则整行会被推出去、压到右边缘外
		const float CoverSpace = (CoverD + 8.0f) * S;
		const float MinX = Left + Pad + CoverSpace;
		float x = std::max(Left + (IslandW - TextTotal) / 2.0f, MinX);
		// 右边界兜底：宁可往左挪，也不许「0ms」这种末尾项凸出胶囊
		const float MaxX = Left + IslandW - Pad - TextTotal;
		if(x > MaxX)
			x = std::max(MinX, MaxX);
		const float y = Top + (17.0f - FontSize) / 2.0f;
		for(int i = 0; i < NumParts; i++)
		{
			if(aWidths[i] <= 0.0f)
				continue;
			const float A = 1.0f - E;
			if(i == 0)
				TextRender()->TextColor(1.0f, 0.93f, 0.75f, A); // 现实时间：暖黄
			else if(i == 2)
				TextRender()->TextColor(0.75f, 1.0f, 0.80f, A); // 帧率：淡绿
			else if(i == 3)
				TextRender()->TextColor(0.72f, 0.92f, 1.0f, A); // 人数：淡青
			else
				TextRender()->TextColor(0.85f, 0.9f, 1.0f, A);
			TextRender()->Text(x, y, FontSize, apParts[i], -1.0f);
			x += aWidths[i] + Gap;
		}
	}

	// 折叠态的第二行：歌名（左）+ 时间（右）+ 底部细进度条
	// 透明度和 S 一起淡入淡出：没歌时这一行整体消失，岛也就只剩一条信息条
	if(S > 0.02f && E < 0.4f)
	{
		const float A = std::clamp(1.0f - E * 3.0f, 0.0f, 1.0f) * S;
		if(A > 0.01f)
		{
			const float RowTop = Top + 16.5f;
			const float TimeSize = 5.0f;
			// 右侧可用区：封面占左边，文字/进度条都从这里开始，保证圆形在进度条的左边
			const float RightX = Left + IslandW - Pad;
			const float TextX = Left + Pad + CoverD + 8.0f;
			const float TimeW = MeasureTextCached(TextRender(), TimeSize, aSongTime);

			// 左边圆形封面：贴左、竖直居中（不再缩到左下角），播放时慢慢转，暂停定格
			const float CoverCx = Left + Pad + CoverD / 2.0f;
			const float CoverCy = Top + IslandH / 2.0f;
			if(s_CoverCircleValid)
			{
				Graphics()->WrapClamp();
				Graphics()->TextureSet(s_CoverCircleTex);
				Graphics()->QuadsBegin();
				Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.95f * A);
				Graphics()->QuadsSetRotation(s_CoverAngle);
				const IGraphics::CQuadItem CoverQuad(CoverCx - CoverD / 2.0f, CoverCy - CoverD / 2.0f, CoverD, CoverD);
				Graphics()->QuadsDrawTL(&CoverQuad, 1);
				Graphics()->QuadsSetRotation(0.0f);
				Graphics()->QuadsEnd();
				Graphics()->WrapNormal();
			}
			else
			{
				// DrawCircle 内部直接调 QuadsDrawFreeform，必须自己开 quads 块，否则断言
				Graphics()->TextureClear();
				Graphics()->QuadsBegin();
				Graphics()->SetColor(0.20f, 0.21f, 0.24f, 0.9f * A);
				Graphics()->DrawCircle(CoverCx, CoverCy, CoverD / 2.0f, 16);
				Graphics()->QuadsEnd();
				const float IconS = 6.0f;
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.5f * A);
				TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
				const float IconW = TextRender()->TextWidth(IconS, FontIcon::MUSIC, -1, -1.0f);
				TextRender()->Text(CoverCx - IconW / 2.0f, CoverCy - IconS / 2.0f, IconS, FontIcon::MUSIC, -1.0f);
				TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
			}

			// 长度固定后歌名可能太长：超宽就按字符截断加省略号，不能压到右边的播放时间
			const float TitleMaxW = RightX - TimeW - 6.0f - TextX;
			char aTitleFit[128];
			str_copy(aTitleFit, s_aTitleLine);
			float TitleSize = 6.0f;
			if(TextRender()->TextWidth(TitleSize, aTitleFit, -1, -1.0f) > TitleMaxW)
			{
				TitleSize = 5.0f;
				if(TextRender()->TextWidth(TitleSize, aTitleFit, -1, -1.0f) > TitleMaxW)
				{
					const int Len = str_length(aTitleFit);
					for(int n = Len - 1; n > 0; n--)
					{
						char aTmp[128];
						str_copy(aTmp, aTitleFit);
						aTmp[n] = '\0';
						str_append(aTmp, "...", sizeof(aTmp));
						if(TextRender()->TextWidth(TitleSize, aTmp, -1, -1.0f) <= TitleMaxW)
						{
							str_copy(aTitleFit, aTmp);
							break;
						}
					}
				}
			}
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.9f * A);
			TextRender()->Text(TextX, RowTop, TitleSize, aTitleFit, -1.0f);
			TextRender()->TextColor(0.80f, 0.82f, 0.88f, A);
			// 时间跟着下面那条进度条的右端对齐（进度条不再顶到 RightX）
			const float MiniBarW = (RightX - TextX) * 0.97f;
			TextRender()->Text(TextX + MiniBarW - TimeW, RowTop + 0.5f, TimeSize, aSongTime, -1.0f);

			if(SongDurMs > 0)
			{
				// 进度条只在右侧区域里走（封面左边），不再横穿到胶囊边缘外
				const float BarY = RowTop + 9.0f;
				const float BarX = TextX;
				const float BarW = MiniBarW;
				const float Progress = std::clamp((float)PosMs / (float)SongDurMs, 0.0f, 1.0f);
				Graphics()->DrawRect(BarX, BarY, BarW, 2.0f, ColorRGBA(0.30f, 0.30f, 0.32f, 0.8f * A), IGraphics::CORNER_ALL, 1.0f);
				if(Progress > 0.0f)
					Graphics()->DrawRect(BarX, BarY, BarW * Progress, 2.0f, ColorRGBA(0.92f, 0.22f, 0.26f, A), IGraphics::CORNER_ALL, 1.0f);
			}
		}
	}

	if(E > 0.74f)
	{
		// 内容的出现窗口收窄到 E 0.75~0.95：展开时先等胶囊长到接近全尺寸、内容再出来；
		// 收起时内容在头 1/4 段里先撤干净，剩下的只有空框收回，不会出现「框收完了进度条还挂在外面」
		const float ContentA = std::clamp((E - 0.75f) / 0.20f, 0.0f, 1.0f);

		// 左侧专辑封面：同样是圆形（和折叠态那张转盘同一份纹理），播放时一起转
		// 左边距 9 而不是 12：右侧时间/胶囊那一行落在胶囊圆弧里，弧线本身往里收，
		// 视觉上右内边距只有 ~9 个单位，封面也跟着收到 9 才对得上。
		const float CoverS = 32.0f * E;
		const float CoverX = Left + 8.0f;
		const float CoverY = Top + (IslandH - CoverS) / 2.0f;
		// 封面外圈一层很淡的白色光斑：让封面像「浮」在卡片上，比加阴影更接近 iOS 观感
		DrawSoftGlow(Graphics(), ColorRGBA(1.0f, 1.0f, 1.0f, 0.13f * ContentA),
			CoverX - CoverS * 0.45f, CoverY - CoverS * 0.45f, CoverS * 1.9f, CoverS * 1.9f);
		if(s_CoverCircleValid)
		{
			// 纹理图必须用 Quads 绘制，DrawRect 是纯色 UI 矩形会画成白块
			Graphics()->WrapClamp();
			Graphics()->TextureSet(s_CoverCircleTex);
			Graphics()->QuadsBegin();
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, ContentA);
			Graphics()->QuadsSetRotation(s_CoverAngle);
			const IGraphics::CQuadItem CoverQuad(CoverX, CoverY, CoverS, CoverS);
			Graphics()->QuadsDrawTL(&CoverQuad, 1);
			Graphics()->QuadsSetRotation(0.0f);
			Graphics()->QuadsEnd();
			Graphics()->WrapNormal();
		}
		else if(s_CoverTexValid)
		{
			// 圆版还没裁好（刚加载那几帧）就先拿方图顶着，不至于空一块
			Graphics()->WrapClamp();
			Graphics()->TextureSet(s_CoverTex);
			Graphics()->QuadsBegin();
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, ContentA);
			const IGraphics::CQuadItem CoverQuad(CoverX, CoverY, CoverS, CoverS);
			Graphics()->QuadsDrawTL(&CoverQuad, 1);
			Graphics()->QuadsEnd();
			Graphics()->WrapNormal();
		}
		else
		{
			Graphics()->TextureClear();
			Graphics()->QuadsBegin();
			Graphics()->SetColor(0.16f, 0.17f, 0.20f, ContentA);
			Graphics()->DrawCircle(CoverX + CoverS / 2.0f, CoverY + CoverS / 2.0f, CoverS / 2.0f, 32);
			Graphics()->QuadsEnd();
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.5f * ContentA);
			TextRender()->SetFontPreset(EFontPreset::ICON_FONT);
			const float IconS = 18.0f;
			const float Iw = TextRender()->TextWidth(IconS, FontIcon::MUSIC, -1, -1.0f);
			TextRender()->Text(CoverX + (CoverS - Iw) / 2.0f, CoverY + (CoverS - IconS) / 2.0f, IconS, FontIcon::MUSIC, -1.0f);
			TextRender()->SetFontPreset(EFontPreset::DEFAULT_FONT);
		}

		// 右侧内容区（歌名 + 按钮），避开封面。
		// 左右各留 12px 边距，胶囊两端的圆弧才不会吃掉文字；两端对称，视觉才不歪
		const float Margin = 14.0f;
		const float ContentX = Left + 8.0f + 32.0f + 8.0f;
		const float RightX = Left + IslandW - Margin;
		const float ContentW = RightX - ContentX;
		// 歌名用 SMTC 的「歌名 - 歌手」，比窗口标题干净（不带播放器后缀）
		const char *pTitle = s_aTitleLine;
		// 歌名按整条胶囊的正中排版（不是按「封面右边那半截」的正中），视觉才不偏右
		const float CenterX = Left + IslandW / 2.0f;
		// 右上角「网易 / QQ」两颗歌词源小胶囊的位置（先算出来，歌名排版要给它们让位）
		const float PillW = 18.0f;
		const float PillH = 7.0f;
		const float PillGap = 3.0f;
		const float PillY = Top + 3.5f;
		const float PillQqX = RightX - PillW;
		const float PillNeX = PillQqX - PillGap - PillW;
		// ① 歌词总开关：一颗「词」胶囊，放在网易胶囊左边
		const float PillLyricW = 13.0f;
		const float PillLyricX = PillNeX - PillGap - PillLyricW;
		// 「重启」胶囊：只在「正在用网易」的时候出现（QQ 模式不显示）
		// 放在整条岛的最左边（封面右侧），右上角整行都让给歌名：歌名能铺开约两倍长度
		const float PillResetW = 21.0f;
		const bool bShowReset = !s_bUseQQSource;
		const float PillResetX = ContentX;
		// 歌名可用的横向区间：左边让开重启胶囊，右边让开「词 / 网易 / QQ」那一组
		const float TitleLeftLimit = (bShowReset ? PillResetX + PillResetW : ContentX) + 4.0f;
		const float TitleRightLimit = PillLyricX - 4.0f;
		// 不再以胶囊正中为轴，而是在这段空档里居中，左右两侧的留白才均匀
		const float TitleCX = (TitleLeftLimit + TitleRightLimit) * 0.5f;
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, ContentA);
		float TitleSize = 7.0f;
		// 歌名和歌手分两行：上排歌名（亮白大字），下排歌手（灰白小字）。
		// 一行塞不下的长名字挤在一起必然不好看，拆两行各自居中反而干净。
		const float TitleMaxW = std::min(ContentW - 4.0f, TitleRightLimit - TitleLeftLimit);
		const char *pArtist = s_aLastArtist;
		// 歌名里已经带了「 - 歌手」就先切掉，避免歌手被画两遍
		char aTitleBuf[256];
		str_copy(aTitleBuf, pTitle, sizeof(aTitleBuf));
		if(pArtist[0])
		{
			char aSuffix[300];
			str_format(aSuffix, sizeof(aSuffix), " - %s", pArtist);
			const int TLen = str_length(aTitleBuf);
			const int SLen = str_length(aSuffix);
			if(TLen > SLen && str_comp_nocase(aTitleBuf + TLen - SLen, aSuffix) == 0)
				aTitleBuf[TLen - SLen] = 0;
		}
		// 按可用宽度缩字号，缩到底还放不下就逐字裁 + 省略号
		// 两条路径都走二分：TextWidth 是逐字形查表，原来的「每次减 0.5 / 每次少一个字节」
		// 最坏要调用几百次，而展开态每帧都会跑一遍。二分把它压到十几次，
		// 结果保持一致（字号仍落在 0.5 的倍数上，截断点仍是满足宽度的最长前缀）。
		auto FitText = [&](char *pBuf, int BufSize, float &Size, float Room, float MinSize) {
			if(TextRender()->TextWidth(Size, pBuf, -1, -1.0f) > Room)
			{
				float Lo = MinSize, Hi = Size;
				if(TextRender()->TextWidth(MinSize, pBuf, -1, -1.0f) <= Room)
				{
					for(int Iter = 0; Iter < 10; Iter++)
					{
						const float Mid = (Lo + Hi) * 0.5f;
						if(TextRender()->TextWidth(Mid, pBuf, -1, -1.0f) > Room)
							Hi = Mid;
						else
							Lo = Mid;
					}
					Size = std::max(MinSize, floorf(Lo * 2.0f) * 0.5f);
				}
				else
				{
					Size = MinSize;
				}
			}
			if(TextRender()->TextWidth(Size, pBuf, -1, -1.0f) > Room)
			{
				const float EllW = TextRender()->TextWidth(Size, "…", -1, -1.0f);
				const float Target = Room - EllW;
				int Lo = 1, Hi = str_length(pBuf);
				if(TextRender()->TextWidth(Size, pBuf, 1, -1.0f) <= Target)
				{
					while(Lo < Hi)
					{
						const int Mid = (Lo + Hi + 1) / 2;
						if(TextRender()->TextWidth(Size, pBuf, Mid, -1.0f) <= Target)
							Lo = Mid;
						else
							Hi = Mid - 1;
					}
				}
				char aTrim[300];
				str_utf8_truncate(aTrim, sizeof(aTrim), pBuf, std::max(Lo, 1));
				str_format(pBuf, BufSize, "%s…", aTrim);
			}
		};

			FitText(aTitleBuf, sizeof(aTitleBuf), TitleSize, TitleMaxW, 4.0f);
		const float TitleW = TextRender()->TextWidth(TitleSize, aTitleBuf, -1, -1.0f);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, ContentA);
		TextRender()->Text(TitleCX - TitleW / 2.0f, Top + 4.5f, TitleSize, aTitleBuf, -1.0f);

		if(pArtist[0])
		{
			char aArtistBuf[256];
			str_copy(aArtistBuf, pArtist, sizeof(aArtistBuf));
			float ArtistSize = 5.0f;
			FitText(aArtistBuf, sizeof(aArtistBuf), ArtistSize, TitleMaxW, 4.0f);
			const float ArtistW = TextRender()->TextWidth(ArtistSize, aArtistBuf, -1, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.62f * ContentA);
			TextRender()->Text(TitleCX - ArtistW / 2.0f, Top + 12.0f, ArtistSize, aArtistBuf, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, ContentA);
		}

		// 用 NativeMousePressed(1) 检测左键（绝对鼠标模式下 KeyPress 无效），自己做边沿
		static bool s_MouseWasDown = false;
		const bool MouseDown = Input()->NativeMousePressed(1);
		const bool Clicked = MouseDown && !s_MouseWasDown;
		s_MouseWasDown = MouseDown;

		// ① 歌词总开关：「词」胶囊，亮 = 开，暗 = 关。关掉时卡面歌词和
		// 屏幕底部那行一起停，只留歌名/封面/进度。
		{
			const float PillSize = 4.0f;
			const vec2 Mouse = IslandMousePos(Width, Height);
			const bool bLyricOn = g_Config.m_ClIslandLyric;
			const bool Hovered = Mouse.x >= PillLyricX && Mouse.x <= PillLyricX + PillLyricW && Mouse.y >= PillY && Mouse.y <= PillY + PillH;
			if(bLyricOn)
				DrawCapsuleAA(Graphics(), PillLyricX, PillY, PillLyricW, PillH, ColorRGBA(0.24f + 0.06f * (Hovered ? 1.0f : 0.0f), 0.62f, 0.40f, ContentA));
			else
			{
				const float G = Hovered ? 0.36f : 0.22f;
				DrawCapsuleAA(Graphics(), PillLyricX, PillY, PillLyricW, PillH, ColorRGBA(G, G, G + 0.06f, 0.9f * ContentA));
			}
			const char *pLabel = "词";
			const float Tw = TextRender()->TextWidth(PillSize, pLabel, -1, -1.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, bLyricOn ? ContentA : 0.6f * ContentA);
			TextRender()->Text(PillLyricX + (PillLyricW - Tw) / 2.0f, PillY + (PillH - PillSize) / 2.0f - 0.5f, PillSize, pLabel, -1.0f);
			if(Clicked && Hovered)
			{
				if(bLyricOn)
				{
					// 关词不用提示，直接关
					g_Config.m_ClIslandLyric = 0;
				}
				else
				{
					// 开词前先弹提示窗：建议点「重启」校准、让网易停在歌词页。
					// 只提示一次，之后点「词」直接开；提示走 3.5 秒自己收，不用点。
					// 每次进游戏后的第一次开词才弹校准提示；本次已弹过、再点「词」就直接开。
					// 提示开关只当总开关用，弹完不改配置值，设置里的勾一直都在。
					static bool s_LyricNoticeShownThisRun = false;
					if(g_Config.m_ClIslandLyricNotice && !s_LyricNoticeShownThisRun)
					{
						s_LyricNoticeShownThisRun = true;
						s_LyricAskOpen = true;
						s_LyricAskOpenTime = time_get();
					}
					else
						g_Config.m_ClIslandLyric = 1;
				}
			}
		}

		// 「重启网易」胶囊：只在用网易的模式下出现。点了立刻走带调试端口的重启，
		// 不等那 3 分钟闸门，方便歌词/进度一直对不上时手动救一下。
		if(bShowReset)
		{
			const float PillSize = 4.0f;
			const vec2 Mouse = IslandMousePos(Width, Height);
			const bool Hovered = Mouse.x >= PillResetX && Mouse.x <= PillResetX + PillResetW && Mouse.y >= PillY && Mouse.y <= PillY + PillH;
			const float G = Hovered ? 0.34f : 0.22f;
			DrawCapsuleAA(Graphics(), PillResetX, PillY, PillResetW, PillH, ColorRGBA(G + 0.06f, G, G, 0.9f * ContentA));
			const char *pLabel = "重启";
			const float Tw = TextRender()->TextWidth(PillSize, pLabel, -1, -1.0f);
			TextRender()->TextColor(1.0f, 0.92f, 0.92f, Hovered ? ContentA : 0.72f * ContentA);
			TextRender()->Text(PillResetX + (PillResetW - Tw) / 2.0f, PillY + (PillH - PillSize) / 2.0f - 0.5f, PillSize, pLabel, -1.0f);
			if(Clicked && Hovered)
				MusicCdpEnsurePort();
		}

		// 歌词源切换：右上角两颗小胶囊（网易 / QQ）。
		{
			const float PillSize = 4.0f;
			const vec2 Mouse = IslandMousePos(Width, Height);
			const int SrcMode = g_Config.m_ClIslandLyricSource;
			const bool bQQActive = s_bUseQQSource;
			for(int i = 0; i < 2; i++)
			{
				const bool bIsQQ = i == 1;
				const float X = bIsQQ ? PillQqX : PillNeX;
				const char *pLabel = bIsQQ ? "QQ" : "网易";
				const bool bActive = bQQActive == bIsQQ;
				const bool Hovered = Mouse.x >= X && Mouse.x <= X + PillW && Mouse.y >= PillY && Mouse.y <= PillY + PillH;
				if(bActive)
				{
					// 选中的那颗垫一层品牌色光斑：一眼能看出当前生效的是谁；未选中的不发光
					const ColorRGBA PillGlow = bIsQQ ? ColorRGBA(0.98f, 0.82f, 0.30f, 0.30f * ContentA) : ColorRGBA(0.95f, 0.30f, 0.32f, 0.30f * ContentA);
					DrawSoftGlow(Graphics(), PillGlow, X - PillW * 0.45f, PillY - PillH * 0.9f, PillW * 1.9f, PillH * 2.8f);
					DrawCapsuleAA(Graphics(), X, PillY, PillW, PillH, ColorRGBA(0.09f, 0.09f, 0.10f, ContentA));
				}
				else
				{
					const float R = Hovered ? 0.36f : 0.22f;
					const float G = Hovered ? 0.38f : 0.24f;
					const float B = Hovered ? 0.42f : 0.28f;
					DrawCapsuleAA(Graphics(), X, PillY, PillW, PillH, ColorRGBA(R, G, B, 0.9f * ContentA));
				}
				const float Tw = TextRender()->TextWidth(PillSize, pLabel, -1, -1.0f);
				if(bActive)
				{
					// 选中就用品牌色写字：网易红、QQ 黄
					if(bIsQQ)
						TextRender()->TextColor(0.98f, 0.82f, 0.30f, ContentA);
					else
						TextRender()->TextColor(0.95f, 0.30f, 0.32f, ContentA);
				}
				else
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.65f * ContentA);
				TextRender()->Text(X + (PillW - Tw) / 2.0f, PillY + 1.5f, PillSize, pLabel, -1.0f);
				if(Hovered && Clicked)
				{
					// 点当前生效的那颗 = 回到「自动」
					const int ThisMode = bIsQQ ? 2 : 1;
					g_Config.m_ClIslandLyricSource = SrcMode == ThisMode ? 0 : ThisMode;
				}
			}
		}
		const float BW = 14.0f * E;
		const float BH = 14.0f * E;
		// 9 -> 11：原来三个按钮的底边被底部进度条压住（圆的底弧切掉一块），整体上提 2 个单位
		const float BY = Top + IslandH - BH - 11.0f;
		// 三个按钮以胶囊正中为轴左右对称，播放键落在正中，看着才是「居中」
		const float BtnPrevX = CenterX - 56.0f;
		const float BtnPlayX = CenterX - BW / 2.0f;
		const float BtnNextX = CenterX + 40.0f;
		// 中间按钮：播放中显示暂停图标，暂停时显示播放图标
		const char *pPlayIcon = s_IsPlaying ? FontIcon::PAUSE : FontIcon::PLAY;
		// 空格请求先取走，避免同一帧内被清两次
		const bool bSpaceToggle = s_bSpaceToggle;
		s_bSpaceToggle = false;
		// 播放中给中间那颗键垫一层红光：暂停时收掉，不整块 UI 都在发光
		if(s_IsPlaying)
			DrawSoftGlow(Graphics(), ColorRGBA(0.85f, 0.22f, 0.26f, 0.32f * ContentA),
				BtnPlayX - BW * 0.55f, BY - BH * 0.55f, BW * 2.1f, BH * 2.1f);
#if defined(CONF_FAMILY_WINDOWS)
		// 选了网易时，直接用 CDP 点网易云自己的按钮 —— 系统媒体键是全局广播，
		// Windows 会把它投给「当前活跃」的媒体会话（常常是同样开着的 QQ 音乐），
		// 那就变成了「在网易听歌，按下一首却跳到 QQ」。CDP 点是精确投递给网易云的。
		const bool bNeteaseTarget = (g_Config.m_ClIslandLyricSource == 1);
		if(DrawMusicButton(Width, Height, BtnPrevX, BY, BW, BH, FontIcon::BACKWARD_STEP, Clicked, false, ContentA))
		{
			if(bNeteaseTarget && CdpOk)
				MusicCdpCommand("(()=>{const e=document.querySelector('.cmd-icon-pre')||document.querySelector('.cmd-icon-backward');if(e)(e.closest('button')||e).click()})()");
			else
				SendMediaCommand(0xB1);
		}
		if(DrawMusicButton(Width, Height, BtnPlayX, BY, BW, BH, pPlayIcon, Clicked, true, ContentA) || bSpaceToggle)
		{
			if(bNeteaseTarget && CdpOk)
				MusicCdpCommand("(()=>{const e=document.querySelector('.cmd-icon-play')||document.querySelector('.cmd-icon-pause');if(e)(e.closest('button')||e).click()})()");
			else
				SendMediaCommand(0xB3);
			// 媒体键是播放/暂停切换：先把当前位置钉住，再以「现在」为新基准翻转状态
			if(s_SongDurationMs > 0 && PosMs > s_SongDurationMs)
				PosMs = s_SongDurationMs;
			s_PosMs = PosMs;
			s_PosTick = time_get();
			s_bPlaying = !s_bPlaying;
			s_IsPlaying = s_bPlaying;
		}
		if(DrawMusicButton(Width, Height, BtnNextX, BY, BW, BH, FontIcon::FORWARD_STEP, Clicked, false, ContentA))
		{
			if(bNeteaseTarget && CdpOk)
				MusicCdpCommand("(()=>{const e=document.querySelector('.cmd-icon-next');if(e)(e.closest('button')||e).click()})()");
			else
				SendMediaCommand(0xB0);
		}
#else
		DrawMusicButton(Width, Height, BtnPrevX, BY, BW, BH, FontIcon::BACKWARD_STEP, false, false, ContentA);
		DrawMusicButton(Width, Height, BtnPlayX, BY, BW, BH, pPlayIcon, false, true, ContentA);
		DrawMusicButton(Width, Height, BtnNextX, BY, BW, BH, FontIcon::FORWARD_STEP, false, false, ContentA);
#endif

		// 进度条：卡片底部一条细线，灰色底 + 红色已播放。只作显示，不能拖动。
		if(SongDurMs > 0)
		{
			// 底部单独留一行放「进度条 + 时间」，别再和按钮挤在一起
			const int NowSec = (int)(PosMs / 1000);
			const int DurSec = (int)(SongDurMs / 1000);
			char aTimeText[64];
			str_format(aTimeText, sizeof(aTimeText), "%02d:%02d / %02d:%02d", NowSec / 60, NowSec % 60, DurSec / 60, DurSec % 60);
			const float TimeSize = 5.0f;
			const float TimeW = TextRender()->TextWidth(TimeSize, aTimeText, -1, -1.0f);
			const float BarX = ContentX;
			const float RightEdge = RightX;
			const float BarY = Top + IslandH - 8.5f;
			const float BarW = std::max(20.0f, RightEdge - TimeW - 6.0f - BarX);

			const float Progress = std::clamp((float)PosMs / (float)SongDurMs, 0.0f, 1.0f);
			Graphics()->DrawRect(BarX, BarY, BarW, 2.0f, ColorRGBA(0.30f, 0.30f, 0.32f, 0.8f * ContentA), IGraphics::CORNER_ALL, 1.0f);
			if(Progress > 0.0f)
				Graphics()->DrawRect(BarX, BarY, BarW * Progress, 2.0f, ColorRGBA(0.92f, 0.22f, 0.26f, ContentA), IGraphics::CORNER_ALL, 1.0f);
			// 播放头：一个小圆点压在已播放线的末端，视觉上有一根“指针”
			Graphics()->TextureClear();
			Graphics()->QuadsBegin();
			Graphics()->SetColor(0.95f, 0.32f, 0.34f, ContentA);
			Graphics()->DrawCircle(BarX + BarW * Progress, BarY + 1.0f, 2.3f, 16);
			Graphics()->QuadsEnd();

			TextRender()->TextColor(0.80f, 0.82f, 0.88f, ContentA);
			TextRender()->Text(RightEdge - TimeW, BarY - 1.5f, TimeSize, aTimeText, -1.0f);
		}

		// 画 DDNet 菜单同款光标，并隐藏 Windows 系统箭头（控制台打开时让位给系统指针）
		if(!GameClient()->m_GameConsole.IsActive())
		{
			SDL_ShowCursor(SDL_DISABLE);
			RenderTools()->RenderCursor(IslandMousePos(Width, Height), 12.0f);
		}
	}

	// 歌词：有 QRC 就画「逐字已唱/未唱」，否则退回整行。
	// 「词」总开关关掉时整块都不画（底部那行也一起走 m_ClIslandLyric）。
	// 退出音乐软件后标题为空，缓存里的歌词不该继续留在屏幕底部：
	// 跟着「还有没有歌」一起收，最多多留 2 秒（s_bSongTarget 的防抖）
	// 过场用的状态：这一帧画没画歌词、最后一行画的是什么，供「收线」动画复用
	static char s_aLyricKeep[256] = "";
	static float s_LyricKeepSize = 8.0f;
	static float s_LyricKeepY = 0.0f;
	static ColorRGBA s_LyricKeepColor = ColorRGBA(1.0f, 0.86f, 0.42f, 1.0f);
	static double s_LyricKeepAt = 0.0;
	static bool s_bLyricDrew = false;
	const bool bLyricDrewPrev = s_bLyricDrew;
	s_bLyricDrew = false;

	if(g_Config.m_ClIslandLyric && (bHasSongNow || s_bSongTarget || MusicCdpIsRestarting()))
	{
		// 记下这一帧真正画出来的那一行：关词、歌停、退软件时拿它做反向收线
		auto NoteLyricLine = [&](const char *pText, float Size, float Y, const ColorRGBA &Col) {
			if(!pText || !pText[0])
				return;
			s_bLyricDrew = true;
			s_LyricKeepAt = IslandNowSec();
			str_copy(s_aLyricKeep, pText, sizeof(s_aLyricKeep));
			s_LyricKeepSize = Size;
			s_LyricKeepY = Y;
			s_LyricKeepColor = Col;
		};
		const float LyricFontSize = 7.0f;
		const float LyricY = Height - 12.0f;
		const SQrcLine *pQrcLine = nullptr;
		// 手动微调也要作用到逐字渲染上，否则调了等于没调
		const int64_t LyricPosMs = PosMs + g_Config.m_ClIslandLyricOffsetMs;
		// ---- 歌词「开电视」过场：以行为中轴，宽度从中间向两侧展开 ----
		// 换句、换歌、刚开词都算一次「开机」：0.26 秒内从一条竖线摊到全宽，用剪裁实现，不重排文字
		auto TvReveal = [&](const char *pKey) -> float {
			// 只在「整块歌词刚出现」时开机：开词、换歌、重新回到有词状态。
			// 逐句切换不做这个过场（字句之间本来就有一层淡入），只有开关词和消失才有收放
			static double s_TvStart = 0.0;
			static bool s_bSeen = false;
			(void)pKey;
			if(!bLyricDrewPrev)
				s_TvStart = IslandNowSec();
			s_bSeen = true;
			const double Dur = 0.34;
			const double El = IslandNowSec() - s_TvStart;
			if(El >= Dur)
				return 1.0f;
			const float T = (float)(El / Dur);
			return T * T * (3.0f - 2.0f * T);
		};
		auto TvClipOn = [&](float CenterX, float Y, float FullW, float H, float R) -> bool {
			if(R >= 0.999f || FullW <= 0.0f)
				return false;
			const float Need = std::max(1.0f, FullW * R);
			const float XScale = Graphics()->ScreenWidth() / Width;
			const float YScale = Graphics()->ScreenHeight() / Height;
			Graphics()->ClipEnable((int)std::round((CenterX - Need / 2.0f) * XScale), (int)std::round((Y - 1.0f) * YScale),
				(int)std::max(1.0f, std::round(Need * XScale)), (int)std::max(1.0f, std::round((H + 2.0f) * YScale)));
			return true;
		};

		if(g_Config.m_ClIslandLyric && !s_vQrcLines.empty())
		{
			for(const SQrcLine &Line : s_vQrcLines)
			{
				if((int64_t)Line.m_StartMs <= LyricPosMs)
					pQrcLine = &Line;
				else
					break;
			}
		}

		if(pQrcLine && !pQrcLine->m_Text.empty())
		{
			const std::string &Text = pQrcLine->m_Text;
			std::vector<std::string> vChars;
			LyricSplitChars(Text, &vChars);
			// 每个字各自的时间窗：QRC 的 word 可能是一整个词，段内按字数等分，
			// 这样不管解析出来的粒度是「字」还是「词」，推进都是连续的
			std::vector<double> vStart, vDur;
			for(const SQrcWord &Word : pQrcLine->m_vWords)
			{
				std::vector<std::string> vWordChars;
				LyricSplitChars(Word.m_Text, &vWordChars);
				const int Count = (int)vWordChars.size();
				if(Count <= 0)
					continue;
				for(int c = 0; c < Count; c++)
				{
					vStart.push_back((double)Word.m_StartMs + (double)Word.m_LenMs * c / (double)Count);
					vDur.push_back((double)Word.m_LenMs / (double)Count);
				}
			}
			if(vStart.size() != vChars.size())
			{
				// 没有逐字数据、或解析粒度和文本对不上：整句均分，至少不会跳
				vStart.clear();
				vDur.clear();
				const double Span = pQrcLine->m_LenMs > 0 ? pQrcLine->m_LenMs : 2000;
				const int Count = (int)vChars.size();
				for(int c = 0; c < Count; c++)
				{
					vStart.push_back((double)pQrcLine->m_StartMs + Span * c / (double)Count);
					vDur.push_back(Span / (double)Count);
				}
			}
			const float FullW = TextRender()->TextWidth(LyricFontSize, Text.c_str(), -1, -1.0f);
			const float X = Width / 2.0f - FullW / 2.0f;
			// 逐字那一支也垫一层，三支歌词都统一有光
			const float TvR1 = TvReveal(Text.c_str());
			const bool bTvClip1 = TvClipOn(Width / 2.0f, LyricY, FullW, LyricFontSize + 2.0f, TvR1);
			DrawSoftGlow(Graphics(), ColorRGBA(1.00f, 0.80f, 0.34f, 0.15f),
				Width / 2.0f - FullW * 0.62f, LyricY + LyricFontSize * 0.12f - LyricFontSize * 1.05f, FullW * 1.24f, LyricFontSize * 2.1f);
			LyricDrawSoft(TextRender(), vChars, vStart, vDur, X, LyricY, LyricFontSize, (double)LyricPosMs);
			if(bTvClip1)
				Graphics()->ClipDisable();
			NoteLyricLine(Text.c_str(), LyricFontSize, LyricY, ColorRGBA(1.00f, 0.86f, 0.42f, 1.0f));
		}
		else if(!s_bUseQQSource && CdpOk && Cdp.m_aCurLine[0] && s_vLyricLines.empty())
		{
			// 这首搜不到 LRC，但网易云页面上既有高亮句也有下一句。
			// 直接照它的顺序画：上排大字=正在唱的这句，下排小字=下一句。
			// 注意：LRC 已经取到（尤其是带官方译文）时必须继续走下面的 LRC 分支，
			// CDP 的 textContent 只有原文、看不到译文，不能被它抢先生效。
			const float BigSizeL = 8.0f;
			const float SmallSizeL = 5.0f;
			const float YBigL = Height - 17.0f;
			const float YSmallL = Height - 8.0f;
			const float WL = TextRender()->TextWidth(BigSizeL, Cdp.m_aCurLine, -1, -1.0f);
			// 当前句后面那层淡金光晕：和 LRC 那一支保持一致。
			// 以前只有「有 LRC」那一支画了这层光，没搜到 LRC、退回网易云高亮句时就没有，
			// 看着就像「重启之后辉光没了」——其实是换了一条绘制分支。
			const float TvR2 = TvReveal(Cdp.m_aCurLine);
			const bool bTvClip2 = TvClipOn(Width / 2.0f, YBigL, WL, (YSmallL + SmallSizeL) - YBigL + 2.0f, TvR2);
			DrawSoftGlow(Graphics(), ColorRGBA(1.00f, 0.80f, 0.34f, 0.15f),
				Width / 2.0f - WL * 0.62f, YBigL + BigSizeL * 0.12f - BigSizeL * 1.05f, WL * 1.24f, BigSizeL * 2.1f);
			TextRender()->TextColor(1.00f, 0.86f, 0.42f, 1.0f);
			TextRender()->Text(Width / 2.0f - WL / 2.0f, YBigL, BigSizeL, Cdp.m_aCurLine, -1.0f);
			if(Cdp.m_aNextLine[0])
			{
				const float WL2 = TextRender()->TextWidth(SmallSizeL, Cdp.m_aNextLine, -1, -1.0f);
				TextRender()->TextColor(0.88f, 0.74f, 1.0f, 0.55f);
				TextRender()->Text(Width / 2.0f - WL2 / 2.0f, YSmallL, SmallSizeL, Cdp.m_aNextLine, -1.0f);
			}
			if(bTvClip2)
				Graphics()->ClipDisable();
			NoteLyricLine(Cdp.m_aCurLine, BigSizeL, YBigL, ColorRGBA(1.00f, 0.86f, 0.42f, 1.0f));
		}
		else if(!s_vLyricLines.empty())
		{
			const int64_t Now = LyricPosMs;
			int CurIdx = -1;
			for(int i = 0; i < (int)s_vLyricLines.size(); i++)
			{
				if((int64_t)s_vLyricLines[i].m_TimeMs <= Now)
					CurIdx = i;
				else
					break;
			}

			// 网易云页面上自己高亮的那一句，本来就是它按音频对齐出来的「真值」。
			// 我们靠位置推算，误差是零点几秒到一整句；能读到它就直接用它定当前句，
			// 这样歌词和歌声是同一条线，不会慢一句。
			if(!s_bUseQQSource && CdpOk && Cdp.m_aCurLine[0])
			{
				int AnchorIdx = -1;
				char aAnchor[256], aLine[256];
				NormalizeLyricText(Cdp.m_aCurLine, aAnchor, sizeof(aAnchor));
				for(int i = 0; i < (int)s_vLyricLines.size(); i++)
				{
					if(!s_vLyricLines[i].m_aText[0])
						continue;
					if(str_comp(s_vLyricLines[i].m_aText, Cdp.m_aCurLine) == 0)
					{
						AnchorIdx = i;
						break;
					}
					NormalizeLyricText(s_vLyricLines[i].m_aText, aLine, sizeof(aLine));
					if(str_comp(aLine, aAnchor) == 0)
					{
						AnchorIdx = i;
						break;
					}
					// 网易双语行的 textContent 是「原文译文」连在一起；原文是它的前缀
					const int LineLen = (int)str_length(aLine);
					if(LineLen >= 4 && str_startswith(aAnchor, aLine))
					{
						AnchorIdx = i;
						break;
					}
				}
				if(AnchorIdx >= 0)
					CurIdx = AnchorIdx;
			}

			if(s_bUseQQSource)
			{
				// QQ 有歌但没 QRC：仍是比例逐字（有逐字数据时才用金色高亮）
				const SLyricLine *pCur = CurIdx >= 0 ? &s_vLyricLines[CurIdx] : nullptr;
				const SLyricLine *pNext = CurIdx >= 0 && CurIdx + 1 < (int)s_vLyricLines.size() ? &s_vLyricLines[CurIdx + 1] : nullptr;
				if(pCur && pCur->m_aText[0])
				{
					// QQ 有歌但没 QRC：按本句到下一句的时长把时间均分到每个字，
					// 同样走柔和淡入，不退回「一格一格亮」
					std::vector<std::string> vChars;
					LyricSplitChars(pCur->m_aText, &vChars);
					const int Count = (int)vChars.size();
					const double Span = pNext ? (double)(pNext->m_TimeMs - pCur->m_TimeMs) : 3000.0;
					std::vector<double> vStart, vDur;
					for(int c = 0; c < Count; c++)
					{
						vStart.push_back((double)pCur->m_TimeMs + Span * c / (double)Count);
						vDur.push_back(Span / (double)Count);
					}
					const float FullW = TextRender()->TextWidth(LyricFontSize, pCur->m_aText, -1, -1.0f);
					const float X = Width / 2.0f - FullW / 2.0f;
					const float TvR3 = TvReveal(pCur->m_aText);
					const bool bTvClip3 = TvClipOn(Width / 2.0f, LyricY, FullW, LyricFontSize + 2.0f, TvR3);
					LyricDrawSoft(TextRender(), vChars, vStart, vDur, X, LyricY, LyricFontSize, (double)Now);
					if(bTvClip3)
						Graphics()->ClipDisable();
					NoteLyricLine(pCur->m_aText, LyricFontSize, LyricY, ColorRGBA(1.00f, 0.86f, 0.42f, 1.0f));
				}
			}
			else
			{
				// 网易：两行滚动歌词。当前句大、下一句小，
				// 换句时上一句向上淡出、下一句上移变大，后一句再从底部补进来。
				static int s_LyricLastIdx = -1;
				static double s_LyricTransStart = 0.0;
				static double s_LyricPairStart = 0.0;
				if(CurIdx != s_LyricLastIdx)
				{
					// 拖动进度条/换歌这种大跳不做动画，直接定位
					const bool bJump = CurIdx < 0 || s_LyricLastIdx < 0 || CurIdx - s_LyricLastIdx > 1;
					s_LyricTransStart = bJump ? 0.0 : time_get();
					s_LyricPairStart = s_LyricTransStart;
					s_LyricLastIdx = CurIdx;
				}
				double TransP = 0.0;
				const double TransDur = 0.22;
				if(s_LyricTransStart > 0.0)
				{
					const double Elapsed = (double)(time_get() - s_LyricTransStart) / (double)time_freq();
					if(Elapsed >= TransDur)
						s_LyricTransStart = 0.0;
					else
						TransP = Elapsed / TransDur;
				}
				// 双语歌词的原文和译文是一整块。给这块更长的过场时间，并让旧块轻轻上移、
				// 新块从下方浮上来；两块用五次缓动交叉淡变，首尾速度为零，不会卡在换句瞬间。
				double PairP = 0.0;
				const double PairDur = 0.42;
				if(s_LyricPairStart > 0.0)
				{
					const double Elapsed = (double)(time_get() - s_LyricPairStart) / (double)time_freq();
					if(Elapsed >= PairDur)
						s_LyricPairStart = 0.0;
					else
						PairP = Elapsed / PairDur;
				}

				const float BigSize = 8.0f;
				const float SmallSize = 6.3f;
				const float YBig = Height - 19.5f;
				const float YSmall = Height - 9.5f;
				const float Shift = 15.0f;
				// 这一支的过场钥匙用「当前句文本」：换句才重新开机，两句同时在场时宽度同步展开
				const float TvR = TvReveal(CurIdx >= 0 && CurIdx < (int)s_vLyricLines.size() ? s_vLyricLines[CurIdx].m_aText : "");
				if(CurIdx >= 0 && CurIdx < (int)s_vLyricLines.size())
					NoteLyricLine(s_vLyricLines[CurIdx].m_aText, BigSize, YBig, ColorRGBA(1.00f, 0.86f, 0.42f, 1.0f));
				auto DrawLyricLine = [&](int Idx, float Y, float Size, float Alpha, bool bAccent) {
					if(Idx < 0 || Idx >= (int)s_vLyricLines.size() || Alpha <= 0.01f)
						return;
					const char *pText = s_vLyricLines[Idx].m_aText;
					if(!pText[0])
						return;
					const float W = TextRender()->TextWidth(Size, pText, -1, -1.0f);
					const bool bTvClip = TvClipOn(Width / 2.0f, Y, W, Size + 2.0f, TvR);
					if(bAccent)
					{
						// 当前句后面一层很淡的金色光晕：跟着这一行的 alpha 一起淡入淡出，切句时不会突然跳
						const float LyricGlowA = 0.15f * Alpha * Alpha;
						if(LyricGlowA > 0.015f)
							DrawSoftGlow(Graphics(), ColorRGBA(1.00f, 0.80f, 0.34f, LyricGlowA),
								Width / 2.0f - W * 0.62f, Y + Size * 0.12f - Size * 1.05f, W * 1.24f, Size * 2.1f);
						TextRender()->TextColor(1.00f, 0.86f, 0.42f, Alpha);
						for(float Dx = -0.07f; Dx <= 0.07f + 0.001f; Dx += 0.07f)
							TextRender()->Text(Width / 2.0f - W / 2.0f + Dx, Y, Size, pText, -1.0f);
					}
					else
					{
						TextRender()->TextColor(0.88f, 0.74f, 1.0f, Alpha);
						TextRender()->Text(Width / 2.0f - W / 2.0f, Y, Size, pText, -1.0f);
					}
					if(bTvClip)
						Graphics()->ClipDisable();
				};
				// 有官方译文时：原文保持上方金色大字，译文紧贴下方也随当前句一起亮成金色。
				// 没译文（纯音乐/间奏/接口没提供）时继续原来的「当前句 + 下一句」滚动。
				bool bAnyTrans = false;
				for(const SLyricLine &L : s_vLyricLines)
				{
					if(L.m_aTrans[0])
					{
						bAnyTrans = true;
						break;
					}
				}
				auto DrawTransPair = [&](int Idx, float Alpha, float YOffset) {
					if(Idx < 0 || Idx >= (int)s_vLyricLines.size() || Alpha <= 0.01f)
						return;
					DrawLyricLine(Idx, YBig + YOffset, BigSize, Alpha, true);
					const char *pTr = s_vLyricLines[Idx].m_aTrans;
					if(pTr[0])
					{
						const float TW = TextRender()->TextWidth(SmallSize, pTr, -1, -1.0f);
						TextRender()->TextColor(1.00f, 0.86f, 0.42f, Alpha);
						TextRender()->Text(Width / 2.0f - TW / 2.0f, YSmall + YOffset, SmallSize, pTr, -1.0f);
					}
				};
				if(bAnyTrans && PairP <= 0.0)
				{
					DrawTransPair(CurIdx, 1.0f, 0.0f);
				}
				else if(bAnyTrans)
				{
					const float T = std::clamp((float)PairP, 0.0f, 1.0f);
					// 五次平滑曲线：换句刚开始和收尾时都几乎没有速度突变。
					const float Smooth = T * T * T * (T * (T * 6.0f - 15.0f) + 10.0f);
					const float Drift = 3.2f; // 下方的译文也能完整留在屏幕里
					DrawTransPair(CurIdx - 1, 1.0f - Smooth, -Drift * Smooth);
					DrawTransPair(CurIdx, Smooth, Drift * (1.0f - Smooth));
				}
				else if(TransP <= 0.0)
				{
					DrawLyricLine(CurIdx, YBig, BigSize, 1.0f, true);
					DrawLyricLine(CurIdx + 1, YSmall, SmallSize, 0.55f, false);
				}
				else
				{
					const float T = (float)TransP;
					// 上一句：原位置向上飘走并淡出
					DrawLyricLine(CurIdx - 1, YBig - Shift * T, BigSize, 1.0f - T, true);
					// 当前句：从小字/低位升到大字/高位
					DrawLyricLine(CurIdx, YSmall + (YBig - YSmall) * T, SmallSize + (BigSize - SmallSize) * T, 0.55f + 0.45f * T, true);
					// 后一句：从底边补进来
					DrawLyricLine(CurIdx + 1, YSmall - 5.0f * (1.0f - T), SmallSize, 0.55f * T, false);
				}
			}
		}
		else if(apNowPlaying[0])
		{
			const float LyricW = TextRender()->TextWidth(LyricFontSize, apNowPlaying, -1, -1.0f);
			const float TvR4 = TvReveal(apNowPlaying);
			const bool bTvClip4 = TvClipOn(Width / 2.0f, LyricY, LyricW, LyricFontSize + 2.0f, TvR4);
			TextRender()->TextColor(0.85f, 0.65f, 1.0f, 1.0f);
			TextRender()->Text(Width / 2.0f - LyricW / 2.0f, LyricY, LyricFontSize, apNowPlaying, -1.0f);
			if(bTvClip4)
				Graphics()->ClipDisable();
			NoteLyricLine(apNowPlaying, LyricFontSize, LyricY, ColorRGBA(0.85f, 0.65f, 1.0f, 1.0f));
		}
		TextRender()->TextColor(TextRender()->DefaultTextColor());
	}

	// 歌词「关机」：关词、歌停、退出音乐软件都走这条，可见宽度从两侧往中间收成一条线
	if(!s_bLyricDrew && s_aLyricKeep[0] && s_LyricKeepAt > 0.0)
	{
		const double El = IslandNowSec() - s_LyricKeepAt;
		const double Dur = 0.30;
		if(El >= Dur)
		{
			s_aLyricKeep[0] = 0;
			s_bLyricDrew = false;
		}
		else
		{
			const float T = (float)(El / Dur);
			const float R = 1.0f - T * T * (3.0f - 2.0f * T);
			const float W = TextRender()->TextWidth(s_LyricKeepSize, s_aLyricKeep, -1, -1.0f);
			const float Need = std::max(1.0f, W * R);
			const float XScale = Graphics()->ScreenWidth() / Width;
			const float YScale = Graphics()->ScreenHeight() / Height;
			Graphics()->ClipEnable((int)std::round((Width / 2.0f - Need / 2.0f) * XScale), (int)std::round((s_LyricKeepY - 1.0f) * YScale),
				(int)std::max(1.0f, std::round(Need * XScale)), (int)std::max(1.0f, std::round((s_LyricKeepSize + 3.0f) * YScale)));
			TextRender()->TextColor(s_LyricKeepColor.r, s_LyricKeepColor.g, s_LyricKeepColor.b, s_LyricKeepColor.a * R);
			TextRender()->Text(Width / 2.0f - W / 2.0f, s_LyricKeepY, s_LyricKeepSize, s_aLyricKeep, -1.0f);
			Graphics()->ClipDisable();
			TextRender()->TextColor(TextRender()->DefaultTextColor());
		}
	}

	// ---- 开词前的提示小窗：贴在岛左边，提示先校准再开词 ----
	if(s_LyricAskOpen)
	{
		const float AskW = 106.0f;
		// QQ 只有一行建议，卡片跟着矮一点
		const float AskH = s_bUseQQSource ? 18.0f : 23.0f;
		// 贴在岛左侧、和岛顶对齐；屏幕太窄就贴左边
		float AskX = Left - AskW - 7.0f;
		if(AskX < 3.0f)
			AskX = 3.0f;
		const float AskY = Top;
		// 只提示 3.5 秒：看完自己收，点了「词」就不再需要动鼠标
		if(time_get() - s_LyricAskOpenTime > (int64_t)(time_freq() * 3.5))
		{
			LyricAskClose(true);
		}
		else
		{
			// 背板 + 极淡描边（和岛同一套玻璃感）
			DrawCapsuleAA(Graphics(), AskX, AskY, AskW, AskH, ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f));
			DrawCapsuleAA(Graphics(), AskX + 1.0f, AskY + 1.0f, AskW - 2.0f, AskH - 2.0f, ColorRGBA(0.05f, 0.05f, 0.06f, 0.94f));

			TextRender()->TextColor(1.0f, 0.92f, 0.72f, 1.0f);
			TextRender()->Text(AskX + 7.0f, AskY + 3.5f, 3.8f, "要用歌词，建议先", -1.0f);

			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.80f);
			if(s_bUseQQSource)
			{
				// QQ 音乐：歌词和封面走网络抓，进度靠系统媒体会话 —— 只需在设置里开 SMTC
				TextRender()->Text(AskX + 7.0f, AskY + 9.5f, 3.0f, "① QQ音乐设置里开启 SMTC(媒体会话)", -1.0f);
			}
			else
			{
				// 网易云：得把播放器页面停在歌词页、别最小化，OCR 才能读到进度
				TextRender()->Text(AskX + 7.0f, AskY + 9.5f, 3.0f, "① 网易云页面停在歌词页，别最小化", -1.0f);
				TextRender()->Text(AskX + 7.0f, AskY + 15.0f, 3.0f, "② 读不到进度就点下面「词」重试一次", -1.0f);
			}
	}
}
}

static void LyricAskClose(bool bEnable)
{
	if(bEnable)
		g_Config.m_ClIslandLyric = 1;
	s_LyricAskOpen = false;
}

bool CMusicIsland::OnInput(const IInput::CEvent &Event)
{
	if(!s_LyricAskOpen)
		return false;
	// 小窗只吃 ESC（提前取消），其它键原样放给游戏；到点会自己关
	if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_ESCAPE)
	{
		LyricAskClose(false);
		return true;
	}
	return false;
}


void CMusicIsland::SetOpen(bool Open)
{
	if(s_MusicPlayerOpen == Open)
		return;
	s_MusicPlayerOpen = Open;
	g_MusicPlayerActive = Open;
	if(Open)
		Input()->MouseModeAbsolute();
	else
	{
		SDL_ShowCursor(SDL_ENABLE);
		Input()->MouseModeRelative();
	}
	// 收起时不再把动画直接归零：让它从当前位置平滑退回信息条，
	// 否则按 H 关掉会「啪」一下消失，没有任何过渡。
}

// 离开游戏/退出时用：只清状态，不碰鼠标模式（菜单自己会管绝对/相对）。
void CMusicIsland::ForceClose()
{
	// 提示小窗还开着就先收掉，别把它留到主界面
	if(s_LyricAskOpen)
		LyricAskClose(false);
	s_MusicPlayerOpen = false;
	g_MusicPlayerActive = false;
	s_HWasDown = false;
	s_IslandAnimT = 0.0f;
	s_IslandExpand = 0.0f;
	SDL_ShowCursor(SDL_ENABLE);
}

bool CMusicIsland::IsCapturingInput() const
{
	return s_MusicPlayerOpen;
}

bool CMusicIsland::IsOpen() const
{
	return s_MusicPlayerOpen;
}

// ======================================================================================
// 自动化功能（其他信息卡）
// 事件钩子在 gameclient.cpp（锤击/死亡）与 chat.cpp（聊天行）里，逻辑全在这里。
// 每个功能一个配置项、默认全关；样式与面板排版之后统一改。
// ======================================================================================

static double AutoNowMs()
{
	return (double)time_get() * 1000.0 / (double)time_freq();
}

/** 按配置发一个表情：Mode 0 = 关，1 = 随机，2 = 指定（FixedId 为负时也按随机）。 */
static void AutoLog(const char *pText); // 前向声明（定义在后面）

static void AutoSendEmote(CGameClient *pClient, int Mode, int FixedId)
{
	// 200ms 内不重发：同一帧里多个事件（锤击 + 死亡）不会连着刷两条
	static double s_LastMs = 0.0;
	char aEmlog[128];
	str_format(aEmlog, sizeof(aEmlog), "EMOTE call mode=%d fixed=%d last=%.0fms", Mode, FixedId, AutoNowMs() - s_LastMs);
	AutoLog(aEmlog);
	if(Mode <= 0)
		return;
	const double Now = AutoNowMs();
	if(Now - s_LastMs < 200.0)
	{
		AutoLog("EMOTE skipped (cooldown)");
		return;
	}
	s_LastMs = Now;
	int Id = (FixedId >= 0) ? FixedId : (int)(rand() % 16);
	Id = std::clamp(Id, 0, 15);
	CNetMsg_Cl_Emoticon Msg;
	Msg.m_Emoticon = Id;
	pClient->Client()->SendPackMsgActive(&Msg, MSGFLAG_VITAL);
	AutoLog("EMOTE sent");
}

/** 找离 (X, Y) 最近的玩家；IncludeLocal = false 时排除自己。 */
static int AutoNearestPlayer(CGameClient *pClient, float X, float Y, float MaxDist, bool IncludeLocal)
{
	const int LocalId = pClient->m_Snap.m_LocalClientId;
	int Best = -1;
	float BestDist = MaxDist;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!IncludeLocal && i == LocalId)
			continue;
		const auto &Char = pClient->m_Snap.m_aCharacters[i];
		if(!Char.m_Active)
			continue;
		const float Dx = Char.m_Cur.m_X - X;
		const float Dy = Char.m_Cur.m_Y - Y;
		const float Dist = sqrtf(Dx * Dx + Dy * Dy);
		if(Dist < BestDist)
		{
			BestDist = Dist;
			Best = i;
		}
	}
	return Best;
}

/** 把某个玩家的皮肤（身体/脚部颜色 + 皮肤名）抄到自己身上，并立刻生效。 */
static void AutoCopySkin(CGameClient *pClient, int FromId)
{
	if(FromId < 0 || FromId >= MAX_CLIENTS)
		return;
	const auto &From = pClient->m_aClients[FromId];

	// 连「是否用自定义色」一起抄：对方用队伍色时我们照旧用队伍色，颜色才一致。
	// 不要直接抄对方的 m_RenderInfo —— 那是渲染派生结果（含队伍色/派生状态），
	// 每帧会被快照重算覆盖，塞给自己只会让颜色对不上还闪。设好配置让引擎自己重渲染。
	g_Config.m_ClPlayerUseCustomColor = From.m_UseCustomColor;
	g_Config.m_ClPlayerColorBody = From.m_ColorBody;
	g_Config.m_ClPlayerColorFeet = From.m_ColorFeet;
	str_copy(g_Config.m_ClPlayerSkin, From.m_aSkinName);
}

/** 把刚改的名字/皮肤推给服务器，当场生效（设置面板改信息就是走这个）。 */
static void AutoApplyInfo(CGameClient *pClient)
{
	pClient->SendInfo(false);
}

/** 自动化调试用日志：写到 %APPDATA%\DDNet\auto_debug.log（只追加）。 */
static void AutoLog(const char *pText)
{
	// 每砸中一锤、每死一次都写一行文件，热服里一秒几十次 fopen/fwrite/fclose，
	// 这个开销会直接体现在帧时间上，所以默认关掉，用 cl_music_debug 1 才写。
	if(!g_Config.m_ClMusicDebug)
		return;
	const char *pAppData = getenv("APPDATA");
	if(!pAppData || !pText)
		return;
	char aPath[512];
	str_format(aPath, sizeof(aPath), "%s/DDNet/auto_debug.log", pAppData);
	FILE *pFile = fopen(aPath, "a");
	if(!pFile)
		return;
	fprintf(pFile, "%s\n", pText);
	fclose(pFile);
}

static double g_AutoLastSwingMs = -1.0e9; // 自己最近一次挥锤的时间（毫秒）

/** 命中事件：服务端把 HAMMERHIT 广播给所有人，所以必须自己判断这一锤是不是我挥的。 */
void MusicIslandOnHammerHit(CGameClient *pClient, float X, float Y)
{
	const int LocalId = pClient->m_Snap.m_LocalClientId;
	if(LocalId < 0 || pClient->Client()->State() != IClient::STATE_ONLINE)
		return;

	const auto &SelfChar = pClient->m_Snap.m_aCharacters[LocalId];
	const float SelfDx = SelfChar.m_Cur.m_X - X;
	const float SelfDy = SelfChar.m_Cur.m_Y - Y;
	const float SelfDist = sqrtf(SelfDx * SelfDx + SelfDy * SelfDy);
	const double SinceSwing = AutoNowMs() - g_AutoLastSwingMs;

	char aDbg[256];
	str_format(aDbg, sizeof(aDbg), "HAMMERHIT hit=%.1f,%.1f selfdist=%.1f sinceSwing=%.0fms", X, Y, SelfDist, SinceSwing);
	AutoLog(aDbg);

	// 只有「我刚挥过锤（300ms 内）且命中点在我射程内」才算锤中了别人。
	// 别人的锤击事件也会广播到我这里，靠这个条件把它排除。
	if(SelfChar.m_Active && SinceSwing >= 0.0 && SinceSwing <= 300.0 && SelfDist <= 62.0f)
	{
		// 服务端给的命中点基本落在受害者身上（按受害者坐标外推 8 单位），
		// 只在命中点附近 26 单位内找受害者，避免把旁边的路人当成目标。
		const int Victim = AutoNearestPlayer(pClient, X, Y, 26.0f, false);
		str_format(aDbg, sizeof(aDbg), "my swing victim=%d skinCopy=%d", Victim, g_Config.m_ClAutoSkinCopy);
		AutoLog(aDbg);
		if(Victim < 0)
			return;
		g_AutoLastSwingMs = -1.0e9; // 一锤只复制一次
		if(g_Config.m_ClAutoSkinCopy)
			AutoCopySkin(pClient, Victim);
		AutoApplyInfo(pClient);
		return;
	}

	// 不是我挥的锤：命中点就在我身上 = 别人锤中了我
	if(SelfDist <= 20.0f)
	{
		AutoLog("HAMMERHIT on me -> emote");
		AutoSendEmote(pClient, g_Config.m_ClAutoEmoteHammered, g_Config.m_ClAutoEmoteHammeredId);
	}
}
void MusicIslandOnDeath(CGameClient *pClient, int ClientId, bool IsWater)
{
	char aDbg[160];
	str_format(aDbg, sizeof(aDbg), "DEATH event cid=%d local=%d isWater=%d emoteMode=%d",
		ClientId, pClient->m_Snap.m_LocalClientId, IsWater ? 1 : 0, g_Config.m_ClAutoEmoteWater);
	AutoLog(aDbg);
	if(ClientId != pClient->m_Snap.m_LocalClientId)
		return;
	// 不强制 IsWater：DEATH 事件的坐标常常查不到 TILE_DEATH（日志里 isWater 恒为 0），
	// 但 race 模式里自己的死亡基本就是落水/踩死亡格，直接发表情即可。
	AutoSendEmote(pClient, g_Config.m_ClAutoEmoteWater, g_Config.m_ClAutoEmoteWaterId);
}

// 事件队列：ProcessEvents 时 m_LocalClientId 还是 -1（要等快照解析完才有），
// 所以事件先入队，在 UpdateAutoFeatures（ID 已知）里再处理。
namespace
{
	struct SPendingEvent
	{
		int m_Type; // 0=death 1=hammer
		int m_ClientId;
		bool m_IsWater;
		float m_X, m_Y;
	};
	SPendingEvent g_aPending[64];
	int g_NumPending = 0;

	void QueueEvent(SPendingEvent E)
	{
		if(g_NumPending < (int)std::size(g_aPending))
			g_aPending[g_NumPending++] = E;
	}
}

void MusicIslandQueueDeath(int ClientId, bool IsWater)
{
	SPendingEvent E;
	E.m_Type = 0;
	E.m_ClientId = ClientId;
	E.m_IsWater = IsWater;
	E.m_X = E.m_Y = 0.0f;
	QueueEvent(E);
}

void MusicIslandQueueHammer(float X, float Y)
{
	SPendingEvent E;
	E.m_Type = 1;
	E.m_ClientId = -1;
	E.m_IsWater = false;
	E.m_X = X;
	E.m_Y = Y;
	QueueEvent(E);
}

void MusicIslandFlushEvents(CGameClient *pClient)
{
	for(int i = 0; i < g_NumPending; i++)
	{
		const SPendingEvent &E = g_aPending[i];
		if(E.m_Type == 0)
			MusicIslandOnDeath(pClient, E.m_ClientId, E.m_IsWater);
		else
			MusicIslandOnHammerHit(pClient, E.m_X, E.m_Y);
	}
	g_NumPending = 0;
}

void MusicIslandOnChatLine(CGameClient *pClient, const char *pMessage, int FromClientId)
{
	if(!pMessage || !pMessage[0])
		return;
	if(!g_Config.m_ClAutoChatEnable || !g_Config.m_ClAutoChatKeyword[0] || !g_Config.m_ClAutoChatReply[0])
		return;
	if(FromClientId == pClient->m_Snap.m_LocalClientId)
		return; // 自己说的话不触发，免得自问自答
	// 只处理「真人玩家」的发言：服务器系统提示（*** [+] 某某 (Lv.1 支持者)、离开、等级等）
	// 的 ClientId 不是玩家 id，名字/等级里带「1」会误触发
	if(FromClientId < 0 || FromClientId >= MAX_CLIENTS)
		return;
	if(!pClient->m_aClients[FromClientId].m_Active)
		return;
	if(pMessage[0] == '*')
		return;
	if(!str_find(pMessage, g_Config.m_ClAutoChatKeyword))
		return;

	// 2.5 秒内最多回一次，防止刷屏
	static double s_LastReplyMs = 0.0;
	const double Now = AutoNowMs();
	if(Now - s_LastReplyMs < 2500.0)
		return;
	s_LastReplyMs = Now;
	const char *pSenderName = pClient->m_aClients[FromClientId].m_aName;
	char aMsg[256];
	if(str_find(g_Config.m_ClAutoChatReply, "%s"))
		str_format(aMsg, sizeof(aMsg), g_Config.m_ClAutoChatReply, pSenderName);
	else
		str_format(aMsg, sizeof(aMsg), "%s: %s", pSenderName, g_Config.m_ClAutoChatReply);
	pClient->m_Chat.SendChat(0, aMsg);
}

void CMusicIsland::UpdateAutoFeatures()
{
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;

	// 自动化快捷键：按下就切换对应功能。
	// 只在游戏内、且没在打字 / 没开控制台时生效，免得打字把功能误开误关。
	{
		const int State = Client()->State();
		const bool InGame = State == IClient::STATE_ONLINE || State == IClient::STATE_DEMOPLAYBACK;
		if(InGame && !GameClient()->m_Chat.IsActive() && !GameClient()->m_GameConsole.IsActive())
		{
			struct SKeyBind
			{
				int *m_pKey;
				int *m_pToggle;
				const char *m_pName;
				const char *m_pLabel;
			};
			static SKeyBind s_aBinds[] = {
				{&g_Config.m_ClAutoKeySkin, &g_Config.m_ClAutoSkinCopy, "copy-skin", "锤击复制皮肤"},
				{&g_Config.m_ClAutoKeyHooked, &g_Config.m_ClAutoEmoteHooked, "emote-hooked", "被勾住发表情"},
				{&g_Config.m_ClAutoKeyHammered, &g_Config.m_ClAutoEmoteHammered, "emote-hammered", "被锤击发表情"},
				{&g_Config.m_ClAutoKeyWater, &g_Config.m_ClAutoEmoteWater, "emote-water", "掉水里发表情"},
				{&g_Config.m_ClAutoKeyShift, &g_Config.m_ClAutoEmoteShift, "emote-shift", "长按 Shift 连发"},
				{&g_Config.m_ClAutoKeyChat, &g_Config.m_ClAutoChatEnable, "chat-reply", "聊天关键词回复"},
				{&g_Config.m_ClAutoKeyGreet, &g_Config.m_ClAutoGreetFriend, "greet", "好友进服问好"},
				{&g_Config.m_ClAutoKeyAutoHammer, &g_Config.m_ClAutoSwitchHammer, "auto-hammer", "自动切锤"},
			};
			for(const auto &Bind : s_aBinds)
			{
				const int Key = *Bind.m_pKey;
				if(Key <= KEY_FIRST || Key >= KEY_LAST)
					continue;
				if(Input()->KeyPress(Key))
				{
					*Bind.m_pToggle ^= 1;
					char aBuf[96];
					str_format(aBuf, sizeof(aBuf), "AUTO key %s -> %d", Bind.m_pName, *Bind.m_pToggle);
					AutoLog(aBuf);
					// 左边弹一条提示：功能名 + 当前是开还是关
					MusicIslandNotifyFeatureToggle(Bind.m_pLabel, *Bind.m_pToggle != 0);
				}
			}
		}
	}

	// 先记录「自己这一帧挥没挥锤」，后面处理 HAMMERHIT 事件时要靠它判断这一锤是不是我挥的。
	if(LocalId >= 0)
	{
		static int s_LastSelfAttackTick = -1;
		const auto &SelfChar = GameClient()->m_Snap.m_aCharacters[LocalId];
		if(SelfChar.m_Active)
		{
			const int Tick = SelfChar.m_Cur.m_AttackTick;
			if(s_LastSelfAttackTick < 0)
				s_LastSelfAttackTick = Tick;
			else if(Tick != s_LastSelfAttackTick)
			{
				s_LastSelfAttackTick = Tick;
				if(SelfChar.m_Cur.m_Weapon == WEAPON_HAMMER)
					g_AutoLastSwingMs = AutoNowMs();
			}
		}
		else
			s_LastSelfAttackTick = -1;
	}

	// 再处理快照解析完才排队的事件（此时 LocalClientId 已有效）
	MusicIslandFlushEvents(GameClient());
	if(LocalId < 0)
		return;
// 3/4) 被勾住：别人的钩子 m_HookedPlayer 指到我
	bool Hooked = false;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == LocalId)
			continue;
		const auto &Char = GameClient()->m_Snap.m_aCharacters[i];
		if(Char.m_Active && Char.m_Cur.m_HookedPlayer == LocalId)
		{
			Hooked = true;
			break;
		}
	}
	static bool s_WasHooked = false;
	if(Hooked && !s_WasHooked)
		AutoSendEmote(GameClient(), g_Config.m_ClAutoEmoteHooked, g_Config.m_ClAutoEmoteHookedId);
	s_WasHooked = Hooked;

	// 被冻住（freeze 格）：LocalFrozen 从 false 变 true 的瞬间发「落水/被冻」表情。
	// 这走快照检测，跟被勾一样可靠，不依赖死亡事件。
	static bool s_WasFrozen = false;
	const bool Frozen = GameClient()->LocalFrozen();
	if(Frozen && !s_WasFrozen)
	{
		AutoLog("FREEZE -> emote");
		AutoSendEmote(GameClient(), g_Config.m_ClAutoEmoteWater, g_Config.m_ClAutoEmoteWaterId);
	}
	s_WasFrozen = Frozen;

	// 9) 长按 LeftShift 一直发，松开停
	static double s_LastShiftMs = 0.0;
	static double s_WheelShownMs = 0.0;
	static bool s_WheelClosedThisPress = false;
	const bool bShiftHeld = g_Config.m_ClAutoEmoteShift && Input()->KeyIsPressed(KEY_LSHIFT) && !GameClient()->m_Chat.IsActive();
	if(bShiftHeld)
	{
		const double Now = AutoNowMs();
		const int StartDelay = std::clamp(g_Config.m_ClAutoEmoteShiftDelay, 0, 3000);
		// 先让轮盘留一段时间给你选表情；到时间才收起轮盘、开始发
		if(!s_WheelClosedThisPress)
		{
			if(s_WheelShownMs <= 0.0)
			{
				s_WheelShownMs = Now;
				s_LastShiftMs = Now - (double)StartDelay; // 轮盘一收就立刻发第一条
			}
			else if(Now - s_WheelShownMs >= (double)StartDelay)
			{
				GameClient()->m_Emoticon.SuppressWheel(true);
				s_WheelClosedThisPress = true;
			}
		}
		else
			GameClient()->m_Emoticon.SuppressWheel(true); // 一直压制，否则按住 Shift 会又弹出来

		if(s_WheelClosedThisPress)
		{
			const int Interval = std::clamp(g_Config.m_ClAutoEmoteShiftInterval, 30, 2000);
			if(Now - s_LastShiftMs >= (double)Interval)
			{
				s_LastShiftMs = Now;
				int Id = GameClient()->m_Emoticon.SelectedEmote(); // 用游戏内轮盘当前悬停的表情
				CNetMsg_Cl_Emoticon Msg;
				Msg.m_Emoticon = std::clamp(Id, 0, 15);
				Client()->SendPackMsgActive(&Msg, MSGFLAG_VITAL);
			}
		}
	}
	else
	{
		GameClient()->m_Emoticon.SuppressWheel(false);
		s_WheelShownMs = 0.0;
		s_WheelClosedThisPress = false;
	}

	// 11) 爱心好友进服问候
	static bool s_SeenValid[MAX_CLIENTS];
	static char s_aSeenName[MAX_CLIENTS][MAX_NAME_LENGTH];
	static bool s_Primed = false;
	static int s_LastLocalId = -1;
	if(LocalId != s_LastLocalId)
	{
		// 换服/重连后重新认人，避免把在场的人当成新进的逐个问好
		s_LastLocalId = LocalId;
		s_Primed = false;
		for(int i = 0; i < MAX_CLIENTS; i++)
			s_SeenValid[i] = false;
	}

	if(g_Config.m_ClAutoGreetFriend && g_Config.m_ClAutoGreetText[0])
	{
		static int s_GreetPendingId = -1;
		static char s_aGreetPendingName[MAX_NAME_LENGTH] = "";
		static double s_GreetDueMs = 0.0;

		// 先攒着，等 1.2 秒再发：对方刚连接时可能还没出现在自己的聊天频道里
		if(s_GreetPendingId >= 0 && AutoNowMs() >= s_GreetDueMs)
		{
			const auto &Pending = GameClient()->m_aClients[s_GreetPendingId];
			if(Pending.m_Active && str_comp(Pending.m_aName, s_aGreetPendingName) == 0)
			{
				char aMsg[256];
				if(str_find(g_Config.m_ClAutoGreetText, "%s"))
					str_format(aMsg, sizeof(aMsg), g_Config.m_ClAutoGreetText, Pending.m_aName);
				else
					str_format(aMsg, sizeof(aMsg), "%s: %s", Pending.m_aName, g_Config.m_ClAutoGreetText);
				GameClient()->m_Chat.SendChat(0, aMsg);
			}
			s_GreetPendingId = -1;
		}

		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const auto &Client = GameClient()->m_aClients[i];
			if(!Client.m_Active || i == LocalId)
			{
				s_SeenValid[i] = false;
				continue;
			}
			const bool IsNew = !s_SeenValid[i] || str_comp(s_aSeenName[i], Client.m_aName) != 0;
			str_copy(s_aSeenName[i], Client.m_aName);
			s_SeenValid[i] = true;
			if(!s_Primed || !IsNew)
				continue;
			if(!Client.m_Friend)
				continue;
			// 排队等他真正进图后再发，一次只排一个
			if(s_GreetPendingId < 0)
			{
				s_GreetPendingId = i;
				str_copy(s_aGreetPendingName, Client.m_aName);
				s_GreetDueMs = AutoNowMs() + 1200.0;
			}
			break;
		}
	}
	if(!s_Primed)
		s_Primed = true;
}
