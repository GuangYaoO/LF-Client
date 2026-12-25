/* 粘土皮肤色板：设置页主题色。

   所有颜色都从这张小表派生，贴图本身是纯白 alpha 蒙版，所以切换时不需要重建任何资源，
   下一次绘制就生效。第 0 套按旧版深海蓝的实测色值取，保证默认观感不变。 */
#ifndef GAME_CLIENT_COMPONENTS_UI_CLAY_PALETTE_H
#define GAME_CLIENT_COMPONENTS_UI_CLAY_PALETTE_H

#include <base/color.h>
#include <engine/shared/config.h>

#include <algorithm>

struct SUiClayPalette
{
	const char *m_pName;
	ColorRGBA m_Base;
	ColorRGBA m_Accent;
	float m_Rim;
};

static const SUiClayPalette s_aUiClayPalettes[] = {
	{"深海蓝", ColorRGBA(0xFF1C2233u, true), ColorRGBA(0.42f, 0.62f, 1.00f, 1.0f), 1.00f},
	{"靛紫", ColorRGBA(0xFF2D2458u, true), ColorRGBA(0xFFB69CFFu, true), 1.06f},
	{"墨绿", ColorRGBA(0xFF164A3Du, true), ColorRGBA(0xFF69E0BEu, true), 0.96f},
	{"暖褐", ColorRGBA(0xFF503423u, true), ColorRGBA(0xFFF5B76Fu, true), 0.92f},
	{"石墨", ColorRGBA(0xFF323A4Au, true), ColorRGBA(0xFFBCCBE0u, true), 1.12f},
	{"胭脂", ColorRGBA(0xFF4C243Au, true), ColorRGBA(0xFFFF8FB2u, true), 1.04f},
};

static int UiClayPaletteIndex()
{
	return std::clamp(g_Config.m_ClClayPalette, 0, (int)(sizeof(s_aUiClayPalettes) / sizeof(s_aUiClayPalettes[0])) - 1);
}

static int UiClayPaletteCount()
{
	return (int)(sizeof(s_aUiClayPalettes) / sizeof(s_aUiClayPalettes[0]));
}

static const SUiClayPalette &UiClayPalette()
{
	return s_aUiClayPalettes[UiClayPaletteIndex()];
}

static ColorRGBA UiClayBase(float Alpha = 1.0f)
{
	return UiClayPalette().m_Base.WithAlpha(Alpha);
}

static ColorRGBA UiClayBaseShade(float Shade, float Alpha = 1.0f)
{
	ColorRGBA Color = UiClayBase(Alpha);
	Color.r *= Shade;
	Color.g *= Shade;
	Color.b *= Shade;
	return Color;
}

static ColorRGBA UiClayAccent(float Alpha = 1.0f)
{
	return UiClayPalette().m_Accent.WithAlpha(Alpha);
}

static bool UiClayIsDefault()
{
	return UiClayPaletteIndex() == 0;
}

// 非默认主题的次要文字：不要把原来的冷蓝色混进暖色主题里，而是从主色提亮成柔和的浅色。
static ColorRGBA UiClayLightText(float Alpha = 1.0f)
{
	if(UiClayIsDefault())
		return ColorRGBA(0.93f, 0.95f, 1.0f, Alpha);
	const ColorRGBA Accent = UiClayPalette().m_Accent;
	return ColorRGBA(
		Accent.r + (1.0f - Accent.r) * 0.72f,
		Accent.g + (1.0f - Accent.g) * 0.72f,
		Accent.b + (1.0f - Accent.b) * 0.72f,
		Alpha);
}

// 粘土边光：默认蓝保持原来的白光，其余主题用主色当高光，让玻璃和按钮也有主题色。
static ColorRGBA UiClayHighlight(float Alpha = 1.0f)
{
	return UiClayIsDefault() ? ColorRGBA(1.0f, 1.0f, 1.0f, Alpha) : UiClayAccent(Alpha);
}

// 列表行/次要选中底色：第 0 套保持原来的柔和蓝，其余主题取主色的稍暗版本。
static ColorRGBA UiClayAccentSoft(float Alpha = 1.0f)
{
	if(UiClayPaletteIndex() == 0)
		return ColorRGBA(0.36f, 0.55f, 0.95f, Alpha);
	ColorRGBA Color = UiClayPalette().m_Accent.Multiply(0.88f);
	Color.a = Alpha;
	return Color;
}

// 滑条/滚动条手柄：默认仍是旧版的冷白，其余主题染上对应的亮主色。
static ColorRGBA UiClayHandle(float Alpha = 1.0f, bool Bright = false)
{
	if(UiClayPaletteIndex() == 0)
		return Bright ? ColorRGBA(0.82f, 0.87f, 0.98f, Alpha) : ColorRGBA(0.80f, 0.85f, 0.97f, Alpha);
	const ColorRGBA Accent = UiClayPalette().m_Accent;
	const float Mix = Bright ? 0.46f : 0.36f;
	return ColorRGBA(
		Accent.r + (1.0f - Accent.r) * Mix,
		Accent.g + (1.0f - Accent.g) * Mix,
		Accent.b + (1.0f - Accent.b) * Mix,
		Alpha);
}

static float UiClayRimScale()
{
	return UiClayPalette().m_Rim;
}

#endif
