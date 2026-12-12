/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef GAME_CLIENT_COMPONENTS_PLAYERS_H
#define GAME_CLIENT_COMPONENTS_PLAYERS_H
#include <generated/protocol.h>

#include <game/client/component.h>
#include <game/client/render.h>

#include <functional>

class CCollision;
class CTuningParams;

class CPlayers : public CComponent
{
	friend class CGhost;
	struct CRecordedTee
	{
		float m_AttackTime;
		bool m_Inactive;
	};

	void RenderHand6(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha);
	void RenderHand7(const CTeeRenderInfo *pInfo, vec2 HandPos, float HandAngle, float Alpha);

	void RenderHand(const CTeeRenderInfo *pInfo, vec2 CenterPos, vec2 Dir, float AngleOffset, vec2 PostRotOffset, float Alpha);
	void RenderPlayer(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		const CTeeRenderInfo *pRenderInfo,
		int ClientId,
		float Intra = 0.0f,
		const CRecordedTee *pRecording = nullptr);
	void RenderHook(
		const CScreenRect &ScreenRect,
		const CNetObj_Character *pPrevChar,
		const CNetObj_Character *pPlayerChar,
		const CTeeRenderInfo *pRenderInfo,
		int ClientId,
		float Intra = 0.f);
	void DrawHook(const CScreenRect &ScreenRect, const CTeeRenderInfo &RenderInfo, vec2 Position, vec2 HookPos, ColorRGBA ChainColor, ColorRGBA HandColor);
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

	std::shared_ptr<CManagedTeeRenderInfo> m_pNinjaTeeRenderInfo;
	std::shared_ptr<CManagedTeeRenderInfo> m_pSpectatorTeeRenderInfo;

public:
	struct CHookCollLine
	{
		vec2 m_Position;
		vec2 m_Direction;
		float m_Zoom;
		float m_Alpha;
		int m_TickSpeed;
		bool m_Local;
		bool m_Aim;
	};
	using FHookIntersection = std::function<int(vec2, vec2, vec2 &, vec2 *)>;
	void RenderHookCollLine(const CScreenRect &ScreenRect, const CCollision &MapCollision, const CTuningParams &Tuning,
		const CHookCollLine &Line, const FHookIntersection &IntersectCharacter);

	void RenderRecordedTee(const CScreenRect &ScreenRect, const CNetObj_Character &Previous, const CNetObj_Character &Current,
		const CTeeRenderInfo &RenderInfo, float Intra, float AttackTime, bool Inactive);
	void RenderRecordedHook(const CScreenRect &ScreenRect, const CTeeRenderInfo &RenderInfo, vec2 Position, vec2 HookPos);
	static float GetSnapshotTargetAngle(const CNetObj_Character &Previous, const CNetObj_Character &Current, float Intra, const vec2 *pPreviousTarget, const vec2 *pCurrentTarget);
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
