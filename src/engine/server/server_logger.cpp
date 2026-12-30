#include "server_logger.h"

#include "server.h"

CServerLogger::CServerLogger(CServer *pServer) :
	m_pServer(pServer),
	m_MainThread(std::this_thread::get_id())
{
	dbg_assert(pServer != nullptr, "server pointer must not be null");
}

void CServerLogger::Log(const CLogMessage *pMessage)
{
	if(m_Filter.Filters(pMessage))
	{
		return;
	}
	if(m_MainThread == std::this_thread::get_id())
	{
		Flush();
		if(m_pServer)
		{
			m_pServer->SendLogLine(pMessage);
		}
	}
	else
	{
		const CLockScope LockScope(m_PendingLock);
		m_vPending.push_back(*pMessage);
	}
}

void CServerLogger::Flush()
{
	dbg_assert(m_MainThread == std::this_thread::get_id(), "CServerLogger::Flush not called from the main thread");
	std::vector<CLogMessage> vPending;
	{
		const CLockScope LockScope(m_PendingLock);
		std::swap(vPending, m_vPending);
	}
	if(m_pServer)
	{
		for(const auto &Message : vPending)
		{
			m_pServer->SendLogLine(&Message);
		}
	}
}

void CServerLogger::OnServerDeletion()
{
	dbg_assert(m_MainThread == std::this_thread::get_id(), "CServerLogger::OnServerDeletion not called from the main thread");
	m_pServer = nullptr;
}
