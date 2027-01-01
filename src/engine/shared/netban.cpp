#include "netban.h"

#include <base/io.h>
#include <base/log.h>
#include <base/math.h>

#include <engine/console.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <utility>

template<class T>
void CNetBan::CBanPool<T>::InsertUsed(CBan<T> *pBan)
{
	if(m_pFirstUsed)
	{
		for(CBan<T> *p = m_pFirstUsed;; p = p->m_pNext)
		{
			if(p->m_Info.m_Expires == CBanInfo::EXPIRES_NEVER || (pBan->m_Info.m_Expires != CBanInfo::EXPIRES_NEVER && pBan->m_Info.m_Expires <= p->m_Info.m_Expires))
			{
				// insert before
				pBan->m_pNext = p;
				pBan->m_pPrev = p->m_pPrev;
				if(p->m_pPrev)
					p->m_pPrev->m_pNext = pBan;
				else
					m_pFirstUsed = pBan;
				p->m_pPrev = pBan;
				break;
			}

			if(!p->m_pNext)
			{
				// last entry
				p->m_pNext = pBan;
				pBan->m_pPrev = p;
				pBan->m_pNext = nullptr;
				break;
			}
		}
	}
	else
	{
		m_pFirstUsed = pBan;
		pBan->m_pNext = pBan->m_pPrev = nullptr;
	}
}

template<class T>
void CNetBan::CBanPool<T>::UpdateFurthest(size_t Start, size_t LastChanged)
{
	for(size_t i = Start; i < m_vIndex.size(); ++i)
	{
		const size_t Previous = i > 0 ? m_vIndex[i - 1].m_FurthestOffset + 1 : 0;
		const size_t Offset = m_vIndex[i - Previous].m_UpperBound > m_vIndex[i].m_UpperBound ? Previous : 0;
		if(i - Offset > LastChanged && m_vIndex[i].m_FurthestOffset == Offset)
			return;
		m_vIndex[i].m_FurthestOffset = Offset;
	}
}

template<class T>
typename CNetBan::CBan<T> *CNetBan::CBanPool<T>::Add(const T *pData, const CBanInfo *pInfo)
{
	// create new ban
	CBan<T> *pBan = new CBan<T>{*pData, *pInfo, nullptr, nullptr};

	// add it to the index
	const CNetRange Range = NetRange(pData);
	const CKey LowerBound = MakeKey(&Range.m_LB);
	const size_t Index = UpperBound(LowerBound);
	m_vLowerBounds.insert(m_vLowerBounds.begin() + Index, LowerBound);
	m_vIndex.insert(m_vIndex.begin() + Index, {pBan, MakeKey(&Range.m_UB), 0});
	UpdateFurthest(Index, Index);

	// insert it into the used list
	InsertUsed(pBan);

	return pBan;
}

template<class T>
int CNetBan::CBanPool<T>::Remove(CBan<T> *pBan)
{
	if(pBan == nullptr)
		return -1;

	// remove from index
	const CNetRange Range = NetRange(&pBan->m_Data);
	size_t Index = UpperBound(MakeKey(&Range.m_LB)) - 1;
	while(m_vIndex[Index].m_pBan != pBan)
		--Index;
	m_vLowerBounds.erase(m_vLowerBounds.begin() + Index);
	m_vIndex.erase(m_vIndex.begin() + Index);
	UpdateFurthest(Index, Index);

	// remove from used list
	if(pBan->m_pNext)
		pBan->m_pNext->m_pPrev = pBan->m_pPrev;
	if(pBan->m_pPrev)
		pBan->m_pPrev->m_pNext = pBan->m_pNext;
	else
		m_pFirstUsed = pBan->m_pNext;

	delete pBan;

	return 0;
}

template<class T>
void CNetBan::CBanPool<T>::Update(CBan<CDataType> *pBan, const CBanInfo *pInfo)
{
	pBan->m_Info = *pInfo;

	// remove from used list
	if(pBan->m_pNext)
		pBan->m_pNext->m_pPrev = pBan->m_pPrev;
	if(pBan->m_pPrev)
		pBan->m_pPrev->m_pNext = pBan->m_pNext;
	else
		m_pFirstUsed = pBan->m_pNext;

	// insert it into the used list
	InsertUsed(pBan);
}

