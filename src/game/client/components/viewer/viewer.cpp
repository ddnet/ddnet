#include "viewer.h"

#include <base/fs.h>
#include <base/io.h>
#include <base/log.h>
#include <base/mem.h>
#include <base/net.h>
#include <base/process.h>
#include <base/time.h>

#include <engine/engine.h>
#include <engine/external/json-parser/json.h>
#include <engine/graphics.h>
#include <engine/http.h>
#include <engine/serverbrowser.h>
#include <engine/shared/config.h>
#include <engine/shared/jobs.h>
#include <engine/shared/packer.h>
#include <engine/storage.h>
#include <engine/textrender.h>
#if defined(CONF_VIDEORECORDER)
#include <engine/client/video.h>
#endif

#include <generated/client_data.h>

#include <game/client/gameclient.h>
#include <game/client/ui.h>
#include <game/gamecore.h>
#include <game/localization.h>
#include <game/version.h>

#include <zlib.h>

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace
{
	constexpr const char *PLAYER_DEMOS_API = "https://ddfile.tw/api/viewer-player-demos";
	constexpr int64_t MAX_DEMO_BYTES = 64 * 1024 * 1024;
	constexpr int64_t MAX_OFFICIAL_DEMO_BYTES = 128 * 1024 * 1024;
	constexpr float MAX_POSITION_DISTANCE = 3.0f * 32.0f;
	// Stay within the exact float range used by world rendering and collision.
	constexpr int MAX_SCENE_COORDINATE = 1 << 23;

	const char *ProjectFromCommunity(const char *pCommunityId)
	{
		if(str_comp(pCommunityId, IServerBrowser::COMMUNITY_DDNET) == 0)
			return "DDNet";
		if(str_comp(pCommunityId, "kog") == 0)
			return "KoG";
		if(str_comp(pCommunityId, "ddrock") == 0)
			return "DDROCK";
		return nullptr;
	}

	const char *CanonicalProject(const json_value &Value)
	{
		if(Value.type != json_string)
			return nullptr;
		const std::string_view Project(Value.u.string.ptr, Value.u.string.length);
		return Project == "DDNet" ? "DDNet" : Project == "KoG" ? "KoG" :
					      Project == "DDROCK"      ? "DDROCK" :
									 nullptr;
	}

	int BoardPlace(const json_value &Value)
	{
		if(Value.type != json_integer || Value.u.integer < 0 || Value.u.integer > 1000000000)
			return -1;
		return Value.u.integer;
	}

	const char *BoardName(int Rank, int TeamRank)
	{
		if(Rank >= 0 && TeamRank >= 0)
			return Localize("Rank / TeamRank");
		if(TeamRank >= 0)
			return Localize("TeamRank");
		return Rank >= 0 ? Localize("Rank") : "";
	}

	void EvolveReplayCharacter(CNetObj_Character &Character, int Tick, CCollision &Collision)
	{
		// Bound prediction work and leave room for the hook timer to advance.
		const int64_t TicksToEvolve = static_cast<int64_t>(Tick) - Character.m_Tick;
		if(Character.m_Tick > 0 && TicksToEvolve > 0 && TicksToEvolve <= 3 * SERVER_TICK_SPEED &&
			static_cast<int64_t>(Character.m_HookTick) + TicksToEvolve <= std::numeric_limits<int>::max())
			CCharacterCore::EvolveSnapshot(Character, Tick, &Collision);
	}

	bool SameReplaySection(const CCollision &From, const CCollision &To, vec2 Position)
	{
		if(!From.GameLayer() || !To.GameLayer() || From.GetWidth() != To.GetWidth() || From.GetHeight() != To.GetHeight())
			return false;
		const int X = static_cast<int>(Position.x / 32.0f);
		const int Y = static_cast<int>(Position.y / 32.0f);
		if(Position.x < 0 || Position.y < 0 || X >= From.GetWidth() || Y >= From.GetHeight())
			return false;

		const auto TileAt = [](const auto *pTiles, int Index) {
			using TTile = std::remove_cvref_t<decltype(*pTiles)>;
			return pTiles ? pTiles[Index] : TTile{};
		};
		const auto Shape = [](CTile Tile) {
			if(Tile.m_Index >= TILE_TIME_CHECKPOINT_FIRST && Tile.m_Index <= TILE_TIME_CHECKPOINT_LAST)
				Tile.m_Index = TILE_AIR;
			return std::pair(Tile.m_Index, Tile.m_Index == TILE_AIR ? 0 : Tile.m_Flags);
		};
		constexpr int Radius = 4;
		for(int Row = std::max(0, Y - Radius); Row <= std::min(To.GetHeight() - 1, Y + Radius); ++Row)
		{
			for(int Col = std::max(0, X - Radius); Col <= std::min(To.GetWidth() - 1, X + Radius); ++Col)
			{
				const int Index = Row * To.GetWidth() + Col;
				const auto FromSpeed = TileAt(From.SpeedupLayer(), Index), ToSpeed = TileAt(To.SpeedupLayer(), Index);
				const auto FromSwitch = TileAt(From.SwitchLayer(), Index), ToSwitch = TileAt(To.SwitchLayer(), Index);
				const auto FromTune = TileAt(From.TuneLayer(), Index), ToTune = TileAt(To.TuneLayer(), Index);
				// Playback uses its own teleporter links. For locating a section, compare their positions and types.
				if(Shape(TileAt(From.GameLayer(), Index)) != Shape(TileAt(To.GameLayer(), Index)) ||
					Shape(TileAt(From.FrontLayer(), Index)) != Shape(TileAt(To.FrontLayer(), Index)) ||
					TileAt(From.TeleLayer(), Index).m_Type != TileAt(To.TeleLayer(), Index).m_Type ||
					std::tie(FromSpeed.m_Type, FromSpeed.m_Force, FromSpeed.m_MaxSpeed, FromSpeed.m_Angle) != std::tie(ToSpeed.m_Type, ToSpeed.m_Force, ToSpeed.m_MaxSpeed, ToSpeed.m_Angle) ||
					std::tie(FromSwitch.m_Type, FromSwitch.m_Number, FromSwitch.m_Flags, FromSwitch.m_Delay) != std::tie(ToSwitch.m_Type, ToSwitch.m_Number, ToSwitch.m_Flags, ToSwitch.m_Delay) ||
					std::tie(FromTune.m_Type, FromTune.m_Number) != std::tie(ToTune.m_Type, ToTune.m_Number))
					return false;
			}
		}
		return true;
	}

	int CheckpointAt(const CCollision &Collision, vec2 Position, int Previous, std::optional<vec2> From = std::nullopt)
	{
		if(!Collision.GameLayer())
			return Previous;
		if(From)
		{
			const float Distance = distance(*From, Position);
			if(Distance < MAX_POSITION_DISTANCE)
			{
				const int Samples = static_cast<int>(Distance / 16.0f);
				for(int Sample = 1; Sample <= Samples; ++Sample)
					Previous = CheckpointAt(Collision, mix(*From, Position, static_cast<float>(Sample) / (Samples + 1)), Previous);
			}
		}
		const int Index = Collision.GetPureMapIndex(Position);
		const int Checkpoint = std::max(Collision.IsTimeCheckpoint(Index), Collision.IsFrontTimeCheckpoint(Index));
		if(Checkpoint >= 0)
			return Checkpoint;
		const auto *pFront = Collision.FrontLayer();
		if(Collision.GameLayer()[Index].m_Index == TILE_START || (pFront && pFront[Index].m_Index == TILE_START))
			return -1;
		return Previous;
	}
}

class CViewer::CUnpackDemoJob : public IJob
{
	char m_aInput[IO_MAX_PATH_LENGTH];
	char m_aOutput[IO_MAX_PATH_LENGTH];
	bool m_Ready = false;
	bool m_TooLarge = false;
	bool m_KeepOutput = false;

	void Run() override
	{
		IOHANDLE Input = io_open(m_aInput, IOFLAG_READ);
		IOHANDLE Output = Input ? io_open(m_aOutput, IOFLAG_WRITE) : nullptr;
		if(Output)
		{
			m_Ready = Unpack(Input, Output);
			m_Ready = io_close(Output) == 0 && m_Ready;
		}
		if(Input)
			io_close(Input);
	}

	bool Unpack(IOHANDLE Input, IOHANDLE Output)
	{
		unsigned char aInput[64 * 1024];
		unsigned char aOutput[64 * 1024];
		z_stream Stream{};
		if(inflateInit2(&Stream, MAX_WBITS + 16) != Z_OK)
			return false;

		int Result = Z_OK;
		while(Result == Z_OK && State() != STATE_ABORTED)
		{
			if(Stream.avail_in == 0)
			{
				Stream.next_in = aInput;
				Stream.avail_in = io_read(Input, aInput, sizeof(aInput));
			}
			Stream.next_out = aOutput;
			Stream.avail_out = sizeof(aOutput);
			Result = inflate(&Stream, Z_NO_FLUSH);
			const unsigned Written = sizeof(aOutput) - Stream.avail_out;
			m_TooLarge = Stream.total_out > MAX_OFFICIAL_DEMO_BYTES;
			if(m_TooLarge || io_write(Output, aOutput, Written) != Written)
			{
				Result = Z_ERRNO;
				break;
			}
		}
		const bool Complete = Result == Z_STREAM_END && Stream.total_out > 0 && Stream.avail_in == 0 &&
				      io_read(Input, aInput, 1) == 0 && io_error(Input) == 0;
		inflateEnd(&Stream);
		return Complete;
	}

public:
	CUnpackDemoJob(IStorage &Storage, const char *pInput, const char *pOutput)
	{
		Abortable(true);
		Storage.GetCompletePath(IStorage::TYPE_SAVE, pInput, m_aInput, sizeof(m_aInput));
		Storage.GetCompletePath(IStorage::TYPE_SAVE, pOutput, m_aOutput, sizeof(m_aOutput));
	}

	~CUnpackDemoJob() override
	{
		(void)fs_remove(m_aInput);
		if(!m_KeepOutput)
			(void)fs_remove(m_aOutput);
	}

	bool TooLarge() const { return m_TooLarge; }

	bool TakeOutput()
	{
		m_KeepOutput = m_Ready;
		return m_Ready;
	}
};

void CViewer::CSeekRegion::Build(const CCollision &From, const CCollision &To, vec2 Position)
{
	m_aSteps.fill(-1);
	m_X = static_cast<int>(Position.x / 32.0f) - MAX_STEPS;
	m_Y = static_cast<int>(Position.y / 32.0f) - MAX_STEPS;
	if(!From.GameLayer() || !To.GameLayer() || Position.x < 0 || Position.y < 0 ||
		m_X + MAX_STEPS >= To.GetWidth() || m_Y + MAX_STEPS >= To.GetHeight())
		return;

	const auto CanCross = [](const CCollision &Collision, int X, int Y) {
		const int Index = Y * Collision.GetWidth() + X;
		const int Tile = Collision.GetTileIndex(Index);
		const int Front = Collision.GetFrontTileIndex(Index);
		if(Tile == TILE_SOLID || Tile == TILE_NOHOOK || Tile == TILE_DEATH || Front == TILE_DEATH ||
			Tile == TILE_STOPA || Front == TILE_STOPA)
			return false;
		const auto *pTele = Collision.TeleLayer();
		const int Tele = pTele ? pTele[Index].m_Type : static_cast<int>(TILE_AIR);
		return Tele != TILE_TELEIN && Tele != TILE_TELEINEVIL && Tele != TILE_TELECHECKIN && Tele != TILE_TELECHECKINEVIL;
	};
	const int Start = MAX_STEPS * SIDE + MAX_STEPS;
	std::array<int, SIDE * SIDE> aQueue;
	aQueue[0] = Start;
	m_aSteps[Start] = 0;
	int End = 1;
	constexpr ivec2 aDirections[] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
	for(int Begin = 0; Begin < End; ++Begin)
	{
		const int Index = aQueue[Begin];
		const int Steps = m_aSteps[Index] + 1;
		if(Steps > MAX_STEPS)
			break;
		for(const auto &Direction : aDirections)
		{
			const int Col = Index % SIDE + Direction.x;
			const int Row = Index / SIDE + Direction.y;
			const int X = m_X + Col;
			const int Y = m_Y + Row;
			if(Col < 0 || Col >= SIDE || Row < 0 || Row >= SIDE ||
				X < 0 || X >= To.GetWidth() || Y < 0 || Y >= To.GetHeight())
				continue;
			const int Next = Row * SIDE + Col;
			if(m_aSteps[Next] >= 0 || !CanCross(To, X, Y) || (&From != &To && !CanCross(From, X, Y)))
				continue;
			m_aSteps[Next] = Steps;
			aQueue[End++] = Next;
		}
	}
}

int CViewer::CSeekRegion::Steps(vec2 Position) const
{
	const int Col = static_cast<int>(Position.x / 32.0f) - m_X;
	const int Row = static_cast<int>(Position.y / 32.0f) - m_Y;
	return Position.x >= 0 && Position.y >= 0 && Col >= 0 && Col < SIDE && Row >= 0 && Row < SIDE ?
		       m_aSteps[Row * SIDE + Col] :
		       -1;
}

struct CViewer::CReplayMap
{
	char m_aPath[IO_MAX_PATH_LENGTH];
	std::unique_ptr<IMap> m_pMap = CreateMap();
	CLayers m_Layers;
	CCollision m_Collision;
	// Map textures belong to this replay. Entities and their overlays use the client's assets.
	class CReplayImages : public CMapImages
	{
	public:
		IGraphics::CTextureHandle GetEntities(EMapImageEntityLayerType Layer) override { return GameClient()->m_MapImages.GetEntities(Layer); }
		IGraphics::CTextureHandle GetSpeedupArrow() override { return GameClient()->m_MapImages.GetSpeedupArrow(); }
		IGraphics::CTextureHandle GetTuneColors() override { return GameClient()->m_MapImages.GetTuneColors(); }
		IGraphics::CTextureHandle GetOverlayBottom() override { return GameClient()->m_MapImages.GetOverlayBottom(); }
		IGraphics::CTextureHandle GetOverlayTop() override { return GameClient()->m_MapImages.GetOverlayTop(); }
		IGraphics::CTextureHandle GetOverlayCenter() override { return GameClient()->m_MapImages.GetOverlayCenter(); }
	};
	CReplayImages m_Images;
	CEnvelopeState m_Envelope;
	CMapRenderer m_Background;
	CMapRenderer m_Foreground;

	void Render(ERenderType Type, vec2 Center, float Zoom, std::chrono::nanoseconds Time)
	{
		CRenderLayerParams Params{};
		Params.m_RenderType = Type;
		Params.m_EntityOverlayVal = g_Config.m_ClOverlayEntities;
		Params.m_RenderText = g_Config.m_ClTextEntities;
		Params.m_Center = Center;
		Params.m_Zoom = Zoom;
		Params.m_RenderTileBorder = true;
		m_Envelope.Update(Time);
		(Type == RENDERTYPE_FOREGROUND ? m_Foreground : m_Background).Render(Params);
	}
};

CViewer::CViewer() = default;
CViewer::~CViewer() = default;

void CViewer::OnInit()
{
	for(int Type = 0; Type < NUM_NETOBJTYPES; ++Type)
		m_Delta.SetStaticsize(Type, m_NetObjects.GetObjSize(Type));
	Storage()->ListDirectoryInfo(IStorage::TYPE_SAVE, VIEWER_CACHE, [](const CFsFileInfo *pInfo, int IsDir, int Type, void *pUser) {
		if(!IsDir && pInfo->m_TimeModified > 0 && pInfo->m_TimeModified < std::time(nullptr) - 24 * 60 * 60 &&
			str_startswith(pInfo->m_pName, "preview-") &&
			(str_endswith(pInfo->m_pName, ".demo") || str_endswith(pInfo->m_pName, ".demo.gz") || str_endswith(pInfo->m_pName, ".tmp") ||
				(str_startswith(pInfo->m_pName, "preview-map-") && str_endswith(pInfo->m_pName, ".map"))))
		{
			char aPath[IO_MAX_PATH_LENGTH];
			str_format(aPath, sizeof(aPath), "%s/%s", VIEWER_CACHE, pInfo->m_pName);
			static_cast<IStorage *>(pUser)->RemoveFile(aPath, Type);
		}
		return 0; }, Storage());
}

