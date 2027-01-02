#ifndef GAME_CLIENT_COMPONENTS_KRX_TAS_H
#define GAME_CLIENT_COMPONENTS_KRX_TAS_H

#include <base/color.h>
#include <base/hash.h>

#include <game/client/component.h>
#include <game/client/krx/flow_field.h>
#include <game/client/krx/tile_editor.h>
#include <game/client/krx/replay.h>
#include <game/client/krx/replay_analyzer.h>
#include <game/client/krx/replay_vault.h>
#include <game/client/prediction/gameworld.h>

#include <array>
#include <atomic>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class IHttpRequest;
class IStorage;

namespace OpenKrx
{
	class CKrxTas : public CComponent
	{
	public:
		int Sizeof() const override { return sizeof(*this); }
		~CKrxTas() override;
		void OnInit() override
		{
			RefreshFiles();
		}
		void OnReset() override;
		void OnMapLoad() override;
		void OnRender() override;
		void OnConsoleInit() override;
		void OnShutdown() override;
		// Hand input back before live controls and helpers see replay counters.
		void BeforeLiveInput();
		// Called once at the end of the SnapInput pipeline, before send.
		bool ProcessInput();
		CNetObj_PlayerInput NetworkInput() const;
		const CNetObj_PlayerInput *PlaybackInput(int Slot, int Tick) const;
		bool Active() const;
		CGameWorld *World();
		CGameWorld *RenderWorld();
		CGameWorld *PreviousRenderWorld();
		float IntraTick() const;
		float RenderIntra() const { return m_RenderIntra; }
		void RenderHud();
		void RenderTileEditorHud();
		void RenderReplayMarkers();
		void ApplyRenderState();
		void DiscardReplay();
		void ClearReplay();
		bool SaveReplay(const char *pName, bool Auto = false, bool Overwrite = false);
		bool LoadReplay(const char *pName, int StorageType = -1);
		const char *LoadedReplayName() const { return m_LoadedReplayName.c_str(); }
		int LoadedReplayStorageType() const { return m_LoadedStorageType; }
		bool OverwritePending(const char *pName) const;
		const char *PendingOverwritePath() const { return m_OverwriteName.c_str(); }
		void CancelFentPrefix();
		bool DeleteReplay(const char *pName);
		bool ValidateReplay();
		int GetReplayTime();
		int LastReplayTimeTicks() const { return m_LastReplayTimeTicks; }
		int FinishTicks() const { return m_ReplayFinishTicks; }
		bool HasLegacyReplays() const { return !m_vConversionFiles.empty(); }
		void ConvertLegacyReplays();
		bool AddFakeAim();
		bool RemoveUselessMoves();
		const CReplay &Replay() const { return m_Replay; }
		const std::string &Status() const { return m_Status; }
		const std::vector<std::string> &ReplayFiles() const { return m_vReplayFiles; }
		void RefreshFiles();
		void SyncVault();
		void CheckAutoSyncVault();
		void Rewind(int Ticks);
		void Forward(int Ticks);
		void CancelOverwrite() { m_OverwriteName.clear(); }
		bool PrepareForFent();
		void AutoSave();
		void ImportInputs(const CGameWorld &Initial, int Id, const std::vector<CNetObj_PlayerInput> &vInputs);
		void UpdatePathFinding();
		const CFlowField *PilotField();
		const CFlowField &FlowField() const { return m_FlowField; }
		bool CanPrepareFent() const { return m_FieldBuildPending || (m_FlowField.Ready() && !m_FlowField.Goals().empty()); }
		const CFlowField *FollowPlayerField(vec2 Goal);
		void ResetFollowPath();
		void AnalyzeReplay();
		const std::vector<unsigned char> &EditorTiles() const { return m_vTunnels; }
		void SuspendKrxTasProfile(bool SwitchReplay);

	private:
		bool KrxEditorActive() const;