void CNetBan::UnbanAll()
{
	m_BanAddrPool.Reset();
	m_BanRangePool.Reset();
}

template<class T>
void CNetBan::CBanPool<T>::Reset()
{
	while(m_pFirstUsed)
		delete std::exchange(m_pFirstUsed, m_pFirstUsed->m_pNext);
	m_vLowerBounds.clear();
	m_vIndex.clear();
}

template<class T>
void CNetBan::CBanPool<T>::RemoveExpired(int64_t Now)
{
	const auto IsExpired = [Now](const CBan<T> *pBan) {
		return pBan->m_Info.m_Expires != CBanInfo::EXPIRES_NEVER && pBan->m_Info.m_Expires < Now;
	};
	if(!m_pFirstUsed || !IsExpired(m_pFirstUsed))
		return;

	size_t NumLeft = 0;
	for(size_t i = 0; i < m_vIndex.size(); ++i)
	{
		if(IsExpired(m_vIndex[i].m_pBan))
			continue;
		m_vLowerBounds[NumLeft] = m_vLowerBounds[i];
		m_vIndex[NumLeft] = m_vIndex[i];
		++NumLeft;
	}
	m_vLowerBounds.resize(NumLeft);
	m_vIndex.resize(NumLeft);
	UpdateFurthest(0, NumLeft);

	while(m_pFirstUsed && IsExpired(m_pFirstUsed))
	{
		char aNetStr[256];
		log_info("net_ban", "ban %s expired", NetToString(&m_pFirstUsed->m_Data, aNetStr, sizeof(aNetStr)));
		delete std::exchange(m_pFirstUsed, m_pFirstUsed->m_pNext);
	}
	if(m_pFirstUsed)
		m_pFirstUsed->m_pPrev = nullptr;
}

template<class T>
typename CNetBan::CBan<T> *CNetBan::CBanPool<T>::Get(int Index) const
{
	if(Index < 0 || Index >= Num())
		return nullptr;

	for(CNetBan::CBan<T> *pBan = m_pFirstUsed; pBan; pBan = pBan->m_pNext, --Index)
	{
		if(Index == 0)
			return pBan;
	}

	return nullptr;
}

template class CNetBan::CBanPool<NETADDR>;
template class CNetBan::CBanPool<CNetRange>;

template<class T>
int CNetBan::Ban(T *pBanPool, const typename T::CDataType *pData, int Seconds, const char *pReason, bool VerbatimReason)
{
	// do not ban localhost
	if(NetMatch(pData, &m_LocalhostIpV4) || NetMatch(pData, &m_LocalhostIpV6))
	{
		log_error("net_ban", "ban failed (localhost)");
		return -1;
	}

	int64_t Stamp = Seconds > 0 ? time_timestamp() + Seconds : static_cast<int64_t>(CBanInfo::EXPIRES_NEVER);

	// set up info
	CBanInfo Info = {0};
	Info.m_Expires = Stamp;
	Info.m_VerbatimReason = VerbatimReason;
	str_copy(Info.m_aReason, pReason);

	// check if it already exists
	CBan<typename T::CDataType> *pBan = pBanPool->Find(pData);
	if(pBan)
	{
		// adjust the ban
		pBanPool->Update(pBan, &Info);
		char aBuf[256];
		MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_LIST);
		log_info("net_ban", "%s", aBuf);
		return 1;
	}

	if(pBanPool->Num() >= g_Config.m_SvBansMax)
	{
		log_error("net_ban", "ban failed (full banlist)");
		return -1;
	}

	// add ban and print result
	pBan = pBanPool->Add(pData, &Info);
	char aBuf[256];
	MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_BANADD);
	log_info("net_ban", "%s", aBuf);
	return 0;
}