const char *CViewer::Open()
{
	if(m_pPlayer || m_pPendingPlayer || m_ArchiveOpen || Client()->State() != IClient::STATE_ONLINE || !GameClient()->Map()->IsLoaded())
		return Localize("Viewer needs an active map.");
	if(!ShowViewerButton())
		return nullptr;
	m_ReplayCameraZoom = GameClient()->m_Camera.m_Zoom;
	if(m_ReplayCameraZoom != 1.0f)
		m_ReplayZoom = CReplayZoom{m_ReplayCameraZoom, m_ReplayCameraZoom, Client()->LocalTime()};
	const auto &Snap = GameClient()->m_Snap;
	const CNetObj_Character *pPosition = Snap.m_pLocalCharacter;
	if(Snap.m_SpecInfo.m_Active)
	{
		const int Target = Snap.m_SpecInfo.m_SpectatorId;
		pPosition = Target >= 0 && Target < MAX_CLIENTS && Snap.m_aCharacters[Target].m_Active ?
				    &Snap.m_aCharacters[Target].m_Cur :
				    nullptr;
	}
	m_ViewerPosition.reset();
	if(pPosition)
	{
		const vec2 Position(pPosition->m_X, pPosition->m_Y);
		m_ViewerPosition = CReplayAnchor{Position, CheckpointAt(*GameClient()->Collision(), Position, -1)};
	}
	else if(Snap.m_SpecInfo.m_Active && Snap.m_SpecInfo.m_SpectatorId >= 0 && Snap.m_pSpectatorInfo)
	{
		const vec2 Position(Snap.m_pSpectatorInfo->m_X, Snap.m_pSpectatorInfo->m_Y);
		m_ViewerPosition = CReplayAnchor{Position, CheckpointAt(*GameClient()->Collision(), Position, -1)};
	}
	else if(Snap.m_SpecInfo.m_Active && Snap.m_SpecInfo.m_SpectatorId == SPEC_FREEVIEW && !GameClient()->m_MultiView.IsActivated())
	{
		m_ViewerPosition = CReplayAnchor{GameClient()->m_Camera.m_Center};
	}
	m_DeviceProof = ReadDeviceProof();
	const char *pProject = ServerProject();
	m_pServerProject = pProject ? pProject : "auto";
	m_DDNetHasNoReplay = !m_MenuHasOfficial;
	m_SharedArchiveMap = m_MenuSharedMap.value_or(false);
	const bool PreferDDFile = g_Config.m_ClViewerSource == 1 && (!m_LoginTicket.empty() || !m_DeviceProof.empty());
	m_FallBackToDDNet = !m_DDNetHasNoReplay && PreferDDFile;
	m_ArchiveOpen = true;
	m_WaitingInMenu = true;
	SelectArchive(m_DDNetHasNoReplay || PreferDDFile ? 1 : 0);
	return nullptr;
}

bool CViewer::ShowOpeningIndicator() const
{
	return Opening() && time_get() - m_OpeningSince >= time_freq() / 5;
}

const char *CViewer::ServerProject() const
{
	if(const char *pProject = ProjectFromCommunity(Client()->ServerInfo().m_aCommunityId))
		return pProject;
	const auto *pEntry = ServerBrowser()->Find(Client()->ServerAddress());
	return pEntry ? ProjectFromCommunity(pEntry->m_Info.m_aCommunityId) : nullptr;
}

void CViewer::ResetMenuCheck()
{
	if(m_pMenuCheckRequest)
		m_pMenuCheckRequest->Abort();
	m_pMenuCheckRequest.reset();
	if(m_pMenuMapRequest)
		m_pMenuMapRequest->Abort();
	m_pMenuMapRequest.reset();
	m_pMenuRanksRequest.reset();
	m_pMenuProject = nullptr;
	m_pMenuResolvedProject = nullptr;
	m_MenuSharedMap.reset();
	m_MenuMapRetry = 0;
	m_MenuHasDDFile = false;
	m_MenuHasOfficial = false;
	m_MenuCheckExpiry = 0;
	m_MenuRanksExpiry = 0;
}

void CViewer::UpdateMenuDDFile(const char *pQuery, int64_t Now)
{
	if(m_pMenuCheckRequest && m_pMenuCheckRequest->Done())
	{
		const auto pRequest = std::exchange(m_pMenuCheckRequest, nullptr);
		const int Status = pRequest->State() == EHttpState::DONE ? pRequest->StatusCode() : 0;
		const std::unique_ptr<json_value, decltype(&json_value_free)> pJson(Status == 200 ? pRequest->ResultJson() : nullptr, json_value_free);
		const char *pResolved = pJson ? CanonicalProject((*pJson)["project"]) : nullptr;
		const bool Valid = pResolved && (str_comp(pQuery, "auto") == 0 || str_comp(pQuery, pResolved) == 0) &&
				   (*pJson)["available"].type == json_boolean;
		if(Valid || Status == 404)
		{
			m_pMenuResolvedProject = Valid ? pResolved : nullptr;
			m_MenuHasDDFile = Valid && (*pJson)["available"].u.boolean;
		}
		m_MenuCheckExpiry = Now + (Valid || Status == 404 ? 30 : 5) * time_freq();
	}
	if(!m_pMenuCheckRequest && Now >= m_MenuCheckExpiry)
	{
		m_pMenuCheckRequest = PlayerDemoListRequest(pQuery, true);
		Http()->Run(m_pMenuCheckRequest);
	}
}

void CViewer::UpdateSharedMap(int64_t Now)
{
	if(m_pMenuMapRequest && m_pMenuMapRequest->Done())
	{
		const auto pRequest = std::exchange(m_pMenuMapRequest, nullptr);
		const int Status = pRequest->State() == EHttpState::DONE ? pRequest->StatusCode() : 0;
		if(Status == 200 || Status == 404)
			m_MenuSharedMap = Status == 200;
		else
			m_MenuMapRetry = Now + 5 * time_freq();
	}
	if(m_MenuSharedMap.has_value() || m_pMenuMapRequest || Now < m_MenuMapRetry)
		return;

	// The Watch catalog identifies maps by name. The map mirror also indexes the SHA-256.
	char aSha256[SHA256_MAXSTRSIZE];
	sha256_str(GameClient()->Map()->Sha256(), aSha256, sizeof(aSha256));
	char aMap[MAX_MAP_LENGTH * 3 + 1];
	EscapeUrl(aMap, GameClient()->Map()->BaseName());
	char aUrl[sizeof(aMap) + sizeof(aSha256) + 32];
	str_format(aUrl, sizeof(aUrl), "https://maps.ddnet.org/%s_%s.map", aMap, aSha256);
	m_pMenuMapRequest = HttpHead(aUrl);
	m_pMenuMapRequest->Timeout(CTimeout{4000, 12000, 0, 0});
	m_pMenuMapRequest->FailOnErrorStatus(false);
	Http()->Run(m_pMenuMapRequest);
}

const char *CViewer::MenuArchiveProject() const
{
	if(m_MenuHasDDFile &&
		(str_comp(m_pMenuResolvedProject, "DDNet") != 0 || str_comp(m_pMenuProject, "DDNet") == 0 || m_MenuSharedMap.value_or(false)))
		return m_pMenuResolvedProject;
	return nullptr;
}

void CViewer::UpdateMenuAvailability()
{
	if(Client()->State() != IClient::STATE_ONLINE || !GameClient()->Map()->IsLoaded() ||
		(!GameClient()->m_Menus.IsActive() && !m_ArchiveOpen))
		return;

	const char *pProject = ServerProject();
	const char *pQuery = pProject ? pProject : "auto";
	if(!m_pMenuProject || str_comp(m_pMenuProject, pQuery) != 0)
	{
		ResetMenuCheck();
		m_pMenuProject = pQuery;
	}

	const int64_t Now = time_get();
	m_OfficialCatalog.Refresh(*Http());
	const char *pMap = GameClient()->Map()->BaseName();
	const bool NativeDDNet = str_comp(pQuery, "DDNet") == 0;
	const bool HasOfficialMap = m_OfficialCatalog.HasMap(pMap);
	if(!NativeDDNet && (HasOfficialMap || (m_MenuHasDDFile && str_comp(m_pMenuResolvedProject, "DDNet") == 0)))
		UpdateSharedMap(Now);

	if(HasOfficialMap && (NativeDDNet || m_MenuSharedMap.value_or(false)))
	{
		if(!m_pMenuRanksRequest && Now >= m_MenuRanksExpiry)
			m_pMenuRanksRequest = m_OfficialCatalog.RequestRanks(*Http(), pMap);
		if(m_pMenuRanksRequest && m_pMenuRanksRequest->Done())
		{
			const auto pRequest = std::exchange(m_pMenuRanksRequest, nullptr);
			const auto Recordings = pRequest->State() == EHttpState::DONE && pRequest->StatusCode() == 200 ?
							m_OfficialCatalog.ReadRuns(pMap, *pRequest, MAX_ARCHIVE_RUNS / 2) :
							std::nullopt;
			if(Recordings)
				m_MenuHasOfficial = !Recordings->empty();
			m_MenuRanksExpiry = Now + (Recordings ? 30 : 5) * time_freq();
		}
	}
	else
	{
		m_MenuHasOfficial = false;
	}

	// An official replay is enough to show Viewer. Check DDFile only for maps
	// without one, or when the player explicitly chooses the DDFile source.
	if(!m_ArchiveOpen && !m_MenuHasOfficial && !m_OfficialCatalog.Loading() && !m_pMenuMapRequest && !m_pMenuRanksRequest)
		UpdateMenuDDFile(pQuery, Now);
}

bool CViewer::ShowViewerButton() const
{
	return Client()->State() == IClient::STATE_ONLINE && GameClient()->Map()->IsLoaded() &&
	       (m_ArchiveOpen || m_MenuHasOfficial || MenuArchiveProject());
}

const char *CViewer::ReplayName() const
{
	const auto &Archive = DisplayedArchive();
	return Archive.m_Index >= 0 ? Archive.m_Runs[Archive.m_Index].m_aName : "";
}

const char *CViewer::PlayLocal(const char *pPath, bool UseVideo, const std::optional<CReplayAnchor> &Anchor, bool *pWrongMap)
{
	auto pPlayer = std::make_unique<CDemoPlayer>(&m_Delta, &m_Delta, UseVideo);
	CDemoHeader Header;
	CTimelineMarkers Markers;
	CMapInfo Map;
	if(!pPlayer->GetDemoInfo(Storage(), pPath, IStorage::TYPE_SAVE, &Header, &Markers, &Map))
		return Localize("Could not read the demo.");
	if(str_comp(Header.m_aNetversion, GAME_NETVERSION) != 0)
		return Localize("Viewer supports 0.6 demos.");
	const bool SameSha256 = Map.m_Sha256 && *Map.m_Sha256 == GameClient()->Map()->Sha256();
	const bool RequireSameVersion = m_ArchiveOpen && str_comp(m_pServerProject, "DDNet") != 0 &&
					(m_Archive.m_Source == 0 || str_comp(m_pServerProject, "auto") == 0 ||
						(m_pArchiveProject && str_comp(m_pArchiveProject, "DDNet") == 0));
	if(str_comp(Map.m_aName, GameClient()->Map()->BaseName()) != 0 ||
		(RequireSameVersion && !SameSha256 && (Map.m_Sha256 || Map.m_Crc != GameClient()->Map()->Crc())))
	{
		if(pWrongMap)
			*pWrongMap = true;
		return Localize("The demo is for a different map.");
	}

	// The demo decoder owns its snapshots. Preserve the regular demo editor's markers.
	const int SliceBegin = g_Config.m_ClDemoSliceBegin;
	const int SliceEnd = g_Config.m_ClDemoSliceEnd;
	const int Result = pPlayer->Load(Storage(), pPath, IStorage::TYPE_SAVE);
	g_Config.m_ClDemoSliceBegin = SliceBegin;
	g_Config.m_ClDemoSliceEnd = SliceEnd;
	if(Result != 0)
		return Localize("Could not open the demo.");
	const CMapInfo &LoadedMap = *pPlayer->GetMapInfo();
	if(pPlayer->IsSixup() || LoadedMap.m_Sha256 != Map.m_Sha256 || LoadedMap.m_Crc != Map.m_Crc ||
		LoadedMap.m_Size != Map.m_Size || str_comp(LoadedMap.m_aName, Map.m_aName) != 0)
	{
		pPlayer->Stop();
		return Localize("The demo changed before it could be opened.");
	}
	std::unique_ptr<CReplayMap> pReplayMap;
	if(!SameSha256)
	{
		pReplayMap = LoadReplayMap(*pPlayer, Map);
		if(!pReplayMap)
		{
			pPlayer->Stop();
			return Localize("The map version from this demo is unavailable.");
		}
	}

	const auto &From = m_pReplayMap ? m_pReplayMap->m_Collision : *GameClient()->Collision();
	const auto &To = pReplayMap ? pReplayMap->m_Collision : *GameClient()->Collision();
	const int Camera = m_Archive.m_Index >= 0 ? m_Archive.m_Runs[m_Archive.m_Index].m_Camera : -1;
	if(!Anchor || (str_comp(Header.m_aType, "server") == 0 && Camera < 0) ||
		(&From != &To && !SameReplaySection(From, To, Anchor->m_Position)))
	{
		if(Anchor)
			log_info("ddfile/viewer", "position search skipped: %s", str_comp(Header.m_aType, "server") == 0 && Camera < 0 ? "no recorded player" : "different map section");
		return ActivateReplay(std::move(pPlayer), std::move(pReplayMap), std::nullopt);
	}

	m_SeekAnchor = Anchor;
	m_SeekRegion.Build(From, To, Anchor->m_Position);
	m_pPendingPlayer = std::move(pPlayer);
	m_pPendingReplayMap = std::move(pReplayMap);
	m_PositionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	m_BestPositionTick = m_BestPositionCheckpoint = m_SeekCheckpoint = -1;
	m_BestPositionSteps = CSeekRegion::MAX_STEPS + 1;
	m_BestPositionDistance = std::numeric_limits<float>::infinity();
	m_PositionSamples = 0;
	m_PreviousSeekPosition.reset();
	m_pPendingPlayer->SetListener(this);
	m_pPendingPlayer->Play();
	if(m_pPendingPlayer->IsPlaying())
		return nullptr;
	ClearPendingReplay();
	return Localize("The demo contains no playable frames.");
}

const char *CViewer::ActivateReplay(std::unique_ptr<CDemoPlayer> pPlayer, std::unique_ptr<CReplayMap> pReplayMap, std::optional<int> Tick)
{
	const int PreviousCheckpoint = m_ReplayCheckpoint;
	auto PreviousFrame = std::exchange(m_Previous, CFrame{});
	auto CurrentFrame = std::exchange(m_Current, CFrame{});
	const auto aPreviousTeams = std::exchange(m_aReplayTeams, m_PendingReplayTeams.value_or(std::array<int, MAX_CLIENTS>{}));
	const auto PreviousTuning = std::exchange(m_ReplayTuning, m_PendingReplayTuning.value_or(CTuningParams::DEFAULT));
	const auto PreviousSpeedChange = std::exchange(m_ReplaySpeedChange, {});
	const int PreviousHudPlayer = std::exchange(m_ReplayHudPlayer, -1);
	m_PendingReplayTuning.reset();
	m_PendingReplayTeams.reset();
	auto pPreviousReplayMap = std::exchange(m_pReplayMap, std::move(pReplayMap));
	pPlayer->SetListener(this);
	m_pActivatingReplay = pPlayer.get();
	if(!Tick)
		pPlayer->Play();
	const bool Started = Tick ? pPlayer->SetPos(*Tick) : pPlayer->IsPlaying();
	m_pActivatingReplay = nullptr;
	if(!Started)
	{
		pPlayer->Stop();
		m_Previous = std::move(PreviousFrame);
		m_Current = std::move(CurrentFrame);
		m_aReplayTeams = aPreviousTeams;
		m_ReplayTuning = PreviousTuning;
		m_ReplaySpeedChange = PreviousSpeedChange;
		m_ReplayHudPlayer = PreviousHudPlayer;
		m_ReplayCheckpoint = PreviousCheckpoint;
		ReleaseReplayMap(m_pReplayMap);
		m_pReplayMap = std::move(pPreviousReplayMap);
		return Tick ? Localize("Could not seek in the demo.") : Localize("The demo contains no playable frames.");
	}
	if(!m_pPlayer || !m_pPlayer->BaseInfo()->m_Paused)
		pPlayer->Unpause();
	if(m_pPlayer)
	{
		pPlayer->SetSpeedIndex(m_pPlayer->SpeedIndex());
		pPlayer->SetSpeed(m_pPlayer->BaseInfo()->m_Speed);
		if(m_pPlayer->BaseInfo()->m_Paused)
			pPlayer->Pause();
		m_pPlayer->Stop();
	}
	m_pPlayer = std::move(pPlayer);
	m_SliceBegin = m_SliceEnd = -1;
	ReleaseReplayMap(pPreviousReplayMap);
	m_ArchiveBehindPicker.reset();
	if(!m_pReplayParticles)
	{
		m_pReplayParticles = std::make_unique<CParticles>(true);
		m_pReplayParticles->OnInterfacesInit(GameClient());
		m_pReplayParticles->OnInit();
		m_pReplayEffects = std::make_unique<CEffects>(m_pReplayParticles.get());
		m_pReplayEffects->OnInterfacesInit(GameClient());
	}
	ResetReplayEffects();
	GameClient()->m_Sounds.SetViewerAudioActive(true);
	m_WaitingInMenu = false;
	GameClient()->m_Menus.SetActive(false);
	ReleaseGameInput();
	log_info("ddfile/viewer", "opened on server tick %d", Client()->GameTick(0));
	return nullptr;
}

void CViewer::ClearPendingReplay()
{
	if(m_pPendingPlayer && m_pPendingPlayer->IsPlaying())
		m_pPendingPlayer->Stop();
	m_pPendingPlayer.reset();
	m_PendingReplayTuning.reset();
	m_PendingReplayTeams.reset();
	m_SeekAnchor.reset();
	ReleaseReplayMap(m_pPendingReplayMap);
}

