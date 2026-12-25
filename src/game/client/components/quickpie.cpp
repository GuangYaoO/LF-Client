/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "quickpie.h"

#include <algorithm>

#include <base/math.h>
#include <base/vmath.h>

#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <generated/protocol.h>

#include <game/client/gameclient.h>
#include <game/client/music_island.h>
#include <game/client/ui.h>

// 一个功能槽的可选项：ID（写进配置）、显示名（画在饼上）、要执行的命令
struct SQuickPieAction
{
	const char *m_pId;
	const char *m_pLabel;
	const char *m_pCmd;
	const char *m_pCard; // 所属设置页卡片（卡片标题）；空串 = 独立功能
	int *m_pToggle; // 开关类功能对应的配置项，用来显示「已开启」颜色和开关提示；空 = 一次性动作
};

// Console()->ExecuteLine 本身就是"按下再松开"（内部先走 Stroke 1 再走 Stroke 0），
// 所以 +weaponN 这类命令直接扔进去就行，不用手动分两次。
static const SQuickPieAction s_aQuickPieActions[] = {
	{"act.kill", "自杀", "kill", "", nullptr},

	{"lf.hammer", "自动切锤", "toggle cl_auto_switch_hammer 0 1", "切锤", &g_Config.m_ClAutoSwitchHammer},
	{"lf.guard", "保护名单", "toggle cl_auto_hammer_guard 0 1", "切锤", &g_Config.m_ClAutoHammerGuard},


	{"lf.trail", "拖尾", "toggle show_trail 0 1", "拖尾", &g_Config.m_ClShowTrail},
	{"lf.trailrainbow", "彩虹", "toggle show_trail_rainbow 0 1", "拖尾", &g_Config.m_ClShowTrailRainbow},

	{"lf.sync", "同步", "toggle player_sync_master 0 1", "同步", &g_Config.m_ClPlayerSyncMaster},

	{"lf.chat", "关键词回复", "toggle cl_auto_chat_enable 0 1", "聊天", &g_Config.m_ClAutoChatEnable},
	{"lf.greet", "好友问好", "toggle cl_auto_greet_friend 0 1", "聊天", &g_Config.m_ClAutoGreetFriend},

	{"lf.island", "灵动岛", "toggle cl_dynamic_island 0 1", "灵动岛", &g_Config.m_ClDynamicIsland},
	{"lf.lyric", "歌词", "toggle cl_island_lyric 0 1", "歌词", &g_Config.m_ClIslandLyric},

	{"lf.indicator", "开启指示器", "toggle cl_player_indicator 0 1", "玩家指示器", &g_Config.m_ClPlayerIndicator},
	{"lf.indhidescreen", "屏幕内隐藏", "toggle cl_player_indicator_hide_in_screen 0 1", "玩家指示器", &g_Config.m_ClPlayerIndicatorHideInScreen},
	{"lf.indfrozen", "仅冻结玩家", "toggle cl_player_indicator_only_frozen 0 1", "玩家指示器", &g_Config.m_ClPlayerIndicatorOnlyFrozen},
	{"lf.indteam", "仅队伍内", "toggle cl_player_indicator_only_team 0 1", "玩家指示器", &g_Config.m_ClPlayerIndicatorOnlyTeam},
	{"lf.indminitee", "迷你Tee", "toggle cl_player_indicator_mini_tee 0 1", "玩家指示器", &g_Config.m_ClPlayerIndicatorMiniTee},
	{"lf.indoffset", "按距离偏移", "toggle cl_player_indicator_distance_offset 0 1", "玩家指示器", &g_Config.m_ClPlayerIndicatorDistanceOffset},
};

static const int s_NumQuickPieActions = (int)(sizeof(s_aQuickPieActions) / sizeof(s_aQuickPieActions[0]));

static const SQuickPieAction *FindQuickPieAction(const char *pId)
{
	if(pId == nullptr || pId[0] == '\0')
		return nullptr;
	for(int i = 0; i < s_NumQuickPieActions; i++)
	{
		if(str_comp(s_aQuickPieActions[i].m_pId, pId) == 0)
			return &s_aQuickPieActions[i];
	}
	return nullptr;
}

// 槽里是开关类功能并且此刻确实开着，饼上就用开启色显示它的名字。
static bool QuickPieToggleIsOn(const char *pId)
{
	const SQuickPieAction *pAction = FindQuickPieAction(pId);
	return pAction != nullptr && pAction->m_pToggle != nullptr && *pAction->m_pToggle != 0;
}

static float NormalizeAngle(float Angle)
{
	while(Angle < 0.0f)
		Angle += 2.0f * pi;
	while(Angle >= 2.0f * pi)
		Angle -= 2.0f * pi;
	return Angle;
}

