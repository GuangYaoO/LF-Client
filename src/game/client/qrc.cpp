/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
// QQ 音乐 QRC 逐字歌词解密（私有类 DES 3DES + zlib 解压）。
// 算法结构与 SuJiKiNen/LyricDecoder 的公开实现一致，仅用于格式互操作。
#include "qrc.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <zlib.h>

typedef uint64_t u64;
typedef uint32_t u32;

// ---- 位表（与 QQ 私有算法一致）----

static const int P_BOX[32] = {
	16, 7, 20, 21, 29, 12, 28, 17, 1, 15, 23, 26, 5, 18, 31, 10, 2, 8, 24, 14, 32, 27, 3, 9, 19, 13, 30, 6, 22, 11, 4, 25
};
static const int E_BOX[48] = {
	32, 1, 2, 3, 4, 5, 4, 5, 6, 7, 8, 9, 8, 9, 10, 11, 12, 13, 12, 13, 14, 15, 16, 17, 16, 17, 18, 19, 20, 21, 20, 21, 22, 23, 24, 25, 24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1
};
static const int KEY_RND_SHIFT[16] = {
	1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1
};
static const int KEY_PERM_C[28] = {
	56, 48, 40, 32, 24, 16, 8, 0, 57, 49, 41, 33, 25, 17, 9, 1, 58, 50, 42, 34, 26, 18, 10, 2, 59, 51, 43, 35
};
static const int KEY_PERM_D[28] = {
	62, 54, 46, 38, 30, 22, 14, 6, 61, 53, 45, 37, 29, 21, 13, 5, 60, 52, 44, 36, 28, 20, 12, 4, 27, 19, 11, 3
};
static const int KEY_COMPRESSION[48] = {
	13, 16, 10, 23, 0, 4, 2, 27, 14, 5, 20, 9, 22, 18, 11, 3, 25, 7, 15, 6, 26, 19, 12, 1, 40, 51, 30, 36, 46, 54, 29, 39, 50, 44, 32, 47, 43, 48, 38, 55, 33, 52, 45, 41, 49, 35, 28, 31
};
static const int IP_RULE[64] = {
	34, 42, 50, 58, 2, 10, 18, 26, 36, 44, 52, 60, 4, 12, 20, 28, 38, 46, 54, 62, 6, 14, 22, 30, 40, 48, 56, 64, 8, 16, 24, 32, 33, 41, 49, 57, 1, 9, 17, 25, 35, 43, 51, 59, 3, 11, 19, 27, 37, 45, 53, 61, 5, 13, 21, 29, 39, 47, 55, 63, 7, 15, 23, 31
};
static const int INV_IP_RULE[64] = {
	37, 5, 45, 13, 53, 21, 61, 29, 38, 6, 46, 14, 54, 22, 62, 30, 39, 7, 47, 15, 55, 23, 63, 31, 40, 8, 48, 16, 56, 24, 64, 32, 33, 1, 41, 9, 49, 17, 57, 25, 34, 2, 42, 10, 50, 18, 58, 26, 35, 3, 43, 11, 51, 19, 59, 27, 36, 4, 44, 12, 52, 20, 60, 28
};

