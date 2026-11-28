/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "spectator.h"

#include "camera.h"

#include <engine/graphics.h>
#include <engine/input.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <SDL.h>

#include <generated/protocol.h>

#include <game/client/animstate.h>
#include <game/client/components/binds.h>
#include <game/client/gameclient.h>
#include <game/client/lineinput.h>
#include <game/localization.h>

#include <algorithm>
#include <cstdio>

#include <limits>

namespace {

constexpr int SPEC_SEARCH_BUF_SIZE = 64;
constexpr int SPEC_SEARCH_MAX_ROWS = 10;

char s_aSpecSearchText[SPEC_SEARCH_BUF_SIZE] = "";
CLineInput s_SpecSearchInput(s_aSpecSearchText, sizeof(s_aSpecSearchText));
bool s_SpecSearchOpen = false;
bool s_SpecSearchDismissed = false; // 本次自由视角里被收起过，就不再自动弹出
bool s_SpecSearchFocused = false; // 搜索框是否正在接收文字（只有它获得焦点时才吞键盘）
bool s_SpecSearchCursor = false; // 右键唤出的鼠标模式
bool s_SpecSearchCollapsed = false; // 收成小长条
bool s_SpecSearchDragging = false; // 正在拖动面板
vec2 s_SpecSearchDragOffset = vec2(0.0f, 0.0f);
vec2 s_SpecSearchDragStart = vec2(0.0f, 0.0f); // 按下时的鼠标位置
bool s_SpecSearchDragMoved = false;            // 拖动超过阈值才算「真的在拖」
vec2 s_SpecSearchPos = vec2(-1.0f, -1.0f); // 面板左上角（HUD 单位）
IInput *s_pSpecSearchEngineInput = nullptr; // 鼠标模式用到的引擎输入接口（由成员函数里赋值）
int s_SpecSearchSelected = 0;
int s_SpecSearchScroll = 0;
int s_aSpecSearchMatches[MAX_CLIENTS] = {};
int s_SpecSearchNumMatches = 0;

// 动画状态：淡入 / 右滑进入 / 每行悬停进度 / 搜索框焦点进度
float s_SpecSearchAnimOpen = 0.0f;
float s_SpecSearchAnimFocus = 0.0f;
float s_SpecSearchAnimCollapsed = 0.0f; // 0=展开 1=收成长条（收起过程也做插值）
float s_aSpecSearchRowAnim[SPEC_SEARCH_MAX_ROWS] = {};
float s_SpecSearchAnimDt = 0.016f;
double s_SpecSearchAnimLastTime = 0.0;

/** 面板与各控件的矩形（渲染和点击判定共用同一套计算）。 */
struct SSpecSearchLayout
{
	float Width, Height;
	vec2 Mouse;
	float PanelX, PanelY, PanelW, PanelH;
	float Pad, Gap, HeaderH;
	float HeaderY;
	float BoxX, BoxY, BoxW, BoxH;
	float CollapseX, CollapseY, CollapseW, CollapseH;
	float RowsTop;
	float RowH;
	float RowGap;
	float FooterY;
	int Rows;
};

/** 临时调试：把搜索框收到的事件写到文件，定位「打字没反应」。 */
void SpecSearchLog(const char *pMsg)
{
	FILE *pFile = fopen("D:/a/specsearch_dbg.txt", "a");
	if(pFile == nullptr)
		return;
	fprintf(pFile, "%s\n", pMsg);
	fclose(pFile);
}

/** 切换搜索框焦点：拿到焦点时同时打开引擎文本输入（否则只来按键、不来字符）。 */
void SpecSearchSetFocus(bool Focus)
{
	if(Focus == s_SpecSearchFocused)
	{
		// 焦点标记还在、但输入框已经被引擎停掉了（某帧没画到它就会被 RenderCandidates 关掉）：
		// 这时再点一次搜索框必须能把输入重新拉起来，否则会出现「点第一次打不了字」
		if(!Focus || s_SpecSearchInput.IsActive())
			return;
		s_SpecSearchInput.Activate(EInputPriority::CONSOLE);
		if(s_pSpecSearchEngineInput != nullptr)
			s_pSpecSearchEngineInput->StartTextInput();
		SpecSearchLog("focus re-arm");
		return;
	}
	s_SpecSearchFocused = Focus;
	SpecSearchLog(Focus ? "focus ON" : "focus OFF");
	if(Focus)
	{
		s_SpecSearchInput.Activate(EInputPriority::CONSOLE);
		// LineInput 的激活可能被更高优先级占用，这里直接再开一次引擎文本输入兜底
		if(s_pSpecSearchEngineInput != nullptr)
			s_pSpecSearchEngineInput->StartTextInput();
	}
	else
	{
		if(s_SpecSearchInput.IsActive())
			s_SpecSearchInput.Deactivate();
		if(s_pSpecSearchEngineInput != nullptr)
			s_pSpecSearchEngineInput->StopTextInput();
	}
	{
		char aDbg[128];
		str_format(aDbg, sizeof(aDbg), "  [focus=%d active=%d]", (int)Focus, (int)s_SpecSearchInput.IsActive());
		SpecSearchLog(aDbg);
	}
}

/** 打开搜索面板：清空搜索词、从第一个人开始选。 */
void SpecSearchReset()
{
	s_SpecSearchInput.Set("");
	s_SpecSearchInput.SetCursorOffset(0);
	s_SpecSearchSelected = 0;
	s_SpecSearchScroll = 0;
	s_SpecSearchDismissed = false;
	s_SpecSearchCollapsed = false;
	s_SpecSearchDragging = false;
	SpecSearchSetFocus(false);
	s_SpecSearchOpen = true;
}

/** 收起搜索面板（不记为「已手动关闭」，下次进自由视角还会自动弹出）。 */
void SpecSearchClose()
{
	SpecSearchSetFocus(false);
	if(s_SpecSearchCursor)
	{
		s_SpecSearchCursor = false;
		if(s_pSpecSearchEngineInput != nullptr)
			s_pSpecSearchEngineInput->MouseModeRelative();
	}
	s_SpecSearchDragging = false;
	s_SpecSearchOpen = false;
	s_SpecSearchSelected = 0;
	s_SpecSearchScroll = 0;
}

/** 手动收起：本次自由视角内不再自动弹出。 */
void SpecSearchDismiss()
{
	SpecSearchClose();
	s_SpecSearchDismissed = true;
}

/** 按当前搜索词收集匹配的玩家（按客户端编号顺序）。 */
void SpecSearchCollect(CGameClient *pClient)
{
	s_SpecSearchNumMatches = 0;
	const char *pQuery = s_SpecSearchInput.GetString();
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CGameClient::CClientData &Client = pClient->m_aClients[i];
		if(!Client.m_Active || Client.m_Team == TEAM_SPECTATORS)
			continue;
		if(pQuery[0] != '\0' && str_utf8_find_nocase(Client.m_aName, pQuery) == nullptr)
			continue;
		s_aSpecSearchMatches[s_SpecSearchNumMatches++] = i;
	}
	const int MaxScroll = std::max(0, s_SpecSearchNumMatches - SPEC_SEARCH_MAX_ROWS);
	if(s_SpecSearchScroll > MaxScroll)
		s_SpecSearchScroll = MaxScroll;
}

