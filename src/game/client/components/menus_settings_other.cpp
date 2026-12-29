/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "menus.h"

#include "ui_clay.h"
#include "quickpie.h"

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

// 粘土层统一放在 ui_clay.h，设置页与记分板共用；这里只保留调用别名
static void DrawGlassPanel(IGraphics *pGfx, const CUIRect &Rect, float Rounding)
{
	UiClayPanel(pGfx, Rect, Rounding);
}

static void DrawClayButton(IGraphics *pGfx, const CUIRect &Rect, float Rounding)
{
	UiClayButton(pGfx, Rect, Rounding, false);
}

static void DrawClayButtonStrong(IGraphics *pGfx, const CUIRect &Rect, float Rounding)
{
	UiClayButton(pGfx, Rect, Rounding, true);
}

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

// ---------------------------------------------------------------------------
// 键位页鼠标示意图。和快捷饼同一个思路：每个像素按到轮廓/圆角矩形的距离算
// 覆盖率，烘焙成一张小贴图（按悬停的部件缓存），不再用十来个半透明圆角矩形
// 硬拼——之前机身颜色几乎等于卡片底色、左右键是两块亮板、滚轮和侧键是粗胶囊，
// 叠在一起像几块贴纸。烘焙版有完整的机身轮廓、竖向渐变、细接缝和金属滚轮，
// 每个可点的部件还有自己的悬停配色。
// ---------------------------------------------------------------------------
enum
{
	MOUSE_DIAGRAM_W = 100,
	MOUSE_DIAGRAM_H = 112,
	MOUSE_DIAGRAM_BODY_X = 8,
	MOUSE_DIAGRAM_BODY_Y = 3,
	MOUSE_DIAGRAM_BODY_W = 84,
	MOUSE_DIAGRAM_BODY_H = 104,
	MOUSE_DIAGRAM_SS = 3, // 每轴 3 倍超采样：贴图仍按逻辑尺寸 100×112 显示
	MOUSE_DIAGRAM_SHADOW_SHIFT = 8, // 3× 样本的向下偏移 = 2.67 逻辑像素
};

enum
{
	MOUSE_HOVER_LEFT = 1 << 0,
	MOUSE_HOVER_RIGHT = 1 << 1,
	MOUSE_HOVER_WHEEL = 1 << 2,
	MOUSE_HOVER_SIDE1 = 1 << 3,
	MOUSE_HOVER_SIDE2 = 1 << 4,
};

static const float s_MouseSplitY = 39.5f;
static const float s_MouseSlotTop = 4.0f;
static const float s_MouseSlotW = 17.0f;
static const float s_MouseSlotH = 27.0f;
static const float s_MouseWheelTop = 8.0f;
static const float s_MouseWheelH = 22.0f;
static const float s_MouseWheelHalfW = 5.0f;
static const float s_MouseSideW = 18.0f;
static const float s_MouseSideX = 8.0f;
static const float s_MouseSideY[2] = {49.0f, 69.5f};
static const float s_MouseSideH[2] = {18.0f, 18.5f};

// 机身半宽随纵向位置变化：上半段是饱满的圆顶，下半段稍收，近似一枚现代鼠标的俯视线稿
static float MouseDiagramHalfWidth(float Y)
{
	const float V = Y / (float)MOUSE_DIAGRAM_BODY_H;
	if(V <= 0.0f || V >= 1.0f)
		return 0.0f;
	const float Vc = 0.40f, TopPow = 2.35f, BotPow = 2.75f;
	float Shape;
	if(V <= Vc)
		Shape = powf(1.0f - powf((Vc - V) / Vc, TopPow), 1.0f / TopPow);
	else
		Shape = powf(1.0f - powf((V - Vc) / (1.0f - Vc), BotPow), 1.0f / BotPow);
	return (float)MOUSE_DIAGRAM_BODY_W * 0.5f * Shape;
}

// 机身右半轮廓折线（局部坐标，左上角为原点，从顶部中点到底部中点）。
// 轮廓左右对称，求距离时把查询点镜像到右半再遍历，段数减半。
static const std::vector<vec2> &MouseDiagramOutline()
{
	static const std::vector<vec2> s_vOutline = []() {
		std::vector<vec2> v;
		const int N = 90;
		const float Vc = 0.40f * (float)MOUSE_DIAGRAM_BODY_H;
		const float HalfW = (float)MOUSE_DIAGRAM_BODY_W * 0.5f;
		for(int i = 0; i <= N; i++)
		{
			const float Y = Vc * (float)i / (float)N;
			v.emplace_back(HalfW + MouseDiagramHalfWidth(Y), Y);
		}
		for(int i = 1; i <= N; i++)
		{
			const float Y = Vc + ((float)MOUSE_DIAGRAM_BODY_H - Vc) * (float)i / (float)N;
			v.emplace_back(HalfW + MouseDiagramHalfWidth(Y), Y);
		}
		return v;
	}();
	return s_vOutline;
}

// 有符号距离（逻辑像素）：轮廓内为正
static float MouseDiagramBodyDistance(float X, float Y)
{
	const std::vector<vec2> &v = MouseDiagramOutline();
	const int Num = (int)v.size();
	const float CenterX = (float)MOUSE_DIAGRAM_BODY_W * 0.5f;
	const float Px = CenterX + fabsf(X - CenterX);
	float Best = 1e9f;
	for(int i = 0; i + 1 < Num; i++)
	{
		const vec2 &A = v[i];
		const vec2 &B = v[i + 1];
		const float Ax = B.x - A.x, Ay = B.y - A.y;
		const float Len2 = Ax * Ax + Ay * Ay;
		const float T = Len2 > 0.0f ? std::clamp(((Px - A.x) * Ax + (Y - A.y) * Ay) / Len2, 0.0f, 1.0f) : 0.0f;
		const float Dx = Px - (A.x + Ax * T), Dy = Y - (A.y + Ay * T);
		Best = std::min(Best, sqrtf(Dx * Dx + Dy * Dy));
	}
	const bool Inside = X >= 0.0f && X <= (float)MOUSE_DIAGRAM_BODY_W && Y >= 0.0f && Y <= (float)MOUSE_DIAGRAM_BODY_H &&
		fabsf(X - CenterX) <= MouseDiagramHalfWidth(Y);
	return Inside ? Best : -Best;
}

// 圆角矩形有符号距离（内负外正）；胶囊就是 r = 半宽 的特例
static float MouseDiagramRoundRectSdf(float X, float Y, float Cx, float Cy, float HalfW, float HalfH, float R)
{
	const float Qx = fabsf(X - Cx) - (HalfW - R);
	const float Qy = fabsf(Y - Cy) - (HalfH - R);
	const float Ox = std::max(Qx, 0.0f), Oy = std::max(Qy, 0.0f);
	return sqrtf(Ox * Ox + Oy * Oy) + std::min(std::max(Qx, Qy), 0.0f) - R;
}

static void MouseDiagramBlend(float *pColor, float R, float G, float B, float W)
{
	W = std::clamp(W, 0.0f, 1.0f);
	pColor[0] += (R - pColor[0]) * W;
	pColor[1] += (G - pColor[1]) * W;
	pColor[2] += (B - pColor[2]) * W;
}

// 3× 超采样的机身有符号距离场（只算一次，所有悬停状态共用）。样本 (ix,iy) 的
// 逻辑坐标是 ((ix+0.5)/SS, (iy+0.5)/SS)。
static const std::vector<float> &MouseDiagramDistanceField()
{
	static const std::vector<float> s_vField = []() {
		const int W = MOUSE_DIAGRAM_W * MOUSE_DIAGRAM_SS;
		const int H = MOUSE_DIAGRAM_H * MOUSE_DIAGRAM_SS;
		std::vector<float> v((size_t)W * H);
		for(int Y = 0; Y < H; Y++)
		{
			const float Sy = ((float)Y + 0.5f) / (float)MOUSE_DIAGRAM_SS - (float)MOUSE_DIAGRAM_BODY_Y;
			for(int X = 0; X < W; X++)
			{
				const float Sx = ((float)X + 0.5f) / (float)MOUSE_DIAGRAM_SS - (float)MOUSE_DIAGRAM_BODY_X;
				v[(size_t)Y * W + X] = MouseDiagramBodyDistance(Sx, Sy);
			}
		}
		return v;
	}();
	return s_vField;
}