static const u32 SBOX[8][64] = {
	{14, 4, 13, 1, 2, 15, 11, 8, 3, 10, 6, 12, 5, 9, 0, 7, 0, 15, 7, 4, 14, 2, 13, 1, 10, 6, 12, 11, 9, 5, 3, 8, 4, 1, 14, 8, 13, 6, 2, 11, 15, 12, 9, 7, 3, 10, 5, 0, 15, 12, 8, 2, 4, 9, 1, 7, 5, 11, 3, 14, 10, 0, 6, 13},
	{15, 1, 8, 14, 6, 11, 3, 4, 9, 7, 2, 13, 12, 0, 5, 10, 3, 13, 4, 7, 15, 2, 8, 15, 12, 0, 1, 10, 6, 9, 11, 5, 0, 14, 7, 11, 10, 4, 13, 1, 5, 8, 12, 6, 9, 3, 2, 15, 13, 8, 10, 1, 3, 15, 4, 2, 11, 6, 7, 12, 0, 5, 14, 9},
	{10, 0, 9, 14, 6, 3, 15, 5, 1, 13, 12, 7, 11, 4, 2, 8, 13, 7, 0, 9, 3, 4, 6, 10, 2, 8, 5, 14, 12, 11, 15, 1, 13, 6, 4, 9, 8, 15, 3, 0, 11, 1, 2, 12, 5, 10, 14, 7, 1, 10, 13, 0, 6, 9, 8, 7, 4, 15, 14, 3, 11, 5, 2, 12},
	{7, 13, 14, 3, 0, 6, 9, 10, 1, 2, 8, 5, 11, 12, 4, 15, 13, 8, 11, 5, 6, 15, 0, 3, 4, 7, 2, 12, 1, 10, 14, 9, 10, 6, 9, 0, 12, 11, 7, 13, 15, 1, 3, 14, 5, 2, 8, 4, 3, 15, 0, 6, 10, 10, 13, 8, 9, 4, 5, 11, 12, 7, 2, 14},
	{2, 12, 4, 1, 7, 10, 11, 6, 8, 5, 3, 15, 13, 0, 14, 9, 14, 11, 2, 12, 4, 7, 13, 1, 5, 0, 15, 10, 3, 9, 8, 6, 4, 2, 1, 11, 10, 13, 7, 8, 15, 9, 12, 5, 6, 3, 0, 14, 11, 8, 12, 7, 1, 14, 2, 13, 6, 15, 0, 9, 10, 4, 5, 3},
	{12, 1, 10, 15, 9, 2, 6, 8, 0, 13, 3, 4, 14, 7, 5, 11, 10, 15, 4, 2, 7, 12, 9, 5, 6, 1, 13, 14, 0, 11, 3, 8, 9, 14, 15, 5, 2, 8, 12, 3, 7, 0, 4, 10, 1, 13, 11, 6, 4, 3, 2, 12, 9, 5, 15, 10, 11, 14, 1, 7, 6, 0, 8, 13},
	{4, 11, 2, 14, 15, 0, 8, 13, 3, 12, 9, 7, 5, 10, 6, 1, 13, 0, 11, 7, 4, 9, 1, 10, 14, 3, 5, 12, 2, 15, 8, 6, 1, 4, 11, 13, 12, 3, 7, 14, 10, 15, 6, 8, 0, 5, 9, 2, 6, 11, 13, 8, 1, 4, 10, 7, 9, 5, 0, 15, 14, 2, 3, 12},
	{13, 2, 8, 4, 6, 15, 11, 1, 10, 9, 3, 14, 5, 0, 12, 7, 1, 15, 13, 8, 10, 3, 7, 4, 12, 5, 6, 11, 0, 14, 9, 2, 7, 11, 4, 1, 9, 12, 14, 2, 0, 6, 10, 13, 15, 3, 5, 8, 2, 1, 14, 7, 4, 10, 8, 13, 15, 12, 9, 0, 3, 5, 6, 11},
};

static u64 PermuteFromKeyBytes(const unsigned char *pKey, const int *pTable, int Len)
{
	u64 Out = 0;
	u64 Cur = 1ULL << (Len - 1);
	for(int i = 0; i < Len; i++)
	{
		const int Pos = pTable[i];
		const int WordIndex = Pos >> 5;
		const int BitInWord = Pos & 31;
		const int ByteInWord = BitInWord >> 3;
		const int BitInByte = BitInWord & 7;
		if((pKey[WordIndex * 4 + 3 - ByteInWord] >> (7 - BitInByte)) & 1)
			Out |= Cur;
		Cur >>= 1;
	}
	return Out;
}

static u32 RotateLeft28(u32 Value, int Amount)
{
	const u32 Mask = 0xFFFFFFF0u;
	const u32 Val = Value & Mask;
	return ((Val << Amount) | (Val >> (28 - Amount))) & Mask;
}

