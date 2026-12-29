/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "players.h"

#include <base/color.h>
#include <base/dbg.h>
#include <base/math.h>
#include <base/mem.h>

#include <engine/client/enums.h>
#include <engine/demo.h>
#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <generated/client_data.h>
#include <generated/client_data7.h>
#include <generated/protocol.h>

#include <game/client/animstate.h>
#include <game/client/components/controls.h>
#include <game/client/components/effects.h>
#include <game/client/components/flow.h>
#include <game/client/components/skins.h>
#include <game/client/components/sounds.h>
#include <game/client/gameclient.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

static float CalculateHandAngle(vec2 Dir, float AngleOffset)
{
	const float Angle = angle(Dir);
	if(Dir.x < 0.0f)
	{
		return Angle - AngleOffset;
	}
	else
	{
		return Angle + AngleOffset;
	}
}

static vec2 CalculateHandPosition(vec2 CenterPos, vec2 Dir, vec2 PostRotOffset)
{
	vec2 DirY = vec2(-Dir.y, Dir.x);
	if(Dir.x < 0.0f)
	{
		DirY = -DirY;
	}
	return CenterPos + Dir + Dir * PostRotOffset.x + DirY * PostRotOffset.y;
}

void CPlayers::RenderHand(const CTeeRenderInfo *pInfo, vec2 CenterPos, vec2 Dir, float AngleOffset, vec2 PostRotOffset, float Alpha)
{
	const vec2 HandPos = CalculateHandPosition(CenterPos, Dir, PostRotOffset);
	const float HandAngle = CalculateHandAngle(Dir, AngleOffset);
	if(pInfo->m_aSixup[g_Config.m_ClDummy].PartTexture(protocol7::SKINPART_HANDS).IsValid())
	{
		RenderHand7(pInfo, HandPos, HandAngle, Alpha);
	}
	else
	{
		RenderHand6(pInfo, HandPos, HandAngle, Alpha);
	}
}

void CPlayers::RenderHand7(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha)
{
	// in-game hand size is 15 when tee size is 64
	const float BaseSize = 15.0f * (pInfo->m_Size / 64.0f);
	IGraphics::CQuadItem QuadOutline(HandPos.x, HandPos.y, 2 * BaseSize, 2 * BaseSize);
	IGraphics::CQuadItem QuadHand = QuadOutline;

	Graphics()->TextureSet(pInfo->m_aSixup[g_Config.m_ClDummy].PartTexture(protocol7::SKINPART_HANDS));
	Graphics()->QuadsBegin();
	Graphics()->SetColor(pInfo->m_aSixup[g_Config.m_ClDummy].m_aColors[protocol7::SKINPART_HANDS].WithAlpha(Alpha));
	Graphics()->QuadsSetRotation(HandAngle);
	Graphics()->SelectSprite7(client_data7::SPRITE_TEE_HAND_OUTLINE);
	Graphics()->QuadsDraw(&QuadOutline, 1);
	Graphics()->SelectSprite7(client_data7::SPRITE_TEE_HAND);
	Graphics()->QuadsDraw(&QuadHand, 1);
	Graphics()->QuadsEnd();
}

void CPlayers::RenderHand6(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha)
{
	const CSkin::CSkinTextures *pSkinTextures = pInfo->m_CustomColoredSkin ? &pInfo->m_ColorableRenderSkin : &pInfo->m_OriginalRenderSkin;

	Graphics()->SetColor(pInfo->m_ColorBody.WithAlpha(Alpha));
	Graphics()->QuadsSetRotation(HandAngle);
	Graphics()->TextureSet(pSkinTextures->m_HandsOutline);
	Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, NUM_WEAPONS * 2, HandPos.x, HandPos.y);
	Graphics()->TextureSet(pSkinTextures->m_Hands);
	Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, NUM_WEAPONS * 2 + 1, HandPos.x, HandPos.y);
}

float CPlayers::GetPlayerTargetAngle(
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	int ClientId,
	float Intra)
{
	if(GameClient()->PredictDummy() && GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId)
	{
		const CNetObj_PlayerInput &Input = g_Config.m_ClDummyHammer ? GameClient()->m_HammerInput : GameClient()->m_DummyInput;
		return angle(vec2(Input.m_TargetX, Input.m_TargetY));
	}

	// with dummy copy, use the same angle as local player
	if((GameClient()->m_Snap.m_LocalClientId == ClientId || (GameClient()->PredictDummy() && g_Config.m_ClDummyCopyMoves && GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId)) &&
		!GameClient()->m_Snap.m_SpecInfo.m_Active && Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		// calculate what would be sent to the server from our current input
		vec2 Direction = normalize(vec2((int)GameClient()->m_Controls.m_aMousePos[g_Config.m_ClDummy].x, (int)GameClient()->m_Controls.m_aMousePos[g_Config.m_ClDummy].y));

		// fix direction if mouse is exactly in the center
		if(Direction == vec2(0.0f, 0.0f))
			Direction = vec2(1.0f, 0.0f);

		return angle(Direction);
	}

	// using unpredicted angle when rendering other players in-game
	if(ClientId >= 0)
		Intra = Client()->IntraGameTick(g_Config.m_ClDummy);

	if(ClientId >= 0 && GameClient()->m_Snap.m_aCharacters[ClientId].m_HasExtendedDisplayInfo)
	{
		const CNetObj_DDNetCharacter *pExtendedData = &GameClient()->m_Snap.m_aCharacters[ClientId].m_ExtendedData;
		const CNetObj_DDNetCharacter *pPrevExtendedData = GameClient()->m_Snap.m_aCharacters[ClientId].m_pPrevExtendedData;
		if(pPrevExtendedData)
		{
			float MixX = mix((float)pPrevExtendedData->m_TargetX, (float)pExtendedData->m_TargetX, Intra);
			float MixY = mix((float)pPrevExtendedData->m_TargetY, (float)pExtendedData->m_TargetY, Intra);
			return angle(vec2(MixX, MixY));
		}
		else
		{
			return angle(vec2(pExtendedData->m_TargetX, pExtendedData->m_TargetY));
		}
	}
	else
	{
		// If the player moves their weapon through top, then change
		// the end angle by 2*Pi, so that the mix function will use the
		// short path and not the long one.
		if(pPlayerChar->m_Angle > (256.0f * pi) && pPrevChar->m_Angle < 0)
		{
			return mix((float)pPrevChar->m_Angle, (float)(pPlayerChar->m_Angle - 256.0f * 2 * pi), Intra) / 256.0f;
		}
		else if(pPlayerChar->m_Angle < 0 && pPrevChar->m_Angle > (256.0f * pi))
		{
			return mix((float)pPrevChar->m_Angle, (float)(pPlayerChar->m_Angle + 256.0f * 2 * pi), Intra) / 256.0f;
		}
		else
		{
			return mix((float)pPrevChar->m_Angle, (float)pPlayerChar->m_Angle, Intra) / 256.0f;
		}
	}
}

