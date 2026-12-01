/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "menus.h"

#include <base/io.h>
#include <base/str.h>

#include <engine/client/keyboard.h>
#include <engine/graphics.h>
#include <engine/keys.h>
#include <engine/shared/config.h>
#include <engine/shared/linereader.h>
#include <engine/storage.h>
#include <engine/textrender.h>

#include <game/client/components/menu_background.h>
#include <game/client/components/skins.h>
#include <game/client/gameclient.h>
#include <game/client/render.h>
#include <game/client/ui.h>
#include <game/client/ui_scrollregion.h>
#include <game/localization.h>

#include <functional>
#include <string>
#include <vector>
#include <algorithm>

// 绑定按钮上显示的键名：鼠标两个侧键用中文，其余用引擎自带的名字
static void BindKeyLabel(char *pBuf, int BufSize, int Key)
{
	if(Key == KEY_MOUSE_4)
		str_copy(pBuf, "鼠标侧键 X1", BufSize);
	else if(Key == KEY_MOUSE_5)
		str_copy(pBuf, "鼠标侧键 X2", BufSize);
	else
		str_format(pBuf, BufSize, "%s", KeyName(Key));
}
// 键位页「我的指令」：自定义命令串 + 自己写的注释，存到用户目录，下次进游戏还在
struct SKeyPreset
{
	std::string m_Cmd;
	std::string m_Note;
};
static std::vector<SKeyPreset> s_vKeyPresets;
static bool s_KeyPresetsLoaded = false;
static const char *KEY_PRESET_FILE = "keybind_presets.cfg";