// 把配置里那条分号串拆开，落到 6 个槽上；缺失的槽当空槽
static void SplitQuickPieItems(char *pOut /* NUM_OUTER * 32 */, const char *pConfig)
{
	for(int i = 0; i < CQuickPie::NUM_OUTER; i++)
		pOut[i * 32] = '\0';

	if(pConfig == nullptr)
		return;

	int Slot = 0;
	const char *pCur = pConfig;
	while(Slot < CQuickPie::NUM_OUTER && pCur != nullptr && pCur[0] != '\0')
	{
		const char *pEnd = str_find(pCur, ";");
		const int Len = pEnd == nullptr ? (int)str_length(pCur) : (int)(pEnd - pCur);
		int Written = 0;
		for(int i = 0; i < Len && Written < 31; i++)
		{
			if(pCur[i] == ' ')
				continue;
			pOut[Slot * 32 + Written] = pCur[i];
			Written++;
		}
		pOut[Slot * 32 + Written] = '\0';
		Slot++;
		pCur = pEnd == nullptr ? nullptr : pEnd + 1;
	}
}

const char *CQuickPie::ConfiguredId(int Slot)
{
	static char s_aSlots[NUM_OUTER * 32];
	SplitQuickPieItems(s_aSlots, g_Config.m_ClQuickPieItems);
	if(Slot >= 0 && Slot < NUM_OUTER)
		return &s_aSlots[Slot * 32];
	if(Slot == SLOT_CENTER && !CenterSlotEnabled())
		return "";
	return g_Config.m_ClQuickPieCenter;
}

// 只有认得的动作才算有效槽位。空槽、拼错的 ID、已下线的旧 ID 都不能高亮或被点击执行。
static bool QuickPieSlotIsUsable(int Slot)
{
	if(Slot < 0 || Slot >= CQuickPie::NUM_SLOTS)
		return false;
	return FindQuickPieAction(CQuickPie::ConfiguredId(Slot)) != nullptr;
}

static bool QuickPieHasUsableSlot()
{
	for(int Slot = 0; Slot < CQuickPie::NUM_SLOTS; Slot++)
		if(QuickPieSlotIsUsable(Slot))
			return true;
	return false;
}

int CQuickPie::NumIds() { return s_NumQuickPieActions + 1; } // +1 = 空槽

bool CQuickPie::IsUsableKey(int Key)
{
	return Key > KEY_FIRST && Key < KEY_LAST && Key != KEY_ESCAPE && Key != KEY_BACKSPACE && Key != KEY_MOUSE_1;
}

bool CQuickPie::CenterSlotEnabled()
{
	return g_Config.m_ClQuickPieTrigger == TRIGGER_CLICK;
}

const char *CQuickPie::IdAt(int Index)
{
	if(Index <= 0 || Index > s_NumQuickPieActions)
		return "";
	return s_aQuickPieActions[Index - 1].m_pId;
}

int CQuickPie::IndexOfId(const char *pId)
{
	if(pId == nullptr || pId[0] == '\0')
		return 0;
	for(int i = 0; i < s_NumQuickPieActions; i++)
	{
		if(str_comp(s_aQuickPieActions[i].m_pId, pId) == 0)
			return i + 1;
	}
	return 0;
}

const char *CQuickPie::CardOfId(const char *pId)
{
	const SQuickPieAction *pAction = FindQuickPieAction(pId);
	return pAction == nullptr ? "" : pAction->m_pCard;
}
const char *CQuickPie::LabelOfId(const char *pId)
{
	const SQuickPieAction *pAction = FindQuickPieAction(pId);
	return pAction == nullptr ? "" : pAction->m_pLabel;
}

CQuickPie::CQuickPie()
{
	OnReset();
}

void CQuickPie::OnReset()
{
	m_Active = false;
	m_HotKeyWasDown = false;
	m_HotKeyOpened = false;
	m_Selected = -1;
	m_HoverPrimed = false;
	m_HoverBlockedSlot = -1;
}

void CQuickPie::OnRelease()
{
	ClosePie();
}

void CQuickPie::OnConsoleInit()
{
	Console()->Register("+quickpie", "", CFGFLAG_CLIENT, ConKeyQuickPie, this, "Open the quick pie selector");
}