std::unique_ptr<CViewer::CReplayMap> CViewer::LoadReplayMap(CDemoPlayer &Player, const CMapInfo &MapInfo)
{
	if(!MapInfo.m_Size || MapInfo.m_Size > MAX_DEMO_BYTES)
		return nullptr;
	const std::unique_ptr<unsigned char, decltype(&std::free)> pData(Player.GetMapData(Storage()), std::free);
	if(!pData || (MapInfo.m_Sha256 && sha256(pData.get(), MapInfo.m_Size) != *MapInfo.m_Sha256))
		return nullptr;
	auto pReplayMap = std::make_unique<CReplayMap>();
	Storage()->CreateFolder(VIEWER_CACHE, IStorage::TYPE_SAVE);
	str_format(pReplayMap->m_aPath, sizeof(pReplayMap->m_aPath), "%s/preview-map-%d-%lld.map", VIEWER_CACHE, process_id(), (long long)time_get());
	IOHANDLE File = Storage()->OpenFile(pReplayMap->m_aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return nullptr;
	const bool Written = io_write(File, pData.get(), MapInfo.m_Size) == MapInfo.m_Size;
	const bool Closed = io_close(File) == 0;
	if(!Written || !Closed || !pReplayMap->m_pMap->Load(MapInfo.m_aName, Storage(), pReplayMap->m_aPath, IStorage::TYPE_SAVE) ||
		pReplayMap->m_pMap->Crc() != MapInfo.m_Crc)
	{
		pReplayMap->m_pMap.reset();
		Storage()->RemoveFile(pReplayMap->m_aPath, IStorage::TYPE_SAVE);
		return nullptr;
	}
	pReplayMap->m_Layers.Init(pReplayMap->m_pMap.get(), false, true);
	pReplayMap->m_Collision.Init(&pReplayMap->m_Layers);
	pReplayMap->m_Images.OnInterfacesInit(GameClient());
	pReplayMap->m_Images.LoadBackground(&pReplayMap->m_Layers, pReplayMap->m_pMap.get(), true);
	pReplayMap->m_Envelope = CEnvelopeState(pReplayMap->m_pMap.get(), false);
	pReplayMap->m_Background.OnInit(Graphics(), TextRender(), RenderMap());
	pReplayMap->m_Background.Load(RENDERTYPE_BACKGROUND, &pReplayMap->m_Layers, &pReplayMap->m_Images, &pReplayMap->m_Envelope, std::nullopt, true);
	pReplayMap->m_Foreground.OnInit(Graphics(), TextRender(), RenderMap());
	pReplayMap->m_Foreground.Load(RENDERTYPE_FOREGROUND, &pReplayMap->m_Layers, &pReplayMap->m_Images, &pReplayMap->m_Envelope, std::nullopt, true);
	log_info("ddfile/viewer", "using the map embedded in the replay");
	return pReplayMap;
}

void CViewer::ReleaseReplayMap(std::unique_ptr<CReplayMap> &pMap)
{
	if(!pMap)
		return;
	pMap->m_Foreground.Clear();
	pMap->m_Background.Clear();
	pMap->m_Images.Unload();
	pMap->m_pMap.reset();
	Storage()->RemoveFile(pMap->m_aPath, IStorage::TYPE_SAVE);
	pMap.reset();
}

std::shared_ptr<IHttpRequest> CViewer::PlayerDemoListRequest(const char *pProject, bool Availability)
{
	char aMap[MAX_MAP_LENGTH * 3 + 1];
	EscapeUrl(aMap, GameClient()->Map()->BaseName());
	char aServer[NETADDR_MAXSTRSIZE * 3 + 1] = "";
	const NETADDR &Address = Client()->ServerAddress();
	if(str_comp(pProject, "auto") == 0 && !net_addr_is_local(&Address))
	{
		char aAddress[NETADDR_MAXSTRSIZE];
		net_addr_str(&Address, aAddress, sizeof(aAddress), true);
		EscapeUrl(aServer, aAddress);
	}
	char aUrl[768];
	str_format(aUrl, sizeof(aUrl), "%s?map=%s&project=%s%s%s%s", PLAYER_DEMOS_API, aMap, pProject, Availability ? "&available=1" : "",
		aServer[0] ? "&server=" : "", aServer);
	auto pRequest = HttpGet(aUrl);
	pRequest->Timeout(CTimeout{4000, 12000, 0, 0});
	pRequest->MaxResponseSize(16 * 1024);
	pRequest->FailOnErrorStatus(false);
	return pRequest;
}

void CViewer::FetchArchive(bool CheckAvailability)
{
	if(m_Archive.m_Source == 0)
	{
		m_OfficialCatalog.Refresh(*Http());
		m_pArchiveRequest = m_OfficialCatalog.RequestRanks(*Http(), GameClient()->Map()->BaseName());
		return;
	}
	else
	{
		m_CheckingAvailability = CheckAvailability || m_LoginTicket.empty() || !m_pArchiveProject;
		m_pArchiveRequest = PlayerDemoListRequest(m_pArchiveProject ? m_pArchiveProject : m_pServerProject, m_CheckingAvailability);
		if(!m_CheckingAvailability)
			AddArchiveAuthorization(*m_pArchiveRequest);
	}
	Http()->Run(m_pArchiveRequest);
}

void CViewer::CancelArchiveRequest()
{
	if(m_pArchiveRequest && !m_OfficialCatalog.IsRanksRequest(m_pArchiveRequest.get()))
		m_pArchiveRequest->Abort();
	m_pArchiveRequest.reset();
	if(m_pUnpackJob)
	{
		m_pUnpackJob->Abort();
		m_pUnpackJob.reset();
		m_aTemporaryDemo[0] = '\0';
	}
	ClearPendingReplay();
	RemoveTemporaryDemo();
	m_OfficialDownload = false;
	m_CheckingAvailability = false;
	m_RenewingDevice = false;
	m_RenewRun = -1;
}

void CViewer::SelectArchive(int Source)
{
	KeepReplayBehindPicker();
	CancelArchiveRequest();
	m_Archive.m_Source = Source;
	if(Source == 1)
		m_pArchiveProject = MenuArchiveProject();
	m_TriedDeviceRenewal = false;
	m_Archive.m_TeamBoard = g_Config.m_ClViewerTeamRank;
	m_Archive.m_Count = 0;
	m_Archive.m_Index = -1;
	m_NextRunIndex = -1;
	m_DDFileAvailable = false;
	m_pArchiveError = nullptr;
	m_OpeningSince = time_get();
	m_ArchivePickerOpen = Source == 1;
	FetchArchive();
}

bool CViewer::ArchiveLoading() const
{
	return m_pArchiveRequest || m_pUnpackJob || m_pPendingPlayer || m_NextSource >= 0 || m_NextRunIndex >= 0;
}

bool CViewer::TryPublicFallback()
{
	if(!std::exchange(m_FallBackToDDNet, false))
		return false;
	m_ArchivePickerOpen = false;
	SelectArchive(0);
	return true;
}

void CViewer::ShowArchiveError(const char *pError)
{
	m_pArchiveError = pError;
	m_ArchivePickerOpen = true;
	m_WaitingInMenu = false;
	GameClient()->m_Menus.SetActive(false);
	ReleaseGameInput();
}

int CViewer::ReadDDFileRuns(const IHttpRequest &Request)
{
	const std::unique_ptr<json_value, decltype(&json_value_free)> pJson(Request.ResultJson(), json_value_free);
	if(!pJson)
		return 0;
	const json_value &Map = (*pJson)["map"];
	const json_value &Runs = (*pJson)["runs"];
	const char *pProject = CanonicalProject((*pJson)["project"]);
	if(Map.type != json_string || std::string_view(Map.u.string.ptr, Map.u.string.length) != GameClient()->Map()->BaseName() ||
		Runs.type != json_array || !pProject || (m_pArchiveProject && str_comp(pProject, m_pArchiveProject) != 0))
		return 0;
	m_pArchiveProject = pProject;
	m_Archive.m_DDNetPlayerDemos = str_comp(pProject, "DDNet") == 0;

	int Count = 0;
	for(unsigned i = 0; i < Runs.u.array.length && Count < (int)m_Archive.m_Runs.size(); ++i)
	{
		const json_value &Run = Runs[i];
		const json_value &Id = Run["id"];
		const json_value &Name = Run["name"];
		SHA256_DIGEST Digest;
		if(Id.type != json_string || Id.u.string.length != SHA256_MAXSTRSIZE - 1 ||
			sha256_from_str(&Digest, Id.u.string.ptr) != 0 || Name.type != json_string)
			continue;
		CArchiveRun Entry;
		sha256_str(Digest, Entry.m_aId, sizeof(Entry.m_aId));
		str_copy(Entry.m_aName, Name.u.string.ptr);
		const json_value &Boards = Run["boards"];
		Entry.m_Rank = BoardPlace(Boards["rank"]);
		Entry.m_TeamRank = BoardPlace(Boards["team"]);
		m_Archive.m_Runs[Count++] = Entry;
	}
	return Count;
}

std::optional<int> CViewer::ReadOfficialRuns(const IHttpRequest &Request)
{
	const auto Recordings = m_OfficialCatalog.ReadRuns(GameClient()->Map()->BaseName(), Request, MAX_ARCHIVE_RUNS / 2);
	if(!Recordings)
		return std::nullopt;

	int Count = 0;
	for(const auto &Recording : *Recordings)
	{
		auto &Run = m_Archive.m_Runs[Count++];
		Run = CArchiveRun{};
		str_copy(Run.m_aName, Recording.m_Name.c_str());
		str_copy(Run.m_aOfficialBlob, Recording.m_Blob.c_str());
		str_copy(Run.m_aOfficialRevision, Recording.m_Revision.c_str());
		Run.m_Camera = Recording.m_Camera;
		Run.m_Rank = Recording.m_Rank;
		Run.m_TeamRank = Recording.m_TeamRank;
	}
	return Count;
}

void CViewer::StartDownload(int RunIndex)
{
	KeepReplayBehindPicker();
	RemoveTemporaryDemo();
	m_Archive.m_Index = RunIndex;
	m_pArchiveError = nullptr;
	m_OpeningSince = time_get();
	Storage()->CreateFolder(VIEWER_CACHE, IStorage::TYPE_SAVE);
	str_format(m_aTemporaryDemo, sizeof(m_aTemporaryDemo), "%s/preview-%d-%lld.demo", VIEWER_CACHE, process_id(), (long long)time_get());
	const CArchiveRun &Run = m_Archive.m_Runs[RunIndex];
	if((Run.m_Rank >= 0) != (Run.m_TeamRank >= 0))
		m_Archive.m_TeamBoard = Run.m_TeamRank >= 0;
	m_OfficialDownload = m_Archive.m_Source == 0;
	char aUrl[512];
	if(m_OfficialDownload)
	{
		str_format(aUrl, sizeof(aUrl), "%s%s%s%s", COfficialReplayCatalog::DEMO_URL, Run.m_aOfficialBlob,
			Run.m_aOfficialRevision[0] ? "?v=" : "", Run.m_aOfficialRevision);
		str_format(m_aCompressedDemo, sizeof(m_aCompressedDemo), "%s.gz", m_aTemporaryDemo);
	}
	else
	{
		char aMap[MAX_MAP_LENGTH * 3 + 1];
		EscapeUrl(aMap, GameClient()->Map()->BaseName());
		str_format(aUrl, sizeof(aUrl), "%s?map=%s&project=%s&run=%s", PLAYER_DEMOS_API, aMap, m_pArchiveProject, Run.m_aId);
	}
	m_pArchiveRequest = HttpGetFile(aUrl, Storage(), m_OfficialDownload ? m_aCompressedDemo : m_aTemporaryDemo, IStorage::TYPE_SAVE);
	AddArchiveAuthorization(*m_pArchiveRequest);
	m_pArchiveRequest->Timeout(CTimeout{4000, m_OfficialDownload ? 240000L : 35000L, 1024, 8});
	m_pArchiveRequest->MaxResponseSize(m_OfficialDownload ? MAX_OFFICIAL_DEMO_BYTES : MAX_DEMO_BYTES);
	m_pArchiveRequest->FailOnErrorStatus(false);
	m_pArchiveRequest->SkipByFileTime(false);
	m_pArchiveRequest->ValidateBeforeOverwrite(true);
	Http()->Run(m_pArchiveRequest);
}

void CViewer::RemoveTemporaryDemo()
{
	if(m_aCompressedDemo[0])
	{
		Storage()->RemoveFile(m_aCompressedDemo, IStorage::TYPE_SAVE);
		m_aCompressedDemo[0] = '\0';
	}
	if(m_aTemporaryDemo[0])
	{
		Storage()->RemoveFile(m_aTemporaryDemo, IStorage::TYPE_SAVE);
		m_aTemporaryDemo[0] = '\0';
	}
}

bool CViewer::ExportCut(const char *pPath, DEMOFUNC_FILTER pfnFilter, void *pUser)
{
	if(!PlaybackVisible())
		return false;
	CDemoEditor Editor;
	Editor.Init(&m_Delta, &m_Delta, Storage());
	return Editor.Slice(m_pPlayer->Filename(), pPath, m_SliceBegin, m_SliceEnd, pfnFilter, pUser);
}

#if defined(CONF_VIDEORECORDER)
const char *CViewer::RenderCut(const char *pCutPath, const char *pVideoName, int SpeedIndex, bool StartPaused)
{
	if(!PlaybackVisible() || IVideo::Current() || m_VideoReturn)
		return Localize("Could not start video rendering.");
	m_VideoReturn = CVideoReturn{std::move(m_pPlayer), std::move(m_pReplayMap), std::move(m_Current),
		std::move(m_Previous), m_ReplayTuning, m_aReplayTeams, m_ReplayCheckpoint, m_SliceBegin, m_SliceEnd};
	ResetPlayback();
	if(const char *pError = PlayLocal(pCutPath, true))
	{
		RestoreAfterVideo();
		return pError;
	}

	m_pPlayer->SetSpeedIndex(SpeedIndex);
	if(!Client()->StartDemoVideo(pVideoName))
	{
		RestoreAfterVideo();
		return Localize("Could not start video rendering.");
	}
	if(StartPaused)
	{
		m_pPlayer->Pause();
		IVideo::Current()->Pause(true);
	}
	return nullptr;
}

void CViewer::RestoreAfterVideo()
{
	auto Saved = std::exchange(m_VideoReturn, std::nullopt);
	ResetPlayback();
	m_pPlayer = std::move(Saved->m_pPlayer);
	m_pReplayMap = std::move(Saved->m_pReplayMap);
	m_Current = std::move(Saved->m_Current);
	m_Previous = std::move(Saved->m_Previous);
	m_ReplayTuning = Saved->m_Tuning;
	m_aReplayTeams = Saved->m_aTeams;
	m_ReplayCheckpoint = Saved->m_Checkpoint;
	m_SliceBegin = Saved->m_SliceBegin;
	m_SliceEnd = Saved->m_SliceEnd;
	m_pPlayer->RefreshPlaybackClock();
	GameClient()->m_Sounds.SetViewerAudioActive(true);
}
#endif

void CViewer::UpdateArchive()
{
	if(!m_pArchiveRequest->Done() || (m_Archive.m_Source == 0 && m_Archive.m_Index < 0 && m_OfficialCatalog.Loading()))
		return;
	const auto pRequest = std::exchange(m_pArchiveRequest, nullptr);
	const int Status = pRequest->State() == EHttpState::DONE ? pRequest->StatusCode() : 0;
	if(std::exchange(m_RenewingDevice, false))
	{
		FinishDeviceRenewal(*pRequest, Status);
		return;
	}
	if(std::exchange(m_CheckingAvailability, false))
	{
		const std::unique_ptr<json_value, decltype(&json_value_free)> pJson(Status == 200 ? pRequest->ResultJson() : nullptr, json_value_free);
		const char *pProject = pJson ? CanonicalProject((*pJson)["project"]) : nullptr;
		const char *pQuery = m_pArchiveProject ? m_pArchiveProject : m_pServerProject;
		const bool Valid = pProject && (str_comp(pQuery, "auto") == 0 || str_comp(pQuery, pProject) == 0) &&
				   (*pJson)["available"].type == json_boolean;
		m_DDFileAvailable = Valid && (*pJson)["available"].u.boolean;
		if(!m_pArchiveProject && m_SharedArchiveMap && !m_DDFileAvailable && (Valid || Status == 404) &&
			str_comp(Valid ? pProject : pQuery, "DDNet") != 0)
		{
			// Keep the server project's own archive rules. The same map can
			// also have independently published recordings under DDNet.
			m_pArchiveProject = "DDNet";
			FetchArchive(true);
			return;
		}
		if(Valid)
		{
			m_pArchiveProject = pProject;
			m_pArchiveError = m_DDFileAvailable ? nullptr : Localize("DDFile has no player demos for this map.");
			if(m_DDFileAvailable && !m_LoginTicket.empty())
			{
				FetchArchive();
				return;
			}
			if(m_DDFileAvailable && StartDeviceRenewal())
				return;
		}
		else
			m_pArchiveError = Status == 404 ? Localize("DDFile has no player demos for this map.") : Localize("The DDFile archive is temporarily unavailable.");
		TryPublicFallback();
		return;
	}
	if(m_Archive.m_Index == -1)
	{
		if(Status == 200 && m_Archive.m_Source == 0)
		{
			const auto Count = ReadOfficialRuns(*pRequest);
			if(!Count)
			{
				ShowArchiveError(Localize("The DDNet archive is temporarily unavailable."));
				return;
			}
			m_Archive.m_Count = *Count;
			if(m_Archive.m_Count == 0)
			{
				m_DDNetHasNoReplay = true;
				if(m_ArchiveBehindPicker)
					ReturnFromArchive();
				else
					ShowArchiveError(Localize("DDNet has no public demo for this map."));
				return;
			}
		}
		else if(Status == 200)
		{
			m_Archive.m_Count = ReadDDFileRuns(*pRequest);
			if(m_Archive.m_Count > 0 && m_Archive.m_DDNetPlayerDemos)
				m_OfficialCatalog.RequestRanks(*Http(), GameClient()->Map()->BaseName());
			m_DDFileAvailable = m_Archive.m_Count > 0;
			if(!m_DDFileAvailable)
			{
				if(!TryPublicFallback())
					ShowArchiveError(Localize("DDFile has no player demos for this map."));
				return;
			}
		}
		if(m_Archive.m_Count > 0)
		{
			const auto Board = BoardRuns(m_Archive, m_Archive.m_TeamBoard);
			StartDownload(Board.m_Count ? Board.m_aIndices[0] : 0);
			return;
		}
		FinishDownload(Status, false);
		return;
	}
	pRequest->OnValidation(Status == 200);
	const bool Ready = Status == 200 && pRequest->State() == EHttpState::DONE;
	if(Ready && m_OfficialDownload)
	{
		// The watch server may serve the original demo at the compressed URL.
		unsigned char aMagic[sizeof(gs_aHeaderMarker)]{};
		IOHANDLE File = Storage()->OpenFile(m_aCompressedDemo, IOFLAG_READ, IStorage::TYPE_SAVE);
		const auto Read = File ? io_read(File, aMagic, sizeof(aMagic)) : 0;
		if(File)
			io_close(File);
		if(Read == sizeof(aMagic) && mem_comp(aMagic, gs_aHeaderMarker, sizeof(aMagic)) == 0)
		{
			const bool Moved = Storage()->RenameFile(m_aCompressedDemo, m_aTemporaryDemo, IStorage::TYPE_SAVE);
			if(Moved)
				m_aCompressedDemo[0] = '\0';
			FinishDownload(Status, Moved);
			return;
		}
		m_pUnpackJob = std::make_shared<CUnpackDemoJob>(*Storage(), m_aCompressedDemo, m_aTemporaryDemo);
		m_aCompressedDemo[0] = '\0';
		Kernel()->RequestInterface<IEngine>()->AddJob(m_pUnpackJob);
		return;
	}
	FinishDownload(Status, Ready, pRequest->ResponseTooLarge());
}

void CViewer::FinishDownload(int Status, bool Ready, bool TooLarge)
{
	if(TooLarge)
	{
		RemoveTemporaryDemo();
		ShowArchiveError(Localize("The demo is too large."));
		return;
	}
	const char *pError = m_Archive.m_Source == 0 ? Localize("The DDNet archive is temporarily unavailable.") : Localize("The DDFile archive is temporarily unavailable.");
	if(Ready)
	{
		bool WrongMap = false;
		pError = PlayLocal(m_aTemporaryDemo, false, m_ViewerPosition, &WrongMap);
		if(!pError)
		{
			if(!m_pPendingPlayer)
				CompleteArchivePlayback();
			return;
		}
		// A source can contain runs on multiple versions of a map. Try the
		// next listed run when the first replay of this source cannot be used.
		if(WrongMap && m_Archive.m_Count > 1 &&
			(!m_ArchiveBehindPicker || m_ArchiveBehindPicker->m_Source != m_Archive.m_Source))
		{
			auto *pRemoved = m_Archive.m_Runs.data() + m_Archive.m_Index;
			std::move(pRemoved + 1, m_Archive.m_Runs.data() + m_Archive.m_Count, pRemoved);
			--m_Archive.m_Count;
			const auto Board = BoardRuns(m_Archive, m_Archive.m_TeamBoard);
			StartDownload(Board.m_Count ? Board.m_aIndices[0] : 0);
			return;
		}
	}
	RemoveTemporaryDemo();
	if(m_Archive.m_Source == 1 && (Status == 401 || Status == 409) && !m_TriedDeviceRenewal)
	{
		if(m_DDFileAvailable && StartDeviceRenewal(m_Archive.m_Index))
			return;
		if(!m_DDFileAvailable && m_Archive.m_Index < 0 && (Status == 401 || !m_DeviceProof.empty()))
		{
			m_LoginTicket.clear();
			FetchArchive();
			return;
		}
	}
	if(Status == 404 && m_Archive.m_Source == 0 && m_Archive.m_Index < 0)
		pError = Localize("DDNet has no public demo for this map.");
	if(m_Archive.m_Source == 1 && Status == 401)
	{
		m_LoginTicket.clear();
		pError = Localize("Sign in to DDFile to watch player demos.");
	}
	else if(m_Archive.m_Source == 1 && Status == 403)
	{
		str_format(m_aArchiveError, sizeof(m_aArchiveError), Localize("These demos require %s access on DDFile."),
			m_pArchiveProject ? m_pArchiveProject : m_pServerProject);
		pError = m_aArchiveError;
	}
	else if(m_Archive.m_Source == 1 && Status == 409)
	{
		m_LoginTicket.clear();
		pError = Localize("Refresh project access in your DDFile account, then sign in again.");
	}
	else if(m_Archive.m_Source == 1 && Status == 404)
		pError = Localize("This demo is no longer available.");
	else if(Status == 429 && m_Archive.m_Source == 0)
		pError = Localize("The DDNet archive is busy. Try again shortly.");
	if(!TryPublicFallback())
		ShowArchiveError(pError);
}

void CViewer::CompleteArchivePlayback()
{
	m_ReplaySpectatorId = SPEC_FOLLOW;
	m_aReplayViewed.fill(false);
	if(m_aPlayingDemo[0])
		Storage()->RemoveFile(m_aPlayingDemo, IStorage::TYPE_SAVE);
	str_copy(m_aPlayingDemo, m_aTemporaryDemo);
	m_aTemporaryDemo[0] = '\0';
	m_TriedDeviceRenewal = false;
	m_FallBackToDDNet = false;
	if(std::exchange(m_SaveArchiveSource, false))
		g_Config.m_ClViewerSource = m_Archive.m_Source;
	m_ArchivePickerOpen = false;
	log_info("ddfile/viewer", "loaded archive demo from %s", m_OfficialDownload ? "ddnet.org" : "ddfile.tw");
}

void CViewer::ReleaseGameInput()
{
	auto &Controls = GameClient()->m_Controls;
	for(int Dummy = 0; Dummy < NUM_DUMMIES; ++Dummy)
	{
		Controls.ResetInput(Dummy);
		Controls.m_aLastData[Dummy].m_Hook = 0;
		Controls.m_aInputData[Dummy].m_Hook = 0;
		Controls.m_aMouseOnAction[Dummy] = false;
		Controls.m_aMousePosOnAction[Dummy] = vec2(0.0f, 0.0f);
	}
}

void CViewer::ResetPlayback()
{
	if(m_pPlayer && m_pPlayer->IsPlaying())
		m_pPlayer->Stop();
	m_pPlayer.reset();
	m_SliceBegin = -1;
	m_SliceEnd = -1;
	ReleaseReplayMap(m_pReplayMap);
	ResetReplayEffects();
	GameClient()->m_Sounds.SetViewerAudioActive(false);
}

void CViewer::Close()
{
	if(!m_ArchiveOpen && !m_pPlayer && !m_pPendingPlayer)
		return;
	CancelArchiveRequest();
	CancelLogin();
	ResetPlayback();
#if defined(CONF_VIDEORECORDER)
	if(m_VideoReturn)
	{
		m_VideoReturn->m_pPlayer->Stop();
		ReleaseReplayMap(m_VideoReturn->m_pReplayMap);
		m_VideoReturn.reset();
	}
#endif
	if(m_aPlayingDemo[0])
	{
		Storage()->RemoveFile(m_aPlayingDemo, IStorage::TYPE_SAVE);
		m_aPlayingDemo[0] = '\0';
	}
	m_ArchiveBehindPicker.reset();
	GameClient()->m_Menus.CloseViewerCutPopup();
	m_ArchiveOpen = false;
	m_Archive.m_Count = 0;
	m_Archive.m_Index = -1;
	m_NextRunIndex = -1;
	m_NextSource = -1;
	m_ArchivePickerOpen = false;
	m_ControlsVisible = true;
	m_Mentions = 0;
	m_ReplaySpectatorId = SPEC_FOLLOW;
	m_ReplayZoom.reset();
	m_aReplayViewed.fill(false);
	m_ReplaySelectorBind = EMPTY_BIND_SLOT;
	m_ReplayScoreboardBind = EMPTY_BIND_SLOT;
	m_WaitingInMenu = false;
	m_FallBackToDDNet = false;
	m_SaveArchiveSource = false;
	m_OfficialDownload = false;
	m_pArchiveError = nullptr;
	m_ViewerPosition.reset();
	Ui()->ClosePopupMenus();
	Ui()->SetHotItem(nullptr);
	Ui()->SetActiveItem(nullptr);
	Ui()->ClearHotkeys();
	ReleaseGameInput();
	log_info("ddfile/viewer", "closed on server tick %d (state %d)", Client()->GameTick(0), Client()->State());
}

void CViewer::OnMention()
{
	if(Active())
		m_Mentions = std::min(10, m_Mentions + 1);
}

void CViewer::OnUpdate()
{
	m_OfficialCatalog.Update(*Engine());
	UpdateMenuAvailability();
	if(GameClient()->m_GameConsole.IsActive())
	{
		m_ReplaySelectorBind = EMPTY_BIND_SLOT;
		m_ReplayScoreboardBind = EMPTY_BIND_SLOT;
	}
	UpdateLogin();
	if(!m_ArchiveOpen && !m_pPlayer && !m_pPendingPlayer)
		return;
	if(Client()->State() != IClient::STATE_ONLINE)
	{
		Close();
		return;
	}
	if(m_WaitingInMenu && !GameClient()->m_Menus.IsActive())
	{
		Close();
		return;
	}
	if(m_NextSource >= 0)
	{
		SelectArchive(std::exchange(m_NextSource, -1));
		return;
	}
	if(m_pArchiveRequest)
	{
		UpdateArchive();
		if(Active() && !m_pPlayer && GameClient()->m_Menus.IsActive())
		{
			m_WaitingInMenu = false;
			GameClient()->m_Menus.SetActive(false);
			ReleaseGameInput();
		}
		return;
	}
	if(m_pUnpackJob)
	{
		if(m_pUnpackJob->State() == IJob::STATE_DONE)
		{
			const bool Ready = m_pUnpackJob->TakeOutput();
			const bool TooLarge = m_pUnpackJob->TooLarge();
			m_pUnpackJob.reset();
			FinishDownload(200, Ready, TooLarge);
		}
		return;
	}
	if(m_NextRunIndex >= 0)
	{
		StartDownload(std::exchange(m_NextRunIndex, -1));
		return;
	}
	if(m_pPendingPlayer)
	{
		FindStartPosition();
		return;
	}
	if(!m_pPlayer || m_ArchiveBehindPicker)
		return;
#if defined(CONF_VIDEORECORDER)
	if(m_VideoReturn && !IVideo::Current())
	{
		RestoreAfterVideo();
		return;
	}
	if(m_VideoReturn)
	{
		IVideo::Current()->NextVideoFrame();
		IVideo::Current()->NextAudioFrameTimeline([this](short *pFinalOut, unsigned Frames) { Sound()->Mix(pFinalOut, Frames); });
	}
#endif
	m_CollectReplayEvents = !m_pPlayer->BaseInfo()->m_Paused;
	m_pPlayer->Update();
	m_CollectReplayEvents = false;
	if(!m_pPlayer->IsPlaying())
	{
#if defined(CONF_VIDEORECORDER)
		if(m_VideoReturn)
		{
			RestoreAfterVideo();
			return;
		}
#endif
		Close();
	}
}

bool CViewer::HandleReplayPlayerKeys(const IInput::CEvent &Event)
{
	const auto Released = [&Event](const CBindSlot &Bind) {
		return Bind != EMPTY_BIND_SLOT && (Event.m_Flags & IInput::FLAG_RELEASE) &&
		       (Event.m_Key == Bind.m_Key || (CBinds::GetModifierMaskOfKey(Event.m_Key) & Bind.m_ModifierMask));
	};
	if(Released(m_ReplayScoreboardBind))
	{
		m_ReplayScoreboardBind = EMPTY_BIND_SLOT;
		return true;
	}

	if(ReplaySelectorOpen())
	{
		if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_ESCAPE)
		{
			m_ReplaySelectorBind = EMPTY_BIND_SLOT;
			return true;
		}
		else if(Released(m_ReplaySelectorBind))
		{
			SelectReplayCamera(m_ReplaySelectorHover, false);
			m_ReplaySelectorBind = EMPTY_BIND_SLOT;
			return true;
		}
	}

	if(!(Event.m_Flags & IInput::FLAG_PRESS) || Event.m_Key == KEY_UNKNOWN ||
		!PlaybackVisible() || m_ArchivePickerOpen || Ui()->IsPopupOpen() ||
		GameClient()->m_GameConsole.IsActive() || GameClient()->m_Menus.ViewerCutPopupOpen())
		return ReplaySelectorOpen();

	const int Modifiers = CBinds::GetModifierMask(Input()) & ~CBinds::GetModifierMaskOfKey(Event.m_Key);
	const auto &Binds = GameClient()->m_Binds;
	const CBindSlot Slot = Binds.GetBindForKeyPress(Event.m_Key, Modifiers);
	const char *pBind = Slot == EMPTY_BIND_SLOT ? "" : Binds.Get(Slot);
	std::string_view Bind = pBind;
	const size_t CommandOffset = std::min(Bind.find_first_not_of(" \t"), Bind.size());
	Bind.remove_prefix(CommandOffset);
	const bool ZoomStep = Bind == "zoom+" || Bind == "zoom-" || Bind.starts_with("zoom+ ") || Bind.starts_with("zoom- ");
	const bool ZoomBind = ZoomStep || Bind == "zoom" || Bind.starts_with("zoom ");
	if((Event.m_Flags & IInput::FLAG_REPEAT) && !ZoomStep)
		return ReplaySelectorOpen();
	if(!ControlsVisible() && str_comp(pBind, "+scoreboard") == 0)
	{
		m_ReplaySelectorBind = EMPTY_BIND_SLOT;
		m_ReplayScoreboardBind = Slot;
		return true;
	}
	if(ReplaySelectorOpen())
		return true;

	if(Event.m_Key == KEY_MOUSE_1 && g_Config.m_ClSpectatorMouseclicks && !ControlsVisible() && m_ReplaySpectatorId != CSpectator::MULTI_VIEW)
	{
		if(m_ReplaySpectatorId == SPEC_FREEVIEW)
			SpectateClosestReplayTee();
		else
			SelectReplayCamera(SPEC_FREEVIEW, false);
		return true;
	}

	const bool EntitiesBind = Bind.starts_with("toggle cl_overlay_entities ") || Bind.starts_with("cl_overlay_entities ");
	const bool Wheel = Event.m_Key == KEY_MOUSE_WHEEL_UP || Event.m_Key == KEY_MOUSE_WHEEL_DOWN;
	// The visible demo controls use the wheel for playback speed.
	if((!ControlsVisible() && EntitiesBind) || (ZoomBind && (!Wheel || !ControlsVisible())))
	{
		if(Bind.find_first_of(";\r\n") == std::string_view::npos)
			Console()->ExecuteLine(pBind + CommandOffset, IConsole::CLIENT_ID_UNSPECIFIED, false);
		return true;
	}

	if(str_comp(pBind, "+spectate") == 0 || str_comp(pBind, "toggle_scoreboard_cursor; +spectate") == 0)
	{
		if(ControlsVisible() || m_ReplayScoreboardBind != EMPTY_BIND_SLOT)
			return false;
		m_ReplaySelectorBind = Slot;
		m_ReplaySelectorHover = CSpectator::NO_SELECTION;
		Ui()->SetActiveItem(nullptr);
		return true;
	}

	const bool Closest = str_comp(pBind, "spectate_closest") == 0;
	const bool Previous = str_comp(pBind, "spectate_previous") == 0;
	if(!Closest && !Previous && str_comp(pBind, "spectate_next") != 0)
		return false;
	// The demo controls also use the left and right arrows by default.
	if(g_Config.m_ClDemoKeyboardShortcuts && (Event.m_Key == KEY_LEFT || Event.m_Key == KEY_RIGHT))
		return false;
	if(Closest)
	{
		SpectateClosestReplayTee();
		return true;
	}
	const int Focus = ReplayFocus();
	const int Direction = Previous ? -1 : 1;
	for(int Step = 1; Step <= MAX_CLIENTS; ++Step)
	{
		const int Id = (Focus + Step * Direction + 2 * MAX_CLIENTS) % MAX_CLIENTS;
		if(m_Current.m_aCharacters[Id])
		{
			SelectReplayCamera(Id, false);
			break;
		}
	}
	return true;
}