static void KeySchedule(const unsigned char *pKey, bool Decrypt, u32 *pOut)
{
	const u64 C0 = PermuteFromKeyBytes(pKey, KEY_PERM_C, 28);
	const u64 D0 = PermuteFromKeyBytes(pKey, KEY_PERM_D, 28);
	u32 C = (u32)(C0 << 4);
	u32 D = (u32)(D0 << 4);
	for(int i = 0; i < 16; i++)
	{
		const int Shift = KEY_RND_SHIFT[i];
		C = RotateLeft28(C, Shift);
		D = RotateLeft28(D, Shift);
		const int ToGen = Decrypt ? 15 - i : i;
		u64 SubKey = 0;
		for(int k = 0; k < 48; k++)
		{
			const int Pos = KEY_COMPRESSION[k];
			const u32 Bit = Pos < 28 ? ((C >> (31 - Pos)) & 1) : ((D >> (31 - (Pos - 27))) & 1);
			if(Bit)
				SubKey |= 1ULL << (47 - k);
		}
		pOut[ToGen * 2] = (u32)((SubKey >> 40) & 0xFF) << 16 | (u32)((SubKey >> 32) & 0xFF) << 8 | (u32)((SubKey >> 24) & 0xFF);
		pOut[ToGen * 2 + 1] = (u32)((SubKey >> 16) & 0xFF) << 16 | (u32)((SubKey >> 8) & 0xFF) << 8 | (u32)(SubKey & 0xFF);
	}
}

static u32 FFunction(u32 State, u32 KeyHigh24, u32 KeyLow24)
{
	u64 E = 0;
	for(int i = 0; i < 48; i++)
	{
		const u32 Bit = (State >> (32 - E_BOX[i])) & 1;
		E |= (u64)Bit << (47 - i);
	}
	const u64 Key = ((u64)KeyHigh24 << 24) | (u64)KeyLow24;
	const u64 X = E ^ Key;
	u32 Pre = 0;
	for(int s = 0; s < 8; s++)
	{
		const u32 B = (u32)((X >> (42 - 6 * s)) & 0x3F);
		const u32 Row = ((B & 0x20) >> 4) | (B & 1);
		const u32 Col = (B >> 1) & 0xF;
		Pre |= (u32)SBOX[s][Row * 16 + Col] << (28 - 4 * s);
	}
	u32 Out = 0;
	for(int i = 0; i < 32; i++)
	{
		const u32 Bit = (Pre >> (32 - P_BOX[i])) & 1;
		Out |= Bit << (31 - i);
	}
	return Out;
}

static u64 Permute64(u64 In, const int *pRule)
{
	u64 Out = 0;
	for(int i = 0; i < 64; i++)
	{
		const int Src = pRule[i];
		if((In >> (64 - Src)) & 1)
			Out |= 1ULL << (63 - i);
	}
	return Out;
}

static void DesCrypt(const unsigned char *pIn, unsigned char *pOut, const u32 *pSchedule)
{
	u64 Block = 0;
	for(int i = 0; i < 8; i++)
		Block = (Block << 8) | pIn[i];
	const u64 Ip = Permute64(Block, IP_RULE);
	u32 Left = (u32)(Ip >> 32);
	u32 Right = (u32)(Ip & 0xFFFFFFFFu);
	for(int i = 0; i < 15; i++)
	{
		const u32 Temp = Right;
		Right = Left ^ FFunction(Right, pSchedule[i * 2], pSchedule[i * 2 + 1]);
		Left = Temp;
	}
	Left = Left ^ FFunction(Right, pSchedule[30], pSchedule[31]);
	const u64 Final = ((u64)Left << 32) | (u64)Right;
	const u64 OutBlock = Permute64(Final, INV_IP_RULE);
	for(int i = 0; i < 8; i++)
		pOut[i] = (unsigned char)((OutBlock >> (56 - i * 8)) & 0xFF);
}