void CQuickPie::ConKeyQuickPie(IConsole::IResult *pResult, void *pUserData)
{
	CQuickPie *pSelf = (CQuickPie *)pUserData;
	const bool Down = pResult->GetInteger(0) != 0;

	// 记分板/菜单开着时不抢
	if(pSelf->GameClient()->m_Scoreboard.IsActive() || pSelf->GameClient()->m_Menus.IsActive())
	{
		pSelf->ClosePie();
		return;
	}

	if(Down)
	{
		// 跟表情轮盘互斥：后开的顶掉先开的
		if(pSelf->GameClient()->m_Emoticon.IsActive())
			pSelf->GameClient()->m_Emoticon.CloseWheel();
		if(!pSelf->m_Active)
		{
			pSelf->m_Active = true;
			pSelf->m_Selected = -1;
			pSelf->m_HoverPrimed = false;
			pSelf->m_HoverBlockedSlot = -1;
		}
		// 命令是按下/抬起成对发来的，由它负责这次开关，不算「轮询热键还按着」
		pSelf->m_HotKeyOpened = false;
	}
	else
		pSelf->ClosePie();
}

void CQuickPie::ExecuteSlot(int Slot)
{
	const char *pId = ConfiguredId(Slot);
	const SQuickPieAction *pAction = FindQuickPieAction(pId);
	if(pAction == nullptr)
		return;

	Console()->ExecuteLine(pAction->m_pCmd, IConsole::CLIENT_ID_UNSPECIFIED);
	// 开关类功能：执行完读回实际状态，复用左下角那条现成的开关提示胶囊。
	if(pAction->m_pToggle != nullptr)
		MusicIslandNotifyFeatureToggle(pAction->m_pLabel, *pAction->m_pToggle != 0);
}

int CQuickPie::SelectionAtAim()
{
	if(!g_Config.m_ClQuickPie)
		return -1;

	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0 || LocalId >= MAX_CLIENTS)
		return -1;

	if(!QuickPieHasUsableSlot())
		return -1;

	const CUIRect *pScreen = Ui()->Screen();
	Ui()->MapScreen();
	const vec2 ScreenCenter = pScreen->Center();
	const vec2 CamCenter = GameClient()->m_Camera.m_Center;
	const float Zoom = std::max(0.001f, GameClient()->m_Camera.m_Zoom);

	vec2 PieCenter = ScreenCenter + (GameClient()->m_aClients[LocalId].m_RenderPos - CamCenter) / Zoom;
	float Radius = (float)g_Config.m_ClQuickPieRadius;
	const float MaxRadius = std::min(pScreen->w, pScreen->h) * 0.5f - 12.0f;
	Radius = std::clamp(Radius, 30.0f, std::max(30.0f, MaxRadius));
	PieCenter.x = std::clamp(PieCenter.x, Radius + 4.0f, pScreen->w - Radius - 4.0f);
	PieCenter.y = std::clamp(PieCenter.y, Radius + 4.0f, pScreen->h - Radius - 4.0f);

	const float InnerRadius = Radius * std::clamp((float)g_Config.m_ClQuickPieInner / 100.0f, 0.20f, 0.60f);
	const vec2 AimWorld = GameClient()->m_Controls.m_aTargetPos[g_Config.m_ClDummy];
	const vec2 AimScreen = ScreenCenter + (AimWorld - CamCenter) / Zoom;
	const vec2 Offset = AimScreen - PieCenter;
	const float Dist = length(Offset);

	int Selected;
	if(Dist < InnerRadius)
		Selected = SLOT_CENTER;
	else
	{
		const float AimAngle = angle(Offset);
		const float Shifted = NormalizeAngle(AimAngle + pi / 6.0f);
		Selected = (int)(Shifted / (2.0f * pi / (float)NUM_OUTER)) % NUM_OUTER;
	}
	// 内圈空着时整块圆心都是无效区，不能按角度顺手套到外圈；空的外圈也一样不命中。
	return QuickPieSlotIsUsable(Selected) ? Selected : -1;
}

bool CQuickPie::OnInput(const IInput::CEvent &Event)
{
	if(!m_Active || !(Event.m_Flags & IInput::FLAG_PRESS))
		return false;

	if(Event.m_Key == KEY_ESCAPE)
	{
		ClosePie();
		return true;
	}
	if(Event.m_Key == KEY_MOUSE_1)
	{
		// 滑到触发不需要点击确认；开饼期间仍吃掉左键，免得选饼时顺手开火。
		if(g_Config.m_ClQuickPieTrigger == TRIGGER_HOVER)
			return true;
		// 悬停只负责高亮；真正执行必须由这一下左键确认。
		// 无论点没点到槽，都吃掉这次左键，免得选饼时顺手开火。
		// 用点击这一瞬间的准星重新算命中，不读上一帧的悬停结果：
		// 快速甩过去直接点也能选中，不会因为 m_Selected 还停在旧值/-1 而空点。
		const int Selected = SelectionAtAim();
		m_Selected = Selected;
		if(Selected >= 0)
		{
			ClosePie();
			ExecuteSlot(Selected);
		}
		return true;
	}
	return false;
}