bool CViewer::OnInput(const IInput::CEvent &Event)
{
	if(!Active())
		return false;
#if defined(CONF_VIDEORECORDER)
	if(m_VideoReturn && (Event.m_Flags & IInput::FLAG_PRESS))
	{
		if(Event.m_Key == KEY_ESCAPE)
			RestoreAfterVideo();
		else if(Event.m_Key == KEY_SPACE && m_pPlayer)
		{
			if(m_pPlayer->BaseInfo()->m_Paused)
				m_pPlayer->Unpause();
			else
				m_pPlayer->Pause();
			if(IVideo::Current())
				IVideo::Current()->Pause(m_pPlayer->BaseInfo()->m_Paused);
		}
		return true;
	}
#endif
	if(HandleReplayPlayerKeys(Event))
		return true;
	if((Event.m_Flags & IInput::FLAG_PRESS) && Event.m_Key == KEY_ESCAPE)
	{
		if(Ui()->IsPopupOpen())
			Ui()->ClosePopupMenus();
		else if(GameClient()->m_Menus.CloseViewerCutPopup())
			Ui()->ClearHotkeys();
		else if(m_ArchivePickerOpen)
			ReturnFromArchive();
		else if(PlaybackVisible())
		{
			m_ControlsVisible = !m_ControlsVisible;
			m_ReplayScoreboardBind = EMPTY_BIND_SLOT;
			Ui()->SetHotItem(nullptr);
			Ui()->SetActiveItem(nullptr);
		}
		return true;
	}
	Ui()->OnInput(Event);
	return true;
}