void CPlayers::RenderHookCollLine(
	const CScreenRect &ScreenRect,
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	int ClientId)
{
	CNetObj_Character Prev;
	CNetObj_Character Player;
	Prev = *pPrevChar;
	Player = *pPlayerChar;

	dbg_assert(in_range(ClientId, MAX_CLIENTS - 1), "invalid client id (%d)", ClientId);

	if(!GameClient()->m_GameInfo.m_AllowHookColl)
		return;

	bool Local = GameClient()->m_Snap.m_LocalClientId == ClientId;

#if defined(CONF_VIDEORECORDER)
	if(IVideo::Current() && !g_Config.m_ClVideoShowHookCollOther && !Local)
		return;
#endif

	bool Aim = (Player.m_PlayerFlags & PLAYERFLAG_AIM);
	if(!Client()->ServerCapAnyPlayerFlag())
	{
		for(int i = 0; i < NUM_DUMMIES; i++)
		{
			if(ClientId == GameClient()->m_aLocalIds[i])
			{
				Aim = GameClient()->m_Controls.m_aShowHookColl[i];
				break;
			}
		}
	}

	if(GameClient()->PredictDummy() && g_Config.m_ClDummyCopyMoves && GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId)
		Aim = false; // don't use unpredicted with copy moves

	bool AlwaysRenderHookColl = (Local ? g_Config.m_ClShowHookCollOwn : g_Config.m_ClShowHookCollOther) == 2;
	bool RenderHookCollPlayer = Aim && (Local ? g_Config.m_ClShowHookCollOwn : g_Config.m_ClShowHookCollOther) > 0;
	if(Local && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		RenderHookCollPlayer = GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy] && g_Config.m_ClShowHookCollOwn > 0;

	if(GameClient()->PredictDummy() && g_Config.m_ClDummyCopyMoves &&
		GameClient()->m_aLocalIds[!g_Config.m_ClDummy] == ClientId && GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy] &&
		Client()->State() != IClient::STATE_DEMOPLAYBACK)
	{
		RenderHookCollPlayer = g_Config.m_ClShowHookCollOther > 0;
	}

	if(!AlwaysRenderHookColl && !RenderHookCollPlayer)
		return;

	float Intra = GameClient()->m_aClients[ClientId].m_IsPredicted ? Client()->PredIntraGameTick(g_Config.m_ClDummy) : Client()->IntraGameTick(g_Config.m_ClDummy);
	float Angle = GetPlayerTargetAngle(&Prev, &Player, ClientId, Intra);

	vec2 Position = GameClient()->m_aClients[ClientId].m_RenderPos;
	vec2 Direction = direction(Angle);

	// When the other player isn't predicted, we don't know their tunes.
	// Use our own tunes instead. This is wrong, but a good heuristic.
	const CCharacterCore &PlayerCore = GameClient()->m_aClients[ClientId].m_IsPredicted ? GameClient()->m_aClients[ClientId].m_Predicted : GameClient()->m_aClients[GameClient()->m_aLocalIds[g_Config.m_ClDummy]].m_Predicted;
	float HookLength = PlayerCore.m_Tuning.m_HookLength;
	float HookFireSpeed = PlayerCore.m_Tuning.m_HookFireSpeed;

	// Check, if the player is outside the screen-rect
	// If the map contains hook teleports, we are out of luck since we don't know if it will enter the screen at any point.
	if(!Collision()->HasHookTeleIns())
	{
		const float MaxHookReach = HookLength + HookFireSpeed;

		if(Position.x < ScreenRect.m_TopLeft.x - (Direction.x >= 0 ? MaxHookReach : 0) ||
			Position.x > ScreenRect.m_BottomRight.x + (Direction.x <= 0 ? MaxHookReach : 0) ||
			Position.y < ScreenRect.m_TopLeft.y - (Direction.y >= 0 ? MaxHookReach : 0) ||
			Position.y > ScreenRect.m_BottomRight.y + (Direction.y <= 0 ? MaxHookReach : 0))
		{
			return;
		}
	}

	static constexpr float HOOK_START_DISTANCE = CCharacterCore::PhysicalSize() * 1.5f;

	// janky physics
	if(HookLength < HOOK_START_DISTANCE || HookFireSpeed <= 0.0f)
		return;

	vec2 QuantizedDirection = Direction;
	vec2 StartOffset = Direction * HOOK_START_DISTANCE;
	vec2 BasePos = Position;
	vec2 LineStartPos = BasePos + StartOffset;
	vec2 SegmentStartPos = LineStartPos;

	ColorRGBA HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorNoColl));
	std::vector<IGraphics::CLineItem> vLineSegments;

	const int MaxHookTicks = 5 * Client()->GameTickSpeed(); // calculating above 5 seconds is very expensive and unlikely to happen

	auto AddHookPlayerSegment = [&](const vec2 &StartPos, const vec2 &EndPos, const vec2 &HookablePlayerPosition, const vec2 &HitPos) {
		HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorTeeColl));

		// stop hookline at player circle so it looks better
		vec2 aIntersections[2];
		int NumIntersections = intersect_line_circle(StartPos, EndPos, HookablePlayerPosition, CCharacterCore::PhysicalSize() * 1.45f / 2.0f, aIntersections);
		if(NumIntersections == 2)
		{
			if(distance(Position, aIntersections[0]) < distance(Position, aIntersections[1]))
				vLineSegments.emplace_back(StartPos, aIntersections[0]);
			else
				vLineSegments.emplace_back(StartPos, aIntersections[1]);
		}
		else if(NumIntersections == 1)
		{
			vLineSegments.emplace_back(StartPos, aIntersections[0]);
		}
		else
		{
			vLineSegments.emplace_back(StartPos, HitPos);
		}
	};

	// simulate the hook into the future
	int HookTick;
	bool HookEnteredTelehook = false;
	std::optional<IGraphics::CLineItem> HookTipLineSegment;
	for(HookTick = 0; HookTick < MaxHookTicks; ++HookTick)
	{
		int Tele;
		vec2 HitPos, IntersectedPlayerPosition;
		vec2 SegmentEndPos = SegmentStartPos + QuantizedDirection * HookFireSpeed;

		// check if a hook would enter retracting state in this tick
		if(distance(BasePos, SegmentEndPos) > HookLength)
		{
			// check if the retracting hook hits a player
			if(!HookEnteredTelehook)
			{
				vec2 RetractingHookEndPos = BasePos + normalize(SegmentEndPos - BasePos) * HookLength;
				// you can't hook a player, if the hook is behind solids, however you miss the solids as well
				int Hit = Collision()->IntersectLineTeleHook(SegmentStartPos, RetractingHookEndPos, &HitPos, nullptr, &Tele);

				if(GameClient()->IntersectCharacter(SegmentStartPos, HitPos, RetractingHookEndPos, ClientId, &IntersectedPlayerPosition) != -1)
				{
					AddHookPlayerSegment(LineStartPos, SegmentEndPos, IntersectedPlayerPosition, RetractingHookEndPos);
					break;
				}

				// Retracting hooks don't go through hook teleporters
				if(Hit && Hit != TILE_TELEINHOOK)
				{
					// The hook misses the player, but also misses the solid
					vLineSegments.emplace_back(LineStartPos, SegmentStartPos);

					// The player hook misses due to a solid
					HookTipLineSegment = IGraphics::CLineItem(SegmentStartPos, HitPos);
					break;
				}

				// we are missing the player, the solid hookline stopped already, but we want this extra line segment
				// the player-hooking-hook is only longer, if we didn't go through a tele hook
				HookTipLineSegment = IGraphics::CLineItem(SegmentStartPos, RetractingHookEndPos);
			}

			// the line is too long here, and the hook retracts, use old position
			vLineSegments.emplace_back(LineStartPos, SegmentStartPos);
			break;
		}

		// check for map collisions
		int Hit = Collision()->IntersectLineTeleHook(SegmentStartPos, SegmentEndPos, &HitPos, nullptr, &Tele);

		// check if we intersect a player
		if(GameClient()->IntersectCharacter(SegmentStartPos, HitPos, SegmentEndPos, ClientId, &IntersectedPlayerPosition) != -1)
		{
			AddHookPlayerSegment(LineStartPos, HitPos, IntersectedPlayerPosition, SegmentEndPos);
			break;
		}

		// we hit nothing, continue calculating segments
		if(!Hit)
		{
			SegmentStartPos = SegmentEndPos;
			SegmentStartPos.x = round_to_int(SegmentStartPos.x);
			SegmentStartPos.y = round_to_int(SegmentStartPos.y);

			// direction is always the same after the first tick quantization
			if(HookTick == 0)
			{
				QuantizedDirection.x = round_to_int(QuantizedDirection.x * 256.0f) / 256.0f;
				QuantizedDirection.y = round_to_int(QuantizedDirection.y * 256.0f) / 256.0f;
			}
			continue;
		}

		// we hit a solid / hook stopper
		if(Hit != TILE_TELEINHOOK)
		{
			if(Hit != TILE_NOHOOK)
				HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorHookableColl));
			vLineSegments.emplace_back(LineStartPos, HitPos);
			break;
		}

		// we are hitting TILE_TELEINHOOK
		vLineSegments.emplace_back(LineStartPos, HitPos);
		HookEnteredTelehook = true;

		// check tele outs
		const std::vector<vec2> &vTeleOuts = Collision()->TeleOuts(Tele - 1);
		if(vTeleOuts.empty())
		{
			// the hook gets stuck, this is a feature or a bug
			HookCollColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorHookableColl));
			break;
		}
		else if(vTeleOuts.size() > 1)
		{
			// we don't know which teleout the hook takes, just invert the color
			HookCollColor = color_invert(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorTeeColl)));
			break;
		}

		// go through one teleout, update positions and continue
		BasePos = vTeleOuts[0];
		LineStartPos = BasePos; // make the line start in the teleporter to prevent a gap
		SegmentStartPos = BasePos + Direction * HOOK_START_DISTANCE;
		SegmentStartPos.x = round_to_int(SegmentStartPos.x);
		SegmentStartPos.y = round_to_int(SegmentStartPos.y);

		// direction is always the same after the first tick quantization
		if(HookTick == 0)
		{
			QuantizedDirection.x = round_to_int(QuantizedDirection.x * 256.0f) / 256.0f;
			QuantizedDirection.y = round_to_int(QuantizedDirection.y * 256.0f) / 256.0f;
		}
	}

	// The hook line is too expensive to calculate and didn't hit anything before, just set a straight line
	if(HookTick >= MaxHookTicks && vLineSegments.empty())
	{
		// we simply don't know if we hit anything or not
		HookCollColor = color_invert(color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollColorTeeColl)));
		vLineSegments.emplace_back(LineStartPos, BasePos + QuantizedDirection * HookLength);
	}

	// add a line from the player to the start position to prevent a visual gap
	vLineSegments.emplace_back(Position, Position + StartOffset);

	if(AlwaysRenderHookColl && RenderHookCollPlayer)
	{
		// invert the hook coll colors when using cl_show_hook_coll_always and +showhookcoll is pressed
		HookCollColor = color_invert(HookCollColor);
	}

	// Render hook coll line
	const int HookCollSize = Local ? g_Config.m_ClHookCollSize : g_Config.m_ClHookCollSizeOther;

	float Alpha = GameClient()->IsOtherTeam(ClientId) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	Alpha *= (float)g_Config.m_ClHookCollAlpha / 100;
	if(Alpha <= 0.0f)
		return;
	ColorRGBA HookCollTipColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClHookCollTipColor, true));

	Graphics()->TextureClear();
	if(HookCollSize > 0)
	{
		std::vector<IGraphics::CFreeformItem> vLineQuadSegments;
		vLineQuadSegments.reserve(vLineSegments.size());

		float LineWidth = 0.5f + (float)(HookCollSize - 1) * 0.25f;
		const vec2 PerpToAngle = normalize(vec2(Direction.y, -Direction.x)) * GameClient()->m_Camera.m_Zoom;

		auto ConvertLineSegments = [&](const IGraphics::CLineItem &LineSegment) {
			vec2 DrawInitPos(LineSegment.m_X0, LineSegment.m_Y0);
			vec2 DrawFinishPos(LineSegment.m_X1, LineSegment.m_Y1);
			vec2 Pos0 = DrawFinishPos + PerpToAngle * -LineWidth;
			vec2 Pos1 = DrawFinishPos + PerpToAngle * LineWidth;
			vec2 Pos2 = DrawInitPos + PerpToAngle * -LineWidth;
			vec2 Pos3 = DrawInitPos + PerpToAngle * LineWidth;
			vLineQuadSegments.emplace_back(Pos0.x, Pos0.y, Pos1.x, Pos1.y, Pos2.x, Pos2.y, Pos3.x, Pos3.y);
		};

		for(const auto &LineSegment : vLineSegments)
		{
			ConvertLineSegments(LineSegment);
		}

		vLineSegments.clear();

		Graphics()->QuadsBegin();
		Graphics()->SetColor(HookCollColor.WithAlpha(Alpha));
		Graphics()->QuadsDrawFreeform(vLineQuadSegments.data(), vLineQuadSegments.size());
		if(HookTipLineSegment.has_value() && HookCollTipColor.a > 0.0f)
		{
			vLineQuadSegments.clear();
			ConvertLineSegments(HookTipLineSegment.value());
			Graphics()->SetColor(HookCollTipColor.WithMultipliedAlpha(Alpha));
			Graphics()->QuadsDrawFreeform(vLineQuadSegments.data(), vLineQuadSegments.size());
		}
		Graphics()->QuadsEnd();
	}
	else
	{
		Graphics()->LinesBegin();
		Graphics()->SetColor(HookCollColor.WithAlpha(Alpha));
		Graphics()->LinesDraw(vLineSegments.data(), vLineSegments.size());
		if(HookTipLineSegment.has_value() && HookCollTipColor.a > 0.0f)
		{
			Graphics()->SetColor(HookCollTipColor.WithMultipliedAlpha(Alpha));
			Graphics()->LinesDraw(&HookTipLineSegment.value(), 1);
		}
		Graphics()->LinesEnd();
	}
}

void CPlayers::RenderHook(
	const CScreenRect &ScreenRect,
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	const CTeeRenderInfo *pRenderInfo,
	int ClientId,
	float Intra)
{
	if(pPlayerChar->m_HookState <= 0)
		return;

	CNetObj_Character Prev;
	CNetObj_Character Player;
	Prev = *pPrevChar;
	Player = *pPlayerChar;

	CTeeRenderInfo RenderInfo = *pRenderInfo;

	// don't render hooks to not active character cores
	if(pPlayerChar->m_HookedPlayer != -1 && !GameClient()->m_Snap.m_aCharacters[pPlayerChar->m_HookedPlayer].m_Active)
		return;

	if(ClientId >= 0)
		Intra = GameClient()->m_aClients[ClientId].m_IsPredicted ? Client()->PredIntraGameTick(g_Config.m_ClDummy) : Client()->IntraGameTick(g_Config.m_ClDummy);

	bool OtherTeam = GameClient()->IsOtherTeam(ClientId);
	float Alpha = (OtherTeam || ClientId < 0) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	if(ClientId == -2) // ghost
		Alpha = g_Config.m_ClRaceGhostAlpha / 100.0f;

	RenderInfo.m_Size = 64.0f;

	vec2 Position;
	if(in_range(ClientId, MAX_CLIENTS - 1))
		Position = GameClient()->m_aClients[ClientId].m_RenderPos;
	else
		Position = mix(vec2(Prev.m_X, Prev.m_Y), vec2(Player.m_X, Player.m_Y), Intra);

	// draw hook
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	if(ClientId < 0)
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 0.5f);

	vec2 Pos = Position;
	vec2 HookPos;

	if(in_range(pPlayerChar->m_HookedPlayer, MAX_CLIENTS - 1))
		HookPos = GameClient()->m_aClients[pPlayerChar->m_HookedPlayer].m_RenderPos;
	else
		HookPos = mix(vec2(Prev.m_HookX, Prev.m_HookY), vec2(Player.m_HookX, Player.m_HookY), Intra);

	if((Pos.x < ScreenRect.m_TopLeft.x && HookPos.x < ScreenRect.m_TopLeft.x) ||
		(Pos.x > ScreenRect.m_BottomRight.x && HookPos.x > ScreenRect.m_BottomRight.x) ||
		(Pos.y < ScreenRect.m_TopLeft.y && HookPos.y < ScreenRect.m_TopLeft.y) ||
		(Pos.y > ScreenRect.m_BottomRight.y && HookPos.y > ScreenRect.m_BottomRight.y))
		return;

	float d = distance(Pos, HookPos);
	vec2 Dir = normalize(Pos - HookPos);

	Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteHookHead);
	Graphics()->QuadsSetRotation(angle(Dir) + pi);
	// render head
	int QuadOffset = NUM_WEAPONS * 2 + 2;
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
	Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, HookPos.x, HookPos.y);

	// render chain
	++QuadOffset;
	static IGraphics::SRenderSpriteInfo s_aHookChainRenderInfo[1024];
	int HookChainCount = 0;
	for(float f = 24; f < d && HookChainCount < 1024; f += 24, ++HookChainCount)
	{
		vec2 p = HookPos + Dir * f;
		s_aHookChainRenderInfo[HookChainCount].m_Pos[0] = p.x;
		s_aHookChainRenderInfo[HookChainCount].m_Pos[1] = p.y;
		s_aHookChainRenderInfo[HookChainCount].m_Scale = 1;
		s_aHookChainRenderInfo[HookChainCount].m_Rotation = angle(Dir) + pi;
	}
	Graphics()->TextureSet(GameClient()->m_GameSkin.m_SpriteHookChain);
	Graphics()->RenderQuadContainerAsSpriteMultiple(m_WeaponEmoteQuadContainerIndex, QuadOffset, HookChainCount, s_aHookChainRenderInfo);

	Graphics()->QuadsSetRotation(0);
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);

	RenderHand(&RenderInfo, Position, normalize(HookPos - Pos), -pi / 2, vec2(20, 0), Alpha);
}

