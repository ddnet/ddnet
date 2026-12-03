#ifndef GAME_CLIENT_COMPONENTS_VIEWER_OFFICIAL_CATALOG_H
#define GAME_CLIENT_COMPONENTS_VIEWER_OFFICIAL_CATALOG_H

#include <engine/external/json-parser/json.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class IHttp;
class IHttpRequest;

class COfficialReplayCatalog
{
public:
	struct CRecording
	{
		std::string m_Blob;
		std::string m_Revision;
		std::string m_Name;
		int m_Camera = -1;
		int m_Rank = -1;
		int m_TeamRank = -1;
	};

	void Refresh(IHttp &Http);
	void Update();
	bool Loading() const { return m_pRequest != nullptr; }
	bool Available() const { return !m_Runs.empty(); }
	bool HasMap(const char *pMap) const;
	std::vector<CRecording> ReadRuns(const char *pMap, const IHttpRequest &RankRequest, int LimitPerBoard) const;
	static std::shared_ptr<IHttpRequest> RequestRanks(const char *pMap);
	static constexpr const char *DEMO_URL = "https://ddnet.org/watch/demos/";

private:
	struct CRun
	{
		std::string m_Blob;
		std::string m_Revision;
		std::vector<std::string> m_vPlayers;
		double m_Time;
		int64_t m_Timestamp;
		int m_Camera;
		bool m_Team;
	};

	static int RankIn(const CRun &Run, const json_value &MapRanks);

	std::unordered_map<std::string, std::vector<CRun>> m_Runs;
	std::shared_ptr<IHttpRequest> m_pRequest;
	std::optional<int64_t> m_LastModified;
	std::chrono::steady_clock::time_point m_NextRefresh{};
};

#endif