static void KeyPresetsLoad(IStorage *pStorage)
{
	if(s_KeyPresetsLoaded)
		return;
	s_KeyPresetsLoaded = true;
	s_vKeyPresets.clear();
	IOHANDLE File = pStorage->OpenFile(KEY_PRESET_FILE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return;
	CLineReader LineReader;
	LineReader.OpenFile(File);
	while(const char *pLine = LineReader.Get())
	{
		char aLine[512];
		str_copy(aLine, pLine);
		char *pTab = (char *)str_find(aLine, "\t");
		if(pTab == nullptr)
			continue;
		*pTab = '\0';
		if(aLine[0] == '\0')
			continue;
		SKeyPreset Preset;
		Preset.m_Cmd = aLine;
		Preset.m_Note = pTab + 1;
		s_vKeyPresets.push_back(Preset);
	}
	io_close(File);
}

static void KeyPresetsSave(IStorage *pStorage)
{
	IOHANDLE File = pStorage->OpenFile(KEY_PRESET_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	for(const auto &Preset : s_vKeyPresets)
	{
		char aLine[512];
		str_format(aLine, sizeof(aLine), "%s\t%s\n", Preset.m_Cmd.c_str(), Preset.m_Note.c_str());
		io_write(File, aLine, str_length(aLine));
	}
	io_close(File);
}

// 把某个皮肤名从 auto_skin_list 里加上或去掉
static void AutoSkinListToggle(const char *pName)
{
	char aList[sizeof(g_Config.m_ClAutoSkinList)];
	str_copy(aList, g_Config.m_ClAutoSkinList);

	std::vector<std::string> vNames;
	const char *pCursor = aList;
	while(*pCursor != '\0')
	{
		const char *pComma = str_find(pCursor, ",");
		const int Len = pComma == nullptr ? str_length(pCursor) : (int)(pComma - pCursor);
		if(Len > 0)
			vNames.emplace_back(pCursor, Len);
		if(pComma == nullptr)
			break;
		pCursor = pComma + 1;
	}

	bool Removed = false;
	for(auto It = vNames.begin(); It != vNames.end(); ++It)
	{
		if(*It == pName)
		{
			vNames.erase(It);
			Removed = true;
			break;
		}
	}
	if(!Removed)
		vNames.emplace_back(pName);

	std::string Joined;
	for(size_t i = 0; i < vNames.size(); i++)
	{
		if(i > 0)
			Joined += ",";
		Joined += vNames[i];
	}
	str_copy(g_Config.m_ClAutoSkinList, Joined.c_str(), sizeof(g_Config.m_ClAutoSkinList));
}

// 「其他」设置页：四个分类用顶部标签切换，每个分类各自铺卡片，
// 不再把所有功能全挤在同一页里。
void CMenus::RenderSettingsOther(CUIRect MainView)
{
	CUIRect Label;

	MainView.HSplitTop(30.0f, &Label, &MainView);
	Ui()->DoLabel(&Label, "其他", 20.0f, TEXTALIGN_ML);
	MainView.HSplitTop(4.0f, nullptr, &MainView);

	// ---- 分类标签：外观 / 跟随 / 社交 / 显示 ----
	static int s_Tab = 0;
	static int s_LastTab = -1;
	// 按键页的「点键帽弹窗」状态放在函数级：页面滚动、切标签时也要能判断
	static int s_PopupKey = -1;
	static bool s_KeyPickerOpen = false; // 「＋ 添加按键」选择器
	static int s_KeyPickerScroll = 0;
	static bool s_AddCmdOpen = false; // 「＋ 添加指令」小窗口
	static bool s_aWaitingKey[9];
	static CButtonContainer s_aTabButtons[7];
	const char *apTabNames[] = {"外观", "跟随", "社交", "显示", "按键", "灵动岛", "更新"};
	const ColorRGBA aTabColors[] = {
		ColorRGBA(0.42f, 0.62f, 1.00f, 1.0f), // 外观：蓝
		ColorRGBA(0.44f, 0.90f, 0.62f, 1.0f), // 跟随：绿
		ColorRGBA(1.00f, 0.68f, 0.36f, 1.0f), // 社交：橙
		ColorRGBA(0.78f, 0.58f, 1.00f, 1.0f), // 显示：紫
		ColorRGBA(0.38f, 0.86f, 0.94f, 1.0f), // 按键：青
		ColorRGBA(1.00f, 0.56f, 0.74f, 1.0f), // 灵动岛：粉
		ColorRGBA(1.00f, 0.80f, 0.42f, 1.0f), // 更新：金
	};
	{
		CUIRect TabBar;
		MainView.HSplitTop(32.0f, &TabBar, &MainView);
		const float TabGap = 8.0f;
		const float TabWidth = (TabBar.w - TabGap * 6.0f) / 7.0f;
		for(int i = 0; i < 7; i++)
		{
			CUIRect Tab;
			TabBar.VSplitLeft(TabWidth, &Tab, &TabBar);
			if(i < 6)
				TabBar.VSplitLeft(TabGap, nullptr, &TabBar);
			const bool Hovered = Ui()->MouseHovered(&Tab);
			if(Ui()->DoButtonLogic(&s_aTabButtons[i], i, &Tab, BUTTONFLAG_LEFT))
				s_Tab = i;
			const bool Selected = s_Tab == i;
			if(Selected)
			{
				Tab.Draw(ColorRGBA(aTabColors[i].r, aTabColors[i].g, aTabColors[i].b, 0.22f), IGraphics::CORNER_ALL, 10.0f);
				CUIRect Underline;
				Underline = Tab;
				Underline.HSplitBottom(3.0f, &Underline, nullptr);
				Underline.HMargin(1.5f, &Underline);
				Underline.Draw(ColorRGBA(aTabColors[i].r, aTabColors[i].g, aTabColors[i].b, 0.95f), IGraphics::CORNER_ALL, 2.0f);
			}
			else
			{
				Tab.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.11f : 0.05f), IGraphics::CORNER_ALL, 10.0f);
			}
			TextRender()->TextColor(Selected ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f) : ColorRGBA(Hovered ? 0.92f : 0.70f, Hovered ? 0.95f : 0.74f, 1.0f, 1.0f));
			Ui()->DoLabel(&Tab, apTabNames[i], 15.0f, TEXTALIGN_MC);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}
	}
	MainView.HSplitTop(8.0f, nullptr, &MainView);

	// 整页滚动（内容按 Begin 返回的偏移矩形布局）
	CUIRect Scroll;
	MainView.HSplitTop(MainView.h, &Scroll, nullptr);
	static CScrollRegion s_ScrollRegion;
	if(s_LastTab != s_Tab)
	{
		// 切分类回到顶部，不然会停在上一页的滚动位置
		s_ScrollRegion.Reset();
		// 离开按键页时把键位弹窗关掉，避免在别的页留着它的状态
		s_PopupKey = -1;
		s_LastTab = s_Tab;
	}
	// 默认 ScrollUnit 只有 10，滚一格几乎看不出移动，调大到 110
	CScrollRegionParams ScrollParams;
	ScrollParams.m_ScrollUnit = 110.0f;
	ScrollParams.m_ForceShowScrollbar = true;
	s_ScrollRegion.Begin(&Scroll, &ScrollParams);

	// 两列布局：卡片按顺序放进当前较矮的一列，两列高度自然趋于平衡，
	// 一屏能看到的卡片数量翻倍，不用一直往下翻。
	CUIRect ColLeft, ColRight;
	Scroll.VSplitMid(&ColLeft, &ColRight, 10.0f);
	float ColLeftY = ColLeft.y;
	float ColRightY = ColRight.y;

	// 当前分类的主色：卡片描边、标题竖条、标签下划线都用它
	ColorRGBA Accent = aTabColors[s_Tab];

	// 卡片：一圈半透明描边 + 深色玻璃底板 + 顶部极淡高光 + 标题前的强调竖条
	const float CARD_MARGIN = 12.0f;
	const float CARD_HEADER = 15.0f;
	auto DrawCard = [&](const char *pTitle, float ContentHeight, const std::function<void(CUIRect)> &RenderContent) {
		const float TotalHeight = CARD_MARGIN + CARD_HEADER + 8.0f + ContentHeight + CARD_MARGIN;
		const bool UseLeft = ColLeftY <= ColRightY;
		CUIRect Card = UseLeft ? ColLeft : ColRight;
		Card.y = UseLeft ? ColLeftY : ColRightY;
		Card.h = TotalHeight;
		(UseLeft ? ColLeftY : ColRightY) += TotalHeight + 10.0f;
		if(!s_ScrollRegion.AddRect(Card))
			return;
		// 描边：整块铺一层低透明主色，再用略小一圈的深色板盖出 1.5px 的边
		Card.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.30f), IGraphics::CORNER_ALL, 12.0f);
		CUIRect Fill = Card;
		Fill.Margin(1.5f, &Fill);
		Fill.Draw(ColorRGBA(0.05f, 0.06f, 0.09f, 0.40f), IGraphics::CORNER_ALL, 11.0f);
		CUIRect Gloss = Fill;
		Gloss.HSplitTop(12.0f, &Gloss, nullptr);
		Gloss.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.045f), IGraphics::CORNER_T, 10.0f);

		Card.Margin(CARD_MARGIN, &Card);
		CUIRect CardTitle;
		Card.HSplitTop(CARD_HEADER, &CardTitle, &Card);
		Card.HSplitTop(8.0f, nullptr, &Card);
		{
			CUIRect Bar;
			CardTitle.VSplitLeft(3.0f, &Bar, &CardTitle);
			Bar.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.95f), IGraphics::CORNER_ALL, 2.0f);
			CardTitle.VSplitLeft(6.0f, nullptr, &CardTitle);
		}
		TextRender()->TextColor(0.95f, 0.97f, 1.0f, 1.0f);
		Ui()->DoLabel(&CardTitle, pTitle, CARD_HEADER + 1.0f, TEXTALIGN_ML);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		RenderContent(Card);
	};

	// 通栏面板（横跨两列）：键盘/鼠标示意图这种需要整宽的内容放这里
	auto DrawWidePanel = [&](float PanelHeight, const std::function<void(CUIRect)> &RenderContent) {
		const float Y = std::max(ColLeftY, ColRightY);
		CUIRect Panel = Scroll;
		Panel.y = Y;
		Panel.h = PanelHeight;
		if(s_ScrollRegion.AddRect(Panel))
		{
			Panel.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.30f), IGraphics::CORNER_ALL, 12.0f);
			CUIRect Fill = Panel;
			Fill.Margin(1.5f, &Fill);
			Fill.Draw(ColorRGBA(0.05f, 0.06f, 0.09f, 0.42f), IGraphics::CORNER_ALL, 11.0f);
			Fill.Margin(12.0f, &Fill);
			RenderContent(Fill);
		}
		ColLeftY = ColRightY = Y + PanelHeight + 10.0f;
	};

	static bool s_ShowSkinPicker = false;
	static bool s_ShowPlayerPicker = false;
	// 长按拖动多选：按下的那一格决定这次是"全部选中"还是"全部取消"，
	// 之后鼠标滑过哪些格子，哪些格子就跟着变
	static bool s_Dragging = false;
	static bool s_DragValue = true;

	CSkins::CSkinList &SkinList = GameClient()->m_Skins.SkinList();
	std::vector<CSkins::CSkinListEntry> &vSkins = SkinList.Skins();
	int NumSelected = 0;
	for(const auto &Entry : vSkins)
	{
		if(str_in_list(g_Config.m_ClAutoSkinList, ",", Entry.SkinContainer()->Name()))
			NumSelected++;
	}

	// 局内玩家列表
	std::vector<int> vPlayerIds;
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CGameClient::CClientData &ClientData = GameClient()->m_aClients[i];
		if(!ClientData.m_Active || i == LocalId)
			continue;
		vPlayerIds.push_back(i);
	}

	// 按离自己的距离排序：近的排前面，方便找身边那个人。
	// 用 64 单位为一段做桶排序 + stable_sort：同一段内保持玩家 ID 顺序，
	// 这样人稍微走动不会导致列表频繁重排（否则点都点不准）。
	if(LocalId >= 0 && vPlayerIds.size() > 1)
	{
		const vec2 LocalPos = GameClient()->m_aClients[LocalId].m_RenderPos;
		auto DistBucket = [this, &LocalPos](int Id) {
			return (int)(distance(LocalPos, GameClient()->m_aClients[Id].m_RenderPos) / 64.0f);
		};
		std::stable_sort(vPlayerIds.begin(), vPlayerIds.end(), [&](int Left, int Right) {
			return DistBucket(Left) < DistBucket(Right);
		});
	}

	// 已选中的目标永远置顶：否则走远了会沉到列表底部，想取消都找不到
	if(g_Config.m_ClPlayerSyncName[0] != '\0')
	{
		auto It = std::find_if(vPlayerIds.begin(), vPlayerIds.end(), [this](int Id) {
			return str_comp_nocase(GameClient()->m_aClients[Id].m_aName, g_Config.m_ClPlayerSyncName) == 0;
		});
		if(It != vPlayerIds.end() && It != vPlayerIds.begin())
			std::rotate(vPlayerIds.begin(), It, It + 1);
	}

	if(s_Tab == 0)
	{
		Accent = aTabColors[0];

	// ---- 卡片 1：自动切换皮肤（皮肤轮换在同一张卡里，列表自己有滚动） ----
	const float SKIN_VIEW_HEIGHT = 240.0f;
	const int SkinRows = ((int)vSkins.size() + 3) / 4;
	float SkinCardHeight = 20.0f + 5.0f + 20.0f + 5.0f + 20.0f + 5.0f + 24.0f;
	if(s_ShowSkinPicker)
		SkinCardHeight += 4.0f + 24.0f + 4.0f + SKIN_VIEW_HEIGHT;

	DrawCard("换肤", SkinCardHeight, [&](CUIRect Content) {
		CUIRect Row;
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClAutoSkinSwitch, "启用", g_Config.m_ClAutoSkinSwitch, &Row))
		{
			g_Config.m_ClAutoSkinSwitch ^= 1;
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		Ui()->DoScrollbarOption(&g_Config.m_ClAutoSkinInterval, &g_Config.m_ClAutoSkinInterval, &Row, "间隔", 3, 120, &CUi::ms_LinearScrollbarScale, 0u, " 秒");

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		char aBuf[160];
		str_format(aBuf, sizeof(aBuf), "当前皮肤：%s", g_Config.m_ClPlayerSkin);
		TextRender()->TextColor(0.7f, 1.0f, 0.7f, 1.0f);
		Ui()->DoLabel(&Row, aBuf, 14.0f, TEXTALIGN_ML);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

		// 皮肤轮换：下拉按钮 + 展开后的滚动网格
		CUIRect Grid, AllButton, NoneButton;
		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(24.0f, &Row, &Content);
		str_format(aBuf, sizeof(aBuf), "选择轮换皮肤（%d / %d）%s", NumSelected, (int)vSkins.size(), s_ShowSkinPicker ? "  ▲" : "  ▼");
		static CButtonContainer s_PickerButton;
		if(DoButton_Menu(&s_PickerButton, aBuf, 0, &Row))
		{
			s_ShowSkinPicker = !s_ShowSkinPicker;
		}

		if(!s_ShowSkinPicker)
			return;

		// 全选 / 清空
		Content.HSplitTop(4.0f, nullptr, &Content);
		Content.HSplitTop(24.0f, &Row, &Content);
		Row.VSplitLeft(80.0f, &AllButton, &Row);
		Row.VSplitLeft(5.0f, nullptr, &Row);
		Row.VSplitLeft(80.0f, &NoneButton, nullptr);

		static CButtonContainer s_SelectAllButton;
		static CButtonContainer s_ClearButton;
		if(DoButton_Menu(&s_SelectAllButton, "全选", 0, &AllButton))
		{
			std::string Joined;
			for(const auto &Entry : vSkins)
			{
				const char *pName = Entry.SkinContainer()->Name();
				if(Joined.size() + str_length(pName) + 2 >= sizeof(g_Config.m_ClAutoSkinList))
					break;
				if(!Joined.empty())
					Joined += ",";
				Joined += pName;
			}
			str_copy(g_Config.m_ClAutoSkinList, Joined.c_str(), sizeof(g_Config.m_ClAutoSkinList));
		}
		if(DoButton_Menu(&s_ClearButton, "清空", 0, &NoneButton))
		{
			str_copy(g_Config.m_ClAutoSkinList, "", sizeof(g_Config.m_ClAutoSkinList));
		}

		// 网格：固定高度 + 自己的滚动条/滚轮
		Content.HSplitTop(4.0f, nullptr, &Content);
		Content.HSplitTop(SKIN_VIEW_HEIGHT, &Grid, &Content);

		CScrollRegionParams GridParams;
		GridParams.m_ScrollUnit = 50.0f;
		GridParams.m_ForceShowScrollbar = true;
		CUIRect GridView = Grid;
		static CScrollRegion s_SkinScroll;
		s_SkinScroll.Begin(&Grid, &GridParams);

		const CSkin *pDefaultSkin = GameClient()->m_Skins.Find("default");
		const float CellWidth = Grid.w / 4.0f;
		for(int RowIndex = 0; RowIndex < SkinRows; RowIndex++)
		{
			CUIRect RowRect;
			Grid.HSplitTop(50.0f, &RowRect, &Grid);
			if(!s_SkinScroll.AddRect(RowRect))
				continue;
			for(int Col = 0; Col < 4; Col++)
			{
				const int SkinIndex = RowIndex * 4 + Col;
				if(SkinIndex >= (int)vSkins.size())
					break;
				CUIRect Cell;
				RowRect.VSplitLeft(CellWidth, &Cell, &RowRect);

				CSkins::CSkinListEntry &Entry = vSkins[SkinIndex];
				const CSkins::CSkinContainer *pSkinContainer = Entry.SkinContainer();
				const char *pName = pSkinContainer->Name();
				const bool InList = str_in_list(g_Config.m_ClAutoSkinList, ",", pName);

				Entry.RequestLoad();

				const bool Hovered = Ui()->MouseHovered(&Cell);
				if(!s_Dragging && Hovered && Ui()->MouseButtonClicked(0))
				{
					s_Dragging = true;
					s_DragValue = !InList;
				}
				if(s_Dragging && Hovered && Ui()->MouseButton(0) && InList != s_DragValue)
				{
					AutoSkinListToggle(pName);
				}

				if(InList)
					Cell.Draw(ColorRGBA(0.4f, 0.9f, 0.4f, 0.12f), IGraphics::CORNER_ALL, 5.0f);

				const CSkin *pSkin = pSkinContainer->State() == CSkins::CSkinContainer::EState::LOADED ? pSkinContainer->Skin().get() : pDefaultSkin;
				CUIRect TeeRect, NameRect;
				Cell.VSplitLeft(44.0f, &TeeRect, &NameRect);
				if(pSkin != nullptr)
				{
					CTeeRenderInfo Info;
					Info.Apply(pSkin);
					Info.ApplyColors(false, 0, 0);
					Info.m_Size = 40.0f;
					RenderTools()->RenderIdleTeeAtCenter(&Info, vec2(TeeRect.x + TeeRect.w / 2.0f, TeeRect.y + TeeRect.h / 2.0f));
				}

				SLabelProperties Props;
				Props.m_MaxWidth = NameRect.w - 5.0f;
				TextRender()->TextColor(InList ? ColorRGBA(0.6f, 1.0f, 0.6f, 1.0f) : ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
				Ui()->DoLabel(&NameRect, pName, 12.0f, TEXTALIGN_ML, Props);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
		}
		// 滚轮要放在 End() 之前：这时 m_ContentSize 才算出来，ScrollRelativeDirect 才能正确 clamp
		if(Ui()->MouseHovered(&GridView))
		{
			if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_UP))
				s_SkinScroll.ScrollRelativeDirect(vec2(0.0f, -100.0f));
			else if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_DOWN))
				s_SkinScroll.ScrollRelativeDirect(vec2(0.0f, 100.0f));
		}
		s_SkinScroll.End();

		// 松开鼠标就结束这次拖动
		if(!Ui()->MouseButton(0))
			s_Dragging = false;
	});

	// ---- 卡片：自动化 · 锤击复制 ----
	{
		const float HammerHeight = (5.0f + 20.0f) * 2.0f;
		DrawCard("复制", HammerHeight, [&](CUIRect Content) {
			CUIRect Row;
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoSkinCopy, "锤击别人时复制他的皮肤", g_Config.m_ClAutoSkinCopy, &Row))
				g_Config.m_ClAutoSkinCopy ^= 1;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
		});
	}

	}
	if(s_Tab == 1)
	{
		Accent = aTabColors[1];

	// ---- 卡片 2：玩家同步 ----
	const float PLAYER_VIEW_HEIGHT = 160.0f;
	// 高度按实际控件累加，避免子元素超出卡片被裁掉
	float PlayerCardHeight = 5.0f + 20.0f; // 总开关
	if(g_Config.m_ClPlayerSyncMaster)
	{
		PlayerCardHeight += 20.0f + 5.0f + 24.0f; // 目标行 + 间距 + 选择玩家按钮
		if(s_ShowPlayerPicker)
			PlayerCardHeight += 4.0f + 20.0f + 4.0f + PLAYER_VIEW_HEIGHT;   // 间距 + 搜索框 + 间距 + 列表
		PlayerCardHeight += 5.0f + 20.0f; // 皮肤
		PlayerCardHeight += 5.0f + 20.0f; // 颜色
		PlayerCardHeight += 5.0f + 20.0f; // 表情
		PlayerCardHeight += 5.0f + 20.0f; // 复读聊天
		PlayerCardHeight += 5.0f + 20.0f; // 反向复读
		PlayerCardHeight += 5.0f + 20.0f; // 动作镜像总开关
		if(g_Config.m_ClActionMirror)
		{
			PlayerCardHeight += 3.0f + 16.0f; // 提示
			PlayerCardHeight += 5.0f + 20.0f; // 移动
			PlayerCardHeight += 5.0f + 20.0f; // 跳跃
			PlayerCardHeight += 5.0f + 20.0f; // 钩子
			PlayerCardHeight += 5.0f + 20.0f; // 开火
			PlayerCardHeight += 5.0f + 20.0f; // 武器
			PlayerCardHeight += 5.0f + 20.0f; // 瞄准
			PlayerCardHeight += 5.0f + 20.0f; // 精确模式
			PlayerCardHeight += 5.0f + 20.0f; // 预读
			PlayerCardHeight += 5.0f + 20.0f; // 延迟
		}
		PlayerCardHeight += 5.0f + 20.0f; // 动作提示
		PlayerCardHeight += 5.0f + 20.0f; // 影子回放
	}
	else
	{
		PlayerCardHeight += 3.0f + 16.0f; // 已停用提示
	}

	DrawCard("同步", PlayerCardHeight, [&](CUIRect Content) {
		CUIRect Row, List;
		char aBuf[160];

		// ---- 总开关：一键停用所有同步功能 ----
		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClPlayerSyncMaster, "总开关（关闭后所有同步功能失效）", g_Config.m_ClPlayerSyncMaster, &Row))
		{
			g_Config.m_ClPlayerSyncMaster ^= 1;
		}

		if(!g_Config.m_ClPlayerSyncMaster)
		{
			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
			Ui()->DoLabel(&Row, "已停用：皮肤/颜色/表情、动作镜像、动作提示、影子回放全部不生效", 11.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			return;
		}

		// ---- 目标玩家选择放在最上面，方便随时看到和切换 ----
		Content.HSplitTop(20.0f, &Row, &Content);
		str_format(aBuf, sizeof(aBuf), "目标：%s", g_Config.m_ClPlayerSyncName[0] != '\0' ? g_Config.m_ClPlayerSyncName : "（未选择）");
		Ui()->DoLabel(&Row, aBuf, 14.0f, TEXTALIGN_ML);

		// 下拉按钮：选玩家
		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(24.0f, &Row, &Content);
		str_format(aBuf, sizeof(aBuf), "选择玩家（局内 %d 人）%s", (int)vPlayerIds.size(), s_ShowPlayerPicker ? "  ▲" : "  ▼");
		static CButtonContainer s_PlayerPickerButton;
		if(DoButton_Menu(&s_PlayerPickerButton, aBuf, 0, &Row))
		{
			s_ShowPlayerPicker = !s_ShowPlayerPicker;
		}

		if(s_ShowPlayerPicker)
		{
			Content.HSplitTop(4.0f, nullptr, &Content);

			// 搜索框：按名字过滤下面的玩家列表
			Content.HSplitTop(20.0f, &Row, &Content);
			// 必须给 CLineInput 一个真实缓冲区：默认构造的 m_pStr 是 nullptr，
			// 直接 GetString() 再取 [0] 会空指针崩溃（点开选择器就崩）。
			static char s_aPlayerSearch[64] = "";
			static CLineInput s_PlayerSearchInput(s_aPlayerSearch, sizeof(s_aPlayerSearch));
			Ui()->DoEditBox_Search(&s_PlayerSearchInput, &Row, 12.0f, !Ui()->IsPopupOpen() && !GameClient()->m_GameConsole.IsActive());
			Content.HSplitTop(4.0f, nullptr, &Content);

			// 必须把 List 从 Content 里分割出来并推进 Content，
			// 否则后面的控件会画在列表上面（互相重叠）。
			Content.HSplitTop(PLAYER_VIEW_HEIGHT, &List, &Content);

			const char *pSearch = s_PlayerSearchInput.GetString();
			if(pSearch == nullptr)
				pSearch = "";

			// 先算出过滤后的可见列表，键盘导航和绘制都用这一份
			std::vector<int> vShown;
			for(int ClientId : vPlayerIds)
			{
				if(pSearch[0] == '\0' || str_utf8_find_nocase(GameClient()->m_aClients[ClientId].m_aName, pSearch) != nullptr)
					vShown.push_back(ClientId);
			}

			// 方向键导航：上下移动高亮，回车确认
			static int s_PickerIndex = 0;
			static float s_PickerScrollDelta = 0.0f;
			if(!vShown.empty())
			{
				s_PickerIndex = std::clamp(s_PickerIndex, 0, (int)vShown.size() - 1);
				if(Ui()->ConsumeHotkey(CUi::HOTKEY_DOWN))
				{
					if(s_PickerIndex + 1 < (int)vShown.size())
					{
						s_PickerIndex++;
						s_PickerScrollDelta += 18.0f;
					}
				}
				else if(Ui()->ConsumeHotkey(CUi::HOTKEY_UP))
				{
					if(s_PickerIndex > 0)
					{
						s_PickerIndex--;
						s_PickerScrollDelta -= 18.0f;
					}
				}
				if(Ui()->ConsumeHotkey(CUi::HOTKEY_ENTER))
				{
					str_copy(g_Config.m_ClPlayerSyncName, GameClient()->m_aClients[vShown[s_PickerIndex]].m_aName);
					s_ShowPlayerPicker = false;
				}
			}

			if(vPlayerIds.empty())
			{
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&List, "进入服务器后这里会列出局内玩家", 12.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
			else if(vShown.empty())
			{
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&List, "没有匹配的玩家", 12.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
			else
			{
				CScrollRegionParams ListParams;
				ListParams.m_ScrollUnit = 18.0f * 3.0f;
				ListParams.m_ForceShowScrollbar = true;
				CUIRect ListView = List;
				static CScrollRegion s_PlayerScroll;
				s_PlayerScroll.Begin(&List, &ListParams);
				if(s_PickerScrollDelta != 0.0f)
				{
					s_PlayerScroll.ScrollRelativeDirect(vec2(0.0f, s_PickerScrollDelta));
					s_PickerScrollDelta = 0.0f;
				}
				for(size_t i = 0; i < vShown.size(); i++)
				{
					const int ClientId = vShown[i];
					const CGameClient::CClientData &ClientData = GameClient()->m_aClients[ClientId];
					CUIRect RowRect;
					List.HSplitTop(18.0f, &RowRect, &List);
					if(!s_PlayerScroll.AddRect(RowRect))
						continue;
					const bool Selected = str_comp_nocase(ClientData.m_aName, g_Config.m_ClPlayerSyncName) == 0;
					const bool Highlighted = (int)i == s_PickerIndex;
					if(Highlighted)
						RowRect.Draw(ColorRGBA(0.4f, 0.7f, 1.0f, 0.18f), IGraphics::CORNER_ALL, 5.0f);
					if(Selected)
						RowRect.Draw(ColorRGBA(0.4f, 0.9f, 0.4f, 0.15f), IGraphics::CORNER_ALL, 5.0f);
					if(Ui()->DoButtonLogic(&ClientData, Selected, &RowRect, BUTTONFLAG_LEFT))
					{
						s_PickerIndex = (int)i;
						if(Selected)
						{
							// 再点一次同一个玩家 = 取消选择
							g_Config.m_ClPlayerSyncName[0] = '\0';
						}
						else
						{
							str_copy(g_Config.m_ClPlayerSyncName, ClientData.m_aName);
						}
					}
					CUIRect NameRect;
					RowRect.VMargin(4.0f, &NameRect);
					TextRender()->TextColor(Selected ? ColorRGBA(0.6f, 1.0f, 0.6f, 1.0f) : ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f));
					Ui()->DoLabel(&NameRect, ClientData.m_aName, 12.0f, TEXTALIGN_ML);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}
				if(Ui()->MouseHovered(&ListView))
				{
					if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_UP))
						s_PlayerScroll.ScrollRelativeDirect(vec2(0.0f, -72.0f));
					else if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_DOWN))
						s_PlayerScroll.ScrollRelativeDirect(vec2(0.0f, 72.0f));
				}
				s_PlayerScroll.End();
			}
		}

		// ---- 皮肤 / 颜色 / 表情 ----
		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClPlayerSyncEnabled, "启用（复制选中玩家的皮肤）", g_Config.m_ClPlayerSyncEnabled, &Row))
		{
			g_Config.m_ClPlayerSyncEnabled ^= 1;
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClPlayerSyncColors, "连颜色一起同步", g_Config.m_ClPlayerSyncColors, &Row))
		{
			g_Config.m_ClPlayerSyncColors ^= 1;
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClPlayerSyncEmote, "同步表情", g_Config.m_ClPlayerSyncEmote, &Row))
		{
			g_Config.m_ClPlayerSyncEmote ^= 1;
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClActionMirrorChat, "复读聊天（他说什么我也发什么）", g_Config.m_ClActionMirrorChat, &Row))
		{
			g_Config.m_ClActionMirrorChat ^= 1;
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClActionMirrorChatReverse, "反向复读（你好 → 好你）", g_Config.m_ClActionMirrorChatReverse, &Row))
		{
			g_Config.m_ClActionMirrorChatReverse ^= 1;
		}

		// ---- 动作镜像 ----
		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClActionMirror, "动作镜像（他做什么你就做什么）", g_Config.m_ClActionMirror, &Row))
		{
			g_Config.m_ClActionMirror ^= 1;
		}

		// 只有开启总开关后才显示细分选项，避免卡片过长
		if(g_Config.m_ClActionMirror)
		{
			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			TextRender()->TextColor(0.6f, 0.7f, 1.0f, 1.0f);
			Ui()->DoLabel(&Row, "需要服务器开启 PreInput 转发，否则只有皮肤/表情同步生效", 11.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorMove, "镜像移动（左右方向）", g_Config.m_ClActionMirrorMove, &Row))
			{
				g_Config.m_ClActionMirrorMove ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorJump, "镜像跳跃", g_Config.m_ClActionMirrorJump, &Row))
			{
				g_Config.m_ClActionMirrorJump ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorHook, "镜像钩子", g_Config.m_ClActionMirrorHook, &Row))
			{
				g_Config.m_ClActionMirrorHook ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorFire, "镜像开火", g_Config.m_ClActionMirrorFire, &Row))
			{
				g_Config.m_ClActionMirrorFire ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorWeapon, "镜像武器切换", g_Config.m_ClActionMirrorWeapon, &Row))
			{
				g_Config.m_ClActionMirrorWeapon ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorAim, "镜像瞄准方向", g_Config.m_ClActionMirrorAim, &Row))
			{
				g_Config.m_ClActionMirrorAim ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClActionMirrorExact, "精确模式（照抄服务器提前转发的输入，延迟≈0）", g_Config.m_ClActionMirrorExact, &Row))
			{
				g_Config.m_ClActionMirrorExact ^= 1;
			}
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			char aAheadBuf[96];
			str_format(aAheadBuf, sizeof(aAheadBuf), "预读（用 %d tick 之后的输入，约 %.0fms）", g_Config.m_ClActionMirrorAhead, (float)g_Config.m_ClActionMirrorAhead * 1000.0f / 50.0f);
			Ui()->DoLabel(&Row, aAheadBuf, 12.0f, TEXTALIGN_ML);
			CUIRect AheadSlider = Row;
			AheadSlider.x += 300.0f;
			AheadSlider.w -= 300.0f;
			static int s_AheadSliderId = 0;
			float AheadVal = (float)g_Config.m_ClActionMirrorAhead / 4.0f;
			AheadVal = Ui()->DoScrollbarH(&s_AheadSliderId, &AheadSlider, AheadVal);
			g_Config.m_ClActionMirrorAhead = std::clamp(round_to_int(AheadVal * 4.0f), 0, 4);
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			char aDelayBuf[80];
			str_format(aDelayBuf, sizeof(aDelayBuf), "镜像延迟（%d tick，约 %.0fms）", g_Config.m_ClActionMirrorDelay, (float)g_Config.m_ClActionMirrorDelay * 1000.0f / 50.0f);
			Ui()->DoLabel(&Row, aDelayBuf, 12.0f, TEXTALIGN_ML);
			CUIRect SliderArea = Row;
			SliderArea.x += 240.0f;
			SliderArea.w -= 240.0f;
			static int s_DelaySliderId = 0;
			float ScrollVal = (float)g_Config.m_ClActionMirrorDelay / 10.0f;
			ScrollVal = Ui()->DoScrollbarH(&s_DelaySliderId, &SliderArea, ScrollVal);
			g_Config.m_ClActionMirrorDelay = std::clamp(round_to_int(ScrollVal * 10.0f), 0, 10);
		}

		// ---- 只读显示类选项 ----
		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClTargetInfoOverlay, "显示动作提示（只显示，不操作）", g_Config.m_ClTargetInfoOverlay, &Row))
		{
			g_Config.m_ClTargetInfoOverlay ^= 1;
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClTargetShadow, "显示影子回放（他 1 秒前的位置）", g_Config.m_ClTargetShadow, &Row))
		{
			g_Config.m_ClTargetShadow ^= 1;
		}
	});

	// ---- 卡片 3：危险避让 ----
	float AvoidCardHeight = 5.0f + 20.0f; // 总开关
	if(g_Config.m_ClAvoidDanger)
	{
		AvoidCardHeight += 3.0f + 16.0f; // 提示
		if(g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror)
			AvoidCardHeight += 3.0f + 16.0f; // 与动作镜像互斥的警告
		AvoidCardHeight += 5.0f + 20.0f; // 死亡
		AvoidCardHeight += 5.0f + 20.0f; // 深冻结
		AvoidCardHeight += 5.0f + 20.0f; // 实时冻结
		AvoidCardHeight += 5.0f + 20.0f; // 浅冻结
		AvoidCardHeight += 5.0f + 20.0f; // 前瞻
		AvoidCardHeight += 5.0f + 20.0f; // 提前量
		AvoidCardHeight += 5.0f + 20.0f; // 强力模式
		if(g_Config.m_ClAvoidDangerStrong)
		{
			AvoidCardHeight += 3.0f + 16.0f; // 强力模式说明
			AvoidCardHeight += 5.0f + 20.0f; // 允许自动松钩
		}
		AvoidCardHeight += 5.0f + 20.0f; // 调试浮层
	}
	AvoidCardHeight += 5.0f + 16.0f; // 说明

	DrawCard("避让", AvoidCardHeight, [&](CUIRect Content) {
		CUIRect Row;

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClAvoidDanger, "自动避让危险水域（只改左右方向）", g_Config.m_ClAvoidDanger, &Row))
		{
			g_Config.m_ClAvoidDanger ^= 1;
		}

		if(g_Config.m_ClAvoidDanger)
		{
			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
			Ui()->DoLabel(&Row, "只在你即将掉进去时才介入，其余时间完全不干扰", 11.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			if(g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror)
			{
				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(1.0f, 0.6f, 0.3f, 1.0f);
				Ui()->DoLabel(&Row, "注意：动作镜像已开启，镜像期间避让不生效（镜像优先）", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerDeath, "避让死亡格", g_Config.m_ClAvoidDangerDeath, &Row))
			{
				g_Config.m_ClAvoidDangerDeath ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerDeepFreeze, "避让深冻结（钩出来也解不开）", g_Config.m_ClAvoidDangerDeepFreeze, &Row))
			{
				g_Config.m_ClAvoidDangerDeepFreeze ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerLiveFreeze, "避让实时冻结（离开自动解冻）", g_Config.m_ClAvoidDangerLiveFreeze, &Row))
			{
				g_Config.m_ClAvoidDangerLiveFreeze ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerFreeze, "避让浅冻结（冻 3 秒）", g_Config.m_ClAvoidDangerFreeze, &Row))
			{
				g_Config.m_ClAvoidDangerFreeze ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			char aLookaheadBuf[96];
			str_format(aLookaheadBuf, sizeof(aLookaheadBuf), "提前量（%d tick，约 %.0fms）", g_Config.m_ClAvoidDangerLookahead, (float)g_Config.m_ClAvoidDangerLookahead * 1000.0f / 50.0f);
			Ui()->DoLabel(&Row, aLookaheadBuf, 12.0f, TEXTALIGN_ML);
			CUIRect SliderArea = Row;
			SliderArea.x += 240.0f;
			SliderArea.w -= 240.0f;
			static int s_AvoidLookaheadSliderId = 0;
			float LookaheadVal = (float)(g_Config.m_ClAvoidDangerLookahead - 1) / 39.0f;
			LookaheadVal = Ui()->DoScrollbarH(&s_AvoidLookaheadSliderId, &SliderArea, LookaheadVal);
			g_Config.m_ClAvoidDangerLookahead = std::clamp(round_to_int(LookaheadVal * 39.0f) + 1, 1, 40);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			char aMarginBuf[96];
			str_format(aMarginBuf, sizeof(aMarginBuf), "提前量（离水 %d 单位就开始躲，0 = 只挡真会撞的）", g_Config.m_ClAvoidDangerMargin);
			Ui()->DoLabel(&Row, aMarginBuf, 12.0f, TEXTALIGN_ML);
			CUIRect MarginArea = Row;
			MarginArea.x += 340.0f;
			MarginArea.w -= 340.0f;
			static int s_AvoidMarginSliderId = 0;
			float MarginVal = (float)g_Config.m_ClAvoidDangerMargin / 16.0f;
			MarginVal = Ui()->DoScrollbarH(&s_AvoidMarginSliderId, &MarginArea, MarginVal);
			g_Config.m_ClAvoidDangerMargin = std::clamp(round_to_int(MarginVal * 16.0f), 0, 16);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerStrong, "强力模式（钩住时也生效）", g_Config.m_ClAvoidDangerStrong, &Row))
			{
				g_Config.m_ClAvoidDangerStrong ^= 1;
			}

			if(g_Config.m_ClAvoidDangerStrong)
			{
				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.6f, 0.7f, 1.0f, 1.0f);
				Ui()->DoLabel(&Row, "关掉只影响钩住时是否生效，不改变避让强度", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerReleaseHook, "钩子会把你拽进去时自动松钩", g_Config.m_ClAvoidDangerReleaseHook, &Row))
				{
					g_Config.m_ClAvoidDangerReleaseHook ^= 1;
				}
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAvoidDangerDebug, "显示判定浮层（排查用）", g_Config.m_ClAvoidDangerDebug, &Row))
			{
				g_Config.m_ClAvoidDangerDebug ^= 1;
			}
		}

		Content.HSplitTop(5.0f, nullptr, &Content);
		Content.HSplitTop(16.0f, &Row, &Content);
		TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
		Ui()->DoLabel(&Row, "跳跃可以越过危险区，不会误判", 11.0f, TEXTALIGN_ML);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	});

	// ---- 卡片：站头辅助 ----
	{
		float HeadHeight = (5.0f + 20.0f) * 2.0f; // 站头 + 顶人
		if(g_Config.m_ClAutoHeadStack)
		{
			HeadHeight += 5.0f + 20.0f; // 强力模式
			if(g_Config.m_ClAutoHeadStackStrong)
				HeadHeight += 3.0f + 16.0f; // 说明
			HeadHeight += (3.0f + 16.0f) * 2.0f; // 两行提示
		}

		DrawCard("站头", HeadHeight, [&](CUIRect Content) {
			CUIRect Row;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoHeadStack, "自动站在别人头上（保持左右平衡）", g_Config.m_ClAutoHeadStack, &Row))
			{
				g_Config.m_ClAutoHeadStack ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoBump, "把头顶上的人顶起来（让对方站到自己头上）", g_Config.m_ClAutoBump, &Row))
			{
				g_Config.m_ClAutoBump ^= 1;
			}

			if(g_Config.m_ClAutoHeadStack)
			{
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClAutoHeadStackStrong, "强力模式（他动我也跟着动）", g_Config.m_ClAutoHeadStackStrong, &Row))
				{
					g_Config.m_ClAutoHeadStackStrong ^= 1;
				}

				if(g_Config.m_ClAutoHeadStackStrong)
				{
					Content.HSplitTop(3.0f, nullptr, &Content);
					Content.HSplitTop(16.0f, &Row, &Content);
					TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
					Ui()->DoLabel(&Row, "空中最高 5 单位/tick，对方全速跑动时只能尽量跟随", 11.0f, TEXTALIGN_ML);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&Row, "优先站「玩家同步」选中的玩家，他不在脚下就自动找最近的人", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(1.0f, 0.6f, 0.3f, 1.0f);
				Ui()->DoLabel(&Row, "只在头顶这一带接管方向键，其他时候完全不干预", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
		});
	}

	}
	if(s_Tab == 2)
	{
		Accent = aTabColors[2];

	// ---- 卡片：自动化 · 表情 ----
	{
		const float EmoteHeight = (5.0f + 20.0f + 4.0f + 22.0f) * 3.0f;
		static CButtonContainer s_aRandomBtn[3];
		static CButtonContainer s_aPrevBtn[3];
		static CButtonContainer s_aNextBtn[3];
		DrawCard("表情", EmoteHeight, [&](CUIRect Content) {
			CUIRect Row, Left, Right;

			struct SEmoteRow
			{
				int *pMode;
				int *pId;
				const char *pName;
			};
			SEmoteRow aRows[] = {
				{&g_Config.m_ClAutoEmoteHooked, &g_Config.m_ClAutoEmoteHookedId, "被勾住时发表情"},
				{&g_Config.m_ClAutoEmoteHammered, &g_Config.m_ClAutoEmoteHammeredId, "被锤击时发表情"},
				{&g_Config.m_ClAutoEmoteWater, &g_Config.m_ClAutoEmoteWaterId, "掉到水里时发表情"},
			};
			for(int i = 0; i < 3; i++)
			{
				const auto &R = aRows[i];

				// 第一行：勾选框 + 「随机」按钮
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				Row.VSplitRight(70.0f, &Left, &Right);
				if(DoButton_CheckBox(R.pMode, R.pName, *R.pMode != 0, &Left))
					*R.pMode = (*R.pMode != 0) ? 0 : 1;

				const bool bRandom = *R.pId < 0;
				if(DoButton_Menu(&s_aRandomBtn[i], bRandom ? "随机 ✓" : "随机", bRandom ? 1 : 0, &Right))
					*R.pId = bRandom ? 0 : -1; // 关掉随机时回到 1 号表情

				// 第二行：[<] 表情 [>]，按钮与上一行等高，表情紧挨按钮
				const int CurEmote = (*R.pId < 0) ? 0 : (*R.pId > 15 ? 15 : *R.pId);
				Content.HSplitTop(4.0f, nullptr, &Content);
				Content.HSplitTop(22.0f, &Row, &Content);
				{
					CUIRect Prev, IconBox, Next;
					Row.VSplitLeft(26.0f, &Prev, &Row);
					Row.VSplitLeft(4.0f, nullptr, &Row);
					Row.VSplitLeft(22.0f, &IconBox, &Row);
					Row.VSplitLeft(4.0f, nullptr, &Row);
					Row.VSplitLeft(26.0f, &Next, &Row);

					if(DoButton_Menu(&s_aPrevBtn[i], "<", 0, &Prev))
						*R.pId = (CurEmote <= 0) ? 15 : (CurEmote - 1);

					if(*R.pId < 0)
						Ui()->DoLabel(&IconBox, "?", 16.0f, TEXTALIGN_MC);
					else
					{
						Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[CurEmote]);
						Graphics()->QuadsBegin();
						IGraphics::CQuadItem Quad(IconBox.x, IconBox.y + IconBox.h, IconBox.w, IconBox.h);
						Graphics()->QuadsDraw(&Quad, 1);
						Graphics()->QuadsEnd();
					}

					if(DoButton_Menu(&s_aNextBtn[i], ">", 0, &Next))
						*R.pId = (CurEmote >= 15) ? 0 : (CurEmote + 1);

					if(*R.pId < 0)
						Ui()->DoLabel(&Row, "随机发送", 14.0f, TEXTALIGN_ML);
				}
			}
		});
	}

	// ---- 卡片：自动化 · 长按与聊天 ----
	{
		const float ChatHeight = (5.0f + 20.0f) * 9.0f;
		static char s_aKeywordBuf[64];
		static char s_aReplyBuf[128];
		static char s_aGreetBuf[128];
		static bool s_InitInputs = false;
		if(!s_InitInputs)
		{
			str_copy(s_aKeywordBuf, g_Config.m_ClAutoChatKeyword);
			str_copy(s_aReplyBuf, g_Config.m_ClAutoChatReply);
			str_copy(s_aGreetBuf, g_Config.m_ClAutoGreetText);
			s_InitInputs = true;
		}
		static CLineInput s_KeywordInput(s_aKeywordBuf, sizeof(s_aKeywordBuf));
		static CLineInput s_ReplyInput(s_aReplyBuf, sizeof(s_aReplyBuf));
		static CLineInput s_GreetInput(s_aGreetBuf, sizeof(s_aGreetBuf));

		DrawCard("聊天", ChatHeight, [&](CUIRect Content) {
			CUIRect Row;
			static CButtonContainer s_ShiftRandomBtn;
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			{
				CUIRect Left, Right;
				Row.VSplitRight(70.0f, &Left, &Right);
				if(DoButton_CheckBox(&g_Config.m_ClAutoEmoteShift, "长按 LeftShift 一直发表情", g_Config.m_ClAutoEmoteShift, &Left))
					g_Config.m_ClAutoEmoteShift ^= 1;
				const bool bRandom = g_Config.m_ClAutoEmoteShiftId < 0;
				if(DoButton_Menu(&s_ShiftRandomBtn, bRandom ? "随机 ✓" : "随机", bRandom ? 1 : 0, &Right))
					g_Config.m_ClAutoEmoteShiftId = bRandom ? 0 : -1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoLabel(&Row, "表情来源：按住 Shift 打开轮盘，悬停在哪个就连续发哪个", 14.0f, TEXTALIGN_ML);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClAutoEmoteShiftInterval, &g_Config.m_ClAutoEmoteShiftInterval, &Row, "间隔", 30, 2000, &CUi::ms_LinearScrollbarScale, 0u, " ms");

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClAutoEmoteShiftDelay, &g_Config.m_ClAutoEmoteShiftDelay, &Row, "开头发送延迟", 0, 3000, &CUi::ms_LinearScrollbarScale, 0u, " ms");

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoChatEnable, "聊天关键词自动回复", g_Config.m_ClAutoChatEnable, &Row))
				g_Config.m_ClAutoChatEnable ^= 1;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			CUIRect KeyLabel, KeyBox;
			Row.VSplitLeft(64.0f, &KeyLabel, &KeyBox);
			Ui()->DoLabel(&KeyLabel, "关键词", 11.0f, TEXTALIGN_ML);
			Ui()->DoClearableEditBox(&s_KeywordInput, &KeyBox, 11.0f);
			str_copy(g_Config.m_ClAutoChatKeyword, s_KeywordInput.GetString(), sizeof(g_Config.m_ClAutoChatKeyword));

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			CUIRect ReplyLabel, ReplyBox;
			Row.VSplitLeft(64.0f, &ReplyLabel, &ReplyBox);
			Ui()->DoLabel(&ReplyLabel, "回复", 11.0f, TEXTALIGN_ML);
			Ui()->DoClearableEditBox(&s_ReplyInput, &ReplyBox, 11.0f);
			str_copy(g_Config.m_ClAutoChatReply, s_ReplyInput.GetString(), sizeof(g_Config.m_ClAutoChatReply));

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoGreetFriend, "爱心好友进服自动问好", g_Config.m_ClAutoGreetFriend, &Row))
				g_Config.m_ClAutoGreetFriend ^= 1;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			CUIRect GreetLabel, GreetBox;
			Row.VSplitLeft(64.0f, &GreetLabel, &GreetBox);
			Ui()->DoLabel(&GreetLabel, "问候语", 11.0f, TEXTALIGN_ML);
			Ui()->DoClearableEditBox(&s_GreetInput, &GreetBox, 11.0f);
			str_copy(g_Config.m_ClAutoGreetText, s_GreetInput.GetString(), sizeof(g_Config.m_ClAutoGreetText));
		});
	}
	}
	if(s_Tab == 3)
	{
		Accent = aTabColors[3];

	// ---- 卡片：网络与预测（延迟补偿 + 平滑预测合并） ----
	{
		// 6 行延迟补偿 + 1 行分隔 + 4 行平滑预测
		const float NetCardHeight = (5.0f + 20.0f) * 10.0f + (3.0f + 16.0f);
		DrawCard("网络", NetCardHeight, [&](CUIRect Content) {
			CUIRect Row;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClPredictionMargin, &g_Config.m_ClPredictionMargin, &Row, "预测量", 1, 300, &CUi::ms_LinearScrollbarScale, 0u, " ms");

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClFreezeNoPredict, "冻结时禁用预测和延迟补偿", g_Config.m_ClFreezeNoPredict, &Row))
			{
				g_Config.m_ClFreezeNoPredict ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClPredictionMarginFreeze, &g_Config.m_ClPredictionMarginFreeze, &Row, "冻结时预测量", 1, 300, &CUi::ms_LinearScrollbarScale, 0u, " ms");

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClAntiPingLimit, &g_Config.m_ClAntiPingLimit, &Row, "延迟", 0, 500, &CUi::ms_LinearScrollbarScale, 0u, " ms");

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAntiPingPlayersFreeze, "被冻结时不预测其他玩家", g_Config.m_ClAntiPingPlayersFreeze, &Row))
			{
				g_Config.m_ClAntiPingPlayersFreeze ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClFreezeMarginAdjust, "调整冻结时的预测量", g_Config.m_ClFreezeMarginAdjust, &Row))
			{
				g_Config.m_ClFreezeMarginAdjust ^= 1;
			}

			// 分隔线
			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			Row.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.12f), IGraphics::CORNER_ALL, 2.0f);
			TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
			Ui()->DoLabel(&Row, "平滑预测", 11.0f, TEXTALIGN_MC);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAntiPingSmooth, "使用新的平滑算法", g_Config.m_ClAntiPingSmooth, &Row))
			{
				g_Config.m_ClAntiPingSmooth ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAntiPingAggressive, "在稳定方向下启用积极预测", g_Config.m_ClAntiPingAggressive, &Row))
			{
				g_Config.m_ClAntiPingAggressive ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAntiPingJitter, "延长网络波动判断时间", g_Config.m_ClAntiPingJitter, &Row))
			{
				g_Config.m_ClAntiPingJitter ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClAntiPingUncertainty, &g_Config.m_ClAntiPingUncertainty, &Row, "不确定性", 50, 300, &CUi::ms_LinearScrollbarScale, 0u, " %");
		});
	}

	// ---- 卡片：运动拖尾（单独一张，不和娱乐功能混在一起） ----
	{
		const float TrailCardHeight = (5.0f + 20.0f) * 5.0f + 25.0f;
		DrawCard("拖尾", TrailCardHeight, [&](CUIRect Content) {
			CUIRect Row;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClShowTrail, "启用（自己身后的锥形拖尾）", g_Config.m_ClShowTrail, &Row))
			{
				g_Config.m_ClShowTrail ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClShowTrailLength, &g_Config.m_ClShowTrailLength, &Row, "长度", 0, 100);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClShowTrailWidth, &g_Config.m_ClShowTrailWidth, &Row, "宽度", 4, 64);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClShowTrailFade, &g_Config.m_ClShowTrailFade, &Row, "消失速度", 0, 100);

			static CButtonContainer s_TrailColorButton;
			DoLine_ColorPicker(&s_TrailColorButton, 20.0f, 14.0f, 5.0f, &Content, "颜色", &g_Config.m_ClShowTrailColor, color_cast<ColorRGBA>(ColorHSLA((unsigned)8903078, false)), false);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClShowTrailRainbow, "彩色（彩虹渐变，会覆盖上面的颜色）", g_Config.m_ClShowTrailRainbow, &Row))
			{
				g_Config.m_ClShowTrailRainbow ^= 1;
			}
		});
	}

	// ---- 卡片：画面效果 ----
	{
		const float VisualHeight = (5.0f + 20.0f) * 3.0f;
		DrawCard("画面", VisualHeight, [&](CUIRect Content) {
			CUIRect Row;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			Ui()->DoScrollbarOption(&g_Config.m_ClOverlayEntities, &g_Config.m_ClOverlayEntities, &Row, "实体层强度", 0, 100);

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClSharpTees, "人物贴图锐化（重启生效）", g_Config.m_ClSharpTees, &Row))
			{
				g_Config.m_ClSharpTees ^= 1;
			}

			// 常驻表情：开关。开之前先用表情轮盘选一个，之后就一直显示那个。
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			static const char *s_apEmoteNames[] = {"省略", "感叹", "爱心", "汗滴", "点点", "音符", "抱歉", "幽灵", "寿司", "番茄酱", "恶魔", "震惊", "睡觉", "无语", "眼睛", "问号"};
			int EmoteIdx = (int)g_Config.m_ClEmoteHoldId;
			if(EmoteIdx < 0 || EmoteIdx > 15)
				EmoteIdx = 2;
			char aEmoteLabel[96];
			str_format(aEmoteLabel, sizeof(aEmoteLabel), "常驻表情（轮盘选中：%s）", s_apEmoteNames[EmoteIdx]);
			if(DoButton_CheckBox(&g_Config.m_ClEmoteHold, aEmoteLabel, g_Config.m_ClEmoteHold, &Row))
			{
				g_Config.m_ClEmoteHold ^= 1;
			}
		});
	}

	// ---- 卡片：界面显示（灵动岛相关的都挪到「灵动岛」分类了） ----
	{
		const float UiHeight = (5.0f + 20.0f) * 2.0f;
		DrawCard("界面", UiHeight, [&](CUIRect Content) {
			CUIRect Row;

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClShowPlayerRow, "顶部玩家行（落水变灰）", g_Config.m_ClShowPlayerRow, &Row))
			{
				g_Config.m_ClShowPlayerRow ^= 1;
			}

			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClShowNetStats, "网络诊断（左上角收发 / 预测 / 延迟）", g_Config.m_ClShowNetStats, &Row))
			{
				g_Config.m_ClShowNetStats ^= 1;
			}
		});
	}


	// 显示分类到此结束，下面的按键分类是独立的一页
	}
	if(s_Tab == 5)
	{
		Accent = aTabColors[5];

		// ---- 卡片：灵动岛本体 ----
		{
			const float IslandHeight = (5.0f + 20.0f) * 4.0f + (5.0f + 22.0f) + 20.0f + 20.0f + 3.0f + 16.0f;
			static bool s_WaitingIslandKey = false;
			static CButtonContainer s_IslandGlowColorButton;
			DrawCard("灵动岛", IslandHeight, [&](CUIRect Content) {
				CUIRect Row;

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClDynamicIsland, "启用（常驻顶部，接管时间 / 延迟 / FPS 显示）", g_Config.m_ClDynamicIsland, &Row))
				{
					g_Config.m_ClDynamicIsland ^= 1;
				}

				// 快捷键：和「按键」页同一种绑定条（标签在左，右侧灰按钮点击改键，× 解绑）
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(22.0f, &Row, &Content);
				{
					CUIRect NameRect, BtnRect, ClearRect;
					Row.VSplitRight(178.0f, &NameRect, &BtnRect);
					BtnRect.VSplitRight(24.0f, &BtnRect, &ClearRect);
					BtnRect.VSplitRight(5.0f, &BtnRect, nullptr);
					Ui()->DoLabel(&NameRect, "开关键", 13.0f, TEXTALIGN_ML);

					static CButtonContainer s_IslandKeyButton;
					static CButtonContainer s_IslandKeyClearButton;
					const int K = g_Config.m_ClDynamicIslandKey;
					const bool Bound = K > KEY_FIRST && K < KEY_MOUSE_1;
					char aBtnLabel[96];
					if(s_WaitingIslandKey)
						str_copy(aBtnLabel, "按下按键…（Esc 取消）", sizeof(aBtnLabel));
					else if(Bound)
						{
						BindKeyLabel(aBtnLabel, sizeof(aBtnLabel), K);
						str_append(aBtnLabel, "（点击改键）", sizeof(aBtnLabel));
						}
					else
						str_copy(aBtnLabel, "未绑定（点击设置）", sizeof(aBtnLabel));

					if(DoButton_Menu(&s_IslandKeyButton, aBtnLabel, s_WaitingIslandKey ? 1 : 0, &BtnRect))
					{
						s_WaitingIslandKey = !s_WaitingIslandKey;
					}

					// 已绑定时右侧出现 ×，点一下直接解绑
					if(Bound && !s_WaitingIslandKey)
					{
						const bool Hovered = Ui()->MouseHovered(&ClearRect);
						if(Ui()->DoButtonLogic(&s_IslandKeyClearButton, 0, &ClearRect, BUTTONFLAG_LEFT))
						{
							g_Config.m_ClDynamicIslandKey = 0;
							s_WaitingIslandKey = false;
						}
						ClearRect.Draw(ColorRGBA(1.0f, 0.42f, 0.42f, Hovered ? 0.34f : 0.18f), IGraphics::CORNER_ALL, 5.0f);
						TextRender()->TextColor(1.0f, 0.86f, 0.86f, Hovered ? 1.0f : 0.85f);
						Ui()->DoLabel(&ClearRect, "×", 15.0f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
					}

					if(s_WaitingIslandKey)
					{
						for(int KeyId = KEY_FIRST; KeyId < KEY_LAST; KeyId++)
						{
							if(!Input()->KeyIsPressed(KeyId))
								continue;
							// 鼠标(291-303) / 手柄(304+) 键一律不收：和游戏操作打架，误触会一直弹岛屿
							if(KeyId >= KEY_MOUSE_1)
								continue;
							if(KeyId == KEY_ESCAPE)
								s_WaitingIslandKey = false;
							else if(KeyId == KEY_BACKSPACE)
							{
								g_Config.m_ClDynamicIslandKey = 0;
								s_WaitingIslandKey = false;
							}
							else
							{
								g_Config.m_ClDynamicIslandKey = KeyId;
								s_WaitingIslandKey = false;
							}
							break;
						}
					}
				}

				// 正在播放
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClIslandNowPlaying, "显示正在播放（歌名 / 歌手 / 进度）", g_Config.m_ClIslandNowPlaying, &Row))
				{
					g_Config.m_ClIslandNowPlaying ^= 1;
				}

				// 呼吸灯：岛外圈那层随节奏明暗的光晕
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClIslandGlow, "呼吸灯（岛外一圈缓慢明暗的光晕）", g_Config.m_ClIslandGlow, &Row))
				{
					g_Config.m_ClIslandGlow ^= 1;
				}

				if(g_Config.m_ClIslandGlow)
				{
					DoLine_ColorPicker(&s_IslandGlowColorButton, 20.0f, 14.0f, 5.0f, &Content, "呼吸灯颜色", &g_Config.m_ClIslandGlowColor, color_cast<ColorRGBA>(ColorHSLA((unsigned)11785983, false)), false);
					// 光晕厚薄/亮度：0 看不见，100 最亮最宽（层数不变，不影响帧率）
					Content.HSplitTop(5.0f, nullptr, &Content);
					Content.HSplitTop(20.0f, &Row, &Content);
					Ui()->DoScrollbarOption(&g_Config.m_ClIslandGlowStrength, &g_Config.m_ClIslandGlowStrength, &Row, "呼吸灯强度", 0, 100, &CUi::ms_LinearScrollbarScale, 0u, "%");
				}
				else
				{
					Content.HSplitTop(20.0f, nullptr, &Content);
					Content.HSplitTop(20.0f, nullptr, &Content);
				}

				// 进度偏移
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				Ui()->DoScrollbarOption(&g_Config.m_ClIslandMusicOffsetMs, &g_Config.m_ClIslandMusicOffsetMs, &Row, "进度偏移", -2000, 3000, &CUi::ms_LinearScrollbarScale, 0u, " ms");

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.6f, 0.7f, 1.0f, 1.0f);
				Ui()->DoLabel(&Row, "已替代原生的游戏计时和本地时间，时间统一显示在顶部胶囊", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			});
		}

		// ---- 卡片：歌词 ----
		{
			const float LyricHeight = (5.0f + 20.0f) * 5.0f + 3.0f + 16.0f;
			DrawCard("歌词", LyricHeight, [&](CUIRect Content) {
				CUIRect Row;

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClIslandLyric, "显示歌词（跟随播放进度逐句切换）", g_Config.m_ClIslandLyric, &Row))
				{
					g_Config.m_ClIslandLyric ^= 1;
				}
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				Ui()->DoScrollbarOption(&g_Config.m_ClIslandLyricOffsetMs, &g_Config.m_ClIslandLyricOffsetMs, &Row, "歌词偏移", -5000, 5000, &CUi::ms_LinearScrollbarScale, 0u, " ms");

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClIslandLyricNotice, "每次进游戏后第一次开词时提示校准", g_Config.m_ClIslandLyricNotice, &Row))
				{
					g_Config.m_ClIslandLyricNotice ^= 1;
				}

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClIslandCdpAutorelaunch, "网易云没开调试端口时自动重启", g_Config.m_ClIslandCdpAutorelaunch, &Row))
				{
					g_Config.m_ClIslandCdpAutorelaunch ^= 1;
				}

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClIslandOcr, "OCR 读取播放进度（需播放器页面可见）", g_Config.m_ClIslandOcr, &Row))
				{
					g_Config.m_ClIslandOcr ^= 1;
				}

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.6f, 0.7f, 1.0f, 1.0f);
				Ui()->DoLabel(&Row, "偏移为正 = 下一句更早出现；来源「自动」跟随正在播放的播放器", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			});
		}
	}


	if(s_Tab == 6)
	{
		Accent = aTabColors[6];

		// ---- 开源地址：Gitee / GitHub 两个按钮 ----
		DrawWidePanel(84.0f, [&](CUIRect Content) {
			CUIRect TitleRect, Body;
			Content.HSplitTop(18.0f, &TitleRect, &Body);
			TextRender()->TextColor(0.95f, 0.97f, 1.0f, 1.0f);
			Ui()->DoLabel(&TitleRect, "LF-Client 地址", 14.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			Body.HSplitTop(6.0f, nullptr, &Body);
			CUIRect LinkRow, GiteeRow, GhRow;
			Body.HSplitTop(22.0f, &LinkRow, &Body);
			LinkRow.VSplitMid(&GiteeRow, &GhRow, 10.0f);

			static CButtonContainer s_GiteeButton, s_GitHubButton;

			const bool GiteeHovered = Ui()->MouseHovered(&GiteeRow);
			if(Ui()->DoButtonLogic(&s_GiteeButton, 0, &GiteeRow, BUTTONFLAG_LEFT))
				Client()->ViewLink("https://gitee.com/yangwxk/LF-Client");
			GiteeRow.Draw(ColorRGBA(0.55f, 0.62f, 0.72f, GiteeHovered ? 0.42f : 0.26f), IGraphics::CORNER_ALL, 5.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			Ui()->DoLabel(&GiteeRow, "Gitee（国内）", 11.0f, TEXTALIGN_MC);

			const bool GitHovered = Ui()->MouseHovered(&GhRow);
			if(Ui()->DoButtonLogic(&s_GitHubButton, 0, &GhRow, BUTTONFLAG_LEFT))
				Client()->ViewLink("https://github.com/GuangYaoO/LF-Client");
			GhRow.Draw(ColorRGBA(0.55f, 0.62f, 0.72f, GitHovered ? 0.42f : 0.26f), IGraphics::CORNER_ALL, 5.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			Ui()->DoLabel(&GhRow, "GitHub", 11.0f, TEXTALIGN_MC);
		});

		// ---- 版本更新：只写要点，详情看仓库 Release ----
		struct SChangelog
		{
			const char *pVer;
			const char *apLines[3];
		};
		const SChangelog aLog[] = {
			{"20.3", {"灵动岛音乐播放器：封面 / 逐句歌词 / 进度条（网易云、QQ）", "修复换歌后封面读不到，改走歌曲 id 取值", "设置新增「呼吸灯强度」滑条；去掉热路径上的调试写盘"}},
			{"20.2", {"灵动岛上线：时钟、闯关时间、帧率、在线人数、延迟", "游戏内自动更新（检查、下载、替换）", "104 键 + 鼠标侧键绑定，键位设置改为点击弹窗"}},
			{"20.1", {"设置页改卡片布局，顶部胶囊显示计时与本地时间", "界面细化：滚动、描边、强调色"}},
		};
		const int LogCount = (int)(sizeof(aLog) / sizeof(aLog[0]));

		DrawWidePanel(12.0f + 18.0f + 6.0f + (float)LogCount * 72.0f + 10.0f, [&](CUIRect Content) {
			CUIRect TitleRect, Body;
			Content.HSplitTop(18.0f, &TitleRect, &Body);
			TextRender()->TextColor(1.0f, 0.92f, 0.78f, 1.0f);
			Ui()->DoLabel(&TitleRect, "版本更新", 14.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			Body.HSplitTop(6.0f, nullptr, &Body);
			for(int i = 0; i < LogCount; i++)
			{
				CUIRect Head, Line;
				Body.HSplitTop(16.0f, &Head, &Body);
				// 版本号做个小标签，比纯文字好认
				CUIRect Tag;
				Tag.w = 34.0f;
				Tag.h = 13.0f;
				Tag.x = Head.x;
				Tag.y = Head.y + 1.0f;
				Tag.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.28f), IGraphics::CORNER_ALL, 3.0f);
				TextRender()->TextColor(1.0f, 0.92f, 0.78f, 1.0f);
				Ui()->DoLabel(&Tag, aLog[i].pVer, 10.0f, TEXTALIGN_MC);

				Body.HSplitTop(3.0f, nullptr, &Body);
				for(int j = 0; j < 3; j++)
				{
					if(!aLog[i].apLines[j])
						break;
					Body.HSplitTop(15.0f, &Line, &Body);
					TextRender()->TextColor(0.72f, 0.78f, 0.88f, 1.0f);
					char aLin[256];
					str_format(aLin, sizeof(aLin), "· %s", aLog[i].apLines[j]);
					TextRender()->Text(Line.x + 4.0f, Line.y + 1.0f, 10.0f, aLin, -1.0f);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}
				Body.HSplitTop(8.0f, nullptr, &Body);
			}
		});
	}

	if(s_Tab == 4)
	{
		Accent = aTabColors[4];

		// 点某个键 -> 弹出该键的绑定；弹窗打开时屏蔽下面的按钮，避免一次点击触发两处
		static CButtonContainer s_aKeyCapButtons[6][24];
		static CButtonContainer s_aMouseButtons[5];
			const bool PopupOpen = s_PopupKey >= KEY_FIRST && s_PopupKey < KEY_LAST;

			// ---- 键盘 / 鼠标示意图：标准 104 键全尺寸键盘（含导航区、小键盘）+ 鼠标左右键 / 滚轮 / 两个侧键 ----
			const float KeysPanelH = 12.0f + 18.0f + 6.0f * 18.0f + 16.0f + 10.0f;
			DrawWidePanel(KeysPanelH, [&](CUIRect Content) {
				CUIRect TitleRect, Body;
				Content.HSplitTop(18.0f, &TitleRect, &Body);
				TextRender()->TextColor(0.95f, 0.97f, 1.0f, 1.0f);
				Ui()->DoLabel(&TitleRect, "键盘 / 鼠标（104 键 + 两个侧键）", 14.0f, TEXTALIGN_ML);

				// 「＋ 添加按键」：图上没有的键也能直接新建绑定
				CUIRect AddKeyBtn;
				AddKeyBtn.w = 96.0f;
				AddKeyBtn.h = 17.0f;
				AddKeyBtn.x = TitleRect.x + TitleRect.w - AddKeyBtn.w;
				AddKeyBtn.y = TitleRect.y;
				static CButtonContainer s_AddKeyButton;
				const bool AddKeyHovered = Ui()->MouseHovered(&AddKeyBtn);
				if(!PopupOpen && Ui()->DoButtonLogic(&s_AddKeyButton, 0, &AddKeyBtn, BUTTONFLAG_LEFT))
				{
					s_KeyPickerOpen = true;
					s_KeyPickerScroll = 0;
				}
				AddKeyBtn.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, AddKeyHovered ? 0.40f : 0.24f), IGraphics::CORNER_ALL, 4.0f);
				Ui()->DoLabel(&AddKeyBtn, "＋ 添加按键", 10.0f, TEXTALIGN_MC);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				Body.HSplitTop(5.0f, nullptr, &Body);

				CUIRect KeyArea, MouseArea;
				Body.VSplitRight(92.0f, &KeyArea, &MouseArea);
				KeyArea.VSplitRight(10.0f, &KeyArea, nullptr);

				struct SKeyCap
				{
					const char *m_pLabel;
					int m_Code;
					float m_Units;
				};
				struct SKeyRowDef
				{
					const SKeyCap *m_pCaps;
					int m_Num;
				};
				// 每行总宽 23 个单位：主键区 15 + 间隔 0.5 + 导航区 3 + 间隔 0.5 + 小键盘 4
				static const SKeyCap s_aR0[] = {
					{"ESC", KEY_ESCAPE, 1.6f},
					{"F1", KEY_F1, 0.85f}, {"F2", KEY_F1 + 1, 0.85f}, {"F3", KEY_F1 + 2, 0.85f}, {"F4", KEY_F1 + 3, 0.85f}, {"F5", KEY_F1 + 4, 0.85f}, {"F6", KEY_F1 + 5, 0.85f}, {"F7", KEY_F1 + 6, 0.85f}, {"F8", KEY_F1 + 7, 0.85f}, {"F9", KEY_F1 + 8, 0.85f}, {"F10", KEY_F1 + 9, 0.85f}, {"F11", KEY_F1 + 10, 0.85f}, {"F12", KEY_F1 + 11, 0.85f},
					{nullptr, -1, 3.7f},
					{"INS", KEY_INSERT, 1.0f}, {"HOM", KEY_HOME, 1.0f}, {"PGU", KEY_PAGEUP, 1.0f},
					{nullptr, -1, 0.5f},
					{"NUM", KEY_NUMLOCKCLEAR, 1.0f}, {"K/", KEY_KP_DIVIDE, 1.0f}, {"K*", KEY_KP_MULTIPLY, 1.0f}, {"K-", KEY_KP_MINUS, 1.0f},
				};
				static const SKeyCap s_aR1[] = {
					{"`", KEY_GRAVE, 1.0f}, {"1", KEY_1, 1.0f}, {"2", KEY_1 + 1, 1.0f}, {"3", KEY_1 + 2, 1.0f}, {"4", KEY_1 + 3, 1.0f}, {"5", KEY_1 + 4, 1.0f}, {"6", KEY_1 + 5, 1.0f}, {"7", KEY_1 + 6, 1.0f}, {"8", KEY_1 + 7, 1.0f}, {"9", KEY_1 + 8, 1.0f}, {"0", KEY_0, 1.0f},
					{"-", KEY_MINUS, 1.0f}, {"=", KEY_EQUALS, 1.0f}, {"BKSP", KEY_BACKSPACE, 2.0f},
					{nullptr, -1, 0.5f},
					{"DEL", KEY_DELETE, 1.0f}, {"END", KEY_END, 1.0f}, {"PGD", KEY_PAGEDOWN, 1.0f},
					{nullptr, -1, 0.5f},
					{"K7", KEY_KP_7, 1.0f}, {"K8", KEY_KP_8, 1.0f}, {"K9", KEY_KP_9, 1.0f}, {"K+", KEY_KP_PLUS, 1.0f},
				};
				static const SKeyCap s_aR2[] = {
					{"TAB", KEY_TAB, 1.5f}, {"Q", KEY_Q, 1.0f}, {"W", KEY_W, 1.0f}, {"E", KEY_E, 1.0f}, {"R", KEY_R, 1.0f}, {"T", KEY_T, 1.0f}, {"Y", KEY_Y, 1.0f}, {"U", KEY_U, 1.0f}, {"I", KEY_I, 1.0f}, {"O", KEY_O, 1.0f}, {"P", KEY_P, 1.0f},
					{"[", KEY_LEFTBRACKET, 1.0f}, {"]", KEY_RIGHTBRACKET, 1.0f}, {"\\", KEY_BACKSLASH, 1.5f},
					{nullptr, -1, 4.0f},
					{"K4", KEY_KP_4, 1.0f}, {"K5", KEY_KP_5, 1.0f}, {"K6", KEY_KP_6, 1.0f},
					{nullptr, -1, 1.0f},
				};
				static const SKeyCap s_aR3[] = {
					{"CAPS", KEY_CAPSLOCK, 1.75f}, {"A", KEY_A, 1.0f}, {"S", KEY_S, 1.0f}, {"D", KEY_D, 1.0f}, {"F", KEY_F, 1.0f}, {"G", KEY_G, 1.0f}, {"H", KEY_H, 1.0f}, {"J", KEY_J, 1.0f}, {"K", KEY_K, 1.0f}, {"L", KEY_L, 1.0f},
					{";", KEY_SEMICOLON, 1.0f}, {"'", KEY_APOSTROPHE, 1.0f}, {"ENTER", KEY_RETURN, 2.25f},
					{nullptr, -1, 4.0f},
					{"K1", KEY_KP_1, 1.0f}, {"K2", KEY_KP_2, 1.0f}, {"K3", KEY_KP_3, 1.0f}, {"KENT", KEY_KP_ENTER, 1.0f},
				};
				static const SKeyCap s_aR4[] = {
					{"SHIFT", KEY_LSHIFT, 2.25f}, {"Z", KEY_Z, 1.0f}, {"X", KEY_X, 1.0f}, {"C", KEY_C, 1.0f}, {"V", KEY_V, 1.0f}, {"B", KEY_B, 1.0f}, {"N", KEY_N, 1.0f}, {"M", KEY_M, 1.0f},
					{",", KEY_COMMA, 1.0f}, {".", KEY_PERIOD, 1.0f}, {"/", KEY_SLASH, 1.0f}, {"SHIFT", KEY_RSHIFT, 2.75f},
					{nullptr, -1, 1.5f}, {"UP", KEY_UP, 1.0f},
					{nullptr, -1, 1.5f},
					{"K0", KEY_KP_0, 2.0f}, {"K.", KEY_KP_PERIOD, 1.0f},
					{nullptr, -1, 1.0f},
				};
				static const SKeyCap s_aR5[] = {
					{"CTRL", KEY_LCTRL, 1.25f}, {"WIN", KEY_LGUI, 1.25f}, {"ALT", KEY_LALT, 1.25f}, {"SPACE", KEY_SPACE, 6.25f},
					{"ALT", KEY_RALT, 1.25f}, {"WIN", KEY_RGUI, 1.25f}, {"MENU", KEY_APPLICATION, 1.25f}, {"CTRL", KEY_RCTRL, 1.25f},
					{nullptr, -1, 1.0f},
					{"LEFT", KEY_LEFT, 1.0f}, {"DOWN", KEY_DOWN, 1.0f}, {"RIGHT", KEY_RIGHT, 1.0f},
				};
				static const SKeyRowDef s_aRows[] = {
					{s_aR0, (int)(sizeof(s_aR0) / sizeof(s_aR0[0]))},
					{s_aR1, (int)(sizeof(s_aR1) / sizeof(s_aR1[0]))},
					{s_aR2, (int)(sizeof(s_aR2) / sizeof(s_aR2[0]))},
					{s_aR3, (int)(sizeof(s_aR3) / sizeof(s_aR3[0]))},
					{s_aR4, (int)(sizeof(s_aR4) / sizeof(s_aR4[0]))},
					{s_aR5, (int)(sizeof(s_aR5) / sizeof(s_aR5[0]))},
				};
				const float UnitW = KeyArea.w / 23.0f;
				for(int r = 0; r < 6; r++)
				{
					float X = KeyArea.x;
					const float Y = KeyArea.y + r * 18.0f;
					for(int k = 0; k < s_aRows[r].m_Num; k++)
					{
						const SKeyCap &Cap = s_aRows[r].m_pCaps[k];
						if(Cap.m_Code < 0)
						{
							X += UnitW * Cap.m_Units;
							continue;
						}
						CUIRect Key;
						Key.x = X;
						Key.y = Y;
						Key.w = UnitW * Cap.m_Units - 2.0f;
						Key.h = 16.0f;
						const bool Hovered = Ui()->MouseHovered(&Key);
						Key.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered && !PopupOpen ? 0.20f : 0.10f), IGraphics::CORNER_ALL, 4.0f);
						if(!PopupOpen && (Ui()->DoButtonLogic(&s_aKeyCapButtons[r][k], 0, &Key, BUTTONFLAG_LEFT)))
							s_PopupKey = Cap.m_Code;
						TextRender()->TextColor(0.82f, 0.86f, 0.92f, 1.0f);
						Ui()->DoLabel(&Key, Cap.m_pLabel, Cap.m_Units >= 1.6f ? 8.0f : 8.0f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
						X += UnitW * Cap.m_Units;
					}
				}

				// ---- 鼠标：两个侧键（X1 / X2）+ 左键 / 右键 / 滚轮 ----
				CUIRect M = MouseArea;
				M.h = 108.0f;
				M.Draw(ColorRGBA(0.55f, 0.60f, 0.70f, 0.10f), IGraphics::CORNER_ALL, M.w / 4.0f);
				CUIRect MBody = M;
				MBody.Margin(1.5f, &MBody);
				MBody.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.08f), IGraphics::CORNER_ALL, MBody.w / 4.0f);

				CUIRect MouseButtons = M;
				MouseButtons.x += 24.0f;
				MouseButtons.w -= 24.0f;

				const float BtnH = 34.0f;
				CUIRect MLeft, MRight;
				MLeft = MouseButtons;
				MLeft.Margin(4.0f, &MLeft);
				MLeft.w = MLeft.w / 2.0f - 2.0f;
				MLeft.h = BtnH;
				MRight = MLeft;
				MRight.x = MouseButtons.x + MouseButtons.w / 2.0f + 2.0f;

				const bool LOver = Ui()->MouseHovered(&MLeft), ROver = Ui()->MouseHovered(&MRight);
				MLeft.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, LOver && !PopupOpen ? 0.20f : 0.10f), IGraphics::CORNER_TL | IGraphics::CORNER_TR, 8.0f);
				MRight.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, ROver && !PopupOpen ? 0.20f : 0.10f), IGraphics::CORNER_TL | IGraphics::CORNER_TR, 8.0f);
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[0], 0, &MLeft, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_1;
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[1], 0, &MRight, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_2;

				CUIRect Wheel;
				Wheel.w = 9.0f;
				Wheel.x = MouseButtons.x + MouseButtons.w / 2.0f - Wheel.w / 2.0f;
				Wheel.h = 13.0f;
				Wheel.y = M.y + BtnH + 4.0f - 6.0f;
				const bool WOver = Ui()->MouseHovered(&Wheel);
				Wheel.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, WOver && !PopupOpen ? 0.28f : 0.16f), IGraphics::CORNER_ALL, 4.0f);
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[2], 0, &Wheel, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_3;

				// 侧键：鼠标左侧那两个键（后退 / 前进），对应 KEY_MOUSE_4 / KEY_MOUSE_5
				CUIRect Side1, Side2;
				Side1.x = M.x + 3.0f;
				Side1.w = 18.0f;
				Side1.h = 30.0f;
				Side1.y = M.y + 16.0f;
				Side2 = Side1;
				Side2.y = M.y + 56.0f;
				const bool S1Over = Ui()->MouseHovered(&Side1), S2Over = Ui()->MouseHovered(&Side2);
				Side1.Draw(ColorRGBA(0.55f, 0.75f, 1.0f, S1Over && !PopupOpen ? 0.34f : 0.16f), IGraphics::CORNER_ALL, 4.0f);
				Side2.Draw(ColorRGBA(0.55f, 0.75f, 1.0f, S2Over && !PopupOpen ? 0.34f : 0.16f), IGraphics::CORNER_ALL, 4.0f);
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[3], 0, &Side1, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_4;
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[4], 0, &Side2, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_5;

				TextRender()->TextColor(0.82f, 0.86f, 0.92f, 1.0f);
				Ui()->DoLabel(&MLeft, "左键", 9.0f, TEXTALIGN_MC);
				Ui()->DoLabel(&MRight, "右键", 9.0f, TEXTALIGN_MC);
				TextRender()->TextColor(0.55f, 0.75f, 1.0f, 1.0f);
				Ui()->DoLabel(&Side1, "X1", 9.0f, TEXTALIGN_MC);
				Ui()->DoLabel(&Side2, "X2", 9.0f, TEXTALIGN_MC);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			});


		static CButtonContainer s_aKeyButtons[9];
		static CButtonContainer s_aClearButtons[9];
		const float KeysHeight = (5.0f + 22.0f) * 9.0f + 3.0f + 16.0f * 2.0f;
		DrawCard("快捷键", KeysHeight, [&](CUIRect Content) {
			CUIRect Row;
			struct SKeyRow
			{
				int *m_pKey;
				const char *m_pName;
			};
			SKeyRow aRows[] = {
				{&g_Config.m_ClAutoKeySkin, "锤击复制皮肤"},
				{&g_Config.m_ClAutoKeyName, "锤击复制名字"},
				{&g_Config.m_ClAutoKeyHooked, "被勾住发表情"},
				{&g_Config.m_ClAutoKeyHammered, "被锤击发表情"},
				{&g_Config.m_ClAutoKeyWater, "掉水里发表情"},
				{&g_Config.m_ClAutoKeyShift, "长按 Shift 连发"},
				{&g_Config.m_ClAutoKeyChat, "聊天关键词回复"},
				{&g_Config.m_ClAutoKeyGreet, "好友进服问好"},
				{&g_Config.m_ClAutoKeyAutoHammer, "自动切锤开关"},
			};
			char aHammerRowName[64];
			str_format(aHammerRowName, sizeof(aHammerRowName), "自动切锤开关（当前%s）", g_Config.m_ClAutoSwitchHammer ? "开" : "关");
			aRows[8].m_pName = aHammerRowName;
			for(int i = 0; i < 9; i++)
			{
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(22.0f, &Row, &Content);
				CUIRect NameRect, BtnRect, ClearRect;
				Row.VSplitRight(178.0f, &NameRect, &BtnRect);
				BtnRect.VSplitRight(24.0f, &BtnRect, &ClearRect);
				BtnRect.VSplitRight(5.0f, &BtnRect, nullptr);
				Ui()->DoLabel(&NameRect, aRows[i].m_pName, 13.0f, TEXTALIGN_ML);

				const bool Bound = *aRows[i].m_pKey > KEY_FIRST && *aRows[i].m_pKey < KEY_LAST;
				char aBtnLabel[96];
				if(s_aWaitingKey[i])
					str_copy(aBtnLabel, "按下按键…（Esc 取消）", sizeof(aBtnLabel));
				else if(Bound)
					{
					BindKeyLabel(aBtnLabel, sizeof(aBtnLabel), *aRows[i].m_pKey);
					str_append(aBtnLabel, "（点击改键）", sizeof(aBtnLabel));
					}
				else
					str_copy(aBtnLabel, "未绑定（点击设置）", sizeof(aBtnLabel));

				if(!PopupOpen && DoButton_Menu(&s_aKeyButtons[i], aBtnLabel, s_aWaitingKey[i] ? 1 : 0, &BtnRect))
				{
					s_aWaitingKey[i] = !s_aWaitingKey[i];
				}

				// 已绑定时右侧出现 ×，点一下直接清掉这个键位
				if(Bound && !s_aWaitingKey[i])
				{
					const bool Hovered = Ui()->MouseHovered(&ClearRect);
					if(Ui()->DoButtonLogic(&s_aClearButtons[i], 0, &ClearRect, BUTTONFLAG_LEFT))
					{
						*aRows[i].m_pKey = 0;
						s_aWaitingKey[i] = false;
					}
					ClearRect.Draw(ColorRGBA(1.0f, 0.42f, 0.42f, Hovered ? 0.34f : 0.18f), IGraphics::CORNER_ALL, 5.0f);
					TextRender()->TextColor(1.0f, 0.86f, 0.86f, Hovered ? 1.0f : 0.85f);
					Ui()->DoLabel(&ClearRect, "×", 15.0f, TEXTALIGN_MC);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}
				// 弹窗打开时不抓按键，否则在弹窗里打字会被这里当成改键
				if(!PopupOpen && s_aWaitingKey[i])
				{
					for(int KeyId = KEY_FIRST; KeyId < KEY_LAST; KeyId++)
					{
						if(!Input()->KeyIsPressed(KeyId))
							continue;
						if(KeyId == KEY_ESCAPE)
							s_aWaitingKey[i] = false;
						else if(KeyId == KEY_BACKSPACE)
						{
							// 退格 = 解绑
							*aRows[i].m_pKey = 0;
							s_aWaitingKey[i] = false;
						}
						else
						{
							*aRows[i].m_pKey = KeyId;
							s_aWaitingKey[i] = false;
						}
						break;
					}
				}
			}
			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
			Ui()->DoLabel(&Row, "只在游戏内生效；打字 / 控制台打开时不触发。Esc 取消，退格或点 × 解绑。", 11.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			TextRender()->TextColor(0.6f, 0.7f, 1.0f, 1.0f);
			Ui()->DoLabel(&Row, "按一下 = 切换对应功能的开 / 关，不改变里面的表情和文案设置。", 11.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		});

		// ---- 卡片：游戏（自动切锤开关 + 触发距离） ----
		{
			// 勾选 1 行 + 滑条 1 行 + 说明 1 行，每行 5+20
			const float GameCardHeight = (5.0f + 20.0f) * 3.0f;
			DrawCard("游戏", GameCardHeight, [&](CUIRect Content) {
				CUIRect Row;

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClAutoSwitchHammer, "自动切锤（拿枪开火时先切锤敲一下再切回原武器）", g_Config.m_ClAutoSwitchHammer, &Row))
				{
					g_Config.m_ClAutoSwitchHammer ^= 1;
				}

				// 触发距离：这个范围内有别的玩家才自动切锤（0 = 不限，一直切）
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				{
					CUIRect Label, Bar;
					Row.VSplitMid(&Label, &Bar, std::min(10.0f, Row.w * 0.05f));
					char aBuf[128];
					if(g_Config.m_ClAutoSwitchHammerRange <= 0)
						str_copy(aBuf, "触发距离: 不限（一直切）", sizeof(aBuf));
					else
						str_format(aBuf, sizeof(aBuf), "触发距离: %.1f 格", g_Config.m_ClAutoSwitchHammerRange / 32.0f);
					Ui()->DoLabel(&Label, aBuf, Label.h * CUi::ms_FontmodHeight * 0.8f, TEXTALIGN_ML);

					float Rel = CUi::ms_LinearScrollbarScale.ToRelative(g_Config.m_ClAutoSwitchHammerRange, 0, 400);
					Rel = Ui()->DoScrollbarH(&g_Config.m_ClAutoSwitchHammerRange, &Bar, Rel);
					g_Config.m_ClAutoSwitchHammerRange = CUi::ms_LinearScrollbarScale.ToAbsolute(Rel, 0, 400);
				}

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&Row, "32 世界单位 = 1 格，拉到最左 = 不限距离。也可以在「我的指令」里用 cl_auto_switch_hammer 1 / 0 开关。", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			});
		}
		// ---- 卡片：玩家指示器（屏幕外玩家的边缘指示） ----
		{
			static CButtonContainer s_IndicatorAliveColorButton;
			static CButtonContainer s_IndicatorFrozenColorButton;
			static CButtonContainer s_IndicatorSafeColorButton;
			// 5 行勾选 + 4 行滑条 + 1 行勾选 + 3 行颜色（敌对分组已删），每行 5+20
			const float IndicatorHeight = (5.0f + 20.0f) * 14.0f;
			DrawCard("玩家指示器", IndicatorHeight, [&](CUIRect Content) {
				CUIRect Row;

				auto CheckRow = [&](void *pId, const char *pText, int *pValue) {
					Content.HSplitTop(5.0f, nullptr, &Content);
					Content.HSplitTop(20.0f, &Row, &Content);
					if(DoButton_CheckBox(pId, pText, *pValue, &Row))
					{
						*pValue ^= 1;
					}
				};

				auto SliderRow = [&](int *pValue, const char *pText, int Min, int Max) {
					Content.HSplitTop(5.0f, nullptr, &Content);
					Content.HSplitTop(20.0f, &Row, &Content);
					Ui()->DoScrollbarOption(pValue, pValue, &Row, pText, Min, Max);
				};

				// 距离类滑条：数值按「格」显示，保留一位小数（32 世界单位 = 1 格）
				auto TileRow = [&](int *pValue, const char *pText, int Min, int Max, bool ZeroMeansUnlimited) {
					Content.HSplitTop(5.0f, nullptr, &Content);
					Content.HSplitTop(20.0f, &Row, &Content);

					CUIRect Label, Bar;
					Row.VSplitMid(&Label, &Bar, std::min(10.0f, Row.w * 0.05f));
					char aBuf[128];
					if(ZeroMeansUnlimited && *pValue <= 0)
						str_format(aBuf, sizeof(aBuf), "%s: 不限", pText);
					else
						str_format(aBuf, sizeof(aBuf), "%s: %.1f 格", pText, *pValue / 32.0f);
					Ui()->DoLabel(&Label, aBuf, Label.h * CUi::ms_FontmodHeight * 0.8f, TEXTALIGN_ML);

					float Rel = CUi::ms_LinearScrollbarScale.ToRelative(*pValue, Min, Max);
					Rel = Ui()->DoScrollbarH(pValue, &Bar, Rel);
					*pValue = CUi::ms_LinearScrollbarScale.ToAbsolute(Rel, Min, Max);
				};

				CheckRow(&g_Config.m_ClPlayerIndicator, "开启指示器", &g_Config.m_ClPlayerIndicator);
				CheckRow(&g_Config.m_ClPlayerIndicatorHideInScreen, "屏幕内隐藏", &g_Config.m_ClPlayerIndicatorHideInScreen);
				CheckRow(&g_Config.m_ClPlayerIndicatorOnlyFrozen, "仅冻结玩家", &g_Config.m_ClPlayerIndicatorOnlyFrozen);
				CheckRow(&g_Config.m_ClPlayerIndicatorOnlyTeam, "仅队伍内", &g_Config.m_ClPlayerIndicatorOnlyTeam);
				CheckRow(&g_Config.m_ClPlayerIndicatorMiniTee, "迷你Tee", &g_Config.m_ClPlayerIndicatorMiniTee);

				// 识别范围：多远以内的人才会画指示点（0 = 不限）
				TileRow(&g_Config.m_ClPlayerIndicatorRange, "识别范围", 0, 2000, true);
				// 显示半径：绕自己那一圈的半径，点就落在这个圈上
				TileRow(&g_Config.m_ClPlayerIndicatorRadius, "显示半径", 8, 200, false);
				SliderRow(&g_Config.m_ClPlayerIndicatorSize, "显示大小", 1, 30);

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				Ui()->DoScrollbarOption(&g_Config.m_ClPlayerIndicatorAlpha, &g_Config.m_ClPlayerIndicatorAlpha, &Row, "不透明度", 0, 100, &CUi::ms_LinearScrollbarScale, 0u, " %");

				CheckRow(&g_Config.m_ClPlayerIndicatorDistanceOffset, "按距离偏移", &g_Config.m_ClPlayerIndicatorDistanceOffset);

				// 指示器偏移：在圈的半径之外再往外推多少
				TileRow(&g_Config.m_ClPlayerIndicatorOffset, "偏移", 0, 100, false);

				DoLine_ColorPicker(&s_IndicatorAliveColorButton, 20.0f, 14.0f, 5.0f, &Content, "存活色", &g_Config.m_ClPlayerIndicatorColorAlive, color_cast<ColorRGBA>(ColorHSLA(4278190335u, true)), false);
				DoLine_ColorPicker(&s_IndicatorFrozenColorButton, 20.0f, 14.0f, 5.0f, &Content, "冻结色", &g_Config.m_ClPlayerIndicatorColorFrozen, color_cast<ColorRGBA>(ColorHSLA(4278255487u, true)), false);
				DoLine_ColorPicker(&s_IndicatorSafeColorButton, 20.0f, 14.0f, 5.0f, &Content, "安全色", &g_Config.m_ClPlayerIndicatorColorSafe, color_cast<ColorRGBA>(ColorHSLA(4278190080u, true)), false);
			});
		}

		// ---- 点键帽后的绑定弹窗：左边看这个键已绑了什么，右边点指令直接绑到这个键 ----
		if(PopupOpen)
		{
			// 右侧可添加的指令表：命令原文 / 中文名 / 说明 / 类别
			struct SAddCommand
			{
				const char *m_pCmd;
				const char *m_pName;
				const char *m_pDesc;
				int m_Cat;
			};
			enum
			{
				CAT_ACTION = 0,
				CAT_VIEW,
				CAT_DUMMY,
				CAT_CHAT,
				CAT_SERVER,
				CAT_UI,
				CAT_COMBO,
				CAT_MINE,
				CAT_COUNT,
			};
			static const char *s_apCatNames[CAT_COUNT] = {"动作", "视角", "分身", "聊天", "服务器", "界面", "组合", "我的"};
			static const SAddCommand s_aCommands[] = {
				{"+left", "左移", "按住向左移动", CAT_ACTION},
				{"+right", "右移", "按住向右移动", CAT_ACTION},
				{"+jump", "跳跃", "按住起跳", CAT_ACTION},
				{"+hook", "钩子", "按住发射钩子", CAT_ACTION},
				{"+fire", "开火", "按住开火", CAT_ACTION},
				{"+weapon1", "武器1", "切到 1 号武器（手枪）", CAT_ACTION},
				{"+weapon2", "武器2", "切到 2 号武器（霰弹）", CAT_ACTION},
				{"+weapon3", "武器3", "切到 3 号武器（榴弹）", CAT_ACTION},
				{"+weapon4", "武器4", "切到 4 号武器（激光）", CAT_ACTION},
				{"+weapon5", "武器5", "切到 5 号武器（手雷）", CAT_ACTION},
				{"+prevweapon", "上一个武器", "切到上一个武器", CAT_ACTION},
				{"+nextweapon", "下一个武器", "切到下一个武器", CAT_ACTION},
				{"+emote", "表情", "按住打开表情轮盘", CAT_ACTION},
				{"cl_auto_switch_hammer 1", "自动切锤 开", "手里不是锤子时开火会自动切锤锤一下再切回原武器（同 tick 切换，无延迟）", CAT_ACTION},
				{"cl_auto_switch_hammer 0", "自动切锤 关", "关掉自动切锤，恢复原本拿什么武器就打什么", CAT_ACTION},
				{"+spectate", "观战", "按住进入观战模式", CAT_VIEW},
				{"spectate_closest", "看最近的人", "直接观战离你最近的玩家", CAT_VIEW},
				{"spectate_search", "搜索玩家", "打开自由视角的搜索玩家小窗", CAT_VIEW},
				{"+scoreboard", "记分板", "按住显示记分板", CAT_VIEW},
				{"+statboard", "统计板", "按住显示统计板", CAT_VIEW},
				{"+showhookcoll", "钩线", "按住显示钩子碰撞指示线", CAT_VIEW},
				{"zoom", "缩放", "在近 / 远视角之间切换", CAT_VIEW},
				{"zoom+", "拉近", "按住拉近视角", CAT_VIEW},
				{"zoom-", "拉远", "按住拉远视角", CAT_VIEW},
				{"toggle cl_dyncam 0 1", "动态视角", "开关跟随鼠标的动态镜头", CAT_VIEW},
				{"cl_show_hook_coll_own 2", "常显钩线", "把自己的钩线改成一直显示", CAT_VIEW},
				{"toggle cl_show_hook_coll_other 0 1", "他人钩线", "开关其他人的钩线", CAT_VIEW},
				{"toggle cl_overlay_entities 0 100", "隐藏装饰", "开关地图装饰层（前景 / 背景）", CAT_VIEW},
				{"toggle cl_dummy 0 1", "切换分身", "开关分身（dummy）", CAT_DUMMY},
				{"toggle cl_dummy_hammer 0 1", "分身锤击", "分身持续锤击开关", CAT_DUMMY},
				{"toggle cl_dummy_copy_moves 0 1", "分身同手", "分身复制你的移动", CAT_DUMMY},
				{"dummy_connect", "连接分身", "连接一个假人分身", CAT_DUMMY},
				{"dummy_disconnect", "断开分身", "断开分身", CAT_DUMMY},
				{"dummy_reset", "重置分身", "清空分身的输入状态", CAT_DUMMY},
				{"tp_to_cursor", "传送到鼠标", "练习模式：把自己传送到鼠标位置", CAT_DUMMY},
				{"tp_dummy_to_cursor", "分身传鼠标", "练习模式：把分身传送到鼠标位置", CAT_DUMMY},
				{"+show_chat", "聊天框", "按住呼出聊天框", CAT_CHAT},
				{"+show_chat; chat all", "全服聊天", "直接打开全服频道", CAT_CHAT},
				{"+show_chat; chat team", "队伍聊天", "直接打开队伍频道", CAT_CHAT},
				{"+show_chat; chat all /c ", "指令输入", "自带 /c 前缀，专给服务器指令用", CAT_CHAT},
				{"say \"文本\"", "全服说话", "直接发出全服消息，把“文本”换成要说的话", CAT_CHAT},
				{"say_team \"文本\"", "队伍说话", "直接发出队伍消息，把“文本”换成要说的话", CAT_CHAT},
				{"clear_chat", "清空聊天", "把聊天框里的消息全部清掉", CAT_CHAT},
				{"toggle_scoreboard_cursor", "记分板鼠标", "开关记分板上的鼠标指针", CAT_CHAT},
				{"say /pause", "暂停", "向服务器请求暂停", CAT_SERVER},
				{"say /spec", "转观战", "让自己进入观战", CAT_SERVER},
				{"say /rank", "查排名", "查自己在这张图的排名", CAT_SERVER},
				{"say /top5", "查前五", "查这张图的前五名", CAT_SERVER},
				{"say /info", "地图信息", "查地图名 / 作者 / 评分", CAT_SERVER},
				{"say /times", "查记录", "查这张图各名次的时间", CAT_SERVER},
				{"say /emote happy 999999", "常驻笑", "一直保持笑脸（999999 时长）", CAT_SERVER},
				{"say /emote angry 999999", "常驻怒", "一直保持生气表情", CAT_SERVER},
				{"say /emote blink 999999", "常驻眨眼", "一直眨眼", CAT_SERVER},
				{"kill", "自杀", "立刻自尽回到起点", CAT_SERVER},
				{"vote yes", "投票同意", "对当前投票投赞成", CAT_SERVER},
				{"vote no", "投票反对", "对当前投票投反对", CAT_SERVER},
				{"spectate_next", "下一个人", "切到下一个观察对象", CAT_SERVER},
				{"spectate_previous", "上一个人", "切到上一个观察对象", CAT_SERVER},
				{"toggle_local_console", "本地控制台", "开关本地命令控制台", CAT_UI},
				{"toggle_remote_console", "远程控制台", "开关服务器远程控制台", CAT_UI},
				{"screenshot", "截图", "存一张 PNG 到 screenshots 目录", CAT_UI},
				{"record", "录制 demo", "开始录制本局录像", CAT_UI},
				{"stoprecord", "停止录制", "结束并保存录像", CAT_UI},
				{"add_demomarker", "录像标记", "在录像时间轴上打标记", CAT_UI},
				{"gplay", "回放鬼影", "开始播放已录下的鬼影轨迹", CAT_UI},
				// 自拼命令串（多条命令用 ; 串成一条，引擎不认为它们是「一条命令」）
				{"+fire;+toggle cl_dummy_hammer 1 0", "DF 连打", "开火的同时切换分身锤击，就是常见的 DF", CAT_COMBO},
				{"echo DF模式已开启;bind mouse1 \"+fire;+toggle cl_dummy_hammer 1 0\"", "DF 宏", "按一下开 DF：打印提示并把左键改成 DF 连打", CAT_COMBO},
				{"+jump;+fire", "跳打", "起跳的同时开火", CAT_COMBO},
				{"+jump;+hook", "跳钩", "起跳的同时发钩子", CAT_COMBO},
				{"+left;+fire", "左移开火", "往左跑的同时开火", CAT_COMBO},
				{"+right;+fire", "右移开火", "往右跑的同时开火", CAT_COMBO},
				{"+toggle cl_dummy_hammer 0 1;+toggle cl_dummy_copy_moves 0 1", "分身双开", "一次开分身锤击 + 分身同手", CAT_COMBO},
			};
			const int NumCmdDefs = (int)(sizeof(s_aCommands) / sizeof(s_aCommands[0]));

			auto CatColor = [](int Cat) -> ColorRGBA {
				switch(Cat)
				{
				case CAT_ACTION: return ColorRGBA(0.45f, 0.74f, 1.00f, 0.95f);
				case CAT_VIEW: return ColorRGBA(0.55f, 0.85f, 0.60f, 0.95f);
				case CAT_DUMMY: return ColorRGBA(1.00f, 0.74f, 0.42f, 0.95f);
				case CAT_CHAT: return ColorRGBA(0.80f, 0.72f, 1.00f, 0.95f);
				case CAT_SERVER: return ColorRGBA(1.00f, 0.60f, 0.64f, 0.95f);
				case CAT_COMBO: return ColorRGBA(0.98f, 0.86f, 0.45f, 0.95f);
				case CAT_MINE: return ColorRGBA(0.45f, 0.92f, 0.88f, 0.95f);
				default: return ColorRGBA(0.70f, 0.78f, 0.92f, 0.95f);
				}
			};

			// 给一条已有绑定配一句人话说明：先查表，查不到就按命令前缀归类
			auto DescribeBind = [](const char *pCmd, char *pBuf, size_t BufSize) {
				for(const auto &Entry : s_aCommands)
				{
					if(str_comp(Entry.m_pCmd, pCmd) == 0)
					{
						str_format(pBuf, BufSize, "%s · %s", Entry.m_pName, Entry.m_pDesc);
						return;
					}
				}
				if(str_find(pCmd, ";") != nullptr)
					str_copy(pBuf, "命令串（多条命令用 ; 拼成，按住 / 开关混合）", BufSize);
				else if(str_comp_num(pCmd, "say ", 4) == 0)
					str_copy(pBuf, "服务器聊天指令（需要服务器支持）", BufSize);
				else if(str_comp_num(pCmd, "toggle ", 7) == 0)
					str_copy(pBuf, "开关型配置指令", BufSize);
				else if(pCmd[0] == '+')
					str_copy(pBuf, "按住型动作指令", BufSize);
				else
					str_copy(pBuf, "自定义指令（未收录说明）", BufSize);
			};

			static char s_aaMods[32][32];
			static char s_aaCmds[32][320];
			static int s_aMasks[32];
			int Num = 0;
			for(int Mask = 0; Mask < KeyModifier::COMBINATION_COUNT && Num < 32; Mask++)
			{
				const char *pCmd = GameClient()->m_Binds.Get(s_PopupKey, Mask);
				if(!pCmd || !pCmd[0])
					continue;
				char aMod[32] = "";
				if(Mask & (1 << KeyModifier::CTRL))
					str_append(aMod, "Ctrl+", sizeof(aMod));
				if(Mask & (1 << KeyModifier::ALT))
					str_append(aMod, "Alt+", sizeof(aMod));
				if(Mask & (1 << KeyModifier::SHIFT))
					str_append(aMod, "Shift+", sizeof(aMod));
				if(Mask & (1 << KeyModifier::GUI))
					str_append(aMod, "Gui+", sizeof(aMod));
				str_copy(s_aaMods[Num], aMod[0] ? aMod : "单键", sizeof(s_aaMods[Num]));
				str_copy(s_aaCmds[Num], pCmd, sizeof(s_aaCmds[Num]));
				s_aMasks[Num] = Mask;
				Num++;
			}

			// 压暗背后内容
			CUIRect Dim = MainView;
			Dim.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.55f), IGraphics::CORNER_ALL, 12.0f);

			const float PanelW = std::min(MainView.w - 40.0f, 850.0f);
			const float PanelH = std::min(MainView.h - 40.0f, 452.0f);
			CUIRect Panel;
			Panel.w = PanelW;
			Panel.h = PanelH;
			Panel.x = MainView.x + (MainView.w - PanelW) / 2.0f;
			Panel.y = MainView.y + (MainView.h - PanelH) / 2.0f;
			Panel.Draw(ColorRGBA(0.040f, 0.050f, 0.078f, 0.99f), IGraphics::CORNER_ALL, 12.0f);

			CUIRect TopStrip = Panel;
			TopStrip.h = 2.0f;
			TopStrip.Draw(Accent, IGraphics::CORNER_TL | IGraphics::CORNER_TR, 12.0f);

			CUIRect Head, SubRect;
			Head.x = Panel.x + 16.0f;
			Head.w = Panel.w - 32.0f;
			Head.y = Panel.y + 14.0f;
			Head.h = 22.0f;
			SubRect = Head;
			SubRect.y += 22.0f;
			SubRect.h = 16.0f;

			char aTitle[128];
			str_format(aTitle, sizeof(aTitle), "键位  %s", KeyName(s_PopupKey));
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			Ui()->DoLabel(&Head, aTitle, 17.0f, TEXTALIGN_ML);

			char aSub[192];
			if(Num > 0)
				str_format(aSub, sizeof(aSub), "已绑定 %d 条 · 右边点指令可以直接绑到这个键", Num);
			else
				str_copy(aSub, "这个键还没绑任何命令 · 从右边挑一条", sizeof(aSub));
			TextRender()->TextColor(0.70f, 0.77f, 0.90f, 1.0f);
			Ui()->DoLabel(&SubRect, aSub, 11.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			CUIRect Body, Foot;
			Body.x = Panel.x + 16.0f;
			Body.w = Panel.w - 32.0f;
			Body.y = SubRect.y + SubRect.h + 10.0f;
			Body.h = std::max(40.0f, Panel.y + Panel.h - 16.0f - 20.0f - Body.y);
			Foot.x = Body.x;
			Foot.w = Body.w;
			Foot.h = 14.0f;
			Foot.y = Body.y + Body.h + 5.0f;

			CUIRect LeftPane, RightPane;
			Body.VSplitLeft(268.0f, &LeftPane, &Body);
			Body.VSplitLeft(16.0f, nullptr, &RightPane);
			LeftPane.Draw(ColorRGBA(0.60f, 0.66f, 0.85f, 0.06f), IGraphics::CORNER_ALL, 8.0f);
			RightPane.Draw(ColorRGBA(0.60f, 0.66f, 0.85f, 0.06f), IGraphics::CORNER_ALL, 8.0f);

			// ---- 左：这个键当前绑了什么 ----
			CUIRect LInner = LeftPane;
			LInner.Margin(10.0f, &LInner);
			CUIRect LTitle, LList;
			LInner.HSplitTop(14.0f, &LTitle, &LList);
			LList.HSplitTop(6.0f, nullptr, &LList);
			TextRender()->TextColor(0.64f, 0.70f, 0.84f, 1.0f);
			Ui()->DoLabel(&LTitle, "已绑定", 10.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			static CButtonContainer s_aUnbindButtons[32];
			if(Num == 0)
			{
				TextRender()->TextColor(0.52f, 0.57f, 0.68f, 1.0f);
				Ui()->DoLabel(&LList, "未绑定", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
			for(int i = 0; i < Num; i++)
			{
				CUIRect Row;
				LList.HSplitTop(40.0f, &Row, &LList);
				if(Row.y + Row.h > LInner.y + LInner.h)
					break;

				// 注意：VSplit 系列里如果左右指针指向同一个矩形，后者会算错偏移，这里手动拆
				CUIRect ClearRect, ModRect, CmdZone;
				ClearRect.x = Row.x + Row.w - 18.0f;
				ClearRect.y = Row.y + 2.0f;
				ClearRect.w = 18.0f;
				ClearRect.h = 18.0f;
				CUIRect TextRow = Row;
				TextRow.w -= 20.0f;
				ModRect = TextRow;
				ModRect.w = 54.0f;
				CmdZone = TextRow;
				CmdZone.x += 60.0f;
				CmdZone.w -= 60.0f;

				CUIRect ModBox;
				ModBox.x = ModRect.x;
				ModBox.y = Row.y + 2.0f;
				ModBox.w = 54.0f;
				ModBox.h = 18.0f;
				ModBox.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.18f), IGraphics::CORNER_ALL, 4.0f);
				TextRender()->TextColor(Accent.r, Accent.g, Accent.b, 1.0f);
				Ui()->DoLabel(&ModBox, s_aaMods[i], 10.0f, TEXTALIGN_MC);

				CUIRect CmdLine;
				CmdLine.x = CmdZone.x + 4.0f;
				CmdLine.w = CmdZone.w - 4.0f;
				CmdLine.y = Row.y;
				CmdLine.h = 15.0f;
				TextRender()->TextColor(0.94f, 0.95f, 1.0f, 1.0f);
				// 命令串可能很长（自拼串），超出这一行就裁掉，别画到面板外面
				const bool CmdTooLong = TextRender()->TextWidth(11.0f, s_aaCmds[i], -1) > CmdLine.w;
				if(CmdTooLong)
					Ui()->ClipEnable(&CmdLine);
				Ui()->DoLabel(&CmdLine, s_aaCmds[i], 11.0f, TEXTALIGN_ML);
				if(CmdTooLong)
					Ui()->ClipDisable();

				char aDesc[160];
				DescribeBind(s_aaCmds[i], aDesc, sizeof(aDesc));
				CUIRect DescLine = CmdLine;
				DescLine.y = Row.y + 16.0f;
				DescLine.h = 13.0f;
				TextRender()->TextColor(0.62f, 0.67f, 0.78f, 1.0f);
				Ui()->DoLabel(&DescLine, aDesc, 9.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				ClearRect.y = Row.y + 2.0f;
				ClearRect.w = 18.0f;
				ClearRect.h = 18.0f;
				const bool ClearHovered = Ui()->MouseHovered(&ClearRect);
				if(Ui()->DoButtonLogic(&s_aUnbindButtons[i], 0, &ClearRect, BUTTONFLAG_LEFT))
					GameClient()->m_Binds.Bind(s_PopupKey, "", false, s_aMasks[i]);
				ClearRect.Draw(ColorRGBA(1.0f, 0.42f, 0.42f, ClearHovered ? 0.32f : 0.16f), IGraphics::CORNER_ALL, 4.0f);
				TextRender()->TextColor(1.0f, 0.86f, 0.86f, ClearHovered ? 1.0f : 0.82f);
				Ui()->DoLabel(&ClearRect, "×", 12.0f, TEXTALIGN_MC);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}

			// ---- 右：可添加的指令（带搜索），点一下就绑到这个键的单键 ----
			CUIRect RInner = RightPane;
			RInner.Margin(10.0f, &RInner);
			CUIRect RTitle, RSearch, RList;
			RInner.HSplitTop(14.0f, &RTitle, &RInner);
			RInner.HSplitTop(3.0f, nullptr, &RInner);
			RInner.HSplitTop(20.0f, &RSearch, &RInner);
			RInner.HSplitTop(6.0f, nullptr, &RList);
			RInner.HSplitTop(6.0f, nullptr, &RList);
			TextRender()->TextColor(0.64f, 0.70f, 0.84f, 1.0f);
			Ui()->DoLabel(&RTitle, "可添加指令", 10.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			// 搜索框：按命令原文 / 中文名 / 说明 / 类别过滤
			static char s_aCmdSearch[48] = "";
			static CLineInput s_CmdSearchInput(s_aCmdSearch, sizeof(s_aCmdSearch));
			Ui()->DoEditBox_Search(&s_CmdSearchInput, &RSearch, 11.0f, !GameClient()->m_GameConsole.IsActive());

			KeyPresetsLoad(Storage());

			// 「＋ 添加指令」：弹出小窗口，写命令 + 注释，存进「我的指令」
			static char s_aCustomCmd[192] = "";
			static char s_aCustomNote[96] = "";
			static CLineInput s_CustomCmdInput(s_aCustomCmd, sizeof(s_aCustomCmd));
			static CLineInput s_CustomNoteInput(s_aCustomNote, sizeof(s_aCustomNote));
			CUIRect AddCmdBtn;
			AddCmdBtn.w = 84.0f;
			AddCmdBtn.h = 14.0f;
			AddCmdBtn.x = RTitle.x + RTitle.w - AddCmdBtn.w;
			AddCmdBtn.y = RTitle.y;
			static CButtonContainer s_AddCmdButton;
			const bool AddCmdHovered = Ui()->MouseHovered(&AddCmdBtn);
			if(Ui()->DoButtonLogic(&s_AddCmdButton, 0, &AddCmdBtn, BUTTONFLAG_LEFT))
			{
				s_AddCmdOpen = !s_AddCmdOpen;
				if(s_AddCmdOpen)
				{
					s_CustomCmdInput.Set("");
					s_CustomNoteInput.Set("");
				}
			}
			AddCmdBtn.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, AddCmdHovered ? 0.42f : 0.26f), IGraphics::CORNER_ALL, 4.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 0.95f);
			Ui()->DoLabel(&AddCmdBtn, "＋ 添加指令", 10.0f, TEXTALIGN_MC);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			const char *pSearch = s_CmdSearchInput.GetString();
			if(pSearch == nullptr)
				pSearch = "";

			// 列表项：预置指令 + 「我的指令」（自己保存的命令 + 注释），统一成一种视图
			struct SAddRowView
			{
				const char *m_pCmd;
				const char *m_pName;
				const char *m_pDesc;
				int m_Cat;
				int m_PresetIdx; // >= 0 表示这是我保存的，可以删
			};
			static std::vector<SAddRowView> s_vRowViews;
			s_vRowViews.clear();
			auto MatchField = [&](const char *pField) {
				return pSearch[0] == '\0' || (pField[0] != '\0' && str_utf8_find_nocase(pField, pSearch) != nullptr);
			};
			for(int k = 0; k < (int)s_vKeyPresets.size(); k++)
			{
				const auto &Preset = s_vKeyPresets[k];
				if(MatchField(Preset.m_Cmd.c_str()) || MatchField(Preset.m_Note.c_str()) || MatchField(s_apCatNames[CAT_MINE]))
					s_vRowViews.push_back({Preset.m_Cmd.c_str(), s_apCatNames[CAT_MINE], Preset.m_Note.c_str(), CAT_MINE, k});
			}
			for(int i = 0; i < NumCmdDefs; i++)
			{
				if(pSearch[0] == '\0' ||
					str_utf8_find_nocase(s_aCommands[i].m_pCmd, pSearch) != nullptr ||
					str_utf8_find_nocase(s_aCommands[i].m_pName, pSearch) != nullptr ||
					str_utf8_find_nocase(s_aCommands[i].m_pDesc, pSearch) != nullptr ||
					str_utf8_find_nocase(s_apCatNames[s_aCommands[i].m_Cat], pSearch) != nullptr)
					s_vRowViews.push_back({s_aCommands[i].m_pCmd, s_aCommands[i].m_pName, s_aCommands[i].m_pDesc, s_aCommands[i].m_Cat, -1});
			}
			const int NumShown = (int)s_vRowViews.size();

			char aCount[64];
			if(pSearch[0] == '\0')
				str_format(aCount, sizeof(aCount), "共 %d 条", NumShown);
			else
				str_format(aCount, sizeof(aCount), "匹配 %d 条", NumShown);
			CUIRect CountRect = RTitle;
			CountRect.w -= 90.0f; // 给右边的「＋ 添加指令」按钮让位
			TextRender()->TextColor(0.50f, 0.55f, 0.66f, 1.0f);
			Ui()->DoLabel(&CountRect, aCount, 9.0f, TEXTALIGN_MR);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			static float s_PopupScroll = 0.0f;
			static int s_PopupScrollKey = -1;
			static char s_aScrollSearch[48] = "";
			const float CmdRowH = 38.0f;
			const float MaxScroll = std::max(0.0f, NumShown * CmdRowH - RList.h);
			// 换键 / 改搜索词都回到列表顶部
			if(s_PopupScrollKey != s_PopupKey || str_comp(s_aScrollSearch, pSearch) != 0)
			{
				s_PopupScrollKey = s_PopupKey;
				str_copy(s_aScrollSearch, pSearch, sizeof(s_aScrollSearch));
				s_PopupScroll = 0.0f;
			}
			if(Ui()->MouseHovered(&RList))
			{
				if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_UP))
					s_PopupScroll = std::max(0.0f, s_PopupScroll - CmdRowH * 3.0f);
				else if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_DOWN))
					s_PopupScroll = std::min(MaxScroll, s_PopupScroll + CmdRowH * 3.0f);
			}

			static CButtonContainer s_aCmdButtons[160];
			static CButtonContainer s_aPresetDelButtons[64];
			// 列表可视区域，行不能画到这块外面去（往上滚时尤其要注意）
			const float ListTop = RList.y;
			const float ListBottom = RList.y + RList.h;
			for(int Pos = 0; Pos < NumShown; Pos++)
			{
				const SAddRowView &View = s_vRowViews[Pos];
				CUIRect Row;
				Row.x = RList.x;
				Row.w = RList.w;
				Row.h = CmdRowH - 3.0f;
				Row.y = ListTop + Pos * CmdRowH - s_PopupScroll;
				if(Row.y + Row.h <= ListTop)
					continue;
				if(Row.y >= ListBottom)
					break;
				if(Row.y + Row.h > ListBottom)
					Row.h = ListBottom - Row.y;
				if(Row.h < 16.0f)
					continue;

				const bool Hovered = Ui()->MouseHovered(&Row);
				Row.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.10f : 0.03f), IGraphics::CORNER_ALL, 5.0f);

				CUIRect CatBar;
				CatBar.x = Row.x + 3.0f;
				CatBar.y = Row.y + 5.0f;
				CatBar.w = 2.0f;
				CatBar.h = std::max(4.0f, Row.h - 10.0f);
				CatBar.Draw(CatColor(View.m_Cat), IGraphics::CORNER_ALL, 1.0f);

				CUIRect CmdLine, DescLine;
				CmdLine.x = Row.x + 11.0f;
				CmdLine.w = Row.w - 60.0f;
				CmdLine.y = Row.y + 2.0f;
				CmdLine.h = 15.0f;
				TextRender()->TextColor(0.94f, 0.95f, 1.0f, Hovered ? 1.0f : 0.90f);
				const bool ListCmdTooLong = TextRender()->TextWidth(11.0f, View.m_pCmd, -1) > CmdLine.w;
				if(ListCmdTooLong)
					Ui()->ClipEnable(&CmdLine);
				Ui()->DoLabel(&CmdLine, View.m_pCmd, 11.0f, TEXTALIGN_ML);
				if(ListCmdTooLong)
					Ui()->ClipDisable();

				char aDesc[240];
				if(View.m_PresetIdx >= 0)
					str_format(aDesc, sizeof(aDesc), "[我的] %s", View.m_pDesc[0] != '\0' ? View.m_pDesc : "（没写注释）");
				else
					str_format(aDesc, sizeof(aDesc), "[%s] %s · %s", s_apCatNames[View.m_Cat], View.m_pName, View.m_pDesc);
				DescLine = CmdLine;
				DescLine.y = Row.y + 16.0f;
				DescLine.h = 13.0f;
				TextRender()->TextColor(0.62f, 0.67f, 0.78f, 1.0f);
				Ui()->DoLabel(&DescLine, aDesc, 9.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				// 这条指令是否已经绑在这个键上（任意修饰键组合都算）
				bool AlreadyBound = false;
				for(int Mask = 0; Mask < KeyModifier::COMBINATION_COUNT; Mask++)
				{
					const char *pExisting = GameClient()->m_Binds.Get(s_PopupKey, Mask);
					if(pExisting && pExisting[0] && str_comp(pExisting, View.m_pCmd) == 0)
					{
						AlreadyBound = true;
						break;
					}
				}
				if(AlreadyBound)
				{
					CUIRect Tag;
					Tag.w = 30.0f;
					Tag.h = 15.0f;
					Tag.x = Row.x + Row.w - Tag.w - 6.0f - (View.m_PresetIdx >= 0 ? 22.0f : 0.0f);
					Tag.y = Row.y + (Row.h - Tag.h) / 2.0f;
					Tag.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.22f), IGraphics::CORNER_ALL, 4.0f);
					TextRender()->TextColor(Accent.r, Accent.g, Accent.b, 1.0f);
					Ui()->DoLabel(&Tag, "已绑", 9.0f, TEXTALIGN_MC);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}

				// 「我的指令」右侧多一个删除按钮：从收藏里去掉（不会动游戏里的绑定）
				bool InDeleteBtn = false;
				if(View.m_PresetIdx >= 0)
				{
					CUIRect DelRect;
					DelRect.w = 18.0f;
					DelRect.h = 18.0f;
					DelRect.x = Row.x + Row.w - DelRect.w - 4.0f;
					DelRect.y = Row.y + (Row.h - DelRect.h) / 2.0f;
					InDeleteBtn = Ui()->MouseHovered(&DelRect);
					const bool DelHovered = InDeleteBtn;
					// 注意：这个按钮必须先被「认领」，否则整行的按钮会把这次点击抢走，导致点了 × 反而去绑命令
					if(InDeleteBtn && !s_AddCmdOpen && Ui()->DoButtonLogic(&s_aPresetDelButtons[View.m_PresetIdx], 0, &DelRect, BUTTONFLAG_LEFT))
					{
						s_vKeyPresets.erase(s_vKeyPresets.begin() + View.m_PresetIdx);
						KeyPresetsSave(Storage());
						break;
					}
					DelRect.Draw(ColorRGBA(1.0f, 0.42f, 0.42f, DelHovered ? 0.32f : 0.16f), IGraphics::CORNER_ALL, 4.0f);
					TextRender()->TextColor(1.0f, 0.86f, 0.86f, DelHovered ? 1.0f : 0.82f);
					Ui()->DoLabel(&DelRect, "×", 12.0f, TEXTALIGN_MC);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}

				if(!InDeleteBtn && !s_AddCmdOpen && Ui()->DoButtonLogic(&s_aCmdButtons[Pos], 0, &Row, BUTTONFLAG_LEFT))
				{
					// 不覆盖已有绑定：从「单键」开始往后找第一个空的修饰键组合
					int TargetMask = -1;
					for(int Mask = 0; Mask < KeyModifier::COMBINATION_COUNT; Mask++)
					{
						const char *pExisting = GameClient()->m_Binds.Get(s_PopupKey, Mask);
						if(!pExisting || !pExisting[0])
						{
							TargetMask = Mask;
							break;
						}
					}
					if(TargetMask >= 0)
						GameClient()->m_Binds.Bind(s_PopupKey, View.m_pCmd, false, TargetMask);
				}
			}

			if(NumShown == 0)
			{
				CUIRect Empty = RList;
				Empty.h = 22.0f;
				TextRender()->TextColor(0.50f, 0.55f, 0.66f, 1.0f);
				Ui()->DoLabel(&Empty, "没有匹配的指令", 10.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
			TextRender()->TextColor(0.52f, 0.57f, 0.68f, 1.0f);
			Ui()->DoLabel(&Foot, "命令框写任意命令串（可用 ; 串联）· 注释框写说明 · 「保存」存进「我的指令」· 左侧 × = 解绑", 9.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			// 右上角关闭按钮
			static CButtonContainer s_CloseButton;
			CUIRect CloseRect;
			CloseRect.w = 22.0f;
			CloseRect.h = 22.0f;
			CloseRect.x = Panel.x + Panel.w - 30.0f;
			CloseRect.y = Panel.y + 10.0f;
			const bool CloseHovered = Ui()->MouseHovered(&CloseRect);
			if(Ui()->DoButtonLogic(&s_CloseButton, 0, &CloseRect, BUTTONFLAG_LEFT))
			{
				s_PopupKey = -1;
				s_AddCmdOpen = false;
			}
			CloseRect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, CloseHovered ? 0.16f : 0.08f), IGraphics::CORNER_ALL, 5.0f);
			TextRender()->TextColor(0.90f, 0.92f, 1.0f, 0.95f);
			Ui()->DoLabel(&CloseRect, "×", 14.0f, TEXTALIGN_MC);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

			// ---- 「添加指令」小窗口：命令 + 注释 → 存进「我的指令」 ----
			if(s_AddCmdOpen)
			{
				CUIRect DimIn = Panel;
				DimIn.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.45f), IGraphics::CORNER_ALL, 12.0f);

				const float AW = std::min(Panel.w - 60.0f, 460.0f);
				const float AH = 200.0f;
				CUIRect AP;
				AP.w = AW;
				AP.h = AH;
				AP.x = Panel.x + (Panel.w - AW) / 2.0f;
				AP.y = Panel.y + (Panel.h - AH) / 2.0f;
				AP.Draw(ColorRGBA(0.055f, 0.068f, 0.10f, 0.99f), IGraphics::CORNER_ALL, 10.0f);
				CUIRect AStrip = AP;
				AStrip.h = 2.0f;
				AStrip.Draw(Accent, IGraphics::CORNER_TL | IGraphics::CORNER_TR, 10.0f);

				CUIRect AInner = AP;
				AInner.Margin(14.0f, &AInner);
				CUIRect ATitle, ACmdLabel, ACmdBox, ANoteLabel, ANoteBox, ABtnRow;
				AInner.HSplitTop(20.0f, &ATitle, &AInner);
				AInner.HSplitTop(6.0f, nullptr, &AInner);
				AInner.HSplitTop(12.0f, &ACmdLabel, &AInner);
				AInner.HSplitTop(24.0f, &ACmdBox, &AInner);
				AInner.HSplitTop(8.0f, nullptr, &AInner);
				AInner.HSplitTop(12.0f, &ANoteLabel, &AInner);
				AInner.HSplitTop(24.0f, &ANoteBox, &AInner);
				AInner.HSplitTop(10.0f, nullptr, &AInner);
				AInner.HSplitTop(24.0f, &ABtnRow, &AInner);

				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				Ui()->DoLabel(&ATitle, "添加指令到「我的指令」", 15.0f, TEXTALIGN_ML);
				TextRender()->TextColor(0.64f, 0.70f, 0.84f, 1.0f);
				Ui()->DoLabel(&ACmdLabel, "命令（支持 ; 串联，例：+fire;+toggle cl_dummy_hammer 1 0）", 9.0f, TEXTALIGN_ML);
				Ui()->DoLabel(&ANoteLabel, "注释（自己看得懂的说明，可留空）", 9.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				Ui()->DoClearableEditBox(&s_CustomCmdInput, &ACmdBox, 11.0f);
				Ui()->DoClearableEditBox(&s_CustomNoteInput, &ANoteBox, 11.0f);

				CUIRect AddOk, AddCancel;
				ABtnRow.VSplitRight(110.0f, &AddCancel, &AddOk);
				AddOk.VSplitRight(6.0f, &AddOk, nullptr);
				AddCancel.VSplitRight(110.0f, &AddCancel, &AddOk);

				static CButtonContainer s_AddOkButton, s_AddCancelButton;
				const bool HasCmd2 = s_aCustomCmd[0] != '\0';
				const bool OkHovered = Ui()->MouseHovered(&AddOk);
				const bool CancelHovered = Ui()->MouseHovered(&AddCancel);

				// 取消按钮先认领点击，避免和确定按钮抢
				if(Ui()->DoButtonLogic(&s_AddCancelButton, 0, &AddCancel, BUTTONFLAG_LEFT))
					s_AddCmdOpen = false;
				else if(Ui()->DoButtonLogic(&s_AddOkButton, 0, &AddOk, BUTTONFLAG_LEFT) && HasCmd2)
				{
					bool Updated = false;
					for(auto &Preset : s_vKeyPresets)
					{
						if(str_comp(Preset.m_Cmd.c_str(), s_aCustomCmd) == 0)
						{
							Preset.m_Note = s_aCustomNote;
							Updated = true;
							break;
						}
					}
					if(!Updated && (int)s_vKeyPresets.size() < 64)
					{
						SKeyPreset Preset;
						Preset.m_Cmd = s_aCustomCmd;
						Preset.m_Note = s_aCustomNote;
						s_vKeyPresets.push_back(Preset);
					}
					KeyPresetsSave(Storage());
					s_AddCmdOpen = false;
					s_CustomCmdInput.Set("");
					s_CustomNoteInput.Set("");
				}

				AddOk.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, HasCmd2 ? (OkHovered ? 0.95f : 0.75f) : 0.22f), IGraphics::CORNER_ALL, 5.0f);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, HasCmd2 ? 1.0f : 0.45f);
				Ui()->DoLabel(&AddOk, "添加", 11.0f, TEXTALIGN_MC);
				AddCancel.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, CancelHovered ? 0.18f : 0.08f), IGraphics::CORNER_ALL, 5.0f);
				TextRender()->TextColor(0.90f, 0.93f, 0.98f, 0.95f);
				Ui()->DoLabel(&AddCancel, "取消", 11.0f, TEXTALIGN_MC);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			}
		}
	}

	// ---- 「＋ 添加按键」选择器：键盘图上没有的键（小键盘、功能键、鼠标侧键、滚轮方向等）也能新建绑定 ----
	if(s_KeyPickerOpen)
	{
		const ColorRGBA PickAccent = aTabColors[4];
		CUIRect Dim2 = MainView;
		Dim2.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.55f), IGraphics::CORNER_ALL, 12.0f);

		const float PW = std::min(MainView.w - 40.0f, 640.0f);
		const float PH = std::min(MainView.h - 40.0f, 400.0f);
		CUIRect P;
		P.w = PW;
		P.h = PH;
		P.x = MainView.x + (MainView.w - PW) / 2.0f;
		P.y = MainView.y + (MainView.h - PH) / 2.0f;
		P.Draw(ColorRGBA(0.040f, 0.050f, 0.078f, 0.99f), IGraphics::CORNER_ALL, 12.0f);
		CUIRect Top2 = P;
		Top2.h = 2.0f;
		Top2.Draw(PickAccent, IGraphics::CORNER_TL | IGraphics::CORNER_TR, 12.0f);

		CUIRect Inner2 = P;
		Inner2.Margin(14.0f, &Inner2);
		CUIRect T2, Search2, List2;
		Inner2.HSplitTop(20.0f, &T2, &Inner2);
		Inner2.HSplitTop(6.0f, nullptr, &Inner2);
		Inner2.HSplitTop(22.0f, &Search2, &Inner2);
		Inner2.HSplitTop(8.0f, &List2, &Inner2);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		Ui()->DoLabel(&T2, "添加按键 · 选一个键来编辑它的绑定", 15.0f, TEXTALIGN_ML);

		static char s_aPickSearch[32] = "";
		static CLineInput s_PickSearchInput(s_aPickSearch, sizeof(s_aPickSearch));
		Ui()->DoEditBox_Search(&s_PickSearchInput, &Search2, 11.0f, !GameClient()->m_GameConsole.IsActive());
		const char *pPickSearch = s_aPickSearch;

		static std::vector<int> s_vPickKeys;
		s_vPickKeys.clear();
		for(int Key = KEY_FIRST; Key < KEY_LAST; Key++)
		{
			const char *pName = KeyName(Key);
			if(pName[0] == '\0')
				continue;
			if(pPickSearch[0] != '\0' && str_utf8_find_nocase(pName, pPickSearch) == nullptr)
				continue;
			s_vPickKeys.push_back(Key);
		}
		const int NumKeys = (int)s_vPickKeys.size();

		const int Cols = 3;
		const float RowH = 22.0f;
		const float ColW = List2.w / Cols;
		const int VisRows = std::max(1, (int)(List2.h / RowH));
		const int TotalRows = (NumKeys + Cols - 1) / Cols;
		const int MaxRowScroll = std::max(0, TotalRows - VisRows);
		if(Ui()->MouseHovered(&List2))
		{
			if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_UP))
				s_KeyPickerScroll -= 2;
			else if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_DOWN))
				s_KeyPickerScroll += 2;
		}
		s_KeyPickerScroll = std::clamp(s_KeyPickerScroll, 0, MaxRowScroll);

		static CButtonContainer s_aPickButtons[512];
		for(int Pos = 0; Pos < NumKeys; Pos++)
		{
			const int Col = Pos % Cols;
			const int Row = Pos / Cols;
			const float RowY = List2.y + (Row - s_KeyPickerScroll) * RowH;
			if(RowY + RowH < List2.y || RowY > List2.y + List2.h)
				continue;
			CUIRect Cell;
			Cell.x = List2.x + Col * ColW + 3.0f;
			Cell.y = RowY + 1.0f;
			Cell.w = ColW - 8.0f;
			Cell.h = RowH - 3.0f;
			const bool Hov = Ui()->MouseHovered(&Cell);
			Cell.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hov ? 0.16f : 0.05f), IGraphics::CORNER_ALL, 4.0f);
			if(Ui()->DoButtonLogic(&s_aPickButtons[Pos], 0, &Cell, BUTTONFLAG_LEFT))
			{
				s_PopupKey = s_vPickKeys[Pos];
				s_KeyPickerOpen = false;
			}
			char aLabel[40];
			str_copy(aLabel, KeyName(s_vPickKeys[Pos]));
			CUIRect LabelRect = Cell;
			LabelRect.x += 6.0f;
			LabelRect.w -= 8.0f;
			TextRender()->TextColor(0.90f, 0.93f, 0.98f, 1.0f);
			Ui()->DoLabel(&LabelRect, aLabel, 10.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}

		if(NumKeys == 0)
		{
			CUIRect Empty2 = List2;
			Empty2.h = 22.0f;
			TextRender()->TextColor(0.50f, 0.55f, 0.66f, 1.0f);
			Ui()->DoLabel(&Empty2, "没有匹配的键", 10.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}

		// 关闭
		static CButtonContainer s_PickCloseButton;
		CUIRect Close2;
		Close2.w = 22.0f;
		Close2.h = 22.0f;
		Close2.x = P.x + P.w - 30.0f;
		Close2.y = P.y + 10.0f;
		const bool Close2Hovered = Ui()->MouseHovered(&Close2);
		if(Ui()->DoButtonLogic(&s_PickCloseButton, 0, &Close2, BUTTONFLAG_LEFT))
			s_KeyPickerOpen = false;
		Close2.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Close2Hovered ? 0.16f : 0.08f), IGraphics::CORNER_ALL, 5.0f);
		TextRender()->TextColor(0.90f, 0.92f, 1.0f, 0.95f);
		Ui()->DoLabel(&Close2, "×", 14.0f, TEXTALIGN_MC);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}

	// 页面滚轮：内层列表已经处理过的话，热键已被消耗，这里不会重复滚
	// 注意用 MainView（可视区）判断悬停，Scroll 是带滚动偏移的内容矩形
	// 弹窗打开时不要滚背后的设置页，否则内容会动而弹窗不动
	if(Ui()->MouseHovered(&MainView) && !s_KeyPickerOpen && !(s_Tab == 4 && s_PopupKey >= KEY_FIRST && s_PopupKey < KEY_LAST))
	{
		// 用 ScrollRelativeDirect 直接跳固定距离。
		// ScrollRelative 是平滑滚动（每帧只挪一小段），调 ScrollUnit 效果有限，
		// 这里改成一次滚 160 像素，滚轮响应干脆很多。
		if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_UP))
			s_ScrollRegion.ScrollRelativeDirect(vec2(0.0f, -160.0f));
		else if(Ui()->ConsumeHotkey(CUi::HOTKEY_SCROLL_DOWN))
			s_ScrollRegion.ScrollRelativeDirect(vec2(0.0f, 160.0f));
	}

	s_ScrollRegion.End();
}