bool CViewer::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(!Active())
		return false;
	if(m_ReplaySpectatorId == SPEC_FREEVIEW && PlaybackVisible() && !ControlsVisible() &&
		!ReplaySelectorOpen() && !m_ArchivePickerOpen)
	{
		const int Sensitivity = CursorType == IInput::CURSOR_MOUSE ? g_Config.m_InpMousesens : g_Config.m_InpControllerSens;
		m_ReplayCameraCenter += vec2(x, y) * (m_ReplayCameraZoom * Sensitivity / 100.0f);
		const auto &Collision = m_pReplayMap ? m_pReplayMap->m_Collision : *GameClient()->Collision();
		m_ReplayCameraCenter.x = std::clamp(m_ReplayCameraCenter.x, -201.0f * 32, (Collision.GetWidth() + 201.0f) * 32.0f);
		m_ReplayCameraCenter.y = std::clamp(m_ReplayCameraCenter.y, -201.0f * 32, (Collision.GetHeight() + 201.0f) * 32.0f);
		return true;
	}
	Ui()->ConvertMouseMove(&x, &y, CursorType);
	if(ReplaySelectorOpen())
		m_ReplaySelectorMouse += vec2(x, y);
	else
		Ui()->OnCursorMove(x, y);
	return true;
}

void CViewer::OnDemoPlayerSnapshot(void *pData, int Size, int Tick)
{
	ReadSnapshot(pData, Size, Tick, m_CollectReplayEvents);
}

void CViewer::OnDemoPlayerRepeatedSnapshot(void *pData, int Size, int Tick)
{
	ReadSnapshot(pData, Size, Tick, false);
}

void CViewer::ReadSnapshot(void *pData, int Size, int Tick, bool CollectEvents)
{
	const auto *pSnapshot = static_cast<const CSnapshot *>(pData);
	if(!pSnapshot->IsValid(Size))
		return;
	if(m_pPendingPlayer)
	{
		ReadSeekSnapshot(*pSnapshot, Tick);
		return;
	}
	std::swap(m_Previous, m_Current);
	m_Current.m_aCharacters = {};
	m_Current.m_aAppearance = {};
	m_Current.m_aPlayerInfos = {};
	m_Current.m_TimeScore = true;
	m_Current.m_SpectatorInfo.reset();
	m_Current.m_MapBestTime.reset();
	m_Current.m_aCameraInfo = {};
	m_Current.m_aAimTargets = {};
	m_Current.m_aExtendedCharacters = {};
	m_Current.m_GameInfoEx.reset();
	m_Current.m_vProjectiles.clear();
	m_Current.m_vPickups.clear();
	m_Current.m_vLasers.clear();
	m_Current.m_LocalId = -1;
	m_Current.m_GameInfo.reset();
	CCollision *pCollision = m_pReplayMap ? &m_pReplayMap->m_Collision : GameClient()->Collision();
	CUnpacker Unpacker;
	for(int i = 0; i < pSnapshot->NumItems(); ++i)
	{
		const auto *pItem = pSnapshot->GetItem(i);
		const int Id = pItem->Id();
		const int Type = pSnapshot->GetItemType(i);
		if(Type <= 0)
			continue;
		Unpacker.Reset(pItem->Data(), pSnapshot->GetItemSize(i));
		const void *pObject = m_NetObjects.SecureUnpackObj(Type, &Unpacker);
		if(!pObject)
			continue;
		if(Id < MAX_CLIENTS)
		{
			auto &Appearance = m_Current.m_aAppearance[Id];
			switch(Type)
			{
			case NETOBJTYPE_CHARACTER:
			{
				auto Character = *static_cast<const CNetObj_Character *>(pObject);
				if(!in_range(Character.m_X, -MAX_SCENE_COORDINATE, MAX_SCENE_COORDINATE) ||
					!in_range(Character.m_Y, -MAX_SCENE_COORDINATE, MAX_SCENE_COORDINATE))
					break;
				EvolveReplayCharacter(Character, Tick, *pCollision);
				m_Current.m_aCharacters[Id] = Character;
				break;
			}
			case NETOBJTYPE_PLAYERINFO:
			{
				auto &Info = m_Current.m_aPlayerInfos[Id].emplace(*static_cast<const CNetObj_PlayerInfo *>(pObject));
				Info.m_ClientId = Id;
				if(Info.m_Local)
					m_Current.m_LocalId = Id;
				break;
			}
			case NETOBJTYPE_CLIENTINFO:
			{
				const auto &Info = *static_cast<const CNetObj_ClientInfo *>(pObject);
				IntsToStr(Info.m_aName, std::size(Info.m_aName), Appearance.m_aName, sizeof(Appearance.m_aName));
				IntsToStr(Info.m_aClan, std::size(Info.m_aClan), Appearance.m_aClan, sizeof(Appearance.m_aClan));
				IntsToStr(Info.m_aSkin, std::size(Info.m_aSkin), Appearance.m_aSkin, sizeof(Appearance.m_aSkin));
				if(!CSkin::IsValidName(Appearance.m_aSkin))
					str_copy(Appearance.m_aSkin, "default");
				Appearance.m_Country = in_range(Info.m_Country, CountryCode::MINIMUM, CountryCode::MAXIMUM) ? Info.m_Country : CountryCode::DEFAULT;
				Appearance.m_CustomColors = Info.m_UseCustomColor != 0;
				Appearance.m_BodyColor = Info.m_ColorBody;
				Appearance.m_FeetColor = Info.m_ColorFeet;
				break;
			}
			case NETOBJTYPE_DDNETCHARACTER:
			{
				const auto &Character = *static_cast<const CNetObj_DDNetCharacter *>(pObject);
				Appearance.m_Frozen = Character.m_FreezeEnd != 0;
				m_Current.m_aAimTargets[Id] = vec2(Character.m_TargetX, Character.m_TargetY);
				m_Current.m_aExtendedCharacters[Id] = Character;
				break;
			}
			case NETOBJTYPE_DDNETSPECTATORINFO:
			{
				const auto &Camera = *static_cast<const CNetObj_DDNetSpectatorInfo *>(pObject);
				if(Camera.m_HasCameraInfo && Camera.m_Zoom > 0)
					m_Current.m_aCameraInfo[Id] = Camera;
				break;
			}
			case NETOBJTYPE_DDNETPLAYER:
			{
				const auto &Info = *static_cast<const CNetObj_DDNetPlayer *>(pObject);
				Appearance.m_Inactive = (Info.m_Flags & (EXPLAYERFLAG_AFK | EXPLAYERFLAG_PAUSED)) != 0;
				Appearance.m_Paused = (Info.m_Flags & EXPLAYERFLAG_PAUSED) != 0;
				Appearance.m_FinishTimeSeconds = Info.m_FinishTimeSeconds;
				Appearance.m_FinishTimeMillis = Info.m_FinishTimeMillis;
				break;
			}
			}
		}

		switch(Type)
		{
		case NETOBJTYPE_GAMEINFO:
			m_Current.m_GameInfo = *static_cast<const CNetObj_GameInfo *>(pObject);
			break;
		case NETOBJTYPE_SPECTATORINFO:
			m_Current.m_SpectatorInfo = *static_cast<const CNetObj_SpectatorInfo *>(pObject);
			break;
		case NETOBJTYPE_MAPBESTTIME:
			m_Current.m_MapBestTime = *static_cast<const CNetObj_MapBestTime *>(pObject);
			break;
		case NETOBJTYPE_GAMEINFOEX:
			m_Current.m_GameInfoEx = *static_cast<const CNetObj_GameInfoEx *>(pObject);
			m_Current.m_TimeScore = (m_Current.m_GameInfoEx->m_Flags & GAMEINFOFLAG_TIMESCORE) != 0;
			break;
		case NETOBJTYPE_PROJECTILE:
		case NETOBJTYPE_DDRACEPROJECTILE:
		case NETOBJTYPE_DDNETPROJECTILE:
			m_Current.m_vProjectiles.emplace_back(Id, ExtractProjectileInfo(Type, pObject, nullptr, nullptr));
			break;
		case NETOBJTYPE_PICKUP:
		case NETOBJTYPE_DDNETPICKUP:
			m_Current.m_vPickups.emplace_back(pItem->Key(), ExtractPickupInfo(Type, pObject, nullptr));
			break;
		case NETOBJTYPE_LASER:
		case NETOBJTYPE_DDNETLASER:
			m_Current.m_vLasers.push_back(ExtractLaserInfo(Type, pObject, nullptr, nullptr));
			break;
		default:
			if(CollectEvents)
				CaptureReplayEvent(Type, pObject);
			break;
		}
	}
	std::sort(m_Current.m_vPickups.begin(), m_Current.m_vPickups.end(), [](const auto &A, const auto &B) { return A.first < B.first; });
	const int Id = RecordedPlayer();
	if(Id >= 0 && m_Current.m_aCharacters[Id])
	{
		const auto &Character = *m_Current.m_aCharacters[Id];
		const auto &Previous = m_Previous.m_aCharacters[Id];
		m_ReplayCheckpoint = CheckpointAt(*pCollision, vec2(Character.m_X, Character.m_Y), m_ReplayCheckpoint,
			Previous ? std::optional<vec2>(vec2(Previous->m_X, Previous->m_Y)) : std::nullopt);
	}
	const auto *pPlayback = m_pActivatingReplay ? m_pActivatingReplay : m_pPlayer.get();
	const int Focus = ReplayHudFocus();
	if(Focus != m_ReplayHudPlayer || pPlayback->Info()->m_PreviousTick < 0)
		m_ReplaySpeedChange = {};
	m_ReplayHudPlayer = Focus;
	if(Focus >= 0)
	{
		const auto &Current = *m_Current.m_aCharacters[Focus];
		const auto &Previous = m_Previous.m_aCharacters[Focus];
		m_ReplaySpeedChange.Update(Previous ? *Previous : Current, Current, pPlayback->Info()->m_IntraTick);
	}
}

void CViewer::OnDemoPlayerMessage(void *pData, int Size)
{
	CUnpacker Unpacker;
	Unpacker.Reset(pData, Size);
	const int Header = Unpacker.GetInt();
	if(Unpacker.Error() || (Header & 1))
		return;
	const int Msg = Header != 0 ? Header >> 1 : g_UuidManager.UnpackUuid(&Unpacker);
	if(Msg == NETMSGTYPE_SV_TUNEPARAMS)
	{
		CTuningParams Tuning;
		for(int i = 0; i < CTuningParams::Num(); ++i)
		{
			const int Value = Unpacker.GetInt();
			if(Unpacker.Error())
				break;
			Tuning.NetworkArray()[i] = Value;
		}
		if(m_pPendingPlayer)
		{
			if(!m_PendingReplayTuning)
				m_PendingReplayTuning = Tuning;
		}
		else
		{
			m_ReplayTuning = Tuning;
		}
		return;
	}
	if(Msg == NETMSGTYPE_SV_TEAMSSTATE || Msg == NETMSGTYPE_SV_TEAMSSTATELEGACY)
	{
		std::array<int, MAX_CLIENTS> aTeams{};
		for(auto &Team : aTeams)
		{
			const int Value = Unpacker.GetInt();
			if(Unpacker.Error() || !in_range(Value, (int)TEAM_FLOCK, NUM_DDRACE_TEAMS - 1))
				break;
			Team = Value;
		}
		if(m_pPendingPlayer)
		{
			if(!m_PendingReplayTeams)
				m_PendingReplayTeams = aTeams;
		}
		else
		{
			m_aReplayTeams = aTeams;
		}
		return;
	}
	if(!m_CollectReplayEvents || Msg != NETMSGTYPE_SV_SOUNDGLOBAL)
		return;
	const auto *pSound = static_cast<const CNetMsg_Sv_SoundGlobal *>(m_NetObjects.SecureUnpackMsg(NETMSGTYPE_SV_SOUNDGLOBAL, &Unpacker));
	if(pSound)
		QueueReplayEvent(NETEVENTTYPE_SOUNDGLOBAL, vec2(0, 0), pSound->m_SoundId);
}

void CViewer::QueueReplayEvent(int Type, vec2 Pos, int Value)
{
	const int Tick = m_pPlayer->BaseInfo()->m_CurrentTick;
	if(Tick >= 0 && m_QueuedEvents.size() < 512 &&
		in_range(Pos.x, -static_cast<float>(MAX_SCENE_COORDINATE), static_cast<float>(MAX_SCENE_COORDINATE)) &&
		in_range(Pos.y, -static_cast<float>(MAX_SCENE_COORDINATE), static_cast<float>(MAX_SCENE_COORDINATE)))
		m_QueuedEvents.push_back({Tick, Type, Pos, Value});
}

void CViewer::CaptureReplayEvent(int Type, const void *pObject)
{
	switch(Type)
	{
	case NETEVENTTYPE_EXPLOSION:
	case NETEVENTTYPE_HAMMERHIT:
	case NETEVENTTYPE_SPAWN:
	case NETEVENTTYPE_BIRTHDAY:
	case NETEVENTTYPE_FINISH:
	{
		const auto &Event = *static_cast<const CNetEvent_Common *>(pObject);
		QueueReplayEvent(Type, vec2(Event.m_X, Event.m_Y));
		break;
	}
	case NETEVENTTYPE_DEATH:
	{
		const auto &Event = *static_cast<const CNetEvent_Death *>(pObject);
		QueueReplayEvent(Type, vec2(Event.m_X, Event.m_Y), Event.m_ClientId);
		break;
	}
	case NETEVENTTYPE_SOUNDWORLD:
	{
		const auto &Event = *static_cast<const CNetEvent_SoundWorld *>(pObject);
		QueueReplayEvent(Type, vec2(Event.m_X, Event.m_Y), Event.m_SoundId);
		break;
	}
	case NETEVENTTYPE_MAPSOUNDWORLD:
	{
		const auto &Event = *static_cast<const CNetEvent_MapSoundWorld *>(pObject);
		QueueReplayEvent(Type, vec2(Event.m_X, Event.m_Y), Event.m_SoundId);
		break;
	}
	}
}

void CViewer::StopReplayVoices()
{
	for(const auto &Voice : m_vReplayVoices)
		Sound()->StopVoice(Voice);
	m_vReplayVoices.clear();
}

void CViewer::ResetReplayEffects()
{
	m_ReplayCursor.Reset();
	m_ReplayCheckpoint = -1;
	m_QueuedEvents.clear();
	m_LastEffectTick.reset();
	StopReplayVoices();
	if(m_pReplayParticles)
		m_pReplayParticles->OnReset();
}

