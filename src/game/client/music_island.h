/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_MUSIC_ISLAND_H
#define GAME_CLIENT_MUSIC_ISLAND_H

#include <base/vmath.h>

#include <game/client/component.h>

#include <vector>

/** 一行 LRC 歌词。 */
struct SLyricLine
{
	int m_TimeMs;
	char m_aText[256];
	char m_aTrans[256]; // 官方译文（没有就是空）；显示为紧贴原文下方的小字
};

/**
 * 顶部「灵动岛」：折叠时显示 时间/局时/ping/fps/预测/mirror 状态，
 * 按 H 展开成网易云迷你播放器（封面、歌名、歌词、播放控制）。
 *
 * 原本是 components/hud.cpp 里的一整段，2026-11 拆成独立模块；
 * 拆分时只搬位置、不改逻辑，行为与原实现一致。
 */
/** 收到别人 /swap 我的广播：记下发人名和倒计时秒数，HUD 上弹一颗小胶囊。 */
void MusicIslandNotifySwap(const char *pFromName, int Seconds);

/** 对方 /cancelswap 取消了换位请求：收起倒计时胶囊，改弹一条「已取消」提示。 */
void MusicIslandNotifySwapCancel(const char *pFromName);

/** 自动化功能或快捷饼切换开关后：屏幕左侧弹一条「功能名 已开启 / 已关闭」的小胶囊。 */
void MusicIslandNotifyFeatureToggle(const char *pLabel, bool On);

/** 自动化：锤击命中事件（位置），用于复制皮肤/名字与「被锤击」表情。 */
void MusicIslandOnHammerHit(class CGameClient *pClient, float X, float Y);
/**
 * 事件入队：ProcessEvents 时机太早(m_LocalClientId 还是 -1)，
 * 先记下来，等 UpdateAutoFeatures(快照已解析完) 再处理。
 */
void MusicIslandQueueDeath(int ClientId, bool IsWater);
void MusicIslandQueueHammer(float X, float Y);
/** 在快照解析完后处理排队的事件（由 UpdateAutoFeatures 调用）。 */
void MusicIslandFlushEvents(class CGameClient *pClient);
/** 自动化：本地按下开火键的瞬间调用（不等快照，做到一锤就变）。 */
/** 自动化：死亡事件，IsWater 由调用方按 TILE_DEATH 判定。 */
void MusicIslandOnDeath(class CGameClient *pClient, int ClientId, bool IsWater);
/** 自动化：收到一条聊天消息，用于关键词自动回复。 */
void MusicIslandOnChatLine(class CGameClient *pClient, const char *pMessage, int FromClientId);

class CMusicIsland : public CComponentInterfaces
{
public:

	/** 绑定 game client，拿到 Graphics/Input/Http 等接口。由 CHud::OnInit 调用。 */
	void Init(class CGameClient *pClient) { OnInterfacesInit(pClient); }

	/** 处理展开/收起快捷键与展开动画，每帧调用一次。 */
	void UpdateOpenState();

	/** 自动化功能的每帧轮询（被勾住、长按 shift、好友进服问候）。 */
	void UpdateAutoFeatures();

	/** 绘制胶囊（折叠信息条与展开播放器由同一个动画参数插值）。 */
	void Render(float Width, float Height);

	/** 「开词理由」小窗的键盘输入（由 CHud::OnInput 转发），小窗没开时返回 false。 */
	bool OnInput(const IInput::CEvent &Event);

	/** 别人 /swap 我时，聊天上方那颗小胶囊（谁 + 倒计时），倒计时结束自己消失。 */
	void RenderSwapPopup(float Width, float Height);

	/** 展开状态下会接管鼠标，controls.cpp 用这个决定是否冻结游戏输入。 */
	bool IsCapturingInput() const;

	/** 统一设置展开状态：切换鼠标模式与光标显示。 */
	void SetOpen(bool Open);

	/** 离开游戏/退出时强制收起：只清状态，不动鼠标模式。 */
	void ForceClose();

	bool IsOpen() const;

	/** 上一帧胶囊的右边缘（HUD 单位）。玩家头像行靠这个避让，别被胶囊压住。 */
	static float IslandRightEdge();

private:
	/** 读网易云主窗口标题（"歌名 - 歌手"）。 */
	const char *NeteaseNowPlayingTitle();

	/** 解析 LRC 文本：[mm:ss.xx]歌词。 */
	void ParseLrc(const char *pText, std::vector<SLyricLine> *pOut);

	/** 按歌名搜网易云歌曲 id。 */
	void LyricSearchRequest(const char *pTitle);

	/** 按歌曲 id 取歌词。 */
	void LyricFetchRequest(const char *pId);

	/** 触发封面抓取（detail 拿 picUrl -> 下载图片 -> WIC 解码 -> 纹理）。 */
	void StartCoverFetch(const char *pSongId, const char *pSongName);

	/** 推进封面抓取状态机。 */
	void UpdateCover();

	/** 封面抓取失败：按指数退避安排重试（最多 3 次）。 */
	void CoverFailed();

	/** 推进歌词状态机并按进度更新当前显示行。 */
	void StartCoverFetchQQ(const char *pAlbumMid);
	// 直接用地址下载封面（网易云 CDP 里读到的播放器封面图），不依赖歌名搜索
	void StartCoverFetchDirect(const char *pUrl, const char *pSongName);	void UpdateLyricState(const char *pTitle, const char *pArtist, int ElapsedSec);
	void LyricSearchQQ(const char *pTitle);
	void LyricFetchQQ(const char *pSongMid);
	void LyricFetchQrc(int SongId);
	void StartFallback163();

	/** 系统绝对鼠标位置 -> HUD 逻辑坐标。 */
	vec2 IslandMousePos(float Width, float Height);

	/** 画一个圆形图标按钮，返回是否被点击。 */
	bool DrawMusicButton(float Width, float Height, float X, float Y, float W, float H, const char *pIcon, bool Clicked, bool bAccent, float Alpha);
};

#endif