void SpecSearchLayout(IGraphics *pGfx, IInput *pInput, SSpecSearchLayout *pOut)
{
	pOut->Width = 400 * 3.0f * pGfx->ScreenAspect();
	pOut->Height = 400 * 3.0f;

	const vec2 Native = pInput->NativeMousePos();
	const vec2 Win = vec2((float)pGfx->WindowWidth(), (float)pGfx->WindowHeight());
	pOut->Mouse = vec2(Native.x / Win.x * pOut->Width, Native.y / Win.y * pOut->Height);

	const float Pad = 14.0f;
	const float Gap = 8.0f;
	const float HeaderH = 20.0f;
	const float BoxH = 34.0f;
	const float RowH = 28.0f;
	const float RowGap = 4.0f;
	const float FooterH = 20.0f;
	pOut->Pad = Pad;
	pOut->Gap = Gap;
	pOut->HeaderH = HeaderH;
	pOut->RowH = RowH;
	pOut->RowGap = RowGap;
	pOut->Rows = std::min(s_SpecSearchNumMatches, SPEC_SEARCH_MAX_ROWS);

	float PanelW = 380.0f;
	const float PanelWExpanded = PanelW;
	// 没匹配也要按一行的高度留白，否则「没有匹配的玩家」会压到底部提示上
	const float RowsReserve = pOut->Rows > 0 ? (float)pOut->Rows : 1.0f;
	float PanelH = Pad + HeaderH + Gap + BoxH + Gap + RowsReserve * (RowH + RowGap) + FooterH + Pad;
	const float PanelHExpanded = PanelH;

// 收成小长条：宽高都朝长条尺寸插值，所以收起时是「缩」起来的动画，不是一下子消失
	const float AC = std::clamp(s_SpecSearchAnimCollapsed, 0.0f, 1.0f);
	const float CollapsedW = 168.0f;
	const float CollapsedH = 30.0f;
	PanelW = PanelWExpanded + (CollapsedW - PanelWExpanded) * AC;
	PanelH = PanelHExpanded + (CollapsedH - PanelHExpanded) * AC;

	if(s_SpecSearchPos.x < 0.0f)
		s_SpecSearchPos = vec2(pOut->Width - PanelW - 24.0f, 120.0f);
	// 别让面板跑出屏幕
	s_SpecSearchPos.x = std::clamp(s_SpecSearchPos.x, 4.0f, pOut->Width - PanelW - 4.0f);
	s_SpecSearchPos.y = std::clamp(s_SpecSearchPos.y, 4.0f, pOut->Height - PanelH - 4.0f);

	pOut->PanelX = s_SpecSearchPos.x;
	pOut->PanelY = s_SpecSearchPos.y;
	pOut->PanelW = PanelW;
	pOut->PanelH = PanelH;

	pOut->HeaderY = pOut->PanelY + Pad;

	pOut->BoxX = pOut->PanelX + Pad;
	pOut->BoxY = pOut->HeaderY + HeaderH + Gap;
	pOut->BoxW = PanelW - Pad * 2.0f;
	pOut->BoxH = BoxH;

	pOut->CollapseX = pOut->PanelX + PanelW - Pad - 18.0f;
	pOut->CollapseY = pOut->HeaderY + 1.0f;
	pOut->CollapseW = 18.0f;
	pOut->CollapseH = 18.0f;

	pOut->RowsTop = pOut->BoxY + BoxH + Gap;
	pOut->FooterY = pOut->PanelY + PanelH - FooterH - 2.0f;
}

/** spectate_search：切换「搜索玩家」面板。 */
void ConSpectateSearch(IConsole::IResult *pResult, void *pUserData)
{
	(void)pResult;
	(void)pUserData;
	if(s_SpecSearchOpen)
		SpecSearchClose();
	else
		SpecSearchReset();
}

} // namespace

bool CSpectator::CanChangeSpectatorId()
{
	// don't change SpectatorId when not spectating
	if(!GameClient()->m_Snap.m_SpecInfo.m_Active)
		return false;

	// stop follow mode from changing SpectatorId
	if(Client()->State() == IClient::STATE_DEMOPLAYBACK && GameClient()->m_DemoSpecId == SPEC_FOLLOW)
		return false;

	return true;
}

void CSpectator::SpectateNext(bool Reverse)
{
	int CurIndex = -1;
	const CNetObj_PlayerInfo **paPlayerInfos = GameClient()->m_Snap.m_apInfoByDDTeamName;

	// m_SpectatorId may be uninitialized if m_Active is false
	if(GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(paPlayerInfos[i] && paPlayerInfos[i]->m_ClientId == GameClient()->m_Snap.m_SpecInfo.m_SpectatorId)
			{
				CurIndex = i;
				break;
			}
		}
	}

	int Start;
	if(CurIndex != -1)
	{
		if(Reverse)
			Start = CurIndex - 1;
		else
			Start = CurIndex + 1;
	}
	else
	{
		if(Reverse)
			Start = -1;
		else
			Start = 0;
	}

	int Increment = Reverse ? -1 : 1;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		int PlayerIndex = (Start + i * Increment) % MAX_CLIENTS;
		// % in C++ takes the sign of the dividend, not divisor
		if(PlayerIndex < 0)
			PlayerIndex += MAX_CLIENTS;

		const CNetObj_PlayerInfo *pPlayerInfo = paPlayerInfos[PlayerIndex];
		if(pPlayerInfo && pPlayerInfo->m_Team != TEAM_SPECTATORS)
		{
			Spectate(pPlayerInfo->m_ClientId);
			break;
		}
	}
}

void CSpectator::ConKeySpectator(IConsole::IResult *pResult, void *pUserData)
{
	CSpectator *pSelf = (CSpectator *)pUserData;

	if(pSelf->GameClient()->m_Scoreboard.IsActive())
		return;

	if(pSelf->GameClient()->m_Snap.m_SpecInfo.m_Active || pSelf->Client()->State() == IClient::STATE_DEMOPLAYBACK)
		pSelf->m_Active = pResult->GetInteger(0) != 0;
	else
		pSelf->m_Active = false;
}

void CSpectator::ConSpectate(IConsole::IResult *pResult, void *pUserData)
{
	CSpectator *pSelf = (CSpectator *)pUserData;
	if(!pSelf->CanChangeSpectatorId())
		return;

	pSelf->Spectate(pResult->GetInteger(0));
}

void CSpectator::ConSpectateNext(IConsole::IResult *pResult, void *pUserData)
{
	CSpectator *pSelf = (CSpectator *)pUserData;
	if(!pSelf->CanChangeSpectatorId())
		return;

	pSelf->SpectateNext(false);
}

void CSpectator::ConSpectatePrevious(IConsole::IResult *pResult, void *pUserData)
{
	CSpectator *pSelf = (CSpectator *)pUserData;
	if(!pSelf->CanChangeSpectatorId())
		return;

	pSelf->SpectateNext(true);
}

void CSpectator::ConSpectateClosest(IConsole::IResult *pResult, void *pUserData)
{
	CSpectator *pSelf = (CSpectator *)pUserData;
	pSelf->SpectateClosest();
}

void CSpectator::ConMultiView(IConsole::IResult *pResult, void *pUserData)
{
	CSpectator *pSelf = (CSpectator *)pUserData;
	int Input = pResult->GetInteger(0);

	if(Input == -1)
		std::fill(std::begin(pSelf->GameClient()->m_aMultiViewId), std::end(pSelf->GameClient()->m_aMultiViewId), false); // remove everyone from multiview
	else if(Input < MAX_CLIENTS && Input >= 0)
		pSelf->GameClient()->m_aMultiViewId[Input] = !pSelf->GameClient()->m_aMultiViewId[Input]; // activate or deactivate one player from multiview
}

CSpectator::CSpectator()
{
	m_SelectorMouse = vec2(0.0f, 0.0f);
	CSpectator::OnReset();
}

void CSpectator::OnConsoleInit()
{
	Console()->Register("+spectate", "", CFGFLAG_CLIENT, ConKeySpectator, this, "Open spectator mode selector");
	Console()->Register("spectate", "i[spectator-id]", CFGFLAG_CLIENT, ConSpectate, this, "Switch spectator mode");
	Console()->Register("spectate_next", "", CFGFLAG_CLIENT, ConSpectateNext, this, "Spectate the next player");
	Console()->Register("spectate_previous", "", CFGFLAG_CLIENT, ConSpectatePrevious, this, "Spectate the previous player");
	Console()->Register("spectate_closest", "", CFGFLAG_CLIENT, ConSpectateClosest, this, "Spectate the closest player");
	Console()->Register("spectate_search", "", CFGFLAG_CLIENT, ConSpectateSearch, this, "Search a player by name and spectate them (free-view)");
	Console()->Register("spectate_multiview", "i[id]", CFGFLAG_CLIENT, ConMultiView, this, "Add/remove Client-IDs to spectate them exclusively (-1 to reset)");
}

