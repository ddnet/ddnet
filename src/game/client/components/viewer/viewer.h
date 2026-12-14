#ifndef GAME_CLIENT_COMPONENTS_VIEWER_VIEWER_H
#define GAME_CLIENT_COMPONENTS_VIEWER_VIEWER_H

#include "official_catalog.h"

#include <base/hash.h>
#include <base/vmath.h>

#include <engine/shared/demo.h>
#include <engine/shared/protocol.h>
#include <engine/shared/uuid_manager.h>
#include <engine/sound.h>

#include <generated/protocol.h>

#include <game/client/component.h>
#include <game/client/components/binds.h>
#include <game/client/components/camera.h>
#include <game/client/components/effects.h>
#include <game/client/components/hud.h>
#include <game/client/components/particles.h>
#include <game/client/laser_data.h>
#include <game/client/pickup_data.h>
#include <game/client/projectile_data.h>
#include <game/gamecore.h>

#include <array>
#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class IHttpRequest;
class CUIRect;
class CCollision;

class CViewer : public CComponent, private CDemoPlayer::IListener
{
	static constexpr const char *VIEWER_CACHE = "ddfile-viewer";

	struct CReplayMap;

	struct CAppearance
	{
		char m_aName[MAX_NAME_LENGTH] = "";
		char m_aClan[MAX_CLAN_LENGTH] = "";
		char m_aSkin[MAX_SKIN_LENGTH] = "default";
		bool m_CustomColors = false;
		int m_Country = -1;
		int m_FinishTimeSeconds = FinishTime::UNSET;
		int m_FinishTimeMillis = 0;
		int m_BodyColor = 0;
		int m_FeetColor = 0;
		bool m_Frozen = false;
		bool m_Inactive = false;
		bool m_Paused = false;
	};

	struct CFrame
	{
		std::array<std::optional<CNetObj_Character>, MAX_CLIENTS> m_aCharacters;
		std::array<CAppearance, MAX_CLIENTS> m_aAppearance;
		std::array<std::optional<CNetObj_PlayerInfo>, MAX_CLIENTS> m_aPlayerInfos;
		bool m_TimeScore = true;
		std::optional<CNetObj_SpectatorInfo> m_SpectatorInfo;
		std::optional<CNetObj_MapBestTime> m_MapBestTime;
		std::array<std::optional<CNetObj_DDNetSpectatorInfo>, MAX_CLIENTS> m_aCameraInfo;
		std::array<vec2, MAX_CLIENTS> m_aAimTargets{};
		std::array<std::optional<CNetObj_DDNetCharacter>, MAX_CLIENTS> m_aExtendedCharacters;
		std::optional<CNetObj_GameInfoEx> m_GameInfoEx;
		std::vector<std::pair<int, CProjectileData>> m_vProjectiles;
		std::vector<std::pair<int, CPickupData>> m_vPickups;
		std::vector<CLaserData> m_vLasers;
		int m_LocalId = -1;
		std::optional<CNetObj_GameInfo> m_GameInfo;

		bool HasAim(int Id) const { return m_aExtendedCharacters[Id] && m_aExtendedCharacters[Id]->m_JumpedTotal != -1; }
	};

	struct CArchiveRun
	{
		char m_aId[SHA256_MAXSTRSIZE] = "";
		char m_aName[512] = "";
		char m_aOfficialBlob[97] = "";
		char m_aOfficialRevision[33] = "";
		int m_Camera = -1;
		int m_Rank = -1;
		int m_TeamRank = -1;
	};

	static constexpr int MAX_ARCHIVE_RUNS = 10;
	struct CArchiveSelection
	{
		std::array<CArchiveRun, MAX_ARCHIVE_RUNS> m_Runs;
		int m_Count = 0;
		int m_Index = -1;
		int m_Source = 0;
		bool m_TeamBoard = false;
		bool m_DDNetPlayerDemos = false;
	};

	struct CReplayEvent
	{
		int m_Tick;
		int m_Type;
		vec2 m_Pos;
		int m_Value;
	};
	struct CReplayAnchor
	{
		vec2 m_Position;
		int m_Checkpoint = -1;
	};
	struct CSeekRegion
	{
		static constexpr int MAX_STEPS = 36;
		static constexpr int SIDE = 2 * MAX_STEPS + 1;
		std::array<int8_t, SIDE * SIDE> m_aSteps;
		int m_X;
		int m_Y;

		void Build(const CCollision &From, const CCollision &To, vec2 Position);
		int Steps(vec2 Position) const;
	};