void CViewer::PlayReplayEvent(const CReplayEvent &Event, bool PlaySound)
{
	int WorldSound = -1;
	switch(Event.m_Type)
	{
	case NETEVENTTYPE_EXPLOSION: m_pReplayEffects->Explosion(Event.m_Pos, 1.0f); break;
	case NETEVENTTYPE_HAMMERHIT:
		m_pReplayEffects->HammerHit(Event.m_Pos, 1.0f, 0.0f);
		WorldSound = SOUND_HAMMER_HIT;
		break;
	case NETEVENTTYPE_SPAWN:
		m_pReplayEffects->PlayerSpawn(Event.m_Pos, 1.0f, 0.0f);
		WorldSound = SOUND_PLAYER_SPAWN;
		break;
	case NETEVENTTYPE_DEATH:
	{
		ColorRGBA Color(1.0f, 1.0f, 1.0f);
		if(in_range(Event.m_Value, MAX_CLIENTS - 1))
		{
			const auto &Appearance = m_Current.m_aAppearance[Event.m_Value];
			Color = Appearance.m_CustomColors ?
					color_cast<ColorRGBA>(ColorHSLA(Appearance.m_BodyColor).UnclampLighting(ColorHSLA::DARKEST_LGT)) :
					GameClient()->m_Skins.Find(Appearance.m_aSkin)->m_BloodColor;
		}
		m_pReplayEffects->PlayerDeath(Event.m_Pos, Color, 1.0f);
		break;
	}
	case NETEVENTTYPE_BIRTHDAY:
	case NETEVENTTYPE_FINISH:
		m_pReplayEffects->Confetti(Event.m_Pos, 1.0f);
		break;
	case NETEVENTTYPE_SOUNDWORLD: WorldSound = Event.m_Value; break;
	}

	if(!PlaySound)
		return;
	auto &Sounds = GameClient()->m_Sounds;
	ISound::CVoiceHandle Voice;
	if(Event.m_Type == NETEVENTTYPE_MAPSOUNDWORLD)
		Voice = GameClient()->m_MapSounds.PlayAt(CSounds::CHN_VIEWER_MAP, Event.m_Value, Event.m_Pos);
	else if(g_Config.m_SndGame)
	{
		if(Event.m_Type == NETEVENTTYPE_SOUNDGLOBAL)
			Voice = Sounds.Play(CSounds::CHN_VIEWER_GLOBAL, Event.m_Value, 1.0f);
		else if(WorldSound >= 0 &&
			(WorldSound != SOUND_GUN_FIRE || g_Config.m_SndGun) &&
			(WorldSound != SOUND_PLAYER_PAIN_LONG || g_Config.m_SndLongPain))
			Voice = Sounds.PlayAt(CSounds::CHN_VIEWER_WORLD, WorldSound, 1.0f, Event.m_Pos);
	}
	if(Voice.IsValid())
	{
		const size_t Index = Voice.Id();
		if(Index >= m_vReplayVoices.size())
			m_vReplayVoices.resize(Index + 1);
		m_vReplayVoices[Index] = Voice;
	}
}

void CViewer::RenderReplayEvents(vec2 Center, double Tick)
{
	constexpr double TickSpeed = static_cast<double>(SERVER_TICK_SPEED);
	GameClient()->m_Sounds.UpdateViewerAudio(Center);
	const bool Paused = m_ArchiveBehindPicker || m_pPlayer->BaseInfo()->m_Paused;
	if(Paused)
		StopReplayVoices();
	if(!m_LastEffectTick)
		m_LastEffectTick = m_QueuedEvents.empty() ? Tick : std::min(Tick, static_cast<double>(m_QueuedEvents.front().m_Tick));
	m_pReplayEffects->SetReplayClock(*m_LastEffectTick, Paused ? *m_LastEffectTick : Tick);
	auto Advance = [&](double Until) {
		if(Until > *m_LastEffectTick)
		{
			const double Seconds = (Until - *m_LastEffectTick) / TickSpeed;
			m_pReplayParticles->Update(static_cast<float>(std::min(Seconds, 2.0)));
			m_LastEffectTick = Until;
		}
	};
	while(!m_QueuedEvents.empty() && m_QueuedEvents.front().m_Tick <= Tick)
	{
		const auto Event = m_QueuedEvents.front();
		m_QueuedEvents.pop_front();
		const double Age = (Tick - Event.m_Tick) / TickSpeed;
		if(Age >= 2.0)
			continue;
		Advance(Event.m_Tick);
		PlayReplayEvent(Event, !Paused && Age < 0.2);
	}
	Advance(Tick);
}

const CNetObj_Character &CViewer::PreviousCharacter(int Id) const
{
	const auto &Current = *m_Current.m_aCharacters[Id];
	const auto &Previous = m_Previous.m_aCharacters[Id];
	if(Previous && distance(vec2(Previous->m_X, Previous->m_Y), vec2(Current.m_X, Current.m_Y)) <= 128.0f)
		return *Previous;
	return Current;
}

vec2 CViewer::CharacterPosition(int Id) const
{
	const auto &Current = *m_Current.m_aCharacters[Id];
	const auto &Previous = PreviousCharacter(Id);
	return mix(vec2(Previous.m_X, Previous.m_Y), vec2(Current.m_X, Current.m_Y), std::clamp(m_pPlayer->Info()->m_IntraTick, 0.0f, 1.0f));
}

int CViewer::RecordedPlayer() const
{
	const auto &Archive = DisplayedArchive();
	if(Archive.m_Index >= 0 && Archive.m_Runs[Archive.m_Index].m_Camera >= 0)
		return Archive.m_Runs[Archive.m_Index].m_Camera;
	return m_Current.m_LocalId;
}

int CViewer::ReplayFocus() const
{
	if(m_ReplaySpectatorId >= 0 && m_Current.m_aCharacters[m_ReplaySpectatorId])
		return m_ReplaySpectatorId;
	if(m_ReplaySpectatorId == SPEC_FOLLOW && m_Current.m_SpectatorInfo)
	{
		const int Id = m_Current.m_SpectatorInfo->m_SpectatorId;
		if(in_range(Id, 0, MAX_CLIENTS - 1) && m_Current.m_aCharacters[Id])
			return Id;
	}
	const int Recorded = RecordedPlayer();
	if(Recorded >= 0 && m_Current.m_aCharacters[Recorded])
		return Recorded;
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
		if(m_Current.m_aCharacters[Id])
			return Id;
	return -1;
}

int CViewer::ReplayHudFocus() const
{
	if(m_ReplaySpectatorId == SPEC_FREEVIEW || m_ReplaySpectatorId == CSpectator::MULTI_VIEW ||
		(m_ReplaySpectatorId == SPEC_FOLLOW && m_Current.m_SpectatorInfo && m_Current.m_SpectatorInfo->m_SpectatorId == SPEC_FREEVIEW))
		return -1;
	return ReplayFocus();
}

int CViewer::ReplaySuperTeam() const
{
	const int NumTeams = m_Current.m_GameInfoEx && m_Current.m_GameInfoEx->m_Version >= 12 ? m_Current.m_GameInfoEx->m_NumDDRaceTeams : LEGACY_TEAM_SUPER + 1;
	return in_range<int>(NumTeams, 2, NUM_DDRACE_TEAMS) ? NumTeams - 1 : TEAM_SUPER;
}

bool CViewer::IsOtherReplayTeam(int Id) const
{
	const int Focus = ReplayHudFocus();
	if(m_Current.m_LocalId < 0 || Focus < 0 || Id == Focus)
		return false;

	const int Team = m_aReplayTeams[Id];
	const int FocusTeam = m_aReplayTeams[Focus];
	const int SuperTeam = ReplaySuperTeam();
	const auto IsSolo = [&](int ClientId) {
		const auto &Extended = m_Current.m_aExtendedCharacters[ClientId];
		return Extended && (Extended->m_Flags & CHARACTERFLAG_SOLO);
	};
	if(m_ReplaySpectatorId == SPEC_FOLLOW && !m_Current.m_SpectatorInfo && (IsSolo(Id) || IsSolo(Focus)))
		return true;
	return Team != SuperTeam && FocusTeam != SuperTeam && Team != FocusTeam;
}

bool CViewer::CanUseAutoCamera() const
{
	const int Focus = ReplayFocus();
	return m_ReplaySpectatorId != SPEC_FREEVIEW && m_ReplaySpectatorId != CSpectator::MULTI_VIEW &&
	       Focus >= 0 && m_Current.m_aCameraInfo[Focus].has_value();
}

void CViewer::ReadSeekSnapshot(const CSnapshot &Snapshot, int Tick)
{
	int Id = m_Archive.m_Index >= 0 ? m_Archive.m_Runs[m_Archive.m_Index].m_Camera : -1;
	CUnpacker Unpacker;
	if(Id < 0)
	{
		for(int i = 0; i < Snapshot.NumItems(); ++i)
		{
			const auto *pItem = Snapshot.GetItem(i);
			if(pItem->Id() >= MAX_CLIENTS || pItem->InternalType() != NETOBJTYPE_PLAYERINFO)
				continue;
			Unpacker.Reset(pItem->Data(), Snapshot.GetItemSize(i));
			const auto *pInfo = static_cast<const CNetObj_PlayerInfo *>(m_NetObjects.SecureUnpackObj(NETOBJTYPE_PLAYERINFO, &Unpacker));
			if(pInfo && pInfo->m_Local)
			{
				Id = pItem->Id();
				break;
			}
		}
	}
	for(int i = 0; Id >= 0 && i < Snapshot.NumItems(); ++i)
	{
		const auto *pItem = Snapshot.GetItem(i);
		if(pItem->Id() != Id || pItem->InternalType() != NETOBJTYPE_CHARACTER)
			continue;
		Unpacker.Reset(pItem->Data(), Snapshot.GetItemSize(i));
		const auto *pCharacter = static_cast<const CNetObj_Character *>(m_NetObjects.SecureUnpackObj(NETOBJTYPE_CHARACTER, &Unpacker));
		if(!pCharacter || !in_range(pCharacter->m_X, -MAX_SCENE_COORDINATE, MAX_SCENE_COORDINATE) ||
			!in_range(pCharacter->m_Y, -MAX_SCENE_COORDINATE, MAX_SCENE_COORDINATE))
			break;

		auto Character = *pCharacter;
		auto &Collision = m_pPendingReplayMap ? m_pPendingReplayMap->m_Collision : *GameClient()->Collision();
		EvolveReplayCharacter(Character, Tick, Collision);
		const vec2 Position(Character.m_X, Character.m_Y);
		m_SeekCheckpoint = CheckpointAt(Collision, Position, m_SeekCheckpoint, m_PreviousSeekPosition);
		m_PreviousSeekPosition = Position;
		++m_PositionSamples;
		const int Steps = m_SeekRegion.Steps(Position);
		if(Steps < 0)
			return;
		const float Distance = length_squared(Position - m_SeekAnchor->m_Position);
		const int WantedCheckpoint = m_SeekAnchor->m_Checkpoint;
		const auto Quality = [WantedCheckpoint](int PathLength, float DistanceSquared, int Checkpoint) {
			const bool Near = PathLength <= 6 && DistanceSquared < MAX_POSITION_DISTANCE * MAX_POSITION_DISTANCE;
			return std::tuple(!Near, WantedCheckpoint >= 0 && WantedCheckpoint != Checkpoint, Near ? 0 : PathLength, DistanceSquared);
		};
		if(Quality(Steps, Distance, m_SeekCheckpoint) < Quality(m_BestPositionSteps, m_BestPositionDistance, m_BestPositionCheckpoint))
		{
			m_BestPositionDistance = Distance;
			m_BestPositionSteps = Steps;
			m_BestPositionTick = Tick;
			m_BestPositionCheckpoint = m_SeekCheckpoint;
		}
		return;
	}
	m_PreviousSeekPosition.reset();
}

void CViewer::FindStartPosition()
{
	using Clock = std::chrono::steady_clock;
	const auto SliceEnd = Clock::now() + std::chrono::milliseconds(3);
	do
	{
		const bool Perfect = m_BestPositionDistance == 0.0f &&
				     (m_SeekAnchor->m_Checkpoint < 0 || m_BestPositionCheckpoint == m_SeekAnchor->m_Checkpoint);
		const bool TimedOut = Clock::now() >= m_PositionDeadline;
		if(!Perfect && !TimedOut && m_pPendingPlayer->ReadNextTick())
			continue;
		auto pPlayer = std::move(m_pPendingPlayer);
		const int FirstTick = pPlayer->BaseInfo()->m_FirstTick;
		const int LeadIn = m_ArchiveBehindPicker ? 0 : SERVER_TICK_SPEED;
		const int WantedTick = m_BestPositionTick >= 0 ? std::max(FirstTick, m_BestPositionTick - LeadIn) : FirstTick;
		m_SeekAnchor.reset();
		const char *pError = ActivateReplay(std::move(pPlayer), std::move(m_pPendingReplayMap), WantedTick);
		if(pError)
		{
			RemoveTemporaryDemo();
			ShowArchiveError(pError);
			return;
		}
		m_ReplayCheckpoint = m_BestPositionCheckpoint;
		const bool Matched = m_BestPositionTick >= 0;
		log_info("ddfile/viewer", "position search finished: matched=%d, start offset=%d ticks, distance=%.1f, path=%d tiles, samples=%d, timeout=%d",
			Matched, WantedTick - FirstTick, Matched ? std::sqrt(m_BestPositionDistance) : -1.0f,
			Matched ? m_BestPositionSteps : -1, m_PositionSamples, TimedOut);
		CompleteArchivePlayback();
		return;
	} while(Clock::now() < SliceEnd);
}

void CViewer::OnRender()
{
	if(!Active())
		return;
	const CScreenRect SavedScreen = Graphics()->GetScreen();
	if(m_pPlayer)
	{
		const CGameInfo Mode = ReplayGameInfo();
		RenderDemoScene(Mode);
		RenderReplayHud(Mode);
		RenderReplayCursor();
	}
	RenderPlaybackUi();
	Graphics()->MapScreen(SavedScreen);
}

void CViewer::SpectateClosestReplayTee()
{
	if(m_ReplaySpectatorId == CSpectator::MULTI_VIEW)
		return;

	const int Focus = m_ReplaySpectatorId == SPEC_FREEVIEW ? -1 : ReplayFocus();
	vec2 Position = m_ReplayCameraCenter;
	if(Focus >= 0)
	{
		const auto &Character = *m_Current.m_aCharacters[Focus];
		Position = vec2(Character.m_X, Character.m_Y);
	}

	std::array<const CNetObj_Character *, MAX_CLIENTS> aCharacters{};
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		if(Id != Focus && m_Current.m_aCharacters[Id] && m_Current.m_aPlayerInfos[Id] &&
			m_Current.m_aPlayerInfos[Id]->m_Team != TEAM_SPECTATORS)
			aCharacters[Id] = &*m_Current.m_aCharacters[Id];
	}
	SelectReplayCamera(CSpectator::FindClosestTee(Position, aCharacters), false);
}

void CViewer::SelectReplayCamera(int Id, bool Click)
{
	if(Id == CSpectator::NO_SELECTION)
		return;
	if(m_ReplaySpectatorId == CSpectator::MULTI_VIEW && Id >= 0)
	{
		if(Click)
			m_aReplayViewed[Id] = !m_aReplayViewed[Id];
		return;
	}
	if(Id == CSpectator::MULTI_VIEW && m_ReplaySpectatorId != CSpectator::MULTI_VIEW)
	{
		const int Focus = ReplayFocus();
		const int Team = Focus >= 0 ? m_aReplayTeams[Focus] : TEAM_FLOCK;
		for(int PlayerId = 0; PlayerId < MAX_CLIENTS; ++PlayerId)
			m_aReplayViewed[PlayerId] = m_Current.m_aPlayerInfos[PlayerId].has_value() && m_aReplayTeams[PlayerId] == Team;
	}
	m_ReplaySpectatorId = Id;
}

void CViewer::UpdateReplayMultiView(vec2 &Center, float &Zoom)
{
	vec2 Min = Center, Max = Center;
	float Speed = 0.0f;
	int Count = 0;
	const bool AnyViewed = std::any_of(m_aReplayViewed.begin(), m_aReplayViewed.end(), [](bool Viewed) { return Viewed; });
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		if(!m_Current.m_aCharacters[Id] || (AnyViewed && !m_aReplayViewed[Id]))
			continue;
		const vec2 Pos = CharacterPosition(Id);
		Min = Count ? vec2(std::min(Min.x, Pos.x), std::min(Min.y, Pos.y)) : Pos;
		Max = Count ? vec2(std::max(Max.x, Pos.x), std::max(Max.y, Pos.y)) : Pos;
		const auto &Character = *m_Current.m_aCharacters[Id];
		Speed += length(vec2(Character.m_VelX, Character.m_VelY)) / 256.0f;
		++Count;
	}
	if(Count == 0)
		return;
	Center = (Min + Max) / 2.0f;
	Zoom = CCamera::MultiViewBaseZoom(Graphics()->ScreenAspect(), Max - Min, Speed / Count);
}

bool CViewer::ZoomReplay(float Value, float Min, float Max, bool Relative)
{
	if(!PlaybackVisible())
		return false;
	const float Base = m_ReplayZoom ? m_ReplayZoom->m_Target : m_ReplayCameraZoom;
	const float Target = Relative ? Base * Value : Value;
	if(!std::isfinite(Target) || Target < Min || Target > Max)
		return true;

	m_ReplayZoom = CReplayZoom{m_ReplayCameraZoom, Target, Client()->LocalTime()};
	m_AutoCamera = false;

	auto &Camera = GameClient()->m_Camera;
	if(Camera.ZoomAllowed())
	{
		Camera.SetZoom(Target, std::max(g_Config.m_ClSmoothZoomTime, 1), true);
		Camera.m_AutoSpecCamera = false;
		Camera.m_ZoomSet = true;
	}
	return true;
}