template<class T>
int CNetBan::Unban(T *pBanPool, const typename T::CDataType *pData)
{
	CBan<typename T::CDataType> *pBan = pBanPool->Find(pData);
	if(pBan)
	{
		char aBuf[256];
		MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_BANREM);
		pBanPool->Remove(pBan);
		log_info("net_ban", "%s", aBuf);
		return 0;
	}

	log_error("net_ban", "unban failed (invalid entry)");
	return -1;
}

void CNetBan::Init(IConsole *pConsole, IStorage *pStorage)
{
	m_pStorage = pStorage;
	m_BanAddrPool.Reset();
	m_BanRangePool.Reset();

	net_host_lookup("localhost", &m_LocalhostIpV4, NETTYPE_IPV4);
	net_host_lookup("localhost", &m_LocalhostIpV6, NETTYPE_IPV6);

	pConsole->Register("ban_range", "s[first ip] s[last ip] ?i[minutes] r[reason]", CFGFLAG_SERVER | CFGFLAG_STORE, ConBanRange, this, "Ban ip range for x minutes for any reason");
	pConsole->Register("unban", "s[ip|entry]", CFGFLAG_SERVER | CFGFLAG_STORE, ConUnban, this, "Unban ip/banlist entry");
	pConsole->Register("unban_range", "s[first ip] s[last ip]", CFGFLAG_SERVER | CFGFLAG_STORE, ConUnbanRange, this, "Unban ip range");
	pConsole->Register("unban_all", "", CFGFLAG_SERVER | CFGFLAG_STORE, ConUnbanAll, this, "Unban all entries");
	pConsole->Register("bans", "?i[page]", CFGFLAG_SERVER, ConBans, this, "Show banlist (page 1 by default, 20 entries per page)");
	pConsole->Register("bans_find", "s[ip]", CFGFLAG_SERVER, ConBansFind, this, "Find all ban records for the specified IP address");
	pConsole->Register("bans_save", "s[file]", CFGFLAG_SERVER | CFGFLAG_STORE, ConBansSave, this, "Save banlist in a file");
}

void CNetBan::Update()
{
	int64_t Now = time_timestamp();

	// remove expired bans
	m_BanAddrPool.RemoveExpired(Now);
	m_BanRangePool.RemoveExpired(Now);
}

int CNetBan::BanAddr(const NETADDR *pAddr, int Seconds, const char *pReason, bool VerbatimReason)
{
	return Ban(&m_BanAddrPool, pAddr, Seconds, pReason, VerbatimReason);
}

int CNetBan::BanRange(const CNetRange *pRange, int Seconds, const char *pReason)
{
	if(pRange->IsValid())
		return Ban(&m_BanRangePool, pRange, Seconds, pReason, false);

	log_error("net_ban", "ban failed (invalid range)");
	return -1;
}

int CNetBan::UnbanByAddr(const NETADDR *pAddr)
{
	return Unban(&m_BanAddrPool, pAddr);
}

int CNetBan::UnbanByRange(const CNetRange *pRange)
{
	if(pRange->IsValid())
		return Unban(&m_BanRangePool, pRange);

	log_error("net_ban", "ban failed (invalid range)");
	return -1;
}

int CNetBan::UnbanByIndex(int Index)
{
	int Result;
	char aBuf[256];
	CBanAddr *pBan = m_BanAddrPool.Get(Index);
	if(pBan)
	{
		NetToString(&pBan->m_Data, aBuf, sizeof(aBuf));
		Result = m_BanAddrPool.Remove(pBan);
	}
	else
	{
		CBanRange *pBanRange = m_BanRangePool.Get(Index - m_BanAddrPool.Num());
		if(pBanRange)
		{
			NetToString(&pBanRange->m_Data, aBuf, sizeof(aBuf));
			Result = m_BanRangePool.Remove(pBanRange);
		}
		else
		{
			log_error("net_ban", "unban failed (invalid index)");
			return -1;
		}
	}

	log_info("net_ban", "unbanned index %i (%s)", Index, aBuf);
	return Result;
}

