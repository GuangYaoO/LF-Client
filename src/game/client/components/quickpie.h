/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_QUICKPIE_H
#define GAME_CLIENT_COMPONENTS_QUICKPIE_H

#include <engine/console.h>

#include <game/client/component.h>

class IGraphics;
class ITextRender;

// 饼状快捷栏：按住键显示，外环 6 个扇区 + 内圈 1 个槽，一共 7 个平级功能位。
// 准星指到哪个扇区只做预览高亮，必须左键点一下才执行；松手或 Esc 只关闭、不执行。
class CQuickPie : public CComponent
{
public:
	static constexpr int NUM_OUTER = 6; // 外环扇区数
	static constexpr int NUM_SLOTS = NUM_OUTER + 1; // 0..5 外环，6 内圈
	static constexpr int SLOT_CENTER = NUM_OUTER;

private:
	bool m_Active = false;
	bool m_HotKeyWasDown = false; // 设置页里那个「按键」上一帧是否按着，用来判断松手
	bool m_HotKeyOpened = false; // 当前这个饼是不是由 cl_quickpie_key 按住打开的
	int m_Selected = -1;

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
	}

	// 功能 ID 表，设置页和 /quickpie 命令共用
	// 能不能拿来做快捷饼的按住键（左键要留作确认，Esc/Backspace 留给取消）
	static bool IsUsableKey(int Key);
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
