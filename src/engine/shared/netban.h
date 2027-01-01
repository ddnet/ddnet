#ifndef ENGINE_SHARED_NETBAN_H
#define ENGINE_SHARED_NETBAN_H

#include <base/bytes.h>
#include <base/mem.h>
#include <base/net.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/console.h>

#include <cstdint>
#include <tuple>
#include <vector>

inline int NetComp(const NETADDR *pAddr1, const NETADDR *pAddr2)
{
	return mem_comp(pAddr1, pAddr2, pAddr1->type == NETTYPE_IPV4 ? 8 : 20);
}

class CNetRange
{
public:
	NETADDR m_LB;
	NETADDR m_UB;

	bool IsValid() const { return m_LB.type == m_UB.type && NetComp(&m_LB, &m_UB) < 0; }
};

inline int NetComp(const CNetRange *pRange1, const CNetRange *pRange2)
{
	return NetComp(&pRange1->m_LB, &pRange2->m_LB) || NetComp(&pRange1->m_UB, &pRange2->m_UB);
}

class CNetBan
{
protected:
	bool NetMatch(const NETADDR *pAddr1, const NETADDR *pAddr2) const
	{
		return NetComp(pAddr1, pAddr2) == 0;
	}

	bool NetMatch(const CNetRange *pRange, const NETADDR *pAddr, int Start, int Length) const
	{
		return pRange->m_LB.type == pAddr->type && (Start == 0 || mem_comp(&pRange->m_LB.ip[0], &pAddr->ip[0], Start) == 0) &&
		       mem_comp(&pRange->m_LB.ip[Start], &pAddr->ip[Start], Length - Start) <= 0 && mem_comp(&pRange->m_UB.ip[Start], &pAddr->ip[Start], Length - Start) >= 0;
	}

	bool NetMatch(const CNetRange *pRange, const NETADDR *pAddr) const
	{
		return NetMatch(pRange, pAddr, 0, pRange->m_LB.type == NETTYPE_IPV4 ? 4 : 16);
	}

	static CNetRange NetRange(const NETADDR *pAddr) { return {*pAddr, *pAddr}; }
	static CNetRange NetRange(const CNetRange *pRange) { return *pRange; }

	static const char *NetToString(const NETADDR *pData, char *pBuffer, unsigned BufferSize)
	{
		char aAddrStr[NETADDR_MAXSTRSIZE];
		net_addr_str(pData, aAddrStr, sizeof(aAddrStr), false);
		str_format(pBuffer, BufferSize, "<{'%s'}>", aAddrStr);
		return pBuffer;
	}

	static const char *NetToString(const CNetRange *pData, char *pBuffer, unsigned BufferSize)
	{
		char aAddrStr1[NETADDR_MAXSTRSIZE], aAddrStr2[NETADDR_MAXSTRSIZE];
		net_addr_str(&pData->m_LB, aAddrStr1, sizeof(aAddrStr1), false);
		net_addr_str(&pData->m_UB, aAddrStr2, sizeof(aAddrStr2), false);
		str_format(pBuffer, BufferSize, "<{'%s' - '%s'}>", aAddrStr1, aAddrStr2);
		return pBuffer;
	}

	struct CBanInfo
	{
		enum
		{
			EXPIRES_NEVER = -1,
			REASON_LENGTH = 128,
		};
		int64_t m_Expires;
		char m_aReason[REASON_LENGTH];
		bool m_VerbatimReason;
	};

	template<class T>
	struct CBan
	{
		T m_Data;
		CBanInfo m_Info;

		// used list
		CBan *m_pNext;
		CBan *m_pPrev;
	};

	template<class T>
	class CBanPool
	{
	public:
		typedef T CDataType;

		~CBanPool() { Reset(); }

		CBan<CDataType> *Add(const CDataType *pData, const CBanInfo *pInfo);
		int Remove(CBan<CDataType> *pBan);
		void Update(CBan<CDataType> *pBan, const CBanInfo *pInfo);
		void RemoveExpired(int64_t Now);
		void Reset();

		int Num() const { return m_vIndex.size(); }

		CBan<CDataType> *First() const { return m_pFirstUsed; }
		CBan<CDataType> *Find(const CDataType *pData) const
		{
			const CNetRange Range = NetRange(pData);
			const CKey Key = MakeKey(&Range.m_LB);
			for(size_t i = UpperBound(Key); i > 0 && m_vLowerBounds[i - 1] == Key; --i)
			{
				if(NetComp(&m_vIndex[i - 1].m_pBan->m_Data, pData) == 0)
					return m_vIndex[i - 1].m_pBan;
			}
			return nullptr;
		}
		CBan<CDataType> *FindMatch(const NETADDR *pAddr) const
		{
			const CKey Key = MakeKey(pAddr);
			const size_t End = UpperBound(Key);
			if(End == 0)
				return nullptr;
			const CIndexEntry &Last = m_vIndex[End - 1];
			if(Last.m_UpperBound >= Key)
				return Last.m_pBan;
			const CIndexEntry &Furthest = m_vIndex[End - 1 - Last.m_FurthestOffset];
			return Furthest.m_UpperBound >= Key ? Furthest.m_pBan : nullptr;
		}
		CBan<CDataType> *Get(int Index) const;

	private:
		typedef std::tuple<unsigned, uint64_t, uint64_t> CKey;