void CPlayers::RenderPlayer(
	const CScreenRect &ScreenRect,
	const CNetObj_Character *pPrevChar,
	const CNetObj_Character *pPlayerChar,
	const CTeeRenderInfo *pRenderInfo,
	int ClientId,
	float Intra)
{
	CNetObj_Character Prev;
	CNetObj_Character Player;
	Prev = *pPrevChar;
	Player = *pPlayerChar;

	vec2 Position;
	if(in_range(ClientId, MAX_CLIENTS - 1))
		Position = GameClient()->m_aClients[ClientId].m_RenderPos;
	else
		Position = mix(vec2(Prev.m_X, Prev.m_Y), vec2(Player.m_X, Player.m_Y), Intra);

	if(!ScreenRect.Inside(Position))
		return;

	CTeeRenderInfo RenderInfo = *pRenderInfo;

	const bool Paused = GameClient()->IsWorldPaused() || GameClient()->IsDemoPlaybackPaused();
	bool Local = GameClient()->m_Snap.m_LocalClientId == ClientId;
	bool OtherTeam = GameClient()->IsOtherTeam(ClientId);
	float Alpha = (OtherTeam || ClientId < 0) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	if(ClientId == -2) // ghost
		Alpha = g_Config.m_ClRaceGhostAlpha / 100.0f;
	// TODO: snd_game_volume_others
	const float Volume = 1.0f;

	// set size
	RenderInfo.m_Size = 64.0f;

	if(ClientId >= 0)
		Intra = GameClient()->m_aClients[ClientId].m_IsPredicted ? Client()->PredIntraGameTick(g_Config.m_ClDummy) : Client()->IntraGameTick(g_Config.m_ClDummy);

	static float s_LastGameTickTime = Client()->GameTickTime(g_Config.m_ClDummy);
	static float s_LastPredIntraTick = Client()->PredIntraGameTick(g_Config.m_ClDummy);
	if(!Paused)
	{
		s_LastGameTickTime = Client()->GameTickTime(g_Config.m_ClDummy);
		s_LastPredIntraTick = Client()->PredIntraGameTick(g_Config.m_ClDummy);
	}

	bool PredictLocalWeapons = false;
	float AttackTime = (Client()->PrevGameTick(g_Config.m_ClDummy) - Player.m_AttackTick) / (float)Client()->GameTickSpeed() + Client()->GameTickTime(g_Config.m_ClDummy);
	float LastAttackTime = (Client()->PrevGameTick(g_Config.m_ClDummy) - Player.m_AttackTick) / (float)Client()->GameTickSpeed() + s_LastGameTickTime;
	if(ClientId >= 0 && GameClient()->m_aClients[ClientId].m_IsPredictedLocal && GameClient()->AntiPingGunfire())
	{
		PredictLocalWeapons = true;
		AttackTime = (Client()->PredIntraGameTick(g_Config.m_ClDummy) + (Client()->PredGameTick(g_Config.m_ClDummy) - 1 - Player.m_AttackTick)) / (float)Client()->GameTickSpeed();
		LastAttackTime = (s_LastPredIntraTick + (Client()->PredGameTick(g_Config.m_ClDummy) - 1 - Player.m_AttackTick)) / (float)Client()->GameTickSpeed();
	}
	float AttackTicksPassed = AttackTime * (float)Client()->GameTickSpeed();

	float Angle = GetPlayerTargetAngle(&Prev, &Player, ClientId, Intra);

	vec2 Direction = direction(Angle);
	vec2 Vel = mix(vec2(Prev.m_VelX / 256.0f, Prev.m_VelY / 256.0f), vec2(Player.m_VelX / 256.0f, Player.m_VelY / 256.0f), Intra);

	GameClient()->m_Flow.Add(Position, Vel * 100.0f, 10.0f);

	RenderInfo.m_GotAirJump = Player.m_Jumped & 2 ? false : true;

	RenderInfo.m_FeetFlipped = false;

	bool Stationary = Player.m_VelX <= 1 && Player.m_VelX >= -1;
	bool InAir = !Collision()->CheckPoint(Player.m_X, Player.m_Y + 16);
	bool Running = Player.m_VelX >= 5000 || Player.m_VelX <= -5000;
	bool WantOtherDir = (Player.m_Direction == -1 && Vel.x > 0) || (Player.m_Direction == 1 && Vel.x < 0);
	bool Inactive = ClientId >= 0 && (GameClient()->m_aClients[ClientId].m_Afk || GameClient()->m_aClients[ClientId].m_Paused);

	// evaluate animation
	float WalkTime = std::fmod(Position.x, 100.0f) / 100.0f;
	float RunTime = std::fmod(Position.x, 200.0f) / 200.0f;

	// Don't do a moon walk outside the left border
	if(WalkTime < 0.0f)
		WalkTime += 1.0f;
	if(RunTime < 0.0f)
		RunTime += 1.0f;

	CAnimState State;
	State.Set(&g_pData->m_aAnimations[ANIM_BASE], 0.0f);

	if(InAir)
	{
		State.Add(&g_pData->m_aAnimations[ANIM_INAIR], 0.0f, 1.0f); // TODO: some sort of time here
	}
	else if(Stationary)
	{
		if(Inactive)
		{
			State.Add(Direction.x < 0.0f ? &g_pData->m_aAnimations[ANIM_SIT_LEFT] : &g_pData->m_aAnimations[ANIM_SIT_RIGHT], 0.0f, 1.0f); // TODO: some sort of time here
			RenderInfo.m_FeetFlipped = true;
		}
		else
		{
			State.Add(&g_pData->m_aAnimations[ANIM_IDLE], 0.0f, 1.0f); // TODO: some sort of time here
		}
	}
	else if(!WantOtherDir)
	{
		if(Running)
			State.Add(Player.m_VelX < 0 ? &g_pData->m_aAnimations[ANIM_RUN_LEFT] : &g_pData->m_aAnimations[ANIM_RUN_RIGHT], RunTime, 1.0f);
		else
			State.Add(&g_pData->m_aAnimations[ANIM_WALK], WalkTime, 1.0f);
	}

	const float HammerAnimationTimeScale = 5.0f;
	if(Player.m_Weapon == WEAPON_HAMMER)
		State.Add(&g_pData->m_aAnimations[ANIM_HAMMER_SWING], std::clamp(LastAttackTime * HammerAnimationTimeScale, 0.0f, 1.0f), 1.0f);
	if(Player.m_Weapon == WEAPON_NINJA)
		State.Add(&g_pData->m_aAnimations[ANIM_NINJA_SWING], std::clamp(LastAttackTime * 2.0f, 0.0f, 1.0f), 1.0f);

	// do skidding
	if(!InAir && WantOtherDir && length(Vel * 50) > 500.0f)
		GameClient()->m_Effects.SkidTrail(Position, Vel, Player.m_Direction, Alpha, Volume);

	// draw gun
	if(Player.m_Weapon >= 0)
	{
		if(!(RenderInfo.m_TeeRenderFlags & TEE_NO_WEAPON))
		{
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);

			// normal weapons
			int CurrentWeapon = std::clamp(Player.m_Weapon, 0, NUM_WEAPONS - 1);
			Graphics()->TextureSet(GameClient()->m_GameSkin.m_aSpriteWeapons[CurrentWeapon]);
			int QuadOffset = CurrentWeapon * 2 + (Direction.x < 0.0f ? 1 : 0);

			float Recoil = 0.0f;
			vec2 WeaponPosition;
			bool IsSit = Inactive && !InAir && Stationary;

			if(Player.m_Weapon == WEAPON_HAMMER)
			{
				// static position for hammer
				WeaponPosition = Position + vec2(State.GetAttach()->m_X, State.GetAttach()->m_Y);
				WeaponPosition.y += g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsety;
				if(Direction.x < 0.0f)
					WeaponPosition.x -= g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsetx;
				if(IsSit)
					WeaponPosition.y += 3.0f;

				// if active and attack is under way, bash stuffs
				if(!Inactive || LastAttackTime * HammerAnimationTimeScale < 1.0f)
				{
					if(Direction.x < 0)
						Graphics()->QuadsSetRotation(-pi / 2.0f - State.GetAttach()->m_Angle * pi * 2.0f);
					else
						Graphics()->QuadsSetRotation(-pi / 2.0f + State.GetAttach()->m_Angle * pi * 2.0f);
				}
				else
				{
					Graphics()->QuadsSetRotation(Direction.x < 0.0f ? 100.0f : 500.0f);
				}

				Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, WeaponPosition.x, WeaponPosition.y);
			}
			else if(Player.m_Weapon == WEAPON_NINJA)
			{
				WeaponPosition = Position;
				WeaponPosition.y += g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsety;
				if(IsSit)
					WeaponPosition.y += 3.0f;

				if(Direction.x < 0.0f)
				{
					Graphics()->QuadsSetRotation(-pi / 2 - State.GetAttach()->m_Angle * pi * 2.0f);
					WeaponPosition.x -= g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsetx;
					GameClient()->m_Effects.PowerupShine(WeaponPosition + vec2(32.0f, 0.0f), vec2(32.0f, 12.0f), Alpha);
				}
				else
				{
					Graphics()->QuadsSetRotation(-pi / 2 + State.GetAttach()->m_Angle * pi * 2.0f);
					GameClient()->m_Effects.PowerupShine(WeaponPosition - vec2(32.0f, 0.0f), vec2(32.0f, 12.0f), Alpha);
				}
				Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, WeaponPosition.x, WeaponPosition.y);

				// HADOKEN
				if(AttackTime <= 1.0f / 6.0f && g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles)
				{
					int IteX = rand() % g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles;
					static int s_LastIteX = IteX;
					if(Paused)
					{
						IteX = s_LastIteX;
					}
					else
					{
						s_LastIteX = IteX;
					}
					if(g_pData->m_Weapons.m_aId[CurrentWeapon].m_aSpriteMuzzles[IteX])
					{
						vec2 HadokenDirection;
						if(PredictLocalWeapons || ClientId < 0)
							HadokenDirection = vec2(pPlayerChar->m_X, pPlayerChar->m_Y) - vec2(pPrevChar->m_X, pPrevChar->m_Y);
						else
							HadokenDirection = vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_Y) - vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_Y);
						float HadokenAngle = 0.0f;
						if(absolute(HadokenDirection.x) > 0.0001f || absolute(HadokenDirection.y) > 0.0001f)
						{
							HadokenDirection = normalize(HadokenDirection);
							HadokenAngle = angle(HadokenDirection);
						}
						else
						{
							HadokenDirection = vec2(1.0f, 0.0f);
						}
						Graphics()->QuadsSetRotation(HadokenAngle);
						QuadOffset = IteX * 2;
						WeaponPosition = Position;
						float OffsetX = g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleoffsetx;
						WeaponPosition -= HadokenDirection * OffsetX;
						Graphics()->TextureSet(GameClient()->m_GameSkin.m_aaSpriteWeaponsMuzzles[CurrentWeapon][IteX]);
						Graphics()->RenderQuadContainerAsSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[CurrentWeapon], QuadOffset, WeaponPosition.x, WeaponPosition.y);
					}
				}
			}
			else
			{
				// TODO: should be an animation
				Recoil = 0.0f;
				float a = AttackTicksPassed / 5.0f;
				if(a < 1.0f)
					Recoil = std::sin(a * pi);
				WeaponPosition = Position + Direction * g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsetx - Direction * Recoil * 10.0f;
				WeaponPosition.y += g_pData->m_Weapons.m_aId[CurrentWeapon].m_Offsety;
				if(IsSit)
					WeaponPosition.y += 3.0f;
				if(Player.m_Weapon == WEAPON_GUN && g_Config.m_ClOldGunPosition)
					WeaponPosition.y -= 8.0f;
				Graphics()->QuadsSetRotation(State.GetAttach()->m_Angle * pi * 2.0f + Angle);
				Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, WeaponPosition.x, WeaponPosition.y);
			}

			if(Player.m_Weapon == WEAPON_GUN || Player.m_Weapon == WEAPON_SHOTGUN)
			{
				// check if we're firing stuff
				if(g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles) // prev.attackticks)
				{
					float AlphaMuzzle = 0.0f;
					if(AttackTicksPassed < g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleduration + 3.0f)
					{
						float t = AttackTicksPassed / g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleduration;
						AlphaMuzzle = mix(2.0f, 0.0f, std::clamp(t, 0.0f, 1.0f));
					}

					int IteX = rand() % g_pData->m_Weapons.m_aId[CurrentWeapon].m_NumSpriteMuzzles;
					static int s_LastIteX = IteX;
					if(Paused)
					{
						IteX = s_LastIteX;
					}
					else
					{
						s_LastIteX = IteX;
					}
					if(AlphaMuzzle > 0.0f && g_pData->m_Weapons.m_aId[CurrentWeapon].m_aSpriteMuzzles[IteX])
					{
						float OffsetY = -g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleoffsety;
						QuadOffset = IteX * 2 + (Direction.x < 0.0f ? 1 : 0);
						if(Direction.x < 0.0f)
							OffsetY = -OffsetY;

						vec2 DirectionY(-Direction.y, Direction.x);
						vec2 MuzzlePos = WeaponPosition + Direction * g_pData->m_Weapons.m_aId[CurrentWeapon].m_Muzzleoffsetx + DirectionY * OffsetY;
						Graphics()->TextureSet(GameClient()->m_GameSkin.m_aaSpriteWeaponsMuzzles[CurrentWeapon][IteX]);
						Graphics()->RenderQuadContainerAsSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[CurrentWeapon], QuadOffset, MuzzlePos.x, MuzzlePos.y);
					}
				}
			}
			Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
			Graphics()->QuadsSetRotation(0.0f);

			switch(Player.m_Weapon)
			{
			case WEAPON_GUN: RenderHand(&RenderInfo, WeaponPosition, Direction, -3.0f * pi / 4.0f, vec2(-15.0f, 4.0f), Alpha); break;
			case WEAPON_SHOTGUN: RenderHand(&RenderInfo, WeaponPosition, Direction, -pi / 2.0f, vec2(-5.0f, 4.0f), Alpha); break;
			case WEAPON_GRENADE: RenderHand(&RenderInfo, WeaponPosition, Direction, -pi / 2.0f, vec2(-4.0f, 7.0f), Alpha); break;
			}
		}
	}

	// render the "shadow" tee
	if(g_Config.m_ClUnpredictedShadow == 3 || (Local && g_Config.m_ClUnpredictedShadow == 1) || (!Local && g_Config.m_ClUnpredictedShadow == 2))
	{
		vec2 ShadowPosition = Position;
		if(ClientId >= 0)
			ShadowPosition = mix(
				vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Prev.m_Y),
				vec2(GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_X, GameClient()->m_Snap.m_aCharacters[ClientId].m_Cur.m_Y),
				Client()->IntraGameTick(g_Config.m_ClDummy));

		RenderTools()->RenderTee(&State, &RenderInfo, Player.m_Emote, Direction, ShadowPosition, g_Config.m_ClUnpredictedShadowAlpha / 100.f); // render ghost
	}

	RenderTools()->RenderTee(&State, &RenderInfo, Player.m_Emote, Direction, Position, Alpha);

	float TeeAnimScale, TeeBaseSize;
	CRenderTools::GetRenderTeeAnimScaleAndBaseSize(&RenderInfo, TeeAnimScale, TeeBaseSize);
	vec2 BodyPos = Position + vec2(State.GetBody()->m_X, State.GetBody()->m_Y) * TeeAnimScale;
	if(RenderInfo.m_TeeRenderFlags & TEE_EFFECT_FROZEN)
	{
		GameClient()->m_Effects.FreezingFlakes(BodyPos, vec2(32, 32), Alpha);
	}
	if(RenderInfo.m_TeeRenderFlags & TEE_EFFECT_SPARKLE)
	{
		GameClient()->m_Effects.SparkleTrail(BodyPos, Alpha);
	}

	if(ClientId < 0)
		return;

	int QuadOffsetToEmoticon = NUM_WEAPONS * 2 + 2 + 2;
	if((Player.m_PlayerFlags & PLAYERFLAG_CHATTING) && !GameClient()->m_aClients[ClientId].m_Afk)
	{
		int CurEmoticon = (SPRITE_DOTDOT - SPRITE_OOP);
		Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[CurEmoticon]);
		int QuadOffset = QuadOffsetToEmoticon + CurEmoticon;
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, Position.x + 24.f, Position.y - 40.f);

		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
		Graphics()->QuadsSetRotation(0);
	}

	if(g_Config.m_ClAfkEmote && GameClient()->m_aClients[ClientId].m_Afk && ClientId != GameClient()->m_aLocalIds[!g_Config.m_ClDummy])
	{
		int CurEmoticon = (SPRITE_ZZZ - SPRITE_OOP);
		Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[CurEmoticon]);
		int QuadOffset = QuadOffsetToEmoticon + CurEmoticon;
		Graphics()->SetColor(1.0f, 1.0f, 1.0f, Alpha);
		Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, Position.x + 24.f, Position.y - 40.f);

		Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
		Graphics()->QuadsSetRotation(0);
	}

	if(g_Config.m_ClShowEmotes && !GameClient()->m_aClients[ClientId].m_EmoticonIgnore && GameClient()->m_aClients[ClientId].m_EmoticonStartTick != -1)
	{
		float SinceStart = (Client()->GameTick(g_Config.m_ClDummy) - GameClient()->m_aClients[ClientId].m_EmoticonStartTick) + (Client()->IntraGameTickSincePrev(g_Config.m_ClDummy) - GameClient()->m_aClients[ClientId].m_EmoticonStartFraction);
		float FromEnd = (2 * Client()->GameTickSpeed()) - SinceStart;

		if(0 <= SinceStart && FromEnd > 0)
		{
			float a = 1;

			if(FromEnd < Client()->GameTickSpeed() / 5)
				a = FromEnd / (Client()->GameTickSpeed() / 5.0f);

			float h = 1;
			if(SinceStart < Client()->GameTickSpeed() / 10)
				h = SinceStart / (Client()->GameTickSpeed() / 10.0f);

			float Wiggle = 0;
			if(SinceStart < Client()->GameTickSpeed() / 5)
				Wiggle = SinceStart / (Client()->GameTickSpeed() / 5.0f);

			float WiggleAngle = std::sin(2 * pi * Wiggle);

			Graphics()->QuadsSetRotation(pi / 6 * WiggleAngle);

			Graphics()->SetColor(1.0f, 1.0f, 1.0f, a * Alpha);
			// client_datas::emoticon is an offset from the first emoticon
			int QuadOffset = QuadOffsetToEmoticon + GameClient()->m_aClients[ClientId].m_Emoticon;
			Graphics()->TextureSet(GameClient()->m_EmoticonsSkin.m_aSpriteEmoticons[GameClient()->m_aClients[ClientId].m_Emoticon]);
			Graphics()->RenderQuadContainerAsSprite(m_WeaponEmoteQuadContainerIndex, QuadOffset, Position.x, Position.y - 23.f - 32.f * h, 1.f, (64.f * h) / 64.f);

			Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
			Graphics()->QuadsSetRotation(0);
		}
	}
}

