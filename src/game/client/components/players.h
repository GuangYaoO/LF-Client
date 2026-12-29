/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_PLAYERS_H
#define GAME_CLIENT_COMPONENTS_PLAYERS_H
#include <generated/protocol.h>

#include <game/client/component.h>
#include <game/client/render.h>

class CPlayers : public CComponent
{
	friend class CGhost;

	void RenderHand6(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha);
	void RenderHand7(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha);

	void RenderHand(const CTeeRenderInfo *pInfo, vec2 CenterPos, vec2 Dir, float AngleOffset, vec2 PostRotOffset, float Alpha);
	void RenderPlayer(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		const CTeeRenderInfo *pRenderInfo,
		int ClientId,
		float Intra = 0.f);
	void RenderTargetShadow();

	void RenderHook(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		const CTeeRenderInfo *pRenderInfo,
		int ClientId,
		float Intra = 0.f);
	void RenderHookCollLine(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		int ClientId);
	bool IsPlayerInfoAvailable(int ClientId) const;

	int m_WeaponEmoteQuadContainerIndex;
	int m_aWeaponSpriteMuzzleQuadContainerIndex[NUM_WEAPONS];

	void CreateNinjaTeeRenderInfo();
	void CreateSpectatorTeeRenderInfo();

	// 本地 tee 的运动拖尾（世界坐标历史）
	static constexpr int TRAIL_MAX_POINTS = 160;   // 点数上限决定拖尾最长能到多少（×TRAIL_MIN_STEP）
	static constexpr float TRAIL_LIFETIME = 0.8f;  // 每个点的寿命（秒）
	static constexpr float TRAIL_MIN_STEP = 3.0f;   // 移动多少才插新点
	static constexpr float TRAIL_BREAK_DIST = 160.0f; // 超过这个距离视为瞬移，直接断开
	static constexpr float TRAIL_WIDTH = 22.0f;     // 头部宽度
	vec2 m_aTrailPos[TRAIL_MAX_POINTS] = {};
	vec2 m_aTrailNormal[TRAIL_MAX_POINTS] = {};     // 每个点的法线（拐角平滑用）
	float m_aTrailAge[TRAIL_MAX_POINTS] = {};
	float m_TrailWidthScale = 1.0f;   // 停止淡出用的平滑缩放（避免重新移动时突然变粗）
	int m_TrailCount = 0;
	void RenderLocalTrail();
	void RenderStyledTrail(const vec2 *pPos, const vec2 *pNormal, const float *pAge, int Count, float Width, float Strength);

	// 「流星」拖尾的独立状态：轨迹点按世界坐标锚定，停下时冻结形状、只淡出透明度。
	static constexpr int METEOR_MAX_POINTS = 164;
	static constexpr float METEOR_STEP = 3.0f;
	struct SMeteorStar
	{
		int m_OwnerId;
		float m_Lateral; // 相对丝带局部半宽的横向位置 [-1,1]
		float m_Size;    // 半径相对 show_trail_width 的比例
		float m_Tilt;    // 固定倾角（不做闪烁/摇摆）
		float m_Alpha;   // 星星自身的中心不透明度
	};
	vec2 m_aMeteorPos[METEOR_MAX_POINTS] = {};
	int m_aMeteorId[METEOR_MAX_POINTS] = {};
	SMeteorStar m_aMeteorStars[64] = {};
	int m_MeteorStarCount = 0;
	int m_MeteorCount = 0;
	int m_MeteorHeadId = 0;
	int m_MeteorNextId = 0;
	int m_MeteorBigCountdown = 0;
	float m_MeteorSinceSample = 0.0f;
	float m_MeteorFade = 1.0f;
	bool m_MeteorFading = false;
	vec2 m_MeteorLastPos = vec2(0.0f, 0.0f);
	void ResetMeteorTrail();
	void RenderMeteorTrail(vec2 Cur);

public:

	std::shared_ptr<CManagedTeeRenderInfo> m_pNinjaTeeRenderInfo;
	std::shared_ptr<CManagedTeeRenderInfo> m_pSpectatorTeeRenderInfo;

public:
	float GetPlayerTargetAngle(
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		int ClientId,
		float Intra = 0.0f);

	int Sizeof() const override { return sizeof(*this); }
	void OnInit() override;
	void OnRender() override;

	const std::shared_ptr<CManagedTeeRenderInfo> &NinjaTeeRenderInfo() const { return m_pNinjaTeeRenderInfo; }
	const std::shared_ptr<CManagedTeeRenderInfo> &SpectatorTeeRenderInfo() const { return m_pSpectatorTeeRenderInfo; }
};

#endif
