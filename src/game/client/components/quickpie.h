/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_QUICKPIE_H
#define GAME_CLIENT_COMPONENTS_QUICKPIE_H

#include <engine/console.h>

#include <game/client/component.h>

class IGraphics;
class ITextRender;

// 饼状快捷栏：按住键显示，外环 6 个扇区 + 内圈 1 个槽。
// 默认点击槽位执行；也可切换为滑到外圈扇区上立即执行，此时中心槽禁用且必须留空。
class CQuickPie : public CComponent
{
public:
	static constexpr int NUM_OUTER = 6; // 外环扇区数
	static constexpr int NUM_SLOTS = NUM_OUTER + 1; // 0..5 外环，6 内圈
	static constexpr int SLOT_CENTER = NUM_OUTER;
	static constexpr int TRIGGER_CLICK = 0;
	static constexpr int TRIGGER_HOVER = 1;

private:
	bool m_Active = false;
	bool m_HotKeyWasDown = false; // 设置页里那个「按键」上一帧是否按着，用来判断松手
	bool m_HotKeyOpened = false; // 当前这个饼是不是由 cl_quickpie_key 按住打开的
	int m_Selected = -1;
	bool m_HoverPrimed = false; // 滑到触发：已记下打开时的初始悬停槽，避免开饼瞬间误触
	int m_HoverBlockedSlot = -1; // 滑到触发：这个初始槽要等指针离开后重新滑入才执行

	static void ConKeyQuickPie(IConsole::IResult *pResult, void *pUserData);

	void ExecuteSlot(int Slot);
	// 按当前准星方向现场算一遍槽位，供点击命中使用，不依赖上一帧的悬停高亮。
	int SelectionAtAim();

public:
	CQuickPie();
	int Sizeof() const override { return sizeof(*this); }

	void OnReset() override;
	void OnConsoleInit() override;
	void OnRender() override;
	void OnRelease() override;
	bool OnInput(const IInput::CEvent &Event) override;

	bool IsActive() const { return m_Active; }
	void ClosePie()
	{
		m_Active = false;
		m_HotKeyOpened = false;
		m_Selected = -1;
		m_HoverPrimed = false;
		m_HoverBlockedSlot = -1;
	}

	// 功能 ID 表，设置页和 /quickpie 命令共用
	// 能不能拿来做快捷饼的按住键（左键要留作确认，Esc/Backspace 留给取消）
	static bool IsUsableKey(int Key);
	// 滑到触发时中心槽没有可装配内容，读取/写入都按空槽处理。
	static bool CenterSlotEnabled();
	static int NumIds();
	static const char *IdAt(int Index);
	static int IndexOfId(const char *pId);
	static const char *LabelOfId(const char *pId);
	// 这条功能属于设置页哪张卡片（卡片标题）；自杀这类独立功能返回空串
	static const char *CardOfId(const char *pId);
	// 取当前配置里第 Slot 个槽的 ID（Slot 6 = 内圈）；没配置返回空串
	static const char *ConfiguredId(int Slot);
	// 改槽位并写回配置（外环会重拼那条分号串）
	static void SetConfiguredId(int Slot, const char *pId);
	// 画一个饼：游戏内和设置页预览共用这一段
	static void RenderPie(IGraphics *pGfx, ITextRender *pText, vec2 Center, float Radius, float Alpha, int HighlightedSlot);
};

#endif