inline bool CPlayers::IsPlayerInfoAvailable(int ClientId) const
{
	return GameClient()->m_Snap.m_aCharacters[ClientId].m_Active &&
	       GameClient()->m_Snap.m_apPrevPlayerInfos[ClientId] != nullptr &&
	       GameClient()->m_Snap.m_apPlayerInfos[ClientId] != nullptr;
}

void CPlayers::RenderLocalTrail()
{
	const int LocalClientId = GameClient()->m_Snap.m_LocalClientId;
	// 只判断"开关"和"有本地客户端"。
	// 不要用 m_Snap.m_aCharacters[LocalId].m_Active（要求上一帧快照也有角色），
	// 也不要用 m_Snap.m_SpecInfo.m_Active（0.7 客户端里它恒为 true），
	// 这两个都会导致拖尾整段不画。
	if(!g_Config.m_ClShowTrail || LocalClientId < 0)
	{
		m_TrailCount = 0;
		ResetMeteorTrail();
		return;
	}

	// 位置必须用 m_aClients[].m_RenderPos（tee 实际绘制的位置）。
	// 不能用 m_LocalCharacterPos：它在 Predict() 为假时不会更新。
	const vec2 Cur = GameClient()->m_aClients[LocalClientId].m_RenderPos;
	// (0,0) 是"还没进地图"的哨兵值
	if(Cur.x == 0.0f && Cur.y == 0.0f)
	{
		m_TrailCount = 0;
		ResetMeteorTrail();
		return;
	}

	// 「流星」用自己的一套采样/衰减状态，不联动经典和流光的短寿命轨迹。
	if(g_Config.m_ClShowTrailStyle == 4)
	{
		m_TrailCount = 0;
		RenderMeteorTrail(Cur);
		return;
	}
	ResetMeteorTrail();

	// 寿命由 show_trail_length 控制：0 → 0.2 秒，100 → 1.6 秒
	const float Lifetime = 0.2f + (float)g_Config.m_ClShowTrailLength * 0.028f;   // 0.2~3.0 秒

	// 所有点一起老化，超寿命的直接丢掉。
	// 少了这一步，站着不动时旧点永远不会被顶掉，拖尾就会一直挂在那里。
	const float FrameTime = Client()->RenderFrameTime();
	for(int i = 0; i < m_TrailCount; i++)
		m_aTrailAge[i] += FrameTime;
	while(m_TrailCount > 0 && m_aTrailAge[m_TrailCount - 1] > Lifetime)
		m_TrailCount--;

	if(m_TrailCount == 0)
	{
		m_aTrailPos[0] = Cur;
		m_aTrailAge[0] = 0.0f;
		m_TrailCount = 1;
		return; // 只有一个点，画不出东西
	}

	// 位置突然跳很远（复活、传送、切视角）→ 直接断开，否则会拉出一条横跨全屏的长线
	if(distance(Cur, m_aTrailPos[0]) > TRAIL_BREAK_DIST)
	{
		m_TrailCount = 0;
		m_aTrailPos[0] = Cur;
		m_aTrailAge[0] = 0.0f;
		m_TrailCount = 1;
		return;
	}

	if(distance(Cur, m_aTrailPos[0]) > TRAIL_MIN_STEP)
	{
		const int Move = std::min(m_TrailCount, TRAIL_MAX_POINTS - 1);
		if(Move > 0)
		{
			mem_move(&m_aTrailPos[1], &m_aTrailPos[0], sizeof(vec2) * Move);
			mem_move(&m_aTrailAge[1], &m_aTrailAge[0], sizeof(float) * Move);
		}
		m_aTrailPos[0] = Cur;
		m_aTrailAge[0] = 0.0f;
		if(m_TrailCount < TRAIL_MAX_POINTS)
			m_TrailCount++;
	}
	// 注意：这里【不能】有 else { m_aTrailPos[0] = Cur; }。
	// 那样每帧都会把"最近点"覆盖成当前位置，导致 distance 永远只等于
	// "一帧的位移"。帧率一高（cl_refresh_rate 240 时一帧才走 2 单位）
	// 就永远达不到 TRAIL_MIN_STEP，一个点都插不进去 —— 拖尾只剩 1 个点。

	if(m_TrailCount < 2)
		return;

	// 位置先做 5 点滑动平均。采样点是"每移动 3 单位记一个"，tee 的 y 坐标
	// 本身有 ±1 单位的抖动，直接用会让带的上下边缘一格一格地颤（小尖尖）。
	vec2 aSmoothPos[TRAIL_MAX_POINTS];
	{
		vec2 aTmp[TRAIL_MAX_POINTS];
		for(int i = 0; i < m_TrailCount; i++)
		{
			vec2 Sum = vec2(0.0f, 0.0f);
			int Cnt = 0;
			for(int k = -2; k <= 2; k++)
			{
				const int j = i + k;
				if(j < 0 || j >= m_TrailCount)
					continue;
				Sum += m_aTrailPos[j];
				Cnt++;
			}
			aTmp[i] = Sum / (float)Cnt;
		}
		for(int i = 0; i < m_TrailCount; i++)
			aSmoothPos[i] = aTmp[i];
	}

	// 法线：用 ±3 个点（跨约 18 单位）的方向来算，而不是相邻两点。
	// 相邻两点的方向会被 y 抖动带偏 ±10°，画出来就是一圈毛刺；
	// 拉长窗口后抖动被平均掉，方向才是真正的行进方向。
	{
		constexpr int HALF_WINDOW = 5;
		vec2 LastN(0.0f, 1.0f);
		for(int i = 0; i < m_TrailCount; i++)
		{
			const vec2 Back = aSmoothPos[std::min(i + HALF_WINDOW, m_TrailCount - 1)];
			const vec2 Front = aSmoothPos[std::max(i - HALF_WINDOW, 0)];
			vec2 Dir = Front - Back;
			if(length(Dir) < 0.5f)
			{
				m_aTrailNormal[i] = LastN;
			}
			else
			{
				Dir = normalize(Dir);
				m_aTrailNormal[i] = vec2(-Dir.y, Dir.x);
				LastN = m_aTrailNormal[i];
			}
		}
	}
	// 法线也再平滑一次，进一步压掉左右摆动
	{
		vec2 aTmp[TRAIL_MAX_POINTS];
		for(int i = 0; i < m_TrailCount; i++)
		{
			const int iPrev = std::min(i + 1, m_TrailCount - 1);
			const int iNext = std::max(i - 1, 0);
			vec2 N = m_aTrailNormal[i] + m_aTrailNormal[iPrev] + m_aTrailNormal[iNext];
			aTmp[i] = length(N) < 0.001f ? m_aTrailNormal[i] : normalize(N);
		}
		for(int i = 0; i < m_TrailCount; i++)
			m_aTrailNormal[i] = aTmp[i];
	}

	// 颜色来自 show_trail_color（菜单里可调）。
	// alpha 前 70% 保持 1.0：相邻两段共用一条边，半透明时会被混合两次出现亮线；
	// 只在最后 30% 渐隐，那里带子已经很细，看不出接缝。
	const ColorRGBA TrailBase = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_ClShowTrailColor, false));
	// 彩色模式：沿拖尾做色相渐变，并随时间缓慢流动
	const bool Rainbow = g_Config.m_ClShowTrailRainbow != 0;
	const float RainbowPhase = Rainbow ? (float)Client()->GlobalTime() * 0.12f : 0.0f;
	auto TrailColor = [&TrailBase, Rainbow, RainbowPhase](float T) {
		ColorRGBA Base = TrailBase;
		if(Rainbow)
		{
			float Hue = T * 0.9f + RainbowPhase;
			Hue -= std::floor(Hue);   // 保持在 [0,1)
			Base = color_cast<ColorRGBA>(ColorHSLA(Hue, 0.85f, 0.62f, 1.0f));
		}
		const float Fade = T < 0.7f ? 1.0f : 1.0f - (T - 0.7f) / 0.3f;
		// 越靠尾部越暗一点，让锥形有层次
		const float Dim = 1.0f - 0.35f * T;
		return ColorRGBA(Base.r * Dim, Base.g * Dim, Base.b * Dim, Fade);
	};

	// 沿路径的锥形：每一段用该处的法线定位左右边界，所以会跟着轨迹拐弯。
	// 顶点顺序按 DDNet 的规矩：周边是 v0→v1→v3→v2，所以参数写成 (L0, R0, L1, R1)。
	// 写错顺序会自交成蝴蝶结，就是之前那些"牙齿"。
	const int Last = m_TrailCount - 1;
	const float Denom = (float)std::max(Last, 1);

	// 停下来之后整条一起收窄淡出。
	// 如果只靠"尾部的点慢慢过期"，细的尾端先消失（本来就看不见），
	// 粗的头部要等很久才动 —— 看起来就是"卡一下然后突然没了"。
	// 用最近一个点的年龄做整体缩放，一停就开始均匀消失。
	// 消失速度独立于"长度"：长度决定跑动时拖尾多长，消失速度决定停下后多久散掉。
	// 两者共用 Lifetime 的话，长度调到最大（1.6 秒）散得就很慢。
	const float VanishTime = 0.15f + (float)g_Config.m_ClShowTrailFade * 0.0085f;   // 0.15~1.0 秒
	const float TargetScale = std::clamp(1.0f - m_aTrailAge[0] / VanishTime, 0.0f, 1.0f);
	if(TargetScale <= 0.0f)
	{
		// 已经完全散掉，把点也清空，避免重新移动时把旧轨迹一起带出来
		m_TrailCount = 0;
		m_TrailWidthScale = 0.0f;
		return;
	}
	// 实际缩放向目标平滑逼近。直接用 TargetScale 的话，一恢复移动 age[0] 立刻归零，
	// 宽度会瞬间从很细弹回满宽，看着很突兀。
	const float ScaleLerp = std::clamp(FrameTime * 8.0f, 0.0f, 1.0f);
	m_TrailWidthScale += (TargetScale - m_TrailWidthScale) * ScaleLerp;
	const float TrailWidth = (float)g_Config.m_ClShowTrailWidth * m_TrailWidthScale;

	// 0=经典，1=流光。流星（4）在上面已走独立实现；2/3 等旧值迁移为流光。
	switch(g_Config.m_ClShowTrailStyle)
	{
	case 0:
		break;
	case 1:
	{
		RenderStyledTrail(aSmoothPos, m_aTrailNormal, m_aTrailAge, m_TrailCount, TrailWidth, std::clamp(m_TrailWidthScale, 0.0f, 1.0f));
		return;
	}
	default:
		g_Config.m_ClShowTrailStyle = 1;
		RenderStyledTrail(aSmoothPos, m_aTrailNormal, m_aTrailAge, m_TrailCount, TrailWidth, std::clamp(m_TrailWidthScale, 0.0f, 1.0f));
		return;
	}

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	for(int i = 0; i + 1 < m_TrailCount; i++)
	{
		const float T0 = (float)i / Denom;
		const float T1 = (float)(i + 1) / Denom;

		const float W0 = TrailWidth * (1.0f - T0);
		const float W1 = TrailWidth * (1.0f - T1);

		const vec2 L0 = aSmoothPos[i] + m_aTrailNormal[i] * (W0 * 0.5f);
		const vec2 R0 = aSmoothPos[i] - m_aTrailNormal[i] * (W0 * 0.5f);
		const vec2 L1 = aSmoothPos[i + 1] + m_aTrailNormal[i + 1] * (W1 * 0.5f);
		const vec2 R1 = aSmoothPos[i + 1] - m_aTrailNormal[i + 1] * (W1 * 0.5f);

		const ColorRGBA C0 = TrailColor(T0);
		const ColorRGBA C1 = TrailColor(T1);
		Graphics()->SetColor4(C0, C0, C1, C1);

		IGraphics::CFreeformItem Item(L0.x, L0.y, R0.x, R0.y, L1.x, L1.y, R1.x, R1.y);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}
	Graphics()->QuadsEnd();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
}

