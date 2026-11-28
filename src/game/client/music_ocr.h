#ifndef GAME_CLIENT_MUSIC_OCR_H
#define GAME_CLIENT_MUSIC_OCR_H

#include <base/types.h>
#include <base/time.h>

// 从网易云音乐的界面上「看」出当前播放位置。
//
// 背景：网易云 PC 版不注册系统媒体会话（SMTC 会话数恒为 0），也不开本地 HTTP 端口，
// UI 自动化读不到它 CEF 界面里的文本。但它的「正在播放」页会把整段歌词和当前正在唱的
// 那一句一起画出来（当前句是白色高亮、其它句是暗灰）。所以这里走：
//   PrintWindow 抓窗口 -> Windows.Media.Ocr 识别文字 -> 交回主线程去和 LRC 对时间。
// 精度到句（±2~4 秒），但零配置、不需要用户装任何东西，开源时最友好。
//
// 非 Windows 平台上全是空实现，不影响编译。

struct SMusicOcrLine
{
	char m_aText[192];
	int m_X, m_Y, m_W, m_H;
	int m_Bright; // 该行的平均亮度 0~255，网易云把当前句画得更亮
};

struct SMusicOcrSnapshot
{
	SMusicOcrLine m_aLines[24];
	int m_NumLines;
	int64_t m_Tick; // 抓取时刻（time_get()）
	bool m_bOk;
};

// 启动/停止后台抓取线程（重复调用安全）
void MusicOcrStart();
void MusicOcrStop();

// 主线程每帧告诉后台「现在需不需要抓」（没在放歌就别烧 CPU）
void MusicOcrSetWant(bool Want);

// 有新结果就取走并返回 true；没有新结果返回 false
bool MusicOcrTake(SMusicOcrSnapshot *pOut);

#endif