void CQuickPie::OnRender()
{
	// 滑到触发时中心槽不可装配、也不可执行；旧配置残留值在这里清掉。
	if(g_Config.m_ClQuickPieTrigger == TRIGGER_HOVER && g_Config.m_ClQuickPieCenter[0] != '\0')
		g_Config.m_ClQuickPieCenter[0] = '\0';
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		ClosePie();
		m_HotKeyWasDown = false;
		return;
	}
	// 设置页里绑的那个「按键」：按住=显示，松开=关闭（不执行）；必须左键点在扇区上才执行。
	// 打字 / 控制台 / 菜单 / 记分板开着时不生效，免得挂在 C 上时打字弹出饼。
	{
		const int Key = g_Config.m_ClQuickPieKey;
		bool HotDown = false;
		if(IsUsableKey(Key))
		{
			HotDown = Input()->KeyIsPressed(Key) &&
				!GameClient()->m_Chat.IsActive() &&
				!GameClient()->m_GameConsole.IsActive() &&
				!GameClient()->m_Menus.IsActive() &&
				!GameClient()->m_Scoreboard.IsActive();
		}
		const bool HotPressed = HotDown && !m_HotKeyWasDown;
		const bool HotReleased = !HotDown && m_HotKeyWasDown;
		m_HotKeyWasDown = HotDown;
		if(HotPressed && !m_Active)
		{
			if(GameClient()->m_Emoticon.IsActive())
				GameClient()->m_Emoticon.CloseWheel();
			m_Active = true;
			m_HotKeyOpened = true;
			m_Selected = -1;
			m_HoverPrimed = false;
			m_HoverBlockedSlot = -1;
		}
		else if(HotReleased && m_HotKeyOpened)
		{
			// 松手只收起，不把准星停在哪个槽当成选择结果。
			ClosePie();
		}
	}

	if(!m_Active)
	{
		m_Selected = -1;
		return;
	}

	// 用 +quickpie 命令打开的饼没有「按住键」的归属；聊天/控制台/菜单/记分板一出现就收起，
	// 否则它会停在界面上继续吃掉左键，把点界面误当成选饼。
	if(GameClient()->m_Chat.IsActive() || GameClient()->m_GameConsole.IsActive() ||
		GameClient()->m_Menus.IsActive() || GameClient()->m_Scoreboard.IsActive())
	{
		ClosePie();
		return;
	}

	if(!g_Config.m_ClQuickPie)
	{
		ClosePie();
		return;
	}

	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0 || LocalId >= MAX_CLIENTS)
	{
		m_Selected = -1;
		return;
	}

	// 至少有一个认得的动作才画饼。空槽、拼错的 ID 一律当作未配置。
	const bool AnyConfigured = QuickPieHasUsableSlot();

	const CUIRect *pScreen = Ui()->Screen();
	Ui()->MapScreen();
	const vec2 ScreenCenter = pScreen->Center();
	const vec2 CamCenter = GameClient()->m_Camera.m_Center;
	const float Zoom = std::max(0.001f, GameClient()->m_Camera.m_Zoom);

	// 饼心跟玩家走，不跟屏幕中心走：这样"往右上推"永远等于右上那个扇区
	vec2 PieCenter = ScreenCenter + (GameClient()->m_aClients[LocalId].m_RenderPos - CamCenter) / Zoom;

	float Radius = (float)g_Config.m_ClQuickPieRadius;
	const float MaxRadius = std::min(pScreen->w, pScreen->h) * 0.5f - 12.0f;
	Radius = std::clamp(Radius, 30.0f, std::max(30.0f, MaxRadius));
	// 贴边时先把饼心推进屏内，推不够再缩半径（见设计文档 3.9）
	PieCenter.x = std::clamp(PieCenter.x, Radius + 4.0f, pScreen->w - Radius - 4.0f);
	PieCenter.y = std::clamp(PieCenter.y, Radius + 4.0f, pScreen->h - Radius - 4.0f);

	const float InnerRadius = Radius * std::clamp((float)g_Config.m_ClQuickPieInner / 100.0f, 0.20f, 0.60f);

	// 方向：从饼心指向准星。DDNet 没有可见鼠标指针，准星的位置就是"鼠标方向"。
	const vec2 AimWorld = GameClient()->m_Controls.m_aTargetPos[g_Config.m_ClDummy];
	const vec2 AimScreen = ScreenCenter + (AimWorld - CamCenter) / Zoom;
	const vec2 Offset = AimScreen - PieCenter;
	const float Dist = length(Offset);
	const float AimAngle = angle(Offset);

	m_Selected = -1;
	if(AnyConfigured)
	{
		if(Dist < InnerRadius)
			m_Selected = QuickPieSlotIsUsable(SLOT_CENTER) ? SLOT_CENTER : -1;
		else
		{
			// 分界线落在 ±30°/90°/150°…，正左正右是扇区中心，横着推最不容易选错
			const float Shifted = NormalizeAngle(AimAngle + pi / 6.0f);
			const int Selected = (int)(Shifted / (2.0f * pi / (float)NUM_OUTER)) % NUM_OUTER;
			m_Selected = QuickPieSlotIsUsable(Selected) ? Selected : -1;
		}
	}

	if(g_Config.m_ClQuickPieTrigger == TRIGGER_HOVER && AnyConfigured)
	{
		// 开饼第一帧只记下指针起初落在哪一格（多半本来就在某个扇区上），
		// 等指针真正滑到另一个外圈扇区（或先离开再滑入）时才执行，避免开饼瞬发。
		if(!m_HoverPrimed)
		{
			m_HoverPrimed = true;
			m_HoverBlockedSlot = m_Selected;
		}
		else if(m_Selected >= 0 && m_Selected != m_HoverBlockedSlot)
		{
			const int Triggered = m_Selected;
			ClosePie();
			ExecuteSlot(Triggered);
			return;
		}
		else if(m_Selected < 0)
			m_HoverBlockedSlot = -1;
	}

	// 至少保留 25% 可见度，避免调成全透明后饼看不见却照样吞左键、触发功能。
	const float Alpha = std::clamp((float)g_Config.m_ClQuickPieAlpha / 100.0f, 0.25f, 1.0f);
	RenderPie(Graphics(), TextRender(), PieCenter, Radius, Alpha, m_Selected);

	// 准星落点提示
	if(Dist > 1.0f)
	{
		Graphics()->QuadsBegin();
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.45f * Alpha);
		Graphics()->DrawCircle(PieCenter.x + Offset.x, PieCenter.y + Offset.y, 4.0f, 12);
		Graphics()->QuadsEnd();
	}

	if(!AnyConfigured)
	{
		const char *pMsg = "快捷饼未配置";
		const float Width = TextRender()->TextWidth(14.0f, pMsg);
		TextRender()->Text(pScreen->w * 0.5f - Width * 0.5f, pScreen->h * 0.5f - 7.0f, 14.0f, pMsg, -1.0f);
	}
}

