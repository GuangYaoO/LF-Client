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

	// 避让调试信息（avoid_danger_debug）
	int m_AvoidDbgReason = 0;
	int m_AvoidDbgSurvive = 0;
	int m_AvoidDbgMaxTicks = 0;
	float m_AvoidDbgClearance = 0.0f;
	float m_AvoidDbgMaxClearance = 0.0f;
	int m_AvoidDbgMargin = 0;
	bool m_AvoidDbgMustAvoid = false;
	bool m_AvoidDbgFeasible = false;
	int m_AvoidDbgOutDir = 0;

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

private:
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

	/**
	 * Keeps the local tee out of tiles that would kill or freeze it.
	 *
	 * The client has the full map (game + front layer), so the tiles can be
	 * queried directly. The decision is made by replaying the movement
	 * physics for a few ticks for each candidate direction and checking
	 * whether the resulting trajectory ends up in a dangerous tile.
	 *
	 * Only steers when the current intent actually leads into danger, so the
	 * player keeps full control everywhere else.
	 */
	void ApplyDangerAvoidance(CNetObj_PlayerInput *pInput);
	bool IsDangerousTile(int TileIndex) const;
	bool IsDangerAt(vec2 Pos) const;
	/**
	 * Checks the whole 28x28 body box (plus `Margin` units of clearance)
	 * against the tile grid.
	 *
	 * Sampling only the centre point is wrong: a vertical strip of freeze
	 * tiles is only noticed once the centre is already inside it, which
	 * means the tee is half submerged before the assist reacts.
	 */
	bool IsBodyInDanger(vec2 Pos, float Margin) const;
	/**
	 * Walks the segment `From` -> `To` and reports whether the body touches a
	 * dangerous tile anywhere along it.
	 *
	 * A single sample per tick is not enough: at terminal velocity the tee
	 * moves more than a whole tile per tick and would skip right over a
	 * freeze strip.
	 */
	bool SegmentHitsDanger(vec2 From, vec2 To, float Margin) const;
	bool HasDangerNearby(vec2 Pos, int RadiusTiles) const;

	struct CAvoidEval
	{
		// How many ticks the trajectory survives, `MaxTicks` = never touches.
		int m_Survive = 0;
		// Smallest distance to a dangerous tile anywhere along the trajectory.
		float m_Clearance = 0.0f;
	};
	/**
	 * Strong/accurate simulation: replays the real `CCharacterCore::Tick` on a
	 * throw-away copy of the local player, so hook drag, jumping and the
	 * collision response are all reproduced exactly.
	 */
	CAvoidEval EvaluateCandidate(const CCharacterCore &Base, const CNetObj_PlayerInput &Input, int Dir, bool Hook, int MaxTicks) const;
	/**
	 * Lexicographic comparison with per-dimension thresholds.
	 *
	 * Survival and clearance must NOT be folded into one number: a one tick
	 * difference is simulation noise and would flip the choice back and forth
	 * every frame (the "several A/D per second" jitter). Survival therefore
	 * needs a 2 tick margin, clearance a 1 unit margin.
	 */
	static bool IsBetter(const CAvoidEval &A, const CAvoidEval &B);
	/** Distance from the body box at `Pos` to the nearest dangerous tile. */
	float DangerClearance(vec2 Pos, int RadiusTiles) const;

	// How long the assist has been pushing against the player's own direction.
	// It may only do that for a short burst, then it has to hand the key back.
	int m_AvoidInsistTicks = 0;
	// Ticks during which the assist stays completely out of the way after such a
	// burst, so the player always gets a usable stretch of forward movement.
	int m_AvoidCooldownTicks = 0;

	// Ticks left during which the hook button is forced off after the strong
	// mode released the hook, so a held mouse button cannot instantly re-hook.
	int m_HookReleaseTicks = 0;
	// Hysteresis flag: once the assist starts steering it keeps a wider
	// clearance before letting go, otherwise it would push, release, get
	// pushed back in and push again — which reads as slowly drifting in.

	/**
	 * Keeps the local tee balanced on another player's head.
	 *
	 * Two tees closer than 35 units push each other along the connecting line
	 * (`CCharacterCore::TickDeferred`), so any horizontal offset turns into a
	 * sideways shove that makes you slide off. Only a centred stack is stable.
	 *
	 * The offset is corrected with a PD controller on the relative horizontal
	 * position and velocity: no bang-bang chatter, and it anticipates the shove
	 * instead of waiting for it.
	 */
	void ApplyHeadStack(CNetObj_PlayerInput *pInput);
	// 连续纠偏量 → 方向键（预测式：按下去会不会过冲）
	int ApplyHeadStackDir(float Control, float Threshold, float Accel = 1.5f, float OvershootTolerance = 1.0f);
	// 把正上方的人顶到自己头上
	void ApplyAutoBump(CNetObj_PlayerInput *pInput);

	int m_BumpJumpUntil = -1;   // 这次跳跃脉冲持续到哪个 tick
	int m_BumpJumpAt = -1;      // 下次允许起跳的 tick（冷却）
	/** Player to stack on: the sync target if set, else whoever is right below. */
	int FindHeadStackTarget() const;
	// `m_Hook` is only written on press/release events, so forcing it to zero
	// has to be undone on the next frame or the key would be swallowed for good.
	int m_HookBackup = 0;
	bool m_HookSuppressed = false;

	bool m_HeadStackHook = false;   // 站头强力模式的钩子辅助状态（带迟滞）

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
