/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "menus.h"

#include "ui_clay.h"

#include <base/dbg.h>
#include <base/math.h>
#include <base/str.h>

#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <game/client/components/menu_background.h>
#include <game/client/gameclient.h>
#include <game/client/ui.h>
#include <game/localization.h>

static void RenderClayThemeSun(IGraphics *pGfx, const CUIRect &Rect, const ColorRGBA &Color)
{
	(void)pGfx;
	const vec2 Center(Rect.x + Rect.w * 0.5f, Rect.y + Rect.h * 0.5f);
	const float CoreRadius = 4.0f;
	CUIRect Core(Center.x - CoreRadius, Center.y - CoreRadius, CoreRadius * 2.0f, CoreRadius * 2.0f);
	Core.Draw(Color, IGraphics::CORNER_ALL, CoreRadius);
	for(int i = 0; i < 8; i++)
	{
		const float Angle = i * 3.14159265358979323846f / 4.0f;
		const vec2 Dot = Center + vec2(std::cos(Angle), std::sin(Angle)) * 8.4f;
		CUIRect RayDot(Dot.x - 1.15f, Dot.y - 1.15f, 2.3f, 2.3f);
		RayDot.Draw(Color, IGraphics::CORNER_ALL, 1.15f);
	}
}

static CUi::EPopupMenuFunctionResult RenderClayPalettePopup(void *pContext, CUIRect View, bool Active)
{
	CUi *pUi = static_cast<CUi *>(pContext);
	static CButtonContainer s_aPaletteButtons[6];
	constexpr float Gap = 10.0f;
	constexpr float Size = 28.0f;
	const float Total = 6.0f * Size + 5.0f * Gap;
	const float StartX = View.x + (View.w - Total) * 0.5f;
	const float Y = View.y + (View.h - Size) * 0.5f;
	int NewPalette = -1;
	for(int i = 0; i < UiClayPaletteCount(); i++)
	{
		CUIRect Tile(StartX + i * (Size + Gap), Y, Size, Size);
		const bool Current = i == UiClayPaletteIndex();
		const int Clicked = pUi->DoButtonLogic(&s_aPaletteButtons[i], Current ? 1 : 0, &Tile, BUTTONFLAG_LEFT);
		const bool Hovered = pUi->MouseHovered(&Tile);
		if(Current || Hovered)
		{
			CUIRect Ring = Tile;
			Ring.Margin(-3.0f, &Ring);
			Ring.Draw(Current ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.96f) : ColorRGBA(1.0f, 1.0f, 1.0f, 0.42f), IGraphics::CORNER_ALL, 9.0f);
		}
		Tile.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.66f), IGraphics::CORNER_ALL, 7.0f);
		CUIRect Fill = Tile;
		Fill.Margin(1.75f, &Fill);
		const ColorRGBA Accent = s_aUiClayPalettes[i].m_Accent;
		// 上亮下暗的宝石切面，色块本身也带一点"粘土"的光照方向。
		const ColorRGBA Top(
			Accent.r + (1.0f - Accent.r) * 0.24f,
			Accent.g + (1.0f - Accent.g) * 0.24f,
			Accent.b + (1.0f - Accent.b) * 0.24f,
			1.0f);
		const ColorRGBA Bottom = ColorRGBA(Accent.r * 0.66f, Accent.g * 0.66f, Accent.b * 0.66f, 1.0f);
		Fill.Draw4(Top, Top, Bottom, Bottom, IGraphics::CORNER_ALL, 5.5f);
		if(Hovered)
			Fill.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.14f), IGraphics::CORNER_ALL, 5.5f);
		if(Clicked)
			NewPalette = i;
	}
	if(NewPalette >= 0)
	{
		g_Config.m_ClClayPalette = NewPalette;
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}

void CMenus::SetNeedSendInfo()
{
	if(m_Dummy)
		m_NeedSendDummyinfo = true;
	else
		m_NeedSendinfo = true;
}