static void TripleDesDecrypt(const unsigned char *pIn, unsigned char *pOut)
{
	static u32 s_aS1[32], s_aS2[32], s_aS3[32];
	static bool s_Init = false;
	if(!s_Init)
	{
		const unsigned char aKey1[8] = {'!', '@', '#', ')', '(', '*', '$', '%'};
		const unsigned char aKey2[8] = {'1', '2', '3', 'Z', 'X', 'C', '!', '@'};
		const unsigned char aKey3[8] = {'!', '@', '#', ')', '(', 'N', 'H', 'L'};
		KeySchedule(aKey3, true, s_aS1);
		KeySchedule(aKey2, false, s_aS2);
		KeySchedule(aKey1, true, s_aS3);
		s_Init = true;
	}
	unsigned char aT1[8], aT2[8];
	DesCrypt(pIn, aT1, s_aS1);
	DesCrypt(aT1, aT2, s_aS2);
	DesCrypt(aT2, pOut, s_aS3);
}

static int HexVal(char c)
{
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if(c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

bool QrcDecryptHexToXml(const std::string &Hex, std::string *pOutXml)
{
	if(Hex.size() < 16 || Hex.size() % 16 != 0)
		return false;
	std::vector<unsigned char> Data(Hex.size() / 2);
	for(size_t i = 0; i < Data.size(); i++)
	{
		const int Hi = HexVal(Hex[i * 2]);
		const int Lo = HexVal(Hex[i * 2 + 1]);
		if(Hi < 0 || Lo < 0)
			return false;
		Data[i] = (unsigned char)((Hi << 4) | Lo);
	}
	std::vector<unsigned char> Dec(Data.size());
	for(size_t i = 0; i + 8 <= Data.size(); i += 8)
		TripleDesDecrypt(&Data[i], &Dec[i]);

	// zlib 解压：逐步放大目标缓冲区
	std::vector<unsigned char> Out(1 << 16);
	for(int Attempt = 0; Attempt < 6; Attempt++)
	{
		uLongf DestLen = (uLongf)Out.size();
		const int Ret = uncompress((Bytef *)Out.data(), &DestLen, (const Bytef *)Dec.data(), (uLong)Dec.size());
		if(Ret == Z_OK)
		{
			std::string Text((const char *)Out.data(), (size_t)DestLen);
			// 去掉可能的 UTF-8 BOM
			if(Text.size() >= 3 && (unsigned char)Text[0] == 0xEF && (unsigned char)Text[1] == 0xBB && (unsigned char)Text[2] == 0xBF)
				Text.erase(0, 3);
			*pOutXml = Text;
			return true;
		}
		if(Ret != Z_BUF_ERROR)
			return false;
		Out.resize(Out.size() * 4);
	}
	return false;
}

static void XmlUnescape(const char *pIn, std::string *pOut)
{
	pOut->clear();
	for(const char *p = pIn; *p; p++)
	{
		if(*p != '&')
		{
			pOut->push_back(*p);
			continue;
		}
		if(strncmp(p, "&amp;", 5) == 0)
		{
			pOut->push_back('&');
			p += 4;
		}
		else if(strncmp(p, "&quot;", 6) == 0)
		{
			pOut->push_back('"');
			p += 5;
		}
		else if(strncmp(p, "&lt;", 4) == 0)
		{
			pOut->push_back('<');
			p += 3;
		}
		else if(strncmp(p, "&gt;", 4) == 0)
		{
			pOut->push_back('>');
			p += 3;
		}
		else if(strncmp(p, "&apos;", 6) == 0)
		{
			pOut->push_back('\'');
			p += 5;
		}
		else if(strncmp(p, "&#39;", 5) == 0)
		{
			pOut->push_back('\'');
			p += 4;
		}
		else
			pOut->push_back(*p);
	}
}

static bool ParseIntAt(const char *&p, int *pOut)
{
	while(*p == ' ' || *p == '\t')
		p++;
	if(*p < '0' || *p > '9')
		return false;
	int Value = 0;
	bool Any = false;
	while(*p >= '0' && *p <= '9')
	{
		Value = Value * 10 + (*p - '0');
		p++;
		Any = true;
	}
	if(!Any)
		return false;
	*pOut = Value;
	return true;
}

// 解析一行：`[start,len]文本(s,l)文本(s,l)...`
static bool ParseQrcLine(const std::string &Line, SQrcLine *pOut)
{
	size_t i = 0;
	while(i < Line.size() && (Line[i] == ' ' || Line[i] == '\t'))
		i++;
	if(i >= Line.size() || Line[i] != '[')
		return false;
	i++;
	int StartMs = 0;
	int LenMs = 0;
	{
		const char *p = Line.c_str() + i;
		if(!ParseIntAt(p, &StartMs))
			return false;
		while(*p == ' ')
			p++;
		if(*p != ',')
			return false;
		p++;
		if(!ParseIntAt(p, &LenMs))
			return false;
		while(*p == ' ')
			p++;
		if(*p != ']')
			return false;
		p++;
		i = (size_t)(p - Line.c_str());
	}
	if(i >= Line.size())
		return false;

	SQrcLine ResultLine;
	ResultLine.m_StartMs = StartMs;
	ResultLine.m_LenMs = LenMs;
	ResultLine.m_Text.clear();
	std::string Text;
	size_t WordStart = i;
	while(i <= Line.size())
	{
		if(i == Line.size() || Line[i] == '(')
		{
			std::string Chunk = Line.substr(WordStart, i - WordStart);
			if(!Chunk.empty())
			{
				SQrcWord Word;
				Word.m_StartMs = ResultLine.m_Text.empty() && ResultLine.m_vWords.empty() ? StartMs : StartMs;
				Word.m_LenMs = 0;
				Word.m_Text = Chunk;
				ResultLine.m_vWords.push_back(Word);
			}
			if(i >= Line.size())
				break;
			// 解析 (start,len)
			i++;
			const char *p = Line.c_str() + i;
			int WStart = 0, WLen = 0;
			if(!ParseIntAt(p, &WStart))
				break;
			while(*p == ' ')
				p++;
			if(*p != ',')
				break;
			p++;
			if(!ParseIntAt(p, &WLen))
				break;
			while(*p == ' ')
				p++;
			if(*p != ')')
				break;
			p++;
			i = (size_t)(p - Line.c_str());
			WordStart = i;
			if(!ResultLine.m_vWords.empty())
			{
				ResultLine.m_vWords.back().m_StartMs = WStart;
				ResultLine.m_vWords.back().m_LenMs = WLen;
			}
		}
		else
			i++;
	}

	for(const SQrcWord &Word : ResultLine.m_vWords)
		ResultLine.m_Text += Word.m_Text;
	*pOut = ResultLine;
	return true;
}

bool QrcParseXml(const char *pXml, std::vector<SQrcLine> *pOutLines)
{
	pOutLines->clear();
	if(!pXml)
		return false;
	const char *pTag = strstr(pXml, "LyricContent=\"");
	if(!pTag)
		return false;
	pTag += strlen("LyricContent=\"");
	const char *pEnd = pTag;
	while(*pEnd && *pEnd != '"')
		pEnd++;
	if(!*pEnd)
		return false;
	std::string Content;
	XmlUnescape(std::string(pTag, pEnd).c_str(), &Content);

	// 按行拆
	const char *p = Content.c_str();
	while(*p)
	{
		const char *pLineEnd = p;
		while(*pLineEnd && *pLineEnd != '\n')
			pLineEnd++;
		std::string Line(p, pLineEnd);
		while(!Line.empty() && (Line.back() == '\r' || Line.back() == ' '))
			Line.pop_back();
		SQrcLine Parsed;
		if(ParseQrcLine(Line, &Parsed))
			pOutLines->push_back(Parsed);
		p = *pLineEnd ? pLineEnd + 1 : pLineEnd;
	}
	return !pOutLines->empty();
}

int QrcSungBytes(const SQrcLine &Line, int NowMs)
{
	int Bytes = 0;
	for(const SQrcWord &Word : Line.m_vWords)
	{
		if(Word.m_StartMs > NowMs)
			break;
		Bytes += (int)Word.m_Text.size();
	}
	if(Bytes > (int)Line.m_Text.size())
		Bytes = (int)Line.m_Text.size();
	return Bytes;
}