	CSnapshotDelta m_Delta;
	CNetObjHandler m_NetObjects;
	std::unique_ptr<CDemoPlayer> m_pPlayer;
	const CDemoPlayer *m_pActivatingReplay = nullptr;
	std::unique_ptr<CReplayMap> m_pReplayMap;
	CFrame m_Current;
	CFrame m_Previous;
	CTuningParams m_ReplayTuning;
	std::optional<CTuningParams> m_PendingReplayTuning;
	std::optional<std::array<int, MAX_CLIENTS>> m_PendingReplayTeams;
	CHud::CSpeedChange m_ReplaySpeedChange;
	int m_ReplayHudPlayer = -1;
	std::shared_ptr<IHttpRequest> m_pArchiveRequest;
	COfficialReplayCatalog m_OfficialCatalog;
	class CUnpackDemoJob;
	std::shared_ptr<CUnpackDemoJob> m_pUnpackJob;
	std::shared_ptr<IHttpRequest> m_pMenuCheckRequest;
	std::shared_ptr<IHttpRequest> m_pMenuRanksRequest;
	std::shared_ptr<IHttpRequest> m_pMenuMapRequest;
	const char *m_pMenuProject = nullptr;
	const char *m_pMenuResolvedProject = nullptr;
	int64_t m_MenuCheckExpiry = 0;
	int64_t m_MenuRanksExpiry = 0;
	int64_t m_MenuMapRetry = 0;
	std::optional<bool> m_MenuSharedMap;
	bool m_MenuHasDDFile = false;
	bool m_MenuHasOfficial = false;
	CArchiveSelection m_Archive;
	std::optional<CArchiveSelection> m_ArchiveBehindPicker;
	std::shared_ptr<IHttpRequest> m_pLoginRequest;
	std::string m_LoginTicket;
	std::string m_DeviceProof;
	bool m_RenewingDevice = false;
	bool m_TriedDeviceRenewal = false;
	int m_RenewRun = -1;
	char m_aLoginProof[SHA256_MAXSTRSIZE] = "";
	char m_aLoginCode[9] = "";
	std::chrono::steady_clock::time_point m_LoginDeadline;
	std::chrono::steady_clock::time_point m_NextLoginPoll;
	int m_NextRunIndex = -1;
	int m_NextSource = -1;
	int m_SliceBegin = -1;
	int m_SliceEnd = -1;
	bool m_ArchiveOpen = false;
	bool m_ArchivePickerOpen = false;
	bool m_WaitingInMenu = false;
	bool m_ControlsVisible = true;
	int m_Mentions = 0;
	bool m_DDNetHasNoReplay = false;
	bool m_SharedArchiveMap = false;
	bool m_FallBackToDDNet = false;
	bool m_SaveArchiveSource = false;
	bool m_CheckingAvailability = false;
	bool m_DDFileAvailable = false;
	bool m_OfficialDownload = false;
	bool m_AutoCamera = true;
	int64_t m_OpeningSince = 0;
	const char *m_pArchiveError = nullptr;
	const char *m_pServerProject = "auto";
	const char *m_pArchiveProject = nullptr;
	char m_aArchiveError[192] = "";
	char m_aTemporaryDemo[IO_MAX_PATH_LENGTH] = "";
	char m_aPlayingDemo[IO_MAX_PATH_LENGTH] = "";
	char m_aCompressedDemo[IO_MAX_PATH_LENGTH] = "";
	std::optional<CReplayAnchor> m_ViewerPosition;
	std::optional<CReplayAnchor> m_SeekAnchor;
	std::unique_ptr<CDemoPlayer> m_pPendingPlayer;
	std::unique_ptr<CReplayMap> m_pPendingReplayMap;
	int m_ReplayCheckpoint = -1;
	int m_SeekCheckpoint = -1;
	int m_BestPositionCheckpoint = -1;
	std::optional<vec2> m_PreviousSeekPosition;
	std::chrono::steady_clock::time_point m_PositionDeadline;
	CSeekRegion m_SeekRegion;
	int m_BestPositionTick = -1;
	int m_BestPositionSteps = CSeekRegion::MAX_STEPS + 1;
	float m_BestPositionDistance = 0.0f;
	int m_PositionSamples = 0;
	bool m_CollectReplayEvents = false;
	std::unique_ptr<CParticles> m_pReplayParticles;
	std::unique_ptr<CEffects> m_pReplayEffects;
	std::deque<CReplayEvent> m_QueuedEvents;
	std::vector<ISound::CVoiceHandle> m_vReplayVoices;
	std::optional<double> m_LastEffectTick;
#if defined(CONF_VIDEORECORDER)
	struct CVideoReturn
	{
		std::unique_ptr<CDemoPlayer> m_pPlayer;
		std::unique_ptr<CReplayMap> m_pReplayMap;
		CFrame m_Current;
		CFrame m_Previous;
		CTuningParams m_Tuning;
		std::array<int, MAX_CLIENTS> m_aTeams;
		int m_Checkpoint;
		int m_SliceBegin;
		int m_SliceEnd;
	};
	std::optional<CVideoReturn> m_VideoReturn;
	void RestoreAfterVideo();
#endif

