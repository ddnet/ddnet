#define ANTIBOTAPI DYNAMIC_EXPORT

#include <antibot/antibot_interface.h>

#include <cstring>

static CAntibotData *g_pData;

static void Init(CAntibotData *pCallbackData)
{
	g_pData = pCallbackData;
	g_pData->m_pfnLog("null antibot initialized", g_pData->m_pUser);
}
static void Destroy() { g_pData = nullptr; }
static void ConsoleCommand(int ClientId, const char *pCommand)
{
	if(strcmp(pCommand, "dump") == 0)
	{
		g_pData->m_pfnLog("null antibot", g_pData->m_pUser);
	}
	else
	{
		g_pData->m_pfnLog("unknown command", g_pData->m_pUser);
	}
}

const CAntibotCallbacks *AntibotCallbacks()
{
	static const CAntibotCallbacks s_Callbacks = {
		.m_pfnInit = Init,
		.m_pfnDestroy = Destroy,
		.m_pfnConsoleCommand = ConsoleCommand,
	};
	return &s_Callbacks;
}
