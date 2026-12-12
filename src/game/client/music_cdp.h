#ifndef GAME_CLIENT_MUSIC_CDP_H
#define GAME_CLIENT_MUSIC_CDP_H

#include <base/types.h>
#include <base/time.h>

// 通过网易云音乐内建 CEF 的调试通道读「毫秒级」播放位置。
//
// 背景：3.x 的网易云是 CEF 应用，界面里播放进度条的 value/max 就是真实的
// 播放位置/总时长（单位秒、带三位小数）。只要让网易云带
// `--remote-debugging-port=9222` 启动，就能用 CDP（DevTools 协议）把这两个值读出来。
//
// 相比另外两条路：
//   - SMTC：网易云原生只上报歌名/歌手，位置恒为 0（装 InfLink 才有时间轴）；
//   - OCR：只能对到句（±2~4 秒），还要求停在歌词页；
//   - CDP：精确到毫秒、窗口最小化也能读、不需要安装任何插件。
//
// 非 Windows 平台全空实现。

struct SMusicCdpState
{
	bool m_Valid = false;    // 最近一次是否成功读到
	bool m_Playing = false;  // 位置在推进（两次采样变大）
	long long m_PosMs = 0;   // 播放位置（毫秒）
	long long m_DurMs = 0;   // 总时长（毫秒）
	long long m_Tick = 0;    // 位置的锚点时刻（数值变化那一刻，time_get()）
	long long m_ReadTick = 0; // 最近一次成功读到的时刻（判断数据是否过期用这个）
	char m_aCurLine[256] = "";  // 网易云自己高亮的歌词当前句（没有就是空）
	char m_aNextLine[256] = ""; // 下一句
	char m_aCoverUrl[512] = ""; // 播放器正在显示的封面图地址（网易云自己加载好的那张）
	char m_aSongId[32] = "";   // 当前播放的网易云歌曲 id（拿它去 song/detail 取封面最准）
};

// 启动/停止后台轮询线程（重复调用安全）
void MusicCdpStart();
void MusicCdpStop();

// 取最近一次结果；有数据返回 true。线程安全（内部加锁拷贝）。
bool MusicCdpGet(SMusicCdpState *pOut);

// 网易云在跑、但没带调试端口时，用带端口的方式重启它（后台线程执行，立即返回）。
// 不会修改网易云的任何文件或快捷方式，只是结束进程再拉起来。
void MusicCdpEnsurePort();

// 正在用带调试端口的方式重启网易云（后台线程还没跑完）。
// 灵动岛用它决定「歌名短暂为空」时要不要继续保持展开/辉光。
bool MusicCdpIsRestarting();

// 诊断：最近一次连接/读取的状态描述（如 "cdp: 9222 未开"、"cdp: ok"）
const char *MusicCdpDiag();

// 往网易云页面发一句 JS（用来点它的上一首/下一首/播放按钮）。
// 这样控制是精确投给网易云的，不会像系统媒体键那样被 QQ 音乐抢走。异步执行。
void MusicCdpCommand(const char *pJs);

#endif
