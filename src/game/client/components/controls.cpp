/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "controls.h"

#include <base/dbg.h>
#include <base/io.h>
#include <base/mem.h>
#include <base/time.h>
#include <base/vmath.h>

#include <cstdio>
#include <cstring>

#include <engine/client.h>
#include <engine/shared/config.h>

// 灵动岛音乐播放器展开时冻结游戏输入（hud.cpp 定义）
extern bool g_MusicPlayerActive;

// 自动切锤的临时诊断日志（排查完可以整段删掉）
static void AutoHammerLog(const char *pFormat, int A = 0, int B = 0, int C = 0, int D = 0)
{
	IOHANDLE File = io_open("D:/a/hammer_dbg.txt", IOFLAG_APPEND);
	if(!File)
		return;
	char aBuf[128];
	std::snprintf(aBuf, sizeof(aBuf), pFormat, A, B, C, D);
	io_write(File, aBuf, (int)std::strlen(aBuf));
	io_write_newline(File);
	io_close(File);
}

#include <generated/protocol.h>

#include <game/client/components/camera.h>
#include <game/client/components/chat.h>
#include <game/client/components/menus.h>
#include <game/client/music_island.h>
#include <game/client/components/scoreboard.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/localization.h>
#include <game/mapitems.h>

#include <algorithm>
#include <cmath>
#include <limits>

// 自动切锤用的原始状态：+fire 命令的真实按下状态（会被引擎原始字段的变化修正）
static bool g_AutoHammerFireDown[NUM_DUMMIES] = {false, false};

// 自动切锤的状态（放函数外，死亡/重开要能清干净）
static int s_AutoHammerState = 0; // 0 空闲，1 请求切锤，2 补开火，3 拿着锤子不放，4 回切原武器
static int s_AutoHammerRestoreWeapon = -1;
// 上一轮应该回到的武器。回枪请求可能因为快照/丢包没落地，人还停在锤子上，
// 这时不能把状态清掉（清掉之后就再也没人请求回枪，表现就是"切不回枪"）。
static int s_AutoHammerLastRestore = -1;
// 兜底只在「刚回枪却没落地」的短窗口里生效（15 tick）。窗口过了还停在锤子上，
// 那就是玩家自己按数字键选的锤子，绝不能把他拽回去。
static int s_AutoHammerRestoreGuard = 0;
static int s_AutoHammerWaitTicks = 0;
// 上一 tick 我们自己写进 m_Fire / m_WantedWeapon 的值。引擎把玩家的按键直接写进这两个字段，
// 所以「原始值 != 我们上次写的值」就说明是玩家自己动了手 —— 这比监听按键事件可靠，
// 松手事件丢失（切窗口/在窗口外松开）时也不会卡在锤子上。
static int s_AutoHammerWrittenFire = -1;
static int s_AutoHammerWrittenWant = -1;
// 从「补开火」进入「回切」时，如果玩家还按着左键，就先不让它重新触发切锤，
// 必须等松手再按。否则长按会一直停在锤子上永远回不去。
static bool s_AutoHammerBlockRearm = false;
// 挥完锤、切回枪之后，如果左键还按着，就继续压住开火：
// 只有松手再按（新的一次按下）才允许枪真正开火，避免"枪一回来就走火"。
static bool s_AutoHammerHoldFire = false;

// m_Fire 是 0~63 的计数器，服务器用 CountInput 从"上一帧"一步一步走到"这一帧"，
// 中间每经过一个奇数就算一次按下。所以它只能单调 +1：
// 想放开开火时绝不能写 m_Fire &= ~1（5 -> 4 会让它绕完整圈，凭空数出几十次按下，
// 实际表现就是"松开按键时又多打一下"）。这里统一走"最多 +1 落位到目标奇偶"。
static int MirrorFireStep(int Fire, int WantOdd)
{
	Fire &= INPUT_STATE_MASK;
	if((Fire & 1) == (WantOdd ? 1 : 0))
		return Fire;
	return (Fire + 1) & INPUT_STATE_MASK;
}
// m_Fire 是 0~63 的自增计数器，服务器用 CountInput(上一帧, 这一帧) 数出中间经过了几个奇数。
// 所以"让这一帧不开火"不能只是把它写成偶数 —— 上一帧是 4、这一帧写成 6，中间已经经过了 5，
// 服务器照样算一次按下（打出来就是一枪）。真正的静默是让它停在上一帧那个偶数上不动。
static int FireSilentFrom(int LastFire)
{
	LastFire &= INPUT_STATE_MASK;
	// 上一帧是奇数说明那一枪已经在路上，只能补一步落到偶数（这一步不算新的按下）
	if(LastFire & 1)
		return (LastFire + 1) & INPUT_STATE_MASK;
	return LastFire; // 原地不动：CountInput 0 次
}
// 让这一帧正好按下一次（并从上一帧停到下一个偶数，等于"点一下"）：
// 从 Last 出发走到 Last+2，中间只经过 Last+1 这一个奇数 -> 服务器数出 1 次。
static int FireClickFrom(int LastFire)
{
	return (LastFire + 2) & INPUT_STATE_MASK;
}

static void ResetAutoHammerSwitch()
{
	s_AutoHammerState = 0;
	s_AutoHammerRestoreWeapon = -1;
	s_AutoHammerWaitTicks = 0;
	s_AutoHammerWrittenFire = -1;
	s_AutoHammerWrittenWant = -1;
	s_AutoHammerBlockRearm = false;
	s_AutoHammerHoldFire = false;
}

// 自动切锤的「附近有没有人」判定半径，单位是世界坐标（32 = 1 格）
// 0 表示不看距离，附近有人就切（实际就是整张图都算）
static bool AutoHammerSomeoneNearby(const CGameClient *pGameClient, int *pFoundId, int *pFoundDist)
{
	*pFoundId = -1;
	*pFoundDist = -1;

	const int LocalId = pGameClient->m_Snap.m_LocalClientId;
	const bool MySolo = LocalId >= 0 && LocalId < MAX_CLIENTS && pGameClient->m_aClients[LocalId].m_Solo;
	// 自己在 solo 区域里：这块地方只有自己，外面的人打不到、也看不见，一律不算
	if(MySolo)
		return false;

	if(g_Config.m_ClAutoSwitchHammerRange <= 0)
	{
		// 0 = 不限距离
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(i == LocalId)
				continue;
			const auto &Client = pGameClient->m_aClients[i];
			if(!Client.m_Active || Client.m_Solo != MySolo)
				continue;
			*pFoundId = i;
			*pFoundDist = 0;
			return true;
		}
		return false;
	}

	const float Range = (float)g_Config.m_ClAutoSwitchHammerRange;
	const vec2 MePos = pGameClient->m_LocalCharacterPos;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == LocalId)
			continue;
		const auto &Client = pGameClient->m_aClients[i];
		if(!Client.m_Active)
			continue;
		// 对方在 solo 区域里（和你不在同一块地方）：隔着一层，锤不到
		if(Client.m_Solo != MySolo)
			continue;
		const float Dist = distance(Client.m_RenderPos, MePos);
		if(Dist <= Range)
		{
			*pFoundId = i;
			*pFoundDist = (int)Dist;
			return true;
		}
	}
	return false;
}

// 自动切锤：手里拿着别的武器按左键 -> 切到锤子锤一下，再切回原来那把武器。
// 返回 true 表示这一 tick 的输入被本功能接管，必须发包（否则服务器收不到切枪请求）。
//
// 为什么不能"同一 tick 切锤 + 开火"：
// 服务器 CCharacter::HandleWeaponSwitch() 判断要不要切用的是 m_LatestInput，
// 但真正取的武器号是 m_Input（上一 tick 已经应用的输入）。也就是说这 tick 才写进来的
// m_WantedWeapon 要等下一个包才会被用上，同一 tick 开火的还是原来那把枪。
//
// 所以流程按 tick 固定排程，不再等快照/预测回报（那是要等一个 RTT 的，手感会拖）：
//   第 1 tick：只请求切锤，压掉开火
//   第 2 tick：仍然请求切锤 + 开火 -> 服务器在这 tick 才把锤子换上，同一 tick 就把这一锤挥出去
//   之后若干 tick：请求回切原武器，前两 tick 压着开火，避免枪刚到手就走火
// 全程用固定 tick 计数收尾，所以连点也不会因为状态判断漏掉"回切"这一步。
static bool ApplyAutoHammerSwitch(CGameClient *pGameClient, CNetObj_PlayerInput *pInput, bool FireKeyDown, int SnapWeapon, int PredWeapon, int LastFire)
{
	(void)PredWeapon; // 走固定 tick 排程后不再需要预测武器的回报

	const int RawFire = pInput->m_Fire;
	const int RawWant = pInput->m_WantedWeapon;

	if(!g_Config.m_ClAutoSwitchHammer || SnapWeapon < 0)
	{
		ResetAutoHammerSwitch();
		return false;
	}

	// 玩家自己的动作优先：引擎把按键直接写进 m_Fire，所以「原始值 != 我们自己上次写的值」
	// 就说明是玩家动了手（松手事件丢失时也不会卡住）。
	bool UserFire = FireKeyDown;
	if(s_AutoHammerWrittenFire >= 0 && RawFire != s_AutoHammerWrittenFire)
		UserFire = (RawFire & 1) != 0;

	if(s_AutoHammerState != 0 && RawWant != 0 && RawWant != s_AutoHammerWrittenWant)
	{
		// 玩家自己按了数字键切武器：立刻让路
		AutoHammerLog("user weapon %d cancel", RawWant - 1, 0);
		ResetAutoHammerSwitch();
		return false;
	}

	// 松开左键就解除「不许重触发」的锁
	if(!UserFire)
		s_AutoHammerBlockRearm = false;

	const int State = s_AutoHammerState;

	if(State == 0)
	{
		int FoundId = -1;
		int FoundDist = -1;
		const bool SomeoneNearby = AutoHammerSomeoneNearby(pGameClient, &FoundId, &FoundDist);
		if(UserFire && !s_AutoHammerBlockRearm && SnapWeapon != WEAPON_HAMMER && SnapWeapon != WEAPON_NINJA && SomeoneNearby)
		{
			s_AutoHammerRestoreWeapon = SnapWeapon;
			s_AutoHammerState = 1;
			s_AutoHammerWaitTicks = 0;
			AutoHammerLog("arm restore=%d near_id=%d dist=%d", s_AutoHammerRestoreWeapon, FoundId, FoundDist);
		}
	}
	else if(State == 3)
	{
		// 回切阶段还没走完又按了左键：直接重开一轮（人还在锤子上就立刻补下一锤）
		if(UserFire && !s_AutoHammerBlockRearm && s_AutoHammerWaitTicks >= 2)
		{
			s_AutoHammerState = 1;
			s_AutoHammerWaitTicks = 0;
		}
	}

	const int EmitState = s_AutoHammerState;

	switch(EmitState)
	{
	case 1:
		// 只请求切锤，绝不发开火沿：这一 tick 服务器手上还是枪，发沿就是开枪
		pInput->m_WantedWeapon = WEAPON_HAMMER + 1;
		pInput->m_Fire = FireSilentFrom(LastFire);
		break;
	case 2:
		// 快照已确认手上是锤子，这一 tick 才给开火沿 -> 这一锤真正挥出去
		pInput->m_WantedWeapon = WEAPON_HAMMER + 1;
		pInput->m_Fire = FireClickFrom(LastFire);
		break;
	case 3:
		if(s_AutoHammerRestoreWeapon >= 0)
			pInput->m_WantedWeapon = s_AutoHammerRestoreWeapon + 1;
		// 回枪全程压火：按左键的意图是“锤一下”，不是“锤完顺手开一枪”
		pInput->m_Fire = FireSilentFrom(LastFire);
		break;
	default:
		if(s_AutoHammerRestoreGuard > 0)
			s_AutoHammerRestoreGuard--;
		// 已经挥完锤、回到枪上了，但左键还没松：继续压住开火，等他松手
		if(s_AutoHammerHoldFire)
		{
			if(UserFire)
			{
				pInput->m_Fire = FireSilentFrom(LastFire);
				s_AutoHammerWrittenFire = -1;
				s_AutoHammerWrittenWant = -1;
				g_AutoHammerFireDown[g_Config.m_ClDummy] = UserFire;
				return true;
			}
			s_AutoHammerHoldFire = false;
		}
		// 快照还显示在锤子上（回枪请求没落地）：继续请求，别把人粘在锤子上
		if(s_AutoHammerRestoreGuard > 0 && RawWant == 0 && s_AutoHammerLastRestore >= 0 && s_AutoHammerLastRestore < NUM_WEAPONS && SnapWeapon == WEAPON_HAMMER)
		{
			pInput->m_WantedWeapon = s_AutoHammerLastRestore + 1;
			pInput->m_Fire = FireSilentFrom(LastFire);
			s_AutoHammerWrittenFire = pInput->m_Fire;
			s_AutoHammerWrittenWant = pInput->m_WantedWeapon;
			g_AutoHammerFireDown[g_Config.m_ClDummy] = UserFire;
			return true;
		}
		// 玩家自己按了数字键换武器：原样放过去，不许用我们的残留值盖掉
		if(RawWant != 0 && RawWant != s_AutoHammerWrittenWant)
		{
			s_AutoHammerWrittenFire = -1;
			s_AutoHammerWrittenWant = -1;
			g_AutoHammerFireDown[g_Config.m_ClDummy] = UserFire;
			return false;
		}
		// 空闲：把自己留下的切枪请求清掉，免得残留的 m_WantedWeapon 一直拽着切枪
		if(s_AutoHammerWrittenWant > 0 || s_AutoHammerWrittenFire > 0)
		{
			pInput->m_WantedWeapon = 0;
			pInput->m_Fire = FireSilentFrom(LastFire);
			s_AutoHammerWrittenFire = -1;
			s_AutoHammerWrittenWant = -1;
			g_AutoHammerFireDown[g_Config.m_ClDummy] = UserFire;
			return true;
		}
		s_AutoHammerWrittenFire = -1;
		s_AutoHammerWrittenWant = -1;
		g_AutoHammerFireDown[g_Config.m_ClDummy] = UserFire;
		return false;
	}

	// 写完输入再推进状态
	if(EmitState == 1)
	{
		s_AutoHammerWaitTicks++;
		if(SnapWeapon == WEAPON_HAMMER || s_AutoHammerWaitTicks >= 2)
		{
			// 服务器已经换上锤子（或固定 3 tick 已过，服务器必定换好）：下一 tick 才发开火沿
			s_AutoHammerState = 2;
			s_AutoHammerWaitTicks = 0;
			AutoHammerLog("hammer ready, swing next", 0, 0);
		}
		else if(s_AutoHammerWaitTicks > 10)
		{
			// 换枪请求一直没生效：直接回去，别停在锤子上
			s_AutoHammerState = 3;
			s_AutoHammerWaitTicks = 0;
			s_AutoHammerBlockRearm = UserFire;
			s_AutoHammerHoldFire = false;
			AutoHammerLog("switch timeout cur=%d", SnapWeapon, 0);
		}
	}
	else if(EmitState == 2)
	{
		// 这一锤已经挥出去了：开始回切。还按着的话先上锁，等松手再按才会再切锤
		s_AutoHammerState = 3;
		s_AutoHammerWaitTicks = 0;
		s_AutoHammerBlockRearm = UserFire;
		s_AutoHammerHoldFire = UserFire;
		AutoHammerLog("swing sent restore=%d", s_AutoHammerRestoreWeapon, 0);
	}
	else if(EmitState == 3)
	{
		s_AutoHammerWaitTicks++;
		// 只认服务器快照：预测武器是按我们自己的请求推出来的，永远“已经回到枪上”，
		// 用它确认会在服务器还没换枪时就撒手，结果就是回不去
		const bool BackOnRestore = s_AutoHammerRestoreWeapon >= 0 && SnapWeapon == s_AutoHammerRestoreWeapon;
		// 回枪也一样：请求连发 5 tick 服务器必定已经换回来，不再干等快照（白等一个 RTT）
		if((BackOnRestore && s_AutoHammerWaitTicks >= 2) || s_AutoHammerWaitTicks >= 4)
		{
			AutoHammerLog("restore done cur=%d want=%d", SnapWeapon, s_AutoHammerRestoreWeapon);
			if(s_AutoHammerRestoreWeapon >= 0)
				s_AutoHammerLastRestore = s_AutoHammerRestoreWeapon;
			s_AutoHammerRestoreGuard = 15;
			s_AutoHammerRestoreWeapon = -1;
			s_AutoHammerState = 0;
		}
		else if(s_AutoHammerWaitTicks > 40)
		{
			// 一直回不去：继续每 tick 请求，只把等待计数降下来别无限涨
			AutoHammerLog("restore slow cur=%d want=%d", SnapWeapon, s_AutoHammerRestoreWeapon);
			s_AutoHammerWaitTicks = 10;
		}
	}

	s_AutoHammerWrittenFire = pInput->m_Fire;
	s_AutoHammerWrittenWant = pInput->m_WantedWeapon;
	g_AutoHammerFireDown[g_Config.m_ClDummy] = UserFire;
	return true;
}
CControls::CControls()
{
	mem_zero(&m_aLastData, sizeof(m_aLastData));
	std::fill(std::begin(m_aMouseOnAction), std::end(m_aMouseOnAction), false);
	std::fill(std::begin(m_aMousePos), std::end(m_aMousePos), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aMousePosOnAction), std::end(m_aMousePosOnAction), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aTargetPos), std::end(m_aTargetPos), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aMouseInputType), std::end(m_aMouseInputType), EMouseInputType::ABSOLUTE);
}