// ---------------------------------------------------------------------------
// 饼的画法：整张饼在 CPU 上按像素算好，写进一张贴图，再一个 quad 贴出来。
// 之前直接拿 DrawCircle / QuadsDrawFreeform 拼几何体，引擎这些图元不做抗锯齿：
// 2px 的斜线在屏幕上就是锯齿台阶，圆边也是多边形，细线还会因为像素取整时粗时细。
// 现在每个像素按"到形状的距离"算覆盖率（边缘约 1px 渐变），圆、分界线、高亮都是平滑的，
// 还能顺手做竖向渐变、投影、柔光边。贴图按 (半径, 内圈比例, 高亮槽) 缓存，平时每帧只画一个 quad。
// ---------------------------------------------------------------------------
struct SPieBake
{
	IGraphics *m_pOwner;
	IGraphics::CTextureHandle m_Tex;
	int m_QRadius;
	int m_InnerPermille;
	int m_Highlight;
	int m_Half;
	unsigned int m_Stamp;
};

static SPieBake s_aPieBakes[24];
static unsigned int s_PieBakeStamp = 0;

// 预乘 alpha 的 over 合成
static void PieBlendPremul(float *pAcc, float R, float G, float B, float A)
{
	if(A <= 0.0f)
		return;
	const float Inv = 1.0f - pAcc[3];
	pAcc[0] += R * A * Inv;
	pAcc[1] += G * A * Inv;
	pAcc[2] += B * A * Inv;
	pAcc[3] += A * Inv;
}

