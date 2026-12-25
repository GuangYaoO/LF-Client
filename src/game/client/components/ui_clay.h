/* 粘土质感公共层：设置页与记分板共用同一套边光参数。
   全部是文件内 static，头文件被多个 TU 包含时各自烘一份贴图，互不冲突。

   注意 QuadsDrawTL 的顶点纹理坐标顺序是顺时针 TL, TR, BR, BL
   （graphics_threaded.h 的 QuadsDrawTLImpl 里 index2 落在右下角），
   之前按 TL,TR,BL,BR 传会沿四边形对角线撕出一道斜缝。

   边光带不能铺满整块矩形：矩形四角在圆角之外是空的，铺满会在四个角
   各留下一块突出去的色斑。所以上下带左右缩进一个圆角半径、左右带上下
   缩进一个圆角半径，并把 UV 同步收进同样的比例，衰减曲线位置不变。 */
#ifndef GAME_CLIENT_COMPONENTS_UI_CLAY_H
#define GAME_CLIENT_COMPONENTS_UI_CLAY_H

#include <engine/graphics.h>

#include "ui_clay_palette.h"

#include <algorithm>
#include <cmath>

static IGraphics::CTextureHandle s_UiClayFaceTex;
static bool s_UiClayFaceTried = false;
static IGraphics::CTextureHandle s_UiClayRimTex;
static bool s_UiClayRimTried = false;

