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

// 观察者会直接用输入里的 TargetX/Y 画被观察者的鼠标指针，并不是只取方向。
// 自动功能改写瞄准方向时保留玩家真实的鼠标距离，避免把别人的指针甩到屏幕外；
// 鼠标贴得很近时保底一个很小的距离，保证整数目标向量仍有足够的角分辨率。
static constexpr float AUTO_AIM_MIN_ENCODE_DISTANCE = 64.0f;

static float AutoAimEncodeDistance(const vec2 &Aim)
{
	return std::max(length(Aim), AUTO_AIM_MIN_ENCODE_DISTANCE);
}

static vec2 AutoAimQuantizedVector(const vec2 &Direction, float Distance)
{
	return vec2((float)std::lround(Direction.x * Distance), (float)std::lround(Direction.y * Distance));
}

// 自动切锤目标：不只看附近有没有人，而是按真实锤击判定区域找一个确实能锤到的目标。
// 锤子命中区：肩膀前方 0.75 身位为圆心、1.5 身位为半径（含对方 1 身位挨打半径）。
// 优先少转动准星：当前朝向下可直接命中的目标优先，其次选择离当前准星角度最小的目标。
static int AutoHammerFindTarget(const CGameClient *pGameClient, const vec2 &Origin, const vec2 &Aim, int *pAimX, int *pAimY)
{
	const int LocalId = pGameClient->m_Snap.m_LocalClientId;
	if(LocalId < 0 || LocalId >= MAX_CLIENTS)
		return -1;
	// 自己在 solo 区域里：这块地方只有自己，外面的人打不到、也看不见，一律不算
	if(pGameClient->m_aClients[LocalId].m_Solo)
		return -1;

	const float AimLen = length(Aim);
	const vec2 AimDir = AimLen > 0.001f ? Aim / AimLen : vec2(1.0f, 0.0f);
	const float EncodeDistance = AutoAimEncodeDistance(Aim);
	const float Range = (float)g_Config.m_ClAutoSwitchHammerRange;
	const float BodySize = CCharacterCore::PhysicalSize();
	const float SwingOffset = BodySize * 0.75f;
	const float HitRadius = BodySize * 1.5f; // 锤击半径 0.5R + 目标受击半径 R
	int Best = -1;
	int BestAimX = 0;
	int BestAimY = 0;
	float BestAngle = 1000.0f;
	float BestDist = 1000000.0f;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == LocalId)
			continue;
		const auto &Client = pGameClient->m_aClients[i];
		if(!Client.m_Active || Client.m_Spec)
			continue;
		if(Client.m_Solo != pGameClient->m_aClients[LocalId].m_Solo)
			continue;
		// 同队不会互相造成锤击，不能把队友当目标浪费这一锤
		if(!pGameClient->m_Teams.CanCollide(LocalId, i))
			continue;
		// 优先用预测世界里本 tick 的真实位置；不存在时退回渲染位置
		vec2 TargetPos = Client.m_RenderPos;
		const CCharacterCore *pTargetCore = pGameClient->m_PredictedWorld.m_Core.m_apCharacters[i];
		if(pTargetCore && length(pTargetCore->m_Pos) > 1.0f)
			TargetPos = pTargetCore->m_Pos;
		const vec2 Rel = TargetPos - Origin;
		const float Dist = length(Rel);
		if(Range > 0.0f && Dist > Range + 0.001f)
			continue;
		// 朝目标瞄准；如果已经重叠，保留当前朝向（任意方向都能挥中）
		vec2 ToTarget = Dist > 0.001f ? Rel / Dist : AimDir;
		// 与真实输入同精度量化，避免预览能锤到、实发输入却差一点。
		// 长度沿用真实鼠标距离，只转方向，不把观察者视角里的指针放大甩飞。
		const vec2 EncodedAim = AutoAimQuantizedVector(ToTarget, EncodeDistance);
		const int AimX = (int)std::lround(EncodedAim.x);
		const int AimY = (int)std::lround(EncodedAim.y);
		const vec2 HitDir = normalize(EncodedAim);
		if(distance(TargetPos, Origin + HitDir * SwingOffset) >= HitRadius)
			continue;
		// 当前瞄法已能打中时，不需要把准星往目标中心挪；否则选需要转向最少的目标。
		const bool AlreadyHit = distance(TargetPos, Origin + AimDir * SwingOffset) < HitRadius;
		const float Angle = AlreadyHit ? 0.0f : std::atan2(std::fabs(AimDir.x * HitDir.y - AimDir.y * HitDir.x), dot(AimDir, HitDir));
		if(Best < 0 || Angle < BestAngle - 0.00001f || (std::abs(Angle - BestAngle) <= 0.00001f && Dist < BestDist))
		{
			Best = i;
			BestAimX = AimX;
			BestAimY = AimY;
			BestAngle = Angle;
			BestDist = Dist;
		}
	}
	if(Best >= 0 && pAimX && pAimY)
	{
		*pAimX = BestAimX;
		*pAimY = BestAimY;
	}
	return Best;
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
//
// 可选「提前架锤」：目标已经进入真实锤击范围、手指还没按开火时，先把锤子切到手上。
// 等快照确认手上确实是锤子后，玩家按下的同一 tick 就能直接挥锤，省掉上面的第 1 tick。
// 这不是加速外挂——目标离开范围/不再可锤时会自动切回原武器，且拿刀的优先级不受影响。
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
		ResetAutoHammerSwitch();
		return false;
	}

	// 松开左键就解除「不许重触发」的锁
	if(!UserFire)
		s_AutoHammerBlockRearm = false;

	const int State = s_AutoHammerState;

	if(State == 0)
	{
		const vec2 Aim((float)pInput->m_TargetX, (float)pInput->m_TargetY);
		const int FoundId = AutoHammerFindTarget(pGameClient, pGameClient->m_LocalCharacterPos, Aim, nullptr, nullptr);
		// 保护名单：手持勾选的武器时完全不介入。先把可能残留的状态机清掉，
		// 否则上一轮停在 1/2/3 时玩家切到受保护武器，人会被卡在锤子上。
		const bool Guarded = g_Config.m_ClAutoHammerGuard && SnapWeapon >= 0 && SnapWeapon < NUM_WEAPONS && (g_Config.m_ClAutoHammerGuardWeapons & (1 << SnapWeapon)) != 0;
		if(Guarded)
		{
			ResetAutoHammerSwitch();
		}
		else if(UserFire && !s_AutoHammerBlockRearm && SnapWeapon != WEAPON_HAMMER && SnapWeapon != WEAPON_NINJA && FoundId >= 0)
		{
			s_AutoHammerRestoreWeapon = SnapWeapon;
			s_AutoHammerState = 1;
			s_AutoHammerWaitTicks = 0;
		}
		else if(!UserFire && g_Config.m_ClAutoSwitchHammerPrearm && !s_AutoHammerBlockRearm && s_AutoHammerRestoreGuard <= 0 &&
			SnapWeapon != WEAPON_HAMMER && SnapWeapon != WEAPON_NINJA && FoundId >= 0)
		{
			// 提前架锤：还没开火，但目标就在真实锤击范围里。先把锤子拿到手上，
			// 下一 tick 玩家一按开火就可以直接出锤，不再经历「先请求切锤」的一 tick 延迟。
			s_AutoHammerRestoreWeapon = SnapWeapon;
			s_AutoHammerState = 5;
			s_AutoHammerWaitTicks = 0;
		}
	}
	else if(State == 5)
	{
		// 已经预切锤。只要目标还够得着且没切换保护武器，就继续拿锤等玩家点击。
		const int FoundId = AutoHammerFindTarget(pGameClient, pGameClient->m_LocalCharacterPos, vec2((float)pInput->m_TargetX, (float)pInput->m_TargetY), nullptr, nullptr);
		const bool Guarded = g_Config.m_ClAutoHammerGuard && SnapWeapon >= 0 && SnapWeapon < NUM_WEAPONS && (g_Config.m_ClAutoHammerGuardWeapons & (1 << SnapWeapon)) != 0;
		if(!g_Config.m_ClAutoSwitchHammerPrearm || Guarded || FoundId < 0)
		{
			// 目标离开真实锤击范围（或玩家手动拿了受保护武器）：切回原武器。
			s_AutoHammerState = 3;
			s_AutoHammerWaitTicks = 0;
			s_AutoHammerHoldFire = false;
		}
		else if(UserFire && !s_AutoHammerBlockRearm)
		{
			if(SnapWeapon == WEAPON_HAMMER)
			{
				// 提前架好的锤子已经在手上：按下开火的同一 tick 直接挥，零额外切枪等待。
				s_AutoHammerState = 2;
				s_AutoHammerWaitTicks = 0;
			}
			else
			{
				// 快照还没确认切到锤子（刚进入预切的第一 tick）：老老实实走一次切枪请求，避免用原武器走火。
				s_AutoHammerState = 1;
				s_AutoHammerWaitTicks = 0;
			}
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
		// 挥锤前最后一刻按当前身位重新选择目标并校正准星，目标移动/消失都不会空挥或锤偏。
		{
			int AimX = pInput->m_TargetX;
			int AimY = pInput->m_TargetY;
			const vec2 Aim((float)pInput->m_TargetX, (float)pInput->m_TargetY);
			if(AutoHammerFindTarget(pGameClient, pGameClient->m_LocalCharacterPos, Aim, &AimX, &AimY) >= 0)
			{
				pInput->m_TargetX = AimX;
				pInput->m_TargetY = AimY;
			}
			else
			{
				// 目标已经离开锤击范围：这一下不挥，直接进入回切，别浪费开火沿
				pInput->m_Fire = FireSilentFrom(LastFire);
			}
		}
		break;
	case 5:
		// 提前架锤阶段：只请求拿锤，绝不发开火沿。玩家什么时候点击，什么时候才发火。
		pInput->m_WantedWeapon = WEAPON_HAMMER + 1;
		pInput->m_Fire = FireSilentFrom(LastFire);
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
		// 优先等快照确认；网络好时快照一 tick 就回来，实际等不到兜底。
		// 兜底从 2 tick 压到 1 tick：m_WantedWeapon 下一 tick 才被服务器应用，
		// 1 tick 已经是机制下限，再快就会拿旧武器开火。
		if(SnapWeapon == WEAPON_HAMMER || s_AutoHammerWaitTicks >= 1)
		{
			// 服务器已经换上锤子（或 1 tick 兜底已到）：下一 tick 才发开火沿
			s_AutoHammerState = 2;
			s_AutoHammerWaitTicks = 0;
		}
		else if(s_AutoHammerWaitTicks > 10)
		{
			// 换枪请求一直没生效：直接回去，别停在锤子上
			s_AutoHammerState = 3;
			s_AutoHammerWaitTicks = 0;
			s_AutoHammerBlockRearm = UserFire;
			s_AutoHammerHoldFire = false;
		}
	}
	else if(EmitState == 2)
	{
		// 这一锤已经挥出去了：开始回切。还按着的话先上锁，等松手再按才会再切锤
		s_AutoHammerState = 3;
		s_AutoHammerWaitTicks = 0;
		s_AutoHammerBlockRearm = UserFire;
		s_AutoHammerHoldFire = UserFire;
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
			if(s_AutoHammerRestoreWeapon >= 0)
				s_AutoHammerLastRestore = s_AutoHammerRestoreWeapon;
			s_AutoHammerRestoreGuard = 15;
			s_AutoHammerRestoreWeapon = -1;
			s_AutoHammerState = 0;
		}
		else if(s_AutoHammerWaitTicks > 40)
		{
			// 一直回不去：继续每 tick 请求，只把等待计数降下来别无限涨
			s_AutoHammerWaitTicks = 10;
		}
	}
	else if(EmitState == 5)
	{
		s_AutoHammerWaitTicks++;
		// 提前架锤迟迟没切过去（例如被电/冻住、服务器没收到请求）：别一直举个请求不放，切回原武器。
		if(s_AutoHammerWaitTicks > 10 && SnapWeapon != WEAPON_HAMMER)
		{
			s_AutoHammerState = 3;
			s_AutoHammerWaitTicks = 0;
			s_AutoHammerHoldFire = false;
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
	ResetAutoHook();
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
	ResetAutoHook();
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


// 智能钩的有效扇形范围。关闭“上半圆”时，把瞄准扇形裁到本地玩家下半圆（屏幕 y 向下，角度 0..pi）。
// 返回 false 表示当前瞄准方向在上半圆、没有可选目标。
static bool AutoHookConeSpan(float AimAngle, float HalfAngle, bool AllowUpperHalf, float &StartAngle, float &EndAngle)
{
	StartAngle = AimAngle - HalfAngle;
	EndAngle = AimAngle + HalfAngle;
	if(AllowUpperHalf)
		return true;

	const float TwoPi = 2.0f * pi;
	const float Aim = std::fmod(AimAngle + TwoPi, TwoPi);
	for(int Shift = -1; Shift <= 1; Shift++)
	{
		const float Start = std::max(0.0f, Aim - HalfAngle + Shift * TwoPi);
		const float End = std::min(pi, Aim + HalfAngle + Shift * TwoPi);
		if(End > Start)
		{
			StartAngle = Start;
			EndAngle = End;
			return true;
		}
	}
	return false;
}

void CControls::ResetAutoHook()
{
	m_AutoHookTarget = -1;
	m_AutoHookApplied = false;
}

static bool AutoHookRayTouchesPlayer(const vec2 &From, const vec2 &To, const vec2 &Target)
{
	const vec2 Segment = To - From;
	const float LengthSq = dot(Segment, Segment);
	const float T = LengthSq > 0.0001f ? std::clamp(dot(Target - From, Segment) / LengthSq, 0.0f, 1.0f) : 0.0f;
	return distance(From + Segment * T, Target) < CCharacterCore::PhysicalSize() + 2.0f;
}

// 复刻真实钩子的飞行过程：沿瞄准方向前进，遇到 Hook 传送点后从出口继续飞；
// 普通墙会挡下钩子，但在碰撞前已经扫到目标身位仍然算命中。
static bool AutoHookRayReachesPlayer(CCollision *pCollision, const vec2 &From, const vec2 &Target, const vec2 &Dir, float HookLength, int Depth, int &Visited)
{
	if(Depth > 8 || ++Visited > 128 || HookLength <= 0.0f)
		return false;

	// 只检查到最近接近目标的位置再多一个身位；再往后与钩不钩得到这个目标无关。
	const float Projection = dot(Target - From, Dir);
	const float CheckLength = std::min(HookLength, std::max(0.0f, Projection + CCharacterCore::PhysicalSize() + 2.0f));
	if(CheckLength <= 0.0f)
		return false;

	const vec2 End = From + Dir * CheckLength;
	vec2 HitPos;
	int TeleNr = 0;
	const int Hit = pCollision->IntersectLineTeleHook(From, End, &HitPos, nullptr, &TeleNr);
	if(Hit == 0)
		return AutoHookRayTouchesPlayer(From, End, Target);
	// 碰撞发生在玩家身位内时，真实钩子先勾到玩家，不再继续撞墙。
	if(AutoHookRayTouchesPlayer(From, HitPos, Target))
		return true;
	if(Hit != TILE_TELEINHOOK || TeleNr <= 0)
		return false;

	// 真实钩子从传送出口沿原瞄准方向继续飞。任意一个可用出口能扫到目标就算可选。
	const auto &vOuts = pCollision->TeleOuts(TeleNr - 1);
	for(const vec2 &Out : vOuts)
	{
		const vec2 Next = Out + Dir * CCharacterCore::PhysicalSize() * 1.5f;
		if(AutoHookRayReachesPlayer(pCollision, Next, Target, Dir, HookLength, Depth + 1, Visited))
			return true;
	}
	return false;
}

bool CControls::AutoHookTargetValid(int Target, const vec2 &Origin, float Range, float EncodeDistance) const
{
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	if(LocalId < 0 || LocalId >= MAX_CLIENTS || Target < 0 || Target >= MAX_CLIENTS || Target == LocalId || Range <= 0.0f)
		return false;
	// 和自动切锤一样：自己在 solo 里看不到外面的人，别人在 solo 里也钩不到
	const bool MySolo = GameClient()->m_aClients[LocalId].m_Solo;
	if(MySolo)
		return false;
	const auto &Client = GameClient()->m_aClients[Target];
	if(!Client.m_Active || Client.m_Spec || Client.m_Solo != MySolo)
		return false;
	// m_Active 只表示收到过 PlayerInfo，死亡等待重生/旁观者仍可能为 true，
	// 但此时的 m_RenderPos 只是死亡前留下的旧坐标。必须要求本帧快照里角色真实存在，
	// 否则会在阵亡位置留下一个看不见的“虚空锁”。
	if(!GameClient()->m_Snap.m_aCharacters[Target].m_Active)
		return false;
	// KOG 模式：只帮扶已经落水（冻住）的 Tee，站在岸上的不抢方向。
	// 判定和玩家指示器的「仅冻结玩家」一致：普通冻结、深冻、live freeze 都算。
	if(g_Config.m_ClAutoHookKog && !Client.m_FreezeEnd && !Client.m_LiveFrozen && !Client.m_DeepFrozen)
		return false;
	const vec2 Rel = Client.m_RenderPos - Origin;
	const float DistSq = length(Rel) * length(Rel);
	// 可选限制：上半圆仍可被普通钩子瞄准，但不参与智能钩的自动选中/锁定。
	if(!g_Config.m_ClAutoHookUpperHalf && Rel.y < 0.0f)
		return false;
	if(DistSq > Range * Range || DistSq < 0.0001f)
		return false;

	// 用和真实钩子相同的发射点、方向和碰撞/传送规则模拟这一钩能否够到目标。
	// 钩子从身体外 1.5 倍身位处飞出，而不是从角色中心；遇到 Hook 传送点后从
	// 出口沿原方向继续飞，所以透明墙/钩传送门另一侧的玩家依然可以选中。
	CCollision *pCollision = Collision();
	if(!pCollision || pCollision->GetWidth() <= 0 || pCollision->GetHeight() <= 0)
		return false;
	const float Dist = std::sqrt(DistSq);
	const vec2 Dir = Rel / Dist;
	const vec2 AimDir = normalize(AutoAimQuantizedVector(Dir, EncodeDistance));
	const vec2 HookStart = Origin + AimDir * CCharacterCore::PhysicalSize() * 1.5f;
	const float HookLength = GameClient()->m_aTuning[g_Config.m_ClDummy].m_HookLength;
	int Visited = 0;
	return AutoHookRayReachesPlayer(pCollision, HookStart, Client.m_RenderPos, AimDir, HookLength, 0, Visited);
}

// 对一个已经通过合法性检查的候选目标，算出“真正该往哪里钩”的点。
// 优先使用预测世界的真实碰撞位置；目标在移动时求钩子与目标轨迹的拦截点。
// 如果提前量或预测位置被墙挡住，则退回仍可到达的位置/当前位置，不让目标因此完全消失。
static bool AutoHookAimReaches(CCollision *pCollision, const vec2 &Origin, const vec2 &Point, float HookLength, float EncodeDistance)
{
	const vec2 Rel = Point - Origin;
	const float Len = length(Rel);
	if(!pCollision || Len < 0.001f)
		return false;
	const vec2 Norm = Rel / Len;
	const vec2 AimDir = normalize(AutoAimQuantizedVector(Norm, EncodeDistance));
	int Visited = 0;
	return AutoHookRayReachesPlayer(pCollision, Origin + AimDir * CCharacterCore::PhysicalSize() * 1.5f, Point, AimDir, HookLength, 0, Visited);
}

static bool AutoHookAimPoint(CGameClient *pGameClient, CCollision *pCollision, int Target, const vec2 &Origin, float HookLength, float EncodeDistance, vec2 &OutPoint, bool *pLeading = nullptr)
{
	if(pLeading)
		*pLeading = false;
	const vec2 RenderPos = pGameClient->m_aClients[Target].m_RenderPos;
	const CCharacterCore *pTargetCore = pGameClient->m_PredictedWorld.m_Core.m_apCharacters[Target];

	// 优先选择预测世界里的真实碰撞位置；它不可达或不存在时退回渲染位置。
	vec2 BasePos = RenderPos;
	if(pTargetCore && length(pTargetCore->m_Pos) > 1.0f && AutoHookAimReaches(pCollision, Origin, pTargetCore->m_Pos, HookLength, EncodeDistance))
		BasePos = pTargetCore->m_Pos;
	OutPoint = BasePos;

	const float HookSpeed = pGameClient->m_aTuning[g_Config.m_ClDummy].m_HookFireSpeed;
	if(!pTargetCore || !pCollision || HookSpeed <= 0.01f)
		return length(OutPoint - Origin) > 0.001f;

	const vec2 Velocity = pTargetCore->m_Vel;
	const float Speed = length(Velocity);
	// 高速位移（例如正被钩子拉着飞）不做直线外推，避免瞄到无效位置；仍直接瞄准真实位置。
	if(Speed <= 0.01f || Speed >= HookSpeed * 0.9f)
		return length(OutPoint - Origin) > 0.001f;

	// 固定点迭代求 t = |目标当前位置 + 速度*t - 发射点| / 钩速。
	const float MaxTime = HookLength / HookSpeed;
	float Time = std::clamp(length(BasePos - Origin) / HookSpeed, 0.0f, MaxTime);
	vec2 Future = BasePos;
	for(int Iteration = 0; Iteration < 4; Iteration++)
	{
		Future = BasePos + Velocity * Time;
		Time = std::clamp(length(Future - Origin) / HookSpeed, 0.0f, MaxTime);
	}
	Future = BasePos + Velocity * Time;
	if(AutoHookAimReaches(pCollision, Origin, Future, HookLength, EncodeDistance))
	{
		OutPoint = Future;
		if(pLeading)
			*pLeading = true;
	}
	return length(OutPoint - Origin) > 0.001f;
}

int CControls::AutoHookFindTarget(const vec2 &Origin, const vec2 &Aim, float Range) const
{
	const int LocalId = GameClient()->m_Snap.m_LocalClientId;
	const float AimLen = length(Aim);
	if(LocalId < 0 || LocalId >= MAX_CLIENTS || Range <= 0.0f || AimLen < 0.001f)
		return -1;

	const vec2 AimDir = Aim / AimLen;
	const float EncodeDistance = AutoAimEncodeDistance(Aim);
	const float HalfAngle = std::clamp((float)g_Config.m_ClAutoHookAngle, 2.0f, 120.0f) * 0.5f * pi / 180.0f;
	const float HitRadius = CCharacterCore::PhysicalSize() + 2.0f;
	const float HookLength = GameClient()->m_aTuning[g_Config.m_ClDummy].m_HookLength;

	int Best = -1;
	float BestAngle = 1000.0f;
	float BestAimDist = 1000000.0f;
	float BestCurrentDist = 1000000.0f;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == LocalId)
			continue;
		const auto &Client = GameClient()->m_aClients[i];
		if(!AutoHookTargetValid(i, Origin, Range, EncodeDistance))
			continue;
		const float CurrentDist = length(Client.m_RenderPos - Origin);
		// 不只看目标“现在在哪”，而是看按当前速度预测的拦截点。若有多个候选，
		// 优先选真正能把钩子甩到、且所需偏转最小的那个，避免选到只能擦边但来不及命中的目标。
		vec2 AimPoint;
		if(!AutoHookAimPoint(GameClient(), Collision(), i, Origin, HookLength, EncodeDistance, AimPoint))
			continue;
		const vec2 Rel = AimPoint - Origin;
		const float Dist = length(Rel);
		const vec2 ToTarget = Rel / Dist;
		// 以 atan2 求夹角，目标较远时不经过 acos 在 0 附近的精度损失。
		const float Angle = std::atan2(std::fabs(AimDir.x * ToTarget.y - AimDir.y * ToTarget.x), dot(AimDir, ToTarget));
		// 以前只有目标中心进入扇形才算；现在扇形边缘擦到目标的身体也算。
		// 半径为 R 的目标在距离 D 处张开的半角为 asin(R / D)，把它作为额外容差。
		const float BodyPadding = Dist > HitRadius ? std::asin(std::min(1.0f, HitRadius / Dist)) : pi * 0.5f;
		if(Angle > HalfAngle + BodyPadding)
			continue;

		const bool Better = g_Config.m_ClAutoHookAim == 0 ?
					   (Angle < BestAngle - 0.00001f || (std::abs(Angle - BestAngle) <= 0.00001f && Dist < BestAimDist)) :
					   (CurrentDist < BestCurrentDist - 0.001f || (std::abs(CurrentDist - BestCurrentDist) <= 0.001f && Angle < BestAngle));
		if(!Better)
			continue;
		Best = i;
		BestAngle = Angle;
		BestAimDist = Dist;
		BestCurrentDist = CurrentDist;
	}
	return Best;
}

