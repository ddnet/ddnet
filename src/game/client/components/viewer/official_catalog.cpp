#include "official_catalog.h"

#include <base/str.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/http.h>
#include <engine/map.h>
#include <engine/shared/jobs.h>
#include <engine/shared/protocol.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <locale>
#include <sstream>
#include <string_view>
#include <utility>

namespace
{
	constexpr const char *CATALOG_URL = "https://ddnet.org/watch/watchable.jsonl";
	constexpr int MAX_CATALOG_SIZE = 16 * 1024 * 1024;

	std::string_view Text(const json_value &Value)
	{
		return Value.type == json_string ? std::string_view(Value.u.string.ptr, Value.u.string.length) : std::string_view{};
	}

	bool ValidDemoName(std::string_view Name)
	{
		return Name.size() >= 44 && Name.size() <= 96 && Name.ends_with(".demo.gz") &&
		       Name.substr(0, Name.size() - 8).find_first_not_of("0123456789abcdef-") == std::string_view::npos;
	}

	double ParseSeconds(std::string_view Time)
	{
		if(Time.empty() || Time.front() == '+')
			return 0;
		std::istringstream Stream{std::string(Time)};
		Stream.imbue(std::locale::classic());
		double Seconds = 0;
		if(!(Stream >> std::noskipws >> Seconds) || !Stream.eof() || !std::isfinite(Seconds))
			return 0;
		return Seconds;
	}

	double RunTime(const json_value &Value)
	{
		if(Value.type == json_integer)
			return static_cast<double>(Value.u.integer);
		if(Value.type == json_double)
			return Value.u.dbl;
		return ParseSeconds(Text(Value));
	}
} // namespace

class COfficialReplayCatalog::CParseJob : public IJob
{
	std::shared_ptr<IHttpRequest> m_pRequest;

	void Run() override
	{
		unsigned char *pData;
		size_t Size;
		m_pRequest->Result(&pData, &Size);
		if(!pData || Size == 0 || Size > MAX_CATALOG_SIZE)
			return;

		auto Remaining = std::string_view(reinterpret_cast<const char *>(pData), Size);
		while(!Remaining.empty())
		{
			const size_t End = Remaining.find('\n');
			const auto Line = Remaining.substr(0, End);
			Remaining.remove_prefix(End == std::string_view::npos ? Remaining.size() : End + 1);
			if(Line.empty() || Line.size() > 32 * 1024)
				continue;
			const std::unique_ptr<json_value, decltype(&json_value_free)> pRow(json_parse(Line.data(), Line.size()), json_value_free);
			if(!pRow || Text((*pRow)["status"]) != "ok")
				continue;
			const auto &Kept = (*pRow)["kept"];
			if((Kept.type == json_boolean && Kept.u.boolean) || (Kept.type != json_boolean && Kept.type != json_none && Kept.type != json_null))
				continue;
			const auto Map = Text((*pRow)["map"]);
			const auto Kind = Text((*pRow)["kind"]);
			const auto Blob = Text((*pRow)["demo"]);
			const auto Revision = Text((*pRow)["rev"]);
			const double Seconds = RunTime((*pRow)["time"]);
			const auto &Timestamp = (*pRow)["ts"];
			const auto &Players = (*pRow)["names"];
			if(Map.empty() || Map.size() >= MAX_MAP_LENGTH || (Kind != "solo" && Kind != "team") || !ValidDemoName(Blob) ||
				!std::isfinite(Seconds) || Seconds <= 0 || Timestamp.type != json_integer || Timestamp.u.integer <= 0 ||
				Players.type != json_array || Players.u.array.length == 0 || Players.u.array.length > MAX_CLIENTS)
				continue;
			const auto &Camera = (*pRow)["cid"];
			CRun Run;
			Run.m_Blob = Blob;
			if(Revision.size() <= 32 && Revision.find_first_not_of("0123456789abcdef") == std::string_view::npos)
				Run.m_Revision = Revision;
			Run.m_Time = Seconds;
			Run.m_Timestamp = Timestamp.u.integer;
			Run.m_Camera = Camera.type == json_integer && Camera.u.integer >= 0 && Camera.u.integer < MAX_CLIENTS ? Camera.u.integer : -1;
			Run.m_Team = Kind == "team";
			for(unsigned i = 0; i < Players.u.array.length; ++i)
			{
				const auto Player = Text(Players[i]);
				if(Player.empty() || Player.size() >= MAX_NAME_LENGTH || Player.find('\0') != std::string_view::npos)
					break;
				Run.m_vPlayers.emplace_back(Player);
			}
			if(Run.m_vPlayers.size() != Players.u.array.length)
				continue;
			std::sort(Run.m_vPlayers.begin(), Run.m_vPlayers.end());
			m_Runs[std::string(Map)].push_back(std::move(Run));
		}
	}

public:
	CMapRuns m_Runs;
	std::optional<int64_t> m_LastModified;