void CPlayers::RenderStyledTrail(const vec2 *pPos, const vec2 *pNormal, const float *pAge, int Count, float Width, float Strength)
{
	// 流光沿用原金色样式的粗细、星屑密度和三层发光轮廓；颜色由设置里的调色块实时决定。
	const ColorHSLA Picked(g_Config.m_ClShowTrailColor, false);
	const float Hue = Picked.h - std::floor(Picked.h);
	const float Sat = std::clamp(Picked.s, 0.0f, 1.0f);
	const float Light = std::clamp(Picked.l, 0.0f, 1.0f);
	auto TintHSL = [](float H, float S, float L) {
		H -= std::floor(H);
		return color_cast<ColorRGBA>(ColorHSLA(H, std::clamp(S, 0.0f, 1.0f), std::clamp(L, 0.0f, 1.0f), 1.0f));
	};
	ColorRGBA aTint[3];
	aTint[0] = TintHSL(Hue - 0.025f, Sat * 0.95f + 0.08f, Light * 0.80f); // 外晕：同色系更深、更浓
	aTint[1] = TintHSL(Hue, Sat, Light);                                    // 主光带：就是调色块选的色相
	// 亮芯也从所选颜色的亮度出发：纯黑就保持全黑（不发光），不会凭空变成别的颜色。
	const float CoreMix = std::clamp(Light / 0.15f, 0.0f, 1.0f);
	aTint[2] = TintHSL(Hue + 0.02f, Sat * 0.48f, Light + (1.0f - Light) * 0.68f * CoreMix);
	const bool Rainbow = g_Config.m_ClShowTrailRainbow != 0;
	const float RainbowPhase = Rainbow ? (float)Client()->GlobalTime() * 0.12f : 0.0f;
	auto LayerTint = [&](float T, int Layer) {
		if(!Rainbow)
			return aTint[Layer];
		// 彩虹对所有光效生效：沿拖尾流动变色，同时保持流光的三层明暗。
		float H = T * 0.9f + RainbowPhase + (Layer == 0 ? -0.025f : (Layer == 2 ? 0.02f : 0.0f));
		H -= std::floor(H);
		const float S = Layer == 2 ? 0.50f : 0.85f;
		const float L = Layer == 0 ? 0.50f : (Layer == 1 ? 0.62f : 0.88f);
		return color_cast<ColorRGBA>(ColorHSLA(H, S, L, 1.0f));
	};

	const float aWidth[3] = {1.64f, 0.74f, 0.21f};
	const float aPower[3] = {1.05f, 1.28f, 1.55f};
	const float aTail[3] = {0.10f, 0.28f, 0.46f};
	const float aAlpha[3] = {0.20f, 0.36f, 0.58f};
	auto TailFade = [](float T, float Start) {
		const float F = std::clamp((1.0f - T) / (1.0f - Start), 0.0f, 1.0f);
		return F * F * (3.0f - 2.0f * F);
	};
	auto Hash01 = [](float V) {
		const float S = std::sin(V * 12.9898f) * 43758.5453f;
		return S - std::floor(S);
	};
	auto drawRibbon = [&](int Layer) {
		for(int i = 0; i + 1 < Count; i++)
		{
			const float Denom = (float)std::max(Count - 1, 1);
			const float T0 = (float)i / Denom;
			const float T1 = (float)(i + 1) / Denom;
			const float W0 = Width * aWidth[Layer] * std::pow(std::max(1.0f - T0, 0.0f), aPower[Layer]) * 0.5f;
			const float W1 = Width * aWidth[Layer] * std::pow(std::max(1.0f - T1, 0.0f), aPower[Layer]) * 0.5f;
			const vec2 L0 = pPos[i] + pNormal[i] * W0;
			const vec2 R0 = pPos[i] - pNormal[i] * W0;
			const vec2 L1 = pPos[i + 1] + pNormal[i + 1] * W1;
			const vec2 R1 = pPos[i + 1] - pNormal[i + 1] * W1;
			ColorRGBA C0 = LayerTint(T0, Layer);
			ColorRGBA C1 = LayerTint(T1, Layer);
			C0.a = aAlpha[Layer] * Strength * TailFade(T0, aTail[Layer]);
			C1.a = aAlpha[Layer] * Strength * TailFade(T1, aTail[Layer]);
			Graphics()->SetColor4(C0, C0, C1, C1);
			IGraphics::CFreeformItem Item(L0.x, L0.y, R0.x, R0.y, L1.x, L1.y, R1.x, R1.y);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	};

	Graphics()->TextureClear();
	Graphics()->BlendAdditive();
	Graphics()->QuadsBegin();
	drawRibbon(0);
	drawRibbon(1);
	drawRibbon(2);

	const vec2 Head = pPos[0];
	auto drawBloom = [&](float RadiusMul, int Layer, float Alpha, int Segments) {
		const ColorRGBA C = LayerTint(0.0f, Layer);
		Graphics()->SetColor(C.r, C.g, C.b, Alpha * Strength);
		Graphics()->DrawCircle(Head.x, Head.y, Width * RadiusMul, Segments);
	};
	drawBloom(0.92f, 0, 0.07f, 20);
	drawBloom(0.48f, 1, 0.11f, 16);
	drawBloom(0.16f, 2, 0.30f, 12);

	// 星屑：每颗由三层同心柔光组成；位置/大小/闪烁由世界坐标和寿命决定，不需要额外贴图。
	const float WidthScale = std::clamp(Width / 24.0f, 0.35f, 2.4f);
	auto drawSpark = [&](vec2 Pos, float Radius, ColorRGBA Color, float Alpha) {
		const float Brightness = std::max({Color.r, Color.g, Color.b});
		if(Alpha <= 0.004f || Radius < 0.15f || Brightness <= 0.004f)
			return;
		Graphics()->SetColor(Color.r, Color.g, Color.b, Alpha * 0.16f);
		Graphics()->DrawCircle(Pos.x, Pos.y, Radius * 2.5f, 8);
		Graphics()->SetColor(Color.r, Color.g, Color.b, Alpha * 0.42f);
		Graphics()->DrawCircle(Pos.x, Pos.y, Radius * 1.55f, 8);
		// 星屑亮芯也随所选颜色亮度变化：纯黑不出现白点，鲜艳颜色保留原来接近白色的亮芯。
		const float WhiteMix = 0.92f * std::clamp(Brightness / 0.35f, 0.0f, 1.0f);
		Graphics()->SetColor(Color.r + (1.0f - Color.r) * WhiteMix, Color.g + (1.0f - Color.g) * WhiteMix, Color.b + (1.0f - Color.b) * WhiteMix, Alpha * WhiteMix);
		Graphics()->DrawCircle(Pos.x, Pos.y, Radius * 0.72f, 8);
	};
	const int Last = Count - 1;
	for(int i = 2; i < Count; i++)
	{
		const vec2 P = pPos[i];
		const float Key = P.x * 0.173f + P.y * 0.317f;
		const float R1 = Hash01(Key + 3.71f);
		if(R1 > 0.58f)
			continue;
		const float R2 = Hash01(Key + 19.37f);
		const float R3 = Hash01(Key + 47.11f);
		const float T = (float)i / (float)std::max(Last, 1);
		const float Half = Width * std::max(1.0f - T, 0.0f) * 0.5f;
		const float Drift = 1.0f + pAge[i] * (0.85f + R3 * 0.9f);
		vec2 SparkPos = P + pNormal[i] * ((R2 * 2.0f - 1.0f) * Half * 1.9f * Drift);
		SparkPos += vec2(-pNormal[i].y, pNormal[i].x) * ((R3 - 0.5f) * 5.0f * Drift);
		const float Twinkle = 0.70f + 0.30f * std::sin(pAge[i] * 15.0f + R3 * 31.0f);
		const float Alpha = Strength * Twinkle * TailFade(T, 0.18f);
		const float Radius = (0.52f + 1.35f * R2 * R2) * std::max(1.0f - T * 0.42f, 0.0f) * WidthScale;
		const ColorRGBA Spark = LayerTint(T, R3 > 0.62f ? 2 : 1);
		drawSpark(SparkPos, Radius, Spark, Alpha);
	}

	Graphics()->QuadsEnd();
	Graphics()->BlendNormal();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
}
void CPlayers::ResetMeteorTrail()
{
	m_MeteorCount = 0;
	m_MeteorStarCount = 0;
	m_MeteorHeadId = 0;
	m_MeteorNextId = 0;
	m_MeteorBigCountdown = 0;
	m_MeteorSinceSample = 0.0f;
	m_MeteorFade = 1.0f;
	m_MeteorFading = false;
	m_MeteorLastPos = vec2(0.0f, 0.0f);
}

void CPlayers::RenderMeteorTrail(vec2 Cur)
{
	// 「流星」拖尾：一条真正带羽化截面的软丝带 + 嵌在带内的圆角布贴星。
	// 轨迹按世界坐标采样并锚定；停下时不再采样/裁切/重排，只把整条（丝带+星星+星屑）
	// 的透明度按统一的全局 Fade 平滑降下去，所以形状、宽度和位置都不会缩回或滑动。
	constexpr float PI = 3.14159265358979323846f;
	constexpr float STOP_DELAY = 0.08f;
	constexpr float RESUME_DIST = 2.6f;
	constexpr float END_SOFT_LEN = 5.0f; // 拖尾还不够长时，末端最后几单位的柔和收尾
	constexpr float RIBBON_ALPHA = 0.80f;
	constexpr int COLS = 13;
	const float Width = (float)g_Config.m_ClShowTrailWidth;

	auto Hash01 = [](unsigned int X) {
		X ^= X >> 16;
		X *= 0x7feb352dU;
		X ^= X >> 15;
		X *= 0x846ca68bU;
		X ^= X >> 16;
		return (float)(X & 0x00ffffffU) / 16777216.0f;
	};
	auto Rand = [&Hash01](int Id, int Salt) {
		return Hash01((unsigned int)Id * 747796405u + (unsigned int)Salt * 2891336453u + 0x9e3779b9u);
	};
	auto SpawnStar = [&](int Id, bool Big) {
		if(m_MeteorStarCount >= (int)(sizeof(m_aMeteorStars) / sizeof(m_aMeteorStars[0])))
			return;
		const int Off = Big ? 0 : 30;
		const float R1 = Rand(Id, 11 + Off);
		const float R2 = Rand(Id, 12 + Off);
		const float R3 = Rand(Id, 13 + Off);
		const float R4 = Rand(Id, 14 + Off);
		const float Radius = Big ? 0.28f + 0.17f * R1 : 0.09f + 0.11f * R1;
		// 半径相对头部半宽（0.62*Width）的比例；大星留在内部，小星可更靠边。
		const float LatMax = std::max(0.0f, (0.84f * 0.62f - Radius) / 0.62f);
		SMeteorStar &Star = m_aMeteorStars[m_MeteorStarCount++];
		Star.m_OwnerId = Id;
		Star.m_Lateral = (R2 * 2.0f - 1.0f) * LatMax;
		Star.m_Size = Radius;
		Star.m_Tilt = (R3 * 2.0f - 1.0f) * (Big ? 0.50f : 0.70f);
		Star.m_Alpha = Big ? 0.92f + 0.06f * R4 : 0.86f + 0.07f * R4;
	};
	auto AddStarForId = [&](int Id) {
		bool BigNow = false;
		if(m_MeteorBigCountdown <= 0)
		{
			SpawnStar(Id, true);
			BigNow = true;
			// 每 12~27 个采样点（约 36~81 单位）一颗大星，间距随机错落，不排成等距串珠。
			m_MeteorBigCountdown = 11 + (int)(Rand(Id, 31) * 16.0f);
		}
		else
		{
			m_MeteorBigCountdown--;
		}
		if(!BigNow && Rand(Id, 41) < 0.10f)
			SpawnStar(Id, false);
	};

	const float FrameTime = std::clamp(Client()->RenderFrameTime(), 0.0f, 0.05f);
	if(m_MeteorCount == 0 || distance(Cur, m_MeteorLastPos) > TRAIL_BREAK_DIST)
	{
		// 第一次出现、复活、传送、切图：清空并从当前位置重新起步。
		ResetMeteorTrail();
		m_aMeteorPos[0] = Cur;
		m_aMeteorId[0] = 0;
		m_MeteorCount = 1;
		m_MeteorHeadId = 0;
		m_MeteorNextId = 1;
		m_MeteorLastPos = Cur;
		AddStarForId(0);
		return;
	}

	// 停下后重新移动：先解除冻结，让头部重新贴回角色；新轨迹点仍按 METEOR_STEP 插入。
	if(m_MeteorFading && distance(Cur, m_MeteorLastPos) > RESUME_DIST)
	{
		m_MeteorFading = false;
		m_MeteorLastPos = Cur;
		m_MeteorSinceSample = 0.0f;
	}

	if(distance(Cur, m_aMeteorPos[0]) > METEOR_STEP)
	{
		if(m_MeteorCount >= METEOR_MAX_POINTS)
			m_MeteorCount--;
		if(m_MeteorCount > 0)
		{
			mem_move(&m_aMeteorPos[1], &m_aMeteorPos[0], sizeof(vec2) * m_MeteorCount);
			mem_move(&m_aMeteorId[1], &m_aMeteorId[0], sizeof(int) * m_MeteorCount);
		}
		const int NewId = m_MeteorNextId++;
		m_aMeteorPos[0] = Cur;
		m_aMeteorId[0] = NewId;
		m_MeteorCount++;
		m_MeteorHeadId = NewId;
		m_MeteorSinceSample = 0.0f;
		m_MeteorFading = false;
		m_MeteorLastPos = Cur;
		AddStarForId(NewId);
	}
	else if(!m_MeteorFading)
	{
		m_MeteorLastPos = Cur;
		m_MeteorSinceSample += FrameTime;
		if(m_MeteorSinceSample > STOP_DELAY)
			m_MeteorFading = true;
	}
	else
	{
		// 冻结期间只做这一件事：整条星迹按 fade 配置线性淡出。
		const float VanishTime = 0.15f + (float)g_Config.m_ClShowTrailFade * 0.0085f;
		m_MeteorFade -= FrameTime / VanishTime;
		if(m_MeteorFade <= 0.0f)
		{
			ResetMeteorTrail();
			return;
		}
	}
	if(!m_MeteorFading && m_MeteorFade < 1.0f)
		m_MeteorFade = std::min(1.0f, m_MeteorFade + FrameTime / 0.16f);

	// 平移不变：离头部的弧长 s=(HeadGap + (HeadId-Id)*STEP)，用满长度归一成 U。
	// HeadGap 随角色移动连续增大，插入新采样点时 HeadId+1 且 HeadGap 归零，两边正好衔接。
	const int TrailLength = std::clamp(g_Config.m_ClShowTrailLength, 0, 100);
	const float FullLen = std::clamp((0.2f + (float)TrailLength * 0.028f) * 600.0f, 120.0f, 480.0f);
	const vec2 HeadPos = m_MeteorFading ? m_MeteorLastPos : Cur;
	const float HeadGap = distance(HeadPos, m_aMeteorPos[0]);

	// 丢掉已经超出全长（U>1，早已完全透明）的旧采样点；至少保留最新的 1 个。
	while(m_MeteorCount > 1)
	{
		const float UOld = (HeadGap + (float)(m_MeteorHeadId - m_aMeteorId[m_MeteorCount - 1]) * METEOR_STEP) / FullLen;
		if(UOld > 1.0f)
			m_MeteorCount--;
		else
			break;
	}

	// 星星挂在它出生时的采样点 Id 上；这个点的世界位置不会因尾巴变短而变化，只随 U 正常向后流动。
	const int OldestId = m_aMeteorId[m_MeteorCount - 1];
	{
		int Keep = 0;
		for(int i = 0; i < m_MeteorStarCount; i++)
		{
			if(m_aMeteorStars[i].m_OwnerId >= OldestId)
				m_aMeteorStars[Keep++] = m_aMeteorStars[i];
		}
		m_MeteorStarCount = Keep;
	}

	const bool Rainbow = g_Config.m_ClShowTrailRainbow != 0;
	const float Now = (float)Client()->GlobalTime();
	const float Phase = Rainbow ? Now * 0.065f : 0.0f;
	const ColorHSLA Picked(g_Config.m_ClShowTrailColor, false);
	const float PickedHue = Picked.h - std::floor(Picked.h);
	const float PickedSat = std::clamp(Picked.s, 0.0f, 1.0f);
	const float PickedLight = std::clamp(Picked.l, 0.0f, 1.0f);
	const ColorRGBA PickedRGB = color_cast<ColorRGBA>(ColorHSLA(PickedHue, PickedSat, PickedLight, 1.0f));
	if(!Rainbow && std::max({PickedRGB.r, PickedRGB.g, PickedRGB.b}) <= 0.004f)
		return;

	const float Soft = std::clamp((PickedLight - 0.30f) / 0.50f, 0.0f, 1.0f);
	auto Smooth = [](float T) {
		T = std::clamp(T, 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	};
	// 同一条丝带与星星共用色相和色度：丝带更淡，星星稍亮一档，但仍是同一种半透明淡彩。
	auto Tint = [&](float U, bool Star) {
		float H = Rainbow ? Phase + U * 0.72f : PickedHue;
		const float Sat = Rainbow ? (Star ? 0.57f : 0.62f) : PickedSat * (Star ? (0.64f - 0.08f * Soft) : (0.62f - 0.08f * Soft));
		float Light;
		if(Rainbow)
			Light = Star ? 0.835f : 0.775f;
		else if(Star)
			Light = std::clamp(PickedLight + (1.0f - PickedLight) * 0.45f, 0.76f, 0.89f);
		else
			Light = std::clamp(PickedLight + (1.0f - PickedLight) * 0.35f, 0.72f, 0.86f);
		H -= std::floor(H);
		return color_cast<ColorRGBA>(ColorHSLA(H, std::clamp(Sat, 0.0f, 1.0f), std::clamp(Light, 0.0f, 1.0f), 1.0f));
	};
	// 透明度沿 U 近乎线性下降（没有头段陡降），宽度按 0.62 次幂持续收窄。
	auto TailFade = [](float U) { return std::clamp(1.0f - U, 0.0f, 1.0f); };
	auto WidthShape = [](float U) { return std::pow(std::clamp(1.0f - U, 0.0f, 1.0f), 0.62f); };

	// raw[0] 是头部（移动时为 Cur 实时位置，冻结时为最后位置），后面是已采样点，U 严格递增。
	constexpr int RAW_MAX = METEOR_MAX_POINTS + 1;
	vec2 aRawPos[RAW_MAX];
	float aRawU[RAW_MAX];
	int RawN = 0;
	if(HeadGap > 0.05f)
	{
		aRawPos[0] = HeadPos;
		aRawU[0] = 0.0f;
		RawN = 1;
	}
	for(int i = 0; i < m_MeteorCount; i++)
	{
		aRawPos[RawN] = m_aMeteorPos[i];
		aRawU[RawN] = (HeadGap + (float)(m_MeteorHeadId - m_aMeteorId[i]) * METEOR_STEP) / FullLen;
		RawN++;
	}
	if(RawN < 2)
		return;
	const float UOldRaw = aRawU[RawN - 1];
	auto EndFade = [&](float U) {
		const float Remaining = (UOldRaw - U) * FullLen;
		return Smooth(std::clamp(Remaining / END_SOFT_LEN, 0.0f, 1.0f));
	};

	// 1) 沿轨迹的高斯圆角：σ=6 个采样点（约 18 世界单位），急弯也被抹成圆弧，不再有折角。
	//    头尾端点固定，头部始终紧贴角色身后，不靠整体平移。
	constexpr int KERNEL = 16;
	vec2 aCtrl[RAW_MAX];
	{
		constexpr float SIGMA = 6.0f;
		float aWeight[KERNEL + 1];
		for(int d = 0; d <= KERNEL; d++)
			aWeight[d] = std::exp(-0.5f * (float)(d * d) / (SIGMA * SIGMA));
		for(int i = 0; i < RawN; i++)
		{
			vec2 Sum(0.0f, 0.0f);
			float SumW = 0.0f;
			const int J0 = std::max(0, i - KERNEL);
			const int J1 = std::min(RawN - 1, i + KERNEL);
			for(int j = J0; j <= J1; j++)
			{
				const float W = aWeight[std::abs(j - i)];
				Sum += aRawPos[j] * W;
				SumW += W;
			}
			aCtrl[i] = Sum / SumW;
		}
		aCtrl[0] = aRawPos[0];
		aCtrl[RawN - 1] = aRawPos[RawN - 1];
	}

	// 2) 一次 Chaikin 细分：把控制点加密成圆滑的密集中心线，U 同步线性插值。
	constexpr int DENSE_MAX = METEOR_MAX_POINTS * 2 + 2;
	vec2 aDensePos[DENSE_MAX];
	float aDenseU[DENSE_MAX];
	int DenseN = 0;
	aDensePos[0] = aCtrl[0];
	aDenseU[0] = aRawU[0];
	DenseN = 1;
	for(int i = 0; i + 1 < RawN; i++)
	{
		const vec2 A = aCtrl[i];
		const vec2 B = aCtrl[i + 1];
		const float U0 = aRawU[i];
		const float U1 = aRawU[i + 1];
		aDensePos[DenseN] = A * 0.75f + B * 0.25f;
		aDenseU[DenseN++] = U0 * 0.75f + U1 * 0.25f;
		aDensePos[DenseN] = A * 0.25f + B * 0.75f;
		aDenseU[DenseN++] = U0 * 0.25f + U1 * 0.75f;
		if(i + 2 == RawN)
		{
			aDensePos[DenseN] = B;
			aDenseU[DenseN++] = U1;
		}
	}

	// 3) 法线与曲率限制：弯道内侧若半宽超过当地曲率半径就会折进去，按 0.90*R 夹住。
	vec2 aDenseNormal[DENSE_MAX];
	float aDenseHalfW[DENSE_MAX];
	float aAllowed[DENSE_MAX];
	for(int k = 0; k < DenseN; k++)
		aAllowed[k] = 1.0e9f;
	for(int k = 1; k + 1 < DenseN; k++)
	{
		const vec2 BA = aDensePos[k] - aDensePos[k - 1];
		const vec2 CA = aDensePos[k + 1] - aDensePos[k - 1];
		const vec2 CB = aDensePos[k + 1] - aDensePos[k];
		const float CrossMag = std::fabs(BA.x * CA.y - BA.y * CA.x);
		if(CrossMag > 1.0e-5f)
		{
			const float R = length(BA) * length(CB) * length(CA) / (2.0f * CrossMag);
			aAllowed[k] = 0.90f * R;
		}
	}
	if(DenseN > 2)
	{
		aAllowed[0] = aAllowed[1];
		aAllowed[DenseN - 1] = aAllowed[DenseN - 2];
	}
	for(int k = 0; k < DenseN; k++)
	{
		vec2 Dir;
		if(k == 0)
			Dir = aDensePos[0] - aDensePos[1];
		else if(k == DenseN - 1)
			Dir = aDensePos[DenseN - 2] - aDensePos[DenseN - 1];
		else
			Dir = aDensePos[k - 1] - aDensePos[k + 1];
		if(length(Dir) < 0.0001f)
			Dir = vec2(1.0f, 0.0f);
		Dir = normalize(Dir);
		// 丝带左右对称，法线方向本身没有正反之分。急转到 180° 时相邻点的切线会穿过零点，
		// 法线若跟着翻面会把同一帧的横向顶点拧成蝴蝶结；保持相邻法线同向，反折处的收尾交给下面的柔和过渡。
		vec2 Normal(-Dir.y, Dir.x);
		if(k > 0 && dot(Normal, aDenseNormal[k - 1]) < 0.0f)
			Normal = Normal * -1.0f;
		aDenseNormal[k] = Normal;
		const float Desired = Width * 0.62f * WidthShape(aDenseU[k]);
		aDenseHalfW[k] = std::max(0.0f, std::min(Desired, aAllowed[k]));
	}

	// 折返点：原来的尾巴沿同一条路折回，两层半透明网格叠在一起会变成一块忽然截断的实色补丁。
	// 找出离头部最近的急转点 UTurn：靠近折点的现役带身用短距离渐变淡到 0，身后的旧段则随着
	// 新带身重新长出来而慢慢让位。普通弯道不触发；整个过程只改透明度，不裁切、不重排位置。
	constexpr int TURN_WINDOW = 4;
	constexpr float TURN_RAMP = 36.0f;  // 现役带身在折点前最后 36 世界单位内柔化收尾
	constexpr float TURN_BLEND = 52.0f; // 新带身走过 52 世界单位后，身后的折返旧段完全淡出
	float TurnU = -1.0f;
	for(int k = TURN_WINDOW; k + TURN_WINDOW < DenseN; k++)
	{
		const vec2 InVec = aDensePos[k] - aDensePos[k - TURN_WINDOW];
		const vec2 OutVec = aDensePos[k + TURN_WINDOW] - aDensePos[k];
		const float InLen = length(InVec);
		const float OutLen = length(OutVec);
		if(InLen < 0.05f || OutLen < 0.05f || dot(InVec, OutVec) / (InLen * OutLen) > -0.35f)
			continue;
		int End = k;
		while(End + TURN_WINDOW < DenseN)
		{
			const vec2 NextIn = aDensePos[End + 1] - aDensePos[End + 1 - TURN_WINDOW];
			const vec2 NextOut = aDensePos[End + 1 + TURN_WINDOW] - aDensePos[End + 1];
			const float NextInLen = length(NextIn);
			const float NextOutLen = length(NextOut);
			if(NextInLen < 0.05f || NextOutLen < 0.05f || dot(NextIn, NextOut) / (NextInLen * NextOutLen) > -0.35f)
				break;
			End++;
		}
		const vec2 Forward = InVec / InLen;
		int Tip = k;
		float TipProj = dot(aDensePos[k], Forward);
		for(int j = k + 1; j <= End; j++)
		{
			const float Proj = dot(aDensePos[j], Forward);
			if(Proj > TipProj)
			{
				Tip = j;
				TipProj = Proj;
			}
		}
		TurnU = aDenseU[Tip];
		break;
	}
	auto TurnFade = [&](float U) {
		if(TurnU <= 0.0f)
			return 1.0f;
		const float TurnLen = TurnU * FullLen;
		if(U >= TurnU)
			return 1.0f - Smooth(std::clamp(TurnLen / TURN_BLEND, 0.0f, 1.0f));
		const float RampLen = std::min(TURN_RAMP, TurnLen);
		if(RampLen < 0.001f)
			return 0.0f;
		return Smooth(std::clamp((TurnU - U) * FullLen / RampLen, 0.0f, 1.0f));
	};

	const float VanishFade = m_MeteorFade;
	ColorRGBA aDenseColor[DENSE_MAX];
	for(int k = 0; k < DenseN; k++)
	{
		ColorRGBA C = Tint(aDenseU[k], false);
		C.a = RIBBON_ALPHA * TailFade(aDenseU[k]) * EndFade(aDenseU[k]) * TurnFade(aDenseU[k]) * VanishFade;
		aDenseColor[k] = C;
	}

	Graphics()->TextureClear();
	Graphics()->BlendNormal();
	Graphics()->QuadsBegin();

	// 4) 丝带：单一连续网格。横向 13 列 × 12 条带，每条带顶点都落在同一条中心线/法线上，
	//    相邻带共用整条边（同位置同颜色），不会叠出接缝色块。横向权重 1→0 平滑羽化，外缘 alpha 正好为 0。
	const float aLateral[COLS] = {-1.0f, -0.86f, -0.70f, -0.54f, -0.38f, -0.20f, 0.0f, 0.20f, 0.38f, 0.54f, 0.70f, 0.86f, 1.0f};
	float aColumnAlpha[COLS];
	for(int c = 0; c < COLS; c++)
	{
		const float Edge = std::clamp((std::fabs(aLateral[c]) - 0.34f) / (1.0f - 0.34f), 0.0f, 1.0f);
		aColumnAlpha[c] = 1.0f - Smooth(Edge);
	}
	for(int k = 0; k + 1 < DenseN; k++)
	{
		const float H0 = aDenseHalfW[k];
		const float H1 = aDenseHalfW[k + 1];
		const float A0 = aDenseColor[k].a;
		const float A1 = aDenseColor[k + 1].a;
		if((A0 <= 0.0006f || H0 < 0.02f) && (A1 <= 0.0006f || H1 < 0.02f))
			continue;
		const vec2 P0 = aDensePos[k];
		const vec2 P1 = aDensePos[k + 1];
		const vec2 N0 = aDenseNormal[k];
		const vec2 N1 = aDenseNormal[k + 1];
		for(int c = 0; c + 1 < COLS; c++)
		{
			const vec2 V00 = P0 + N0 * (aLateral[c] * H0);
			const vec2 V01 = P0 + N0 * (aLateral[c + 1] * H0);
			const vec2 V10 = P1 + N1 * (aLateral[c] * H1);
			const vec2 V11 = P1 + N1 * (aLateral[c + 1] * H1);
			ColorRGBA C00 = aDenseColor[k];
			ColorRGBA C01 = aDenseColor[k];
			ColorRGBA C10 = aDenseColor[k + 1];
			ColorRGBA C11 = aDenseColor[k + 1];
			C00.a *= aColumnAlpha[c];
			C01.a *= aColumnAlpha[c + 1];
			C10.a *= aColumnAlpha[c];
			C11.a *= aColumnAlpha[c + 1];
			Graphics()->SetColor4(C00, C01, C10, C11);
			IGraphics::CFreeformItem Item(V00.x, V00.y, V01.x, V01.y, V10.x, V10.y, V11.x, V11.y);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	// 在密集中心线上按 U 取位置/法线/局部半宽；星星和星屑都用它贴回真实渲染出的丝带。
	auto SampleRibbon = [&](float U, vec2 &OutPos, vec2 &OutNormal, vec2 &OutTangent, float &OutHalfW) {
		U = std::clamp(U, 0.0f, aDenseU[DenseN - 1]);
		int Lo = 0;
		int Hi = DenseN - 1;
		if(U >= aDenseU[DenseN - 1])
		{
			Lo = DenseN - 2;
			Hi = DenseN - 1;
		}
		else
		{
			while(Hi - Lo > 1)
			{
				const int Mid = (Lo + Hi) / 2;
				if(aDenseU[Mid] <= U)
					Lo = Mid;
				else
					Hi = Mid;
			}
		}
		const float Den = aDenseU[Hi] - aDenseU[Lo];
		const float Frac = Den > 1.0e-7f ? std::clamp((U - aDenseU[Lo]) / Den, 0.0f, 1.0f) : 0.0f;
		OutPos = aDensePos[Lo] + (aDensePos[Hi] - aDensePos[Lo]) * Frac;
		OutHalfW = aDenseHalfW[Lo] + (aDenseHalfW[Hi] - aDenseHalfW[Lo]) * Frac;
		OutNormal = aDenseNormal[Lo] + (aDenseNormal[Hi] - aDenseNormal[Lo]) * Frac;
		if(length(OutNormal) < 0.0001f)
			OutNormal = aDenseNormal[Lo];
		OutNormal = normalize(OutNormal);
		OutTangent = vec2(OutNormal.y, -OutNormal.x);
	};

	// 圆角五角星：切掉尖角后用二次贝塞尔把每个角磨圆，再整体按最大半径归一。
	// 轮廓内 66% 为单一同色贴片，外 34% 是该颜色向 alpha=0 的羽化环；没有描边、高光、光晕和闪烁。
	auto DrawSoftStar = [&](vec2 Center, float Radius, float Tilt, const ColorRGBA &Color, float Alpha) {
		if(Radius < 0.35f || Alpha <= 0.004f)
			return;
		constexpr int CORNERS = 10;
		constexpr int STEPS = 4;
		constexpr int OUTLINE = CORNERS * STEPS;
		vec2 aCorner[CORNERS];
		for(int k = 0; k < CORNERS; k++)
		{
			const float Ang = Tilt - PI * 0.5f + (float)k * PI / 5.0f;
			const float Rad = Radius * ((k & 1) == 0 ? 1.0f : 0.53f);
			aCorner[k] = Center + vec2(std::cos(Ang), std::sin(Ang)) * Rad;
		}
		vec2 aOutline[OUTLINE];
		for(int k = 0; k < CORNERS; k++)
		{
			const vec2 Prev = aCorner[(k + CORNERS - 1) % CORNERS];
			const vec2 V = aCorner[k];
			const vec2 Next = aCorner[(k + 1) % CORNERS];
			const float Cut = ((k & 1) == 0) ? 0.42f : 0.32f;
			const vec2 A = V + (Prev - V) * Cut;
			const vec2 B = V + (Next - V) * Cut;
			for(int s = 0; s < STEPS; s++)
			{
				const float T = (float)s / (float)STEPS;
				const vec2 P1 = A + (V - A) * T;
				const vec2 P2 = V + (B - V) * T;
				aOutline[k * STEPS + s] = P1 + (P2 - P1) * T;
			}
		}
		float MaxDist = 0.001f;
		for(int k = 0; k < OUTLINE; k++)
			MaxDist = std::max(MaxDist, distance(aOutline[k], Center));
		const float Norm = Radius / MaxDist;
		for(int k = 0; k < OUTLINE; k++)
			aOutline[k] = Center + (aOutline[k] - Center) * Norm;

		constexpr float INNER = 0.66f;
		IGraphics::CFreeformItem aFill[OUTLINE];
		for(int k = 0; k < OUTLINE; k++)
		{
			const vec2 A = Center + (aOutline[k] - Center) * INNER;
			const vec2 B = Center + (aOutline[(k + 1) % OUTLINE] - Center) * INNER;
			aFill[k] = IGraphics::CFreeformItem(Center.x, Center.y, A.x, A.y, B.x, B.y, B.x, B.y);
		}
		Graphics()->SetColor(Color.r, Color.g, Color.b, Alpha);
		Graphics()->QuadsDrawFreeform(aFill, OUTLINE);
		ColorRGBA InnerColor = Color;
		InnerColor.a = Alpha;
		ColorRGBA OuterColor = Color;
		OuterColor.a = 0.0f;
		for(int k = 0; k < OUTLINE; k++)
		{
			const int Next = (k + 1) % OUTLINE;
			const vec2 A = Center + (aOutline[k] - Center) * INNER;
			const vec2 B = Center + (aOutline[Next] - Center) * INNER;
			const vec2 C = aOutline[k];
			const vec2 D = aOutline[Next];
			Graphics()->SetColor4(InnerColor, InnerColor, OuterColor, OuterColor);
			IGraphics::CFreeformItem Ring(A.x, A.y, B.x, B.y, C.x, C.y, D.x, D.y);
			Graphics()->QuadsDrawFreeform(&Ring, 1);
		}
	};

	// 小星屑：极小的径向柔点（中心淡彩、边缘 alpha=0），同样不用加色发光。
	auto DrawSoftDust = [&](vec2 Center, float Radius, const ColorRGBA &Color, float Alpha) {
		if(Radius < 0.15f || Alpha <= 0.003f)
			return;
		constexpr int SEGMENTS = 10;
		IGraphics::CFreeformItem aTriangles[SEGMENTS];
		for(int k = 0; k < SEGMENTS; k++)
		{
			const float A0 = 2.0f * PI * (float)k / (float)SEGMENTS;
			const float A1 = 2.0f * PI * (float)(k + 1) / (float)SEGMENTS;
			const vec2 P0 = Center + vec2(std::cos(A0), std::sin(A0)) * Radius;
			const vec2 P1 = Center + vec2(std::cos(A1), std::sin(A1)) * Radius;
			aTriangles[k] = IGraphics::CFreeformItem(Center.x, Center.y, P0.x, P0.y, P1.x, P1.y, P1.x, P1.y);
		}
		ColorRGBA InnerColor = Color;
		InnerColor.a = Alpha;
		ColorRGBA OuterColor = Color;
		OuterColor.a = 0.0f;
		Graphics()->SetColor4(InnerColor, OuterColor, OuterColor, OuterColor);
		Graphics()->QuadsDrawFreeform(aTriangles, SEGMENTS);
	};

	// 5) 星星：位置只由它绑定的 OwnerId 采样点决定（U 随角色前进自然向后流），
	//    不随剩余轨迹长度重新分段，所以停下后原地随丝带一起淡出。
	for(int i = 0; i < m_MeteorStarCount; i++)
	{
		const SMeteorStar &Star = m_aMeteorStars[i];
		const float U = (HeadGap + (float)(m_MeteorHeadId - Star.m_OwnerId) * METEOR_STEP) / FullLen;
		if(U < 0.0f || U >= 1.0f)
			continue;
		const float FadeMul = TailFade(U) * EndFade(U) * TurnFade(U) * VanishFade;
		if(FadeMul <= 0.002f)
			continue;
		vec2 C;
		vec2 N;
		vec2 T;
		float H = 0.0f;
		SampleRibbon(U, C, N, T, H);
		const float DesiredH = Width * 0.62f * WidthShape(U);
		float Radius = Width * Star.m_Size * WidthShape(U);
		if(DesiredH > 0.001f)
			Radius *= std::min(1.0f, H / DesiredH);
		const vec2 StarCenter = C + N * (Star.m_Lateral * H);
		DrawSoftStar(StarCenter, Radius, Star.m_Tilt, Tint(U, true), Star.m_Alpha * FadeMul);
	}

	// 6) 星屑：每 1/0.07≈14 个采样点才出 1 颗，沿丝带左右边缘外侧小幅飘开；
	//    位置锚定在采样点 Id 上，偏移随 U 慢慢增大，不脱离轨迹乱飞、也没有独立寿命。
	for(int j = 0; j < m_MeteorCount; j++)
	{
		const int Id = m_aMeteorId[j];
		if(Rand(Id, 301) >= 0.07f)
			continue;
		const float U = (HeadGap + (float)(m_MeteorHeadId - Id) * METEOR_STEP) / FullLen;
		if(U <= 0.002f || U >= 1.0f)
			continue;
		const float FadeMul = TailFade(U) * EndFade(U) * TurnFade(U) * VanishFade;
		if(FadeMul <= 0.004f)
			continue;
		vec2 C;
		vec2 N;
		vec2 T;
		float H = 0.0f;
		SampleRibbon(U, C, N, T, H);
		const float R1 = Rand(Id, 311);
		const float R2 = Rand(Id, 312);
		const float R3 = Rand(Id, 313);
		const float Side = Rand(Id, 314) < 0.5f ? -1.0f : 1.0f;
		const float Out = H * (0.90f + (0.30f + 0.25f * R1) * U) + Width * 0.045f * (0.35f + 0.65f * R2) * U;
		vec2 DustPos = C + N * (Side * Out);
		DustPos += T * ((R3 - 0.5f) * Width * 0.06f * U);
		const float Radius = Width * (0.042f + 0.028f * R2) * (0.70f + 0.30f * WidthShape(U));
		DrawSoftDust(DustPos, Radius, Tint(U, true), 0.85f * FadeMul);
	}

	Graphics()->QuadsEnd();
	Graphics()->BlendNormal();
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
}

void CPlayers::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	// 拖尾先画，这样它在所有 tee 后面
	RenderLocalTrail();

	// update render info for ninja
	CTeeRenderInfo aRenderInfo[MAX_CLIENTS];
	const bool IsTeamPlay = GameClient()->IsTeamPlay();
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		aRenderInfo[i] = GameClient()->m_aClients[i].m_RenderInfo;
		aRenderInfo[i].m_TeeRenderFlags = 0;

		// predict freeze skin only for local players
		bool Frozen = false;
		if(i == GameClient()->m_aLocalIds[0] || i == GameClient()->m_aLocalIds[1])
		{
			if(GameClient()->m_aClients[i].m_Predicted.m_FreezeEnd != 0)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN | TEE_NO_WEAPON;
			if(GameClient()->m_aClients[i].m_Predicted.m_LiveFrozen)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN;
			if(GameClient()->m_aClients[i].m_Predicted.m_Invincible)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_SPARKLE;

			Frozen = GameClient()->m_aClients[i].m_Predicted.m_FreezeEnd != 0;
		}
		else
		{
			if(GameClient()->m_aClients[i].m_FreezeEnd != 0)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN | TEE_NO_WEAPON;
			if(GameClient()->m_aClients[i].m_LiveFrozen)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_FROZEN;
			if(GameClient()->m_aClients[i].m_Invincible)
				aRenderInfo[i].m_TeeRenderFlags |= TEE_EFFECT_SPARKLE;

			Frozen = GameClient()->m_Snap.m_aCharacters[i].m_HasExtendedData && GameClient()->m_Snap.m_aCharacters[i].m_ExtendedData.m_FreezeEnd != 0;
		}

		if((GameClient()->m_aClients[i].m_RenderCur.m_Weapon == WEAPON_NINJA || (Frozen && !GameClient()->m_GameInfo.m_NoSkinChangeForFrozen)) && g_Config.m_ClShowNinja)
		{
			// change the skin for the player to the ninja
			aRenderInfo[i].m_aSixup[g_Config.m_ClDummy].Reset();
			aRenderInfo[i].ApplySkin(NinjaTeeRenderInfo()->TeeRenderInfo());
			aRenderInfo[i].m_CustomColoredSkin = IsTeamPlay;
			if(!IsTeamPlay)
			{
				aRenderInfo[i].m_ColorBody = ColorRGBA(1, 1, 1);
				aRenderInfo[i].m_ColorFeet = ColorRGBA(1, 1, 1);
			}
		}
	}

	// get screen edges to avoid rendering offscreen
	CScreenRect ScreenRect = Graphics()->GetScreen();
	// expand the edges to prevent popping in/out onscreen
	//
	// it is assumed that the tee, all its weapons, and emotes fit into a 200x200 box centered on the tee
	// this may need to be changed or calculated differently in the future
	constexpr float PlayerBorderBuffer = 100.0f;
	ScreenRect.Expand(PlayerBorderBuffer);

	// render everyone else's hook, then our own
	const int LocalClientId = GameClient()->m_Snap.m_LocalClientId;
	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(ClientId == LocalClientId || !IsPlayerInfoAvailable(ClientId))
		{
			continue;
		}
		RenderHook(ScreenRect, &GameClient()->m_aClients[ClientId].m_RenderPrev, &GameClient()->m_aClients[ClientId].m_RenderCur, &aRenderInfo[ClientId], ClientId);
	}
	if(LocalClientId != -1 && IsPlayerInfoAvailable(LocalClientId))
	{
		const CGameClient::CClientData *pLocalClientData = &GameClient()->m_aClients[LocalClientId];
		RenderHook(ScreenRect, &pLocalClientData->m_RenderPrev, &pLocalClientData->m_RenderCur, &aRenderInfo[LocalClientId], LocalClientId);
	}

	// render spectating players
	for(const auto &Client : GameClient()->m_aClients)
	{
		if(!Client.m_SpecCharPresent)
		{
			continue;
		}

		const int ClientId = Client.ClientId();
		float Alpha = (GameClient()->IsOtherTeam(ClientId) || ClientId < 0) ? g_Config.m_ClShowOthersAlpha / 100.f : 1.f;
		if(ClientId == -2) // ghost
		{
			Alpha = g_Config.m_ClRaceGhostAlpha / 100.f;
		}
		if(!ScreenRect.Inside(Client.m_SpecChar))
			continue;
		RenderTools()->RenderTee(CAnimState::GetIdle(), &SpectatorTeeRenderInfo()->TeeRenderInfo(), EMOTE_BLINK, vec2(1, 0), Client.m_SpecChar, Alpha);
	}

	// render everyone else's tee, then either our own or the tee we are spectating.
	const int RenderLastId = (GameClient()->m_Snap.m_SpecInfo.m_SpectatorId != SPEC_FREEVIEW && GameClient()->m_Snap.m_SpecInfo.m_Active) ? GameClient()->m_Snap.m_SpecInfo.m_SpectatorId : LocalClientId;

	for(int ClientId = 0; ClientId < MAX_CLIENTS; ClientId++)
	{
		if(ClientId == RenderLastId || !IsPlayerInfoAvailable(ClientId))
		{
			continue;
		}

		RenderHookCollLine(ScreenRect, &GameClient()->m_aClients[ClientId].m_RenderPrev, &GameClient()->m_aClients[ClientId].m_RenderCur, ClientId);
		RenderPlayer(ScreenRect, &GameClient()->m_aClients[ClientId].m_RenderPrev, &GameClient()->m_aClients[ClientId].m_RenderCur, &aRenderInfo[ClientId], ClientId);
	}
	if(RenderLastId != -1 && IsPlayerInfoAvailable(RenderLastId))
	{
		const CGameClient::CClientData *pClientData = &GameClient()->m_aClients[RenderLastId];
		RenderHookCollLine(ScreenRect, &pClientData->m_RenderPrev, &pClientData->m_RenderCur, RenderLastId);
		RenderPlayer(ScreenRect, &pClientData->m_RenderPrev, &pClientData->m_RenderCur, &aRenderInfo[RenderLastId], RenderLastId);
	}

	RenderTargetShadow();
}

void CPlayers::RenderTargetShadow()
{
	if(!g_Config.m_ClPlayerSyncMaster || !g_Config.m_ClTargetShadow ||
		g_Config.m_ClPlayerSyncName[0] == '\0')
		return;

	int TargetId = -1;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		const CGameClient::CClientData &ClientData = GameClient()->m_aClients[i];
		if(!ClientData.m_Active || i == GameClient()->m_Snap.m_LocalClientId)
			continue;
		if(str_comp_nocase(ClientData.m_aName, g_Config.m_ClPlayerSyncName) != 0)
			continue;
		TargetId = i;
		break;
	}
	if(TargetId < 0 || !GameClient()->m_Snap.m_aCharacters[TargetId].m_Active)
		return;

	struct CShadowSample
	{
		int m_Tick;
		vec2 m_Pos;
		vec2 m_Dir;
		int m_Emote;
	};
	const int MaxSamples = 256;
	static CShadowSample s_aSamples[MaxSamples];
	static bool s_Init = false;
	static int s_Next = 0;
	static int s_LastTick = -1;
	if(!s_Init)
	{
		for(int i = 0; i < MaxSamples; i++)
			s_aSamples[i].m_Tick = -1;
		s_Init = true;
	}

	const int Now = Client()->GameTick(0);
	if(s_LastTick != Now)
	{
		s_LastTick = Now;
		const CNetObj_Character &Cur = GameClient()->m_Snap.m_aCharacters[TargetId].m_Cur;
		CShadowSample &Sample = s_aSamples[s_Next];
		Sample.m_Tick = Now;
		Sample.m_Pos = vec2(Cur.m_X, Cur.m_Y);
		Sample.m_Dir = vec2(Cur.m_Direction, 0.0f);
		Sample.m_Emote = Cur.m_Emote;
		s_Next = (s_Next + 1) % MaxSamples;
	}

	// 回放 1 秒前的那一帧
	const int WantTick = Now - std::max(1, Client()->GameTickSpeed());
	const CShadowSample *pSample = nullptr;
	for(int i = 0; i < MaxSamples; i++)
	{
		if(s_aSamples[i].m_Tick == WantTick)
		{
			pSample = &s_aSamples[i];
			break;
		}
	}
	if(pSample == nullptr)
		return;

	CTeeRenderInfo Info = GameClient()->m_aClients[TargetId].m_RenderInfo;
	CAnimState State;
	State.Set(&g_pData->m_aAnimations[ANIM_BASE], 0.0f);
	State.Add(&g_pData->m_aAnimations[ANIM_WALK], 0.0f, 1.0f);
	RenderTools()->RenderTee(&State, &Info, pSample->m_Emote, pSample->m_Dir, pSample->m_Pos, 0.4f);
}