// 左右两侧的软化：靠边 8% 收到 0，避免贴图在左右露出直边
static float UiClaySideFade(float u)
{
	const float e = std::min(u, 1.0f - u) / 0.08f;
	const float t = std::clamp(e, 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

static void UiClayEnsureTextures(IGraphics *pGfx)
{
	if(!s_UiClayFaceTried)
	{
		s_UiClayFaceTried = true;
		// 512x512 竖向渐变，逐点加 +-1 抖动打散 8 位 alpha 的色带
		const int W = 512;
		const int H = 512;
		CImageInfo Image;
		Image.m_Width = W;
		Image.m_Height = H;
		Image.m_Format = CImageInfo::FORMAT_RGBA;
		Image.Allocate();
		uint32_t Seed = 0x9e3779b9u;
		for(int y = 0; y < H; y++)
		{
			const float v = (y + 0.5f) / (float)H;
			const float Vert = std::clamp(1.0f - v, 0.0f, 1.0f);
			const float V = Vert * Vert * (0.35f + 0.65f * Vert);
			for(int x = 0; x < W; x++)
			{
				Seed = Seed * 1664525u + 1013904223u;
				const float Dither = (float)((Seed >> 24) & 3u) * 0.5f - 0.75f;
				const float u = (x + 0.5f) / (float)W;
				const float A = V * UiClaySideFade(u);
				const int Alpha = (int)(A * 255.0f + Dither + 0.5f);
				uint8_t *p = Image.m_pData + ((size_t)y * W + x) * 4;
				p[0] = 255;
				p[1] = 255;
				p[2] = 255;
				p[3] = (uint8_t)std::clamp(Alpha, 0, 255);
			}
		}
		s_UiClayFaceTex = pGfx->LoadTextureRawMove(Image, 0);
	}

	if(!s_UiClayRimTried)
	{
		s_UiClayRimTried = true;
		// 64x32 边光：从边往里约 12px 内指数衰减
		const int W = 64;
		const int H = 32;
		CImageInfo Image;
		Image.m_Width = W;
		Image.m_Height = H;
		Image.m_Format = CImageInfo::FORMAT_RGBA;
		Image.Allocate();
		for(int y = 0; y < H; y++)
		{
			const float Vert = expf(-(float)y / 5.0f);
			for(int x = 0; x < W; x++)
			{
				const float u = (x + 0.5f) / (float)W;
				const float A = Vert * UiClaySideFade(u);
				uint8_t *p = Image.m_pData + ((size_t)y * W + x) * 4;
				p[0] = 255;
				p[1] = 255;
				p[2] = 255;
				p[3] = (uint8_t)(A * 255.0f + 0.5f);
			}
		}
		s_UiClayRimTex = pGfx->LoadTextureRawMove(Image, 0);
	}
}

// UV 按顺时针 TL, TR, BR, BL 传入
static void UiClayQuad(IGraphics *pGfx, IGraphics::CTextureHandle Tex, const CUIRect &Rect, const ColorRGBA &Color,
	float TLu, float TLv, float TRu, float TRv, float BRu, float BRv, float BLu, float BLv)
{
	pGfx->BlendNormal();
	pGfx->WrapClamp();
	pGfx->TextureSet(Tex);
	pGfx->QuadsBegin();
	pGfx->QuadsSetSubsetFree(TLu, TLv, TRu, TRv, BRu, BRv, BLu, BLv);
	pGfx->SetColor(Color.r, Color.g, Color.b, Color.a);
	const IGraphics::CQuadItem Quad(Rect.x, Rect.y, Rect.w, Rect.h);
	pGfx->QuadsDrawTL(&Quad, 1);
	pGfx->QuadsEnd();
	pGfx->WrapNormal();
}

// 上下两条横带：左右各缩进圆角半径，避开圆角外那两块空区域
static void UiClayBandH(IGraphics *pGfx, const CUIRect &Rect, float Inset, float Y, float H,
	const ColorRGBA &Color, bool BrightAtTop)
{
	const float W = Rect.w - Inset * 2.0f;
	if(W <= 1.0f || H <= 0.5f)
		return;
	// UV 仍走满 0..1：贴图两端的 8% 淡出必须落在带子自己的两端，
	// 若按缩进比例把 UV 收进来，带子末端会停在淡出中途，出现一道硬竖边
	const float u0 = 0.0f;
	const float u1 = 1.0f;
	const CUIRect Band(Rect.x + Inset, Y, W, H);
	if(BrightAtTop)
		UiClayQuad(pGfx, s_UiClayRimTex, Band, Color, u0, 0.0f, u1, 0.0f, u1, 1.0f, u0, 1.0f);
	else
		UiClayQuad(pGfx, s_UiClayRimTex, Band, Color, u0, 1.0f, u1, 1.0f, u1, 0.0f, u0, 0.0f);
}

// 左右两条竖带：上下各缩进圆角半径（贴图旋转 90 度，v 沿水平方向走）
static void UiClayBandV(IGraphics *pGfx, const CUIRect &Rect, float Inset, float X, float W,
	const ColorRGBA &Color, bool BrightAtLeft)
{
	const float H = Rect.h - Inset * 2.0f;
	if(H <= 1.0f || W <= 0.5f)
		return;
	const float v0 = 0.0f;
	const float v1 = 1.0f;
	const CUIRect Band(X, Rect.y + Inset, W, H);
	if(BrightAtLeft)
		UiClayQuad(pGfx, s_UiClayRimTex, Band, Color, 0.0f, v0, 0.0f, v1, 1.0f, v1, 1.0f, v0);
	else
		UiClayQuad(pGfx, s_UiClayRimTex, Band, Color, 0.0f, v1, 0.0f, v0, 1.0f, v0, 1.0f, v1);
}

// 整块面板的粘土：上亮下暗的主体 + 四边柔光
static void UiClayPanel(IGraphics *pGfx, const CUIRect &Rect, float Rounding, float Strength = 1.0f)
{
	UiClayEnsureTextures(pGfx);
	Strength *= UiClayRimScale();
	if(!s_UiClayFaceTex.IsValid() || Rect.w <= 24.0f || Rect.h <= 24.0f || Strength <= 0.0f)
		return;

	// 缩进只让出 45% 的圆角半径：让满额会让光在圆角弧线之前就淡完，四角发死。
	// 45% 时带子末端落在弧线内侧，且那里的 alpha 已经淡到 0，既不溢出也不出现硬边。
	const float In = Rounding * 0.45f;

	UiClayQuad(pGfx, s_UiClayFaceTex, Rect, UiClayHighlight(0.16f * Strength),
		0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f);

	// 边光带要够长才像光，太窄就是一条横带：上下各占一半高度、最多 72px
	const float L = std::min(20.0f, Rect.w * 0.5f);
	const float T = std::min(72.0f, Rect.h * 0.5f);
	UiClayBandH(pGfx, Rect, In, Rect.y, T, UiClayHighlight(0.14f * Strength), true);
	UiClayBandH(pGfx, Rect, In, Rect.y + Rect.h - T, T, ColorRGBA(0.0f, 0.0f, 0.0f, 0.20f * Strength), false);
	UiClayBandV(pGfx, Rect, In, Rect.x, L, UiClayHighlight(0.10f * Strength), true);
	UiClayBandV(pGfx, Rect, In, Rect.x + Rect.w - L, L, UiClayHighlight(0.10f * Strength), false);
}

// 按钮用轻量版：只顶亮 + 底暗，不铺整块渐变，免得糊掉文字
static void UiClayButton(IGraphics *pGfx, const CUIRect &Rect, float Rounding, bool Strong)
{
	UiClayEnsureTextures(pGfx);
	if(!s_UiClayRimTex.IsValid() || Rect.h < 8.0f || Rect.w < 8.0f)
		return;
	const float Rim = UiClayRimScale();
	const float In = Rounding * 0.45f;
	const float Band = std::min(Rect.h * (Strong ? 0.48f : 0.45f), Strong ? 16.0f : 14.0f);
	const float TopA = (Strong ? 0.33f : 0.15f) * Rim;
	const float BotA = (Strong ? 0.35f : 0.16f) * Rim;
	UiClayBandH(pGfx, Rect, In, Rect.y, Band, UiClayHighlight(TopA), true);
	UiClayBandH(pGfx, Rect, In, Rect.y + Rect.h - Band, Band, ColorRGBA(0.0f, 0.0f, 0.0f, BotA), false);
}

#endif