		struct CIndexEntry
		{
			CBan<CDataType> *m_pBan;
			CKey m_UpperBound;
			size_t m_FurthestOffset;
		};

		std::vector<CKey> m_vLowerBounds;
		std::vector<CIndexEntry> m_vIndex;

		CBan<CDataType> *m_pFirstUsed = nullptr;

		void InsertUsed(CBan<CDataType> *pBan);
		void UpdateFurthest(size_t Start, size_t LastChanged);

		static CKey MakeKey(const NETADDR *pAddr)
		{
			const auto Word = [pAddr](int Index) -> uint64_t { return bytes_be_to_uint(&pAddr->ip[Index * 4]); };
			if(pAddr->type == NETTYPE_IPV4)
				return {pAddr->type, Word(0), 0};
			return {pAddr->type, Word(0) << 32 | Word(1), Word(2) << 32 | Word(3)};
		}

		size_t UpperBound(const CKey &Key) const
		{
			size_t Start = 0;
			for(size_t Size = m_vLowerBounds.size(); Size > 0; Size /= 2)
			{
				const size_t Half = (Size + 1) / 2;
				Start += Half * (m_vLowerBounds[Start + Half - 1] <= Key);
			}
			return Start;
		}
	};

	typedef CBanPool<NETADDR> CBanAddrPool;
	typedef CBanPool<CNetRange> CBanRangePool;
	typedef CBan<NETADDR> CBanAddr;
	typedef CBan<CNetRange> CBanRange;

	template<class T>
	void MakeBanInfo(const CBan<T> *pBan, char *pBuf, unsigned BuffSize, int Type) const;
	template<class T>
	int Ban(T *pBanPool, const typename T::CDataType *pData, int Seconds, const char *pReason, bool VerbatimReason);
	template<class T>
	int Unban(T *pBanPool, const typename T::CDataType *pData);

	class IStorage *m_pStorage;
	CBanAddrPool m_BanAddrPool;
	CBanRangePool m_BanRangePool;
	NETADDR m_LocalhostIpV4, m_LocalhostIpV6;

public:
	enum
	{
		MSGTYPE_PLAYER = 0,
		MSGTYPE_LIST,
		MSGTYPE_BANADD,
		MSGTYPE_BANREM,
	};

	class IStorage *Storage() const { return m_pStorage; }

	virtual ~CNetBan() = default;
	void Init(class IConsole *pConsole, class IStorage *pStorage);
	void Update();

	virtual int BanAddr(const NETADDR *pAddr, int Seconds, const char *pReason, bool VerbatimReason);
	virtual int BanRange(const CNetRange *pRange, int Seconds, const char *pReason);
	int UnbanByAddr(const NETADDR *pAddr);
	int UnbanByRange(const CNetRange *pRange);
	int UnbanByIndex(int Index);
	void UnbanAll();
	bool IsBanned(const NETADDR *pOrigAddr, char *pBuf, unsigned BufferSize) const;

	static void ConBanRange(class IConsole::IResult *pResult, void *pUser);
	static void ConUnban(class IConsole::IResult *pResult, void *pUser);
	static void ConUnbanRange(class IConsole::IResult *pResult, void *pUser);
	static void ConUnbanAll(class IConsole::IResult *pResult, void *pUser);
	static void ConBans(class IConsole::IResult *pResult, void *pUser);
	static void ConBansFind(class IConsole::IResult *pResult, void *pUser);
	static void ConBansSave(class IConsole::IResult *pResult, void *pUser);
};

template<class T>
void CNetBan::MakeBanInfo(const CBan<T> *pBan, char *pBuf, unsigned BuffSize, int Type) const
{
	if(pBan == nullptr || pBuf == nullptr)
	{
		if(BuffSize > 0)
			pBuf[0] = 0;
		return;
	}

	// build type based part
	char aBuf[256];
	if(Type == MSGTYPE_PLAYER)
	{
		str_copy(aBuf, "You have been banned");
	}
	else
	{
		char aTemp[256];
		switch(Type)
		{
		case MSGTYPE_LIST:
			str_format(aBuf, sizeof(aBuf), "%s banned", NetToString(&pBan->m_Data, aTemp, sizeof(aTemp)));
			break;
		case MSGTYPE_BANADD:
			str_format(aBuf, sizeof(aBuf), "banned %s", NetToString(&pBan->m_Data, aTemp, sizeof(aTemp)));
			break;
		case MSGTYPE_BANREM:
			str_format(aBuf, sizeof(aBuf), "unbanned %s", NetToString(&pBan->m_Data, aTemp, sizeof(aTemp)));
			break;
		default:
			aBuf[0] = 0;
		}
	}

	// add info part
	if(!pBan->m_Info.m_VerbatimReason && pBan->m_Info.m_Expires != CBanInfo::EXPIRES_NEVER)
	{
		int Mins = ((pBan->m_Info.m_Expires - time_timestamp()) + 59) / 60;
		if(Mins <= 1)
			str_format(pBuf, BuffSize, "%s for 1 minute (%s)", aBuf, pBan->m_Info.m_aReason);
		else
			str_format(pBuf, BuffSize, "%s for %d minutes (%s)", aBuf, Mins, pBan->m_Info.m_aReason);
	}
	else
	{
		str_format(pBuf, BuffSize, "%s (%s)", aBuf, pBan->m_Info.m_aReason);
	}
}

#endif