void CPlayers::CreateNinjaTeeRenderInfo()
{
	CTeeRenderInfo NinjaTeeRenderInfo;
	NinjaTeeRenderInfo.m_Size = 64.0f;
	CSkinDescriptor NinjaSkinDescriptor;
	NinjaSkinDescriptor.m_Flags |= CSkinDescriptor::FLAG_SIX;
	str_copy(NinjaSkinDescriptor.m_aSkinName, "x_ninja");
	m_pNinjaTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(NinjaTeeRenderInfo, NinjaSkinDescriptor);
}

void CPlayers::CreateSpectatorTeeRenderInfo()
{
	CTeeRenderInfo SpectatorTeeRenderInfo;
	SpectatorTeeRenderInfo.m_Size = 64.0f;
	CSkinDescriptor SpectatorSkinDescriptor;
	SpectatorSkinDescriptor.m_Flags |= CSkinDescriptor::FLAG_SIX;
	str_copy(SpectatorSkinDescriptor.m_aSkinName, "x_spec");
	m_pSpectatorTeeRenderInfo = GameClient()->CreateManagedTeeRenderInfo(SpectatorTeeRenderInfo, SpectatorSkinDescriptor);
}

void CPlayers::OnInit()
{
	m_WeaponEmoteQuadContainerIndex = Graphics()->CreateQuadContainer(false);

	Graphics()->SetColor(1.f, 1.f, 1.f, 1.f);

	for(int i = 0; i < NUM_WEAPONS; ++i)
	{
		float ScaleX, ScaleY;
		Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[i].m_pSpriteBody, ScaleX, ScaleY);
		Graphics()->QuadsSetSubset(0, 0, 1, 1);
		Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleX, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleY);
		Graphics()->QuadsSetSubset(0, 1, 1, 0);
		Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleX, g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleY);
	}
	float ScaleX, ScaleY;

	// at the end the hand
	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, 20.f);
	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, 20.f);

	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, -12.f, -8.f, 24.f, 16.f);
	Graphics()->QuadsSetSubset(0, 0, 1, 1);
	Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, -12.f, -8.f, 24.f, 16.f);

	for(int i = 0; i < NUM_EMOTICONS; ++i)
	{
		Graphics()->QuadsSetSubset(0, 0, 1, 1);
		Graphics()->QuadContainerAddSprite(m_WeaponEmoteQuadContainerIndex, 64.f);
	}
	Graphics()->QuadContainerUpload(m_WeaponEmoteQuadContainerIndex);

	for(int i = 0; i < NUM_WEAPONS; ++i)
	{
		m_aWeaponSpriteMuzzleQuadContainerIndex[i] = Graphics()->CreateQuadContainer(false);
		for(int n = 0; n < g_pData->m_Weapons.m_aId[i].m_NumSpriteMuzzles; ++n)
		{
			if(g_pData->m_Weapons.m_aId[i].m_aSpriteMuzzles[n])
			{
				if(i == WEAPON_GUN || i == WEAPON_SHOTGUN)
				{
					// TODO: hardcoded for now to get the same particle size as before
					Graphics()->GetSpriteScaleImpl(96, 64, ScaleX, ScaleY);
				}
				else
				{
					Graphics()->GetSpriteScale(g_pData->m_Weapons.m_aId[i].m_aSpriteMuzzles[n], ScaleX, ScaleY);
				}
			}

			float SWidth = (g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleX) * (4.0f / 3.0f);
			float SHeight = g_pData->m_Weapons.m_aId[i].m_VisualSize * ScaleY;

			Graphics()->QuadsSetSubset(0, 0, 1, 1);
			if(WEAPON_NINJA == i)
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], 160.f * ScaleX, 160.f * ScaleY);
			else
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], SWidth, SHeight);

			Graphics()->QuadsSetSubset(0, 1, 1, 0);
			if(WEAPON_NINJA == i)
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], 160.f * ScaleX, 160.f * ScaleY);
			else
				Graphics()->QuadContainerAddSprite(m_aWeaponSpriteMuzzleQuadContainerIndex[i], SWidth, SHeight);
		}
		Graphics()->QuadContainerUpload(m_aWeaponSpriteMuzzleQuadContainerIndex[i]);
	}

	Graphics()->QuadsSetSubset(0.f, 0.f, 1.f, 1.f);
	Graphics()->QuadsSetRotation(0.f);

	CreateNinjaTeeRenderInfo();
	CreateSpectatorTeeRenderInfo();
}