void CControls::OnReset()
{
	ResetInput(0);
	ResetInput(1);

	std::fill(std::begin(m_aAmmoCount), std::end(m_aAmmoCount), 0);

	m_LastSendTime = 0;

	ResetAutoHammerSwitch();
}

void CControls::ResetInput(int Dummy)
{
	m_aLastData[Dummy].m_Direction = 0;
	// simulate releasing the fire button
	if((m_aLastData[Dummy].m_Fire & 1) != 0)
		m_aLastData[Dummy].m_Fire++;
	m_aLastData[Dummy].m_Fire &= INPUT_STATE_MASK;
	m_aLastData[Dummy].m_Jump = 0;
	m_aInputData[Dummy] = m_aLastData[Dummy];

	m_aInputDirectionLeft[Dummy] = 0;
	m_aInputDirectionRight[Dummy] = 0;
}

void CControls::OnPlayerDeath()
{
	std::fill(std::begin(m_aAmmoCount), std::end(m_aAmmoCount), 0);
	ResetAutoHammerSwitch();
}

struct CInputState
{
	CControls *m_pControls;
	int *m_apVariables[NUM_DUMMIES];
	bool m_IsMouseAction;
};

void CControls::ConKeyInputState(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;

	if(pState->m_pControls->GameClient()->m_GameInfo.m_BugDDRaceInput && pState->m_pControls->GameClient()->m_Snap.m_SpecInfo.m_Active)
		return;

	const int Stroke = pResult->GetInteger(0);
	*pState->m_apVariables[g_Config.m_ClDummy] = Stroke;

	if(Stroke != 0 && pState->m_IsMouseAction && g_Config.m_ClSubTickAiming && pState->m_pControls->GameClient()->m_Binds.m_HandlingNewBind)
		pState->m_pControls->m_aMouseOnAction[g_Config.m_ClDummy] = true;
}

void CControls::ConKeyInputCounter(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;

	if((pState->m_pControls->GameClient()->m_GameInfo.m_BugDDRaceInput && pState->m_pControls->GameClient()->m_Snap.m_SpecInfo.m_Active) || pState->m_pControls->GameClient()->m_Spectator.IsActive())
		return;

	int *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
	const int Stroke = pResult->GetInteger(0);
	if(((*pVariable) & 1) != Stroke)
	{
		(*pVariable)++;
		if(Stroke != 0 && pState->m_IsMouseAction && g_Config.m_ClSubTickAiming && pState->m_pControls->GameClient()->m_Binds.m_HandlingNewBind)
			pState->m_pControls->m_aMouseOnAction[g_Config.m_ClDummy] = true;
	}
	*pVariable &= INPUT_STATE_MASK;
}


void CControls::ConKeyFire(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;
	int *pVariable = pState->m_apVariables[g_Config.m_ClDummy];
	const int Stroke = pResult->GetInteger(0);
	const bool bPress = Stroke != 0 && ((*pVariable) & 1) != Stroke;
	// 自动切锤要的是"手指真的按着"的状态，而不是 m_Fire（那个会被本功能自己改写）
	g_AutoHammerFireDown[g_Config.m_ClDummy] = Stroke != 0;
	ConKeyInputCounter(pResult, pUserData);
}

struct CInputSet
{
	CControls *m_pControls;
	int *m_apVariables[NUM_DUMMIES];
	int m_Value;
};

void CControls::ConKeyInputSet(IConsole::IResult *pResult, void *pUserData)
{
	CInputSet *pSet = (CInputSet *)pUserData;
	if(pResult->GetInteger(0))
	{
		*pSet->m_apVariables[g_Config.m_ClDummy] = pSet->m_Value;
	}
}

void CControls::ConKeyInputNextPrevWeapon(IConsole::IResult *pResult, void *pUserData)
{
	CInputSet *pSet = (CInputSet *)pUserData;
	ConKeyInputCounter(pResult, pSet);
	pSet->m_pControls->m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = 0;
}

