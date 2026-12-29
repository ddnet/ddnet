#ifndef ANTIBOT_ANTIBOT_DATA_H
#define ANTIBOT_ANTIBOT_DATA_H

#include <base/vmath.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

enum
{
	ANTIBOT_ABI_VERSION = 13,

	ANTIBOT_MSGFLAG_NONVITAL = 1,
	ANTIBOT_MSGFLAG_FLUSH = 2,

	ANTIBOT_MAX_CLIENTS = 128,

	ANTIBOT_CLIENTSTATE_EMPTY = 0,

	ANTIBOT_DNSBL_NONE = 0,
	ANTIBOT_DNSBL_PENDING = 1,
	ANTIBOT_DNSBL_BLACKLISTED = 2,
	ANTIBOT_DNSBL_WHITELISTED = 3,
};

template<typename T>
struct CAntibotPointer
{
	const void *m_pBase;
	size_t m_ClientStride;
	int m_NumSteps;
	size_t m_aOffsets[2];

	const T *Resolve(int ClientId) const
	{
		if(ClientId < 0 || ClientId >= ANTIBOT_MAX_CLIENTS)
		{
			return nullptr;
		}
		const char *pLocation = static_cast<const char *>(m_pBase) + ClientId * m_ClientStride;
		for(int Step = 0; Step < m_NumSteps; Step++)
		{
			const char *pObject;
			std::memcpy(&pObject, pLocation, sizeof(pObject));
			if(!pObject)
			{
				return nullptr;
			}
			pLocation = pObject + m_aOffsets[Step];
		}
		return reinterpret_cast<const T *>(pLocation);
	}

	T Value(int ClientId, T Default) const
	{
		const T *pValue = Resolve(ClientId);
		return pValue ? *pValue : Default;
	}
};

struct CAntibotMapData
{
	int m_Width;
	int m_Height;
	unsigned char *m_pTiles;
};

struct CAntibotPlayerData
{
	CAntibotPointer<int> m_State;
	CAntibotPointer<char> m_Address;
	CAntibotPointer<bool> m_Sixup;
	CAntibotPointer<int> m_DnsblState;
	CAntibotPointer<char> m_RoleName;
};

struct CAntibotInputData
{
	int m_Direction = 0;
	int m_TargetX = -1;
	int m_TargetY = -1;
	int m_Jump = -1;
	int m_Fire = -1;
	int m_Hook = -1;
	int m_PlayerFlags = -1;
	int m_WantedWeapon = -1;
	int m_NextWeapon = -1;
	int m_PrevWeapon = -1;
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
	CAntibotPointer<char> m_Name;
	CAntibotPointer<int> m_Team;
	CAntibotPointer<int> m_Paused;
	CAntibotPointer<int64_t> m_ForcePauseTime;

	CAntibotPointer<bool> m_Alive;
	CAntibotPointer<CAntibotInputData> m_aLatestInputs[3];
	CAntibotPointer<vec2> m_Pos;
	CAntibotPointer<vec2> m_Vel;
	CAntibotPointer<int> m_Angle;
	CAntibotPointer<int> m_HookedPlayer;
	CAntibotPointer<int> m_SpawnTick;
	CAntibotPointer<int> m_WeaponChangeTick;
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

class CAntibotPlayer
{
	const CAntibotPlayerData *m_pData;
	int m_ClientId;

	template<typename T>
	T Value(const CAntibotPointer<T> &Pointer, T Default) const
	{
		return Connected() ? *Pointer.Resolve(m_ClientId) : Default;
	}

public:
	CAntibotPlayer(const CAntibotPlayerData *pData, int ClientId) :
		m_pData(pData), m_ClientId(ClientId) {}

	bool Connected() const { return m_pData->m_State.Value(m_ClientId, ANTIBOT_CLIENTSTATE_EMPTY) != ANTIBOT_CLIENTSTATE_EMPTY; }
	const char *Address() const { return Connected() ? m_pData->m_Address.Resolve(m_ClientId) : ""; }
	bool Sixup() const { return Value(m_pData->m_Sixup, false); }
	bool DnsblNone() const { return Value(m_pData->m_DnsblState, -1) == ANTIBOT_DNSBL_NONE; }
	bool DnsblPending() const { return Value(m_pData->m_DnsblState, -1) == ANTIBOT_DNSBL_PENDING; }
	bool DnsblBlacklisted() const { return Value(m_pData->m_DnsblState, -1) == ANTIBOT_DNSBL_BLACKLISTED; }
	// Name of the rcon role, for example "admin". Empty if not logged in.
	const char *RoleName() const
	{
		const char *pRoleName = m_pData->m_RoleName.Resolve(m_ClientId);
		return pRoleName ? pRoleName : "";
	}
};

class CAntibotCharacter
{
	const CAntibotCharacterData *m_pData;
	int m_ClientId;

	template<typename T>
	T Value(const CAntibotPointer<T> &Pointer, T Default) const
	{
		return Alive() ? *Pointer.Resolve(m_ClientId) : Default;
	}

public:
	CAntibotCharacter(const CAntibotCharacterData *pData, int ClientId) :
		m_pData(pData), m_ClientId(ClientId) {}

	const char *Name() const
	{
		const char *pName = m_pData->m_Name.Resolve(m_ClientId);
		return pName ? pName : "";
	}
	bool Alive() const { return m_pData->m_Alive.Value(m_ClientId, false); }
	bool Pause() const { return m_pData->m_Paused.Value(m_ClientId, 0) != 0 || m_pData->m_ForcePauseTime.Value(m_ClientId, 0) != 0; }
	int Team() const { return m_pData->m_Team.Value(m_ClientId, -1); }
	CAntibotInputData LatestInput(int Age) const { return Value(m_pData->m_aLatestInputs[Age], CAntibotInputData()); }
	vec2 Pos() const { return Value(m_pData->m_Pos, vec2(-1, -1)); }
	vec2 Vel() const { return Value(m_pData->m_Vel, vec2(0, 0)); }
	int Angle() const { return Value(m_pData->m_Angle, -1); }
	int HookedPlayer() const { return Value(m_pData->m_HookedPlayer, -1); }
	int SpawnTick() const { return Value(m_pData->m_SpawnTick, -1); }
	int WeaponChangeTick() const { return Value(m_pData->m_WeaponChangeTick, -1); }
};

struct CAntibotRoundData
{
	const int *m_pTick;
	CAntibotPlayerData m_Players;
	CAntibotCharacterData m_Characters;
	CAntibotMapData m_Map;

	int Tick() const { return *m_pTick; }
	CAntibotPlayer Player(int ClientId) const { return CAntibotPlayer(&m_Players, ClientId); }
	CAntibotCharacter Character(int ClientId) const { return CAntibotCharacter(&m_Characters, ClientId); }
};

#endif // ANTIBOT_ANTIBOT_DATA_H