static IGraphics::CTextureHandle PieMakeTexture(IGraphics *pGfx, int QRadius, float InnerRatio, int Highlight, int *pOutHalf)
{
	const float IR = (float)QRadius * InnerRatio;
	const int Half = QRadius + 14; // 留出投影/柔光的余地
	const int W = Half * 2;
	CImageInfo Image;
	Image.m_Width = W;
	Image.m_Height = W;
	Image.m_Format = CImageInfo::FORMAT_RGBA;
	Image.Allocate();

	const bool CenterHi = Highlight == CQuickPie::SLOT_CENTER;
	const bool OuterHi = Highlight >= 0 && Highlight < CQuickPie::NUM_OUTER;
	const float Span = 2.0f * pi / (float)CQuickPie::NUM_OUTER;

	for(int y = 0; y < W; y++)
	{
		for(int x = 0; x < W; x++)
		{
			const float dx = (float)x + 0.5f - (float)Half;
			const float dy = (float)y + 0.5f - (float)Half;
			const float d = sqrtf(dx * dx + dy * dy);

			// ---- 背景层：投影 + 盘外柔光（预乘 alpha，over 叠在透明上）----
			float aBg[4] = {0.0f, 0.0f, 0.0f, 0.0f};
			{
				// 投影：往下偏一点、边缘散开
				const float Sy = dy - 2.5f;
				const float Sd = sqrtf(dx * dx + Sy * Sy) - (float)QRadius;
				if(Sd < 11.0f)
				{
					const float k = std::clamp(1.0f - Sd / 11.0f, 0.0f, 1.0f);
					PieBlendPremul(aBg, 0.0f, 0.0f, 0.0f, 0.42f * k * k);
				}
				// 外沿柔光
				const float Out = std::max(0.0f, d - (float)QRadius + 1.0f);
				PieBlendPremul(aBg, 0.38f, 0.56f, 1.0f, 0.32f * expf(-Out / 2.6f));
			}

			// ---- 前景：先用"直通颜色 lerp"逐层涂，最后整体再和背景合成 ----
			// 盘体：上稍亮、下稍暗的竖向渐变
			const float DiscCov = std::clamp((float)QRadius - d + 0.5f, 0.0f, 1.0f);
			float aFg[3];
			{
				const float T = std::clamp((dy + (float)QRadius) / (2.0f * (float)QRadius), 0.0f, 1.0f);
				const float Up = 1.0f - T;
				aFg[0] = 0.064f + (0.126f - 0.064f) * Up;
				aFg[1] = 0.082f + (0.158f - 0.082f) * Up;
				aFg[2] = 0.124f + (0.222f - 0.124f) * Up;
			}
			float FgA = DiscCov * 0.94f;
			// 按覆盖率 w 把当前前景色往目标色靠
			auto Paint = [&](float R, float G, float B, float w) {
				w = std::clamp(w, 0.0f, 1.0f);
				aFg[0] += (R - aFg[0]) * w;
				aFg[1] += (G - aFg[1]) * w;
				aFg[2] += (B - aFg[2]) * w;
			};

			// 高亮扇区：从内圈往外渐亮的淡蓝，靠分界线两侧按像素距离抗锯齿
			if(OuterHi)
			{
				const float Mid = -pi / 6.0f + Span * ((float)Highlight + 0.5f);
				const float Ang = atan2f(dy, dx);
				float Rel = remainderf(Ang - Mid, 2.0f * pi);
				if(Rel < 0.0f)
					Rel = -Rel;
				const float Edge = d * sinf(Span * 0.5f - Rel); // 有符号：正 = 在扇区内
				const float SectorCov = std::clamp(Edge + 0.5f, 0.0f, 1.0f) * DiscCov;
				const float T = std::clamp((d - IR) / std::max(1.0f, (float)QRadius - IR), 0.0f, 1.0f);
				Paint(0.30f, 0.54f, 1.0f, SectorCov * (0.07f + 0.25f * T * T));
				// 选中扇区的外沿提亮一点
				const float RimT = std::clamp((d - ((float)QRadius - 8.0f)) / 8.0f, 0.0f, 1.0f);
				Paint(0.55f, 0.74f, 1.0f, SectorCov * 0.45f * RimT * RimT);
			}

			// 内圈外缘的一圈淡暗影，让中心"沉"下去
			if(d > IR)
				Paint(0.0f, 0.0f, 0.0f, 0.30f * expf(-(d - IR) / 3.2f));

			// 六条分界线：细亮线，法向距离算覆盖率，所以是笔直、等宽、带柔边的
			for(int k = 0; k < CQuickPie::NUM_OUTER; k++)
			{
				const float A = pi / 6.0f + Span * (float)k;
				const float DirX = cosf(A);
				const float DirY = sinf(A);
				const float Along = dx * DirX + dy * DirY;
				const float Perp = fabsf(-dx * DirY + dy * DirX);
				if(Along < IR - 1.0f || Along > (float)QRadius + 1.0f || Perp > 2.0f)
					continue;
				const float CovA = std::clamp(std::min(Along - IR, (float)QRadius - Along) + 0.5f, 0.0f, 1.0f);
				const float CovP = std::clamp(1.25f - Perp, 0.0f, 1.0f);
				if(CovA > 0.0f && CovP > 0.0f)
					Paint(0.62f, 0.74f, 0.96f, CovA * CovP * 0.42f);
			}

			// 内圈圆盘
			const float InnerCov = std::clamp(IR - d + 0.5f, 0.0f, 1.0f);
			{
				const float T = std::clamp((dy + IR) / (2.0f * std::max(1.0f, IR)), 0.0f, 1.0f);
				const float Up = 1.0f - T;
				const float Cr = 0.038f + (0.092f - 0.038f) * Up;
				const float Cg = 0.048f + (0.116f - 0.048f) * Up;
				const float Cb = 0.078f + (0.170f - 0.078f) * Up;
				aFg[0] += (Cr - aFg[0]) * InnerCov;
				aFg[1] += (Cg - aFg[1]) * InnerCov;
				aFg[2] += (Cb - aFg[2]) * InnerCov;
				FgA = FgA * (1.0f - InnerCov) + 0.975f * InnerCov;
				if(CenterHi)
					Paint(0.30f, 0.52f, 1.0f, InnerCov * 0.30f);
			}

			// 内圈描边：细亮环 + 一点柔光
			{
				const float HalfW = CenterHi ? 1.45f : 0.90f;
				const float Cov = std::clamp(HalfW + 0.5f - fabsf(d - IR), 0.0f, 1.0f);
				const float Glow = expf(-fabsf(d - IR) / 2.6f) * (CenterHi ? 0.30f : 0.14f);
				Paint(0.50f, 0.68f, 1.0f, Glow);
				Paint(0.60f, 0.76f, 1.0f, Cov * (CenterHi ? 0.95f : 0.72f));
			}

			// 外沿细亮环
			{
				const float Rr = (float)QRadius - 0.9f;
				const float Cov = std::clamp(0.5f + 0.95f - fabsf(d - Rr), 0.0f, 1.0f);
				Paint(0.52f, 0.68f, 0.98f, Cov * 0.82f);
				if(d < Rr && d > Rr - 7.0f)
				{
					const float k = (d - (Rr - 7.0f)) / 7.0f;
					Paint(0.55f, 0.70f, 1.0f, 0.08f * k);
				}
			}

			// ---- 前景 over 背景 ----
			const float OutA = std::clamp(FgA + aBg[3] * (1.0f - FgA), 0.0f, 1.0f);
			uint8_t *p = Image.m_pData + ((size_t)y * W + x) * 4;
			if(OutA <= 0.0001f)
			{
				p[0] = 0;
				p[1] = 0;
				p[2] = 0;
				p[3] = 0;
				continue;
			}
			// 存成直通 alpha（引擎按 SRC_ALPHA 混合），颜色用预乘值还原
			for(int c = 0; c < 3; c++)
			{
				const float Premul = aFg[c] * FgA + aBg[c] * (1.0f - FgA);
				p[c] = (uint8_t)std::clamp((int)(Premul / OutA * 255.0f + 0.5f), 0, 255);
			}
			p[3] = (uint8_t)std::clamp((int)(OutA * 255.0f + 0.5f), 0, 255);
		}
	}

	*pOutHalf = Half;
	return pGfx->LoadTextureRawMove(Image, 0);
}