void CControls::OnConsoleInit()
{
	// game commands
	{
		static CInputState s_State = {this, {&m_aInputDirectionLeft[0], &m_aInputDirectionLeft[1]}, false};
		Console()->Register("+left", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Move left");
	}
	{
		static CInputState s_State = {this, {&m_aInputDirectionRight[0], &m_aInputDirectionRight[1]}, false};
		Console()->Register("+right", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Move right");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Jump, &m_aInputData[1].m_Jump}, false};
		Console()->Register("+jump", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Jump");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Hook, &m_aInputData[1].m_Hook}, true};
		Console()->Register("+hook", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Hook");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Fire, &m_aInputData[1].m_Fire}, true};
		Console()->Register("+fire", "", CFGFLAG_CLIENT, ConKeyFire, &s_State, "Fire");
	}
	{
		static CInputState s_State = {this, {&m_aShowHookColl[0], &m_aShowHookColl[1]}, false};
		Console()->Register("+showhookcoll", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Show Hook Collision");
	}

	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 1};
		Console()->Register("+weapon1", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to hammer");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 2};
		Console()->Register("+weapon2", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to gun");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 3};
		Console()->Register("+weapon3", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to shotgun");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 4};
		Console()->Register("+weapon4", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to grenade");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 5};
		Console()->Register("+weapon5", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to laser");
	}

	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_NextWeapon, &m_aInputData[1].m_NextWeapon}, 0};
		Console()->Register("+nextweapon", "", CFGFLAG_CLIENT, ConKeyInputNextPrevWeapon, &s_Set, "Switch to next weapon");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_PrevWeapon, &m_aInputData[1].m_PrevWeapon}, 0};
		Console()->Register("+prevweapon", "", CFGFLAG_CLIENT, ConKeyInputNextPrevWeapon, &s_Set, "Switch to previous weapon");
	}

	Console()->Register("tp_to_cursor", "", CFGFLAG_CLIENT, ConTpToCursor, this, "Practice: teleport yourself to your cursor");
	Console()->Register("tp_dummy_to_cursor", "", CFGFLAG_CLIENT, ConTpDummyToCursor, this, "Practice: teleport the other tee to your cursor");
}

void CControls::ConTpToCursor(IConsole::IResult *pResult, void *pUserData)
{
	CControls *pSelf = (CControls *)pUserData;
	if(pSelf->Client()->State() != IClient::STATE_ONLINE)
		return;

	pSelf->SendPracticeTeleportToCursor(g_Config.m_ClDummy ? IClient::CONN_DUMMY : IClient::CONN_MAIN);
}

void CControls::ConTpDummyToCursor(IConsole::IResult *pResult, void *pUserData)
{
	CControls *pSelf = (CControls *)pUserData;
	if(pSelf->Client()->State() != IClient::STATE_ONLINE)
		return;

	if(!pSelf->Client()->DummyConnected())
	{
		pSelf->GameClient()->Echo(Localize("Dummy is not connected"));
		return;
	}

	// Send on the inactive connection; the server only teleports the sender.
	pSelf->SendPracticeTeleportToCursor(g_Config.m_ClDummy ? IClient::CONN_MAIN : IClient::CONN_DUMMY);
}

vec2 CControls::CursorWorldPos() const
{
	const vec2 Center = GameClient()->m_Camera.m_Center;
	const vec2 TargetPos = m_aTargetPos[g_Config.m_ClDummy];
	return Center + (TargetPos - Center) * GameClient()->m_Camera.m_Zoom;
}

void CControls::SendPracticeTeleportToCursor(int Conn)
{
	const vec2 CursorPos = CursorWorldPos();
	CNetMsg_Cl_PracticeTeleport Msg;
	Msg.m_X = round_to_int(CursorPos.x);
	Msg.m_Y = round_to_int(CursorPos.y);
	Client()->SendPackMsg(Conn, &Msg, MSGFLAG_VITAL);
}

void CControls::OnMessage(int Msg, void *pRawMsg)
{
	if(Msg == NETMSGTYPE_SV_WEAPONPICKUP)
	{
		CNetMsg_Sv_WeaponPickup *pMsg = (CNetMsg_Sv_WeaponPickup *)pRawMsg;
		if(g_Config.m_ClAutoswitchWeapons)
			m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = pMsg->m_Weapon + 1;
		// We don't really know ammo count, until we'll switch to that weapon, but any non-zero count will suffice here
		m_aAmmoCount[std::max(0, pMsg->m_Weapon % NUM_WEAPONS)] = 10;
	}
}

bool CControls::GetMirrorInput(CNetObj_PlayerInput *pInput)
{
	m_MirrorOk = false;
	m_MirrorTarget = -1;
	m_MirrorFail = 1;
	m_MirrorDelay = g_Config.m_ClActionMirrorDelay;

	if(!g_Config.m_ClPlayerSyncMaster || !g_Config.m_ClActionMirror ||
		g_Config.m_ClPlayerSyncName[0] == '\0')
		return false;

	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0)
		return false;

	// find the selected player
	int TargetId = -1;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CGameClient::CClientData &ClientData = GameClient()->m_aClients[i];
		if(!ClientData.m_Active || i == LocalId)
			continue;
		if(str_comp_nocase(ClientData.m_aName, g_Config.m_ClPlayerSyncName) != 0)
			continue;
		TargetId = i;
		break;
	}
	m_MirrorTarget = TargetId;
	m_MirrorFail = 2;
	if(TargetId < 0)
		return false;

	// 需要快照里有目标玩家的角色数据
	const auto &Char = GameClient()->m_Snap.m_aCharacters[TargetId];
	m_MirrorFail = 3;
	if(!Char.m_Active)
		return false;

	// 目标换了就重置状态跟踪
	static int s_LastTargetId = -1;
	static int s_LastAttackTick = -1;
	static int s_LastJumpedTotal = -1;
	static float s_LastVelY = 0.0f;
	static bool s_HasJumpSample = false;
	static int s_JumpUntilTick = -1;
	static int s_FirePressTick = -1000;

	// 镜像延迟用：缓存目标最近若干个 tick 的状态。
	// 服务器快照本身有延迟，镜像再叠加一层，动作总是慢半拍；反过来如果预测超前，
	// 也可能"抢跑"。这个旋钮让你手动对齐到最舒服的位置。
	struct SMirrorState
	{
		int m_Tick;
		int m_Direction;
		int m_Jumped;
		int m_JumpedTotal;
		int m_VelY;
		int m_HookState;
		int m_AttackTick;
		int m_Weapon;
		int m_TargetX;
		int m_TargetY;
		bool m_HasExtended;
	};
	static constexpr int MIRROR_HISTORY = 16;
	static SMirrorState s_aHistory[MIRROR_HISTORY];

	if(s_LastTargetId != TargetId)
	{
		s_LastTargetId = TargetId;
		s_LastAttackTick = -1;
		s_LastJumpedTotal = -1;
		s_LastVelY = 0.0f;
		s_HasJumpSample = false;
		s_JumpUntilTick = -1;
		s_FirePressTick = -1000;
		for(auto &State : s_aHistory)
			State.m_Tick = -1;
		m_MirrorSrcPresses = 0;
		m_MirrorOutPresses = 0;
	}

	const int CurTick = Client()->GameTick(g_Config.m_ClDummy);
	{
		// 服务器快照可能在同一 GameTick 中途到达。以前只在 tick 变化时采样一次，
		// 新快照要等下一个 tick 才进历史，白白多 20ms；现在每次调用都刷新当前
		// tick 的槽位，让 action_mirror_delay=0 时立刻用上最新状态。
		// 历史槽位仍是每 tick 一个，delay>0 时回看旧槽位的行为不变。
		SMirrorState &Slot = s_aHistory[((CurTick % MIRROR_HISTORY) + MIRROR_HISTORY) % MIRROR_HISTORY];
		Slot.m_Tick = CurTick;
		Slot.m_Direction = Char.m_Cur.m_Direction;
		Slot.m_Jumped = Char.m_Cur.m_Jumped;
		// m_JumpedTotal 在扩展数据里（0.6 的 CNetObj_Character 没有这个字段）
		Slot.m_JumpedTotal = Char.m_HasExtendedData ? Char.m_ExtendedData.m_JumpedTotal : -1;
		Slot.m_VelY = Char.m_Cur.m_VelY;
		Slot.m_HookState = Char.m_Cur.m_HookState;
		Slot.m_AttackTick = Char.m_Cur.m_AttackTick;
		Slot.m_Weapon = Char.m_Cur.m_Weapon;
		Slot.m_HasExtended = Char.m_HasExtendedData;
		Slot.m_TargetX = Char.m_HasExtendedData ? Char.m_ExtendedData.m_TargetX : 0;
		Slot.m_TargetY = Char.m_HasExtendedData ? Char.m_ExtendedData.m_TargetY : 0;
	}

	// ---- 精确模式：直接采用服务器提前广播的目标输入（preinput） ----
	// 快照里的 m_Cur 是"他已经做出来的动作"，从它反推出来的输入注定慢半拍；
	// 开了 sv_preinput 的服务器会把玩家输入放在其正确 tick 之前转发给其他人，
	// 客户端本来就拿它做别人身上的预测。镜像直接照抄这一条输入，
	// 方向/瞄准/跳跃/钩子/开火/换武器就和屏幕上那一帧同 tick，不用再靠反推和脉冲补。
	if(g_Config.m_ClActionMirrorExact)
	{
		// 只前进的游标：FoundTick 会因丢包/抖动忽高忽低，如果每帧都把"当前这条"
		// 的按压状态直接写出去，同一次按下就会被写进去、退出来、再写进去 ——
		// 服务器看到的就是多下。所以状态只取"已经处理到的最新一 tick"。
		static int s_PreCursor = -1000;
		static int s_PreParity = 0;

		const CNetMsg_Sv_PreInput *pPre = nullptr;
		int FoundTick = -1;
		// 从最超前的往后找：服务器把输入提前送过来，越超前的那条越"新"，
		// 用上它就是直接吃掉网络往返那一段延迟（剩下的只是抢跑的时间）。
		for(int Ahead = g_Config.m_ClActionMirrorAhead; Ahead >= -1 && pPre == nullptr; Ahead--)
		{
			const int T = CurTick + 1 + Ahead;
			const CNetMsg_Sv_PreInput &Pre = GameClient()->m_aClients[TargetId].m_aPreInputs[((T % 200) + 200) % 200];
			if(Pre.m_IntendedTick == T)
			{
				pPre = &Pre;
				FoundTick = T;
			}
		}
		if(pPre)
		{
			// 真正的不连续（刚切目标 / 重连 / 长时间没数据）才重置
			if(s_PreCursor < CurTick - 20 || s_PreCursor > FoundTick + 5)
			{
				s_PreCursor = FoundTick - 1;
				s_PreParity = pPre->m_Fire & 1;
			}
			// 只往前走，绝不回退：回退会把处理过的按下重新算一次
			if(FoundTick > s_PreCursor)
			{
				for(int T = s_PreCursor + 1; T <= FoundTick; T++)
				{
					const CNetMsg_Sv_PreInput &St = GameClient()->m_aClients[TargetId].m_aPreInputs[((T % 200) + 200) % 200];
					if(St.m_IntendedTick != T)
						continue;
					const int NewParity = St.m_Fire & 1;
					if(NewParity && !s_PreParity)
						m_MirrorSrcPresses++;
					s_PreParity = NewParity;
				}
				s_PreCursor = FoundTick;
			}

			CNetObj_PlayerInput Input = m_aInputData[g_Config.m_ClDummy];
			if(g_Config.m_ClActionMirrorMove)
				Input.m_Direction = pPre->m_Direction;
			if(g_Config.m_ClActionMirrorJump)
				Input.m_Jump = pPre->m_Jump;
			if(g_Config.m_ClActionMirrorHook)
				Input.m_Hook = pPre->m_Hook;
			if(g_Config.m_ClActionMirrorWeapon && pPre->m_WantedWeapon >= 1 && pPre->m_WantedWeapon <= NUM_WEAPONS)
				Input.m_WantedWeapon = pPre->m_WantedWeapon;
			if(g_Config.m_ClActionMirrorFire)
			{
				// 按压状态取 s_PreParity（只前进的游标那一条），绝不取会回退的 FoundTick：
				// 他按着就一直按着、他松开就松开，按键沿的数量和他完全一致。
				Input.m_Fire = MirrorFireStep(Input.m_Fire, s_PreParity);
			}
			if(g_Config.m_ClActionMirrorAim)
			{
				const vec2 TargetMouse = vec2(pPre->m_TargetX, pPre->m_TargetY);
				const float DirLen = length(TargetMouse);
				if(DirLen > 1.0f)
				{
					const vec2 Dir = TargetMouse / DirLen;
					Input.m_TargetX = (int)(Dir.x * 400.0f);
					Input.m_TargetY = (int)(Dir.y * 400.0f);
				}
			}

			m_MirrorOk = true;
			m_MirrorFail = 0;
			m_MirrorOutDir = Input.m_Direction;
			m_MirrorOutJump = Input.m_Jump;
			m_MirrorOutHook = Input.m_Hook;
			m_MirrorOutFire = Input.m_Fire;
			*pInput = Input;
			return true;
		}
		m_MirrorFail = 5; // 精确模式没等到 preinput，退回快照反推
	}
	// 取延迟后的那一帧。历史没命中时（刚切目标、tick 回滚）退回最新值，
	// 而不是直接返回 false —— 中断一帧就会把输入清一次，看起来像闪一下。
	const int Delay = std::clamp(g_Config.m_ClActionMirrorDelay, 0, MIRROR_HISTORY - 1);
	const int WantTick = CurTick - Delay;
	const SMirrorState *pState = &s_aHistory[((WantTick % MIRROR_HISTORY) + MIRROR_HISTORY) % MIRROR_HISTORY];
	if(pState->m_Tick != WantTick)
	{
		pState = &s_aHistory[((CurTick % MIRROR_HISTORY) + MIRROR_HISTORY) % MIRROR_HISTORY];
		m_MirrorFail = 4;
		if(pState->m_Tick != CurTick)
			return false;
	}
	const SMirrorState &State = *pState;

	CNetObj_PlayerInput Input = m_aInputData[g_Config.m_ClDummy];

	// ---- 移动方向：直接从快照读 ----
	if(g_Config.m_ClActionMirrorMove)
		Input.m_Direction = State.m_Direction;

	// ---- 跳跃 ----
	// 用 m_JumpedTotal 的增量来检测"跳了一次"，然后发一个 2 tick 的短脉冲。
	// 为什么不直接照抄 m_Jumped & 1：
	//   对方按住跳跃时那个位一直是 1，我们也一直按住，结果只跳一次（跳跃本身是边沿触发）；
	//   而 m_JumpedTotal 每跳一次就 +1，落地后归零 —— 增量能准确对应"他又跳了一下"。
	if(g_Config.m_ClActionMirrorJump)
	{
		const float VelY = State.m_VelY / 256.0f;
		bool DidJump = false;

		if(s_HasJumpSample)
		{
			// 空中跳：m_JumpedTotal 会 +1
			if(State.m_JumpedTotal > s_LastJumpedTotal && s_LastJumpedTotal >= 0)
				DidJump = true;
			// 地面跳：m_JumpedTotal 被【归零】（不是 +1），所以上面那条永远抓不到第一段跳。
			// 改用 y 速度突变来判断：跳跃瞬间 m_Vel.y 会被设成 -GroundJumpImpulse（约 -13）。
			else if(s_LastVelY > -1.0f && VelY < -6.0f)
				DidJump = true;
		}

		if(DidJump)
			s_JumpUntilTick = CurTick + 2;

		s_LastJumpedTotal = State.m_JumpedTotal;
		s_LastVelY = VelY;
		s_HasJumpSample = true;

		Input.m_Jump = (CurTick <= s_JumpUntilTick) ? 1 : 0;
	}

	// ---- 钩子：m_HookState >= HOOK_FLYING(4) 表示钩子键按着 ----
	// 状态：-1=收回, 0=空闲, 1=开始收回, 3=收回结束, 4=飞行中, 5=钩住
	// 同样必须每帧写：4→5 的切换如果只做边沿检测，钩住那一帧会把 m_Hook 落回 0，直接断钩。
	if(g_Config.m_ClActionMirrorHook)
		Input.m_Hook = (State.m_HookState >= 4) ? 1 : 0;

	// ---- 开火 ----
	// m_Fire 是 0~63 的计数器，服务器看奇偶：奇数 = 这一 tick 请求开火（受射速限制）。
	// 只 +1 一次的话，下一帧就回落到偶数，所以只开一枪。
	// 改成"检测到开火后保持奇数 8 tick"：单发武器（锤子 250ms）只挥一次，
	// 连发武器（手枪 125ms）能连上。
	if(g_Config.m_ClActionMirrorFire && g_Config.m_ClActionMirrorExact)
	{
		// 精确模式下 preinput 偶尔断档（丢包 / 服务器没转发这一帧）会落到这里。
		// 这里【不能】再走下面那套"造脉冲"：每造一次脉冲就凭空多一个按压沿，
		// 服务器就多打一下 —— 之前 源3 我10 就是这么来的。
		// 正确做法是保持上一个镜像状态，等 preinput 接上再照抄。
		Input.m_Fire = MirrorFireStep(Input.m_Fire, (m_MirrorLastWritten.m_Fire & 1) ? 1 : 0);
	}
	else if(g_Config.m_ClActionMirrorFire)
	{
		if(s_LastAttackTick < 0)
			s_LastAttackTick = State.m_AttackTick;
		else if(State.m_AttackTick != s_LastAttackTick)
		{
			s_LastAttackTick = State.m_AttackTick;
			s_FirePressTick = CurTick;
		}

		// 服务器判定开火有两条路：
		//   1. CountInput(上一次, 这一次).m_Presses —— 需要 m_Fire 从偶数跳到奇数
		//      （锤子这类非 FullAuto 武器【只认这条】）
		//   2. FullAuto && (m_Fire & 1) —— 只要一直是奇数就会按射速连发（手枪、激光等）
		//
		// 两种情况要区别对待，否则锤子的节奏会跟着保持时长走，和对方对不上：
		//   锤子：只制造一次干净的 0→1 跳变，攻击次数严格等于 m_AttackTick 变化次数。
		//   其它：保持奇数一段时间，让 FullAuto 按自己的射速连发。
		// 按住窗口：锤子 3 tick、其它武器 9 tick（与之前一致）。
		// 以前固定先松开一 tick 再按，为的是保证 m_Fire 从偶数跳到奇数。
		// 但脉冲结束后本来就会把 m_Fire 清成偶数，两次攻击之间并不需要这一 tick；
		// 只有上一发还没松手（奇数）时才真的需要。常见情况直接按下，省掉固定 20ms，
		// 连续快速攻击仍保留松手保护，不会让「只开一枪」的 bug 复发。
		const int HoldTicks = (State.m_Weapon == WEAPON_HAMMER) ? 3 : 9;
		if(CurTick >= s_FirePressTick && CurTick <= s_FirePressTick + HoldTicks)
		{
			if(CurTick == s_FirePressTick && (Input.m_Fire & 1))
				Input.m_Fire = MirrorFireStep(Input.m_Fire, 0);
			else
				Input.m_Fire = MirrorFireStep(Input.m_Fire, 1);
		}
		else
			Input.m_Fire = MirrorFireStep(Input.m_Fire, 0);
	}

	// ---- 武器选择：从快照读当前武器 ----
	if(g_Config.m_ClActionMirrorWeapon)
	{
		if(State.m_Weapon >= 0 && State.m_Weapon < NUM_WEAPONS)
			Input.m_WantedWeapon = State.m_Weapon + 1;
	}

	// ---- 瞄准方向：镜像"方向"而不是绝对坐标 ----
	// 扩展数据里的 m_TargetX/Y 是对方鼠标相对其自身角色的偏移量
	// (服务器端只是把 m_Core.m_Input.m_TargetX/Y 原样转发)，
	// 所以直接取这个向量的方向即可，不需要减掉对方的位置。
	if(g_Config.m_ClActionMirrorAim && State.m_HasExtended)
	{
		const vec2 TargetMouse = vec2(State.m_TargetX, State.m_TargetY);
		const float DirLen = length(TargetMouse);
		if(DirLen > 1.0f)
		{
			const vec2 Dir = TargetMouse / DirLen;
			// 我们自己的 m_TargetX/Y 同样是相对自身角色的偏移量
			// (服务器按 normalize(m_TargetX, m_TargetY) 求方向)，
			// 距离只影响灵敏度不影响角度，取一个固定值即可。
			const float MirrorMouseDistance = 400.0f;
			Input.m_TargetX = (int)(Dir.x * MirrorMouseDistance);
			Input.m_TargetY = (int)(Dir.y * MirrorMouseDistance);
		}
	}

	m_MirrorOk = true;
	m_MirrorFail = 0;
	m_MirrorOutDir = Input.m_Direction;
	m_MirrorOutJump = Input.m_Jump;
	m_MirrorOutHook = Input.m_Hook;
	m_MirrorOutFire = Input.m_Fire;
	m_MirrorSrcJumped = State.m_Jumped;
	m_MirrorSrcHookState = State.m_HookState;
	m_MirrorSrcAttackTick = State.m_AttackTick;

	*pInput = Input;
	return true;
}

// ---------------------------------------------------------------------------
// 危险区域避让
//
// 地图的游戏层里存在几类"踩上去就完蛋"的 tile，视觉上往往就是一片水：
//   TILE_DEATH   (2)   死亡
//   TILE_DFREEZE (12)  深冻结：永久冻住，被钩出来也解不开，只能踩深解冻
//   TILE_LFREEZE (144) 实时冻结：离开区域立刻解冻
//   TILE_FREEZE  (9)   浅冻结：冻 3 秒
// 具体把哪几类算作"危险"由 avoid_danger_* 配置决定。
//
// 判定方式不是看"脚下这一格"，而是把接下来 N tick 的移动物理重放一遍，
// 看轨迹终点会不会落进危险 tile —— 这样跳跃越过水坑不会被误判。
// ---------------------------------------------------------------------------

bool CControls::IsDangerousTile(int TileIndex) const
{
	if(g_Config.m_ClAvoidDangerDeath && TileIndex == TILE_DEATH)
		return true;
	if(g_Config.m_ClAvoidDangerDeepFreeze && TileIndex == TILE_DFREEZE)
		return true;
	if(g_Config.m_ClAvoidDangerLiveFreeze && TileIndex == TILE_LFREEZE)
		return true;
	if(g_Config.m_ClAvoidDangerFreeze && TileIndex == TILE_FREEZE)
		return true;
	return false;
}

bool CControls::IsDangerAt(vec2 Pos) const
{
	const CCollision *pCollision = Collision();
	if(!pCollision || pCollision->GetWidth() <= 0 || pCollision->GetHeight() <= 0)
		return false;

	const int Nx = std::clamp((int)Pos.x / 32, 0, pCollision->GetWidth() - 1);
	const int Ny = std::clamp((int)Pos.y / 32, 0, pCollision->GetHeight() - 1);
	const int Index = Ny * pCollision->GetWidth() + Nx;

	return IsDangerousTile(pCollision->GetTileIndex(Index)) ||
	       IsDangerousTile(pCollision->GetFrontTileIndex(Index));
}

bool CControls::IsBodyInDanger(vec2 Pos, float Margin) const
{
	const CCollision *pCollision = Collision();
	if(!pCollision || pCollision->GetWidth() <= 0 || pCollision->GetHeight() <= 0)
		return false;

	// 身体是 28x28 的正方形，加上余量后按格子范围整体扫描（最多 3x3 格）。
	const float Half = CCharacterCore::PhysicalSize() * 0.5f + Margin;
	const int x0 = (int)std::floor((Pos.x - Half) / 32.0f);
	const int x1 = (int)std::floor((Pos.x + Half) / 32.0f);
	const int y0 = (int)std::floor((Pos.y - Half) / 32.0f);
	const int y1 = (int)std::floor((Pos.y + Half) / 32.0f);

	for(int y = y0; y <= y1; y++)
	{
		for(int x = x0; x <= x1; x++)
		{
			const int Nx = std::clamp(x, 0, pCollision->GetWidth() - 1);
			const int Ny = std::clamp(y, 0, pCollision->GetHeight() - 1);
			const int Index = Ny * pCollision->GetWidth() + Nx;
			if(IsDangerousTile(pCollision->GetTileIndex(Index)) ||
				IsDangerousTile(pCollision->GetFrontTileIndex(Index)))
				return true;
		}
	}
	return false;
}

bool CControls::SegmentHitsDanger(vec2 From, vec2 To, float Margin) const
{
	const vec2 Delta = To - From;
	// 每个 tick 最多走 12 单位，保证 32 单位宽的格子和 28 单位宽的身体不会互相跳过
	const int Steps = std::max(1, (int)(length(Delta) / 12.0f));
	for(int s = 1; s <= Steps; s++)
	{
		if(IsBodyInDanger(From + Delta * ((float)s / (float)Steps), Margin))
			return true;
	}
	return false;
}

bool CControls::HasDangerNearby(vec2 Pos, int RadiusTiles) const
{
	for(int dy = -RadiusTiles; dy <= RadiusTiles; dy++)
		for(int dx = -RadiusTiles; dx <= RadiusTiles; dx++)
			if(IsDangerAt(Pos + vec2(dx * 32.0f, dy * 32.0f)))
				return true;
	return false;
}

float CControls::DangerClearance(vec2 Pos, int RadiusTiles) const
{
	const CCollision *pCollision = Collision();
	if(!pCollision || pCollision->GetWidth() <= 0 || pCollision->GetHeight() <= 0)
		return 0.0f;

	const float Half = CCharacterCore::PhysicalSize() * 0.5f;
	const int Cx = (int)std::floor(Pos.x / 32.0f);
	const int Cy = (int)std::floor(Pos.y / 32.0f);
	float Best = 1.0e9f;
	for(int dy = -RadiusTiles; dy <= RadiusTiles; dy++)
	{
		for(int dx = -RadiusTiles; dx <= RadiusTiles; dx++)
		{
			const int Nx = std::clamp(Cx + dx, 0, pCollision->GetWidth() - 1);
			const int Ny = std::clamp(Cy + dy, 0, pCollision->GetHeight() - 1);
			const int Index = Ny * pCollision->GetWidth() + Nx;
			if(!IsDangerousTile(pCollision->GetTileIndex(Index)) &&
				!IsDangerousTile(pCollision->GetFrontTileIndex(Index)))
				continue;

			// 身体 AABB 与这一格 AABB 之间的最短距离
			const vec2 TileMin((float)(Nx * 32), (float)(Ny * 32));
			const vec2 TileMax = TileMin + vec2(32.0f, 32.0f);
			const float Dx = std::max(0.0f, std::max(TileMin.x - (Pos.x + Half), (Pos.x - Half) - TileMax.x));
			const float Dy = std::max(0.0f, std::max(TileMin.y - (Pos.y + Half), (Pos.y - Half) - TileMax.y));
			Best = std::min(Best, std::sqrt(Dx * Dx + Dy * Dy));
		}
	}
	return Best;
}

CControls::CAvoidEval CControls::EvaluateCandidate(const CCharacterCore &Base, const CNetObj_PlayerInput &Input, int Dir, bool Hook, int MaxTicks) const
{
	CAvoidEval Result;
	Result.m_Survive = MaxTicks;
	Result.m_Clearance = 1.0e9f;

	CCharacterCore Sim = Base;
	// 只保留地形物理：把世界和队伍指针清空，钩人、推挤、switch 判定全部失效。
	// 这样这份副本可以随便 Tick，既不会动到真实世界，也不会触发任何回调。
	Sim.SetCoreWorld(nullptr, Collision(), nullptr);

	Sim.m_Input = Input;
	Sim.m_Input.m_Direction = Dir;
	Sim.m_Input.m_Hook = Hook ? 1 : 0;

	vec2 Prev = Sim.m_Pos;
	for(int i = 0; i < MaxTicks; i++)
	{
		Sim.Tick(true, false);

		// 关键：CCharacterCore::Tick() 只算速度，真正的位移在 Move() 里。
		// 客户端预测的顺序是 CCharacter::Tick() → CCharacter::TickDeferred() 里的
		// m_Core.Move()。少了这一句，推演出来的位置永远停在原地，
		// 整条"轨迹"退化成一个点：永远判定为安全、余量永远等于当前位置的值 ——
		// 避让等于完全不存在，而且还会让"保持余量"类逻辑永远卡在介入状态。
		Sim.Move();

		// 这里只判定"真的碰到"，余量交给 m_Clearance，避免已经贴边时
		// 所有候选都同分、分不出"往里走"和"往外走"。
		if(SegmentHitsDanger(Prev, Sim.m_Pos, 0.0f))
		{
			Result.m_Survive = i;
			return Result;
		}
		// 余量必须整条轨迹都守住，不能只看终点：贴着水边擦过去、最后落得远远的，
		// 终点余量会很好看，但中途其实已经蹭到了。
		Result.m_Clearance = std::min(Result.m_Clearance, DangerClearance(Sim.m_Pos, 2));
		Prev = Sim.m_Pos;
	}
	return Result;
}

bool CControls::IsBetter(const CAvoidEval &A, const CAvoidEval &B)
{
	// 多活 2 tick 以上才算更安全。1 tick 的差别是推演噪声，
	// 认了它就会每帧在两边翻 —— 那就是"一秒好几个 A/D"。
	if(A.m_Survive >= B.m_Survive + 2)
		return true;
	if(A.m_Survive + 2 <= B.m_Survive)
		return false;
	// 存活相当 → 比余量，多 1 单位才算更好
	return A.m_Clearance > B.m_Clearance + 1.0f;
}

void CControls::ApplyDangerAvoidance(CNetObj_PlayerInput *pInput)
{
	// 和「动作镜像」互斥：镜像要求完全照做，避让再去改方向、压钩子键，
	// 只会让镜像看起来"动一下就卡住"。站头那边已经有同样的互斥。
	if(g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror)
		return;

	// 上一帧压制过钩子键的话先还原。m_Hook 只在 +hook / -hook 事件时被写入，
	// 如果直接清 0 不管，玩家的钩子键会被永久吞掉（松手重按才能恢复）。
	if(m_HookSuppressed)
	{
		pInput->m_Hook = m_HookBackup;
		m_HookSuppressed = false;
	}

	// 调试信息（avoid_danger_debug）
	m_AvoidDbgReason = 0;
	m_AvoidDbgMustAvoid = false;
	m_AvoidDbgFeasible = false;
	m_AvoidDbgMaxClearance = 0.0f;
	m_AvoidDbgSurvive = 0;
	m_AvoidDbgClearance = 0.0f;
	m_AvoidDbgOutDir = 0;
	m_AvoidDbgMargin = g_Config.m_ClAvoidDangerMargin;
	m_AvoidDbgMaxTicks = 0;

	if(!g_Config.m_ClAvoidDanger)
	{
		m_AvoidDbgReason = 1;
		m_HookReleaseTicks = 0;
		return;
	}

	// 和「动作镜像」互斥：镜像的语义是"完全照做"，如果避让再去改方向，
	// 镜像就会失真。两者同时开启时让镜像优先，避让直接让位。
	// 注意要连总开关一起判断：总开关关掉时镜像实际不生效，此时避让不该让位。
	if(g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror)
	{
		m_AvoidDbgReason = 2;
		return;
	}

	// 只在活着、有本地角色时生效
	if(!GameClient()->m_Snap.m_pLocalCharacter)
	{
		m_AvoidDbgReason = 3;
		return;
	}

	const CCharacterCore &Core = GameClient()->m_PredictedChar;
	if(length(Core.m_Pos) < 1.0f)
	{
		m_AvoidDbgReason = 3;
		return;
	}

	// 已经被冻住就没救了
	if(Core.m_DeepFrozen || Core.m_LiveFrozen)
	{
		m_AvoidDbgReason = 4;
		return;
	}

	const bool Strong = g_Config.m_ClAvoidDangerStrong != 0;

	// 普通模式在钩住状态下直接放弃：那时方向键压不过钩子拉力，改了也白改。
	// 强力模式则必须继续工作 —— 拉墙把人拽进水里的正是钩子拉力。
	if(!Strong && Core.m_HookState != HOOK_IDLE)
	{
		m_AvoidDbgReason = 5;
		return;
	}

	// 强力模式松钩之后的压制期：连续几帧不发钩子键。
	// 否则玩家一直按着鼠标，下一帧就会立刻重新钩回去，松钩等于没做。
	if(Strong && m_HookReleaseTicks > 0)
	{
		m_HookBackup = pInput->m_Hook;
		m_HookSuppressed = true;
		pInput->m_Hook = 0;
		m_HookReleaseTicks--;
	}

	const int Ticks = std::clamp(g_Config.m_ClAvoidDangerLookahead, 1, 40);
	// 前瞻 = min(配置值, 刹车距离 + 余量)，按当前速度动态收放。
	//
	// 用一个固定的大前瞻（比如 30 tick ≈ 300 单位 ≈ 9 格）会有个致命问题：
	// 站在平台上正常走路时，推演永远能算出"再走几步就会掉下去"，
	// 于是辅助不停地干预，走路一顿一顿。
	//
	// 改成按速度算：静止/走路时看得近，高速下落时自动看远。
	// 走路速度 10/tick → 刹车约 7 tick + 6 余量 = 13 tick，够刹住；
	// 下落速度 50/tick → 直接吃满配置值，远处的水也能提前发现。
	const float Spd = length(Core.m_Vel);
	const int BrakeTicks = (int)(Spd / 1.5f); // 空中加速度 1.5/tick
	const int MaxTicks = std::clamp(std::min(Ticks, BrakeTicks + 6), 4, 30);
	m_AvoidDbgMaxTicks = MaxTicks;
	// 邻域预检半径按可能的最大速度推算（钩子拖动最高 15 单位/tick），
	// 否则远处的危险格会被这道门直接挡掉。
	const int RadiusTiles = std::clamp(2 + (MaxTicks * 16) / 32, 2, 32);
	if(!HasDangerNearby(Core.m_Pos, RadiusTiles))
	{
		m_AvoidDbgReason = 6;
		m_HookReleaseTicks = 0;
		return;
	}

	const int CurDir = pInput->m_Direction;

	// 冷却期：刚刚已经用反方向顶过一小阵，现在把方向键还给玩家。
	// 不这样的话，在窄平台上推演几乎必然算出"再走会掉下去"，辅助会一直顶着，
	// 走路就变成一顿一顿的。
	if(CurDir != 0 && m_AvoidCooldownTicks > 0)
	{
		m_AvoidCooldownTicks--;
		m_AvoidDbgReason = 9;
		m_HookReleaseTicks = 0;
		return;
	}

	// ---- 两种模式共用同一套推演 ----
	// 用真实 CCharacterCore 复现钩子拉力 / 跳跃 / 碰撞，并按"整条轨迹的最小余量"
	// 评分。以前普通模式走的是另一套二值判断（SimulateHitsDanger），一旦进入余量
	// 范围所有候选都判成危险，最后只会刹停、不会主动避让，看起来就是"没作用"。
	// 现在两种模式的差别只剩两点：普通模式不管钩住状态、也不会主动松钩。

	// 比较基准永远是"玩家自己的输入"，绝不能是"我们上一帧输出的方向"。
	//
	// 用我们自己的输出当基准会造成死循环：按住 -1 → 用 -1 推演 60 tick 当然一路
	// 往左走、判定为安全 → 松手 → 基准变回玩家的 0 → 推演会入水 → 再按 -1 …
	// 两帧一个循环，就是"一秒不停 A/D"。
	//
	// 换成玩家输入当基准后，输出只由"当前状态 + 玩家输入"决定，
	// 不通过我们自己的输出去反馈，因此不会自激振荡：
	// 玩家不改方向、状态也不变，输出就完全一致。
	const int AppliedDir = CurDir;

	const CNetObj_PlayerInput SimInput = *pInput;
	// 钩子键当前是否按着；钩子是否已经存在（飞行中或已抓住）。
	// 飞行中也要算进来：否则推演里把钩子去掉，现实里它马上抓住墙把人拽走。
	const bool HookHeld = pInput->m_Hook != 0;
	const bool HookActive = Core.m_HookState >= HOOK_FLYING;
	const bool AllowRelease = Strong && HookActive && HookHeld && g_Config.m_ClAvoidDangerReleaseHook;

	// 先把所有候选算出来（玩家自己的方向 + 3 个方向 × 保持/松开钩子）。
	// 比较规则见 IsBetter()：存活差 2 tick 以上、或存活相当时余量差 1 单位以上，
	// 才算"明显更优"，否则保持不动 —— 这是压掉每秒来回切 A/D 的关键。
	// 松钩之所以有用：钩住时水平拉力是 3.0/tick（同向 0.95、反向 0.75 倍），
	// 而空中加速度只有 1.5/tick，方向键物理上压不过钩子，只能靠断钩。
	const CAvoidEval Applied = EvaluateCandidate(Core, SimInput, AppliedDir, HookHeld, MaxTicks);

	static const int s_aDirs[3] = {-1, 0, 1};
	const int NumHookOptions = AllowRelease ? 2 : 1;
	struct CCand
	{
		int m_Dir;
		bool m_Hook;
		CAvoidEval m_Eval;
	};
	CCand aCands[8];
	int NumCands = 0;
	aCands[NumCands++] = {AppliedDir, HookHeld, Applied};
	for(int DirIdx = 0; DirIdx < 3; DirIdx++)
	{
		for(int HookIdx = 0; HookIdx < NumHookOptions; HookIdx++)
		{
			const int Dir = s_aDirs[DirIdx];
			const bool Hook = HookIdx == 0 ? HookHeld : false;
			if(Dir == AppliedDir && Hook == HookHeld)
				continue; // 就是玩家当前的方案，已经算过了
			aCands[NumCands++] = {Dir, Hook, EvaluateCandidate(Core, SimInput, Dir, Hook, MaxTicks)};
		}
	}

	// ---- 决定要不要介入 ----
	// 条件 1：按玩家当前方向会真的碰到危险格 → 必须介入（保命）
	// 条件 2：暂时安全，但离危险格太近，**并且有空间可以躲开** → 提前拉开距离
	//
	// 条件 2 里那句"有空间"是关键。判据是：所有方向里能拿到的最大余量 >= Margin。
	// 一格宽时身体 28、格子 32，到两侧墙的最大距离只有 2 单位，怎么推都达不到
	// Margin —— 说明根本躲不开，此时介入只会每帧乱按方向键（一秒不停 A/D）。
	// 两格宽时最大能到 18 单位，够得着，所以会正常提前干预。
	float MaxClearance = 0.0f;
	for(int i = 0; i < NumCands; i++)
	{
		if(aCands[i].m_Eval.m_Survive >= MaxTicks)
			MaxClearance = std::max(MaxClearance, aCands[i].m_Eval.m_Clearance);
	}

	const float Margin = (float)g_Config.m_ClAvoidDangerMargin;
	const bool MustAvoid = Applied.m_Survive < MaxTicks;
	const bool TooClose = Applied.m_Clearance < Margin;
	const bool Feasible = MaxClearance >= Margin;

	// 调试信息
	m_AvoidDbgSurvive = Applied.m_Survive;
	m_AvoidDbgClearance = Applied.m_Clearance;
	m_AvoidDbgMaxClearance = MaxClearance;
	m_AvoidDbgMustAvoid = MustAvoid;
	m_AvoidDbgFeasible = Feasible;
	m_AvoidDbgMargin = g_Config.m_ClAvoidDangerMargin;

	if(!MustAvoid && !(TooClose && Feasible))
	{
		m_AvoidDbgReason = 7;
		m_HookReleaseTicks = 0;
		return;
	}
	m_AvoidDbgReason = 8;

	// ---- 选最优 ----
	int BestDir = AppliedDir;
	bool BestHook = HookHeld;
	CAvoidEval Best = aCands[0].m_Eval;
	for(int i = 1; i < NumCands; i++)
	{
		CAvoidEval Eval = aCands[i].m_Eval;
		// 同分时优先保持钩子，其次优先不改方向。
		// 用极小的加分破平手，远小于 1 单位的余量门槛，不会影响实质判断。
		if(aCands[i].m_Hook == HookHeld)
			Eval.m_Clearance += 0.05f;
		if(aCands[i].m_Dir == AppliedDir)
			Eval.m_Clearance += 0.02f;
		if(IsBetter(Eval, Best))
		{
			Best = Eval;
			BestDir = aCands[i].m_Dir;
			BestHook = aCands[i].m_Hook;
		}
	}

	// 所有方向都在第一个 tick 内就撞上 —— 已经贴得没救了。
	// 这时候往哪边推都没用，乱推只会让方向键抖个不停，
	// 所以直接保持玩家自己的输入（等于不干预），只考虑断钩。
	if(Best.m_Survive < 1)
	{
		BestDir = CurDir;
		if(AllowRelease)
			BestHook = false;
	}

	// 反方向最多只顶 6 tick（约 120ms），然后强制换回玩家自己的方向，
	// 并进入 18 tick（约 360ms）的冷却期。
	//
	// 这就是"反方向按太久了就正方向按"：保证玩家在任何情况下都能往前走。
	// 冷却期比顶的时间长得多（1:3），是为了让干预尽量稀，走路不至于一顿一顿。
	if(CurDir != 0 && BestDir != CurDir)
	{
		m_AvoidInsistTicks++;
		if(m_AvoidInsistTicks > 6)
		{
			m_AvoidInsistTicks = 0;
			m_AvoidCooldownTicks = 18;
			BestDir = CurDir;
		}
	}
	else
	{
		m_AvoidInsistTicks = 0;
	}

	m_AvoidDbgOutDir = BestDir;
	pInput->m_Direction = BestDir;
	if(HookActive && HookHeld && !BestHook)
	{
		m_HookBackup = pInput->m_Hook;
		m_HookSuppressed = true;
		pInput->m_Hook = 0;
		m_HookReleaseTicks = 5; // 约 100ms，给反方向的推力留出时间
	}
}

int CControls::FindHeadStackTarget() const
{
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0)
		return -1;

	const CCharacterCore &Core = GameClient()->m_PredictedChar;
	// 强力模式要能追，所以水平判定范围也放大（和 ApplyHeadStack 里的阈值保持一致）
	const float MaxDx = g_Config.m_ClAutoHeadStackStrong ? 120.0f : 30.0f;

	// 是不是正好在我们脚下这一带
	auto InHeadRange = [&](int Id) {
		const auto &Char = GameClient()->m_Snap.m_aCharacters[Id];
		if(!Char.m_Active)
			return false;
		const vec2 TheirPos = vec2(Char.m_Cur.m_X, Char.m_Cur.m_Y);
		const float Dy = Core.m_Pos.y - TheirPos.y;
		if(Dy > -10.0f || Dy < -54.0f)
			return false;
		return std::abs(Core.m_Pos.x - TheirPos.x) <= MaxDx;
	};

	// 优先用「玩家同步」里选中的玩家 —— 但只有他真的在脚下时才优先，
	// 否则回退到自动寻找，不然选过一次人就再也站不了别人的头了。
	if(g_Config.m_ClPlayerSyncName[0] != '\0')
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CGameClient::CClientData &ClientData = GameClient()->m_aClients[i];
			if(!ClientData.m_Active || i == LocalId)
				continue;
			if(str_comp_nocase(ClientData.m_aName, g_Config.m_ClPlayerSyncName) != 0)
				continue;
			if(InHeadRange(i))
				return i;
			break;
		}
	}

	// 没选、或者选中的人不在脚下，就自动找正下方最近的那个
	int Best = -1;
	float BestDx = 1.0e9f;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == LocalId || !InHeadRange(i))
			continue;
		const float Dx = std::abs(Core.m_Pos.x - GameClient()->m_Snap.m_aCharacters[i].m_Cur.m_X);
		if(Dx >= BestDx)
			continue;
		BestDx = Dx;
		Best = i;
	}
	return Best;
}

