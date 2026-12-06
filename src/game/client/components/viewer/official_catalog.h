#ifndef GAME_CLIENT_COMPONENTS_VIEWER_OFFICIAL_CATALOG_H
#define GAME_CLIENT_COMPONENTS_VIEWER_OFFICIAL_CATALOG_H

#include <engine/external/json-parser/json.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class IEngine;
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
	void Update(IEngine &Engine);
	bool HasMap(const char *pMap) const;
	bool Loading() const { return m_pRequest || m_pParseJob; }
	std::optional<std::vector<CRecording>> ReadRuns(const char *pMap, const IHttpRequest &RankRequest, int LimitPerBoard) const;
	static constexpr int DISPLAY_RANK_LIMIT = 20;
	std::shared_ptr<IHttpRequest> RequestRanks(IHttp &Http, const char *pMap);
	bool IsRanksRequest(const IHttpRequest *pRequest) const { return pRequest == m_pRanksRequest.get(); }
	int PlayerDemoRank(const char *pMap, std::string_view DemoName, std::string_view RecordedPlayer,
		std::span<const std::string_view> Team = {}) const;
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

	static int RankIn(const json_value &MapRanks, double Time, bool Team, std::span<const std::string_view> vPlayers);
	std::shared_ptr<IHttpRequest> m_pRanksRequest;
	std::unique_ptr<json_value, decltype(&json_value_free)> m_pRanks{nullptr, json_value_free};
	std::string m_RanksMap;
	std::chrono::steady_clock::time_point m_RanksExpire;
	bool m_RanksRead = false;

	using CMapRuns = std::unordered_map<std::string, std::vector<CRun>>;
	class CParseJob;

	CMapRuns m_Runs;
	std::shared_ptr<IHttpRequest> m_pRequest;
	std::shared_ptr<CParseJob> m_pParseJob;
	std::optional<int64_t> m_LastModified;
	std::chrono::steady_clock::time_point m_NextRefresh;
};

#endif