static IGraphics::CTextureHandle PieGetTexture(IGraphics *pGfx, int QRadius, float InnerRatio, int Highlight, int *pOutHalf)
{
	const int InnerPermille = (int)(InnerRatio * 1000.0f + 0.5f);
	SPieBake *pSlot = nullptr;
	SPieBake *pOldest = nullptr;
	for(SPieBake &Bake : s_aPieBakes)
	{
		if(Bake.m_Tex.IsValid() && Bake.m_pOwner == pGfx && Bake.m_QRadius == QRadius &&
			Bake.m_InnerPermille == InnerPermille && Bake.m_Highlight == Highlight)
		{
			Bake.m_Stamp = ++s_PieBakeStamp;
			*pOutHalf = Bake.m_Half;
			return Bake.m_Tex;
		}
		if(!Bake.m_Tex.IsValid())
		{
			if(pSlot == nullptr)
				pSlot = &Bake;
		}
		else if(pOldest == nullptr || Bake.m_Stamp < pOldest->m_Stamp)
			pOldest = &Bake;
	}
	if(pSlot == nullptr)
		pSlot = pOldest;
	if(pSlot == nullptr)
		return IGraphics::CTextureHandle();
	if(pSlot->m_Tex.IsValid())
		pGfx->UnloadTexture(&pSlot->m_Tex);

	int Half = 0;
	const IGraphics::CTextureHandle Tex = PieMakeTexture(pGfx, QRadius, InnerRatio, Highlight, &Half);
	pSlot->m_pOwner = pGfx;
	pSlot->m_Tex = Tex;
	pSlot->m_QRadius = QRadius;
	pSlot->m_InnerPermille = InnerPermille;
	pSlot->m_Highlight = Highlight;
	pSlot->m_Half = Half;
	pSlot->m_Stamp = ++s_PieBakeStamp;
	*pOutHalf = Half;
	return Tex;
}