// 把连续的纠偏量转成 -1/0/1 的方向键。
//
// 难点：方向键只有"按/不按"，没有力度。阈值必须大于一帧的加速度（空中 1.5/tick），
// 否则刚按一 tick 误差就反过来了 —— 表现为原地抽搐。
//
// 之前试过用"方向保持 2 tick"的迟滞来压抖动，结果更糟：
// 按住 2 tick 相当于加速 3 单位/tick，远超需要修正的量，直接过冲，
// 于是变成"按住 → 冲过头 → 反向按住 → 再冲过头"的左右大幅摆动。
//
// 正确做法是【预测】而不是记忆：先算出按这一 tick 之后误差会变成多少，
// 只有误差确实变小才按。这样天然不会过冲，也不需要任何保持时间。
int CControls::ApplyHeadStackDir(float Control, float Threshold, float Accel, float OvershootTolerance)
{
	int Dir = 0;
	if(Control > Threshold)
		Dir = 1;
	else if(Control < -Threshold)
		Dir = -1;

	if(Dir != 0)
	{
		const float After = Control - Dir * Accel;
		// 按了之后误差反而更大（过冲），那就不按。
		// OvershootTolerance > 1 表示允许一定程度的轻微过冲：
		// 地面有摩擦会把过冲吸收掉，不需要像空中那样严格，否则会"跟得不紧"。
		if(std::abs(After) >= std::abs(Control) * OvershootTolerance)
			Dir = 0;
	}
	return Dir;
}