// 每个输出像素取 3×3 个子样本：子样本内用硬边判定形状内外，颜色/渐变仍按浮点
// 求值，最后对预乘颜色和 alpha 做盒式平均。1 逻辑像素的直线正好落在整行/整列，
// 缩放后是干净的一条；圆弧和斜边靠 9 个样本得到平滑覆盖率，不再一格格的。
static IGraphics::CTextureHandle MouseDiagramMakeTexture(IGraphics *pGfx, int HoverMask)
{
	const int SS = MOUSE_DIAGRAM_SS;
	const int FieldW = MOUSE_DIAGRAM_W * SS;
	const std::vector<float> &vField = MouseDiagramDistanceField();

	CImageInfo Image;
	Image.m_Width = MOUSE_DIAGRAM_W;
	Image.m_Height = MOUSE_DIAGRAM_H;
	Image.m_Format = CImageInfo::FORMAT_RGBA;
	Image.Allocate();

	const float AccR = 0.38f, AccG = 0.86f, AccB = 0.94f; // 与键位页强调色一致
	const float CenterX = (float)MOUSE_DIAGRAM_BODY_W * 0.5f + 0.5f; // 滚轮/竖缝对准像素列中心
	const bool HoverL = (HoverMask & MOUSE_HOVER_LEFT) != 0;
	const bool HoverR = (HoverMask & MOUSE_HOVER_RIGHT) != 0;
	const bool HoverWheel = (HoverMask & MOUSE_HOVER_WHEEL) != 0;
	auto Lerp = [](float A, float B, float T) { return A + (B - A) * T; };
	auto Smooth = [](float E0, float E1, float X) {
		const float T = std::clamp((X - E0) / (E1 - E0), 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	};

	for(int Y = 0; Y < MOUSE_DIAGRAM_H; Y++)
	{
		for(int X = 0; X < MOUSE_DIAGRAM_W; X++)
		{
			float SumR = 0.0f, SumG = 0.0f, SumB = 0.0f, SumA = 0.0f;
			for(int Sy = 0; Sy < SS; Sy++)
			{
				const int Iy = Y * SS + Sy;
				const float Ly = ((float)Iy + 0.5f) / (float)SS - (float)MOUSE_DIAGRAM_BODY_Y;
				for(int Sx = 0; Sx < SS; Sx++)
				{
					const int Ix = X * SS + Sx;
					const float Lx = ((float)Ix + 0.5f) / (float)SS - (float)MOUSE_DIAGRAM_BODY_X;
					const float Sd = vField[(size_t)Iy * FieldW + Ix];

					// ---- 背景：只留一层向下偏移的柔和投影（预乘黑），逻辑偏移约 2.67px ----
					const float SdShadow = Iy >= MOUSE_DIAGRAM_SHADOW_SHIFT ? vField[(size_t)(Iy - MOUSE_DIAGRAM_SHADOW_SHIFT) * FieldW + Ix] : -1000.0f;
					const float BgA = Smooth(-5.0f, 5.5f, SdShadow) * 0.42f;

					// 机身外（硬边判定）：这个子样本只有黑色投影 / 透明
					if(Sd <= 0.0f)
					{
						SumA += BgA;
						continue;
					}

					// ---- 机身内：直通色，逐层按覆盖率混合 ----
					float aFg[3];
					if(Ly < s_MouseSplitY)
					{
						const float T = std::clamp(Ly / s_MouseSplitY, 0.0f, 1.0f);
						aFg[0] = Lerp(71.0f, 50.0f, T) / 255.0f;
						aFg[1] = Lerp(85.0f, 61.0f, T) / 255.0f;
						aFg[2] = Lerp(108.0f, 80.0f, T) / 255.0f;
					}
					else
					{
						const float T = std::clamp((Ly - s_MouseSplitY) / ((float)MOUSE_DIAGRAM_BODY_H - s_MouseSplitY), 0.0f, 1.0f);
						aFg[0] = Lerp(42.0f, 24.0f, T) / 255.0f;
						aFg[1] = Lerp(51.0f, 30.0f, T) / 255.0f;
						aFg[2] = Lerp(68.0f, 44.0f, T) / 255.0f;
					}
					auto Paint = [&](float R, float G, float B, float W) { MouseDiagramBlend(aFg, R, G, B, W); };

					// 顶部柔光：让圆顶亮一点
					const float Sheen = expf(-((Ly - 10.0f) / 11.0f) * ((Ly - 10.0f) / 11.0f)) *
						std::clamp(1.0f - fabsf(Lx - CenterX + 5.0f) / CenterX, 0.0f, 1.0f);
					Paint(0.80f, 0.88f, 1.0f, 0.065f * Sheen);

					// 左右键悬停：给上半区铺一层淡淡的强调色
					const float HovZone = Ly < s_MouseSplitY ? ((Lx < CenterX) ? (HoverL ? 1.0f : 0.0f) : (HoverR ? 1.0f : 0.0f)) : 0.0f;
					if(HovZone > 0.0f)
					{
						Paint(AccR, AccG, AccB, 0.17f * HovZone);
						Paint(1.0f, 1.0f, 1.0f, 0.035f * HovZone);
					}

					// 贴边的一圈内阴影，把机身"压"出一点厚度
					const float InnerSh = expf(-Sd / 3.2f);
					Paint(0.015f, 0.02f, 0.035f, 0.28f * InnerSh * std::clamp(1.0f - Ly / (float)MOUSE_DIAGRAM_BODY_H * 0.25f, 0.0f, 1.0f));

					// 外沿细亮边（上亮下淡），宽度 1.15 逻辑像素
					const bool InRim = Sd < 1.15f;
					const float Topness = std::clamp(1.0f - Ly / (float)MOUSE_DIAGRAM_BODY_H, 0.0f, 1.0f);
					if(InRim)
					{
						Paint(Lerp(0.56f, 0.66f, Topness), Lerp(0.63f, 0.76f, Topness), Lerp(0.75f, 0.90f, Topness),
							0.46f + 0.24f * Topness);
						if(HovZone > 0.0f)
							Paint(AccR, AccG, AccB, 0.35f * HovZone);
					}

					// 左右键之间的竖缝 + 按键区与掌托之间的横缝：都是正好 1 逻辑像素宽、对准整像素的实线
					const bool SeamH = fabsf(Ly - s_MouseSplitY) <= 0.5f;
					const bool SeamV = fabsf(Lx - CenterX) <= 0.5f && Ly <= s_MouseSplitY + 1.0f;
					if(SeamH || SeamV)
						Paint(0.025f, 0.035f, 0.055f, 0.62f);
					// 横缝下缘一道 1px 的淡反光，表现上下壳的接缝
					if(fabsf(Ly - (s_MouseSplitY + 1.5f)) <= 0.5f)
						Paint(0.66f, 0.75f, 0.92f, 0.10f);

					// ---- 滚轮槽：深色胶囊 + 内缘亮边 + 顶部阴影 ----
					const float SlotCy = s_MouseSlotTop + s_MouseSlotH * 0.5f;
					const float SdSlot = MouseDiagramRoundRectSdf(Lx, Ly, CenterX, SlotCy, s_MouseSlotW * 0.5f, s_MouseSlotH * 0.5f, s_MouseSlotW * 0.5f);
					if(SdSlot < 0.0f)
					{
						Paint(0.035f, 0.048f, 0.075f, 0.97f);
						const float SlotGrad = std::clamp(1.0f - Ly / (s_MouseSlotTop + s_MouseSlotH), 0.0f, 1.0f);
						Paint(0.075f, 0.10f, 0.15f, 0.35f * SlotGrad);
						const float SlotRim = std::clamp(1.2f + SdSlot, 0.0f, 1.0f);
						Paint(0.52f, 0.64f, 0.82f, SlotRim * 0.38f);
						Paint(0.01f, 0.015f, 0.025f, expf(-std::max(Ly - s_MouseSlotTop, 0.0f) / 3.0f) * 0.35f);
					}

					// ---- 滚轮：中间亮两侧暗的金属圆柱 + 细亮边 + 三道暗槽 ----
					const float WheelCy = s_MouseWheelTop + s_MouseWheelH * 0.5f;
					const float SdWheel = MouseDiagramRoundRectSdf(Lx, Ly, CenterX, WheelCy, s_MouseWheelHalfW, s_MouseWheelH * 0.5f, s_MouseWheelHalfW);
					if(SdWheel < 0.0f)
					{
						const float Nx = std::clamp((Lx - CenterX) / s_MouseWheelHalfW, -1.0f, 1.0f);
						const float Band = expf(-((Nx + 0.25f) / 0.58f) * ((Nx + 0.25f) / 0.58f));
						const float WheelDim = 1.0f - 0.16f * std::clamp((Ly - s_MouseWheelTop) / s_MouseWheelH, 0.0f, 1.0f);
						float WheelCol[3];
						WheelCol[0] = Lerp(0.25f, 0.55f, Band) * WheelDim;
						WheelCol[1] = Lerp(0.31f, 0.63f, Band) * WheelDim;
						WheelCol[2] = Lerp(0.42f, 0.76f, Band) * WheelDim;
						if(HoverWheel)
						{
							WheelCol[0] = Lerp(Lerp(WheelCol[0], AccR, 0.26f), 1.0f, 0.05f);
							WheelCol[1] = Lerp(Lerp(WheelCol[1], AccG, 0.26f), 1.0f, 0.05f);
							WheelCol[2] = Lerp(Lerp(WheelCol[2], AccB, 0.26f), 1.0f, 0.05f);
						}
						MouseDiagramBlend(aFg, WheelCol[0], WheelCol[1], WheelCol[2], 1.0f);
						const float WheelRim = std::clamp(1.15f + SdWheel, 0.0f, 1.0f);
						Paint(0.86f, 0.92f, 1.0f, WheelRim * (HoverWheel ? 0.67f : 0.42f));
						for(int g = 0; g < 3; g++)
						{
							const float Gy = s_MouseWheelTop + s_MouseWheelH * (0.28f + 0.22f * (float)g);
							const float SdGroove = MouseDiagramRoundRectSdf(Lx, Ly, CenterX, Gy, 2.4f, 0.60f, 0.60f);
							if(SdGroove < 0.0f)
								Paint(0.06f, 0.085f, 0.13f, 0.70f);
							const float SdGlint = MouseDiagramRoundRectSdf(Lx, Ly, CenterX, Gy + 1.25f, 2.3f, 0.42f, 0.42f);
							if(SdGlint < 0.0f)
								Paint(0.86f, 0.92f, 1.0f, 0.16f);
						}
					}

					// ---- 左侧两个侧键：小一号的蓝灰胶囊，悬停时亮成强调色 ----
					for(int s = 0; s < 2; s++)
					{
						const bool HoverSide = (HoverMask & (MOUSE_HOVER_SIDE1 << s)) != 0;
						const float Sy = s_MouseSideY[s], Sh = s_MouseSideH[s];
						const float SdSide = MouseDiagramRoundRectSdf(Lx, Ly, s_MouseSideX + s_MouseSideW * 0.5f, Sy + Sh * 0.5f,
							s_MouseSideW * 0.5f, Sh * 0.5f, 5.5f);
						if(SdSide >= 0.0f)
							continue;
						const float T = std::clamp((Ly - Sy) / Sh, 0.0f, 1.0f);
						float SideCol[3] = {Lerp(0.27f, 0.17f, T), Lerp(0.37f, 0.25f, T), Lerp(0.52f, 0.37f, T)};
						if(HoverSide)
						{
							SideCol[0] = Lerp(SideCol[0], AccR, 0.34f);
							SideCol[1] = Lerp(SideCol[1], AccG, 0.34f);
							SideCol[2] = Lerp(SideCol[2], AccB, 0.34f);
							for(int c = 0; c < 3; c++)
								SideCol[c] = Lerp(SideCol[c], 1.0f, 0.06f);
						}
						const float SideSheen = expf(-((Ly - Sy - 3.0f) / 4.5f) * ((Ly - Sy - 3.0f) / 4.5f));
						for(int c = 0; c < 3; c++)
							SideCol[c] += 0.05f * SideSheen;
						MouseDiagramBlend(aFg, SideCol[0], SideCol[1], SideCol[2], 1.0f);
						const float SideRim = std::clamp(1.05f + SdSide, 0.0f, 1.0f);
						Paint(0.64f, 0.78f, 0.98f, SideRim * (HoverSide ? 0.72f : 0.42f));
					}

					// 机身不透明感 0.985；黑色投影只通过剩下的 1.5% 露出来
					const float FgA = 0.985f;
					SumR += aFg[0] * FgA;
					SumG += aFg[1] * FgA;
					SumB += aFg[2] * FgA;
					SumA += FgA + BgA * (1.0f - FgA);
				}
			}

			// ---- 9 个子样本预乘平均，再解预乘成直通 RGBA ----
			const float Inv = 1.0f / (float)(SS * SS);
			const float OutA = std::clamp(SumA * Inv, 0.0f, 1.0f);
			uint8_t *p = Image.m_pData + ((size_t)Y * MOUSE_DIAGRAM_W + X) * 4;
			if(OutA <= 0.0001f)
			{
				p[0] = p[1] = p[2] = p[3] = 0;
				continue;
			}
			p[0] = (uint8_t)std::clamp((int)(std::clamp(SumR * Inv / OutA, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			p[1] = (uint8_t)std::clamp((int)(std::clamp(SumG * Inv / OutA, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			p[2] = (uint8_t)std::clamp((int)(std::clamp(SumB * Inv / OutA, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			p[3] = (uint8_t)std::clamp((int)(OutA * 255.0f + 0.5f), 0, 255);
		}
	}
	return pGfx->LoadTextureRawMove(Image, 0);
}

// 按悬停掩码缓存；同一帧只画一张，最多 6 种实际状态
static IGraphics::CTextureHandle MouseDiagramTexture(IGraphics *pGfx, int HoverMask)
{
	static IGraphics *s_pOwner = nullptr;
	static IGraphics::CTextureHandle s_aTex[32];
	static bool s_aReady[32] = {false};
	if(s_pOwner != pGfx)
	{
		for(bool &Ready : s_aReady)
			Ready = false;
		for(IGraphics::CTextureHandle &Tex : s_aTex)
			Tex = IGraphics::CTextureHandle();
		s_pOwner = pGfx;
	}
	HoverMask &= 31;
	if(!s_aReady[HoverMask])
	{
		s_aTex[HoverMask] = MouseDiagramMakeTexture(pGfx, HoverMask);
		s_aReady[HoverMask] = true;
	}
	return s_aTex[HoverMask];
}

// ---------------------------------------------------------------------------
// 键位页键盘示意图。原来每个键就是一个平涂圆角矩形，104 块灰板看起来又平又糊。
// 现在每个键按像素 3×3 超采样烘焙成一张小贴图：深色键帽底座 + 略抬起的键面、
// 顶部柔光/亮边、底部倒角和柔和投影，悬停时整颗键亮成强调色并带一点外发光。
// 宽高相同的键共用同一张贴图（普通/悬停各一张），窗口改变后按新尺寸重新烘焙。
// ---------------------------------------------------------------------------
enum
{
	KEYCAP_DIAGRAM_SS = 3,
	KEYCAP_DIAGRAM_PAD = 4,
	KEYCAP_DIAGRAM_DEFAULT_H = 16,
};

static IGraphics::CTextureHandle KeycapDiagramMakeTexture(IGraphics *pGfx, int Width, int Height, bool Hover)
{
	const int SS = KEYCAP_DIAGRAM_SS;
	const int TexW = Width + KEYCAP_DIAGRAM_PAD * 2;
	const int TexH = Height + KEYCAP_DIAGRAM_PAD * 2;
	const float KeyW = (float)Width, KeyH = (float)Height;
	const float Cx = KeyW * 0.5f, Cy = KeyH * 0.5f;
	const float BaseHalfW = KeyW * 0.5f - 0.15f, BaseHalfH = KeyH * 0.5f - 0.25f;
	const float BaseCy = Cy - 0.05f;
	// 键面：左右各让 0.75、顶部 0.15、底部留 2.25 的键帽侧壁
	const float FaceY0 = 0.15f, FaceY1 = KeyH - 2.25f;
	const float FaceX0 = 0.75f, FaceX1 = KeyW - 0.75f;
	const float FaceCx = (FaceX0 + FaceX1) * 0.5f, FaceCy = (FaceY0 + FaceY1) * 0.5f;
	const float FaceHalfW = (FaceX1 - FaceX0) * 0.5f, FaceHalfH = (FaceY1 - FaceY0) * 0.5f;
	const float AccR = 0.38f, AccG = 0.86f, AccB = 0.94f;
	auto Lerp = [](float A, float B, float T) { return A + (B - A) * T; };

	CImageInfo Image;
	Image.m_Width = TexW;
	Image.m_Height = TexH;
	Image.m_Format = CImageInfo::FORMAT_RGBA;
	Image.Allocate();

	for(int Y = 0; Y < TexH; Y++)
	{
		for(int X = 0; X < TexW; X++)
		{
			float SumR = 0.0f, SumG = 0.0f, SumB = 0.0f, SumA = 0.0f;
			for(int Sy = 0; Sy < SS; Sy++)
			{
				const float Ly = ((float)(Y * SS + Sy) + 0.5f) / (float)SS - (float)KEYCAP_DIAGRAM_PAD;
				for(int Sx = 0; Sx < SS; Sx++)
				{
					const float Lx = ((float)(X * SS + Sx) + 0.5f) / (float)SS - (float)KEYCAP_DIAGRAM_PAD;

					// 键帽外的背景：向下偏移 1.15 的柔和投影；悬停键再加一圈青色外发光
					const float SdShadow = MouseDiagramRoundRectSdf(Lx, Ly - 1.15f, Cx, BaseCy, BaseHalfW, BaseHalfH, 3.4f);
					float BgA = std::clamp(0.5f - SdShadow / 2.2f, 0.0f, 1.0f) * 0.42f;
					const float SdBase = MouseDiagramRoundRectSdf(Lx, Ly, Cx, BaseCy, BaseHalfW, BaseHalfH, 3.4f);
					if(Hover)
					{
						const float T = std::clamp((SdBase - 0.8f) / 2.8f, 0.0f, 1.0f);
						BgA = std::max(BgA, (1.0f - T * T * (3.0f - 2.0f * T)) * 0.26f);
					}
					if(SdBase >= 0.0f)
					{
						// 投影是半透明黑，悬停外发光是强调色（都是预乘）
						if(Hover)
						{
							SumR += AccR * BgA;
							SumG += AccG * BgA;
							SumB += AccB * BgA;
						}
						SumA += BgA;
						continue;
					}

					// ---- 键帽底座（侧壁）：上亮下暗 ----
					const float T = std::clamp(Ly / KeyH, 0.0f, 1.0f);
					const float BaseTop[3] = {Hover ? 0.16f : 0.205f, Hover ? 0.40f : 0.255f, Hover ? 0.52f : 0.335f};
					const float BaseBot[3] = {Hover ? 0.075f : 0.085f, Hover ? 0.22f : 0.115f, Hover ? 0.32f : 0.17f};
					const float BaseRim[3] = {Hover ? 0.72f : 0.56f, Hover ? 0.96f : 0.68f, Hover ? 1.0f : 0.84f};
					float Color[3];
					for(int c = 0; c < 3; c++)
						Color[c] = Lerp(BaseTop[c], BaseBot[c], T);
					const float Depth = -SdBase;
					const float Rim = std::clamp(1.05f - Depth, 0.0f, 1.0f);
					const float RimW = Rim * (0.42f + 0.22f * (1.0f - T));
					for(int c = 0; c < 3; c++)
						Color[c] = Lerp(Color[c], BaseRim[c] * (1.0f - 0.45f * T), RimW);

					// ---- 抬起的键面：渐变 + 顶部柔光 + 底部内阴影 + 细亮边 ----
					const float SdFace = MouseDiagramRoundRectSdf(Lx, Ly, FaceCx, FaceCy, FaceHalfW, FaceHalfH, 2.9f);
					if(SdFace < 0.0f)
					{
						const float Ft = std::clamp((Ly - FaceY0) / (FaceY1 - FaceY0), 0.0f, 1.0f);
						const float FaceTop[3] = {Hover ? 0.30f : 0.245f, Hover ? 0.66f : 0.305f, Hover ? 0.78f : 0.395f};
						const float FaceBot[3] = {Hover ? 0.14f : 0.14f, Hover ? 0.42f : 0.185f, Hover ? 0.56f : 0.25f};
						const float FaceRimTop[3] = {Hover ? 0.83f : 0.63f, Hover ? 0.98f : 0.74f, Hover ? 1.0f : 0.90f};
						const float FaceRimBot[3] = {Hover ? 0.40f : 0.35f, Hover ? 0.74f : 0.43f, Hover ? 0.86f : 0.56f};
						for(int c = 0; c < 3; c++)
							Color[c] = Lerp(FaceTop[c], FaceBot[c], Ft);
						// 顶部柔光
						const float Sheen = expf(-((Ly - 3.3f) / 3.2f) * ((Ly - 3.3f) / 3.2f));
						for(int c = 0; c < 3; c++)
							MouseDiagramBlend(Color, 0.78f, 0.86f, 1.0f, 0.09f * Sheen);
						// 靠近底边的倒角阴影
						const float BotShadow = powf(std::clamp((Ly - (FaceY1 - 3.0f)) / 3.0f, 0.0f, 1.0f), 1.6f);
						for(int c = 0; c < 3; c++)
							MouseDiagramBlend(Color, 0.03f, 0.045f, 0.07f, 0.28f * BotShadow);
						// 键面外沿亮边
						const float FaceDepth = -SdFace;
						const float FaceRim = std::clamp(1.0f - FaceDepth, 0.0f, 1.0f);
						const float FaceRimW = FaceRim * (Hover ? (0.78f - 0.30f * Ft) : (0.52f - 0.26f * Ft));
						for(int c = 0; c < 3; c++)
						{
							const float RimC = Lerp(FaceRimTop[c], FaceRimBot[c], Ft);
							Color[c] = Lerp(Color[c], RimC, FaceRimW);
						}
						// 亮边里面一道很淡的顶部反光
						const float Glint = expf(-((FaceDepth - 1.5f) / 0.75f) * ((FaceDepth - 1.5f) / 0.75f)) * std::clamp(1.0f - (Ly - FaceY0) / 6.0f, 0.0f, 1.0f);
						const float GlintW = (Hover ? 0.08f : 0.055f) * Glint;
						for(int c = 0; c < 3; c++)
							MouseDiagramBlend(Color, 0.80f, 0.90f, 1.0f, GlintW);
					}

					// 键帽不透明
					SumR += Color[0];
					SumG += Color[1];
					SumB += Color[2];
					SumA += 1.0f;
				}
			}
			const float Inv = 1.0f / (float)(SS * SS);
			const float OutA = std::clamp(SumA * Inv, 0.0f, 1.0f);
			uint8_t *p = Image.m_pData + ((size_t)Y * TexW + X) * 4;
			if(OutA <= 0.0001f)
			{
				p[0] = p[1] = p[2] = p[3] = 0;
				continue;
			}
			p[0] = (uint8_t)std::clamp((int)(std::clamp(SumR * Inv / OutA, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			p[1] = (uint8_t)std::clamp((int)(std::clamp(SumG * Inv / OutA, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			p[2] = (uint8_t)std::clamp((int)(std::clamp(SumB * Inv / OutA, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			p[3] = (uint8_t)std::clamp((int)(OutA * 255.0f + 0.5f), 0, 255);
		}
	}
	return pGfx->LoadTextureRawMove(Image, 0);
}

struct SKeycapDiagramTexture
{
	int m_Width;
	int m_Height;
	bool m_Hover;
	IGraphics::CTextureHandle m_Tex;
};

// 按「像素宽高 + 是否悬停」缓存，同尺寸的键共用；窗口宽度变化后旧的会慢慢淘汰
static IGraphics::CTextureHandle KeycapDiagramTexture(IGraphics *pGfx, int Width, int Height, bool Hover)
{
	static IGraphics *s_pOwner = nullptr;
	static std::vector<SKeycapDiagramTexture> s_vCache;
	if(s_pOwner != pGfx)
	{
		s_vCache.clear();
		s_pOwner = pGfx;
	}
	for(const SKeycapDiagramTexture &Entry : s_vCache)
		if(Entry.m_Width == Width && Entry.m_Height == Height && Entry.m_Hover == Hover)
			return Entry.m_Tex;
	if(s_vCache.size() >= 512)
		s_vCache.clear();
	SKeycapDiagramTexture Entry;
	Entry.m_Width = Width;
	Entry.m_Height = Height;
	Entry.m_Hover = Hover;
	Entry.m_Tex = KeycapDiagramMakeTexture(pGfx, Width, Height, Hover);
	s_vCache.push_back(Entry);
	return Entry.m_Tex;
}

// 「其他」设置页：四个分类用顶部标签切换，每个分类各自铺卡片，
// 不再把所有功能全挤在同一页里。
void CMenus::RenderSettingsOther(CUIRect MainView)
{
	// 粘土控件：本页整页换皮，开关每帧由 CMenus::RenderSettings 复位
	Ui()->m_ClayControls = true;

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
	static bool s_aWaitingKey[7];
	static CButtonContainer s_aTabButtons[7];
	const char *apTabNames[] = {"外观", "跟随", "社交", "显示", "按键", "灵动岛", "更新"};
	ColorRGBA aTabColors[] = {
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
					if(UiClayIsDefault())
					{
						// 默认页保留按分类的彩虹色：选中态是一颗实心彩块，再叠强边光做厚度。
						Tab.Draw(ColorRGBA(aTabColors[i].r * 0.86f, aTabColors[i].g * 0.86f, aTabColors[i].b * 0.86f, 0.97f), IGraphics::CORNER_ALL, 10.0f);
						DrawClayButtonStrong(Graphics(), Tab, 10.0f);
					}
					else
					{
						// 自定义主题下统一走主题主色：深色玻璃托底 + 主色上亮下暗的渐变，文字始终白色。
						Tab.Draw(UiClayBaseShade(0.80f, 0.97f), IGraphics::CORNER_ALL, 10.0f);
						Tab.Draw4(UiClayAccent(0.42f), UiClayAccent(0.42f), UiClayAccent(0.24f), UiClayAccent(0.24f), IGraphics::CORNER_ALL, 10.0f);
						DrawClayButtonStrong(Graphics(), Tab, 10.0f);
					}
				}
			else
			{
				if(UiClayIsDefault())
				{
					Tab.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.11f : 0.05f), IGraphics::CORNER_ALL, 10.0f);
				}
				else
				{
					Tab.Draw(UiClayBaseShade(0.62f, Hovered ? 0.92f : 0.72f), IGraphics::CORNER_ALL, 10.0f);
					Tab.Draw(UiClayAccent(Hovered ? 0.22f : 0.06f), IGraphics::CORNER_ALL, 10.0f);
				}
				DrawClayButton(Graphics(), Tab, 10.0f);
			}
			TextRender()->TextColor(Selected ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f) : (UiClayIsDefault() ? ColorRGBA(Hovered ? 0.92f : 0.70f, Hovered ? 0.95f : 0.74f, 1.0f, 1.0f) : UiClayLightText(Hovered ? 0.98f : 0.78f)));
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
	ColorRGBA Accent = UiClayIsDefault() ? aTabColors[s_Tab] : UiClayAccent();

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
		Card.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.30f), IGraphics::CORNER_ALL, 16.0f);
		CUIRect Fill = Card;
		Fill.Margin(1.5f, &Fill);
		Fill.Draw(UiClayBaseShade(0.46f, 0.94f), IGraphics::CORNER_ALL, 14.5f);
		DrawGlassPanel(Graphics(), Fill, 14.5f);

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
			Panel.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.30f), IGraphics::CORNER_ALL, 16.0f);
			CUIRect Fill = Panel;
			Fill.Margin(1.5f, &Fill);
			Fill.Draw(UiClayBaseShade(0.46f, 0.94f), IGraphics::CORNER_ALL, 14.5f);
			DrawGlassPanel(Graphics(), Fill, 15.0f);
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

	// ---- 观战者名单：只控制右侧 HUD 是否显示名单，人数眼睛沿用原有开关 ----
	DrawCard("观战者名单", 20.0f, [&](CUIRect Content) {
		CUIRect Row;
		Content.HSplitTop(20.0f, &Row, &Content);
		if(DoButton_CheckBox(&g_Config.m_ClWatchersShow, "在右侧显示当前观战者名单", g_Config.m_ClWatchersShow, &Row))
		{
			g_Config.m_ClWatchersShow ^= 1;
		}
	});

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
		const float HammerHeight = (5.0f + 20.0f);
		DrawCard("复制", HammerHeight, [&](CUIRect Content) {
			CUIRect Row;
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoSkinCopy, "锤击别人时复制他的皮肤", g_Config.m_ClAutoSkinCopy, &Row))
				g_Config.m_ClAutoSkinCopy ^= 1;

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
		if(DoButton_CheckBox(&g_Config.m_ClPlayerSyncMaster, "总开关（关闭后停用全部同步并清空目标）", g_Config.m_ClPlayerSyncMaster, &Row))
		{
			g_Config.m_ClPlayerSyncMaster ^= 1;
		}

		if(!g_Config.m_ClPlayerSyncMaster)
		{
			Content.HSplitTop(3.0f, nullptr, &Content);
			Content.HSplitTop(16.0f, &Row, &Content);
			TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
			Ui()->DoLabel(&Row, "已停用：目标已清空，同步子项保留；重新打开后请重新选择目标", 11.0f, TEXTALIGN_ML);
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
			Content.HSplitTop(5.0f, nullptr, &Content);
			Content.HSplitTop(20.0f, &Row, &Content);
			if(DoButton_CheckBox(&g_Config.m_ClAutoEmoteShift, "长按 LeftShift 一直发表情", g_Config.m_ClAutoEmoteShift, &Row))
				g_Config.m_ClAutoEmoteShift ^= 1;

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
		const float TrailCardHeight = (5.0f + 20.0f) * 6.0f + 25.0f;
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
			{
				if(g_Config.m_ClShowTrailStyle != 0 && g_Config.m_ClShowTrailStyle != 1 && g_Config.m_ClShowTrailStyle != 4)
					g_Config.m_ClShowTrailStyle = 1; // 旧版2/3迁移为「流光」；4是新增的「流星」。
				static CButtonContainer s_aTrailStyleButtons[3];
				static const char *s_apTrailStyleNames[3] = {"经典", "流光", "流星"};
				static const int s_aTrailStyleValues[3] = {0, 1, 4};
				ColorRGBA TrailDotColor = color_cast<ColorRGBA>(ColorHSLA((unsigned)g_Config.m_ClShowTrailColor, false));
				if(std::max({TrailDotColor.r, TrailDotColor.g, TrailDotColor.b}) < 0.15f)
					TrailDotColor = ColorRGBA(0.65f, 0.72f, 0.82f, 1.0f);
				CUIRect LabelRect, ButtonsRect, Chip;
				Row.VSplitLeft(46.0f, &LabelRect, &ButtonsRect);
				TextRender()->TextColor(0.82f, 0.86f, 0.95f, 1.0f);
				Ui()->DoLabel(&LabelRect, "光效", 12.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				const float ChipGap = 5.0f;
				const float ChipW = (ButtonsRect.w - ChipGap * 2.0f) / 3.0f;
				for(int i = 0; i < 3; i++)
				{
					ButtonsRect.VSplitLeft(ChipW, &Chip, &ButtonsRect);
					if(i < 2)
						ButtonsRect.VSplitLeft(ChipGap, nullptr, &ButtonsRect);
					const bool On = g_Config.m_ClShowTrailStyle == s_aTrailStyleValues[i];
					const bool Hovered = Ui()->MouseHovered(&Chip);
					if(Ui()->DoButtonLogic(&s_aTrailStyleButtons[i], i, &Chip, BUTTONFLAG_LEFT))
					{
						g_Config.m_ClShowTrailStyle = s_aTrailStyleValues[i];
					}
					if(On)
					{
						Chip.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.96f), IGraphics::CORNER_ALL, 7.0f);
						DrawClayButtonStrong(Graphics(), Chip, 7.0f);
					}
					else
					{
						Chip.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.12f : 0.05f), IGraphics::CORNER_ALL, 7.0f);
						DrawClayButton(Graphics(), Chip, 7.0f);
					}
					const float Dot = 6.0f;
					const CUIRect DotRect(Chip.x + 12.0f, Chip.y + (Chip.h - Dot) * 0.5f, Dot, Dot);
					if(On)
						DotRect.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.92f), IGraphics::CORNER_ALL, 3.0f);
					else
						DotRect.Draw(TrailDotColor, IGraphics::CORNER_ALL, 3.0f);
					TextRender()->TextColor(On ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f) : ColorRGBA(0.78f, 0.82f, 0.90f, 1.0f));
					Ui()->DoLabel(&Chip, s_apTrailStyleNames[i], 10.5f, TEXTALIGN_MC);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}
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
			if(DoButton_CheckBox(&g_Config.m_ClShowTrailRainbow, "彩虹流动（可叠加任意光效）", g_Config.m_ClShowTrailRainbow, &Row))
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
					Ui()->DoScrollbarOption(&g_Config.m_ClIslandGlowStrength, &g_Config.m_ClIslandGlowStrength, &Row, "呼吸灯范围", 0, 100, &CUi::ms_LinearScrollbarScale, 0u, "%");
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
			DrawClayButton(Graphics(), GiteeRow, 5.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			Ui()->DoLabel(&GiteeRow, "Gitee（国内）", 11.0f, TEXTALIGN_MC);

			const bool GitHovered = Ui()->MouseHovered(&GhRow);
			if(Ui()->DoButtonLogic(&s_GitHubButton, 0, &GhRow, BUTTONFLAG_LEFT))
				Client()->ViewLink("https://github.com/GuangYaoO/LF-Client");
			GhRow.Draw(ColorRGBA(0.55f, 0.62f, 0.72f, GitHovered ? 0.42f : 0.26f), IGraphics::CORNER_ALL, 5.0f);
			DrawClayButton(Graphics(), GhRow, 5.0f);
			TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
			Ui()->DoLabel(&GhRow, "GitHub", 11.0f, TEXTALIGN_MC);
		});

		// ---- 版本更新：只写要点，详情看仓库 Release ----
		struct SChangelog
		{
			const char *pVer;
			const char *apLines[4];
		};
		const SChangelog aLog[] = {
			{"20.6.9", {"拖尾设置新增「光效」：可选「经典 / 流光 / 流星」三种样式", "「流光」为可调色的发光光带与星屑，颜色严格跟随调色块；「彩虹流动」可叠加到三种光效", "「流星」只随位移生成，停下后整条丝带、星星与星屑原地一起柔和淡出；丝带从角色后方最宽最清晰，沿轨迹渐细渐淡并柔化边缘，转向与折返圆滑", "「流星」星星为大小错落的圆润软边贴片，少量星屑轻散；原有经典、长度、宽度、颜色与消失速度设置继续保留"}},
			{"20.6.8", {"同步总开关关闭时立即清空已选目标（同步子项保留），重新开启需重新选择目标"}},
			{"20.6.7", {"修复右下角「有新版本」标记在部分字体下遮挡版本号：标记改为按版本文字实际宽度自动向左让位", "公共版继续支持检查、下载与安装更新；自用版独立版本线和私有功能不再接收公共版更新提示", "快捷饼、键盘与鼠标新样式等 20.6.6 功能全部保留"}},
			{"20.6.6", {"快捷饼：圆润新外观、点击即生效、可拖动换位与清空；新增「点击执行 / 滑到即用」两种触发方式", "键盘与鼠标示意图：标准104键布局，键帽柔和立体、悬停高亮", "设置页新增六套界面主题色，也可在右下角色盘切换；其他页外观随之统一", "新增观战者名单与开关；快捷饼默认半径加大，观战名单可一眼看清"}},
			{"20.6.5", {"设置页换粘土质感：卡片、通栏、弹窗、分类标签、按钮统一四边柔光与顶亮底暗", "记分板同套粘土：主面板、旁观者、键位帽与顶部柔光带，选中行与悬停行改为实体高亮", "按 Tab 开关记分板加滑入滑出过渡", "修记分板面板沿对角线撕出暗缝：四边形顶点纹理坐标改为顺时针顺序"}},
			{"20.6.4", {"修胶囊贴图底色被乘成黑：有色胶囊（按钮玻璃高光、歌词胶囊）现在显示真实颜色", "封面外圈与播放键加光斑辉光：加法叠一层柔光，不走离屏后处理，开销可忽略", "歌词随开关从中间摊开、消失时向两侧收拢；收起动画不再先出框后出进度条", "退出或重启音乐软件后，歌词与辉光按时收起，不再残留在屏幕上"}},
			{"20.6.3", {"呼吸光晕改为按当前范围实时烘焙，修范围拉小时光晕被压成一条矩形", "修岛体 1px 高光描边被画成半透明黑，大范围时两侧出现一道暗线", "「呼吸灯强度」改名「呼吸灯范围」：只改光晕厚度，不改亮度"}},
			{"20.6.2", {"网易云封面全面修复：适配新版播放器页面、封面地址自动升 https、切歌立即刷新", "修封面显示后闪没、缓存命中丢总时长、进度条时长算错", "降卡顿：窗口标题读取加缓存，歌词 OCR 间隔 8 秒并复用缓冲"}},
			{"20.6.1", {"恢复「长按 Shift 连发表情」：按住左键 Shift 连续发送轮盘悬停的表情", "灵动岛标题自适应与省略号截断改二分查找，呼吸灯 20 层降至 14 层", "展开态文本宽度缓存扩到 16 条，减少逐帧重复测量"}},
			{"20.6", {"F1 控制台显示游戏内光标，不再用系统箭头", "更新脚本只等自己这一份进程，修掉替换卡住", "支持 20.6.01 这类三段版本号"}},
			{"20.3", {"灵动岛音乐播放器：封面 / 逐句歌词 / 进度条（网易云、QQ）", "修复换歌后封面读不到，改走歌曲 id 取值", "设置新增「呼吸灯强度」滑条；去掉热路径上的调试写盘"}},
			{"20.2", {"灵动岛上线：时钟、闯关时间、帧率、在线人数、延迟", "游戏内自动更新（检查、下载、替换）", "104 键 + 鼠标侧键绑定，键位设置改为点击弹窗"}},
			{"20.1", {"设置页改卡片布局，顶部胶囊显示计时与本地时间", "界面细化：滚动、描边、强调色"}},
		};
		const int LogCount = (int)(sizeof(aLog) / sizeof(aLog[0]));

		DrawWidePanel(12.0f + 18.0f + 6.0f + (float)LogCount * 87.0f + 10.0f, [&](CUIRect Content) {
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
				for(int j = 0; j < 4; j++)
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
		static CButtonContainer s_aKeyCapButtons[6][32];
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
				DrawClayButton(Graphics(), AddKeyBtn, 4.0f);
				Ui()->DoLabel(&AddKeyBtn, "＋ 添加按键", 10.0f, TEXTALIGN_MC);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				Body.HSplitTop(5.0f, nullptr, &Body);

				CUIRect KeyArea, MouseArea;
				Body.VSplitRight(100.0f, &KeyArea, &MouseArea);
				KeyArea.VSplitRight(10.0f, &KeyArea, nullptr);

				struct SKeyCap
				{
					const char *m_pLabel;
					int m_Code;
					float m_Units;
					int m_Rows = 1; // 跨行的大键（小键盘 + / Enter）
				};
				struct SKeyRowDef
				{
					const SKeyCap *m_pCaps;
					int m_Num;
				};
				// 标准全尺寸（104 键 ANSI）布局，每行总宽 23 个单位：
				// 主键区 15 + 间隔 0.5 + 导航区 3 + 间隔 0.5 + 小键盘 4。
				// 功能键按 ESC | F1-F4 | F5-F8 | F9-F12 分组；导航区上三键是 PrintScreen/ScrollLock/Pause，
				// 编辑区 6 键按真实键盘排成两行；小键盘 + 和 Enter 跨两行，方向键与编辑区列对齐。
				static const SKeyCap s_aR0[] = {
					{"ESC", KEY_ESCAPE, 1.0f},
					{nullptr, -1, 1.0f},
					{"F1", KEY_F1, 1.0f}, {"F2", KEY_F1 + 1, 1.0f}, {"F3", KEY_F1 + 2, 1.0f}, {"F4", KEY_F1 + 3, 1.0f},
					{nullptr, -1, 0.5f},
					{"F5", KEY_F1 + 4, 1.0f}, {"F6", KEY_F1 + 5, 1.0f}, {"F7", KEY_F1 + 6, 1.0f}, {"F8", KEY_F1 + 7, 1.0f},
					{nullptr, -1, 0.5f},
					{"F9", KEY_F1 + 8, 1.0f}, {"F10", KEY_F1 + 9, 1.0f}, {"F11", KEY_F1 + 10, 1.0f}, {"F12", KEY_F1 + 11, 1.0f},
					{nullptr, -1, 0.5f},
					{"PRTSC", KEY_PRINTSCREEN, 1.0f}, {"SCRLK", KEY_SCROLLLOCK, 1.0f}, {"PAUSE", KEY_PAUSE, 1.0f},
					{nullptr, -1, 0.5f},
					{"NUM", KEY_NUMLOCKCLEAR, 1.0f}, {"/", KEY_KP_DIVIDE, 1.0f}, {"*", KEY_KP_MULTIPLY, 1.0f}, {"-", KEY_KP_MINUS, 1.0f},
				};
				static const SKeyCap s_aR1[] = {
					{"`", KEY_GRAVE, 1.0f}, {"1", KEY_1, 1.0f}, {"2", KEY_1 + 1, 1.0f}, {"3", KEY_1 + 2, 1.0f}, {"4", KEY_1 + 3, 1.0f}, {"5", KEY_1 + 4, 1.0f}, {"6", KEY_1 + 5, 1.0f}, {"7", KEY_1 + 6, 1.0f}, {"8", KEY_1 + 7, 1.0f}, {"9", KEY_1 + 8, 1.0f}, {"0", KEY_0, 1.0f},
					{"-", KEY_MINUS, 1.0f}, {"=", KEY_EQUALS, 1.0f}, {"BKSP", KEY_BACKSPACE, 2.0f},
					{nullptr, -1, 0.5f},
					{"INS", KEY_INSERT, 1.0f}, {"HOME", KEY_HOME, 1.0f}, {"PGUP", KEY_PAGEUP, 1.0f},
					{nullptr, -1, 0.5f},
					{"7", KEY_KP_7, 1.0f}, {"8", KEY_KP_8, 1.0f}, {"9", KEY_KP_9, 1.0f}, {"+", KEY_KP_PLUS, 1.0f, 2},
				};
				static const SKeyCap s_aR2[] = {
					{"TAB", KEY_TAB, 1.5f}, {"Q", KEY_Q, 1.0f}, {"W", KEY_W, 1.0f}, {"E", KEY_E, 1.0f}, {"R", KEY_R, 1.0f}, {"T", KEY_T, 1.0f}, {"Y", KEY_Y, 1.0f}, {"U", KEY_U, 1.0f}, {"I", KEY_I, 1.0f}, {"O", KEY_O, 1.0f}, {"P", KEY_P, 1.0f},
					{"[", KEY_LEFTBRACKET, 1.0f}, {"]", KEY_RIGHTBRACKET, 1.0f}, {"\\", KEY_BACKSLASH, 1.5f},
					{nullptr, -1, 0.5f},
					{"DEL", KEY_DELETE, 1.0f}, {"END", KEY_END, 1.0f}, {"PGDN", KEY_PAGEDOWN, 1.0f},
					{nullptr, -1, 0.5f},
					{"4", KEY_KP_4, 1.0f}, {"5", KEY_KP_5, 1.0f}, {"6", KEY_KP_6, 1.0f},
					{nullptr, -1, 1.0f},
				};
				static const SKeyCap s_aR3[] = {
					{"CAPS", KEY_CAPSLOCK, 1.75f}, {"A", KEY_A, 1.0f}, {"S", KEY_S, 1.0f}, {"D", KEY_D, 1.0f}, {"F", KEY_F, 1.0f}, {"G", KEY_G, 1.0f}, {"H", KEY_H, 1.0f}, {"J", KEY_J, 1.0f}, {"K", KEY_K, 1.0f}, {"L", KEY_L, 1.0f},
					{";", KEY_SEMICOLON, 1.0f}, {"'", KEY_APOSTROPHE, 1.0f}, {"ENTER", KEY_RETURN, 2.25f},
					{nullptr, -1, 4.0f},
					{"1", KEY_KP_1, 1.0f}, {"2", KEY_KP_2, 1.0f}, {"3", KEY_KP_3, 1.0f}, {"ENTER", KEY_KP_ENTER, 1.0f, 2},
				};
				static const SKeyCap s_aR4[] = {
					{"SHIFT", KEY_LSHIFT, 2.25f}, {"Z", KEY_Z, 1.0f}, {"X", KEY_X, 1.0f}, {"C", KEY_C, 1.0f}, {"V", KEY_V, 1.0f}, {"B", KEY_B, 1.0f}, {"N", KEY_N, 1.0f}, {"M", KEY_M, 1.0f},
					{",", KEY_COMMA, 1.0f}, {".", KEY_PERIOD, 1.0f}, {"/", KEY_SLASH, 1.0f}, {"SHIFT", KEY_RSHIFT, 2.75f},
					{nullptr, -1, 1.5f}, {"UP", KEY_UP, 1.0f},
					{nullptr, -1, 1.5f},
					{"0", KEY_KP_0, 2.0f}, {".", KEY_KP_PERIOD, 1.0f},
					{nullptr, -1, 1.0f},
				};
				static const SKeyCap s_aR5[] = {
					{"CTRL", KEY_LCTRL, 1.25f}, {"WIN", KEY_LGUI, 1.25f}, {"ALT", KEY_LALT, 1.25f}, {"SPACE", KEY_SPACE, 6.25f},
					{"ALT", KEY_RALT, 1.25f}, {"WIN", KEY_RGUI, 1.25f}, {"MENU", KEY_APPLICATION, 1.25f}, {"CTRL", KEY_RCTRL, 1.25f},
					{nullptr, -1, 0.5f},
					{"LEFT", KEY_LEFT, 1.0f}, {"DOWN", KEY_DOWN, 1.0f}, {"RIGHT", KEY_RIGHT, 1.0f},
					{nullptr, -1, 4.5f},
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
						Key.h = (float)Cap.m_Rows * 18.0f - 2.0f;
						const bool Hovered = Ui()->MouseHovered(&Key);
						const bool KeyHover = Hovered && !PopupOpen;
						// 键帽贴图按整像素对齐绘制，避免落在线性采样半像素处又把边缘糊掉
						const int DrawX = (int)(Key.x + 0.5f);
						const int DrawY = (int)(Key.y + 0.5f);
						const int DrawW = (int)(Key.w + 0.5f);
						const int DrawH = (int)(Key.h + 0.5f);
						IGraphics::CTextureHandle KeyTex = KeycapDiagramTexture(Graphics(), DrawW, DrawH, KeyHover);
						Graphics()->BlendNormal();
						Graphics()->WrapClamp();
						Graphics()->TextureSet(KeyTex);
						Graphics()->QuadsBegin();
						Graphics()->QuadsSetSubset(0.0f, 0.0f, 1.0f, 1.0f);
						Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
						IGraphics::CQuadItem KeyQuad((float)(DrawX - KEYCAP_DIAGRAM_PAD), (float)(DrawY - KEYCAP_DIAGRAM_PAD),
							(float)(DrawW + KEYCAP_DIAGRAM_PAD * 2), (float)(DrawH + KEYCAP_DIAGRAM_PAD * 2));
						Graphics()->QuadsDrawTL(&KeyQuad, 1);
						Graphics()->QuadsEnd();
						Graphics()->TextureClear();
						Graphics()->WrapNormal();
						if(!PopupOpen && (Ui()->DoButtonLogic(&s_aKeyCapButtons[r][k], 0, &Key, BUTTONFLAG_LEFT)))
							s_PopupKey = Cap.m_Code;
						// 字对准「抬起的键面」中心（键面在贴图里上移了约 1px），悬停时提亮到纯白
						CUIRect Label;
						Label.x = (float)DrawX;
						Label.y = (float)DrawY;
						Label.w = (float)DrawW;
						Label.h = (float)DrawH - 2.0f;
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
						if(!KeyHover)
							TextRender()->TextColor(0.82f, 0.87f, 0.94f, 1.0f);
						Ui()->DoLabel(&Label, Cap.m_pLabel, 8.0f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
						X += UnitW * Cap.m_Units;
					}
				}

				// ---- 鼠标：整张逐像素烘焙的贴图（轮廓、渐变、细缝、金属滚轮都有抗锯齿），悬停哪块就换哪张状态 ----
				const float CanvasX = MouseArea.x + (MouseArea.w - (float)MOUSE_DIAGRAM_W) * 0.5f;
				const float CanvasY = MouseArea.y - 2.0f;
				const float MouseX = CanvasX + (float)MOUSE_DIAGRAM_BODY_X;
				const float MouseY = CanvasY + (float)MOUSE_DIAGRAM_BODY_Y;
				const float MouseCx = MouseX + (float)MOUSE_DIAGRAM_BODY_W * 0.5f;
				CUIRect MLeft, MRight, MWheel, MSide1, MSide2;
				// 命中区互不重叠：左右键之间给滚轮槽留出窄缝
				MLeft.x = MouseX + 2.0f;
				MLeft.y = MouseY + 1.0f;
				MLeft.w = 30.5f;
				MLeft.h = s_MouseSplitY - 1.0f;
				MRight = MLeft;
				MRight.x = MouseCx + 9.5f;
				MRight.w = 31.5f;
				MWheel.x = MouseCx - 9.0f;
				MWheel.y = MouseY + s_MouseSlotTop - 2.0f;
				MWheel.w = 18.0f;
				MWheel.h = s_MouseSlotH + 4.0f;
				MSide1.x = MouseX + s_MouseSideX - 1.0f;
				MSide1.y = MouseY + s_MouseSideY[0] - 1.0f;
				MSide1.w = s_MouseSideW + 2.0f;
				MSide1.h = s_MouseSideH[0] + 2.0f;
				MSide2.x = MouseX + s_MouseSideX - 1.0f;
				MSide2.y = MouseY + s_MouseSideY[1] - 1.0f;
				MSide2.w = s_MouseSideW + 2.0f;
				MSide2.h = s_MouseSideH[1] + 2.0f;

				int MouseHover = 0;
				if(!PopupOpen)
				{
					if(Ui()->MouseHovered(&MLeft))
						MouseHover |= MOUSE_HOVER_LEFT;
					if(Ui()->MouseHovered(&MRight))
						MouseHover |= MOUSE_HOVER_RIGHT;
					if(Ui()->MouseHovered(&MWheel))
						MouseHover |= MOUSE_HOVER_WHEEL;
					if(Ui()->MouseHovered(&MSide1))
						MouseHover |= MOUSE_HOVER_SIDE1;
					if(Ui()->MouseHovered(&MSide2))
						MouseHover |= MOUSE_HOVER_SIDE2;
				}

				IGraphics::CTextureHandle MouseTex = MouseDiagramTexture(Graphics(), MouseHover);
				Graphics()->BlendNormal();
				Graphics()->WrapClamp();
				Graphics()->TextureSet(MouseTex);
				Graphics()->QuadsBegin();
				Graphics()->QuadsSetSubset(0.0f, 0.0f, 1.0f, 1.0f);
				Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
				IGraphics::CQuadItem MouseQuad(CanvasX, CanvasY, (float)MOUSE_DIAGRAM_W, (float)MOUSE_DIAGRAM_H);
				Graphics()->QuadsDrawTL(&MouseQuad, 1);
				Graphics()->QuadsEnd();
				Graphics()->TextureClear();
				Graphics()->WrapNormal();

				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[0], 0, &MLeft, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_1;
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[1], 0, &MRight, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_2;
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[2], 0, &MWheel, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_3;
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[3], 0, &MSide1, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_4;
				if(!PopupOpen && Ui()->DoButtonLogic(&s_aMouseButtons[4], 0, &MSide2, BUTTONFLAG_LEFT))
					s_PopupKey = KEY_MOUSE_5;

				TextRender()->TextColor(0.86f, 0.90f, 0.97f, 1.0f);
				{
					CUIRect L = MLeft, R = MRight;
					L.h = 14.0f;
					L.y = MouseY + s_MouseSplitY - 18.0f;
					R.h = 14.0f;
					R.y = L.y;
					Ui()->DoLabel(&L, "左键", 8.5f, TEXTALIGN_MC);
					Ui()->DoLabel(&R, "右键", 8.5f, TEXTALIGN_MC);
				}
				TextRender()->TextColor(0.72f, 0.85f, 1.0f, 1.0f);
				Ui()->DoLabel(&MSide1, "X1", 7.5f, TEXTALIGN_MC);
				Ui()->DoLabel(&MSide2, "X2", 7.5f, TEXTALIGN_MC);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);



			});

		// ---- 通栏卡片：快捷饼（左：饼预览 + 按键；右：卡片列表，点卡片在下面下拉出它的勾选项；按住拖进饼里装配） ----
		{
			static CButtonContainer s_aPieFuncButtons[32];
			static CButtonContainer s_QuickPieKeyButton;
			static CButtonContainer s_QuickPieKeyClearButton;
			static CButtonContainer s_aPieTriggerButtons[2];
			static bool s_bWaitingPieKey = false;
			static int s_DragFunc = -1;
			static bool s_DragMoved = false;
			static vec2 s_DragStart = vec2(0.0f, 0.0f);
			static int s_PieDragSlot = -1;
			static bool s_PieDragMoved = false;
			static vec2 s_PieDragStart = vec2(0.0f, 0.0f);
			static char s_aOpenCard[32] = "";
			static int s_SelectedFunc = -1;
			static int s_PendingCard = -2;

			const float PieSide = 180.0f;
			const float PieRowH = 26.0f;
			const float PieCellH = PieRowH + 6.0f;
			const float PieLeftW = PieSide + 16.0f;
			const int NumFuncs = CQuickPie::NumIds(); // 含 index 0 空槽
			const int FuncCols = 4;

			// 一级列表：空槽 + 独立功能（自杀）+ 设置页各卡片（按功能表里首次出现的顺序）
			const char *apCardName[16];
			int aCardPrimary[16];
			int NumCards = 0;
			for(int i = 1; i < NumFuncs && NumCards < 16; i++)
			{
				const char *pCard = CQuickPie::CardOfId(CQuickPie::IdAt(i));
				if(pCard[0] == '\0')
					continue;
				bool Seen = false;
				for(int k = 0; k < NumCards; k++)
				{
					if(str_comp(apCardName[k], pCard) == 0)
					{
						Seen = true;
						break;
					}
				}
				if(Seen)
					continue;
				apCardName[NumCards] = pCard;
				aCardPrimary[NumCards] = i;
				NumCards++;
			}
			int aCardCount[16];
			for(int c = 0; c < NumCards; c++)
				aCardCount[c] = 0;
			for(int i = 1; i < NumFuncs; i++)
			{
				const char *pCard = CQuickPie::CardOfId(CQuickPie::IdAt(i));
				for(int c = 0; c < NumCards; c++)
				{
					if(str_comp(apCardName[c], pCard) == 0)
					{
						aCardCount[c]++;
						break;
					}
				}
			}
			const int SelfKillIdx = CQuickPie::IndexOfId("act.kill");
			const bool CardOpen = s_aOpenCard[0] != '\0';

			// 这个功能是不是已经在饼里（外环 6 格或内圈中心）
			auto IsInPie = [&](const char *pId) {
				if(pId == nullptr || pId[0] == '\0')
					return false;
				for(int k = 0; k < CQuickPie::NUM_OUTER; k++)
				{
					if(str_comp(CQuickPie::ConfiguredId(k), pId) == 0)
						return true;
				}
				return str_comp(CQuickPie::ConfiguredId(CQuickPie::SLOT_CENTER), pId) == 0;
			};
			// 同一个功能只留一格：装配前先把别处的清掉
			auto RemoveIdFromPie = [&](const char *pId) {
				if(pId == nullptr || pId[0] == '\0')
					return;
				for(int k = 0; k < CQuickPie::NUM_OUTER; k++)
				{
					if(str_comp(CQuickPie::ConfiguredId(k), pId) == 0)
						CQuickPie::SetConfiguredId(k, "");
				}
				if(str_comp(CQuickPie::ConfiguredId(CQuickPie::SLOT_CENTER), pId) == 0)
					CQuickPie::SetConfiguredId(CQuickPie::SLOT_CENTER, "");
			};

			const int BaseCells = 2 + NumCards;
			const int BaseRows = (BaseCells + FuncCols - 1) / FuncCols;
			int OpenCount = 0;
			if(CardOpen)
			{
				for(int i = 1; i < NumFuncs; i++)
				{
					if(str_comp(CQuickPie::CardOfId(CQuickPie::IdAt(i)), s_aOpenCard) == 0)
						OpenCount++;
				}
			}
			const int OpenRows = CardOpen ? (OpenCount + FuncCols - 1) / FuncCols : 0;
			const float BaseGridH = PieCellH * (float)BaseRows;
			const float OpenPanelH = CardOpen ? (8.0f + 18.0f + 6.0f + PieCellH * (float)OpenRows + 4.0f) : 0.0f;
			const float FuncGridH = BaseGridH + OpenPanelH;
			const float PieRightH = 20.0f + 8.0f + FuncGridH;
			const float PieBodyH = std::max(PieSide + 8.0f + PieRowH * 2.0f + 6.0f, PieRightH);
			const float PieCardH = 3.0f + 24.0f + 15.0f + 8.0f + PieBodyH;

			DrawWidePanel(PieCardH, [&](CUIRect Content) {
				CUIRect TitleRect, Body;
				Content.HSplitTop(15.0f, &TitleRect, &Body);
				Body.HSplitTop(8.0f, nullptr, &Body);
				{
					CUIRect Bar;
					TitleRect.VSplitLeft(3.0f, &Bar, &TitleRect);
					Bar.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.95f), IGraphics::CORNER_ALL, 2.0f);
					TitleRect.VSplitLeft(6.0f, nullptr, &TitleRect);
				}
				TextRender()->TextColor(0.95f, 0.97f, 1.0f, 1.0f);
				Ui()->DoLabel(&TitleRect, "快捷饼", 16.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				const bool PieBound = CQuickPie::IsUsableKey(g_Config.m_ClQuickPieKey);
				{
					char aHint[160];
					if(PieBound)
					{
						char aKey[32];
						BindKeyLabel(aKey, sizeof(aKey), g_Config.m_ClQuickPieKey);
						if(g_Config.m_ClQuickPieTrigger == CQuickPie::TRIGGER_HOVER)
							str_format(aHint, sizeof(aHint), "按住 %s 开饼，滑到扇区上执行（绿色 = 已开启），Esc 关闭", aKey);
						else
							str_format(aHint, sizeof(aHint), "按住 %s 开饼，左键点击选择（绿色 = 已开启），Esc 关闭", aKey);
					}
					else
						str_copy(aHint, "先在左下角给「按键」设一个键", sizeof(aHint));
					TextRender()->TextColor(0.66f, 0.70f, 0.78f, 1.0f);
					Ui()->DoLabel(&TitleRect, aHint, 10.0f, TEXTALIGN_MR);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
				}

				CUIRect LeftCol, Divider, RightCol;
				Body.VSplitLeft(PieLeftW, &LeftCol, &RightCol);
				RightCol.VSplitLeft(1.0f, &Divider, &RightCol);
				RightCol.VSplitLeft(16.0f, nullptr, &RightCol);
				Divider.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.10f), IGraphics::CORNER_ALL, 0.0f);

				// ---- 左边：饼预览（悬停高亮；拖着功能过来时高亮将要落进去的那格） ----
				CUIRect Preview = LeftCol;
				Preview.h = PieSide;
				const vec2 PieCenter = vec2(Preview.x + Preview.w * 0.5f, Preview.y + Preview.h * 0.5f);
				const float PieRadius = std::min(Preview.w, Preview.h) * 0.5f - 6.0f;
				const float PieInner = PieRadius * std::clamp((float)g_Config.m_ClQuickPieInner / 100.0f, 0.20f, 0.60f);
				const vec2 Mouse = vec2(Ui()->MouseX(), Ui()->MouseY());

				// 鼠标落点属于哪个槽位：-1 = 不在饼上；饼心 = SLOT_CENTER
				auto SlotAtMouse = [&](const vec2 &Pos, float ExtraRadius = 8.0f) -> int {
					if(PieRadius <= 20.0f)
						return -1;
					const float DiffX = Pos.x - PieCenter.x;
					const float DiffY = Pos.y - PieCenter.y;
					const float Dist = sqrtf(DiffX * DiffX + DiffY * DiffY);
					if(Dist > PieRadius + ExtraRadius)
						return -1;
					if(Dist <= PieInner)
						return CQuickPie::SLOT_CENTER;
					// 扇区中心分别是 0°/60°/…/300°，取方向最接近的那个
					float Best = -2.0f;
					int BestSlot = 0;
					for(int i = 0; i < CQuickPie::NUM_OUTER; i++)
					{
						const vec2 Dir = direction(2.0f * pi / (float)CQuickPie::NUM_OUTER * (float)i);
						const float Dot = Dist > 0.001f ? (DiffX * Dir.x + DiffY * Dir.y) / Dist : 1.0f;
						if(Dot > Best)
						{
							Best = Dot;
							BestSlot = i;
						}
					}
					return BestSlot;
				};

				int HoverSlot = -1;
				if(PieRadius > 20.0f && Ui()->MouseHovered(&Preview))
					HoverSlot = SlotAtMouse(Mouse);
				// 饼里已经有功能的槽位也能按住拖动：落到别的槽位就交换，拖出饼外就清空源槽。
				if(s_PieDragSlot < 0 && s_DragFunc < 0 && !PopupOpen && HoverSlot >= 0 && Ui()->MouseButtonClicked(0))
				{
					if(CQuickPie::ConfiguredId(HoverSlot)[0] != '\0')
					{
						s_PieDragSlot = HoverSlot;
						s_PieDragMoved = false;
						s_PieDragStart = Mouse;
					}
				}
				if(s_PieDragSlot >= 0 && distance(Mouse, s_PieDragStart) > 6.0f)
					s_PieDragMoved = true;
				// 从饼里拖出去时按绘制的圆边界判定，出圈就算「饼外」，不留 8px 容错。
				const int DragSlot = s_DragFunc >= 0 ? SlotAtMouse(Mouse) : (s_PieDragSlot >= 0 ? SlotAtMouse(Mouse, 0.0f) : -1);
				const int RawHighlightSlot = (s_DragFunc >= 0 || s_PieDragSlot >= 0) ? DragSlot : HoverSlot;
				const int HighlightSlot = RawHighlightSlot == CQuickPie::SLOT_CENTER && !CQuickPie::CenterSlotEnabled() ? -1 : RawHighlightSlot;
				CQuickPie::RenderPie(Graphics(), TextRender(), PieCenter, PieRadius, std::max(0.75f, (float)g_Config.m_ClQuickPieAlpha / 100.0f), HighlightSlot);

				// ---- 左列上排：触发方式。点击确认 / 滑到扇区上立即执行 ----
				{
					CUIRect TriggerRow, LabelRect, ButtonsRect, Chip;
					LeftCol.HSplitTop(PieSide, nullptr, &LeftCol);
					LeftCol.HSplitTop(8.0f, nullptr, &LeftCol);
					LeftCol.HSplitTop(PieRowH, &TriggerRow, &LeftCol);
					LeftCol.HSplitTop(6.0f, nullptr, &LeftCol);
					TriggerRow.VSplitLeft(54.0f, &LabelRect, &ButtonsRect);
					TextRender()->TextColor(0.82f, 0.86f, 0.95f, 1.0f);
					Ui()->DoLabel(&LabelRect, "触发方式", 12.0f, TEXTALIGN_ML);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
					const float ChipGap = 6.0f;
					const float ChipW = (ButtonsRect.w - ChipGap) / 2.0f;
					const char *apTriggerNames[2] = {"点击执行", "滑到即用"};
					for(int i = 0; i < 2; i++)
					{
						ButtonsRect.VSplitLeft(ChipW, &Chip, &ButtonsRect);
						if(i == 0)
							ButtonsRect.VSplitLeft(ChipGap, nullptr, &ButtonsRect);
						const bool On = g_Config.m_ClQuickPieTrigger == i;
						const bool Hovered = Ui()->MouseHovered(&Chip);
						if(!PopupOpen && Ui()->DoButtonLogic(&s_aPieTriggerButtons[i], i, &Chip, BUTTONFLAG_LEFT))
						{
							g_Config.m_ClQuickPieTrigger = i;
							if(i == CQuickPie::TRIGGER_HOVER)
							{
								// 滑到即用只开放外圈六格；中心槽必须留空，且不能继续显示旧的装配。
								g_Config.m_ClQuickPieCenter[0] = '\0';
								s_SelectedFunc = -1;
								s_DragFunc = -1;
								s_PieDragSlot = -1;
							}
						}
						if(On)
						{
							Chip.Draw(ColorRGBA(Accent.r, Accent.g, Accent.b, 0.96f), IGraphics::CORNER_ALL, 7.0f);
							DrawClayButtonStrong(Graphics(), Chip, 7.0f);
						}
						else
						{
							Chip.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.12f : 0.05f), IGraphics::CORNER_ALL, 7.0f);
							DrawClayButton(Graphics(), Chip, 7.0f);
						}
						TextRender()->TextColor(On ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f) : ColorRGBA(0.76f, 0.80f, 0.88f, 1.0f));
						Ui()->DoLabel(&Chip, apTriggerNames[i], 10.5f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
					}
				}

				// ---- 左下角：开饼按键（点一下改键；绑上以后右边出 ×） ----
				{
					CUIRect Row, NameRect, BtnRect, ClearRect;
					LeftCol.HSplitTop(PieRowH, &Row, &LeftCol);
					Row.VSplitLeft(40.0f, &NameRect, &BtnRect);
					TextRender()->TextColor(0.82f, 0.86f, 0.95f, 1.0f);
					Ui()->DoLabel(&NameRect, "按键", 12.0f, TEXTALIGN_ML);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

					char aBtnLabel[96];
					if(s_bWaitingPieKey)
						str_copy(aBtnLabel, "按下按键…（Esc 取消）", sizeof(aBtnLabel));
					else if(PieBound)
					{
						BindKeyLabel(aBtnLabel, sizeof(aBtnLabel), g_Config.m_ClQuickPieKey);
						str_append(aBtnLabel, "（点击改键）", sizeof(aBtnLabel));
					}
					else
						str_copy(aBtnLabel, "未绑定（点击设置）", sizeof(aBtnLabel));

					if(PieBound && !s_bWaitingPieKey)
					{
						BtnRect.VSplitRight(24.0f, &BtnRect, &ClearRect);
						BtnRect.VSplitRight(6.0f, &BtnRect, nullptr);
					}

					if(!PopupOpen && DoButton_Menu(&s_QuickPieKeyButton, aBtnLabel, s_bWaitingPieKey ? 1 : 0, &BtnRect))
						s_bWaitingPieKey = !s_bWaitingPieKey;

					if(PieBound && !s_bWaitingPieKey)
					{
						const bool Hovered = Ui()->MouseHovered(&ClearRect);
						if(Ui()->DoButtonLogic(&s_QuickPieKeyClearButton, 0, &ClearRect, BUTTONFLAG_LEFT))
							g_Config.m_ClQuickPieKey = 0;
						ClearRect.Draw(ColorRGBA(1.0f, 0.42f, 0.42f, Hovered ? 0.34f : 0.18f), IGraphics::CORNER_ALL, 5.0f);
						TextRender()->TextColor(1.0f, 0.86f, 0.86f, Hovered ? 1.0f : 0.85f);
						Ui()->DoLabel(&ClearRect, "×", 15.0f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
					}

					if(!PopupOpen && s_bWaitingPieKey)
					{
						for(int KeyId = KEY_FIRST; KeyId < KEY_LAST; KeyId++)
						{
							if(!Input()->KeyIsPressed(KeyId))
								continue;
							if(KeyId == KEY_ESCAPE)
								s_bWaitingPieKey = false;
							else if(KeyId == KEY_BACKSPACE)
							{
								g_Config.m_ClQuickPieKey = 0;
								s_bWaitingPieKey = false;
							}
							else if(CQuickPie::IsUsableKey(KeyId))
							{
								g_Config.m_ClQuickPieKey = KeyId;
								s_bWaitingPieKey = false;
							}
							break;
						}
					}
				}

				bool ClickSuppressed = false;
				bool DraggedThisRelease = false;

				// ---- 右边：一级是卡片，点卡片在它下面直接下拉出勾选项；任何按钮都能按住拖进饼里 ----
				{
					CUIRect InfoRow, Grid;
					RightCol.HSplitTop(20.0f, &InfoRow, &RightCol);
					RightCol.HSplitTop(8.0f, nullptr, &RightCol);
					Grid = RightCol;

					TextRender()->TextColor(0.72f, 0.78f, 0.88f, 1.0f);
					Ui()->DoLabel(&InfoRow, "点卡片展开勾选项；拖名字进饼 = 装配；饼内拖 = 换位，拖出饼 = 清空（绿色 = 当前选中）", 11.0f, TEXTALIGN_ML);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

					const float CellGap = 8.0f;
					const float CellW = (Grid.w - CellGap * (float)(FuncCols - 1)) / (float)FuncCols;

					auto CellAt = [&](float X, float Y) {
						CUIRect Cell;
						Cell.x = X;
						Cell.y = Y;
						Cell.w = CellW;
						Cell.h = PieRowH;
						return Cell;
					};
					// 一个可拖拽的按钮：DragIndex = 拖动时写进饼的功能序号（0 = 空槽）；
					// ClickCode：-2 点一下不做事，-3 点一下选中（左边亮条），>=100 点开第 ClickCode-100 张卡
					auto DrawDragButton = [&](int BtnIndex, CUIRect Cell, const char *pText, int DragIndex, int ClickCode, bool Placed, bool Current) {
						const bool Hovered = Ui()->MouseHovered(&Cell);
						if(s_PieDragSlot < 0 && Ui()->DoButtonLogic(&s_aPieFuncButtons[BtnIndex], 0, &Cell, BUTTONFLAG_LEFT))
						{
							if(ClickCode == -3)
							{
								s_SelectedFunc = DragIndex;
								s_aOpenCard[0] = '\0'; // 点一级项 = 换目标，下面的栏收起
							}
							else if(ClickCode == -4)
								s_SelectedFunc = -1;
							else if(ClickCode != -2)
								s_PendingCard = ClickCode;
						}
						// 绿色只表示"这一项是当前选中的"，全局只有一个（不跟饼内容挂钩）
						(void)Placed;
						const ColorRGBA Bg = Current ? ColorRGBA(0.13f, 0.50f, 0.28f, Hovered ? 0.98f : 0.86f) : ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.16f : 0.09f);
						Cell.Draw(Bg, IGraphics::CORNER_ALL, 5.0f);
						if(Current)
						{
							CUIRect Edge = Cell;
							Edge.w = 3.0f;
							Edge.Draw(ColorRGBA(0.30f, 0.95f, 0.55f, 0.95f), IGraphics::CORNER_ALL, 1.5f);
						}
						TextRender()->TextColor(Current ? 0.90f : 0.95f, 1.0f, Current ? 0.92f : 1.0f, 1.0f);
						Ui()->DoLabel(&Cell, pText, 14.0f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
						if(s_DragFunc < 0 && s_PieDragSlot < 0 && !PopupOpen && Hovered && Ui()->MouseButtonClicked(0))
						{
							s_DragFunc = DragIndex;
							s_DragMoved = false;
							s_DragStart = Mouse;
						}
					};

					// 空槽 / 自杀 / 各卡片
					DrawDragButton(0, CellAt(Grid.x, Grid.y), "空槽", 0, -4, false, false);
					DrawDragButton(1, CellAt(Grid.x + (CellW + CellGap), Grid.y), "自杀", SelfKillIdx, -3,
						SelfKillIdx > 0 && IsInPie(CQuickPie::IdAt(SelfKillIdx)), s_SelectedFunc == SelfKillIdx);
					for(int c = 0; c < NumCards && 2 + c < BaseRows * FuncCols; c++)
					{
						const int Slot = 2 + c;
						const bool Open = CardOpen && str_comp(apCardName[c], s_aOpenCard) == 0;
						const CUIRect CardCell = CellAt(Grid.x + (CellW + CellGap) * (float)(Slot % FuncCols), Grid.y + PieCellH * (float)(Slot / FuncCols));
						// 和功能项用同一套绿：整屏只有一个绿色焦点（展开的卡片，或点中的那一项）
						// 卡里只有一个功能时不展开，点一下就等于选中它（没有栏可看）
						if(aCardCount[c] <= 1)
							DrawDragButton(2 + c, CardCell, apCardName[c], aCardPrimary[c], -3, false, s_SelectedFunc == aCardPrimary[c]);
						else
							DrawDragButton(2 + c, CardCell, apCardName[c], aCardPrimary[c], 100 + c, false, Open && s_SelectedFunc < 0);
					}

					// 展开的勾选项：紧贴网格下面一条，再点同一张卡片收起
					if(CardOpen)
					{
						CUIRect Panel = Grid;
						Panel.y = Grid.y + BaseGridH;
						Panel.h = OpenPanelH;
						Panel.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, 0.05f), IGraphics::CORNER_ALL, 6.0f);

						CUIRect PanelHead;
						PanelHead.x = Panel.x + 10.0f;
						PanelHead.y = Panel.y + 8.0f;
						PanelHead.w = Panel.w - 20.0f;
						PanelHead.h = 18.0f;
						TextRender()->TextColor(Accent.r, Accent.g, Accent.b, 1.0f);
						Ui()->DoLabel(&PanelHead, s_aOpenCard, 12.0f, TEXTALIGN_ML);
						TextRender()->TextColor(0.60f, 0.65f, 0.74f, 1.0f);
						Ui()->DoLabel(&PanelHead, "再点卡片名收起", 10.0f, TEXTALIGN_MR);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

						const float ItemX = Panel.x + 10.0f;
						const float ItemY = Panel.y + 8.0f + 18.0f + 6.0f;
						const float ItemW = (Panel.w - 20.0f - CellGap * (float)(FuncCols - 1)) / (float)FuncCols;
						int ItemSlot = 0;
						for(int i = 1; i < NumFuncs && ItemSlot < FuncCols * 4; i++)
						{
							const char *pId = CQuickPie::IdAt(i);
							if(str_comp(CQuickPie::CardOfId(pId), s_aOpenCard) != 0)
								continue;
							const char *pLabel = CQuickPie::LabelOfId(pId);
							CUIRect Cell;
							Cell.x = ItemX + (ItemW + CellGap) * (float)(ItemSlot % FuncCols);
							Cell.y = ItemY + PieCellH * (float)(ItemSlot / FuncCols);
							Cell.w = ItemW;
							Cell.h = PieRowH;
							DrawDragButton(16 + ItemSlot, Cell, pLabel[0] != '\0' ? pLabel : "空槽", i, -3, IsInPie(pId), s_SelectedFunc == i);
							ItemSlot++;
						}
					}

					if(s_DragFunc >= 0)
					{
						if(distance(Mouse, s_DragStart) > 6.0f)
							s_DragMoved = true;

						if(!Ui()->MouseButton(0))
						{
							// 松手：真的拖进饼里才算数
							if(s_DragMoved)
							{
								DraggedThisRelease = true;
								if(DragSlot >= 0 && (DragSlot != CQuickPie::SLOT_CENTER || CQuickPie::CenterSlotEnabled()))
								{
									if(s_DragFunc > 0)
									{
										// 同一个功能只留一格，先清掉别处的
										RemoveIdFromPie(CQuickPie::IdAt(s_DragFunc));
										s_SelectedFunc = s_DragFunc;
									}
									CQuickPie::SetConfiguredId(DragSlot, s_DragFunc > 0 ? CQuickPie::IdAt(s_DragFunc) : "");
								}
								ClickSuppressed = true;
							}
							s_DragFunc = -1;
							s_DragMoved = false;
						}
						else if(s_DragMoved)
						{
							const char *pLabel = s_DragFunc > 0 ? CQuickPie::LabelOfId(CQuickPie::IdAt(s_DragFunc)) : "空槽";
							CUIRect Ghost;
							Ghost.h = 22.0f;
							Ghost.w = TextRender()->TextWidth(12.0f, pLabel) + 26.0f;
							Ghost.x = Mouse.x + 14.0f;
							Ghost.y = Mouse.y - 11.0f;
							Ghost.Draw(ColorRGBA(0.16f, 0.46f, 0.88f, 0.88f), IGraphics::CORNER_ALL, 6.0f);
							TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
							Ui()->DoLabel(&Ghost, pLabel, 12.0f, TEXTALIGN_MC);
						}
					}

					if(s_PieDragSlot >= 0)
					{
						if(!Ui()->MouseButton(0))
						{
							if(s_PieDragMoved)
							{
								DraggedThisRelease = true;
								const int SourceSlot = s_PieDragSlot;
								const int TargetSlot = SlotAtMouse(Mouse, 0.0f);
								if(TargetSlot == CQuickPie::SLOT_CENTER && !CQuickPie::CenterSlotEnabled())
								{
									// 滑到触发时中心格禁用：拖到中间是无效落点，不装配也不清空源槽。
								}
								else if(TargetSlot >= 0)
								{
									if(TargetSlot != SourceSlot)
									{
										// 先把两端都读出来再写：外圈拖中心、中心拖外圈都可以。
										char aSource[256], aTarget[256];
										str_copy(aSource, CQuickPie::ConfiguredId(SourceSlot), sizeof(aSource));
										str_copy(aTarget, CQuickPie::ConfiguredId(TargetSlot), sizeof(aTarget));
										CQuickPie::SetConfiguredId(SourceSlot, aTarget);
										CQuickPie::SetConfiguredId(TargetSlot, aSource);
									}
								}
								else
									CQuickPie::SetConfiguredId(SourceSlot, "");
							}
							s_PieDragSlot = -1;
							s_PieDragMoved = false;
						}
						else if(s_PieDragMoved)
						{
							const char *pLabel = CQuickPie::LabelOfId(CQuickPie::ConfiguredId(s_PieDragSlot));
							if(pLabel[0] == '\0')
								pLabel = "未知功能";
							CUIRect Ghost;
							Ghost.h = 22.0f;
							Ghost.w = TextRender()->TextWidth(12.0f, pLabel) + 26.0f;
							Ghost.x = Mouse.x + 14.0f;
							Ghost.y = Mouse.y - 11.0f;
							Ghost.Draw(ColorRGBA(0.16f, 0.46f, 0.88f, 0.88f), IGraphics::CORNER_ALL, 6.0f);
							TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
							Ui()->DoLabel(&Ghost, pLabel, 12.0f, TEXTALIGN_MC);
						}
					}

					// 卡片的展开/收起放在松手时做：按下就展开会和"按住拖卡片"打架
					if(s_PendingCard != -2 && !Ui()->MouseButton(0))
					{
						const int Pending = s_PendingCard;
						s_PendingCard = -2;
						if(!DraggedThisRelease && !ClickSuppressed && Pending >= 100 && Pending - 100 < NumCards)
						{
							s_SelectedFunc = -1; // 换卡片 = 换目标，旧的高亮清掉
							if(str_comp(apCardName[Pending - 100], s_aOpenCard) == 0)
								s_aOpenCard[0] = '\0';
							else
								str_copy(s_aOpenCard, apCardName[Pending - 100], sizeof(s_aOpenCard));
						}
					}
				}
			});
		}

		static CButtonContainer s_aKeyButtons[8];
		static CButtonContainer s_aClearButtons[8];
		const float KeysHeight = (5.0f + 22.0f) * 8.0f + 3.0f + 16.0f * 2.0f;
		DrawCard("快捷键", KeysHeight, [&](CUIRect Content) {
			CUIRect Row;
			struct SKeyRow
			{
				int *m_pKey;
				const char *m_pName;
			};
			SKeyRow aRows[] = {
				{&g_Config.m_ClAutoKeySkin, "锤击复制皮肤"},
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
			aRows[7].m_pName = aHammerRowName;
			for(int i = 0; i < 8; i++)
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

		// ---- 卡片：切锤（自动切锤开关 + 触发距离 + 武器保护名单） ----
		{
			static CButtonContainer s_aGuardWeaponButtons[5];
			// 勾选 3 行 + 滑条 1 行 + 方按钮 1 行 + 说明 3 行
			const float GameCardHeight = (5.0f + 20.0f) * 5.0f + 19.0f + (5.0f + 20.0f) + (3.0f + 16.0f);
			DrawCard("切锤", GameCardHeight, [&](CUIRect Content) {
				CUIRect Row;

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClAutoSwitchHammer, "智能切锤（开火时自动瞄准能锤到的敌人，锤一下再切回原武器）", g_Config.m_ClAutoSwitchHammer, &Row))
				{
					g_Config.m_ClAutoSwitchHammer ^= 1;
				}

				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClAutoSwitchHammerPrearm, "提前架锤（目标进入锤击范围就先切锤，点击立即挥锤）", g_Config.m_ClAutoSwitchHammerPrearm, &Row))
				{
					g_Config.m_ClAutoSwitchHammerPrearm ^= 1;
				}
				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&Row, "开启后会先拿着锤子等点击；不点击也会保持，目标离开真实锤击范围会自动切回原武器。", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				// 触发距离：可锤到的目标还需在这个范围内（0 = 不限距离；仍只打真实够得到的）
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				{
					CUIRect Label, Bar;
					Row.VSplitMid(&Label, &Bar, std::min(10.0f, Row.w * 0.05f));
					char aBuf[128];
					if(g_Config.m_ClAutoSwitchHammerRange <= 0)
						str_copy(aBuf, "目标距离上限: 不限", sizeof(aBuf));
					else
						str_format(aBuf, sizeof(aBuf), "目标距离上限: %.1f 格", g_Config.m_ClAutoSwitchHammerRange / 32.0f);
					Ui()->DoLabel(&Label, aBuf, Label.h * CUi::ms_FontmodHeight * 0.8f, TEXTALIGN_ML);

					float Rel = CUi::ms_LinearScrollbarScale.ToRelative(g_Config.m_ClAutoSwitchHammerRange, 0, 400);
					Rel = Ui()->DoScrollbarH(&g_Config.m_ClAutoSwitchHammerRange, &Bar, Rel);
					g_Config.m_ClAutoSwitchHammerRange = CUi::ms_LinearScrollbarScale.ToAbsolute(Rel, 0, 400);
				}

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&Row, "按真实锤击范围自动瞄准可命中的敌人，优先少转准星；够不到不切、不空挥。32 单位 = 1 格，最左 = 不限距离。", 11.0f, TEXTALIGN_ML);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

				// 保护名单：勾上的武器，手持期间自动切锤完全不介入
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				if(DoButton_CheckBox(&g_Config.m_ClAutoHammerGuard, "保护名单（手持勾选的武器时不自动切锤）", g_Config.m_ClAutoHammerGuard, &Row))
				{
					g_Config.m_ClAutoHammerGuard ^= 1;
				}

				// 五把功能枪的方形勾选块，点一下切换对应的位
				Content.HSplitTop(5.0f, nullptr, &Content);
				Content.HSplitTop(20.0f, &Row, &Content);
				{
					static const char *s_apGuardWeaponNames[5] = {"手枪", "霰弹", "榴弹", "激光", "刀"};
					CUIRect Label, Chips;
					Row.VSplitLeft(Row.w * 0.36f, &Label, &Chips);
					TextRender()->TextColor(0.82f, 0.86f, 0.95f, 1.0f);
					Ui()->DoLabel(&Label, "受保护的武器", Label.h * CUi::ms_FontmodHeight * 0.8f, TEXTALIGN_ML);
					TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);

					const float ChipGap = 4.0f;
					const float ChipWidth = (Chips.w - ChipGap * 4.0f) / 5.0f;
					for(int i = 0; i < 5; i++)
					{
						CUIRect Chip;
						Chips.VSplitLeft(ChipWidth, &Chip, &Chips);
						if(i < 4)
							Chips.VSplitLeft(ChipGap, nullptr, &Chips);

						const int Weapon = i + 1; // 1 手枪 / 2 霰弹 / 3 手雷 / 4 激光 / 5 刀
						const bool On = (g_Config.m_ClAutoHammerGuardWeapons & (1 << Weapon)) != 0;
						const bool Hovered = Ui()->MouseHovered(&Chip);
						if(Ui()->DoButtonLogic(&s_aGuardWeaponButtons[i], i, &Chip, BUTTONFLAG_LEFT))
							g_Config.m_ClAutoHammerGuardWeapons ^= (1 << Weapon);

						if(On)
						{
							Chip.Draw(ColorRGBA(0.36f, 0.55f, 0.95f, 0.95f), IGraphics::CORNER_ALL, 7.0f);
							DrawClayButtonStrong(Graphics(), Chip, 7.0f);
						}
						else
						{
							Chip.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, Hovered ? 0.12f : 0.05f), IGraphics::CORNER_ALL, 7.0f);
							DrawClayButton(Graphics(), Chip, 7.0f);
						}
						TextRender()->TextColor(On ? ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f) : ColorRGBA(0.76f, 0.80f, 0.88f, 1.0f));
						Ui()->DoLabel(&Chip, s_apGuardWeaponNames[i], 12.0f, TEXTALIGN_MC);
						TextRender()->TextColor(1.0f, 1.0f, 1.0f, 1.0f);
					}
				}

				Content.HSplitTop(3.0f, nullptr, &Content);
				Content.HSplitTop(16.0f, &Row, &Content);
				TextRender()->TextColor(0.7f, 0.7f, 0.7f, 1.0f);
				Ui()->DoLabel(&Row, "默认除锤子外全勾。控制台：lf_guard 切总开关 / lf_guard 4 切激光 / lf_guard_all 1|0 / lf_guard_status。", 11.0f, TEXTALIGN_ML);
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
			DrawGlassPanel(Graphics(), Panel, 12.0f);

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
			DrawClayButton(Graphics(), AddCmdBtn, 4.0f);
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
			DrawClayButton(Graphics(), CloseRect, 5.0f);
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
				DrawGlassPanel(Graphics(), AP, 10.0f);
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
				DrawClayButton(Graphics(), AddOk, 5.0f);
				TextRender()->TextColor(1.0f, 1.0f, 1.0f, HasCmd2 ? 1.0f : 0.45f);
				Ui()->DoLabel(&AddOk, "添加", 11.0f, TEXTALIGN_MC);
				AddCancel.Draw(ColorRGBA(1.0f, 1.0f, 1.0f, CancelHovered ? 0.18f : 0.08f), IGraphics::CORNER_ALL, 5.0f);
				DrawClayButton(Graphics(), AddCancel, 5.0f);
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
		DrawGlassPanel(Graphics(), P, 12.0f);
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
		DrawClayButton(Graphics(), Close2, 5.0f);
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