// 画一个饼。设置页的预览和游戏里的饼共用这一段，保证所见即所得。
void CQuickPie::RenderPie(IGraphics *pGfx, ITextRender *pText, vec2 Center, float Radius, float Alpha, int HighlightedSlot)
{
	if(pGfx == nullptr || pText == nullptr || Radius <= 4.0f)
		return;

	const int QRadius = std::max(8, (int)lroundf(Radius));
	const float InnerRatio = std::clamp((float)g_Config.m_ClQuickPieInner / 100.0f, 0.20f, 0.60f);
	const float InnerRadius = Radius * InnerRatio;
	const int Highlight = (HighlightedSlot >= 0 && HighlightedSlot < NUM_SLOTS) ? HighlightedSlot : -1;
	int Half = 0;
	const IGraphics::CTextureHandle Tex = PieGetTexture(pGfx, QRadius, InnerRatio, Highlight, &Half);
	if(Tex.IsValid())
	{
		pGfx->BlendNormal();
		pGfx->WrapClamp();
		pGfx->TextureSet(Tex);
		pGfx->QuadsBegin();
		pGfx->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		const IGraphics::CQuadItem Quad(Center.x - (float)Half, Center.y - (float)Half, (float)(Half * 2), (float)(Half * 2));
		pGfx->QuadsDrawTL(&Quad, 1);
		pGfx->QuadsEnd();
		pGfx->TextureClear();
		pGfx->WrapNormal();
	}

	// 槽位文字
	const float FontSize = std::clamp(Radius * 0.125f, 10.0f, 20.0f);
	for(int i = 0; i < NUM_OUTER; i++)
	{
		const char *pId = ConfiguredId(i);
		const char *pLabel = LabelOfId(pId);
		if(pLabel[0] == '\0')
			continue;
		const float A = (2.0f * pi / (float)NUM_OUTER) * (float)i;
		const vec2 Pos = Center + direction(A) * ((InnerRadius + Radius) * 0.5f);
		const float Width = pText->TextWidth(FontSize, pLabel);
		// 一点点投影，浅色底上也读得清
		pText->TextColor(ColorRGBA(0.0f, 0.0f, 0.0f, 0.55f * Alpha));
		pText->Text(Pos.x - Width * 0.5f + 1.0f, Pos.y - FontSize * 0.5f + 1.0f, FontSize, pLabel, -1.0f);
		pText->TextColor(QuickPieToggleIsOn(pId) ? ColorRGBA(0.50f, 1.0f, 0.72f, 0.97f * Alpha) : ColorRGBA(0.96f, 0.97f, 1.0f, 0.97f * Alpha));
		pText->Text(Pos.x - Width * 0.5f, Pos.y - FontSize * 0.5f, FontSize, pLabel, -1.0f);
	}
	{
		const char *pCenterLabel = LabelOfId(ConfiguredId(SLOT_CENTER));
		if(pCenterLabel[0] != '\0')
		{
			const float Width = pText->TextWidth(FontSize, pCenterLabel);
			pText->TextColor(ColorRGBA(0.0f, 0.0f, 0.0f, 0.55f * Alpha));
			pText->Text(Center.x - Width * 0.5f + 1.0f, Center.y - FontSize * 0.5f + 1.0f, FontSize, pCenterLabel, -1.0f);
			pText->TextColor(QuickPieToggleIsOn(ConfiguredId(SLOT_CENTER)) ? ColorRGBA(0.50f, 1.0f, 0.72f, 0.97f * Alpha) : ColorRGBA(0.96f, 0.97f, 1.0f, 0.97f * Alpha));
			pText->Text(Center.x - Width * 0.5f, Center.y - FontSize * 0.5f, FontSize, pCenterLabel, -1.0f);
		}
	}
	pText->TextColor(pText->DefaultTextColor());
}
// 设置页改槽位时写回配置：外环 6 个要重新拼成一整条分号串
void CQuickPie::SetConfiguredId(int Slot, const char *pId)
{
	if(Slot >= 0 && Slot < NUM_OUTER)
	{
		char aSlots[NUM_OUTER * 32];
		SplitQuickPieItems(aSlots, g_Config.m_ClQuickPieItems);
		str_copy(&aSlots[Slot * 32], pId == nullptr ? "" : pId, 32);

		char aBuf[256] = "";
		for(int i = 0; i < NUM_OUTER; i++)
		{
			if(i > 0)
				str_append(aBuf, ";", sizeof(aBuf));
			str_append(aBuf, &aSlots[i * 32], sizeof(aBuf));
		}
		str_copy(g_Config.m_ClQuickPieItems, aBuf, sizeof(g_Config.m_ClQuickPieItems));
	}
	else if(Slot == SLOT_CENTER)
	{
		if(!CenterSlotEnabled())
			return;
		str_copy(g_Config.m_ClQuickPieCenter, pId == nullptr ? "" : pId, sizeof(g_Config.m_ClQuickPieCenter));
	}
}
