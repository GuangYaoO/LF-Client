/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_CONTROLS_H
#define GAME_CLIENT_COMPONENTS_CONTROLS_H

#include <base/vmath.h>

#include <engine/client.h>
#include <engine/console.h>

#include <generated/protocol.h>

#include <game/client/component.h>

class CCharacterCore;

class CControls : public CComponent
{
public:
	float GetMinMouseDistance() const;
	float GetMaxMouseDistance() const;

	enum class EMouseInputType
	{
		ABSOLUTE,
		RELATIVE,
		AUTOMATED,
	};

	bool m_aMouseOnAction[NUM_DUMMIES];
	vec2 m_aMousePos[NUM_DUMMIES];
	vec2 m_aMousePosOnAction[NUM_DUMMIES];
	vec2 m_aTargetPos[NUM_DUMMIES];

	EMouseInputType m_aMouseInputType[NUM_DUMMIES];

	int m_aAmmoCount[NUM_WEAPONS];

	int64_t m_LastSendTime;
	CNetObj_PlayerInput m_aInputData[NUM_DUMMIES];

	// 镜像诊断（只读，HUD 显示用）
	bool m_MirrorOk = false;      // 本帧是否成功生成了镜像输入
	int m_MirrorSrcPresses = 0;   // 目标的开火按下次数（诊断用）
	int m_AutoHammerDbgState = 0; // 自动切锤状态机（诊断用）
	int m_AutoHammerDbgHold = 0;  // 是否在压火
	int m_AutoHammerDbgDown = 0;  // 左键是否真的按着
	int m_MirrorOutPresses = 0;   // 我方实际送出的开火按下次数（诊断用）
	int m_MirrorTarget = -1;      // 目标 ClientId
	int m_MirrorDelay = 0;        // 当前使用的延迟（tick）
	int m_MirrorOutDir = 0;       // 生成的方向
	int m_MirrorOutJump = 0;
	int m_MirrorOutHook = 0;
	int m_MirrorOutFire = 0;
	int m_MirrorSrcJumped = 0;    // 对方 m_Jumped 原值
	int m_MirrorSrcHookState = 0; // 对方 m_HookState
	int m_MirrorSrcAttackTick = 0;// 对方 m_AttackTick
	int m_MirrorFail = 0;         // 0=成功 1=总开关/镜像关 2=找不到目标 3=目标无快照 4=历史没攒够

	// 上一帧镜像写进 m_aInputData 的值。用来区分"玩家真的按了这个键"和"镜像自己留下的残值"：
	// m_aInputData 是持久状态，镜像写完之后它下一帧还在，如果不区分，
	// 就会被当成"玩家按着"，于是每帧都用它覆盖新的镜像值 —— 动作冻结在第一次，看起来就是卡住。
	CNetObj_PlayerInput m_MirrorLastWritten = {};
	// 镜像是否真的生效过。只有生效过才需要在中断时清理，
	// 否则总开关关着时每帧都会把玩家的方向清零，人直接动不了。
	bool m_MirrorWasActive = false;
	CNetObj_PlayerInput m_aLastData[NUM_DUMMIES];
	int m_aInputDirectionLeft[NUM_DUMMIES];
	int m_aInputDirectionRight[NUM_DUMMIES];
	int m_aShowHookColl[NUM_DUMMIES];


	CControls();
	int Sizeof() const override { return sizeof(*this); }

	void OnReset() override;
	void OnRender() override;
	void OnMessage(int MsgType, void *pRawMsg) override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;
	void OnConsoleInit() override;
	virtual void OnPlayerDeath();

	int SnapInput(int *pData);
	void ClampMousePos();
	void ResetInput(int Dummy);
	// 在当前世界屏幕坐标下画智能钩的扇形边界和目标高亮
	void RenderAutoHookOverlay();

private:
	void ResetAutoHook();
	bool AutoHookTargetValid(int Target, const vec2 &Origin, float Range, float EncodeDistance) const;
	int AutoHookFindTarget(const vec2 &Origin, const vec2 &Aim, float Range) const;
	void ApplyAutoHook(CNetObj_PlayerInput *pInput);

	// 智能钩状态。m_AutoHookOrigin/Aim/Range 每 tick 更新，供 HUD 画预览。
	int m_AutoHookTarget = -1;
	vec2 m_AutoHookOrigin = vec2(0.0f, 0.0f);
	vec2 m_AutoHookAim = vec2(1.0f, 0.0f);
	float m_AutoHookRange = 0.0f;
	bool m_AutoHookApplied = false;

	/**
	 * Mirrors the actions of the player selected in the "player sync" settings
	 * (config `player_sync_name`) onto the local input.
	 *
	 * The server forwards other players' inputs via `Sv_PreInput` messages,
	 * which contain direction, jump, fire, hook, weapon selection and the aim
	 * target. So the local tee can be made to do exactly what the target does.
	 *
	 * The jump/fire/hook inputs are counter based (odd = pressed, even =
	 * released), so the mirrored values are translated into counter increments
	 * relative to what was last sent.
	 */
	bool GetMirrorInput(CNetObj_PlayerInput *pInput);
	static void ConKeyInputState(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyInputCounter(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyFire(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyInputSet(IConsole::IResult *pResult, void *pUserData);
	static void ConKeyInputNextPrevWeapon(IConsole::IResult *pResult, void *pUserData);
	static void ConTpToCursor(IConsole::IResult *pResult, void *pUserData);
	static void ConTpDummyToCursor(IConsole::IResult *pResult, void *pUserData);
	vec2 CursorWorldPos() const;
	void SendPracticeTeleportToCursor(int Conn);
};
#endif