CGameInfo CViewer::ReplayGameInfo() const
{
	return CGameClient::GetGameInfo(m_Current.m_GameInfoEx ? &*m_Current.m_GameInfoEx : nullptr,
		m_Current.m_GameInfoEx ? sizeof(CNetObj_GameInfoEx) : 0, nullptr);
}

float CViewer::ReplayTargetAngle(int Id) const
{
	const auto &Current = *m_Current.m_aCharacters[Id];
	const auto &Previous = m_Previous.m_aCharacters[Id] ? *m_Previous.m_aCharacters[Id] : Current;
	const float Intra = std::clamp(m_pPlayer->Info()->m_IntraTick, 0.0f, 1.0f);
	const vec2 *pCurrentTarget = m_Current.HasAim(Id) ? &m_Current.m_aAimTargets[Id] : nullptr;
	const vec2 *pPreviousTarget = m_Previous.m_aExtendedCharacters[Id] ? &m_Previous.m_aAimTargets[Id] : nullptr;
	return CPlayers::GetSnapshotTargetAngle(Previous, Current, Intra, pPreviousTarget, pCurrentTarget);
}

void CViewer::RenderReplayHookCollisions(const CScreenRect &Screen, const CCollision &MapCollision, int Id, float Zoom)
{
	const auto &Character = *m_Current.m_aCharacters[Id];
	const bool Local = Id == m_Current.m_LocalId;
	const bool Aim = (Character.m_PlayerFlags & PLAYERFLAG_AIM) != 0;

	// Archived tuning can be arbitrary. Bound work in the pixel-by-pixel map collision query.
	if(m_ReplayTuning.m_HookLength > 32768.0f || m_ReplayTuning.m_HookFireSpeed > 1024.0f)
		return;

	const auto &Owner = m_Current.m_aExtendedCharacters[Id];
	const int OwnerFlags = Owner ? Owner->m_Flags : 0;
	const float Alpha = IsOtherReplayTeam(Id) ? g_Config.m_ClShowOthersAlpha / 100.0f : 1.0f;
	const int SuperTeam = ReplaySuperTeam();
	const std::function<std::optional<vec2>(int)> GetPosition = [&](int OtherId) -> std::optional<vec2> {
		if(OtherId == Id || !m_Current.m_aCharacters[OtherId] || !m_Current.m_aPlayerInfos[OtherId])
			return std::nullopt;

		const auto &Other = m_Current.m_aExtendedCharacters[OtherId];
		const int OtherFlags = Other ? Other->m_Flags : 0;
		const int Team = m_aReplayTeams[Id], OtherTeam = m_aReplayTeams[OtherId];
		const bool SameTeam = Team == OtherTeam || Team == SuperTeam || OtherTeam == SuperTeam;
		if(!((OwnerFlags | OtherFlags) & CHARACTERFLAG_SUPER) &&
			(!SameTeam || ((OwnerFlags | OtherFlags) & CHARACTERFLAG_SOLO) || (OwnerFlags & CHARACTERFLAG_HOOK_HIT_DISABLED)))
			return std::nullopt;
		return CharacterPosition(OtherId);
	};
	GameClient()->m_Players.RenderHookCollLine(Screen, MapCollision, m_ReplayTuning,
		{CharacterPosition(Id), direction(ReplayTargetAngle(Id)), Zoom, Alpha, SERVER_TICK_SPEED, Local, Aim},
		[&](vec2 From, vec2 To, vec2 &End, vec2 *pHitPlayer) {
			return CGameClient::IntersectCharacter(From, To, End, pHitPlayer, GetPosition);
		});
}

void CViewer::RenderDemoScene(const CGameInfo &Mode)
{
	const int Focus = ReplayFocus();
	vec2 Center = Focus < 0 ? GameClient()->m_Camera.m_Center : CharacterPosition(Focus);
	const auto &Playback = *m_pPlayer->Info();
	const float Intra = std::clamp(Playback.m_IntraTick, 0.0f, 1.0f);
	float Zoom = 1.0f;
	if(m_ReplaySpectatorId == SPEC_FREEVIEW)
	{
		Center = m_ReplayCameraCenter;
		Zoom = m_ReplayCameraZoom;
	}
	else if(m_ReplaySpectatorId == CSpectator::MULTI_VIEW)
		UpdateReplayMultiView(Center, Zoom);
	else if(AutoCamera() && CanUseAutoCamera())
	{
		const auto &Camera = *m_Current.m_aCameraInfo[Focus];
		const auto &Previous = m_Previous.m_aCameraInfo[Focus];
		const int PreviousZoom = Previous ? Previous->m_Zoom : Camera.m_Zoom;
		Zoom = std::clamp(mix((float)PreviousZoom, (float)Camera.m_Zoom, Intra) / 1000.0f, 0.1f, 20.0f);
		const auto Target = mix(m_Previous.m_aAimTargets[Focus], m_Current.m_aAimTargets[Focus], Intra);
		const float TargetLength = length(Target);
		if(TargetLength > 0.0001f)
		{
			const float Offset = std::max(TargetLength - Camera.m_Deadzone, 0.0f) * (Camera.m_FollowFactor / 100.0f);
			Center += normalize_pre_length(Target, TargetLength) * std::min(Offset, 350.0f * Zoom);
		}
	}
	if(m_ReplaySpectatorId == SPEC_FOLLOW && m_Current.m_SpectatorInfo &&
		(m_Current.m_LocalId < 0 || m_Current.m_SpectatorInfo->m_SpectatorId == SPEC_FREEVIEW))
	{
		const auto &Info = *m_Current.m_SpectatorInfo;
		Center = vec2(Info.m_X, Info.m_Y);
	}
	if(m_ReplayZoom)
	{
		const auto &Manual = *m_ReplayZoom;
		const float Progress = g_Config.m_ClSmoothZoomTime > 0 ?
					       std::clamp((Client()->LocalTime() - Manual.m_Start) * 1000.0f / g_Config.m_ClSmoothZoomTime, 0.0f, 1.0f) :
					       1.0f;
		Zoom = mix(Manual.m_From, Manual.m_Target, Progress * Progress * (3.0f - 2.0f * Progress));
	}
	m_ReplayCameraCenter = Center;
	m_ReplayCameraZoom = Zoom;
	const float Tick = mix((float)Playback.m_PreviousTick, (float)Playback.m_Info.m_CurrentTick, Intra);
	constexpr float TickSpeed = static_cast<float>(SERVER_TICK_SPEED);
	const float Time = std::max(0.0f, Tick - Playback.m_Info.m_FirstTick) / TickSpeed;
	const float MapSeconds = (Tick - (m_Current.m_GameInfo ? m_Current.m_GameInfo->m_RoundStartTick : Playback.m_Info.m_FirstTick)) / TickSpeed;
	const auto MapTime = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::duration<float>(MapSeconds));
	auto &Background = GameClient()->m_Background;
	// A replay can use a different version of the current map.
	const bool UseRecordedMap = m_pReplayMap && str_comp(g_Config.m_ClBackgroundEntities, CURRENT_MAP) == 0;
	if(UseRecordedMap || !Background.RenderMapAt(Center, Zoom, MapTime))
	{
		if(m_pReplayMap)
		{
			const auto Type = UseRecordedMap && Background.ShouldRenderMap() ? RENDERTYPE_BACKGROUND_FORCE : RENDERTYPE_BACKGROUND;
			m_pReplayMap->Render(Type, Center, Zoom, MapTime);
		}
		else
			GameClient()->m_MapLayersBackground.RenderAt(Center, Zoom, MapTime);
	}
	const CScreenRect Screen = Graphics()->MapScreenToWorld(Center.x, Center.y, 100.0f, 100.0f, 100.0f, 0.0f, 0.0f, Graphics()->ScreenAspect(), Zoom);
	Graphics()->MapScreen(Screen);
	RenderReplayEvents(Center, Tick);
	m_pReplayParticles->RenderGroup(CParticles::GROUP_PROJECTILE_TRAIL);
	auto &Items = GameClient()->m_Items;
	for(const auto &[Id, Projectile] : m_Current.m_vProjectiles)
		Items.RenderRecordedProjectile(Projectile, Id, Screen, Tick, *m_pReplayEffects);
	for(const auto &[Id, Pickup] : m_Current.m_vPickups)
	{
		const auto &Previous = m_Previous.m_vPickups;
		const auto It = std::lower_bound(Previous.begin(), Previous.end(), Id, [](const auto &Item, int Key) { return Item.first < Key; });
		const auto Pos = It != Previous.end() && It->first == Id ? mix(It->second.m_Pos, Pickup.m_Pos, Intra) : Pickup.m_Pos;
		if(Screen.Inside(Pos))
			Items.RenderRecordedPickup(Pickup, Pos, Time);
	}
	for(const auto &Laser : m_Current.m_vLasers)
		Items.RenderRecordedLaser(Laser, Screen, Tick);

	auto &Players = GameClient()->m_Players;
	const auto &MapCollision = m_pReplayMap ? m_pReplayMap->m_Collision : *GameClient()->Collision();
	std::vector<std::pair<int, CTeeRenderInfo>> vTees;
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		if(!m_Current.m_aCharacters[Id])
			continue;
		const auto &Character = *m_Current.m_aCharacters[Id];
		const auto &Appearance = m_Current.m_aAppearance[Id];
		auto &RenderInfo = vTees.emplace_back(Id, CTeeRenderInfo{}).second;
		RenderInfo.Apply(GameClient()->m_Skins.Find(Appearance.m_aSkin));
		RenderInfo.ApplyColors(Appearance.m_CustomColors, Appearance.m_BodyColor, Appearance.m_FeetColor);
		RenderInfo.m_Size = 64.0f;
		if(Appearance.m_Frozen)
			RenderInfo.m_TeeRenderFlags |= TEE_NO_WEAPON;
		if(g_Config.m_ClShowNinja && (Appearance.m_Frozen || Character.m_Weapon == WEAPON_NINJA))
		{
			RenderInfo.ApplySkin(Players.NinjaTeeRenderInfo()->TeeRenderInfo());
			RenderInfo.ApplyColors(false, 0, 0);
		}
	}
	for(const auto &[Id, RenderInfo] : vTees)
	{
		const auto &Character = *m_Current.m_aCharacters[Id];
		if(Character.m_HookState <= 0)
			continue;
		vec2 HookPos(Character.m_HookX, Character.m_HookY);
		const int Hooked = Character.m_HookedPlayer;
		if(Hooked >= 0 && Hooked < MAX_CLIENTS && m_Current.m_aCharacters[Hooked])
			HookPos = CharacterPosition(Hooked);
		else
		{
			const auto &Previous = PreviousCharacter(Id);
			if(Previous.m_HookState > 0 && Previous.m_HookedPlayer == Hooked)
				HookPos = mix(vec2(Previous.m_HookX, Previous.m_HookY), HookPos, Intra);
		}
		Players.RenderRecordedHook(Screen, RenderInfo, CharacterPosition(Id), HookPos);
	}
	for(const auto &[Id, RenderInfo] : vTees)
	{
		const auto &Character = *m_Current.m_aCharacters[Id];
		const float AttackTime = std::max(0.0f, Tick - Character.m_AttackTick) / TickSpeed;
		if(Mode.m_AllowHookColl)
			RenderReplayHookCollisions(Screen, MapCollision, Id, Zoom);
		Players.RenderRecordedTee(Screen, PreviousCharacter(Id), Character, RenderInfo, Intra, AttackTime, m_Current.m_aAppearance[Id].m_Inactive);
		if(m_Current.m_aAppearance[Id].m_Frozen && Screen.Inside(CharacterPosition(Id)))
			m_pReplayEffects->FreezingFlakes(CharacterPosition(Id), vec2(32.0f, 32.0f), 1.0f);
	}
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	Graphics()->QuadsSetRotation(0);
	if(m_pReplayMap)
		m_pReplayMap->Render(RENDERTYPE_FOREGROUND, Center, Zoom, MapTime);
	else
		GameClient()->m_MapLayersForeground.RenderAt(Center, Zoom, MapTime);
	Graphics()->MapScreen(Screen);
	m_pReplayParticles->RenderGroup(CParticles::GROUP_EXPLOSIONS);
	m_pReplayParticles->RenderGroup(CParticles::GROUP_EXTRA);
	m_pReplayParticles->RenderGroup(CParticles::GROUP_GENERAL);
	if(g_Config.m_ClShowFreezeBars)
	{
		CScreenRect FreezeScreen = Screen;
		FreezeScreen.Expand(120.0f);
		for(const auto &[Id, RenderInfo] : vTees)
		{
			const auto &Extended = m_Current.m_aExtendedCharacters[Id];
			const vec2 Position = CharacterPosition(Id);
			if(m_Current.HasAim(Id) && FreezeScreen.Inside(Position))
				GameClient()->m_FreezeBars.RenderFreezeBar(Position, Playback.m_Info.m_CurrentTick, Extended->m_FreezeStart, Extended->m_FreezeEnd,
					Extended->m_Flags & CHARACTERFLAG_IN_FREEZE, IsOtherReplayTeam(Id));
		}
	}
	const vec2 Aim = Focus >= 0 ? CharacterPosition(Focus) + m_Current.m_aAimTargets[Focus] : Center;
	for(const auto &[Id, RenderInfo] : vTees)
	{
		const vec2 Position = CharacterPosition(Id);
		if(!Screen.Inside(Position))
			continue;
		const auto &Appearance = m_Current.m_aAppearance[Id];
		const float Alpha = g_Config.m_ClNamePlatesAlways ? 1.0f :
								    std::clamp(1.0f - std::pow(distance(Aim, Position) / 200.0f, 16.0f), 0.0f, 1.0f);
		GameClient()->m_NamePlates.RenderRecordedNamePlate(Id, Position, Appearance.m_aName, Appearance.m_aClan, Id == m_Current.m_LocalId, Alpha, *m_Current.m_aCharacters[Id]);
	}
	Graphics()->SetColor(1.0f, 1.0f, 1.0f, 1.0f);
	Graphics()->QuadsSetRotation(0);
}

void CViewer::RenderReplaySelector()
{
	std::array<CSpectator::CReplayPlayer, MAX_CLIENTS> aPlayers = {};
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		if(!m_Current.m_aCharacters[Id] && !m_Current.m_aPlayerInfos[Id])
			continue;
		const auto &Appearance = m_Current.m_aAppearance[Id];
		auto &Player = aPlayers[Id];
		if(m_Current.m_aPlayerInfos[Id])
			Player.m_Info = *m_Current.m_aPlayerInfos[Id];
		Player.m_Info.m_ClientId = Id;
		Player.m_Team = m_aReplayTeams[Id];
		Player.m_Active = m_Current.m_aCharacters[Id].has_value();
		Player.m_Viewed = m_aReplayViewed[Id];
		Player.m_pName = Appearance.m_aName;
		Player.m_Tee.Apply(GameClient()->m_Skins.Find(Appearance.m_aSkin));
		Player.m_Tee.ApplyColors(Appearance.m_CustomColors, Appearance.m_BodyColor, Appearance.m_FeetColor);
		Player.m_Tee.m_Size = 64.0f;
	}
	const bool HasFollow = RecordedPlayer() >= 0 || m_Current.m_SpectatorInfo.has_value();
	GameClient()->m_Spectator.RenderReplaySelector(aPlayers.data(), m_ReplaySpectatorId, m_ReplaySelectorMouse, m_ReplaySelectorHover, HasFollow);
	if(Input()->KeyPress(KEY_MOUSE_1))
		SelectReplayCamera(m_ReplaySelectorHover, true);
}

void CViewer::RenderReplayScoreboard()
{
	std::array<CScoreboard::CReplayPlayer, MAX_CLIENTS> aPlayers{};
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		if(!m_Current.m_aPlayerInfos[Id])
			continue;
		const auto &Appearance = m_Current.m_aAppearance[Id];
		auto &Player = aPlayers[Id];
		Player.m_pInfo = &*m_Current.m_aPlayerInfos[Id];
		Player.m_pName = Appearance.m_aName;
		Player.m_pClan = Appearance.m_aClan;
		Player.m_Country = Appearance.m_Country;
		Player.m_FinishTimeSeconds = Appearance.m_FinishTimeSeconds;
		Player.m_FinishTimeMillis = Appearance.m_FinishTimeMillis;
		Player.m_Tee.Apply(GameClient()->m_Skins.Find(Appearance.m_aSkin));
		Player.m_Tee.ApplyColors(Appearance.m_CustomColors, Appearance.m_BodyColor, Appearance.m_FeetColor);
		Player.m_Tee.m_Size = 64.0f;
	}
	GameClient()->m_Scoreboard.RenderReplay(m_pPlayer->GetMapInfo()->m_aName, aPlayers, ReplayFocus(), m_Current.m_TimeScore, m_Current.m_MapBestTime ? &*m_Current.m_MapBestTime : nullptr);
}