bool CSpectator::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(!m_Active)
		return false;

	Ui()->ConvertMouseMove(&x, &y, CursorType);
	m_SelectorMouse += vec2(x, y);
	return true;
}

bool CSpectator::OnInput(const IInput::CEvent &Event)
{
	// 观战状态（自由视角或跟随某个玩家）下都能唤出面板：跟随玩家时面板不该被收掉
	const bool InFreeView = Client()->State() != IClient::STATE_DEMOPLAYBACK &&
		GameClient()->m_Snap.m_SpecInfo.m_Active;
	const bool UiBlocking = GameClient()->m_GameConsole.IsActive() || GameClient()->m_Menus.IsActive();

	if(InFreeView && !UiBlocking && (Event.m_Flags & IInput::FLAG_PRESS))
	{
		// 右键：弹出/收起整个搜索面板（连鼠标一起）
		if(Event.m_Key == KEY_MOUSE_2)
		{
			if(s_SpecSearchCursor)
			{
				// 收回鼠标：面板一起隐藏，人物不跟随、也不退出自由视角
				SpecSearchSetFocus(false);
				s_SpecSearchCursor = false;
				s_SpecSearchDragging = false;
				if(s_pSpecSearchEngineInput != nullptr)
					s_pSpecSearchEngineInput->MouseModeRelative();
				SpecSearchClose();
			}
			else
			{
				if(!s_SpecSearchOpen)
					SpecSearchReset();
				s_SpecSearchCursor = true;
				s_pSpecSearchEngineInput = Input();
				Input()->MouseModeAbsolute();
				SDL_ShowCursor(SDL_DISABLE); // 只画游戏内光标，不要系统箭头
				SpecSearchSetFocus(true);
			}
			return true;
		}

		// 鼠标模式下按 Esc：收回鼠标 + 隐藏面板
		if(Event.m_Key == KEY_ESCAPE && s_SpecSearchCursor)
		{
			SpecSearchSetFocus(false);
			s_SpecSearchCursor = false;
			s_SpecSearchDragging = false;
			if(s_pSpecSearchEngineInput != nullptr)
				s_pSpecSearchEngineInput->MouseModeRelative();
			SpecSearchClose();
			return true;
		}
	}

	if(s_SpecSearchOpen)
	{
		// 离开自由视角，或打开了控制台/菜单：面板收起，按键交还
		if(!InFreeView || UiBlocking)
		{
			SpecSearchClose();
			return false;
		}

		SpecSearchCollect(GameClient());

		// 鼠标模式：点击、拖动
		if(s_SpecSearchCursor)
		{
			// 滚轮翻列表（不滚镜头缩放）
			if((Event.m_Flags & IInput::FLAG_PRESS) && (Event.m_Key == KEY_MOUSE_WHEEL_UP || Event.m_Key == KEY_MOUSE_WHEEL_DOWN))
			{
				const int MaxScroll = std::max(0, s_SpecSearchNumMatches - SPEC_SEARCH_MAX_ROWS);
				s_SpecSearchScroll += (Event.m_Key == KEY_MOUSE_WHEEL_DOWN) ? 1 : -1;
				s_SpecSearchScroll = std::clamp(s_SpecSearchScroll, 0, MaxScroll);
				return true;
			}

			SSpecSearchLayout Layout;
			SpecSearchLayout(Graphics(), Input(), &Layout);
			// 面板是从右边滑进来的：绘制时会加上滑入偏移，点击判定也要加同样的偏移，
			// 否则刚弹出的那一下（还在滑）点搜索框会点空
			const float DX = (1.0f - std::clamp(s_SpecSearchAnimOpen, 0.0f, 1.0f)) * 22.0f;
			Layout.PanelX += DX;
			Layout.BoxX += DX;
			Layout.CollapseX += DX;
			const vec2 M = Layout.Mouse;
			auto InRect = [](const vec2 &P, float X, float Y, float W, float H) {
				return P.x >= X && P.x <= X + W && P.y >= Y && P.y <= Y + H;
			};

			if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_MOUSE_1)
			{
				// 长条状态：按下先当成拖动，松手时没移动才算「点一下展开」
				if(s_SpecSearchCollapsed)
				{
					if(InRect(M, Layout.PanelX, Layout.PanelY, Layout.PanelW, Layout.PanelH))
					{
						s_SpecSearchDragging = true;
						s_SpecSearchDragMoved = false;
						s_SpecSearchDragStart = M;
						s_SpecSearchDragOffset = vec2(M.x - Layout.PanelX, M.y - Layout.PanelY);
					}
					return true;
				}

				// 右上角「—」：收成长条
				if(InRect(M, Layout.CollapseX, Layout.CollapseY, Layout.CollapseW, Layout.CollapseH))
				{
					SpecSearchSetFocus(false);
					s_SpecSearchCollapsed = true;
					return true;
				}

				// 搜索框：点击后获得焦点，开始接收文字
				if(InRect(M, Layout.BoxX, Layout.BoxY, Layout.BoxW, Layout.BoxH))
				{
					SpecSearchSetFocus(true);
					return true;
				}

				// 点某一行：直接跟随他
				for(int k = 0; k < Layout.Rows; k++)
				{
					const int Idx = s_SpecSearchScroll + k;
					if(Idx >= s_SpecSearchNumMatches)
						break;
					const float RowY = Layout.RowsTop + k * (Layout.RowH + Layout.RowGap);
					if(InRect(M, Layout.PanelX + 12.0f, RowY, Layout.PanelW - 24.0f, Layout.RowH))
					{
						SpecSearchSetFocus(false);
						if(CanChangeSpectatorId())
							Spectate(s_aSpecSearchMatches[Idx]);
						// 面板保持打开：接着点下一个，右键/Esc 再收
						return true;
					}
				}

				// 面板其它地方：拖起来（鼠标模式下焦点一直留在搜索框，点空白不用退出输入）
				if(InRect(M, Layout.PanelX, Layout.PanelY, Layout.PanelW, Layout.PanelH))
				{
					s_SpecSearchDragging = true;
					s_SpecSearchDragMoved = true; // 展开状态点空白就是拖，不需要阈值
					s_SpecSearchDragStart = M;
					s_SpecSearchDragOffset = vec2(M.x - Layout.PanelX, M.y - Layout.PanelY);
					return true;
				}
			}

			if((Event.m_Flags & IInput::FLAG_RELEASE) && Event.m_Key == KEY_MOUSE_1)
			{
				if(s_SpecSearchDragging)
				{
					s_SpecSearchDragging = false;
					// 长条上只是点了一下，没有拖动 → 展开面板
					if(s_SpecSearchCollapsed && !s_SpecSearchDragMoved)
						s_SpecSearchCollapsed = false;
				}
				s_SpecSearchDragMoved = false;
			}
		}

		// 只有搜索框拿到焦点时才吞键盘
		if(s_SpecSearchFocused)
		{
			{
				char aDbg[128];
				str_format(aDbg, sizeof(aDbg), "ev flags=%d key=%d text=%s active=%d", Event.m_Flags, Event.m_Key, Event.m_aText, (int)s_SpecSearchInput.IsActive());
				SpecSearchLog(aDbg);
			}

			if(Event.m_Flags & IInput::FLAG_PRESS)
			{
				if(Event.m_Key == KEY_ESCAPE)
				{
					SpecSearchDismiss();
					return true;
				}
				else if(Event.m_Key == KEY_RETURN || Event.m_Key == KEY_KP_ENTER)
				{
					if(s_SpecSearchNumMatches > 0)
					{
						const int Sel = std::clamp(s_SpecSearchSelected, 0, s_SpecSearchNumMatches - 1);
						SpecSearchSetFocus(false);
						if(CanChangeSpectatorId())
							Spectate(s_aSpecSearchMatches[Sel]);

					}
					return true;
				}
				else if(Event.m_Key == KEY_UP || Event.m_Key == KEY_DOWN)
				{
					if(s_SpecSearchNumMatches > 0)
					{
						const int Dir = Event.m_Key == KEY_UP ? -1 : 1;
						s_SpecSearchSelected = (s_SpecSearchSelected + Dir + s_SpecSearchNumMatches) % s_SpecSearchNumMatches;
						if(s_SpecSearchSelected < s_SpecSearchScroll)
							s_SpecSearchScroll = s_SpecSearchSelected;
						else if(s_SpecSearchSelected >= s_SpecSearchScroll + SPEC_SEARCH_MAX_ROWS)
							s_SpecSearchScroll = s_SpecSearchSelected - SPEC_SEARCH_MAX_ROWS + 1;
					}
					return true;
				}
			}

			if(s_SpecSearchInput.ProcessInput(Event))
			{
				s_SpecSearchSelected = 0;
				s_SpecSearchScroll = 0;
				SpecSearchCollect(GameClient());
			}
			{
				char aDbg[128];
				str_format(aDbg, sizeof(aDbg), "  -> str='%s'", s_SpecSearchInput.GetString());
				SpecSearchLog(aDbg);
			}
			return true;
		}

		// 没聚焦：按键全部照常走游戏 bind，退出观战的键不再冲突
		return false;
	}
	if(IsActive() && Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_ESCAPE)
	{
		OnRelease();
		return true;
	}

	if(g_Config.m_ClSpectatorMouseclicks)
	{
		if(GameClient()->m_Snap.m_SpecInfo.m_Active && !IsActive() && !GameClient()->m_MultiViewActivated &&
			!Ui()->IsPopupOpen() && !GameClient()->m_GameConsole.IsActive() && !GameClient()->m_Menus.IsActive())
		{
			if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_MOUSE_1)
			{
				if(GameClient()->m_Snap.m_SpecInfo.m_SpectatorId != SPEC_FREEVIEW)
					Spectate(SPEC_FREEVIEW);
				else
					SpectateClosest();
				return true;
			}
		}
	}

	if(GameClient()->m_Camera.SpectatingPlayer() && GameClient()->m_Camera.CanUseAutoSpecCamera())
	{
		if(Event.m_Flags & IInput::FLAG_PRESS && Event.m_Key == KEY_MOUSE_2)
		{
			GameClient()->m_Camera.ResetAutoSpecCamera();
			return true;
		}
	}

	return false;
}