// 把正上方的人顶到自己头上。
//
// 原理：DDNet 里玩家之间会互相推挤，站在对方正下方跳起来就能把他顶高，
// 自己落回地面后对方正好站在头上。所以这里做两件事：
//   1. 水平对齐到对方正下方（和站头用同一套预测式控制）
//   2. 对齐之后给一个跳跃脉冲
//
// 和「自动站头」互斥：站头是站到别人头上，顶人是让别人站到自己头上，同时开会互相打架。
void CControls::ApplyAutoBump(CNetObj_PlayerInput *pInput)
{
	if(!g_Config.m_ClAutoBump)
		return;
	if(g_Config.m_ClAutoHeadStack)
		return;
	if(g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror)
		return;

	// 玩家自己按了方向键就放手，把控制权交回去
	if(pInput->m_Direction != 0)
		return;

	if(!GameClient()->m_Snap.m_pLocalCharacter)
		return;

	const CCharacterCore &Core = GameClient()->m_PredictedChar;
	if(length(Core.m_Pos) < 1.0f)
		return;
	if(Core.m_DeepFrozen || Core.m_LiveFrozen)
		return;

	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0)
		return;

	// 找正上方最近的那个（y 越小 = 越高）
	int TargetId = -1;
	float BestDist = 1.0e9f;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == LocalId)
			continue;
		const auto &Char = GameClient()->m_Snap.m_aCharacters[i];
		if(!Char.m_Active)
			continue;
		const float Dx = Char.m_Cur.m_X - Core.m_Pos.x;
		const float Dy = Char.m_Cur.m_Y - Core.m_Pos.y;
		// 对方必须在头顶上方这一带：太高顶不到，太低说明是自己在上面
		if(Dy > -8.0f || Dy < -60.0f)
			continue;
		// 放宽到 110：对方站在头上往旁边走时，能跟得更远一些
		if(std::abs(Dx) > 110.0f)
			continue;
		const float Dist = length(vec2(Dx, Dy));
		if(Dist < BestDist)
		{
			BestDist = Dist;
			TargetId = i;
		}
	}
	if(TargetId < 0)
		return;

	const auto &Char = GameClient()->m_Snap.m_aCharacters[TargetId];
	const vec2 TheirPos = vec2(Char.m_Cur.m_X, Char.m_Cur.m_Y);
	const vec2 TheirVel = vec2(Char.m_Cur.m_VelX, Char.m_Cur.m_VelY) / 256.0f;

	// 水平跟随
	// 对方站在头上往左右走时，这里要跟得紧一点，否则他一走就掉下去。
	// 增益比站头高（0.85 对 0.55），因为这里是"追人"而不是"微调平衡"。
	// 加速度用 2.0：GroundControlAccel = 100/50 = 2，比空中的 1.5 大。
	const float Offset = Core.m_Pos.x - TheirPos.x;
	const float RelVel = Core.m_Vel.x - TheirVel.x;
	const float U = -Offset * 1.00f - RelVel * 0.55f;
	// 参数说明：Accel 用 1.5 而不是 2.0 —— 预测判断里 Accel 越大越容易判成"会过冲"，
	// 结果反而更保守、跟得更松。OvershootTolerance 1.5 表示允许轻微过冲，
	// 地面摩擦会把它吸收掉，换来的是跟得紧。
	pInput->m_Direction = ApplyHeadStackDir(U, 0.8f, 1.5f, 1.5f);

	// 对齐得差不多就跳。用脉冲而不是一直按住：
	// 跳跃是边沿触发，按住不放只跳一次，必须松开再按才能连续顶。
	const int CurTick = Client()->GameTick(g_Config.m_ClDummy);
	const float Dy = TheirPos.y - Core.m_Pos.y;

	// 已经站好了就别再跳。
	// 之前没有这个判断：只要对方在头顶这一带，每帧都会刷新跳跃脉冲，
	// 结果跳跃键被永久按住，玩家自己按跳也跳不起来（被每帧覆盖成 0）。
	const bool Stacked = Dy < -28.0f && Dy > -52.0f && std::abs(Offset) < 10.0f;

	// 对方腾空时不要跳，只保持水平对齐，等他落下来。
	// 典型场景：锤击把人打飞 → 走到他下面想接住 → 之前这里会一直跳，
	// 结果人一直蹦，根本站不稳，看起来就像"跳跃键卡住了"。
	const CCollision *pCollision = Collision();
	const bool TheyInAir = pCollision && pCollision->GetWidth() > 0 &&
			       !pCollision->IsOnGround(TheirPos, CCharacterCore::PhysicalSize());

	if(!TheyInAir && !Stacked && std::abs(Offset) < 8.0f && Core.m_Vel.y > -1.0f && CurTick >= m_BumpJumpAt)
	{
		m_BumpJumpUntil = CurTick + 2;
		m_BumpJumpAt = CurTick + 10; // 冷却 200ms，避免连续按住
	}

	// 只在需要时置 1，不主动置 0 —— 否则会把玩家自己按的跳跃键吃掉
	if(CurTick <= m_BumpJumpUntil)
		pInput->m_Jump = 1;
}