	explicit CParseJob(std::shared_ptr<IHttpRequest> pRequest) :
		m_pRequest(std::move(pRequest)),
		m_LastModified(m_pRequest->ResultLastModified())
	{
	}
};

void COfficialReplayCatalog::Refresh(IHttp &Http)
{
	if(Loading() || std::chrono::steady_clock::now() < m_NextRefresh)
		return;
	m_pRequest = HttpGet(CATALOG_URL);
	m_pRequest->Timeout(CTimeout{4000, 15000, 1024, 5});
	m_pRequest->MaxResponseSize(MAX_CATALOG_SIZE);
	if(m_LastModified)
		m_pRequest->IfModifiedSince(*m_LastModified);
	Http.Run(m_pRequest);
}

void COfficialReplayCatalog::Update(IEngine &Engine)
{
	using namespace std::chrono_literals;
	if(m_pRanksRequest && !m_RanksRead && m_pRanksRequest->Done())
	{
		m_RanksRead = true;
		if(m_pRanksRequest->State() == EHttpState::DONE && m_pRanksRequest->StatusCode() == 200)
			m_pRanks.reset(m_pRanksRequest->ResultJson());
		if(!m_pRanks || Text((*m_pRanks)["name"]) != m_RanksMap)
		{
			m_pRanks.reset();
			m_RanksExpire = std::chrono::steady_clock::now() + 15s;
		}
	}
	if(m_pParseJob && m_pParseJob->Done())
	{
		if(m_pParseJob->State() == IJob::STATE_DONE && !m_pParseJob->m_Runs.empty())
		{
			m_Runs = std::move(m_pParseJob->m_Runs);
			m_LastModified = m_pParseJob->m_LastModified;
			m_NextRefresh = std::chrono::steady_clock::now() + 10min;
		}
		m_pParseJob.reset();
	}
	if(!m_pRequest || !m_pRequest->Done())
		return;

	auto pRequest = std::exchange(m_pRequest, nullptr);
	const auto Now = std::chrono::steady_clock::now();
	m_NextRefresh = Now + 15s;
	if(pRequest->State() != EHttpState::DONE)
		return;
	if(pRequest->StatusCode() == 304 && !m_Runs.empty())
		m_NextRefresh = Now + 10min;
	else if(pRequest->StatusCode() == 200)
	{
		m_pParseJob = std::make_shared<CParseJob>(std::move(pRequest));
		Engine.AddJob(m_pParseJob);
	}
}

bool COfficialReplayCatalog::HasMap(const char *pMap) const
{
	return m_Runs.contains(pMap);
}

int COfficialReplayCatalog::RankIn(const json_value &MapRanks, double Time, bool Team, std::span<const std::string_view> vPlayers)
{
	const auto &Board = MapRanks[Team ? "team_ranks" : "ranks"];
	if(Board.type != json_array)
		return -1;
	for(unsigned i = 0; i < Board.u.array.length; ++i)
	{
		const auto &Entry = Board[i];
		const auto &Rank = Entry["rank"];
		if(Rank.type != json_integer || Rank.u.integer < 1 || Rank.u.integer > 1000000000 ||
			!(std::abs(RunTime(Entry["time"]) - Time) < 0.005))
			continue;
		if(!Team)
		{
			if(vPlayers.size() == 1 && Text(Entry["player"]) == vPlayers.front())
				return Rank.u.integer;
			continue;
		}
		const auto &Players = Entry["players"];
		if(Players.type != json_array || Players.u.array.length != vPlayers.size())
			continue;
		std::vector<std::string_view> vNames;
		vNames.reserve(Players.u.array.length);
		for(unsigned j = 0; j < Players.u.array.length; ++j)
			vNames.push_back(Text(Players[j]));
		std::sort(vNames.begin(), vNames.end());
		if(std::equal(vNames.begin(), vNames.end(), vPlayers.begin()))
			return Rank.u.integer;
	}
	return -1;
}

