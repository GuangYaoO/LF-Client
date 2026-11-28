#ifndef GAME_CLIENT_SMTC_H
#define GAME_CLIENT_SMTC_H

/**
 * 系统媒体会话（Windows SMTC）中网易云的状态快照。
 *
 * 这个结构由内部缓存填充：不会每帧都去问系统（走 WinRT 很贵），
 * 默认最多每 500ms 刷新一次，调用方可以随便每帧读。
 * 位置进度需要在两次刷新之间自己插值，见 m_ReadTime。
 */
struct SSmtcPlayback
{
	bool m_Valid = false;      // 是否找到了网易云的媒体会话
	bool m_HasPosition = false; // 会话是否真的带时间轴（网易云原生 SMTC 只给歌名歌手，位置恒为 0）
	bool m_Playing = false;    // 是否正在播放
	long long m_PositionMs = 0; // 刷新那一刻的播放位置
	long long m_DurationMs = 0; // 总时长
	long long m_ReadTime = 0;   // 读到时的时间戳（time_get()），用于插值
	char m_aTitle[256] = "";    // 歌名（SMTC 媒体属性，不含歌手）
	char m_aArtist[128] = "";   // 歌手
	char m_aSource[128] = "";   // 会话来源 AppId（区分 cloudmusic / QQMusic / Spotify 等）
};

/** 取缓存快照（必要时内部刷新，永不返回 nullptr）。 */
const SSmtcPlayback *SmtcGetPlayback();

/**
 * 指定要跟进的播放器：0=自动（谁在放就跟谁），1=网易云，2=QQ音乐。
 * 两个播放器同时开着时，手动指定才不会跟错会话。
 */
void SmtcSetPreferredSource(int Mode);

/** 临时诊断：最近一次读取到的会话信息（用于调试）。 */
const char *SmtcGetDiag();

#endif
