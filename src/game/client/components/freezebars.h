#ifndef GAME_CLIENT_COMPONENTS_FREEZEBARS_H
#define GAME_CLIENT_COMPONENTS_FREEZEBARS_H
#include <game/client/component.h>

class CFreezeBars : public CComponent
{
	void RenderFreezeBar(int ClientId);
	void RenderFreezeBarPos(float x, float y, float Width, float Height, float Progress, float Alpha = 1.0f);
	bool IsPlayerInfoAvailable(int ClientId) const;

public:
	void RenderFreezeBar(vec2 Position, int Tick, int FreezeStart, int FreezeEnd, bool InFreeze, bool OtherTeam);
	int Sizeof() const override { return sizeof(*this); }
	void OnRender() override;
};

#endif