std::optional<std::vector<COfficialReplayCatalog::CRecording>> COfficialReplayCatalog::ReadRuns(const char *pMap, const IHttpRequest &RankRequest, int LimitPerBoard) const
{
	if(m_Runs.empty())
		return std::nullopt;
	const std::unique_ptr<json_value, decltype(&json_value_free)> pRanks(RankRequest.ResultJson(), json_value_free);
	if(!pRanks)
		return std::nullopt;
	const auto MapRuns = m_Runs.find(pMap);
	// DDNet returns an empty JSON array for an unknown map.
	if(pRanks->type == json_array && pRanks->u.array.length == 0 && MapRuns == m_Runs.end())
		return std::vector<CRecording>{};
	if(Text((*pRanks)["name"]) != pMap || (*pRanks)["ranks"].type != json_array || (*pRanks)["team_ranks"].type != json_array)
		return std::nullopt;
	if(MapRuns == m_Runs.end())
		return std::vector<CRecording>{};

	std::vector<std::pair<int, const CRun *>> vRanked;
	for(const auto &Run : MapRuns->second)
	{
		const std::vector<std::string_view> vPlayers(Run.m_vPlayers.begin(), Run.m_vPlayers.end());
		const int Rank = RankIn(*pRanks, Run.m_Time, Run.m_Team, vPlayers);
		if(Rank > 0)
			vRanked.emplace_back(Rank, &Run);
	}
	std::stable_sort(vRanked.begin(), vRanked.end(), [](const auto &Left, const auto &Right) { return Left.first < Right.first; });

	std::vector<CRecording> vRecordings;
	int aBoardCounts[2]{};
	for(const auto &[Rank, pRun] : vRanked)
	{
		int &BoardCount = aBoardCounts[pRun->m_Team];
		if(BoardCount >= LimitPerBoard)
			continue;
		auto Existing = std::find_if(vRecordings.begin(), vRecordings.end(), [&](const CRecording &Recording) { return pRun->m_Blob == Recording.m_Blob; });
		if(Existing == vRecordings.end())
		{
			char aTimestamp[32]{};
			str_timestamp_ex(static_cast<time_t>(pRun->m_Timestamp), aTimestamp, sizeof(aTimestamp), "%Y-%m-%d %H_%M");
			std::string Players;
			for(const auto &Player : pRun->m_vPlayers)
			{
				if(!Players.empty())
					Players += " & ";
				Players += Player;
			}
			char aName[512];
			str_format(aName, sizeof(aName), "%s [%.2f, %s] - %s.demo", pMap, pRun->m_Time, aTimestamp, Players.c_str());
			str_sanitize_cc(aName);
			vRecordings.push_back({pRun->m_Blob, pRun->m_Revision, aName, pRun->m_Camera});
			Existing = std::prev(vRecordings.end());
		}
		int &Place = pRun->m_Team ? Existing->m_TeamRank : Existing->m_Rank;
		if(Place < 0)
		{
			Place = Rank;
			++BoardCount;
		}
	}
	return vRecordings;
}

int COfficialReplayCatalog::PlayerDemoRank(const char *pMap, std::string_view DemoName, std::string_view RecordedPlayer,
	std::span<const std::string_view> Team) const
{
	const std::string_view Map(pMap);
	if(!m_pRanks || m_RanksMap != Map || RecordedPlayer.empty() || !DemoName.starts_with(Map) ||
		DemoName.size() <= Map.size() + 6 || DemoName[Map.size()] != '_' ||
		str_comp_nocase_num(DemoName.data() + DemoName.size() - 5, ".demo", 5) != 0)
		return -1;

	const auto Result = DemoName.substr(Map.size() + 1, DemoName.size() - Map.size() - 6);
	const auto Separator = Result.find('_');
	if(Separator == std::string_view::npos || Result.substr(Separator + 1) != RecordedPlayer)
		return -1;
	const auto Seconds = Result.substr(0, Separator);
	const double Time = ParseSeconds(Seconds);
	if(Time <= 0 || Seconds.find_first_of("eE") != std::string_view::npos)
		return -1;

	if(!Team.empty() && std::find(Team.begin(), Team.end(), RecordedPlayer) == Team.end())
		return -1;
	const auto Players = Team.empty() ? std::span(&RecordedPlayer, 1) : Team;
	const int Place = RankIn(*m_pRanks, Time, !Team.empty(), Players);
	return Place <= DISPLAY_RANK_LIMIT ? Place : -1;
}

std::shared_ptr<IHttpRequest> COfficialReplayCatalog::RequestRanks(IHttp &Http, const char *pMap)
{
	const auto Now = std::chrono::steady_clock::now();
	if(m_pRanksRequest && m_RanksMap == pMap && Now < m_RanksExpire)
		return m_pRanksRequest;
	if(m_pRanksRequest && !m_pRanksRequest->Done())
		m_pRanksRequest->Abort();
	m_RanksMap = pMap;
	m_RanksExpire = Now + std::chrono::minutes(5);
	m_RanksRead = false;
	m_pRanks.reset();
	char aMap[MAX_MAP_LENGTH * 3 + 1];
	EscapeUrl(aMap, pMap);
	char aUrl[sizeof(aMap) + 40];
	str_format(aUrl, sizeof(aUrl), "https://ddnet.org/maps/?json=%s", aMap);
	m_pRanksRequest = HttpGet(aUrl);
	m_pRanksRequest->Timeout(CTimeout{4000, 12000, 0, 0});
	m_pRanksRequest->MaxResponseSize(64 * 1024);
	Http.Run(m_pRanksRequest);
	return m_pRanksRequest;
}
