#ifndef ANTIBOT_ANTIBOT_DATA_H
#define ANTIBOT_ANTIBOT_DATA_H

#include <base/vmath.h>

enum
{
	ANTIBOT_ABI_VERSION = 13,

	ANTIBOT_MSGFLAG_NONVITAL = 1,
	ANTIBOT_MSGFLAG_FLUSH = 2,

	ANTIBOT_MAX_CLIENTS = 128,
};

struct CAntibotMapData
{
	int m_Width;
	int m_Height;
	unsigned char *m_pTiles;
};

struct CAntibotPlayerData
{
	char m_aAddress[64];
	bool m_Sixup;
	bool m_DnsblNone;
	bool m_DnsblPending;
	bool m_DnsblBlacklisted;
	bool m_Authed;
};

struct CAntibotInputData
{
	int m_Direction;
	int m_TargetX;
	int m_TargetY;
	int m_Jump;
	int m_Fire;
	int m_Hook;
	int m_PlayerFlags;
	int m_WantedWeapon;
	int m_NextWeapon;
	int m_PrevWeapon;
};

// Defined by the network protocol, unlikely to change.
//enum
//{
//	TEAM_SPECTATORS=-1,
//	TEAM_RED=0,
//	TEAM_BLUE=1,
//};

struct CAntibotCharacterData
{
	char m_aName[16];
	CAntibotInputData m_aLatestInputs[3];

	bool m_Alive;
	bool m_Pause;
	int m_Team;

	vec2 m_Pos;
	vec2 m_Vel;
	int m_Angle;
	int m_HookedPlayer;
	int m_SpawnTick;
	int m_WeaponChangeTick;
};

struct CAntibotVersion
{
	int m_AbiVersion;
	int m_Size;

	int m_SizeData;
	int m_SizePlayerData;
	int m_SizeCharacterData;
	int m_SizeInputData;
	int m_SizeMapData;
	int m_SizeRoundData;
};

#define ANTIBOT_VERSION \
	{ \
		ANTIBOT_ABI_VERSION, \
		sizeof(CAntibotVersion), \
		sizeof(CAntibotData), \
		sizeof(CAntibotPlayerData), \
		sizeof(CAntibotCharacterData), \
		sizeof(CAntibotInputData), \
		sizeof(CAntibotMapData), \
		sizeof(CAntibotRoundData), \
	}

struct CAntibotData
{
	CAntibotVersion m_Version;

	int64_t m_Now;
	int64_t m_Freq;
	void (*m_pfnKick)(int ClientId, const char *pMessage, void *pUser);
	void (*m_pfnLog)(const char *pMessage, void *pUser);
	void (*m_pfnReport)(int ClientId, const char *pMessage, void *pUser);
	void (*m_pfnSend)(int ClientId, const void *pData, int DataSize, int Flags, void *pUser);
	void (*m_pfnTeehistorian)(const void *pData, int DataSize, void *pUser);
	void *m_pUser;
};
struct CAntibotRoundData
{
	int m_Tick;
	CAntibotPlayerData m_aPlayers[ANTIBOT_MAX_CLIENTS];
	CAntibotCharacterData m_aCharacters[ANTIBOT_MAX_CLIENTS];
	CAntibotMapData m_Map;
};

struct CAntibotCallbacks
{
	// Must stay the first member, it is checked before anything else is used.
	int m_AbiVersion = ANTIBOT_ABI_VERSION;

	void (*m_pfnInit)(CAntibotData *pCallbackData) = [](CAntibotData *) {};
	void (*m_pfnRoundStart)(CAntibotRoundData *pRoundData) = [](CAntibotRoundData *) {};
	// Called instead of `m_pfnRoundStart` if the module is loaded during a
	// round. `pRoundData` is already filled: Connected clients have an
	// address, clients with a player have a name.
	void (*m_pfnReload)(CAntibotRoundData *pRoundData) = [](CAntibotRoundData *) {};
	void (*m_pfnRoundEnd)() = []() {};
	void (*m_pfnUpdateData)() = []() {};
	void (*m_pfnDestroy)() = []() {};
	// The ClientId can be -1 when the command comes from a config file
	// or from a econ/fifo connection
	void (*m_pfnConsoleCommand)(int ClientId, const char *pCommand) = [](int, const char *) {};
	void (*m_pfnOnPlayerInit)(int ClientId) = [](int) {};
	void (*m_pfnOnPlayerDestroy)(int ClientId) = [](int) {};
	void (*m_pfnOnSpawn)(int ClientId) = [](int) {};
	void (*m_pfnOnHammerFireReloading)(int ClientId) = [](int) {};
	void (*m_pfnOnHammerFire)(int ClientId) = [](int) {};
	void (*m_pfnOnHammerHit)(int ClientId, int TargetId) = [](int, int) {};
	void (*m_pfnOnDirectInput)(int ClientId) = [](int) {};
	void (*m_pfnOnCharacterTick)(int ClientId) = [](int) {};
	void (*m_pfnOnHookAttach)(int ClientId, bool Player) = [](int, bool) {};
	void (*m_pfnOnEngineTick)() = []() {};
	void (*m_pfnOnEngineClientJoin)(int ClientId) = [](int) {};
	void (*m_pfnOnEngineClientDrop)(int ClientId, const char *pReason) = [](int, const char *) {};
	// Returns true if the message shouldn't be processed by the server.
	bool (*m_pfnOnEngineClientMessage)(int ClientId, const void *pData, int Size, int Flags) = [](int, const void *, int, int) { return false; };
	bool (*m_pfnOnEngineServerMessage)(int ClientId, const void *pData, int Size, int Flags) = [](int, const void *, int, int) { return false; };
	// Returns true if the server should simulate receiving a client message.
	bool (*m_pfnOnEngineSimulateClientMessage)(int *pClientId, void *pBuffer, int BufferSize, int *pOutSize, int *pFlags) = [](int *, void *, int, int *, int *) { return false; };
};

#endif // ANTIBOT_ANTIBOT_DATA_H
