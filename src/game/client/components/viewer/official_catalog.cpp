#include "official_catalog.h"

#include <base/str.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/http.h>
#include <engine/map.h>
#include <engine/shared/jobs.h>
#include <engine/shared/protocol.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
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

	double RunTime(const json_value &Value)
	{
		if(Value.type == json_integer)
			return static_cast<double>(Value.u.integer);
		if(Value.type == json_double)
			return Value.u.dbl;
		const auto Time = Text(Value);
		if(Time.empty())
			return 0;
		double Seconds;
		const auto [pEnd, Error] = std::from_chars(Time.data(), Time.data() + Time.size(), Seconds);
		return Error == std::errc{} && pEnd == Time.data() + Time.size() ? Seconds : 0;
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

int COfficialReplayCatalog::RankIn(const CRun &Run, const json_value &MapRanks)
{
	const auto &Board = MapRanks[Run.m_Team ? "team_ranks" : "ranks"];
	if(Board.type != json_array)
		return -1;
	for(unsigned i = 0; i < Board.u.array.length; ++i)
	{
		const auto &Entry = Board[i];
		const auto &Rank = Entry["rank"];
		if(Rank.type != json_integer || Rank.u.integer < 1 || Rank.u.integer > 1000000000 ||
			!(std::abs(RunTime(Entry["time"]) - Run.m_Time) < 0.005))
			continue;
		if(!Run.m_Team)
		{
			if(Run.m_vPlayers.size() == 1 && Text(Entry["player"]) == Run.m_vPlayers.front())
				return Rank.u.integer;
			continue;
		}
		const auto &Players = Entry["players"];
		if(Players.type != json_array || Players.u.array.length != Run.m_vPlayers.size())
			continue;
		std::vector<std::string_view> vNames;
		for(unsigned j = 0; j < Players.u.array.length; ++j)
			vNames.push_back(Text(Players[j]));
		std::sort(vNames.begin(), vNames.end());
		if(std::equal(vNames.begin(), vNames.end(), Run.m_vPlayers.begin()))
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
		const int Rank = RankIn(Run, *pRanks);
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

std::shared_ptr<IHttpRequest> COfficialReplayCatalog::RequestRanks(const char *pMap)
{
	char aMap[MAX_MAP_LENGTH * 3 + 1];
	EscapeUrl(aMap, pMap);
	char aUrl[sizeof(aMap) + 40];
	str_format(aUrl, sizeof(aUrl), "https://ddnet.org/maps/?json=%s", aMap);
	auto pRequest = HttpGet(aUrl);
	pRequest->Timeout(CTimeout{4000, 12000, 0, 0});
	pRequest->MaxResponseSize(64 * 1024);
	return pRequest;
}