void CSpectator::OnRelease()
{
	OnReset();
}

void CSpectator::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	if(!GameClient()->m_MultiViewActivated && m_MultiViewActivateDelay != 0.0f)
	{
		if(m_MultiViewActivateDelay <= Client()->LocalTime())
		{
			m_MultiViewActivateDelay = 0.0f;
			GameClient()->m_MultiViewActivated = true;
		}
	}

	// 自由视角「搜索玩家」小窗：进自由视角自动弹出，右键唤出鼠标后可点/拖
	{
		const bool InFreeView = Client()->State() != IClient::STATE_DEMOPLAYBACK &&
			GameClient()->m_Snap.m_SpecInfo.m_Active;

		// 面板默认不显示：按右键才弹出（这里只负责在离开自由视角时收干净）
		if(!InFreeView && s_SpecSearchOpen)
			SpecSearchClose();

		// 动画：淡入 + 从右滑入；关闭时淡出再收起
		{
			const double Now = Client()->LocalTime();
			const double DtRaw = s_SpecSearchAnimLastTime > 0.0 ? Now - s_SpecSearchAnimLastTime : 0.016;
			s_SpecSearchAnimLastTime = Now;
			s_SpecSearchAnimDt = (float)std::clamp(DtRaw, 0.0, 0.1);
			const float Target = s_SpecSearchOpen ? 1.0f : 0.0f;
			s_SpecSearchAnimOpen += (Target - s_SpecSearchAnimOpen) * std::min(1.0f, s_SpecSearchAnimDt * 9.0f);
			if(s_SpecSearchOpen && s_SpecSearchAnimOpen > 0.995f)
				s_SpecSearchAnimOpen = 1.0f;
			s_SpecSearchAnimFocus += ((s_SpecSearchFocused ? 1.0f : 0.0f) - s_SpecSearchAnimFocus) * std::min(1.0f, s_SpecSearchAnimDt * 14.0f);
			const float CollapseTarget = s_SpecSearchCollapsed ? 1.0f : 0.0f;
			s_SpecSearchAnimCollapsed += (CollapseTarget - s_SpecSearchAnimCollapsed) * std::min(1.0f, s_SpecSearchAnimDt * 9.0f);
			if(!s_SpecSearchCollapsed && s_SpecSearchAnimCollapsed < 0.01f)
				s_SpecSearchAnimCollapsed = 0.0f;
			if(s_SpecSearchCollapsed && s_SpecSearchAnimCollapsed > 0.99f)
				s_SpecSearchAnimCollapsed = 1.0f;
		}

		// 搜索框有焦点却没被引擎认作激活时（上一帧没画到它），这里补一次激活，
		// 保证面板一出来就能直接打字，不用再点第二下
		if(s_SpecSearchOpen && s_SpecSearchFocused && !s_SpecSearchInput.IsActive())
			s_SpecSearchInput.Activate(EInputPriority::CONSOLE);

		if(s_SpecSearchAnimOpen > 0.01f)
		{
			s_pSpecSearchEngineInput = Input();
			if(s_SpecSearchOpen)
				SpecSearchCollect(GameClient());

			SSpecSearchLayout Layout;
			SpecSearchLayout(Graphics(), Input(), &Layout);

			// 拖动中：跟着鼠标走（长条要先拖过一点点才算拖，避免「点一下」被当成移动）
			if(s_SpecSearchDragging)
			{
				if(distance(Layout.Mouse, s_SpecSearchDragStart) > 3.0f)
					s_SpecSearchDragMoved = true;
				if(s_SpecSearchDragMoved)
				{
					s_SpecSearchPos = vec2(Layout.Mouse.x - s_SpecSearchDragOffset.x, Layout.Mouse.y - s_SpecSearchDragOffset.y);
					SpecSearchLayout(Graphics(), Input(), &Layout);
				}
			}

			Graphics()->MapScreenToSize(Layout.Width, Layout.Height);

			{
				const float A = s_SpecSearchAnimOpen;
				const float AC = s_SpecSearchAnimCollapsed; // 0 展开 / 1 长条
				// 正文要比外壳先走：外壳一收缩，先淡掉正文，不然文字会被挤在一起
				const float CA = std::clamp((1.0f - AC) * 2.4f - 0.35f, 0.0f, 1.0f) * A; // 展开态内容的不透明度
				const float DX = (1.0f - A) * 22.0f; // 从右边滑进来
				const float PX = Layout.PanelX + DX;
				const float PY = Layout.PanelY;
				const float PW = Layout.PanelW;
				const float PH = Layout.PanelH;
				const float Dt = s_SpecSearchAnimDt;
				const float Radius = 12.0f + (9.0f - 12.0f) * AC;
				const ColorRGBA Accent = ColorRGBA(0.38f, 0.86f, 0.96f, 1.0f);

				// 外壳：投影 + 描边 + 底板（宽高本身就在插值，所以收起是「缩」下去）
				Graphics()->DrawRect(PX - 9.0f, PY - 7.0f, PW + 18.0f, PH + 16.0f, ColorRGBA(0.0f, 0.0f, 0.0f, 0.30f * A), IGraphics::CORNER_ALL, Radius + 8.0f);
				Graphics()->DrawRect(PX - 1.0f, PY - 1.0f, PW + 2.0f, PH + 2.0f, ColorRGBA(0.50f, 0.82f, 1.0f, 0.16f * A), IGraphics::CORNER_ALL, Radius + 1.0f);
				Graphics()->DrawRect(PX, PY, PW, PH, ColorRGBA(0.045f, 0.060f, 0.100f, 0.97f * A), IGraphics::CORNER_ALL, Radius);

				// ---------- 收起后的长条 ----------
				if(AC > 0.02f)
				{
					Graphics()->DrawRect(PX, PY + 4.0f, 3.0f, PH - 8.0f, ColorRGBA(Accent.r, Accent.g, Accent.b, 0.80f * AC * A), IGraphics::CORNER_ALL, 2.0f);
					char aBar[64];
					str_format(aBar, sizeof(aBar), "搜索玩家  %d", s_SpecSearchNumMatches);
					TextRender()->TextColor(ColorRGBA(0.80f, 0.96f, 1.0f, 0.95f * AC * A));
					TextRender()->Text(PX + 12.0f, PY + 9.0f, 12.0f, aBar, -1.0f);
				}

				// ---------- 展开态内容 ----------
				// 外壳已经缩到装不下正文高度时直接不画，避免文字叠成一团
				if(CA > 0.02f && PH >= 92.0f)
				{
					Graphics()->DrawRect(PX + 14.0f, PY + 1.0f, std::max(0.0f, PW - 28.0f), 2.5f, ColorRGBA(Accent.r, Accent.g, Accent.b, 0.60f * CA), IGraphics::CORNER_ALL, 2.0f);

					// 标题
					TextRender()->TextColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.95f * CA));
					TextRender()->Text(PX + Layout.Pad, Layout.HeaderY + 2.0f, 14.0f, "搜索玩家", -1.0f);

					// 收起按钮：胶囊 + 三条渐短的横线（比一个「—」好看，也有悬停动画）
					const float CollX = Layout.CollapseX + DX;
					const bool CollHover = Layout.Mouse.x >= Layout.CollapseX && Layout.Mouse.x <= Layout.CollapseX + Layout.CollapseW &&
						Layout.Mouse.y >= Layout.CollapseY && Layout.Mouse.y <= Layout.CollapseY + Layout.CollapseH;
					const float CollBg = CollHover ? 0.18f : 0.08f;
					Graphics()->DrawRect(CollX, Layout.CollapseY, Layout.CollapseW, Layout.CollapseH, ColorRGBA(1.0f, 1.0f, 1.0f, CollBg * CA), IGraphics::CORNER_ALL, 9.0f);
					if(CollHover)
						Graphics()->DrawRect(CollX, Layout.CollapseY, Layout.CollapseW, Layout.CollapseH, ColorRGBA(Accent.r, Accent.g, Accent.b, 0.16f * CA), IGraphics::CORNER_ALL, 9.0f);
					const ColorRGBA BarColor = CollHover ? ColorRGBA(Accent.r, Accent.g, Accent.b, 0.95f * CA) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.60f * CA);
					Graphics()->DrawRect(CollX + 5.0f, Layout.CollapseY + 5.0f, 12.0f, 2.0f, BarColor, IGraphics::CORNER_ALL, 1.0f);
					Graphics()->DrawRect(CollX + 5.0f, Layout.CollapseY + 9.0f, 8.0f, 2.0f, BarColor, IGraphics::CORNER_ALL, 1.0f);
					Graphics()->DrawRect(CollX + 5.0f, Layout.CollapseY + 13.0f, 4.0f, 2.0f, BarColor, IGraphics::CORNER_ALL, 1.0f);

					// 搜索框：焦点时描一圈青色
					const float Focus = s_SpecSearchAnimFocus;
					const float BoxX = PX + Layout.Pad;
					Graphics()->DrawRect(BoxX - 1.0f, Layout.BoxY - 1.0f, Layout.BoxW + 2.0f, Layout.BoxH + 2.0f, ColorRGBA(Accent.r, Accent.g, Accent.b, 0.45f * Focus * CA), IGraphics::CORNER_ALL, 10.0f);
					Graphics()->DrawRect(BoxX, Layout.BoxY, Layout.BoxW, Layout.BoxH, ColorRGBA(1.0f, 1.0f, 1.0f, (0.07f + 0.09f * Focus) * CA), IGraphics::CORNER_ALL, 9.0f);

					// 搜索框文字：必须用 CLineInput 自己的 Render 来画。
					// 每帧 RenderCandidates() 会停掉「这一帧没被渲染过」的输入框，
					// 自己手动画文字就会导致输入框刚激活就被停用、打不进字。
					const char *pQuery = s_SpecSearchInput.GetString();
					CUIRect InputRect;
					InputRect.x = BoxX + 12.0f;
					InputRect.y = Layout.BoxY + 7.0f;
					InputRect.w = Layout.BoxW - 24.0f;
					InputRect.h = Layout.BoxH - 14.0f;
					if(pQuery[0] != '\0' || s_SpecSearchFocused)
					{
						TextRender()->TextColor(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f * CA));
						s_SpecSearchInput.Render(&InputRect, 14.0f, TEXTALIGN_ML, true, InputRect.w, 15.0f);
					}
					else
					{
						TextRender()->TextColor(ColorRGBA(0.80f, 0.88f, 0.98f, 0.42f * CA));
						TextRender()->Text(BoxX + 12.0f, Layout.BoxY + 11.0f, 14.0f, "输入名字开始搜索", -1.0f);
					}

					// 候选列表：悬停 / 选中都是平滑过渡
					const float RowW = PW - 24.0f;
					for(int k = 0; k < Layout.Rows; k++)
					{
						const int Idx = s_SpecSearchScroll + k;
						if(Idx >= s_SpecSearchNumMatches)
							break;
						const int ClientId = s_aSpecSearchMatches[Idx];
						const float RowY = Layout.RowsTop + k * (Layout.RowH + Layout.RowGap);
						const bool Sel = Idx == s_SpecSearchSelected;
						const bool Hover = Layout.Mouse.x >= Layout.PanelX + 8.0f && Layout.Mouse.x <= Layout.PanelX + Layout.PanelW - 8.0f &&
							Layout.Mouse.y >= RowY && Layout.Mouse.y <= RowY + Layout.RowH;

						float &RowAnim = s_aSpecSearchRowAnim[k];
						const float RowTarget = Sel ? 1.0f : (Hover ? 0.55f : 0.0f);
						RowAnim += (RowTarget - RowAnim) * std::min(1.0f, Dt * 14.0f);

						const float RowX = PX + 8.0f;
						Graphics()->DrawRect(RowX, RowY, RowW, Layout.RowH, ColorRGBA(1.0f, 1.0f, 1.0f, (0.04f + 0.10f * RowAnim) * CA), IGraphics::CORNER_ALL, 7.0f);
						if(Sel)
							Graphics()->DrawRect(RowX, RowY, RowW, Layout.RowH, ColorRGBA(Accent.r, Accent.g, Accent.b, (0.16f + 0.14f * RowAnim) * CA), IGraphics::CORNER_ALL, 7.0f);
						if(RowAnim > 0.02f)
							Graphics()->DrawRect(RowX + 2.0f, RowY + 6.0f, 3.0f, Layout.RowH - 12.0f, ColorRGBA(Accent.r, Accent.g, Accent.b, (Sel ? 0.95f : 0.45f * RowAnim) * CA), IGraphics::CORNER_ALL, 2.0f);

						TextRender()->TextColor(Sel ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f * CA) : ColorRGBA(0.88f, 0.92f, 0.96f, 0.95f * CA));
						char aName[64];
						str_copy(aName, GameClient()->m_aClients[ClientId].m_aName);
						TextRender()->Text(RowX + 13.0f, RowY + (Layout.RowH - 14.0f) / 2.0f + 1.0f, 14.0f, aName, -1.0f);

						char aId[16];
						str_format(aId, sizeof(aId), "#%d", ClientId);
						TextRender()->TextColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.40f * CA));
						TextRender()->Text(PX + PW - 36.0f, RowY + (Layout.RowH - 11.0f) / 2.0f + 1.0f, 11.0f, aId, -1.0f);
					}

					// 滚动条（超过一屏才出现）
					if(s_SpecSearchNumMatches > SPEC_SEARCH_MAX_ROWS)
					{
						const int MaxScroll = std::max(0, s_SpecSearchNumMatches - SPEC_SEARCH_MAX_ROWS);
						const float ListH = SPEC_SEARCH_MAX_ROWS * (Layout.RowH + Layout.RowGap) - Layout.RowGap;
						const float TrackX = PX + PW - 6.0f;
						Graphics()->DrawRect(TrackX, Layout.RowsTop, 3.0f, ListH, ColorRGBA(1.0f, 1.0f, 1.0f, 0.07f * CA), IGraphics::CORNER_ALL, 2.0f);
						const float ThumbH = std::max(20.0f, ListH * SPEC_SEARCH_MAX_ROWS / (float)s_SpecSearchNumMatches);
						const float ThumbT = MaxScroll > 0 ? (float)s_SpecSearchScroll / (float)MaxScroll : 0.0f;
						const float ThumbY = Layout.RowsTop + (ListH - ThumbH) * ThumbT;
						Graphics()->DrawRect(TrackX, ThumbY, 3.0f, ThumbH, ColorRGBA(Accent.r, Accent.g, Accent.b, 0.55f * CA), IGraphics::CORNER_ALL, 2.0f);
					}

					if(s_SpecSearchNumMatches == 0)
					{
						TextRender()->TextColor(ColorRGBA(1.0f, 1.0f, 1.0f, 0.45f * CA));
						TextRender()->Text(PX + Layout.Pad + 6.0f, Layout.RowsTop + 10.0f, 12.5f, "没有匹配的玩家", -1.0f);
					}

					// 底部：分隔线 + 提示（带人数 / 翻页说明）
					Graphics()->DrawRect(PX + Layout.Pad, Layout.FooterY - 8.0f, PW - Layout.Pad * 2.0f, 1.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.08f * CA), IGraphics::CORNER_ALL, 0.0f);
					char aFoot[96];
					if(s_SpecSearchNumMatches > SPEC_SEARCH_MAX_ROWS)
						str_format(aFoot, sizeof(aFoot), "共 %d 人 · 滚轮翻页 · 点名字跟随 · 右键收回鼠标", s_SpecSearchNumMatches);
					else if(s_SpecSearchCursor)
						str_format(aFoot, sizeof(aFoot), "共 %d 人 · 点名字跟随 · 拖空白移动 · 右键收回鼠标", s_SpecSearchNumMatches);
					else
						str_format(aFoot, sizeof(aFoot), "共 %d 人 · 右键唤出鼠标即可输入 / 点击跟随", s_SpecSearchNumMatches);
					TextRender()->TextColor(ColorRGBA(0.80f, 0.88f, 0.98f, 0.45f * CA));
					TextRender()->Text(PX + Layout.Pad, Layout.FooterY, 10.5f, aFoot, -1.0f);
				}

				TextRender()->TextColor(ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
			}

			// 鼠标模式下画面内画一个光标（系统箭头保持隐藏）
			if(s_SpecSearchCursor && s_SpecSearchOpen)
			{
				SDL_ShowCursor(SDL_DISABLE);
				RenderTools()->RenderCursor(Layout.Mouse, 24.0f);
			}
		}
	}
	if(!m_Active)
	{
		// closing the spectator menu
		if(m_WasActive)
		{
			if(m_SelectedSpectatorId != NO_SELECTION)
			{
				if(m_SelectedSpectatorId == MULTI_VIEW)
					GameClient()->m_MultiViewActivated = true;
				else if(m_SelectedSpectatorId == SPEC_FREEVIEW || m_SelectedSpectatorId == SPEC_FOLLOW)
					GameClient()->m_MultiViewActivated = false;

				if(!GameClient()->m_MultiViewActivated)
					Spectate(m_SelectedSpectatorId);

				if(GameClient()->m_MultiViewActivated && m_SelectedSpectatorId != MULTI_VIEW && GameClient()->m_Teams.Team(m_SelectedSpectatorId) != GameClient()->m_MultiViewTeam)
				{
					GameClient()->ResetMultiView();
					Spectate(m_SelectedSpectatorId);
					m_MultiViewActivateDelay = Client()->LocalTime() + 0.3f;
				}
			}
			m_WasActive = false;
		}
		return;
	}

	if(!GameClient()->m_Snap.m_SpecInfo.m_Active && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		m_Active = false;
		m_WasActive = false;
		return;
	}

	m_WasActive = true;
	m_SelectedSpectatorId = NO_SELECTION;

	// draw background
	float Width = 400 * 3.0f * Graphics()->ScreenAspect();
	float Height = 400 * 3.0f;
	float ObjWidth = 300.0f;
	float FontSize = 20.0f;
	float BigFontSize = 20.0f;
	float StartY = -190.0f;
	float LineHeight = 60.0f;
	float TeeSizeMod = 1.0f;
	float RoundRadius = 30.0f;
	bool MultiViewSelected = false;
	int TotalPlayers = 0;
	int PerLine = 8;
	float BoxMove = -10.0f;
	float BoxOffset = 0.0f;

	for(const auto &pInfo : GameClient()->m_Snap.m_apInfoByDDTeamName)
	{
		if(!pInfo || pInfo->m_Team == TEAM_SPECTATORS)
			continue;

		++TotalPlayers;
	}

	if(TotalPlayers > 96)
	{
		FontSize = 15.0f;
		LineHeight = 15.0f;
		TeeSizeMod = 0.3f;
		PerLine = 32;
		RoundRadius = 5.0f;
		BoxMove = 3.0f;
		BoxOffset = 6.0f;
	}
	else if(TotalPlayers > 64)
	{
		FontSize = 16.0f;
		LineHeight = 19.0f;
		TeeSizeMod = 0.45f;
		PerLine = 24;
		RoundRadius = 6.0f;
		BoxMove = 3.0f;
		BoxOffset = 6.0f;
	}
	else if(TotalPlayers > 32)
	{
		FontSize = 18.0f;
		LineHeight = 30.0f;
		TeeSizeMod = 0.7f;
		PerLine = 16;
		RoundRadius = 10.0f;
		BoxMove = 3.0f;
		BoxOffset = 6.0f;
	}
	if(TotalPlayers > 16)
	{
		ObjWidth = 600.0f;
	}

	const vec2 ScreenSize = vec2(Width, Height);
	const vec2 ScreenCenter = ScreenSize / 2.0f;
	CUIRect SpectatorRect = {Width / 2.0f - ObjWidth, Height / 2.0f - 300.0f, ObjWidth * 2.0f, 600.0f};
	CUIRect SpectatorMouseRect;
	SpectatorRect.Margin(20.0f, &SpectatorMouseRect);

	const bool WasTouchPressed = m_TouchState.m_AnyPressed;
	Ui()->UpdateTouchState(m_TouchState);
	if(m_TouchState.m_AnyPressed)
	{
		const vec2 TouchPos = (m_TouchState.m_PrimaryPosition - vec2(0.5f, 0.5f)) * ScreenSize;
		if(SpectatorMouseRect.Inside(ScreenCenter + TouchPos))
		{
			m_SelectorMouse = TouchPos;
		}
	}
	else if(WasTouchPressed)
	{
		const vec2 TouchPos = (m_TouchState.m_PrimaryPosition - vec2(0.5f, 0.5f)) * ScreenSize;
		if(!SpectatorRect.Inside(ScreenCenter + TouchPos))
		{
			OnRelease();
			return;
		}
	}

	Graphics()->MapScreenToSize(Width, Height);

	SpectatorRect.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.3f), IGraphics::CORNER_ALL, 20.0f);

	// clamp mouse position to selector area
	m_SelectorMouse.x = std::clamp(m_SelectorMouse.x, -(ObjWidth - 20.0f), ObjWidth - 20.0f);
	m_SelectorMouse.y = std::clamp(m_SelectorMouse.y, -280.0f, 280.0f);

	const bool MousePressed = Input()->KeyPress(KEY_MOUSE_1) || m_TouchState.m_PrimaryPressed;

	// draw selections
	if((Client()->State() == IClient::STATE_DEMOPLAYBACK && GameClient()->m_DemoSpecId == SPEC_FREEVIEW) ||
		(Client()->State() != IClient::STATE_DEMOPLAYBACK && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId == SPEC_FREEVIEW))
	{
		Graphics()->DrawRect(Width / 2.0f - (ObjWidth - 20.0f), Height / 2.0f - 280.0f, ((ObjWidth * 2.0f) / 3.0f) - 40.0f, 60.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, 20.0f);
	}

	if(GameClient()->m_MultiViewActivated)
	{
		Graphics()->DrawRect(Width / 2.0f - (ObjWidth - 20.0f) + (ObjWidth * 2.0f / 3.0f), Height / 2.0f - 280.0f, ((ObjWidth * 2.0f) / 3.0f) - 40.0f, 60.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, 20.0f);
	}

	if(Client()->State() == IClient::STATE_DEMOPLAYBACK && GameClient()->m_Snap.m_LocalClientId >= 0 && GameClient()->m_DemoSpecId == SPEC_FOLLOW)
	{
		Graphics()->DrawRect(Width / 2.0f - (ObjWidth - 20.0f) + (ObjWidth * 2.0f * 2.0f / 3.0f), Height / 2.0f - 280.0f, ((ObjWidth * 2.0f) / 3.0f) - 40.0f, 60.0f, ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, 20.0f);
	}

	bool FreeViewSelected = false;
	if(m_SelectorMouse.x >= -(ObjWidth - 20.0f) && m_SelectorMouse.x <= -(ObjWidth - 20.0f) + ((ObjWidth * 2.0f) / 3.0f) - 40.0f &&
		m_SelectorMouse.y >= -280.0f && m_SelectorMouse.y <= -220.0f)
	{
		m_SelectedSpectatorId = SPEC_FREEVIEW;
		FreeViewSelected = true;
		if(MousePressed)
		{
			GameClient()->m_MultiViewActivated = false;
			Spectate(m_SelectedSpectatorId);
		}
	}
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, FreeViewSelected ? 1.0f : 0.5f);
	TextRender()->Text(Width / 2.0f - (ObjWidth - 40.0f), Height / 2.0f - 280.f + (60.f - BigFontSize) / 2.f, BigFontSize, Localize("Free-View"), -1.0f);

	if(m_SelectorMouse.x >= -(ObjWidth - 20.0f) + (ObjWidth * 2.0f / 3.0f) && m_SelectorMouse.x <= -(ObjWidth - 20.0f) + (ObjWidth * 2.0f / 3.0f) + ((ObjWidth * 2.0f) / 3.0f) - 40.0f &&
		m_SelectorMouse.y >= -280.0f && m_SelectorMouse.y <= -220.0f)
	{
		m_SelectedSpectatorId = MULTI_VIEW;
		MultiViewSelected = true;
		if(MousePressed)
		{
			GameClient()->m_MultiViewActivated = true;
		}
	}
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, MultiViewSelected ? 1.0f : 0.5f);
	TextRender()->Text(Width / 2.0f - (ObjWidth - 40.0f) + (ObjWidth * 2.0f / 3.0f), Height / 2.0f - 280.f + (60.f - BigFontSize) / 2.f, BigFontSize, Localize("Multi-View"), -1.0f);

	if(Client()->State() == IClient::STATE_DEMOPLAYBACK && GameClient()->m_Snap.m_LocalClientId >= 0)
	{
		bool FollowSelected = false;
		if(m_SelectorMouse.x >= -(ObjWidth - 20.0f) + (ObjWidth * 2.0f * 2.0f / 3.0f) && m_SelectorMouse.x <= -(ObjWidth - 20.0f) + (ObjWidth * 2.0f * 2.0f / 3.0f) + ((ObjWidth * 2.0f) / 3.0f) - 40.0f &&
			m_SelectorMouse.y >= -280.0f && m_SelectorMouse.y <= -220.0f)
		{
			m_SelectedSpectatorId = SPEC_FOLLOW;
			FollowSelected = true;
			if(MousePressed)
			{
				GameClient()->m_MultiViewActivated = false;
				Spectate(m_SelectedSpectatorId);
			}
		}
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, FollowSelected ? 1.0f : 0.5f);
		TextRender()->Text(Width / 2.0f - (ObjWidth - 40.0f) + (ObjWidth * 2.0f * 2.0f / 3.0f), Height / 2.0f - 280.0f + (60.f - BigFontSize) / 2.f, BigFontSize, Localize("Follow"), -1.0f);
	}

	float x = -(ObjWidth - 35.0f), y = StartY;

	int OldDDTeam = -1;

	for(int i = 0, Count = 0; i < MAX_CLIENTS; ++i)
	{
		if(!GameClient()->m_Snap.m_apInfoByDDTeamName[i] || GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_Team == TEAM_SPECTATORS)
			continue;

		++Count;

		if(Count == PerLine + 1 || (Count > PerLine + 1 && (Count - 1) % PerLine == 0))
		{
			x += 290.0f;
			y = StartY;
		}

		const CNetObj_PlayerInfo *pInfo = GameClient()->m_Snap.m_apInfoByDDTeamName[i];
		int DDTeam = GameClient()->m_Teams.Team(pInfo->m_ClientId);
		int NextDDTeam = 0;

		for(int j = i + 1; j < MAX_CLIENTS; j++)
		{
			const CNetObj_PlayerInfo *pInfo2 = GameClient()->m_Snap.m_apInfoByDDTeamName[j];

			if(!pInfo2 || pInfo2->m_Team == TEAM_SPECTATORS)
				continue;

			NextDDTeam = GameClient()->m_Teams.Team(pInfo2->m_ClientId);
			break;
		}

		if(OldDDTeam == -1)
		{
			for(int j = i - 1; j >= 0; j--)
			{
				const CNetObj_PlayerInfo *pInfo2 = GameClient()->m_Snap.m_apInfoByDDTeamName[j];

				if(!pInfo2 || pInfo2->m_Team == TEAM_SPECTATORS)
					continue;

				OldDDTeam = GameClient()->m_Teams.Team(pInfo2->m_ClientId);
				break;
			}
		}

		if(DDTeam != TEAM_FLOCK)
		{
			const ColorRGBA Color = GameClient()->GetDDTeamColor(DDTeam).WithAlpha(0.5f);
			int Corners = 0;
			if(OldDDTeam != DDTeam)
				Corners |= IGraphics::CORNER_TL | IGraphics::CORNER_TR;
			if(NextDDTeam != DDTeam)
				Corners |= IGraphics::CORNER_BL | IGraphics::CORNER_BR;
			Graphics()->DrawRect(Width / 2.0f + x - 10.0f + BoxOffset, Height / 2.0f + y + BoxMove, 270.0f - BoxOffset, LineHeight, Color, Corners, RoundRadius);
		}

		OldDDTeam = DDTeam;

		if((Client()->State() == IClient::STATE_DEMOPLAYBACK && GameClient()->m_DemoSpecId == GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId) || (Client()->State() != IClient::STATE_DEMOPLAYBACK && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId == GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId))
		{
			Graphics()->DrawRect(Width / 2.0f + x - 10.0f + BoxOffset, Height / 2.0f + y + BoxMove, 270.0f - BoxOffset, LineHeight, ColorRGBA(1.0f, 1.0f, 1.0f, 0.25f), IGraphics::CORNER_ALL, RoundRadius);
		}

		bool PlayerSelected = false;
		if(m_SelectorMouse.x >= x - 10.0f && m_SelectorMouse.x < x + 260.0f &&
			m_SelectorMouse.y >= y - (LineHeight / 6.0f) && m_SelectorMouse.y < y + (LineHeight * 5.0f / 6.0f))
		{
			m_SelectedSpectatorId = GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId;
			PlayerSelected = true;
			if(MousePressed)
			{
				if(GameClient()->m_MultiViewActivated)
				{
					if(GameClient()->m_MultiViewTeam == DDTeam)
					{
						GameClient()->m_aMultiViewId[m_SelectedSpectatorId] = !GameClient()->m_aMultiViewId[m_SelectedSpectatorId];
						if(!GameClient()->m_aMultiViewId[GameClient()->m_Snap.m_SpecInfo.m_SpectatorId])
						{
							int NewClientId = GameClient()->FindFirstMultiViewId();
							if(NewClientId < MAX_CLIENTS && NewClientId >= 0)
							{
								GameClient()->CleanMultiViewId(NewClientId);
								GameClient()->m_aMultiViewId[NewClientId] = true;
								Spectate(NewClientId);
							}
						}
					}
					else
					{
						GameClient()->ResetMultiView();
						Spectate(m_SelectedSpectatorId);
						m_MultiViewActivateDelay = Client()->LocalTime() + 0.3f;
					}
				}
				else
				{
					Spectate(m_SelectedSpectatorId);
				}
			}
		}
		float TeeAlpha;
		if(Client()->State() == IClient::STATE_DEMOPLAYBACK &&
			!GameClient()->m_Snap.m_aCharacters[GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId].m_Active)
		{
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.25f);
			TeeAlpha = 0.5f;
		}
		else
		{
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, PlayerSelected ? 1.0f : 0.5f);
			TeeAlpha = 1.0f;
		}
		CTextCursor NameCursor;
		NameCursor.SetPosition(vec2(Width / 2.0f + x + 50.0f, Height / 2.0f + y + BoxMove + (LineHeight - FontSize) / 2.f));
		NameCursor.m_FontSize = FontSize;
		NameCursor.m_Flags |= TEXTFLAG_ELLIPSIS_AT_END;
		NameCursor.m_LineWidth = 180.0f;
		if(g_Config.m_ClShowIds)
		{
			char aClientId[16];
			GameClient()->FormatClientId(GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId, aClientId, EClientIdFormat::INDENT_AUTO);
			TextRender()->TextEx(&NameCursor, aClientId);
		}
		TextRender()->TextEx(&NameCursor, GameClient()->m_aClients[GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId].m_aName);

		if(GameClient()->m_MultiViewActivated)
		{
			if(GameClient()->m_aMultiViewId[GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId])
			{
				TextRender()->TextColor(0.1f, 1.0f, 0.1f, PlayerSelected ? 1.0f : 0.5f);
				TextRender()->Text(Width / 2.0f + x + 50.0f + 180.0f, Height / 2.0f + y + BoxMove + (LineHeight - FontSize) / 2.f, FontSize - 3, "⬤", 220.0f);
			}
			else if(GameClient()->m_MultiViewTeam == DDTeam)
			{
				TextRender()->TextColor(1.0f, 0.1f, 0.1f, PlayerSelected ? 1.0f : 0.5f);
				TextRender()->Text(Width / 2.0f + x + 50.0f + 180.0f, Height / 2.0f + y + BoxMove + (LineHeight - FontSize) / 2.f, FontSize - 3, "◯", 220.0f);
			}
		}

		// flag
		if(GameClient()->m_Snap.m_pGameInfoObj && (GameClient()->m_Snap.m_pGameInfoObj->m_GameFlags & GAMEFLAG_FLAGS) &&
			GameClient()->m_Snap.m_pGameDataObj && (GameClient()->m_Snap.m_pGameDataObj->m_FlagCarrierRed == GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId || GameClient()->m_Snap.m_pGameDataObj->m_FlagCarrierBlue == GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId))
		{
			if(GameClient()->m_Snap.m_pGameDataObj->m_FlagCarrierBlue == GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId)
				Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteFlagBlue);
			else
				Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteFlagRed);

			Graphics()->QuadsBegin();
			Graphics()->QuadsSetSubset(1, 0, 0, 1);

			float Size = LineHeight;
			IGraphics::CQuadItem QuadItem(Width / 2.0f + x - LineHeight / 5.0f, Height / 2.0f + y - LineHeight / 3.0f, Size / 2.0f, Size);
			Graphics()->QuadsDrawTL(&QuadItem, 1);
			Graphics()->QuadsEnd();
		}

		CTeeRenderInfo TeeInfo = GameClient()->m_aClients[GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId].m_RenderInfo;
		TeeInfo.m_Size *= TeeSizeMod;

		RenderTools()->RenderIdleTeeAtCenter(&TeeInfo, vec2(Width / 2.0f + x + 20.0f, Height / 2.0f + y + BoxMove + LineHeight / 2.0f), EMOTE_NORMAL, vec2(1.0f, 0.0f), TeeAlpha);

		if(GameClient()->m_aClients[GameClient()->m_Snap.m_apInfoByDDTeamName[i]->m_ClientId].m_Friend)
		{
			TextRender()->TextColor(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClMessageFriendColor)));
			TextRender()->Text(Width / 2.0f + x - TeeInfo.m_Size / 2.0f, Height / 2.0f + y + BoxMove + (LineHeight - FontSize) / 2.f, FontSize, "♥", 220.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}

		y += LineHeight;
	}
	TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

	RenderTools()->RenderCursor(ScreenCenter + m_SelectorMouse, 48.0f);
}

