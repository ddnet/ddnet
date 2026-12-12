#include "viewer.h"

#include <base/io.h>
#include <base/secure.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/http.h>
#include <engine/storage.h>

#include <game/localization.h>

#if defined(CONF_PLATFORM_ANDROID)
#include <android/android_main.h>
#endif

#if defined(CONF_FAMILY_WINDOWS)
#include <windows.h>
// wincrypt.h requires Windows types from windows.h.
#include <wincrypt.h>
#endif

namespace
{
	constexpr const char *VIEWER_CONNECT_API = "https://ddfile.tw/api/viewer-connect";
#if defined(CONF_FAMILY_WINDOWS)
	constexpr const char *VIEWER_DEVICE = "ddfile-viewer/access";
#endif

	bool ValidProof(std::string_view Proof)
	{
		return Proof.size() == 64 && Proof.find_first_not_of("0123456789abcdef") == std::string_view::npos;
	}

	std::string PlaybackTicket(const json_value &Json)
	{
		const json_value &Ticket = Json["ticket"];
		if(Ticket.type != json_string || Ticket.u.string.length == 0 || Ticket.u.string.length >= 2048)
			return {};
		const std::string_view Value(Ticket.u.string.ptr, Ticket.u.string.length);
		if(Value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string_view::npos)
			return {};
		return std::string(Value);
	}

} // namespace

void CViewer::AddArchiveAuthorization(IHttpRequest &Request)
{
	if(m_Archive.m_Source == 1 && !m_LoginTicket.empty())
		Request.Header(("Authorization: Bearer " + m_LoginTicket).c_str());
}

std::string CViewer::ReadDeviceProof()
{
#if defined(CONF_FAMILY_WINDOWS)
	IOHANDLE File = Storage()->OpenFile(VIEWER_DEVICE, IOFLAG_READ, IStorage::TYPE_SAVE);
	if(!File)
		return {};
	std::array<unsigned char, 4097> aEncrypted;
	const auto Size = io_read(File, aEncrypted.data(), aEncrypted.size());
	io_close(File);
	if(Size == 0 || Size == aEncrypted.size())
		return {};
	DATA_BLOB Input{static_cast<DWORD>(Size), aEncrypted.data()}, Output{};
	if(!CryptUnprotectData(&Input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output))
		return {};
	const std::string_view Value(reinterpret_cast<const char *>(Output.pbData), Output.cbData);
	const std::string Proof = ValidProof(Value) ? std::string(Value) : std::string();
	SecureZeroMemory(Output.pbData, Output.cbData);
	LocalFree(Output.pbData);
	return Proof;
#elif defined(CONF_PLATFORM_ANDROID)
	std::string Proof = ReadAndroidViewerDeviceProof();
	return ValidProof(Proof) ? Proof : std::string();
#else
	return {};
#endif
}

void CViewer::SaveDeviceProof(std::string_view Proof)
{
#if defined(CONF_FAMILY_WINDOWS)
	if(!ValidProof(Proof))
		return;
	DATA_BLOB Input{static_cast<DWORD>(Proof.size()), reinterpret_cast<BYTE *>(const_cast<char *>(Proof.data()))}, Output{};
	if(!CryptProtectData(&Input, L"DDFile Viewer", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output))
		return;
	Storage()->CreateFolder(VIEWER_CACHE, IStorage::TYPE_SAVE);
	char aTemporary[IO_MAX_PATH_LENGTH];
	IStorage::FormatTmpPath(aTemporary, sizeof(aTemporary), VIEWER_DEVICE);
	if(IOHANDLE File = Storage()->OpenFile(aTemporary, IOFLAG_WRITE, IStorage::TYPE_SAVE))
	{
		const bool Written = io_write(File, Output.pbData, Output.cbData) == Output.cbData && io_sync(File) == 0;
		const bool Closed = io_close(File) == 0;
		if(Written && Closed && Storage()->RenameFile(aTemporary, VIEWER_DEVICE, IStorage::TYPE_SAVE))
			m_DeviceProof.assign(Proof);
		else
			Storage()->RemoveFile(aTemporary, IStorage::TYPE_SAVE);
	}
	LocalFree(Output.pbData);
#elif defined(CONF_PLATFORM_ANDROID)
	if(ValidProof(Proof) && StoreAndroidViewerDeviceProof(std::string(Proof).c_str()))
		m_DeviceProof.assign(Proof);
#endif
}

bool CViewer::StartDeviceRenewal(int RunIndex)
{
	if(!m_pArchiveProject || m_TriedDeviceRenewal || !ValidProof(m_DeviceProof))
		return false;
	m_TriedDeviceRenewal = true;
	m_RenewingDevice = true;
	m_RenewRun = RunIndex;
	m_LoginTicket.clear();
	m_pArchiveError = nullptr;
	m_ArchivePickerOpen = true;
	m_OpeningSince = time_get();
	char aBody[128];
	str_format(aBody, sizeof(aBody), "{\"device\":\"%s\",\"project\":\"%s\"}", m_DeviceProof.c_str(), m_pArchiveProject);
	m_pArchiveRequest = HttpPostJson(VIEWER_CONNECT_API, aBody);
	m_pArchiveRequest->MaxResponseSize(4096);
	m_pArchiveRequest->Timeout(CTimeout{4000, 12000, 0, 0});
	m_pArchiveRequest->FailOnErrorStatus(false);
	Http()->Run(m_pArchiveRequest);
	return true;
}