	const char *PlayLocal(const char *pPath, bool UseVideo, const std::optional<CReplayAnchor> &Anchor = std::nullopt, bool *pWrongMap = nullptr);
	const char *ActivateReplay(std::unique_ptr<CDemoPlayer> pPlayer, std::unique_ptr<CReplayMap> pReplayMap, std::optional<int> Tick);
	void ClearPendingReplay();
	void CompleteArchivePlayback();
	void ShowArchiveError(const char *pError);
	bool TryPublicFallback();
	bool ArchiveLoading() const;
	std::unique_ptr<CReplayMap> LoadReplayMap(CDemoPlayer &Player, const CMapInfo &MapInfo);
	void ReleaseReplayMap(std::unique_ptr<CReplayMap> &pMap);
	void CancelArchiveRequest();
	const char *ServerProject() const;
	void ResetMenuCheck();
	void UpdateMenuAvailability();
	void UpdateMenuDDFile(const char *pQuery, int64_t Now);
	void UpdateSharedMap(int64_t Now);
	const char *MenuArchiveProject() const;
	std::shared_ptr<IHttpRequest> PlayerDemoListRequest(const char *pProject, bool Availability);
	void FetchArchive(bool CheckAvailability = false);
	void SelectArchive(int Source);
	void StartLogin();
	std::string ReadDeviceProof();
	void SaveDeviceProof(std::string_view Proof);
	bool StartDeviceRenewal(int RunIndex = -1);
	void FinishDeviceRenewal(const IHttpRequest &Request, int Status);
	void UpdateLogin();
	void CancelLogin();
	void AddArchiveAuthorization(IHttpRequest &Request);
	void RenderArchivePicker(CUIRect Screen);
	void ReturnFromArchive();
	void KeepReplayBehindPicker();
	const CArchiveSelection &DisplayedArchive() const { return m_ArchiveBehindPicker ? *m_ArchiveBehindPicker : m_Archive; }
	struct CBoardRuns
	{
		std::array<int, MAX_ARCHIVE_RUNS> m_aIndices{};
		int m_Count = 0;
	};
	static CBoardRuns BoardRuns(const CArchiveSelection &Archive, bool Team);
	int OtherBoardRun() const;
	int ReadDDFileRuns(const IHttpRequest &Request);
	std::optional<int> ReadOfficialRuns(const IHttpRequest &Request);
	void StartDownload(int RunIndex);
	void UpdateArchive();
	void FinishDownload(int Status, bool Ready, bool TooLarge = false);
	void ResetPlayback();
	void RemoveTemporaryDemo();
	int RecordedPlayer() const;
	int ReplayFocus() const;
	int ReplayHudFocus() const;
	int ReplaySuperTeam() const;
	bool IsOtherReplayTeam(int Id) const;
	float ReplayTargetAngle(int Id) const;
	int m_ReplaySpectatorId = SPEC_FOLLOW;
	std::array<int, MAX_CLIENTS> m_aReplayTeams{};
	std::array<bool, MAX_CLIENTS> m_aReplayViewed{};
	vec2 m_ReplayCameraCenter{};
	float m_ReplayCameraZoom = 1.0f;
	CCursorInfo m_ReplayCursor;
	struct CReplayZoom
	{
		float m_From;
		float m_Target;
		float m_Start;
	};
	std::optional<CReplayZoom> m_ReplayZoom;
	void SelectReplayCamera(int Id, bool Click);
	void SpectateClosestReplayTee();
	void UpdateReplayMultiView(vec2 &Center, float &Zoom);
	CBindSlot m_ReplaySelectorBind = EMPTY_BIND_SLOT;
	CBindSlot m_ReplayScoreboardBind = EMPTY_BIND_SLOT;
	int m_ReplaySelectorHover = -1;
	vec2 m_ReplaySelectorMouse = vec2(0, 0);
	bool HandleReplayPlayerKeys(const IInput::CEvent &Event);
	void RenderReplaySelector();
	void RenderReplayScoreboard();
	void FindStartPosition();
	void ReadSeekSnapshot(const CSnapshot &Snapshot, int Tick);
	CGameInfo ReplayGameInfo() const;
	void RenderDemoScene(const CGameInfo &Mode);
	void RenderReplayHookCollisions(const CScreenRect &Screen, const CCollision &MapCollision, int Id, float Zoom);
	void RenderReplayHud(const CGameInfo &Mode);
	void RenderReplayCursor();
	void RenderPlaybackUi();
	void OnDemoPlayerSnapshot(void *pData, int Size, int Tick) override;
	void OnDemoPlayerRepeatedSnapshot(void *pData, int Size, int Tick) override;
	void OnDemoPlayerMessage(void *pData, int Size) override;
	void ReadSnapshot(void *pData, int Size, int Tick, bool CollectEvents);
	void QueueReplayEvent(int Type, vec2 Pos, int Value = -1);
	void CaptureReplayEvent(int Type, const void *pObject);
	void RenderReplayEvents(vec2 Center, double Tick);
	void PlayReplayEvent(const CReplayEvent &Event, bool PlaySound);
	void StopReplayVoices();
	const CNetObj_Character &PreviousCharacter(int Id) const;
	vec2 CharacterPosition(int Id) const;
	void ReleaseGameInput();

public:
	CViewer();
	~CViewer() override;
	int Sizeof() const override { return sizeof(*this); }
	bool Active() const { return PlaybackVisible() || (m_ArchiveOpen && m_ArchivePickerOpen && !ArchiveLoading()); }
	bool PlaybackVisible() const { return m_pPlayer != nullptr; }
	bool Opening() const { return (m_ArchiveOpen || m_pPendingPlayer) && !Active(); }
	bool ShowOpeningIndicator() const;
	bool ShowViewerButton() const;
	bool ControlsVisible() const { return m_ControlsVisible; }
	bool ReplaySelectorOpen() const { return m_ReplaySelectorBind != EMPTY_BIND_SLOT; }
	bool ArchivePickerOpen() const { return m_ArchivePickerOpen; }
	bool ShowWaitingControls() const { return m_ArchivePickerOpen && m_Archive.m_Source == 1 && m_DDFileAvailable && !m_pPlayer; }
	bool UsingDDFile() const { return DisplayedArchive().m_Source == 1; }
	bool CanSwitchArchive() const { return m_ArchiveOpen && !m_DDNetHasNoReplay; }
	void SwitchArchive();
	void FormatCurrentBoard(char *pBuffer, int BufferSize) const;
	bool CanSwitchBoard() const { return OtherBoardRun() >= 0; }
	void SwitchBoard();
	int ReplaySeries(int &Position) const;
	void SwitchRun();
	const char *Open();
	const char *ReplayName() const;
	bool ZoomReplay(float Value, float Min, float Max, bool Relative = true);
	bool CanUseAutoCamera() const;
	bool AutoCamera() const { return m_AutoCamera && !m_ReplayZoom; }
	void ToggleAutoCamera()
	{
		m_AutoCamera = !AutoCamera();
		if(m_AutoCamera)
			m_ReplayZoom.reset();
	}
	int &SliceBegin() { return m_SliceBegin; }
	int &SliceEnd() { return m_SliceEnd; }
	bool ExportCut(const char *pPath, DEMOFUNC_FILTER pfnFilter, void *pUser);
#if defined(CONF_VIDEORECORDER)
	bool RenderingVideo() const { return m_VideoReturn.has_value(); }
	const char *RenderCut(const char *pCutPath, const char *pVideoName, int SpeedIndex, bool StartPaused);
#endif
	void Close();
	void OnMention();
	void ResetReplayEffects();
	void OnInit() override;
	void OnReset() override
	{
		Close();
		ResetMenuCheck();
	}
	void OnMapLoad() override { OnReset(); }
	void OnShutdown() override
	{
		CancelLogin();
		OnReset();
	}
	void OnUpdate() override;
	void OnRender() override;
	bool OnInput(const IInput::CEvent &Event) override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;
	bool OnTouchState(std::vector<IInput::CTouchFingerState> &vTouchFingerStates) override { return Active(); }
};

#endif