void CSpectator::OnReset()
{
	SpecSearchClose();
	s_SpecSearchDismissed = false;
	m_WasActive = false;
	m_Active = false;
	m_SelectedSpectatorId = NO_SELECTION;
}

void CSpectator::Spectate(int SpectatorId)
{
	// 跟随具体玩家时面板保持不动（要收起就按右键或 Esc）

	if(Client()->State() == IClient::STATE_DEMOPLAYBACK)
	{
		GameClient()->m_DemoSpecId = std::clamp(SpectatorId, (int)SPEC_FOLLOW, MAX_CLIENTS - 1);
		// The tick must be rendered for the spectator mode to be updated, so we do it manually when demo playback is paused
		// TODO: https://github.com/ddnet/ddnet/issues/11681
		if(DemoPlayer()->BaseInfo()->m_Paused)
			GameClient()->m_Menus.DemoSeekTick(IDemoPlayer::TICK_CURRENT);
		return;
	}

	if(GameClient()->m_Snap.m_SpecInfo.m_SpectatorId == SpectatorId)
		return;

	if(Client()->IsSixup())
	{
		protocol7::CNetMsg_Cl_SetSpectatorMode Msg;
		if(SpectatorId == SPEC_FREEVIEW)
		{
			Msg.m_SpecMode = protocol7::SPEC_FREEVIEW;
			Msg.m_SpectatorId = -1;
		}
		else
		{
			Msg.m_SpecMode = protocol7::SPEC_PLAYER;
			Msg.m_SpectatorId = SpectatorId;
		}
		Client()->SendPackMsgActive(&Msg, MSGFLAG_VITAL, true);
		return;
	}
	CNetMsg_Cl_SetSpectatorMode Msg;
	Msg.m_SpectatorId = SpectatorId;
	Client()->SendPackMsgActive(&Msg, MSGFLAG_VITAL);
}