		CReplay m_Replay;
		struct CSuspendedReplay
		{
			CReplay m_Replay;
			std::array<int, 2> m_aIds{-1, -1}, m_aInputSlots{0, 1};
			int m_StartTick = 0, m_FinishTick = 0, m_FinishDuration = 0;
			char m_aRecordingStamp[32] = {};
			bool m_FinishLatched = false;
			bool m_PredictPlayers = false;
			size_t m_FrameJsonBytes = 0;
			std::string m_LoadedReplayName;
			int m_LoadedStorageType = -1;
		};
		CSuspendedReplay m_SuspendedReplay;
		std::unique_ptr<CGameWorld> m_pWorld, m_pPreviousWorld, m_pInitialWorld;
		struct CWorldSnapshot
		{
			std::shared_ptr<CGameWorld> m_pWorld;
			size_t m_Bytes;
		};
		std::deque<CWorldSnapshot> m_vWorlds;
		std::shared_ptr<CGameWorld> m_pFirstSnapshot;
		size_t m_SnapshotOffset = 0;
		size_t m_SnapshotBytes = 0;
		size_t m_FrameJsonBytes = 0;
		size_t RewindDepth() const;
		bool WarmUp(bool SingleTrack);
		bool m_FentPrefix = false;
		int64_t m_LastShowAll = 0;
		void StoreSnapshot(CGameWorld &World, size_t Index);
		void ClearSnapshots();
		std::array<int, 2> m_aIds = {-1, -1};
		// Map replay tracks to physical connections, independently of the current view.
		std::array<int, 2> m_aReplayInputSlots = {0, 1};
		std::array<CNetObj_PlayerInput, 2> m_aInputs{};
		struct CPlaybackSlot
		{
			bool m_Applied = false;
			int m_RestoreWeapon = 0;
			CNetObj_PlayerInput m_Last{};
		};
		std::array<CPlaybackSlot, 2> m_aPlayback{};
		std::array<CNetObj_PlayerInput, 2> m_aBackground{};
		std::array<CNetObj_PlayerInput, 2> m_aEditor{};
		int m_EditorSlot = -1;
		CNetObj_PlayerInput m_EditorHammer{};
		int m_EditorDummyFire = 0;
		int m_RestartTick = -1;
		void NeutralizePlayback();
		std::string m_LoadedReplayName;
		int m_LoadedStorageType = -1;
		std::vector<std::string> m_vReplayFiles;
		std::vector<std::string> m_vConversionFiles;
		std::future<int> m_ConversionFuture;
		std::atomic<bool> m_ConversionCancel{false};
		std::future<CReplayStabilityResult> m_AnalysisFuture;
		std::atomic<bool> m_AnalysisCancel{false};
		struct CAnalysisHistory
		{
			std::unique_ptr<CCollision> m_pCollision;
			std::array<CTuningParams, 256> m_aTuning;
			CGameWorld m_World;
			size_t m_Next = 0;
		};
		std::unique_ptr<CAnalysisHistory> m_pAnalysisHistory;
		uintptr_t m_AnalysisFrames = 0;
		std::string m_Status, m_OverwriteName;
		SHA256_DIGEST m_OverwriteDigest{};
		bool m_WasRecording = false, m_RewindHeld = false, m_ForwardHeld = false;
		bool m_PredictPlayers = false;
		bool m_PlaybackWasActive = false;
		int m_PlaybackTick = 0, m_LastPlaybackGameTick = -1;
		float m_RenderIntra = 0;
		int64_t m_PlaybackPanelStart = 0;
		int64_t m_LastStep = 0, m_LastAutoSave = 0;
		int m_StartTick = 0, m_FinishTick = 0;
		int m_ReplayFinishTicks = 0;
		char m_aRecordingStamp[32] = {};
		bool m_FinishLatched = false;
		int m_LastReplayTimeTicks = 0;
		CFlowField m_FlowField, m_FollowField;
		std::vector<unsigned char> m_vTunnels;
		TileEditor::COutside m_OutsideTiles;
		vec2 m_Goal = vec2(0, 0), m_LastBrush = vec2(0, 0);
		bool m_PathDirty = false;
		bool m_FieldBuildPending = false;
		bool m_EditorBrushValid = false;
		struct CPathResult
		{
			std::optional<CFlowField> m_Field;
			std::vector<double> m_vBenchmarkUs;
		};
		std::future<CPathResult> m_PathFuture;
		std::shared_ptr<std::atomic<bool>> m_pPathCancel;
		std::optional<vec2> m_FollowGoal;
		std::vector<vec2> EditorGoals();
		std::shared_ptr<IHttpRequest> m_pVaultRequest;
		std::string m_VaultSha;
		int m_VaultStage = 0;
		bool m_VaultAutoChecked = false;
		struct CVaultResult
		{
			std::vector<CVaultFile> m_vFiles;
			std::string m_Error;
		};
		std::future<CVaultResult> m_VaultFuture;
		std::vector<CVaultFile> m_vVaultPending;
		size_t m_VaultNextFile = 0;
		void CancelPathFinding();
		void StopVaultWorker();
		void StopConversionWorker();
		void StopAnalysisWorker();
		void InvalidateAnalysis();
		void UpdateAnalysis();
		void UpdateLegacyConversion();
		void InstallVaultFiles();
		static bool SaveNewReplayFile(IStorage *pStorage, const std::string &Path, const void *pData, unsigned Size, bool Replace = false);
		void UpdateVault();
		void InitializeWorld(const CGameWorld &Source, bool PredictPlayers);
		void CopyReplaySource(CGameWorld &World) const;
		void Step(const std::array<CNetObj_PlayerInput, 2> &aInputs, bool Record, bool Events, int InputCount = 2, unsigned InputMask = 3);
		void AppendFrame(const std::array<CNetObj_PlayerInput, 2> &aInputs);
		void Playback();
		void RestorePlayback();
		void RenderPath(const std::vector<CReplayFrame> &vFrames, unsigned Color, int Mode, bool Segmented);
		void RenderPrediction();
		void RenderFlowField();
		void Line(vec2 From, vec2 To, ColorRGBA Color, float Width = 5);
		void Circle(vec2 Pos, float Radius, ColorRGBA Color);
		void RenderInputMonitor();
		void RenderProgressBar(float X, float Y, float Width, float Height, float Progress);
		void Message(const char *pMessage, int Type = 0, const char *pTitle = "TAS");
		void HandleWorldEvents();
		void AutoRewind();
		bool MakePath(const char *pName, std::string &Path, bool Auto) const;
		bool PathTileBlocked(int Index, unsigned char EditorTile, bool TeleportGoal) const;
		void PathTiles(std::vector<unsigned char> &vBlocked, std::vector<unsigned char> &vFinishes, std::optional<vec2> FollowGoal = std::nullopt) const;
		void AutoTunnel();
		void AutoFinish();
	};
}
#endif