void CControls::ApplyHeadStack(CNetObj_PlayerInput *pInput)
{
	if(!g_Config.m_ClAutoHeadStack)
		return;

	// 和「动作镜像」互斥：镜像要求完全照做，这里再去改方向就没意义了
	if(g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror)
		return;

	// 玩家自己按了左右键 → 立刻放手，让他下来。
	// 站在别人头上想下来，直接按 A/D 就应该能走掉，不能被自动平衡拉住。
	if(pInput->m_Direction != 0)
		return;

	if(!GameClient()->m_Snap.m_pLocalCharacter)
		return;

	const CCharacterCore &Core = GameClient()->m_PredictedChar;
	if(length(Core.m_Pos) < 1.0f)
		return;
	if(Core.m_DeepFrozen || Core.m_LiveFrozen)
		return;

	const int TargetId = FindHeadStackTarget();
	if(TargetId < 0)
		return;

	const auto &Char = GameClient()->m_Snap.m_aCharacters[TargetId];
	if(!Char.m_Active)
		return;

	const vec2 TheirPos = vec2(Char.m_Cur.m_X, Char.m_Cur.m_Y);
	const vec2 TheirVel = vec2(Char.m_Cur.m_VelX, Char.m_Cur.m_VelY) / 256.0f;

	// 必须真的在他头顶这一带才介入，否则就是普通移动，不该抢玩家的方向键
	const float Dy = Core.m_Pos.y - TheirPos.y;
	if(Dy > -10.0f || Dy < -54.0f)
		return;

	const float Offset = Core.m_Pos.x - TheirPos.x;
	const bool Strong = g_Config.m_ClAutoHeadStackStrong != 0;
	// 强力模式追得更远：普通模式偏移超过 30 就松手，强力模式允许到 64，
	// 否则对方一走就把人甩掉了。
	if(std::abs(Offset) > (Strong ? 120.0f : 30.0f))
		return;

	const float RelVel = Core.m_Vel.x - TheirVel.x;

	if(Strong)
	{
		// 说明：这里原来有个"自动钩住对方"的辅助，已按需求移除。
		// 纯方向键追不上移动中的人是物理决定的（空中上限 5，地面 11），
		// 现在的策略是：对方移动时用前馈跟随，能跟多少算多少，不主动出钩。

		// 前馈 + 提前量：目标速度直接取对方速度，再按"预测偏移"修正。
		// 提前量取 5 tick 是为了补偿加速慢 —— 空中加速度只有 1.5/tick，
		// 从 0 加到 5/tick 要 3.3 tick，不提前踩就永远差一截。
		//
		// 注意物理上限：空中最高只有 5 单位/tick（AirControlSpeed），
		// 而对方在地上能跑到 10 单位/tick，所以对方全速直线走是跟不上的，
		// 这里能做的是把差距压到最小。
		const CTuningParams *pTuning = GameClient()->GetTuning(0);
		const float AirMax = pTuning ? pTuning->m_AirControlSpeed : 5.0f;
		const float PredictedOffset = Offset + RelVel * 3.0f;
		float DesiredVelX = TheirVel.x - PredictedOffset * 0.45f;
		// 关键：上限不能只用 AirMax。
		// 空中"加速"的上限是 AirMax（默认 5），但已经在高速移动时并不该被刹到 5 ——
		// 对方在地上能跑 10，我们若是从别处带着 10 的速度过来的，应该保持住跟上去，
		// 而不是被 clamp 成 5 之后疯狂反向修正（表现就是"一追就掉"）。
		const float SpeedLimit = std::max(AirMax, std::abs(TheirVel.x) + 0.5f);
		DesiredVelX = std::clamp(DesiredVelX, -SpeedLimit, SpeedLimit);

		const float VelErr = DesiredVelX - Core.m_Vel.x;
		// 阈值必须大于一帧的加速度（1.5/tick），否则速度一变就跨过阈值、方向每帧翻。
		pInput->m_Direction = ApplyHeadStackDir(VelErr, 0.9f);
		return;
	}

	// 普通模式：只做平衡，不做追踪。
	// PD 控制把相对位置和相对速度合成一个控制量，平衡点满足
	// RelVel = -0.8 * Offset —— 偏移越大回正越快，接近中心时自动减速，
	// 所以不会像开关那样在中心来回抽搐。
	// 增益是按物理量级定的：空中加速度 1.5/tick、最高 5/tick，
	// 而站在头顶时对方的推力最大能到 ~2.7/tick，偏移超过 8 单位就压不住了，
	// 所以必须在小偏移时就提前把速度拉回来。
	// 增益调高、死区调小：原来 0.40 的增益意味着偏移要 2.5 单位才开始纠，
	// 空中加速度只有 1.5/tick，等纠的时候人已经被带偏了 —— 表现就是"老是掉"。
	// 现在偏移 1 单位出头就介入。
	// 对方在走的时候要跟得紧，站着不动时要稳 —— 两套参数。
	// 只做平衡（低增益）在对方被锤飞/主动跑动时反应不过来，人就掉了；
	// 但一直用高增益，对方静止时又会在中心小幅来回摆。
	//
	// 注意物理上限：空中最高只有 air_control_speed = 5 单位/tick，
	// 对方在地面能跑 11。所以对方全速跑动时还是会掉队，这是追不上的，
	// 这里能做到的只是"他刚开始动的那一段"跟得足够紧。
	const float TheirSpeed = std::abs(TheirVel.x);
	const bool TheyMoving = TheirSpeed > 2.0f;
	const float Kp = TheyMoving ? 1.20f : 0.55f;
	const float Kd = TheyMoving ? 0.35f : 0.70f;
	const float Threshold = TheyMoving ? 0.45f : 0.9f;
	const float Tolerance = TheyMoving ? 1.60f : 1.0f;

	const float U = -Offset * Kp - RelVel * Kd;
	pInput->m_Direction = ApplyHeadStackDir(U, Threshold, 1.5f, Tolerance);
	// 死区内保留玩家自己的输入
}