bool CNetBan::IsBanned(const NETADDR *pOrigAddr, char *pBuf, unsigned BufferSize) const
{
	NETADDR Addr;
	const NETADDR *pAddr = pOrigAddr;
	if(pOrigAddr->type == NETTYPE_WEBSOCKET_IPV4)
	{
		Addr = *pOrigAddr;
		pAddr = &Addr;
		Addr.type = NETTYPE_IPV4;
	}
	else if(pOrigAddr->type == NETTYPE_WEBSOCKET_IPV6)
	{
		Addr = *pOrigAddr;
		pAddr = &Addr;
		Addr.type = NETTYPE_IPV6;
	}

	// check ban addresses
	CBanAddr *pBan = m_BanAddrPool.Find(pAddr);
	if(pBan)
	{
		MakeBanInfo(pBan, pBuf, BufferSize, MSGTYPE_PLAYER);
		return true;
	}

	// check ban ranges
	CBanRange *pBanRange = m_BanRangePool.FindMatch(pAddr);
	if(pBanRange)
	{
		MakeBanInfo(pBanRange, pBuf, BufferSize, MSGTYPE_PLAYER);
		return true;
	}

	return false;
}

void CNetBan::ConBanRange(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	const char *pStr1 = pResult->GetString(0);
	const char *pStr2 = pResult->GetString(1);
	int Minutes = pResult->NumArguments() > 2 ? std::clamp(pResult->GetInteger(2), 0, 525600) : 30;
	const char *pReason = pResult->NumArguments() > 3 ? pResult->GetString(3) : "No reason given";

	CNetRange Range;
	if(net_addr_from_str(&Range.m_LB, pStr1) == 0 && net_addr_from_str(&Range.m_UB, pStr2) == 0)
	{
		pThis->BanRange(&Range, Minutes * 60, pReason);
	}
	else
	{
		log_error("net_ban", "ban error (invalid range)");
	}
}

void CNetBan::ConUnban(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	const char *pStr = pResult->GetString(0);
	if(str_isallnum(pStr))
	{
		pThis->UnbanByIndex(str_toint(pStr));
	}
	else
	{
		NETADDR Addr;
		if(net_addr_from_str(&Addr, pStr) == 0)
		{
			pThis->UnbanByAddr(&Addr);
		}
		else
		{
			log_error("net_ban", "unban error (invalid network address)");
		}
	}
}

void CNetBan::ConUnbanRange(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	const char *pStr1 = pResult->GetString(0);
	const char *pStr2 = pResult->GetString(1);

	CNetRange Range;
	if(net_addr_from_str(&Range.m_LB, pStr1) == 0 && net_addr_from_str(&Range.m_UB, pStr2) == 0)
	{
		pThis->UnbanByRange(&Range);
	}
	else
	{
		log_error("net_ban", "unban error (invalid range)");
	}
}

void CNetBan::ConUnbanAll(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	pThis->UnbanAll();
	log_error("net_ban", "unbanned all entries");
}

void CNetBan::ConBans(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	const int NumBans = pThis->m_BanAddrPool.Num() + pThis->m_BanRangePool.Num();
	if(NumBans == 0)
	{
		log_info("net_ban", "The ban list is empty.");
		return;
	}

	static constexpr int ENTRIES_PER_PAGE = 20;
	const int NumPages = std::ceil(NumBans / (float)ENTRIES_PER_PAGE);
	const int Page = pResult->NumArguments() > 0 ? pResult->GetInteger(0) : 1;

	if(Page <= 0 || Page > NumPages)
	{
		log_error("net_ban", "Invalid page number. There %s %d %s available.", NumPages == 1 ? "is" : "are", NumPages, NumPages == 1 ? "page" : "pages");
		return;
	}

	const int Start = (Page - 1) * ENTRIES_PER_PAGE;
	const int End = Page * ENTRIES_PER_PAGE;
	int Count = 0;
	for(const CBanAddr *pBan = pThis->m_BanAddrPool.First(); pBan; pBan = pBan->m_pNext, Count++)
	{
		if(Count < Start)
		{
			continue;
		}
		else if(Count >= End)
		{
			break;
		}
		char aBuf[256];
		pThis->MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_LIST);
		log_info("net_ban", "#%i %s", Count, aBuf);
	}
	for(const CBanRange *pBan = pThis->m_BanRangePool.First(); pBan; pBan = pBan->m_pNext, Count++)
	{
		if(Count < Start)
		{
			continue;
		}
		else if(Count >= End)
		{
			break;
		}
		char aBuf[256];
		pThis->MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_LIST);
		log_info("net_ban", "#%i %s", Count, aBuf);
	}
	log_info("net_ban", "%d %s, showing entries %d - %d (page %d/%d)", NumBans, NumBans == 1 ? "ban" : "bans", Start, Count - 1, Page, NumPages);
}