void CMenus::RenderSettings(CUIRect MainView)
{
	// 粘土控件默认关，由具体页面自己打开（目前只有「常规」页在转）
	Ui()->m_ClayControls = false;

	// clamp the settings page in case an old config still points to a removed page
	if(g_Config.m_UiSettingsPage < 0 || g_Config.m_UiSettingsPage >= SETTINGS_LENGTH)
		g_Config.m_UiSettingsPage = SETTINGS_GENERAL;
	// render background
	CUIRect Button, TabBar, RestartBar;
	MainView.VSplitRight(134.0f, &MainView, &TabBar);

	// 极简：内容区只一层很淡的暗底，导航列用更薄的一层压住亮背景，保证字看得清
	const ColorRGBA NavAccent = UiClayAccent();
	const bool Themed = !UiClayIsDefault();
	// 顶部不圆角，只有底部两侧圆角，避免顶栏下方出现两个缺角
	if(Themed)
	{
		// 主题底：底色更实一点，让换色真的覆盖整页；顶部再加一层主色到透明的柔光。
		MainView.Draw(UiClayBaseShade(0.36f, 0.88f), IGraphics::CORNER_B, 12.0f);
		MainView.Draw4(UiClayAccent(0.16f), UiClayAccent(0.16f), UiClayAccent(0.0f), UiClayAccent(0.0f), IGraphics::CORNER_B, 12.0f);
	}
	else
	{
		MainView.Draw(UiClayBaseShade(0.36f, 0.56f), IGraphics::CORNER_B, 12.0f);
	}
	MainView.Margin(20.0f, &MainView);

	if(Themed)
		TabBar.Draw(UiClayBaseShade(0.20f, 0.86f), IGraphics::CORNER_B, 12.0f);
	else
		TabBar.Draw(UiClayBaseShade(0.24f, 0.66f), IGraphics::CORNER_B, 12.0f);

	// 内容区与导航列之间一条极淡竖线
	{
		CUIRect NavLine;
		TabBar.VSplitLeft(1.0f, &NavLine, &TabBar);
		NavLine.HMargin(14.0f, &NavLine);
		NavLine.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.08f), IGraphics::CORNER_ALL, 0.5f);
	}

	const bool NeedRestart = m_NeedRestartGraphics || m_NeedRestartSound || m_NeedRestartUpdate;
	if(NeedRestart)
	{
		MainView.HSplitBottom(20.0f, &MainView, &RestartBar);
		MainView.HSplitBottom(10.0f, &MainView, nullptr);
	}

	// 导航列顶部：极淡的小字标识，不加任何底色
	TabBar.HSplitTop(16.0f, nullptr, &TabBar);
	TabBar.HSplitTop(20.0f, &Button, &TabBar);
	{
		CUIRect LabelRect;
		Button.VSplitLeft(14.0f, nullptr, &LabelRect);
		TextRender()->TextColor(Themed ? UiClayLightText(0.40f) : ColorRGBA(0.85f, 0.88f, 0.95f, 0.28f));
		Ui()->DoLabel(&LabelRect, "SETTINGS", 9.0f, TEXTALIGN_ML);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}

	const char *apTabs[SETTINGS_LENGTH] = {
		Localize("Language"),
		Localize("General"),
		Localize("Player"),
		Client()->IsSixup() ? "Tee 0.7" : Localize("Tee"),
		Localize("Appearance"),
		Localize("Controls"),
		Localize("Graphics"),
		Localize("Sound"),
		Localize("DDNet"),
		Localize("Assets"),
		"其他"};
	static CButtonContainer s_aTabButtons[SETTINGS_LENGTH];

	for(int i = 0; i < SETTINGS_LENGTH; i++)
	{
		TabBar.HSplitTop(4.0f, nullptr, &TabBar);
		TabBar.HSplitTop(28.0f, &Button, &TabBar);

		const bool Active = g_Config.m_UiSettingsPage == i;
		const bool Hovered = Ui()->MouseHovered(&Button);
		if(Ui()->DoButtonLogic(&s_aTabButtons[i], Active, &Button, BUTTONFLAG_LEFT))
			g_Config.m_UiSettingsPage = i;

		// 选中项：左缘一条 2px 竖线，不铺底
		if(Active)
		{
			if(Themed)
			{
				Button.Draw(UiClayAccent(0.16f), IGraphics::CORNER_ALL, 8.0f);
				UiClayButton(Graphics(), Button, 8.0f, true);
			}
			CUIRect Mark, Rest;
			Button.VSplitLeft(2.0f, &Mark, &Rest);
			Mark.HMargin(7.0f, &Mark);
			Mark.Draw(Themed ? UiClayHighlight(1.0f) : NavAccent, IGraphics::CORNER_ALL, 1.0f);
		}
		else if(Hovered && Themed)
		{
			Button.Draw(UiClayAccent(0.08f), IGraphics::CORNER_ALL, 8.0f);
		}

		CUIRect TextRect;
		Button.VSplitLeft(16.0f, nullptr, &TextRect);
		if(Active)
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		else if(Hovered)
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		else
			TextRender()->TextColor(UiClayLightText(0.80f));
		Ui()->DoLabel(&TextRect, apTabs[i], 15.0f, TEXTALIGN_ML);
		TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
	}

	if(g_Config.m_UiSettingsPage == SETTINGS_LANGUAGE)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_LANGUAGE);
		RenderLanguageSettings(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_GENERAL)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_GENERAL);
		RenderSettingsGeneral(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_PLAYER)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_PLAYER);
		RenderSettingsPlayer(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_TEE)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_TEE);
		if(Client()->IsSixup())
			RenderSettingsTee7(MainView);
		else
			RenderSettingsTee(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_APPEARANCE)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_APPEARANCE);
		RenderSettingsAppearance(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_CONTROLS)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_CONTROLS);
		m_MenusSettingsControls.Render(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_GRAPHICS)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_GRAPHICS);
		RenderSettingsGraphics(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_SOUND)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_SOUND);
		RenderSettingsSound(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_DDNET)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_DDNET);
		RenderSettingsDDNet(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_ASSETS)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_ASSETS);
		RenderSettingsAssets(MainView);
	}
	else if(g_Config.m_UiSettingsPage == SETTINGS_OTHER)
	{
		GameClient()->m_MenuBackground.ChangePosition(CMenuBackground::POS_SETTINGS_ASSETS);
		RenderSettingsOther(MainView);
	}
	else
	{
		dbg_assert_failed("ui_settings_page invalid");
	}

	if(NeedRestart)
	{
		CUIRect RestartWarning, RestartButton;
		RestartBar.VSplitRight(125.0f, &RestartWarning, &RestartButton);
		RestartWarning.VSplitRight(10.0f, &RestartWarning, nullptr);
		if(m_NeedRestartUpdate)
		{
			TextRender()->TextColor(1.0f, 0.4f, 0.4f, 1.0f);
			Ui()->DoLabel(&RestartWarning, Localize("DDNet Client needs to be restarted to complete update!"), 14.0f, TEXTALIGN_ML);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
		}
		else
		{
			Ui()->DoLabel(&RestartWarning, Localize("You must restart the game for all settings to take effect."), 14.0f, TEXTALIGN_ML);
		}

		static CButtonContainer s_RestartButton;
		if(DoButton_Menu(&s_RestartButton, Localize("Restart"), 0, &RestartButton))
		{
			if(Client()->State() == IClient::STATE_ONLINE || GameClient()->Editor()->HasUnsavedData())
			{
				m_Popup = POPUP_RESTART;
			}
			else
			{
				Client()->Restart();
			}
		}
	}

	// 主题色：导航栏右下角的小太阳。弹层由 CUi 统一管理（点外/Esc 收起，且会先于菜单 Esc 被消费）。
	static CButtonContainer s_ClayPaletteButton;
	static SPopupMenuId s_ClayPalettePopupId;
	CUIRect ThemeButton(TabBar.x + TabBar.w - 16.0f - 26.0f, TabBar.y + TabBar.h - 16.0f - 26.0f, 26.0f, 26.0f);
	const bool PaletteOpen = Ui()->IsPopupOpen(&s_ClayPalettePopupId);
	const bool PaletteHovered = Ui()->MouseHovered(&ThemeButton);
	if(Ui()->DoButtonLogic(&s_ClayPaletteButton, g_Config.m_ClClayPalette, &ThemeButton, BUTTONFLAG_LEFT) && !PaletteOpen)
	{
		const float PopupW = 244.0f;
		const float PopupH = 54.0f;
		SPopupMenuProperties Props;
		Props.m_BorderColor = UiClayAccent(0.72f);
		Props.m_BackgroundColor = UiClayBaseShade(0.78f, 0.98f);
		Ui()->DoPopupMenu(&s_ClayPalettePopupId, ThemeButton.x + ThemeButton.w - PopupW, ThemeButton.y - PopupH - 8.0f, PopupW, PopupH, Ui(), RenderClayPalettePopup, Props);
	}
	ThemeButton.Draw(UiClayBaseShade(0.92f, PaletteOpen ? 0.94f : 0.74f), IGraphics::CORNER_ALL, 13.0f);
	ThemeButton.Draw(UiClayAccent((PaletteOpen ? 0.22f : (PaletteHovered ? 0.16f : 0.08f))), IGraphics::CORNER_ALL, 13.0f);
	UiClayButton(Graphics(), ThemeButton, 13.0f, PaletteOpen || PaletteHovered);
	RenderClayThemeSun(Graphics(), ThemeButton, UiClayAccent((PaletteOpen || PaletteHovered) ? 1.0f : 0.86f));
}