int CControls::SnapInput(int *pData)
{
	// update player state
	if(g_MusicPlayerActive)
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_IN_MENU;
	else if(GameClient()->m_Chat.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_CHATTING;
	else if(GameClient()->m_Menus.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_IN_MENU;
	else
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags = PLAYERFLAG_PLAYING;

	if(GameClient()->m_Scoreboard.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_SCOREBOARD;

	if(Client()->ServerCapAnyPlayerFlag() && GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy])
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_AIM;

	if(Client()->ServerCapAnyPlayerFlag() && GameClient()->m_Camera.CamType() == CCamera::CAMTYPE_SPEC)
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_SPEC_CAM;

	switch(m_aMouseInputType[g_Config.m_ClDummy])
	{
	case CControls::EMouseInputType::AUTOMATED:
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE;
		break;
	case CControls::EMouseInputType::ABSOLUTE:
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE | PLAYERFLAG_INPUT_MANUAL;
		break;
	case CControls::EMouseInputType::RELATIVE:
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_MANUAL;
		break;
	}

	bool Send = m_aLastData[g_Config.m_ClDummy].m_PlayerFlags != m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;

	m_aLastData[g_Config.m_ClDummy].m_PlayerFlags = m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;

	// we freeze the input if chat or menu is activated
	if(!(m_aInputData[g_Config.m_ClDummy].m_PlayerFlags & PLAYERFLAG_PLAYING))
	{
		if(!GameClient()->m_GameInfo.m_BugDDRaceInput)
			ResetInput(g_Config.m_ClDummy);

		// 音乐播放器展开时直接清掉开火，避免点按钮误触发开枪
		if(g_MusicPlayerActive)
		{
			m_aInputData[g_Config.m_ClDummy].m_Fire = 0;
			m_aLastData[g_Config.m_ClDummy].m_Fire = 0;
		}

		mem_copy(pData, &m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));

		// set the target anyway though so that we can keep seeing our surroundings,
		// even if chat or menu are activated
		m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)m_aMousePos[g_Config.m_ClDummy].x;
		m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)m_aMousePos[g_Config.m_ClDummy].y;

		// send once a second just to be sure
		Send = Send || time_get() > m_LastSendTime + time_freq();
	}
	else
	{
		m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)m_aMousePos[g_Config.m_ClDummy].x;
		m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)m_aMousePos[g_Config.m_ClDummy].y;

		if(g_Config.m_ClSubTickAiming && m_aMousePosOnAction[g_Config.m_ClDummy] != vec2(0.0f, 0.0f))
		{
			m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)m_aMousePosOnAction[g_Config.m_ClDummy].x;
			m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)m_aMousePosOnAction[g_Config.m_ClDummy].y;
			m_aMousePosOnAction[g_Config.m_ClDummy] = vec2(0.0f, 0.0f);
		}

		if(!m_aInputData[g_Config.m_ClDummy].m_TargetX && !m_aInputData[g_Config.m_ClDummy].m_TargetY)
		{
			m_aInputData[g_Config.m_ClDummy].m_TargetX = 1;
			m_aMousePos[g_Config.m_ClDummy].x = 1;
		}

		// set direction
		m_aInputData[g_Config.m_ClDummy].m_Direction = 0;
		if(m_aInputDirectionLeft[g_Config.m_ClDummy] && !m_aInputDirectionRight[g_Config.m_ClDummy])
			m_aInputData[g_Config.m_ClDummy].m_Direction = -1;
		if(!m_aInputDirectionLeft[g_Config.m_ClDummy] && m_aInputDirectionRight[g_Config.m_ClDummy])
			m_aInputData[g_Config.m_ClDummy].m_Direction = 1;

		// dummy copy moves
		if(g_Config.m_ClDummyCopyMoves)
		{
			CNetObj_PlayerInput *pDummyInput = &GameClient()->m_DummyInput;

			// Don't copy any input to dummy when spectating others
			if(!GameClient()->m_Snap.m_SpecInfo.m_Active || GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
			{
				pDummyInput->m_Direction = m_aInputData[g_Config.m_ClDummy].m_Direction;
				pDummyInput->m_Hook = m_aInputData[g_Config.m_ClDummy].m_Hook;
				pDummyInput->m_Jump = m_aInputData[g_Config.m_ClDummy].m_Jump;
				pDummyInput->m_PlayerFlags = m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;
				pDummyInput->m_TargetX = m_aInputData[g_Config.m_ClDummy].m_TargetX;
				pDummyInput->m_TargetY = m_aInputData[g_Config.m_ClDummy].m_TargetY;
				pDummyInput->m_WantedWeapon = m_aInputData[g_Config.m_ClDummy].m_WantedWeapon;

				if(!g_Config.m_ClDummyControl)
					pDummyInput->m_Fire += m_aInputData[g_Config.m_ClDummy].m_Fire - m_aLastData[g_Config.m_ClDummy].m_Fire;

				pDummyInput->m_NextWeapon += m_aInputData[g_Config.m_ClDummy].m_NextWeapon - m_aLastData[g_Config.m_ClDummy].m_NextWeapon;
				pDummyInput->m_PrevWeapon += m_aInputData[g_Config.m_ClDummy].m_PrevWeapon - m_aLastData[g_Config.m_ClDummy].m_PrevWeapon;
			}

			m_aInputData[!g_Config.m_ClDummy] = *pDummyInput;
		}

		if(g_Config.m_ClDummyControl)
		{
			CNetObj_PlayerInput *pDummyInput = &GameClient()->m_DummyInput;
			pDummyInput->m_Jump = g_Config.m_ClDummyJump;

			if(g_Config.m_ClDummyFire)
				pDummyInput->m_Fire = g_Config.m_ClDummyFire;
			else if((pDummyInput->m_Fire & 1) != 0)
				pDummyInput->m_Fire++;

			pDummyInput->m_Hook = g_Config.m_ClDummyHook;
			m_aInputData[!g_Config.m_ClDummy] = *pDummyInput;
		}

		// stress testing
		if(g_Config.m_DbgStress)
		{
			float t = Client()->LocalTime();
			mem_zero(&m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));

			m_aInputData[g_Config.m_ClDummy].m_Direction = ((int)t / 2) & 1;
			m_aInputData[g_Config.m_ClDummy].m_Jump = ((int)t);
			m_aInputData[g_Config.m_ClDummy].m_Fire = ((int)(t * 10));
			m_aInputData[g_Config.m_ClDummy].m_Hook = ((int)(t * 2)) & 1;
			m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = ((int)t) % NUM_WEAPONS;
			m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)(std::sin(t * 3) * 100.0f);
			m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)(std::cos(t * 3) * 100.0f);
		}

		// Mirror the actions of the selected player.
		// This overrides the locally gathered input, so it has to happen after
		// all the regular input processing above.
		//
		// 但玩家自己按下的键优先级更高：镜像只是"托管"，一旦你动手就立刻交还控制权。
		// 逐项合并而不是整体覆盖，这样你可以只接管移动、其余继续跟着镜像。
		if(g_Config.m_ClActionMirror)
		{
			CNetObj_PlayerInput &Cur = m_aInputData[g_Config.m_ClDummy];
			const CNetObj_PlayerInput &Last = m_MirrorLastWritten;

			// 判断"玩家是不是真的按了这个键"。
			// 关键：m_aInputData 是持久状态，上一帧镜像写进去的值这一帧还在。
			// 如果直接 if(Cur.m_Jump) 判断，就会把镜像自己的残值当成玩家输入，
			// 于是每帧都用它盖掉新的镜像值 —— 动作冻结在第一次，表现就是"卡住"。
			// 所以只有在"当前值和上一帧镜像写的值不同"时，才算玩家动过手。
			const bool PlayerDir = Cur.m_Direction != 0 && Cur.m_Direction != Last.m_Direction;
			const bool PlayerJump = Cur.m_Jump != 0 && Cur.m_Jump != Last.m_Jump;
			const bool PlayerHook = (Cur.m_Hook & 1) != 0 && Cur.m_Hook != Last.m_Hook;
			const bool PlayerFire = (Cur.m_Fire & 1) != 0 && Cur.m_Fire != Last.m_Fire;
			// 玩家自己按数字键换武器（锤子/枪/钩）：必须放过去，
			// 否则每帧都被镜像抄过来的 m_WantedWeapon 盖掉，等于换不了武器
			const bool PlayerWeapon = Cur.m_WantedWeapon != 0 && Cur.m_WantedWeapon != Last.m_WantedWeapon;

			CNetObj_PlayerInput MirroredInput;
			if(GetMirrorInput(&MirroredInput))
			{
				// 先记下【纯镜像值】，再让玩家的按键覆盖它。
				// 顺序很重要：如果记的是覆盖之后的值，玩家按住方向键时，
				// 下一帧"当前值 == 上次记录值"，会被误判成"镜像残值"，
				// 于是被镜像的 0 盖掉 —— 表现为按住 A/D 走走停停、特别慢。
				if((MirroredInput.m_Fire & 1) && !(Last.m_Fire & 1))
					m_MirrorOutPresses++;
				m_MirrorLastWritten = MirroredInput;

				if(PlayerDir)
					MirroredInput.m_Direction = Cur.m_Direction;
				if(PlayerJump)
					MirroredInput.m_Jump = Cur.m_Jump;
				if(PlayerHook)
					MirroredInput.m_Hook = Cur.m_Hook;
				if(PlayerFire)
					MirroredInput.m_Fire = Cur.m_Fire;
				if(PlayerWeapon)
					MirroredInput.m_WantedWeapon = Cur.m_WantedWeapon;
				Cur = MirroredInput;
				m_MirrorWasActive = true;
			}
			else if(m_MirrorWasActive)
			{
				// 镜像中断（目标消失 / 历史没攒够）：必须把镜像写过的动作清掉，
				// 否则 m_aInputData 会一直保持最后一个动作，人物就"卡住"了。
				// 注意只在【之前真的镜像过】时才清 —— 总开关关着时每帧都清会把玩家直接冻住。
				Cur.m_Direction = 0;
				Cur.m_Jump = 0;
				Cur.m_Hook = 0;
				Cur.m_Fire = MirrorFireStep(Cur.m_Fire, 0);
				m_MirrorLastWritten = {};
				m_MirrorWasActive = false;
			}
		}

		// 危险区域避让：放在镜像之后，这样连镜像过来的输入也会被保护。
		// 它只改 m_Direction，且只在当前意图确实会掉进危险格时才动手。
		ApplyDangerAvoidance(&m_aInputData[g_Config.m_ClDummy]);

		// 自动站头：放在最后，优先级最高 —— 玩家是主动想站在别人头顶，
		// 这时候"保持平衡"比"远离危险格"更符合意图。
		ApplyHeadStack(&m_aInputData[g_Config.m_ClDummy]);

		// 顶人：把正上方的人顶到自己头上（和站头互斥，内部有判断）
		ApplyAutoBump(&m_aInputData[g_Config.m_ClDummy]);


		// ---- 自动切锤 ----
		const int SnapWeapon = GameClient()->m_Snap.m_pLocalCharacter ? GameClient()->m_Snap.m_pLocalCharacter->m_Weapon : -1;
		const int PredWeapon = GameClient()->m_PredictedChar.m_ActiveWeapon;
		// 镜像接管时不能让自动切锤插手：它自己会改 m_Fire / m_WantedWeapon，
		// 叠在镜像照抄过来的按键上就会多挥一两下锤（"他一枪我三下"的另一种来源）。
		const bool MirrorHasControl = g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror && m_MirrorOk;
		if(MirrorHasControl && g_Config.m_ClAutoSwitchHammer)
		{
			// 让位前先把可能留在锤子上的切枪请求还原：否则镜像一开，
			// 状态机被中途清掉，人会一直停在锤子上，之后再关镜像自动切锤
			// 也触发不了（prerequisite：SnapWeapon != hammer），表现就是"不行"。
			if(s_AutoHammerRestoreWeapon >= 0 && s_AutoHammerRestoreWeapon < NUM_WEAPONS && SnapWeapon != s_AutoHammerRestoreWeapon)
			{
				// 人还在锤子上：继续请求回枪，确认回到原武器之前不许清状态，
				// 清掉之后就再也没人请求回枪（"有时候切不回枪"就是这里）
				m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = s_AutoHammerRestoreWeapon + 1;
				m_aInputData[g_Config.m_ClDummy].m_Fire = MirrorFireStep(m_aInputData[g_Config.m_ClDummy].m_Fire, 0);
			}
			else
			{
				ResetAutoHammerSwitch();
			}
		}
		const bool AutoHammerForcing = MirrorHasControl ? false : ApplyAutoHammerSwitch(GameClient(), &m_aInputData[g_Config.m_ClDummy], g_AutoHammerFireDown[g_Config.m_ClDummy], SnapWeapon, PredWeapon, m_aLastData[g_Config.m_ClDummy].m_Fire);
		m_AutoHammerDbgState = s_AutoHammerState;
		m_AutoHammerDbgHold = s_AutoHammerHoldFire ? 1 : 0;
		m_AutoHammerDbgDown = g_AutoHammerFireDown[g_Config.m_ClDummy] ? 1 : 0;
		// check if we need to send input
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Direction != m_aLastData[g_Config.m_ClDummy].m_Direction;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Jump != m_aLastData[g_Config.m_ClDummy].m_Jump;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Fire != m_aLastData[g_Config.m_ClDummy].m_Fire;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Hook != m_aLastData[g_Config.m_ClDummy].m_Hook;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_WantedWeapon != m_aLastData[g_Config.m_ClDummy].m_WantedWeapon;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_NextWeapon != m_aLastData[g_Config.m_ClDummy].m_NextWeapon;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_PrevWeapon != m_aLastData[g_Config.m_ClDummy].m_PrevWeapon;
		Send = Send || time_get() > m_LastSendTime + time_freq() / 25; // send at least 25 Hz
		Send = Send || AutoHammerForcing; // 自动切锤期间保证每帧都把切枪请求带出去
		// 镜像开着且这一帧拿到了输入：每 tick 都送出去，避免服务器还在用几帧前的旧输入
		Send = Send || (g_Config.m_ClPlayerSyncMaster && g_Config.m_ClActionMirror && m_MirrorOk);
		Send = Send || (GameClient()->m_Snap.m_pLocalCharacter && GameClient()->m_Snap.m_pLocalCharacter->m_Weapon == WEAPON_NINJA && (m_aInputData[g_Config.m_ClDummy].m_Direction || m_aInputData[g_Config.m_ClDummy].m_Jump || m_aInputData[g_Config.m_ClDummy].m_Hook));
	}

	// copy and return size
	m_aLastData[g_Config.m_ClDummy] = m_aInputData[g_Config.m_ClDummy];

	if(!Send)
		return 0;

	m_LastSendTime = time_get();
	mem_copy(pData, &m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));
	return sizeof(m_aInputData[0]);
}

