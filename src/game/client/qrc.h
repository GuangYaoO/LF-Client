#ifndef GAME_CLIENT_QRC_H
#define GAME_CLIENT_QRC_H

#include <string>
#include <vector>

// QQ 音乐 QRC 逐字歌词：解密 + 解析
// 加密方式是 QQ 私有的「类 DES」3DES(ECB)，解出来是 zlib 压缩的 XML。

struct SQrcWord
{
	int m_StartMs;
	int m_LenMs;
	std::string m_Text;
};

struct SQrcLine
{
	int m_StartMs;
	int m_LenMs;
	std::string m_Text;
	std::vector<SQrcWord> m_vWords;
};

/** 把 lyric_download.fcg 返回的 CDATA 十六进制串解成 XML 文本（含 zlib 解压）。 */
bool QrcDecryptHexToXml(const std::string &Hex, std::string *pOutXml);

/** 解析 XML 里的 QRC 逐字歌词。 */
bool QrcParseXml(const char *pXml, std::vector<SQrcLine> *pOutLines);

/** 已「唱过」的字节数（用于逐字染色）。 */
int QrcSungBytes(const SQrcLine &Line, int NowMs);

#endif