bool CMenus::RenderHslaScrollbars(CUIRect *pRect, unsigned int *pColor, bool Alpha, float DarkestLight)
{
	const unsigned PrevPackedColor = *pColor;
	ColorHSLA Color(*pColor, Alpha);
	const ColorHSLA OriginalColor = Color;
	const char *apLabels[] = {Localize("Hue"), Localize("Sat."), Localize("Lht."), Localize("Alpha")};
	const float SizePerEntry = 20.0f;
	const float MarginPerEntry = 5.0f;
	const float PreviewMargin = 2.5f;
	const float PreviewHeight = 40.0f + 2 * PreviewMargin;
	const float OffY = (SizePerEntry + MarginPerEntry) * (3 + (Alpha ? 1 : 0)) - PreviewHeight;

	CUIRect Preview;
	pRect->VSplitLeft(PreviewHeight, &Preview, pRect);
	Preview.HSplitTop(OffY / 2.0f, nullptr, &Preview);
	Preview.HSplitTop(PreviewHeight, &Preview, nullptr);

	Preview.Draw(ColorRGBA(0.15f, 0.15f, 0.15f, 1.0f), IGraphics::CORNER_ALL, 4.0f + PreviewMargin);
	Preview.Margin(PreviewMargin, &Preview);
	Preview.Draw(color_cast<ColorRGBA>(Color.UnclampLighting(DarkestLight)), IGraphics::CORNER_ALL, 4.0f + PreviewMargin);

	auto &&RenderHueRect = [&](CUIRect *pColorRect) {
		float CurXOff = pColorRect->x;
		const float SizeColor = pColorRect->w / 6;

		// red to yellow
		{
			Graphics()->SetColor4(
				ColorRGBA(1, 0, 0, 1),
				ColorRGBA(1, 1, 0, 1),
				ColorRGBA(1, 1, 0, 1),
				ColorRGBA(1, 0, 0, 1));

			IGraphics::CFreeformItem Freeform(
				CurXOff, pColorRect->y,
				CurXOff + SizeColor, pColorRect->y,
				CurXOff, pColorRect->y + pColorRect->h,
				CurXOff + SizeColor, pColorRect->y + pColorRect->h);
			Graphics()->QuadsDrawFreeform(&Freeform, 1);
		}

		// yellow to green
		CurXOff += SizeColor;
		{
			Graphics()->SetColor4(
				ColorRGBA(1, 1, 0, 1),
				ColorRGBA(0, 1, 0, 1),
				ColorRGBA(0, 1, 0, 1),
				ColorRGBA(1, 1, 0, 1));

			IGraphics::CFreeformItem Freeform(
				CurXOff, pColorRect->y,
				CurXOff + SizeColor, pColorRect->y,
				CurXOff, pColorRect->y + pColorRect->h,
				CurXOff + SizeColor, pColorRect->y + pColorRect->h);
			Graphics()->QuadsDrawFreeform(&Freeform, 1);
		}

		CurXOff += SizeColor;
		// green to turquoise
		{
			Graphics()->SetColor4(
				ColorRGBA(0, 1, 0, 1),
				ColorRGBA(0, 1, 1, 1),
				ColorRGBA(0, 1, 1, 1),
				ColorRGBA(0, 1, 0, 1));

			IGraphics::CFreeformItem Freeform(
				CurXOff, pColorRect->y,
				CurXOff + SizeColor, pColorRect->y,
				CurXOff, pColorRect->y + pColorRect->h,
				CurXOff + SizeColor, pColorRect->y + pColorRect->h);
			Graphics()->QuadsDrawFreeform(&Freeform, 1);
		}

		CurXOff += SizeColor;
		// turquoise to blue
		{
			Graphics()->SetColor4(
				ColorRGBA(0, 1, 1, 1),
				ColorRGBA(0, 0, 1, 1),
				ColorRGBA(0, 0, 1, 1),
				ColorRGBA(0, 1, 1, 1));

			IGraphics::CFreeformItem Freeform(
				CurXOff, pColorRect->y,
				CurXOff + SizeColor, pColorRect->y,
				CurXOff, pColorRect->y + pColorRect->h,
				CurXOff + SizeColor, pColorRect->y + pColorRect->h);
			Graphics()->QuadsDrawFreeform(&Freeform, 1);
		}

		CurXOff += SizeColor;
		// blue to purple
		{
			Graphics()->SetColor4(
				ColorRGBA(0, 0, 1, 1),
				ColorRGBA(1, 0, 1, 1),
				ColorRGBA(1, 0, 1, 1),
				ColorRGBA(0, 0, 1, 1));

			IGraphics::CFreeformItem Freeform(
				CurXOff, pColorRect->y,
				CurXOff + SizeColor, pColorRect->y,
				CurXOff, pColorRect->y + pColorRect->h,
				CurXOff + SizeColor, pColorRect->y + pColorRect->h);
			Graphics()->QuadsDrawFreeform(&Freeform, 1);
		}

		CurXOff += SizeColor;
		// purple to red
		{
			Graphics()->SetColor4(
				ColorRGBA(1, 0, 1, 1),
				ColorRGBA(1, 0, 0, 1),
				ColorRGBA(1, 0, 0, 1),
				ColorRGBA(1, 0, 1, 1));

			IGraphics::CFreeformItem Freeform(
				CurXOff, pColorRect->y,
				CurXOff + SizeColor, pColorRect->y,
				CurXOff, pColorRect->y + pColorRect->h,
				CurXOff + SizeColor, pColorRect->y + pColorRect->h);
			Graphics()->QuadsDrawFreeform(&Freeform, 1);
		}
	};

	auto &&RenderSaturationRect = [&](CUIRect *pColorRect, const ColorRGBA &CurColor) {
		ColorHSLA LeftColor = color_cast<ColorHSLA>(CurColor);
		ColorHSLA RightColor = color_cast<ColorHSLA>(CurColor);

		LeftColor.s = 0.0f;
		RightColor.s = 1.0f;

		const ColorRGBA LeftColorRGBA = color_cast<ColorRGBA>(LeftColor);
		const ColorRGBA RightColorRGBA = color_cast<ColorRGBA>(RightColor);

		Graphics()->SetColor4(LeftColorRGBA, RightColorRGBA, RightColorRGBA, LeftColorRGBA);

		IGraphics::CFreeformItem Freeform(
			pColorRect->x, pColorRect->y,
			pColorRect->x + pColorRect->w, pColorRect->y,
			pColorRect->x, pColorRect->y + pColorRect->h,
			pColorRect->x + pColorRect->w, pColorRect->y + pColorRect->h);
		Graphics()->QuadsDrawFreeform(&Freeform, 1);
	};

	auto &&RenderLightingRect = [&](CUIRect *pColorRect, const ColorRGBA &CurColor) {
		ColorHSLA LeftColor = color_cast<ColorHSLA>(CurColor);
		ColorHSLA RightColor = color_cast<ColorHSLA>(CurColor);

		LeftColor.l = DarkestLight;
		RightColor.l = 1.0f;

		const ColorRGBA LeftColorRGBA = color_cast<ColorRGBA>(LeftColor);
		const ColorRGBA RightColorRGBA = color_cast<ColorRGBA>(RightColor);

		Graphics()->SetColor4(LeftColorRGBA, RightColorRGBA, RightColorRGBA, LeftColorRGBA);

		IGraphics::CFreeformItem Freeform(
			pColorRect->x, pColorRect->y,
			pColorRect->x + pColorRect->w, pColorRect->y,
			pColorRect->x, pColorRect->y + pColorRect->h,
			pColorRect->x + pColorRect->w, pColorRect->y + pColorRect->h);
		Graphics()->QuadsDrawFreeform(&Freeform, 1);
	};

	auto &&RenderAlphaRect = [&](CUIRect *pColorRect, const ColorRGBA &CurColorFull) {
		const ColorRGBA LeftColorRGBA = color_cast<ColorRGBA>(color_cast<ColorHSLA>(CurColorFull).WithAlpha(0.0f));
		const ColorRGBA RightColorRGBA = color_cast<ColorRGBA>(color_cast<ColorHSLA>(CurColorFull).WithAlpha(1.0f));

		Graphics()->SetColor4(LeftColorRGBA, RightColorRGBA, RightColorRGBA, LeftColorRGBA);

		IGraphics::CFreeformItem Freeform(
			pColorRect->x, pColorRect->y,
			pColorRect->x + pColorRect->w, pColorRect->y,
			pColorRect->x, pColorRect->y + pColorRect->h,
			pColorRect->x + pColorRect->w, pColorRect->y + pColorRect->h);
		Graphics()->QuadsDrawFreeform(&Freeform, 1);
	};

	for(int i = 0; i < 3 + Alpha; i++)
	{
		CUIRect Button, Label;
		pRect->HSplitTop(SizePerEntry, &Button, pRect);
		pRect->HSplitTop(MarginPerEntry, nullptr, pRect);
		Button.VSplitLeft(140.0f, &Label, &Button);
		Label.VMargin(10.0f, &Label);

		Button.Draw(ColorRGBA(0.15f, 0.15f, 0.15f, 1.0f), IGraphics::CORNER_ALL, 1.0f);

		CUIRect Rail;
		Button.Margin(2.0f, &Rail);

		char aBuf[32];

		// Hue
		if(i == 0)
			str_format(aBuf, sizeof(aBuf), "%s: %.1f° (%03d)", apLabels[i], Color[i] * 360.0f, round_to_int(Color[i] * 255.0f));
		// Lht
		else if(i == 2)
		{
			// handle internal light clamping, see `UnclampLighting`
			float Lht = DarkestLight + Color[i] * (1.0f - DarkestLight);
			str_format(aBuf, sizeof(aBuf), "%s: %.1f%% (%03d)", apLabels[i], Lht * 100.0f, round_to_int(Color[i] * 255.0f));
		}
		// Sat and Alpha
		else
			str_format(aBuf, sizeof(aBuf), "%s: %.1f%% (%03d)", apLabels[i], Color[i] * 100.0f, round_to_int(Color[i] * 255.0f));
		Ui()->DoLabel(&Label, aBuf, 12.0f, TEXTALIGN_ML);

		ColorRGBA HandleColor;
		Graphics()->TextureClear();
		Graphics()->TrianglesBegin();
		if(i == 0)
		{
			RenderHueRect(&Rail);
			HandleColor = color_cast<ColorRGBA>(ColorHSLA(Color.h, 1.0f, 0.5f, 1.0f));
		}
		else if(i == 1)
		{
			RenderSaturationRect(&Rail, color_cast<ColorRGBA>(ColorHSLA(Color.h, 1.0f, 0.5f, 1.0f)));
			HandleColor = color_cast<ColorRGBA>(ColorHSLA(Color.h, Color.s, 0.5f, 1.0f));
		}
		else if(i == 2)
		{
			RenderLightingRect(&Rail, color_cast<ColorRGBA>(ColorHSLA(Color.h, Color.s, 0.5f, 1.0f)));
			HandleColor = color_cast<ColorRGBA>(ColorHSLA(Color.h, Color.s, Color.l, 1.0f).UnclampLighting(DarkestLight));
		}
		else if(i == 3)
		{
			RenderAlphaRect(&Rail, color_cast<ColorRGBA>(ColorHSLA(Color.h, Color.s, Color.l, 1.0f).UnclampLighting(DarkestLight)));
			HandleColor = color_cast<ColorRGBA>(Color.UnclampLighting(DarkestLight));
		}
		Graphics()->TrianglesEnd();

		Color[i] = Ui()->DoScrollbarH(&((char *)pColor)[i], &Button, Color[i], &HandleColor);
	}

	if(OriginalColor != Color)
	{
		*pColor = Color.Pack(Alpha);
	}
	return PrevPackedColor != *pColor;
}