void CControls::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	if(g_Config.m_ClAutoswitchWeaponsOutOfAmmo && !GameClient()->m_GameInfo.m_UnlimitedAmmo && GameClient()->m_Snap.m_pLocalCharacter)
	{
		// Keep track of ammo count, we know weapon ammo only when we switch to that weapon, this is tracked on server and protocol does not track that
		m_aAmmoCount[std::max(0, GameClient()->m_Snap.m_pLocalCharacter->m_Weapon % NUM_WEAPONS)] = GameClient()->m_Snap.m_pLocalCharacter->m_AmmoCount;
		// Autoswitch weapon if we're out of ammo
		if(m_aInputData[g_Config.m_ClDummy].m_Fire % 2 != 0 &&
			GameClient()->m_Snap.m_pLocalCharacter->m_AmmoCount == 0 &&
			GameClient()->m_Snap.m_pLocalCharacter->m_Weapon != WEAPON_HAMMER &&
			GameClient()->m_Snap.m_pLocalCharacter->m_Weapon != WEAPON_NINJA)
		{
			int Weapon;
			for(Weapon = WEAPON_LASER; Weapon > WEAPON_GUN; Weapon--)
			{
				if(Weapon == GameClient()->m_Snap.m_pLocalCharacter->m_Weapon)
					continue;
				if(m_aAmmoCount[Weapon] > 0)
					break;
			}
			if(Weapon != GameClient()->m_Snap.m_pLocalCharacter->m_Weapon)
				m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = Weapon + 1;
		}
	}

	// update target pos
	if(GameClient()->m_Snap.m_pGameInfoObj && !GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		// make sure to compensate for smooth dyncam to ensure the cursor stays still in world space if zoomed
		vec2 DyncamOffsetDelta = GameClient()->m_Camera.m_DyncamTargetCameraOffset - GameClient()->m_Camera.m_aDyncamCurrentCameraOffset[g_Config.m_ClDummy];
		float Zoom = GameClient()->m_Camera.m_Zoom;
		m_aTargetPos[g_Config.m_ClDummy] = GameClient()->m_LocalCharacterPos + m_aMousePos[g_Config.m_ClDummy] - DyncamOffsetDelta + DyncamOffsetDelta / Zoom;
	}
	else if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_UsePosition)
	{
		m_aTargetPos[g_Config.m_ClDummy] = GameClient()->m_Snap.m_SpecInfo.m_Position + m_aMousePos[g_Config.m_ClDummy];
	}
	else
	{
		m_aTargetPos[g_Config.m_ClDummy] = m_aMousePos[g_Config.m_ClDummy];
	}
}

bool CControls::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(GameClient()->IsWorldPaused())
		return false;

	if(CursorType == IInput::CURSOR_JOYSTICK && g_Config.m_InpControllerAbsolute && GameClient()->m_Snap.m_pGameInfoObj && !GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		vec2 AbsoluteDirection;
		if(Input()->GetActiveJoystick()->Absolute(&AbsoluteDirection.x, &AbsoluteDirection.y))
		{
			m_aMousePos[g_Config.m_ClDummy] = AbsoluteDirection * GetMaxMouseDistance();
			GameClient()->m_Controls.m_aMouseInputType[g_Config.m_ClDummy] = CControls::EMouseInputType::ABSOLUTE;
		}
		return true;
	}

	float Factor = 1.0f;
	if(g_Config.m_ClDyncam && g_Config.m_ClDyncamMousesens)
	{
		Factor = g_Config.m_ClDyncamMousesens / 100.0f;
	}
	else
	{
		switch(CursorType)
		{
		case IInput::CURSOR_MOUSE:
			Factor = g_Config.m_InpMousesens / 100.0f;
			break;
		case IInput::CURSOR_JOYSTICK:
			Factor = g_Config.m_InpControllerSens / 100.0f;
			break;
		default:
			dbg_assert_failed("CControls::OnCursorMove CursorType %d", (int)CursorType);
		}
	}

	if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
		Factor *= GameClient()->m_Camera.m_Zoom;

	m_aMousePos[g_Config.m_ClDummy] += vec2(x, y) * Factor;
	GameClient()->m_Controls.m_aMouseInputType[g_Config.m_ClDummy] = CControls::EMouseInputType::RELATIVE;
	ClampMousePos();
	return true;
}

void CControls::ClampMousePos()
{
	if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
	{
		m_aMousePos[g_Config.m_ClDummy].x = std::clamp(m_aMousePos[g_Config.m_ClDummy].x, -201.0f * 32, (Collision()->GetWidth() + 201.0f) * 32.0f);
		m_aMousePos[g_Config.m_ClDummy].y = std::clamp(m_aMousePos[g_Config.m_ClDummy].y, -201.0f * 32, (Collision()->GetHeight() + 201.0f) * 32.0f);
	}
	else
	{
		const float MouseMin = GetMinMouseDistance();
		const float MouseMax = GetMaxMouseDistance();

		float MouseDistance = length(m_aMousePos[g_Config.m_ClDummy]);
		if(MouseDistance < 0.001f)
		{
			m_aMousePos[g_Config.m_ClDummy].x = 0.001f;
			m_aMousePos[g_Config.m_ClDummy].y = 0;
			MouseDistance = 0.001f;
		}
		if(MouseDistance < MouseMin)
			m_aMousePos[g_Config.m_ClDummy] = normalize_pre_length(m_aMousePos[g_Config.m_ClDummy], MouseDistance) * MouseMin;
		MouseDistance = length(m_aMousePos[g_Config.m_ClDummy]);
		if(MouseDistance > MouseMax)
			m_aMousePos[g_Config.m_ClDummy] = normalize_pre_length(m_aMousePos[g_Config.m_ClDummy], MouseDistance) * MouseMax;
	}
}

float CControls::GetMinMouseDistance() const
{
	return g_Config.m_ClDyncam ? g_Config.m_ClDyncamMinDistance : g_Config.m_ClMouseMinDistance;
}

float CControls::GetMaxMouseDistance() const
{
	float CameraMaxDistance = 200.0f;
	float FollowFactor = (g_Config.m_ClDyncam ? g_Config.m_ClDyncamFollowFactor : g_Config.m_ClMouseFollowfactor) / 100.0f;
	float DeadZone = g_Config.m_ClDyncam ? g_Config.m_ClDyncamDeadzone : g_Config.m_ClMouseDeadzone;
	float MaxDistance = g_Config.m_ClDyncam ? g_Config.m_ClDyncamMaxDistance : g_Config.m_ClMouseMaxDistance;
	return std::min(FollowFactor != 0.0f ? CameraMaxDistance / FollowFactor + DeadZone : MaxDistance, MaxDistance);
}
