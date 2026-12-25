/* 粘土控件层：滑条 / 复选框 / 菜单按钮 / 列表行的外观。

   和 ui_clay.h 的关系：那边是贴图与"面板/按钮"两种基础件，这边是控件级外观。
   两份都保持 header-only + 全 static，加文件不用改 CMake，代价只是每个 TU 各烘一份贴图。

   约定：只换外观，不动交互。所有函数都是"已经算好矩形之后把外观画出来"，
   点击仍然由原来的 DoButtonLogic / DoScrollbarH 处理，矩形还是同一个，
   所以不会出现"看着能点但点不中"。

   颜色沿用深海蓝那套（0.36, 0.55, 0.95 当主色），亮面靠 UiClayButton 的上下边光带，
   暗面靠 UiClayInset 的内阴影，两者都不含具体色相，换 palette 时只要改这里的 Fill 值。 */
#ifndef GAME_CLIENT_COMPONENTS_UI_CLAY_CONTROLS_H
#define GAME_CLIENT_COMPONENTS_UI_CLAY_CONTROLS_H

#include "ui_clay.h"

#include <engine/graphics.h>

#include <algorithm>

// 内凹槽：深色底 + 上沿内阴影 + 下沿极淡反光。滑条轨道、复选框都拿它打底。
static void UiClayInset(IGraphics *pGfx, const CUIRect &Rect, float Rounding, float Strength)
{
	Strength *= UiClayRimScale();
	if(Rect.w <= 2.0f || Rect.h <= 2.0f || Strength <= 0.0f)
		return;
	UiClayEnsureTextures(pGfx);
	Rect.Draw(ColorRGBA(0.0f, 0.0f, 0.0f, 0.26f * Strength), IGraphics::CORNER_ALL, Rounding);

	// 光从上面来：内凹的上沿背光（暗），下沿靠近光源（微亮）
	const float In = std::max(Rounding * 0.45f, 0.5f);
	const float Band = std::min(Rect.h * 0.55f, 10.0f);
	UiClayBandH(pGfx, Rect, In, Rect.y, Band, ColorRGBA(0.0f, 0.0f, 0.0f, 0.34f * Strength), true);
	UiClayBandH(pGfx, Rect, In, Rect.y + Rect.h - Band, Band, UiClayHighlight(0.09f * Strength), false);
}

// 水平滑条：扁胶囊轨道（内凹）+ 胶囊滑块（凸起）
static void UiClaySliderH(IGraphics *pGfx, const CUIRect &Rail, const CUIRect &Handle, bool Hovered, bool Active)
{
	CUIRect Track = Rail;
	const float TrackH = std::min(7.0f, Rail.h);
	Track.y = Rail.y + (Rail.h - TrackH) * 0.5f;
	Track.h = TrackH;
	UiClayInset(pGfx, Track, TrackH * 0.5f, 1.0f);

	if(Handle.w <= 1.0f || Handle.h <= 1.0f)
		return;
	const float Rounding = Handle.h * 0.42f;
	const float Alpha = Active ? 0.95f : (Hovered ? 0.86f : 0.72f);
	Handle.Draw(UiClayHandle(Alpha, false), IGraphics::CORNER_ALL, Rounding);
	UiClayButton(pGfx, Handle, Rounding, Active || Hovered);
}

// 复选框：小方槽 + 选中时一块凸起的彩色圆角块（里面的对勾仍由调用方画）
static void UiClayCheckBox(IGraphics *pGfx, const CUIRect &Box, bool Checked, bool Hovered)
{
	UiClayInset(pGfx, Box, 4.0f, 1.0f);
	if(!Checked)
		return;
	CUIRect Fill = Box;
	Fill.Margin(3.5f, &Fill);
	if(Fill.w <= 1.0f || Fill.h <= 1.0f)
		return;
	ColorRGBA Color = UiClayIsDefault() ? ColorRGBA(0.40f, 0.58f, 0.96f) : UiClayAccent();
	Color.a = Hovered ? 0.95f : 0.86f;
	Fill.Draw(Color, IGraphics::CORNER_ALL, 3.0f);
	UiClayButton(pGfx, Fill, 3.0f, true);
}

// 菜单按钮：半透明填充 + 上下边光。Checked 时略亮并加强边光。
static void UiClayMenuButton(IGraphics *pGfx, const CUIRect &Rect, int Corners, float Rounding, bool Checked, float ColorMul)
{
	if(Rect.w <= 1.0f || Rect.h <= 1.0f)
		return;
	const float Base = 0.10f * ColorMul + (Checked ? 0.16f : 0.0f);
	if(!UiClayIsDefault() && Checked)
	{
		Rect.Draw(UiClayBaseShade(0.68f, 0.94f), Corners, Rounding);
		Rect.Draw(UiClayAccent(0.28f * ColorMul), Corners, Rounding);
	}
	else
	{
		Rect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Base), Corners, Rounding);
	}
	// 边光带只能铺在矩形的四条直边上，圆角分块（CORNER_L/R 之类）时按整块画，
	// 多出来的那一侧会被相邻按钮盖住，肉眼看不出来
	UiClayButton(pGfx, Rect, Rounding, Checked);
}

// 文本输入框：内凹深槽，聚焦时外圈留一圈 1.5px 的柔光
static void UiClayTextInput(IGraphics *pGfx, const CUIRect &Rect, bool Focused, bool Hovered)
{
	if(Rect.w <= 2.0f || Rect.h <= 2.0f)
		return;
	UiClayInset(pGfx, Rect, 5.0f, 1.0f);
	if(!Focused && !Hovered)
		return;
	Rect.Draw(UiClayAccent(Focused ? 0.30f : 0.14f), IGraphics::CORNER_ALL, 5.0f);
	CUIRect Inner = Rect;
	Inner.Margin(1.5f, &Inner);
	UiClayInset(pGfx, Inner, 4.5f, 1.0f);
}

// 滚动条（横竖通用）：暗色胶囊轨道 + 亮色胶囊滑块
static void UiClayScrollbar(IGraphics *pGfx, const CUIRect &Rail, const CUIRect &Slider, bool Hovered)
{
	if(Rail.w <= 1.0f || Rail.h <= 1.0f)
		return;
	Rail.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_ALL, std::min(Rail.w, Rail.h) * 0.5f);
	if(Slider.w <= 1.0f || Slider.h <= 1.0f)
		return;
	const float Rounding = std::min(Slider.w, Slider.h) * 0.5f;
	Slider.Draw(UiClayHandle(Hovered ? 0.88f : 0.64f, true), IGraphics::CORNER_ALL, Rounding);
	UiClayButton(pGfx, Slider, Rounding, Hovered);
}

// 列表行：不画分隔线，靠底色区分。选中是一块柔和彩底，悬停只是很淡的提亮。
static void UiClayListRow(IGraphics *pGfx, const CUIRect &Rect, bool Selected, bool Hovered, float Rounding)
{
	if(Rect.w <= 1.0f || Rect.h <= 1.0f)
		return;
	if(Selected)
	{
		Rect.Draw(UiClayAccentSoft(0.28f), IGraphics::CORNER_ALL, Rounding);
		UiClayButton(pGfx, Rect, Rounding, false);
	}
	else if(Hovered)
	{
		Rect.Draw(UiClayIsDefault() ? ColorRGBA(1.0f, 1.0f, 1.0f, 0.07f) : UiClayAccent(0.10f), IGraphics::CORNER_ALL, Rounding);
	}
}

#endif