void CControls::ApplyAutoHook(CNetObj_PlayerInput *pInput)
{
	const CCharacterCore &Core = GameClient()->m_PredictedChar;
	const bool Alive = GameClient()->m_Snap.m_pLocalCharacter && length(Core.m_Pos) >= 1.0f;
	if(!g_Config.m_ClAutoHook || !Alive)
	{
		ResetAutoHook();
		return;
	}

	const vec2 Origin = Core.m_Pos;
	const vec2 Aim((float)pInput->m_TargetX, (float)pInput->m_TargetY);
	const float EncodeDistance = AutoAimEncodeDistance(Aim);
	const float TuneLength = GameClient()->m_aTuning[g_Config.m_ClDummy].m_HookLength;
	const float Range = g_Config.m_ClAutoHookRange > 0 ? (float)g_Config.m_ClAutoHookRange : TuneLength;

	m_AutoHookOrigin = Origin;
	m_AutoHookAim = Aim;
	m_AutoHookRange = Range;
	m_AutoHookApplied = false;

	const bool RawHook = (pInput->m_Hook & 1) != 0;
	if(!RawHook)
	{
		// 松开后清掉锁定目标和预览
		ResetAutoHook();
		return;
	}

	// 已经勾出去/收回中：不重算，也不改玩家原来的钩子输入
	if(Core.m_HookState != HOOK_IDLE)
		return;

	// 锁定模式下按住期间一直使用第一次选中的目标；跟随模式每 tick 重新挑
	if(m_AutoHookTarget >= 0 && !AutoHookTargetValid(m_AutoHookTarget, Origin, Range, EncodeDistance))
		m_AutoHookTarget = -1;
	if(!g_Config.m_ClAutoHookLock || m_AutoHookTarget < 0)
		m_AutoHookTarget = AutoHookFindTarget(Origin, Aim, Range);
	if(m_AutoHookTarget < 0)
		return;

	// 选择阶段和发射阶段共用同一套预测瞄准点，保证“预览选中的目标”和“实际改写方向”完全一致。
	vec2 TargetPos;
	if(!AutoHookAimPoint(GameClient(), Collision(), m_AutoHookTarget, Origin, TuneLength, EncodeDistance, TargetPos))
		return;
	const vec2 Dir = TargetPos - Origin;
	const float Len = length(Dir);
	if(Len < 0.001f)
		return;
	const vec2 Norm = Dir / Len;
	// 只转方向，长度仍保持玩家真实的鼠标距离，和自动切锤使用同一套编码。
	const vec2 EncodedAim = AutoAimQuantizedVector(Norm, EncodeDistance);
	pInput->m_TargetX = (int)EncodedAim.x;
	pInput->m_TargetY = (int)EncodedAim.y;
	m_AutoHookApplied = true;
}