void CViewer::RenderReplayHud(const CGameInfo &Mode)
{
	if(!m_Current.m_GameInfo)
		return;
	const auto &Playback = *m_pPlayer->Info();
	const int Focus = ReplayHudFocus();
	CHud::CMovementInformation Movement;
	CHud::CReplayHud ReplayHud;
	if(Focus < 0)
	{
		Movement.m_Pos = m_ReplayCameraCenter / 32.0f;
	}
	else
	{
		const auto &Current = *m_Current.m_aCharacters[Focus];
		ReplayHud.m_pCharacter = &Current;
		if(m_Current.m_aExtendedCharacters[Focus])
			ReplayHud.m_pExtended = &*m_Current.m_aExtendedCharacters[Focus];
		const auto &Previous = m_Previous.m_aCharacters[Focus] ? *m_Previous.m_aCharacters[Focus] : Current;
		const float Intra = std::clamp(Playback.m_IntraTick, 0.0f, 1.0f);
		const float Angle = ReplayTargetAngle(Focus);
		Movement = CHud::CalculateMovementInformation(Previous, Current, Intra, Angle, SERVER_TICK_SPEED, m_ReplayTuning);
	}
	ReplayHud.m_SpectatorId = m_ReplaySpectatorId;
	if(m_ReplaySpectatorId == SPEC_FOLLOW && m_Current.m_SpectatorInfo)
		ReplayHud.m_SpectatorId = m_Current.m_SpectatorInfo->m_SpectatorId;
	if(in_range(ReplayHud.m_SpectatorId, 0, MAX_CLIENTS - 1))
	{
		if(Focus == ReplayHud.m_SpectatorId)
			ReplayHud.m_pSpectatorName = m_Current.m_aAppearance[Focus].m_aName;
		else
			ReplayHud.m_SpectatorId = SPEC_FOLLOW;
	}
	const auto &MapCollision = m_pReplayMap ? m_pReplayMap->m_Collision : *GameClient()->Collision();
	const bool ScoreboardActive = m_ReplayScoreboardBind != EMPTY_BIND_SLOT && !m_ArchivePickerOpen;
	GameClient()->m_Hud.RenderReplay(*m_Current.m_GameInfo, Playback.m_Info.m_CurrentTick, Movement, Focus < 0,
		Focus == m_ReplayHudPlayer ? m_ReplaySpeedChange : CHud::CSpeedChange{}, ScoreboardActive, ReplayHud, Mode, MapCollision);
}

void CViewer::RenderReplayCursor()
{
	const int Focus = ReplayHudFocus();
	if(Focus < 0 || !m_Current.HasAim(Focus) || !m_Current.m_aPlayerInfos[Focus] ||
		(!g_Config.m_Debug && m_Current.m_aAppearance[Focus].m_Paused))
	{
		m_ReplayCursor.Reset();
		return;
	}

	const auto &Playback = *m_pPlayer->Info();
	const auto &Camera = m_Current.m_aCameraInfo[Focus];
	const bool HasPreviousTarget = m_Previous.m_aExtendedCharacters[Focus].has_value();
	m_ReplayCursor.Update(Focus, m_Current.m_aCharacters[Focus]->m_Weapon, CharacterPosition(Focus), m_Current.m_aAimTargets[Focus],
		HasPreviousTarget ? &m_Previous.m_aAimTargets[Focus] : nullptr, Playback.m_Info.m_CurrentTick,
		std::clamp(Playback.m_IntraTick, 0.0f, 1.0f), Playback.m_IntraTickSincePrev, Playback.m_Info.m_Paused,
		Camera ? Camera->m_Deadzone : 0.0f, Camera ? Camera->m_FollowFactor : 0.0f, Camera ? Camera->m_Zoom / 1000.0f : 1.0f);
	GameClient()->m_Hud.RenderSpectatorCursor(m_ReplayCursor, m_ReplayCameraCenter, m_ReplayCameraZoom);
}

void CViewer::RenderPlaybackUi()
{
	Ui()->MapScreen();
	Ui()->StartCheck();
	Ui()->SetMouseSlow(false);
	Ui()->Update();
	CUIRect Screen = *Ui()->Screen();
	auto &Menus = GameClient()->m_Menus;
	bool Return = false;
	if(PlaybackVisible() && m_ReplayScoreboardBind != EMPTY_BIND_SLOT && !m_ArchivePickerOpen)
		RenderReplayScoreboard();
	if(PlaybackVisible() || ShowWaitingControls())
	{
#if defined(CONF_VIDEORECORDER)
		if(!RenderingVideo() && !Menus.RenderViewerVideoPopup(Screen))
#endif
			Return = Menus.RenderDemoPlayer(Screen, PlaybackVisible() ? m_pPlayer.get() : nullptr, true);
	}
	if(m_ArchivePickerOpen && (!m_pPlayer || m_ArchiveBehindPicker))
	{
		RenderArchivePicker(Screen);
	}
	else if(ReplaySelectorOpen())
	{
		RenderReplaySelector();
		Ui()->MapScreen();
	}
	if(PlaybackVisible() && m_Mentions > 0
#if defined(CONF_VIDEORECORDER)
		&& !RenderingVideo()
#endif
	)
	{
		CUIRect Mentions;
		Screen.HSplitTop(120.0f, nullptr, &Mentions);
		Mentions.HSplitTop(14.0f, &Mentions, nullptr);
		Mentions.VMargin(12.0f, &Mentions);
		Ui()->DoLabelMentions(Mentions, m_Mentions, TEXTALIGN_ML);
	}
	Ui()->RenderPopupMenus();
	if((!PlaybackVisible() || ControlsVisible())
#if defined(CONF_VIDEORECORDER)
		&& !RenderingVideo()
#endif
	)
	{
		RenderTools()->RenderCursor(Ui()->MousePos(), 24.0f);
	}
	Ui()->FinishCheck();
	Ui()->ClearHotkeys();
	if(Return)
		Close();
}

void CViewer::SwitchArchive()
{
	if(m_ArchivePickerOpen || !CanSwitchArchive())
		return;
	const int Source = 1 - m_Archive.m_Source;
	KeepReplayBehindPicker();
	m_SaveArchiveSource = true;
	m_ArchivePickerOpen = true;
	m_NextSource = Source;
}

void CViewer::ReturnFromArchive()
{
	CancelLogin();
	m_SaveArchiveSource = false;
	if(m_ArchiveBehindPicker)
	{
		CancelArchiveRequest();
		m_Archive = *m_ArchiveBehindPicker;
		m_ArchiveBehindPicker.reset();
		m_ArchivePickerOpen = false;
		m_NextSource = m_NextRunIndex = -1;
		m_pArchiveError = nullptr;
		m_pPlayer->RefreshPlaybackClock();
		Ui()->SetActiveItem(nullptr);
		Ui()->SetHotItem(nullptr);
		Ui()->ClearHotkeys();
	}
	else if(m_Archive.m_Source == 1 && !m_DDNetHasNoReplay)
		m_NextSource = 0;
	else
	{
		Close();
	}
}

void CViewer::KeepReplayBehindPicker()
{
	if(!m_ArchiveBehindPicker && PlaybackVisible())
	{
		const int Id = ReplayFocus();
		const int Checkpoint = Id == RecordedPlayer() ? m_ReplayCheckpoint : -1;
		m_ViewerPosition = Id >= 0 && m_Current.m_aCharacters[Id] ?
					   std::optional<CReplayAnchor>(CReplayAnchor{CharacterPosition(Id), Checkpoint}) :
					   std::nullopt;
		m_ArchiveBehindPicker = m_Archive;
		Ui()->ClosePopupMenus();
		Ui()->SetActiveItem(nullptr);
		Ui()->SetHotItem(nullptr);
		Ui()->ClearHotkeys();
	}
}

CViewer::CBoardRuns CViewer::BoardRuns(const CArchiveSelection &Archive, bool Team)
{
	CBoardRuns Result;
	const auto Place = [&](int Index) {
		const auto &Run = Archive.m_Runs[Index];
		return Team ? Run.m_TeamRank : Run.m_Rank;
	};
	const auto Order = [&](int Index) {
		const int Rank = Place(Index);
		return std::pair(Rank > 0 ? Rank : 1000000001, Index);
	};
	const int Count = std::min(Archive.m_Count, MAX_ARCHIVE_RUNS);
	for(int Index = 0; Index < Count; ++Index)
	{
		if(Place(Index) < 0)
			continue;
		const auto Key = Order(Index);
		int Position = Result.m_Count;
		while(Position > 0 && Key < Order(Result.m_aIndices[Position - 1]))
		{
			Result.m_aIndices[Position] = Result.m_aIndices[Position - 1];
			--Position;
		}
		Result.m_aIndices[Position] = Index;
		++Result.m_Count;
	}
	return Result;
}

void CViewer::FormatCurrentBoard(char *pBuffer, int BufferSize) const
{
	const auto &Archive = DisplayedArchive();
	if(Archive.m_Index < 0)
	{
		pBuffer[0] = '\0';
		return;
	}

	const auto &Run = Archive.m_Runs[Archive.m_Index];
	const auto Rank = BoardRuns(Archive, false);
	const auto Team = BoardRuns(Archive, true);
	const bool Shared = Rank.m_Count == 1 && Team.m_Count == 1 && Rank.m_aIndices[0] == Team.m_aIndices[0];
	const auto VisiblePlace = [](int Place) {
		return Place > 0 && Place <= COfficialReplayCatalog::DISPLAY_RANK_LIMIT ? Place : -1;
	};
	int RankPlace = VisiblePlace(Run.m_Rank);
	int TeamPlace = VisiblePlace(Run.m_TeamRank);

	if(Archive.m_Source == 1 && Archive.m_DDNetPlayerDemos && m_Current.m_LocalId >= 0 &&
		m_Current.m_aPlayerInfos[m_Current.m_LocalId])
	{
		const int LocalId = m_Current.m_LocalId;
		const char *pMap = GameClient()->Map()->BaseName();
		const std::string_view Player = m_Current.m_aAppearance[LocalId].m_aName;
		if(Run.m_Rank >= 0 && (Shared || !Archive.m_TeamBoard))
			RankPlace = m_OfficialCatalog.PlayerDemoRank(pMap, Run.m_aName, Player);
		if(Run.m_TeamRank >= 0 && (Shared || Archive.m_TeamBoard) &&
			m_aReplayTeams[LocalId] > TEAM_FLOCK && m_aReplayTeams[LocalId] < TEAM_SUPER)
		{
			std::array<std::string_view, MAX_CLIENTS> aPlayers;
			int Count = 0;
			for(int Id = 0; Id < MAX_CLIENTS; ++Id)
			{
				if(m_aReplayTeams[Id] != m_aReplayTeams[LocalId])
					continue;
				const auto &Info = m_Current.m_aPlayerInfos[Id];
				aPlayers[Count++] = Info && Info->m_Team != TEAM_SPECTATORS ? m_Current.m_aAppearance[Id].m_aName : "";
			}
			std::sort(aPlayers.begin(), aPlayers.begin() + Count);
			if(Count > 1 && !aPlayers.front().empty())
				TeamPlace = m_OfficialCatalog.PlayerDemoRank(pMap, Run.m_aName, Player, std::span(aPlayers.data(), Count));
		}
	}

	const auto Format = [](char *pLabel, int Size, const char *pBoard, int Place) {
		if(Place > 0)
			str_format(pLabel, Size, "%s %d", pBoard, Place);
		else
			str_copy(pLabel, pBoard, Size);
	};
	if(Shared && (RankPlace > 0 || TeamPlace > 0))
	{
		char aRank[64], aTeam[64];
		Format(aRank, sizeof(aRank), BoardName(0, -1), RankPlace);
		Format(aTeam, sizeof(aTeam), BoardName(-1, 0), TeamPlace);
		str_format(pBuffer, BufferSize, "%s / %s", aRank, aTeam);
		return;
	}
	const char *pBoard = BoardName(Shared || !Archive.m_TeamBoard ? Run.m_Rank : -1,
		Shared || Archive.m_TeamBoard ? Run.m_TeamRank : -1);
	Format(pBuffer, BufferSize, pBoard, Archive.m_TeamBoard ? TeamPlace : RankPlace);
}

int CViewer::ReplaySeries(int &Position) const
{
	const auto &Archive = DisplayedArchive();
	const auto Board = BoardRuns(Archive, Archive.m_TeamBoard);
	Position = 0;
	for(int Index = 0; Index < Board.m_Count; ++Index)
	{
		if(Board.m_aIndices[Index] == Archive.m_Index)
			Position = Index + 1;
	}
	return Board.m_Count;
}

void CViewer::SwitchRun()
{
	int Position;
	const int Count = ReplaySeries(Position);
	if(m_ArchivePickerOpen || !Position || Count < 2)
		return;
	const auto Board = BoardRuns(m_Archive, m_Archive.m_TeamBoard);
	KeepReplayBehindPicker();
	m_ArchivePickerOpen = true;
	m_NextRunIndex = Board.m_aIndices[Position % Count];
}

int CViewer::OtherBoardRun() const
{
	const auto &Archive = DisplayedArchive();
	if(Archive.m_Index < 0)
		return -1;
	const auto Other = BoardRuns(Archive, !Archive.m_TeamBoard);
	if(!Other.m_Count)
		return -1;
	if(Other.m_Count == 1 && Other.m_aIndices[0] == Archive.m_Index &&
		BoardRuns(Archive, Archive.m_TeamBoard).m_Count == 1)
		return -1;
	return Other.m_aIndices[0];
}

void CViewer::SwitchBoard()
{
	const int Index = OtherBoardRun();
	if(m_ArchivePickerOpen || Index < 0)
		return;
	if(Index != m_Archive.m_Index)
	{
		KeepReplayBehindPicker();
		m_ArchivePickerOpen = true;
		m_NextRunIndex = Index;
	}
	m_Archive.m_TeamBoard = !m_Archive.m_TeamBoard;
	g_Config.m_ClViewerTeamRank = m_Archive.m_TeamBoard;
}

void CViewer::RenderArchivePicker(CUIRect Screen)
{
	if(!m_ArchiveOpen || !m_ArchivePickerOpen || ArchiveLoading())
		return;

	const bool SigningIn = m_Archive.m_Source == 1 && m_aLoginCode[0];
	const bool ShowSignIn = m_Archive.m_Source == 1 && !SigningIn && m_DDFileAvailable && m_LoginTicket.empty() && m_DeviceProof.empty();
	const bool ShowDDFile = m_Archive.m_Source == 0 && m_DDNetHasNoReplay && m_MenuHasDDFile && !m_ArchiveBehindPicker;
	const bool ShowRetry = !ShowDDFile && m_pArchiveError && !SigningIn && !ShowSignIn;
	const float Width = std::min(ShowSignIn || SigningIn ? 270.0f : 345.0f, Screen.w - 24.0f);
	const float Height = 75.0f;
	CUIRect Panel{Screen.x + (Screen.w - Width) / 2.0f, Screen.y + (Screen.h - Height) / 2.0f, Width, Height};
	Panel.Draw(ColorRGBA(0.10f, 0.11f, 0.13f, 0.97f), IGraphics::CORNER_ALL, 7.0f);
	Panel.Margin(9.0f, &Panel);

	char aLoginStatus[192];
	const char *pStatus = m_pArchiveError;
	if(SigningIn)
	{
		str_format(aLoginStatus, sizeof(aLoginStatus), Localize("Confirm code %s in your browser"), m_aLoginCode);
		pStatus = aLoginStatus;
	}
	else if(!pStatus)
		pStatus = Localize("Sign in to DDFile to watch player demos.");

	CUIRect Status;
	Panel.HSplitTop(27.0f, &Status, &Panel);
	SLabelProperties StatusProps;
	StatusProps.m_MaxWidth = Status.w;
	Ui()->DoLabel(&Status, pStatus, 11.0f, TEXTALIGN_MC, StatusProps);
	auto &Menus = GameClient()->m_Menus;

	CUIRect Actions, Return;
	Panel.HSplitBottom(22.0f, nullptr, &Actions);
	if(ShowSignIn || ShowRetry || ShowDDFile)
	{
		Actions.VSplitMid(&Actions, &Return, 8.0f);
		static CButtonContainer s_Action;
		if(Menus.DoButton_Menu(&s_Action, ShowSignIn ? Localize("Sign in") : ShowDDFile ? "DDFile" :
												  Localize("Retry"),
			   0, &Actions))
		{
			if(ShowSignIn)
				StartLogin();
			else if(ShowDDFile)
			{
				m_SaveArchiveSource = true;
				m_NextSource = 1;
			}
			else if(m_Archive.m_Index >= 0 && (m_Archive.m_Source == 0 || !m_LoginTicket.empty()))
				m_NextRunIndex = m_Archive.m_Index;
			else
				m_NextSource = m_Archive.m_Source;
		}
	}
	else
	{
		Actions.VMargin(std::max(0.0f, (Actions.w - 120.0f) / 2.0f), &Return);
	}
	static CButtonContainer s_Return;
	const bool Cancel = !m_ArchiveBehindPicker && m_DDNetHasNoReplay;
	if(Menus.DoButton_Menu(&s_Return, Cancel ? Localize("Cancel") : Localize("Return"), 0, &Return))
		ReturnFromArchive();
}