void CViewer::FinishDeviceRenewal(const IHttpRequest &Request, int Status)
{
	const int RunIndex = std::exchange(m_RenewRun, -1);
	if(Status == 200)
	{
		const std::unique_ptr<json_value, decltype(&json_value_free)> pJson(Request.ResultJson(), json_value_free);
		if(pJson)
			m_LoginTicket = PlaybackTicket(*pJson);
		if(!m_LoginTicket.empty())
		{
			if(RunIndex < 0)
				FetchArchive();
			else
				StartDownload(RunIndex);
			return;
		}
	}
	if(Status == 401)
	{
		const auto Stored = ReadDeviceProof();
#if defined(CONF_FAMILY_WINDOWS)
		if(Stored == m_DeviceProof)
			Storage()->RemoveFile(VIEWER_DEVICE, IStorage::TYPE_SAVE);
#elif defined(CONF_PLATFORM_ANDROID)
		if(Stored == m_DeviceProof)
			StoreAndroidViewerDeviceProof(nullptr);
#endif
		m_DeviceProof = Stored == m_DeviceProof ? std::string() : Stored;
		if(m_DeviceProof.empty())
		{
			TryPublicFallback();
			return;
		}
	}
	if(TryPublicFallback())
		return;
	if(Status == 403)
	{
		str_format(m_aArchiveError, sizeof(m_aArchiveError), Localize("These demos require %s access on DDFile."), m_pArchiveProject);
		m_pArchiveError = m_aArchiveError;
	}
	else
		m_pArchiveError = Localize("The DDFile archive is temporarily unavailable.");
}

void CViewer::StartLogin()
{
	if(m_aLoginProof[0] || !m_pArchiveProject || !m_DDFileAvailable)
		return;
	SHA256_DIGEST Random;
	secure_random_fill(Random.data, sizeof(Random.data));
	sha256_str(Random, m_aLoginProof, sizeof(m_aLoginProof));
	char aChallenge[SHA256_MAXSTRSIZE];
	sha256_str(sha256(m_aLoginProof, sizeof(m_aLoginProof) - 1), aChallenge, sizeof(aChallenge));
	str_copy(m_aLoginCode, aChallenge);
	char aUrl[256];
#if defined(CONF_FAMILY_WINDOWS) || defined(CONF_PLATFORM_ANDROID)
	str_format(aUrl, sizeof(aUrl), "%s?request=%s&project=%s&remember=1", VIEWER_CONNECT_API, aChallenge, m_pArchiveProject);
#else
	str_format(aUrl, sizeof(aUrl), "%s?request=%s&project=%s", VIEWER_CONNECT_API, aChallenge, m_pArchiveProject);
#endif
	m_pArchiveError = nullptr;
	if(!Client()->ViewLink(aUrl))
	{
		CancelLogin();
		m_pArchiveError = Localize("Could not open the browser.");
		return;
	}
	m_NextLoginPoll = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	m_LoginDeadline = m_NextLoginPoll + std::chrono::minutes(4);
}

void CViewer::CancelLogin()
{
	if(m_pLoginRequest)
		m_pLoginRequest->Abort();
	m_pLoginRequest.reset();
	m_aLoginProof[0] = '\0';
	m_aLoginCode[0] = '\0';
}

void CViewer::UpdateLogin()
{
	if(!m_aLoginProof[0])
		return;
	const auto Now = std::chrono::steady_clock::now();
	if(Now >= m_LoginDeadline)
	{
		CancelLogin();
		if(m_ArchiveOpen && m_Archive.m_Source == 1)
			m_pArchiveError = Localize("Sign-in timed out. Try again.");
		return;
	}
	if(m_pLoginRequest)
	{
		if(!m_pLoginRequest->Done())
			return;
		const auto pRequest = std::exchange(m_pLoginRequest, nullptr);
		if(pRequest->State() == EHttpState::DONE && pRequest->StatusCode() == 200)
		{
			const std::unique_ptr<json_value, decltype(&json_value_free)> pJson(pRequest->ResultJson(), json_value_free);
			if(pJson)
			{
				m_LoginTicket = PlaybackTicket(*pJson);
				if(!m_LoginTicket.empty())
				{
					const json_value &Remember = (*pJson)["remember"];
					if(Remember.type == json_boolean && Remember.u.boolean)
						SaveDeviceProof(m_aLoginProof);
					CancelLogin();
					if(m_ArchiveOpen && m_Archive.m_Source == 1 && Client()->State() == IClient::STATE_ONLINE)
						FetchArchive();
					return;
				}
			}
		}
		m_NextLoginPoll = Now + std::chrono::seconds(4);
	}
	if(Now < m_NextLoginPoll)
		return;
	char aBody[128];
	str_format(aBody, sizeof(aBody), "{\"proof\":\"%s\"}", m_aLoginProof);
	m_pLoginRequest = HttpPostJson(VIEWER_CONNECT_API, aBody);
	m_pLoginRequest->MaxResponseSize(4096);
	m_pLoginRequest->Timeout(CTimeout{4000, 8000, 0, 0});
	m_pLoginRequest->FailOnErrorStatus(false);
	Http()->Run(m_pLoginRequest);
}