void CControls::RenderAutoHookOverlay()
{
	if(!g_Config.m_ClAutoHook || !g_Config.m_ClAutoHookShow || Client()->State() != IClient::STATE_ONLINE)
		return;
	if(!GameClient()->m_Snap.m_pLocalCharacter || length(GameClient()->m_PredictedChar.m_Pos) < 1.0f)
		return;
	if(m_AutoHookRange <= 0.0f || length(m_AutoHookAim) < 0.001f)
		return;

	const float Alpha = std::clamp((float)g_Config.m_ClAutoHookAlpha / 100.0f, 0.0f, 1.0f);
	if(Alpha <= 0.0001f)
		return;

	const vec2 Origin = m_AutoHookOrigin;
	const float AimAngle = std::atan2(m_AutoHookAim.y, m_AutoHookAim.x);
	const float HalfAngle = std::clamp((float)g_Config.m_ClAutoHookAngle, 2.0f, 120.0f) * 0.5f * pi / 180.0f;
	const float Range = m_AutoHookRange;
	float StartAngle, EndAngle;
	if(!AutoHookConeSpan(AimAngle, HalfAngle, g_Config.m_ClAutoHookUpperHalf != 0, StartAngle, EndAngle))
		return;

	std::vector<IGraphics::CFreeformItem> vQuads;
	std::vector<IGraphics::CFreeformItem> vHighlight;
	vQuads.reserve(64);
	vHighlight.reserve(32);
	auto AddLine = [&](std::vector<IGraphics::CFreeformItem> &vOut, const vec2 &From, const vec2 &To, float Width) {
		vec2 Delta = To - From;
		const float Len = length(Delta);
		if(Len < 0.001f)
			return;
		const vec2 Dir = Delta / Len;
		const vec2 Perp = vec2(Dir.y, -Dir.x) * (Width * 0.5f);
		vOut.emplace_back(From - Perp, From + Perp, To + Perp, To - Perp);
	};
	auto AddArc = [&](std::vector<IGraphics::CFreeformItem> &vOut, const vec2 &Center, float Radius, float StartAngle, float EndAngle, int Segments, float Width) {
		vec2 Prev = Center + vec2(std::cos(StartAngle), std::sin(StartAngle)) * Radius;
		for(int i = 1; i <= Segments; i++)
		{
			const float Angle = StartAngle + (EndAngle - StartAngle) * (float)i / (float)Segments;
			const vec2 Cur = Center + vec2(std::cos(Angle), std::sin(Angle)) * Radius;
			AddLine(vOut, Prev, Cur, Width);
			Prev = Cur;
		}
	};

	// 两条从本地玩家出发的扇形边界，以及外沿的范围弧（只画实际参与智能钩的区域）
	const float LineWidth = 1.5f;
	const vec2 Edge0 = Origin + vec2(std::cos(StartAngle), std::sin(StartAngle)) * Range;
	const vec2 Edge1 = Origin + vec2(std::cos(EndAngle), std::sin(EndAngle)) * Range;
	AddLine(vQuads, Origin, Edge0, LineWidth);
	AddLine(vQuads, Origin, Edge1, LineWidth);
	AddArc(vQuads, Origin, Range, StartAngle, EndAngle, 28, LineWidth);

	// 预览：没按钩时也把当前最合适的目标圈出来；按住后则用真正选中的目标
	int Target = m_AutoHookTarget;
	if(Target < 0)
		Target = AutoHookFindTarget(Origin, m_AutoHookAim, Range);
	if(Target >= 0 && Target < MAX_CLIENTS && GameClient()->m_aClients[Target].m_Active && !GameClient()->m_aClients[Target].m_Spec &&
		GameClient()->m_Snap.m_aCharacters[Target].m_Active)
	{
		const vec2 TargetPos = GameClient()->m_aClients[Target].m_RenderPos;
		AddLine(vHighlight, Origin, TargetPos, 2.4f);
		AddArc(vHighlight, TargetPos, 18.0f, 0.0f, 2.0f * pi, 24, 1.8f);
	}

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(0.56f, 0.83f, 1.0f, Alpha);
	Graphics()->QuadsDrawFreeform(vQuads.data(), vQuads.size());
	if(!vHighlight.empty())
	{
		Graphics()->SetColor(0.50f, 1.0f, 0.72f, std::min(1.0f, Alpha * 1.8f));
		Graphics()->QuadsDrawFreeform(vHighlight.data(), vHighlight.size());
	}
	Graphics()->QuadsEnd();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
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
		ResetAutoHook();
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
		// 智能钩：在所有输入修饰完成之后只改瞄准方向，不改位置/速度/钩子按键
		ApplyAutoHook(&m_aInputData[g_Config.m_ClDummy]);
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
		Send = Send || m_AutoHookApplied;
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