void CSpectator::SpectateClosest()
{
	if(!CanChangeSpectatorId())
		return;

	const CGameClient::CSnapState &Snap = GameClient()->m_Snap;
	int SpectatorId = Snap.m_SpecInfo.m_SpectatorId;

	int NewSpectatorId = -1;

	vec2 CurPosition = GameClient()->m_Camera.m_Center;
	if(SpectatorId != SPEC_FREEVIEW)
	{
		const CNetObj_Character &CurCharacter = Snap.m_aCharacters[SpectatorId].m_Cur;
		CurPosition = vec2(CurCharacter.m_X, CurCharacter.m_Y);
	}

	int ClosestDistance = std::numeric_limits<int>::max();
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(ClientId == SpectatorId || !Snap.m_aCharacters[ClientId].m_Active || !Snap.m_apPlayerInfos[ClientId] || Snap.m_apPlayerInfos[ClientId]->m_Team == TEAM_SPECTATORS)
			continue;

		if(Client()->State() != IClient::STATE_DEMOPLAYBACK && ClientId == Snap.m_LocalClientId)
			continue;

		const CNetObj_Character &MaybeClosestCharacter = Snap.m_aCharacters[ClientId].m_Cur;
		int Distance = distance(CurPosition, vec2(MaybeClosestCharacter.m_X, MaybeClosestCharacter.m_Y));
		if(NewSpectatorId == -1 || Distance < ClosestDistance)
		{
			NewSpectatorId = ClientId;
			ClosestDistance = Distance;
		}
	}
	if(NewSpectatorId > -1)
		Spectate(NewSpectatorId);
}