void CNetBan::ConBansFind(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	const char *pStr = pResult->GetString(0);

	NETADDR Addr;
	if(net_addr_from_str(&Addr, pStr) != 0)
	{
		log_error("net_ban", "bans_find error (invalid network address)");
		return;
	}

	int Count = 0;
	int Found = 0;
	// Check first for bans
	for(CBanAddr *pBan = pThis->m_BanAddrPool.First(); pBan; pBan = pBan->m_pNext, Count++)
	{
		if(NetComp(&pBan->m_Data, &Addr) == 0)
		{
			char aBuf[256];
			pThis->MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_LIST);
			log_info("net_ban", "#%i %s", Count, aBuf);
			Found++;
		}
	}
	// check ban ranges
	for(CBanRange *pBan = pThis->m_BanRangePool.First(); pBan; pBan = pBan->m_pNext, Count++)
	{
		if(pThis->NetMatch(&pBan->m_Data, &Addr))
		{
			char aBuf[256];
			pThis->MakeBanInfo(pBan, aBuf, sizeof(aBuf), MSGTYPE_LIST);
			log_info("net_ban", "#%i %s", Count, aBuf);
			Found++;
		}
	}

	if(Found)
	{
		log_info("net_ban", "%i ban records found.", Found);
	}
	else
	{
		log_info("net_ban", "No ban records found.");
	}
}

void CNetBan::ConBansSave(IConsole::IResult *pResult, void *pUser)
{
	CNetBan *pThis = static_cast<CNetBan *>(pUser);

	IOHANDLE File = pThis->Storage()->OpenFile(pResult->GetString(0), IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
	{
		log_error("net_ban", "failed to save banlist to '%s'", pResult->GetString(0));
		return;
	}

	int64_t Now = time_timestamp();
	char aAddrStr1[NETADDR_MAXSTRSIZE], aAddrStr2[NETADDR_MAXSTRSIZE];
	for(CBanAddr *pBan = pThis->m_BanAddrPool.First(); pBan; pBan = pBan->m_pNext)
	{
		int Min = pBan->m_Info.m_Expires > -1 ? (pBan->m_Info.m_Expires - Now + 59) / 60 : -1;
		net_addr_str(&pBan->m_Data, aAddrStr1, sizeof(aAddrStr1), false);
		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "ban %s %i %s", aAddrStr1, Min, pBan->m_Info.m_aReason);
		io_write(File, aBuf, str_length(aBuf));
		io_write_newline(File);
	}
	for(CBanRange *pBan = pThis->m_BanRangePool.First(); pBan; pBan = pBan->m_pNext)
	{
		int Min = pBan->m_Info.m_Expires > -1 ? (pBan->m_Info.m_Expires - Now + 59) / 60 : -1;
		net_addr_str(&pBan->m_Data.m_LB, aAddrStr1, sizeof(aAddrStr1), false);
		net_addr_str(&pBan->m_Data.m_UB, aAddrStr2, sizeof(aAddrStr2), false);
		char aBuf[256];
		str_format(aBuf, sizeof(aBuf), "ban_range %s %s %i %s", aAddrStr1, aAddrStr2, Min, pBan->m_Info.m_aReason);
		io_write(File, aBuf, str_length(aBuf));
		io_write_newline(File);
	}

	io_close(File);
	log_info("net_ban", "saved banlist to '%s'", pResult->GetString(0));
}
