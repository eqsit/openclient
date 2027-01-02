#include "krx_tas.h"

#include <game/client/krx/replay_fake_aim.h>

#include <base/hash.h>
#include <base/io.h>
#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/console.h>
#include <engine/http.h>
#include <engine/serverbrowser.h>
#include <engine/shared/config.h>
#include <engine/shared/client_profile.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/dragger.h>
#include <game/client/prediction/entities/laser.h>
#include <game/client/prediction/entities/pickup.h>
#include <game/client/prediction/entities/projectile.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <memory>

#if defined(CONF_FAMILY_WINDOWS)
#include <windows.h>
#elif defined(CONF_PLATFORM_LINUX)
#include <unistd.h>
#endif

namespace OpenKrx
{
	namespace
	{
		bool SafeReplayPath(IStorage *pStorage, const std::string &Path)
		{
			namespace fs = std::filesystem;
			char aFull[IO_MAX_PATH_LENGTH];
			pStorage->GetCompletePath(IStorage::TYPE_SAVE, Path.c_str(), aFull, sizeof(aFull));
			if(str_length(aFull) + 32 >= IO_MAX_PATH_LENGTH)
				return false;
			auto Current = fs::path(reinterpret_cast<const char8_t *>(aFull));
			for(size_t End = Path.size(); End != std::string::npos; End = Path.rfind('/', End - 1))
			{
				std::error_code Error;
				const auto Status = fs::symlink_status(Current, Error);
				if(Status.type() != fs::file_type::not_found && (Error || (End == Path.size() ? !fs::is_regular_file(Status) : !fs::is_directory(Status))))
					return false;
				Current = Current.parent_path();
			}
			return true;
		}
	}

	// Publish from a private temporary directory. Only an explicit overwrite
	// of the confirmed path may replace an existing file.
	bool CKrxTas::SaveNewReplayFile(IStorage *pStorage, const std::string &Path, const void *pData, unsigned Size, bool Replace)
	{
		namespace fs = std::filesystem;
		if(!SafeReplayPath(pStorage, Path))
			return false;
		char aFull[IO_MAX_PATH_LENGTH], aTemp[IO_MAX_PATH_LENGTH];
		pStorage->GetCompletePath(IStorage::TYPE_SAVE, Path.c_str(), aFull, sizeof(aFull));
		if(str_length(aFull) + 32 >= IO_MAX_PATH_LENGTH)
			return false;
		std::error_code Error;
		const auto Target = fs::path(reinterpret_cast<const char8_t *>(aFull));
		fs::create_directories(Target.parent_path(), Error);
		if(Error)
			return false;
		IStorage::FormatTmpPath(aTemp, sizeof(aTemp), aFull);
		const auto Temporary = fs::path(reinterpret_cast<const char8_t *>(aTemp));
		if(!fs::create_directory(Temporary, Error))
			return false;
		str_append(aTemp, "/data");
		const auto FilePath = Temporary / "data";
		bool Saved = false;
		if(IOHANDLE File = io_open(aTemp, IOFLAG_WRITE))
		{
			const bool Wrote = !Size || io_write(File, pData, Size) == Size;
			if(io_close(File) == 0 && Wrote)
			{
				if(Replace)
				{
					fs::rename(FilePath, Target, Error);
					Saved = !Error;
				}
				else
				{
					fs::create_hard_link(FilePath, Target, Error);
					Saved = !Error || fs::copy_file(FilePath, Target, Error);
				}
			}
			fs::remove(FilePath, Error);
		}
		fs::remove(Temporary, Error);
		return Saved;
	}

	namespace
	{
		bool Frozen(const CCharacter *pCharacter)
		{
			return pCharacter && (pCharacter->m_FreezeTime > 0 || pCharacter->Core()->m_DeepFrozen || pCharacter->Core()->m_IsInFreeze);
		}

		bool AutoReplayFrozen(CGameClient *pGameClient, int Id)
		{
			if(Id < 0 || Id >= MAX_CLIENTS)
				return false;
			const auto *pCharacter = pGameClient->KrxGameWorld().GetCharacterById(Id);
			if(!pCharacter)
				return false;
			const auto &Server = pGameClient->Client()->ServerInfo();
			if(pGameClient->m_Snap.m_pLocalInfo && !pGameClient->m_GameWorld.m_WorldConfig.m_IsFNG &&
				!str_find(Server.m_aGameType, "fng") && str_find(Server.m_aName, "DDNet"))
				return Frozen(pCharacter);
			return pCharacter->m_FreezeTime > 0 || pGameClient->m_Snap.m_aCharacters[Id].m_Cur.m_Weapon == WEAPON_NINJA;
		}

		void SetTasPredictionFlags(CGameWorld &World)
		{
			// 2e75c0 explicitly enables these flags for the TAS wrapper,
			// independently of the live client's anti-ping preferences.
			World.m_WorldConfig.m_PredictTiles = true;
			World.m_WorldConfig.m_PredictFreeze = 1;
			World.m_WorldConfig.m_PredictWeapons = true;
			World.m_WorldConfig.m_PredictDDRace = true;
			World.m_WorldConfig.m_KrxPrediction = true;
		}
		void FilterReplayPlayers(CGameWorld &World, const std::array<int, 2> &aIds, bool PredictPlayers)
		{
			if(PredictPlayers)
				return;
			// RemoveCharacter alone only clears the lookup table. A linked
			// character would continue to tick and return on the next copy.
			for(int Id = 0; Id < MAX_CLIENTS; ++Id)
				if(Id != aIds[0] && Id != aIds[1])
					delete World.GetCharacterById(Id);
		}

		bool TouchesRaceTile(const CCollision &Collision, const CCharacter &Character, int Tile)
		{
			const int Point = Collision.GetPureMapIndex(Character.Core()->m_Pos);
			if(Collision.GetTileIndex(Point) == Tile || Collision.GetFrontTileIndex(Point) == Tile)
				return true;
			// 2e7ce0 tests the current point before the crossed segment,
			// independently for start and finish.
			for(int Index : Collision.GetMapIndices(Character.m_PrevPos, Character.Core()->m_Pos))
				if(Collision.GetTileIndex(Index) == Tile || Collision.GetFrontTileIndex(Index) == Tile)
					return true;
			return false;
		}
		// Ultimate compares the frame count with used physical bytes / 64.
		// Our rewind history also retains whole worlds, so bound those separately.
		struct CReplayLimits
		{
			uint64_t m_Frames;
			uint64_t m_Bytes;
		};

		CReplayLimits ReplayLimits()
		{
			uint64_t Total = 0, Available = 0;
#if defined(CONF_FAMILY_WINDOWS)
			MEMORYSTATUSEX Memory{};
			Memory.dwLength = sizeof(Memory);
			if(GlobalMemoryStatusEx(&Memory))
			{
				Total = Memory.ullTotalPhys;
				Available = Memory.ullAvailPhys;
			}
#elif defined(CONF_PLATFORM_LINUX)
			const long Pages = sysconf(_SC_PHYS_PAGES);
			const long FreePages = sysconf(_SC_AVPHYS_PAGES);
			const long PageSize = sysconf(_SC_PAGESIZE);
			if(Pages > 0 && FreePages >= 0 && PageSize > 0)
			{
				Total = (uint64_t)Pages * PageSize;
				Available = (uint64_t)FreePages * PageSize;
			}
#endif
			if(!Total || Total <= Available)
				return {1000000, 256ULL << 20};
			return {(Total - Available) / 64, std::min<uint64_t>(Total / 16, 2ULL << 30)};
		}

		size_t SnapshotBytes(CGameWorld &World)
		{
			size_t Bytes = sizeof(CGameWorld) + sizeof(std::shared_ptr<CGameWorld>) + 3 * sizeof(int) + sizeof(size_t) + 2 * sizeof(CReplayFrame);
			Bytes += World.m_Core.m_vSwitchers.size() * sizeof(SSwitchers);
			auto AddEntities = [&](int Type, size_t EntityBytes) {
				for(CEntity *pEntity = World.FindFirst(Type); pEntity; pEntity = pEntity->TypeNext())
					Bytes += EntityBytes;
			};
			AddEntities(CGameWorld::ENTTYPE_CHARACTER, sizeof(CCharacter));
			AddEntities(CGameWorld::ENTTYPE_PROJECTILE, sizeof(CProjectile));
			AddEntities(CGameWorld::ENTTYPE_LASER, sizeof(CLaser));
			AddEntities(CGameWorld::ENTTYPE_PICKUP, sizeof(CPickup));
			AddEntities(CGameWorld::ENTTYPE_DRAGGER, sizeof(CDragger));
			return Bytes;
		}

		std::shared_ptr<CGameWorld> Snapshot(const CGameWorld &World)
		{
			auto pCopy = std::make_shared<CGameWorld>();
			pCopy->CopyWorldIsolated(&World);
			return pCopy;
		}
	}

	bool CKrxTas::KrxEditorActive() const { return KrxProfileActive() && g_Config.m_KrxRecordReplay && m_pWorld != nullptr; }
	bool CKrxTas::Active() const { return KrxEditorActive(); }
	CGameWorld *CKrxTas::World() { return m_pWorld.get(); }
	CKrxTas::~CKrxTas()
	{
		CancelPathFinding();
		StopVaultWorker();
		StopConversionWorker();
		StopAnalysisWorker();
	}
	CGameWorld *CKrxTas::RenderWorld() { return Active() ? m_pWorld.get() : &GameClient()->m_PredictedWorld; }
	CGameWorld *CKrxTas::PreviousRenderWorld() { return Active() ? m_pPreviousWorld.get() : &GameClient()->m_PrevPredictedWorld; }

	float CKrxTas::IntraTick() const
	{
		const int Tps = g_Config.m_KrxTasRewind || g_Config.m_KrxTasForward ? 50 : g_Config.m_KrxTasTps;
		const float Interval = (float)(int)(1000.0f / Tps);
		const float Milliseconds = (float)((time_get_nanoseconds().count() - m_LastStep) / 1000000);
		const float Intra = std::clamp(Milliseconds, 0.0f, Interval) / Interval;
		return g_Config.m_KrxTasRewind ? -Intra : Intra;
	}

	void CKrxTas::OnShutdown()
	{
		StopAnalysisWorker();
		CancelPathFinding();
		StopVaultWorker();
		StopConversionWorker();
		if(m_pVaultRequest && !m_pVaultRequest->Done())
			m_pVaultRequest->Abort();
	}

	void CKrxTas::Message(const char *pMessage, int Type, const char *pTitle)
	{
		m_Status = pMessage;
		Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "TAS", pMessage);
		if(!str_startswith(pMessage, "record="))
			GameClient()->m_KrxMiscPreTas.Notify(Type, pTitle, pMessage);
	}

	void CKrxTas::OnConsoleInit()
	{
		Console()->Register("openkrx_tas_status", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) {
		auto *pSelf = static_cast<CKrxTas *>(pUser);
		auto *pGameClient = pSelf->GameClient();
		const int Slot = g_Config.m_ClDummy;
		const int Id = pGameClient->m_aLocalIds[Slot];
		auto *pLive = pGameClient->m_GameWorld.GetCharacterById(Id);
		auto *pTas = pSelf->m_pWorld ? pSelf->m_pWorld->GetCharacterById(Id) : nullptr;
		const vec2 Live = pLive ? pLive->Core()->m_Pos : vec2(0, 0), Tas = pTas ? pTas->Core()->m_Pos : vec2(0, 0);
		char aLine[1024];
		str_format(aLine, sizeof(aLine), "record=%d pause=%d frames=%d dummy_frames=%d playback=%d tas_tick=%d tas_pos=%.6f,%.6f live_pos=%.6f,%.6f flow=%d fent=%d", g_Config.m_KrxRecordReplay, g_Config.m_KrxTasPause, (int)pSelf->m_Replay.m_aFrames[0].size(), (int)pSelf->m_Replay.m_aFrames[1].size(), pSelf->m_PlaybackTick, pSelf->m_pWorld ? pSelf->m_pWorld->GameTick() : -1, Tas.x, Tas.y, Live.x, Live.y, pSelf->m_FlowField.Ready(), pGameClient->m_Fent.Running());
		pSelf->Message(aLine);
			int Tunnels = 0;
			for(auto Value : pSelf->m_vTunnels) Tunnels += Value != 0;
			str_format(aLine, sizeof(aLine), "tas_detail frozen=%d deep=%d id0=%d id1=%d goal=%.1f,%.1f tunnels=%d intra=%.4f", pTas ? pTas->m_FreezeTime : 0, pTas ? pTas->Core()->m_DeepFrozen : 0, pSelf->m_aIds[0], pSelf->m_aIds[1], pSelf->m_Goal.x, pSelf->m_Goal.y, Tunnels, pSelf->IntraTick());
			int Players = 0;
			if(pSelf->m_pWorld)
				for(int ClientId = 0; ClientId < MAX_CLIENTS; ++ClientId)
					Players += pSelf->m_pWorld->GetCharacterById(ClientId) != nullptr;
			char aPlayers[48];
			str_format(aPlayers, sizeof(aPlayers), " players=%d", Players);
			str_append(aLine, aPlayers);
			pSelf->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "TAS", aLine); }, this, "Inspect current TAS and Fent state");
		Console()->Register("krx_clearreplay", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->DiscardReplay(); }, this, "Clear current TAS replay");
		Console()->Register("krx_confirmoverwrite", "s[name]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUser) {
			static_cast<CKrxTas *>(pUser)->SaveReplay(pResult->GetString(0), false, true);
		}, this, "Confirm overwrite of the requested TAS replay by name");
		Console()->Register("krx_deletereplay", "s[name]", CFGFLAG_CLIENT, [](IConsole::IResult *pResult, void *pUser) { static_cast<CKrxTas *>(pUser)->DeleteReplay(pResult->GetString(0)); }, this, "Delete selected local replay");
		Console()->Register("krx_validatereplay", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->ValidateReplay(); }, this, "Validate replay positions with prediction physics");
		Console()->Register("krx_removeuseless", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->RemoveUselessMoves(); }, this, "Remove unnecessary hook and jump inputs from the current TAS replay");
		Console()->Register("krx_tasaddfakeaim", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->AddFakeAim(); }, this, "Add fake aim to current replay");
		Console()->Register("krx_getreplaytime", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->GetReplayTime(); }, this, "Compute race finish time of current replay");
		Console()->Register("krx_convertreplays", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->ConvertLegacyReplays(); }, this, "Convert legacy JSON replays to TAS");
		Console()->Register("krx_syncvault", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) { static_cast<CKrxTas *>(pUser)->SyncVault(); }, this, "Synchronize the original KRX replay vault");
	}

	void CKrxTas::OnReset()
	{
		StopAnalysisWorker();
		CancelPathFinding();
		ClearReplay();
		m_SuspendedReplay = {};
		m_pWorld.reset();
		m_pPreviousWorld.reset();
		m_pInitialWorld.reset();
		m_WasRecording = m_PlaybackWasActive = false;
		m_aPlayback = {};
		m_aBackground = {};
		m_EditorSlot = -1;
		m_RewindHeld = m_ForwardHeld = false;
		m_aIds = {-1, -1};
		m_aReplayInputSlots = {0, 1};
		m_LastReplayTimeTicks = 0;
		g_Config.m_KrxRecordReplay = g_Config.m_KrxLoadReplay = 0;
		g_Config.m_KrxTasRewind = g_Config.m_KrxTasForward = g_Config.m_KrxTasRespawn = 0;
		m_LastPlaybackGameTick = -1;
	}

	void CKrxTas::SuspendKrxTasProfile(bool SwitchReplay)
	{
		g_Config.m_KrxRecordReplay = g_Config.m_KrxLoadReplay = 0;
		BeforeLiveInput();
		CancelOverwrite();
		g_Config.m_KrxSaveReplayToFile = 0;
		m_LastAutoSave = 0;
		m_FentPrefix = false;
		g_Config.m_KrxTasPause = g_Config.m_KrxLoadReplayFromFile = 0;
		g_Config.m_KrxTasAnalyzerAnalyze = g_Config.m_KrxTileEditorEnable = 0;
		g_Config.m_KrxTileEditorClear = g_Config.m_KrxTileEditorAutoTunnel = g_Config.m_KrxTileEditorAutoFinish = 0;
		g_Config.m_KrxTasRewind = g_Config.m_KrxTasForward = g_Config.m_KrxTasRespawn = 0;
		m_WasRecording = m_PlaybackWasActive = m_RewindHeld = m_ForwardHeld = false;
		m_LastPlaybackGameTick = -1;
		m_PlaybackTick = 0;
		if(!SwitchReplay)
			return;

		StopAnalysisWorker();
		std::swap(m_Replay, m_SuspendedReplay.m_Replay);
		std::swap(m_aIds, m_SuspendedReplay.m_aIds);
		std::swap(m_aReplayInputSlots, m_SuspendedReplay.m_aInputSlots);
		std::swap(m_StartTick, m_SuspendedReplay.m_StartTick);
		std::swap(m_FinishTick, m_SuspendedReplay.m_FinishTick);
		std::swap(m_ReplayFinishTicks, m_SuspendedReplay.m_FinishDuration);
		std::swap(m_aRecordingStamp, m_SuspendedReplay.m_aRecordingStamp);
		std::swap(m_FinishLatched, m_SuspendedReplay.m_FinishLatched);
		std::swap(m_FrameJsonBytes, m_SuspendedReplay.m_FrameJsonBytes);
		std::swap(m_LoadedReplayName, m_SuspendedReplay.m_LoadedReplayName);
		std::swap(m_LoadedStorageType, m_SuspendedReplay.m_LoadedStorageType);
		std::swap(m_PredictPlayers, m_SuspendedReplay.m_PredictPlayers);
		ClearSnapshots();
		m_pWorld.reset();
		m_pPreviousWorld.reset();
		m_pInitialWorld.reset();
		m_OverwriteName.clear();
		m_Status.clear();
		m_LastReplayTimeTicks = 0;
	}

	void CKrxTas::OnMapLoad()
	{
		StopAnalysisWorker();
		CancelPathFinding();
		m_FlowField.Resize(Collision()->GetWidth(), Collision()->GetHeight());
		m_vTunnels.assign((size_t)Collision()->GetWidth() * Collision()->GetHeight(), 0);
		m_Goal = m_LastBrush = vec2(0, 0);
		m_OutsideTiles.clear();
		m_EditorBrushValid = false;
		RefreshFiles();
	}

	void CKrxTas::DiscardReplay()
	{
		// Consume the request on the next live input, not in the menu.
		g_Config.m_KrxTasRespawn = 1;
	}

	void CKrxTas::ClearReplay()
	{
		InvalidateAnalysis();
		m_FentPrefix = false;
		m_RestartTick = -1;
		m_LoadedReplayName.clear();
		m_LoadedStorageType = IStorage::TYPE_ALL;
		m_LastReplayTimeTicks = 0;
		m_Replay = {};
		m_FrameJsonBytes = 0;
		ClearSnapshots();
		m_PlaybackTick = 0;
		m_LastPlaybackGameTick = -1;
		m_PlaybackWasActive = false;
		const int Slot = g_Config.m_ClDummy;
		auto &Controls = GameClient()->m_Controls;
		auto &Input = Controls.m_aInputData[Slot];
		const int Id = GameClient()->m_aLocalIds[Slot];
		GameClient()->m_Aimbot.ReleaseOwnedInput(Input, Id, Slot, Controls.m_aPhysicalFire[Slot], Controls.m_aPhysicalHook[Slot]);
		GameClient()->m_RescueBots.ReleaseOwnedInput(Input, Id, Slot, Controls.m_aPhysicalFire[Slot], Controls.m_aPhysicalHook[Slot]);
		m_StartTick = m_FinishTick = 0;
		m_ReplayFinishTicks = 0;
		m_FinishLatched = false;
		m_OverwriteName.clear();
		g_Config.m_KrxLoadReplay = 0;
	}

	void CKrxTas::CopyReplaySource(CGameWorld &World) const
	{
		World.CopyWorldIsolated(Active() ? m_pWorld.get() : &GameClient()->m_GameWorld);
		FilterReplayPlayers(World, m_aIds, m_PredictPlayers);
		SetTasPredictionFlags(World);
	}

	void CKrxTas::InitializeWorld(const CGameWorld &Source, bool PredictPlayers)
	{
		str_timestamp_format(m_aRecordingStamp, sizeof(m_aRecordingStamp), "%Y_%m_%d-%H_%M");
		m_pWorld = std::make_unique<CGameWorld>();
		m_pPreviousWorld = std::make_unique<CGameWorld>();
		m_PredictPlayers = PredictPlayers;
		m_pInitialWorld = std::make_unique<CGameWorld>();
		m_pWorld->CopyWorldIsolated(&Source);
		SetTasPredictionFlags(*m_pWorld);
		m_pWorld->m_WorldConfig.m_KrxExplosionStrengthValid = true;
		m_pWorld->m_WorldConfig.m_KrxExplosionStrength = GameClient()->m_aTuning[g_Config.m_ClDummy].m_ExplosionStrength;
		FilterReplayPlayers(*m_pWorld, m_aIds, PredictPlayers);
		m_pPreviousWorld->CopyWorldIsolated(m_pWorld.get());
		m_pInitialWorld->CopyWorldIsolated(m_pWorld.get());
		m_LastStep = 0;
	}

	void CKrxTas::StoreSnapshot(CGameWorld &World, size_t Index)
	{
		// Keep the analyzer's first world and a contiguous rewind window.
		// Evicting a world must never discard inputs or stop recording.
		if(Index != m_SnapshotOffset + m_vWorlds.size())
			ClearSnapshots();
		const size_t Bytes = SnapshotBytes(World);
		static thread_local uint64_t Budget = 0;
		if(Index % 256 == 0 || !Budget)
			Budget = ReplayLimits().m_Bytes;
		while(!m_vWorlds.empty() && m_SnapshotBytes + Bytes > Budget)
		{
			if(m_SnapshotOffset != 0)
				m_SnapshotBytes -= m_vWorlds.front().m_Bytes;
			m_vWorlds.pop_front();
			++m_SnapshotOffset;
		}
		if(m_SnapshotBytes + Bytes > Budget)
		{
			m_SnapshotOffset = Index + 1;
			return;
		}
		if(m_vWorlds.empty())
			m_SnapshotOffset = Index;
		m_vWorlds.push_back({Snapshot(World), Bytes});
		m_SnapshotBytes += Bytes;
		if(Index == 0)
			m_pFirstSnapshot = m_vWorlds.front().m_pWorld;
	}

	bool CKrxTas::RemoveUselessMoves()
	{
		CGameWorld Current;
		CopyReplaySource(Current);
		if(!RemoveReplayUselessMoves(m_Replay, Current, m_aIds, GameClient()->KrxEngine()))
		{
			Message("TAS: Could not remove useless moves. Replay unchanged.");
			return false;
		}
		InvalidateAnalysis();
		Message("TAS: Removed useless moves.");
		return true;
	}

	void CKrxTas::ClearSnapshots()
	{
		m_vWorlds.clear();
		m_pFirstSnapshot.reset();
		m_SnapshotOffset = m_SnapshotBytes = 0;
	}

	void CKrxTas::AppendFrame(const std::array<CNetObj_PlayerInput, 2> &aInputs)
	{
		InvalidateAnalysis();
		if(m_Replay.m_AimPrepared)
			ResetReplayFakeAim(m_Replay);
		const size_t Index = m_Replay.m_aFrames[0].size();
		for(int Slot = 0; Slot < 2; ++Slot)
			if(auto *pCharacter = m_pWorld->GetCharacterById(m_aIds[Slot]))
				if(pCharacter->Core()->m_Pos != vec2(0, 0))
				{
					auto &vFrames = m_Replay.m_aFrames[Slot];
					vFrames.push_back({aInputs[m_aReplayInputSlots[Slot]], pCharacter->Core()->m_Pos});
					m_FrameJsonBytes += ReplayFrameBytes(vFrames.back());
				}
		if(m_Replay.m_aFrames[0].size() > Index)
			StoreSnapshot(*m_pWorld, Index);
	}

	void CKrxTas::Step(const std::array<CNetObj_PlayerInput, 2> &aInputs, bool Record, bool Events, int InputCount, unsigned InputMask)
	{
		if(Record && !CanAppendReplay(m_FrameJsonBytes))
		{
			g_Config.m_KrxRecordReplay = 0;
			Message("TAS: Recording stopped at the file size limit. Save the current replay.", 2);
			return;
		}
		// Do not grow a track beyond the replay codec's frame limit.
		if(Record && std::max(m_Replay.m_aFrames[0].size(), m_Replay.m_aFrames[1].size()) >=
				     std::min<uint64_t>(ReplayLimits().m_Frames, 1000000))
		{
			g_Config.m_KrxRecordReplay = 0;
			Message("TAS: Recording stopped at the frame limit.");
			return;
		}
		if(!m_pWorld)
			return;
		m_pPreviousWorld->CopyWorldIsolated(m_pWorld.get());
		for(int Slot = 0; Slot < 2; ++Slot)
			if(m_aReplayInputSlots[Slot] < InputCount && (InputMask & (1u << m_aReplayInputSlots[Slot])))
				if(auto *pCharacter = m_pWorld->GetCharacterById(m_aIds[Slot]))
					pCharacter->OnDirectInput(&aInputs[m_aReplayInputSlots[Slot]]);
		++m_pWorld->m_GameTick;
		for(int Slot = 0; Slot < 2; ++Slot)
			if(m_aReplayInputSlots[Slot] < InputCount && (InputMask & (1u << m_aReplayInputSlots[Slot])))
				if(auto *pCharacter = m_pWorld->GetCharacterById(m_aIds[Slot]))
					pCharacter->OnPredictedInput(&aInputs[m_aReplayInputSlots[Slot]]);
		m_pWorld->Tick();
		for(int Slot = 0; Slot < 2; ++Slot)
		{
			if(m_aReplayInputSlots[Slot] >= InputCount || !(InputMask & (1u << m_aReplayInputSlots[Slot])))
				continue;
			auto *pCharacter = m_pWorld->GetCharacterById(m_aIds[Slot]);
			if(!pCharacter)
				continue;
			if(TouchesRaceTile(*Collision(), *pCharacter, TILE_START))
				m_StartTick = m_pWorld->GameTick();
			if(TouchesRaceTile(*Collision(), *pCharacter, TILE_FINISH) && !m_FinishLatched)
				m_FinishTick = m_pWorld->GameTick();
		}
		if(m_StartTick && m_FinishTick)
		{
			m_ReplayFinishTicks = m_FinishTick - m_StartTick;
			m_FinishLatched = m_ReplayFinishTicks != 0;
			m_FinishTick = 0;
			char aMessage[128];
			const float Seconds = m_ReplayFinishTicks / 50.0f;
			str_format(aMessage, sizeof(aMessage), "TAS: Finished in %d minute(s) %5.2f second(s).", (int)Seconds / 60, std::fmod(Seconds, 60.0f));
			if(Record || Events)
				Message(aMessage);
		}
		if(Record)
			AppendFrame(aInputs);
		if(Events)
			HandleWorldEvents();
		else
			m_pWorld->m_PredictedEvents.clear();
	}

	void CKrxTas::AutoSave()
	{
		if(Client()->State() != IClient::STATE_ONLINE)
			return;
		const int64_t LiveTick = GameClient()->m_GameWorld.GameTick();
		if(!g_Config.m_KrxRecordReplay || !g_Config.m_KrxAutoSaveReplayEnabled || m_Replay.m_aFrames[0].empty() || LiveTick < m_LastAutoSave)
			m_LastAutoSave = LiveTick;
		else if(LiveTick - m_LastAutoSave >= (int64_t)g_Config.m_KrxAutoSaveReplayInterval * 50)
		{
			m_LastAutoSave = LiveTick;
			char aName[64];
			str_timestamp(aName, sizeof(aName));
			SaveReplay(aName, true);
		}
	}

	bool CKrxTas::WarmUp(bool SingleTrack)
	{
		const int Slot = g_Config.m_ClDummy;
		if(!GameClient()->m_GameWorld.GetCharacterById(GameClient()->m_aLocalIds[Slot]))
			return false;
		const int64_t Now = time_get();
		if(!g_Config.m_KrxTasRespawn && (!m_LastShowAll || Now - m_LastShowAll >= time_freq()))
		{
			GameClient()->m_Chat.SendChat(0, "/showall 1");
			m_LastShowAll = Now;
		}
		g_Config.m_KrxTasRespawn = 0;
		ClearReplay();
		m_aIds = {GameClient()->m_aLocalIds[0], GameClient()->m_aLocalIds[1]};
		m_aReplayInputSlots = {0, 1};
		// Fent appends only track zero. A second warm-up track would end before the route starts.
		if(SingleTrack)
		{
			m_aIds = {GameClient()->m_aLocalIds[Slot], -1};
			m_aReplayInputSlots = {Slot, !Slot};
		}
		InitializeWorld(GameClient()->m_GameWorld, SingleTrack ? g_Config.m_AvoidPlayerPrediction != 0 : g_Config.m_KrxTasPlayerPrediction != 0);
		m_Replay.m_Map = Client()->ServerInfo().m_aMap;
		m_Replay.m_Author = g_Config.m_PlayerName;
		m_Replay.m_Description = g_Config.m_KrxReplayFileDescription;
		auto &Controls = GameClient()->m_Controls;
		for(auto &Input : Controls.m_aInputData)
			Input.m_Direction = Input.m_Jump = Input.m_Hook = 0;
		m_aInputs = {Controls.m_aInputData[0], Controls.m_aInputData[1]};
		for(int I = 0; I < 50; ++I)
			Step(m_aInputs, true, false);
		return true;
	}

	void CKrxTas::NeutralizePlayback()
	{
		auto &Controls = GameClient()->m_Controls;
		for(int Slot = 0; Slot < 2; ++Slot)
		{
			if(!m_aPlayback[Slot].m_Applied)
				continue;
			auto &Input = Controls.m_aInputData[Slot];
			Input.m_Jump = Input.m_Hook = Input.m_Direction = 0;
			Input.m_Fire = (Input.m_Fire + (Input.m_Fire & 1)) & INPUT_STATE_MASK;
			Input.m_WantedWeapon = 0;
			m_aPlayback[Slot].m_Last = Input;
			if(Slot != g_Config.m_ClDummy)
				GameClient()->m_DummyInput = Input;
		}
	}

	void CKrxTas::RestorePlayback()
	{
		m_RestartTick = -1;
		auto &Controls = GameClient()->m_Controls;
		for(int Slot = 0; Slot < 2; ++Slot)
		{
			auto &State = m_aPlayback[Slot];
			if(!State.m_Applied)
				continue;
			auto &Input = Controls.m_aInputData[Slot];
			const auto &Last = State.m_Last;
			// A swapped-out tee will not run the live movement pass.
			Input.m_Direction = Controls.m_aInputDirectionRight[Slot] - Controls.m_aInputDirectionLeft[Slot];
			Input.m_Hook = Controls.m_aPhysicalHook[Slot];
			Input.m_Jump = Controls.m_aManualJump[Slot].m_Held;
			if((Input.m_Fire & 1) != Controls.m_aPhysicalFire[Slot])
				Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
			if(Input.m_WantedWeapon == Last.m_WantedWeapon && Input.m_NextWeapon == Last.m_NextWeapon && Input.m_PrevWeapon == Last.m_PrevWeapon)
				Input.m_WantedWeapon = State.m_RestoreWeapon;
			// Both connections have already released the playback buttons.
			// Force one packet without copying that release a second time.
			Controls.m_aLastData[Slot] = Input;
			Controls.m_aLastSendTick[Slot] = -1;
			if(Slot != g_Config.m_ClDummy)
				GameClient()->m_DummyInput = Input;
			State = {};
		}
	}

	void CKrxTas::BeforeLiveInput()
	{
		RestorePlayback();
		const int Slot = g_Config.m_ClDummy;
		auto &Controls = GameClient()->m_Controls;
		if(g_Config.m_KrxRecordReplay)
		{
			// Keep network counters independent of editor clicks on both connections.
			if(!m_WasRecording)
			{
				m_EditorHammer = GameClient()->m_HammerInput;
				m_EditorDummyFire = GameClient()->m_DummyFire;
				m_aBackground[Slot] = Controls.m_aLastData[Slot];
				m_aBackground[!Slot] = m_EditorDummyFire ? m_EditorHammer : GameClient()->m_DummyInput;
				GameClient()->m_DummyFire = 0;
				for(auto &Packet : m_aBackground)
				{
					Packet.m_Direction = Packet.m_Jump = Packet.m_Hook = 0;
					Packet.m_Fire = (Packet.m_Fire + (Packet.m_Fire & 1)) & INPUT_STATE_MASK;
				}
			}
			// On swap the old active input already moved to the dummy buffer,
			// but its previous network Fire was copied into the new editor slot.
			else if(m_EditorSlot == Slot)
				GameClient()->m_DummyInput = m_aEditor[!Slot];
			else
				Controls.m_aInputData[Slot].m_Fire = m_aEditor[Slot].m_Fire;
			return;
		}
		if(!m_WasRecording)
			return;
		m_WasRecording = m_ForwardHeld = m_RewindHeld = false;
		GameClient()->m_Aimbot.ResetTasAim();
		GameClient()->m_RescueBots.ResetTasAim();
		GameClient()->m_RocketSave.OnReset();
		Controls.m_aInputData[Slot].m_Jump = Controls.m_aManualJump[Slot].m_Held;
		Controls.m_aInputData[Slot].m_Hook = Controls.m_aPhysicalHook[Slot];
		for(int I = 0; I < 2; ++I)
		{
			const auto &Packet = m_aBackground[I];
			auto &Input = Controls.m_aInputData[I];
			Controls.m_aLastData[I] = Packet;
			if(I != Slot)
				Input = Packet;
			Input.m_Fire = (Packet.m_Fire + Controls.m_aPhysicalFire[I]) & INPUT_STATE_MASK;
			Input.m_NextWeapon = Packet.m_NextWeapon;
			Input.m_PrevWeapon = Packet.m_PrevWeapon;
			Input.m_WantedWeapon = Packet.m_WantedWeapon;
			Input.m_TargetX = Packet.m_TargetX;
			Input.m_TargetY = Packet.m_TargetY;
			Controls.m_aMousePos[I] = vec2(Input.m_TargetX, Input.m_TargetY);
		}
		GameClient()->m_DummyInput = Controls.m_aInputData[!Slot];
		GameClient()->m_HammerInput = GameClient()->m_DummyInput;
		GameClient()->m_DummyFire = 0;
	}

	bool CKrxTas::ProcessInput()
	{
		if(!KrxProfileActive())
			return false;
		if(Client()->State() != IClient::STATE_ONLINE)
			return false;
		const int Slot = g_Config.m_ClDummy;
		auto &Controls = GameClient()->m_Controls;
		const bool Recording = g_Config.m_KrxRecordReplay != 0;
		const bool PlaybackRequested = g_Config.m_KrxLoadReplay != 0;
		AutoSave();
		if(Recording && PlaybackRequested)
		{
			Message("TAS: Can't load, still recording!", 2);
			g_Config.m_KrxLoadReplay = 0;
			BeforeLiveInput();
			if(!Controls.m_aInputData[Slot].m_TargetX && !Controls.m_aInputData[Slot].m_TargetY)
			{
				Controls.m_aInputData[Slot].m_TargetX = 1;
				Controls.m_aMousePos[Slot].x = 1.0f;
			}
			Controls.m_aLastData[Slot] = Controls.m_aInputData[Slot];
		}
		if(!PlaybackRequested && g_Config.m_KrxTasAnalyzerAnalyze)
			AnalyzeReplay();
		if(!Recording)
		{
			if(!g_Config.m_KrxTasRespawn)
				g_Config.m_KrxTasPause = 1;
			if(PlaybackRequested && m_WasRecording)
				BeforeLiveInput();
			if(PlaybackRequested && (GameClient()->m_Fent.Busy() || m_FentPrefix))
			{
				g_Config.m_KrxLoadReplay = 0;
				m_PlaybackTick = 0;
				m_PlaybackWasActive = false;
				RestorePlayback();
				GameClient()->m_Fent.Update();
				Message("TAS: Fent route not ready.", 2);
				return false;
			}

			const int GameTick = Client()->PredGameTick(Slot);
			const bool NewTick = m_LastPlaybackGameTick != GameTick;
			if(PlaybackRequested && m_RestartTick >= 0)
			{
				// Wait for a fresh server snapshot after Kill. The first spawn
				// position can differ from the settled start by a pixel.
				const int Elapsed = GameClient()->m_GameWorld.GameTick() - m_RestartTick;
				const auto *pTee = GameClient()->m_GameWorld.GetCharacterById(m_aIds[0]);
				if(Elapsed >= 0 && Elapsed < 5 * SERVER_TICK_SPEED &&
					(Elapsed < 3 || !pTee || (!m_Replay.m_aFrames[0].empty() && pTee->Core()->m_Pos != m_Replay.m_aFrames[0].front().m_Position)))
				{
					NeutralizePlayback();
					return false;
				}
				m_RestartTick = -1;
				if(!pTee)
				{
					g_Config.m_KrxLoadReplay = g_Config.m_KrxTasAutoReplay = 0;
					RestorePlayback();
					return false;
				}
			}
			Playback();
			auto &Input = Controls.m_aInputData[Slot];
			if(PlaybackRequested && !Input.m_TargetX && !Input.m_TargetY)
			{
				Input.m_TargetX = 1;
				Controls.m_aMousePos[Slot].x = 1.0f;
			}

			const bool Finished = m_PlaybackTick >= (int)m_Replay.m_aFrames[0].size();
			if(g_Config.m_KrxTasAutoReplay && !m_Replay.m_aFrames[0].empty() &&
				!GameClient()->m_Fent.Busy() && !m_FentPrefix &&
				(!PlaybackRequested || g_Config.m_KrxLoadReplay || Finished) &&
				(Finished || (g_Config.m_KrxTasAutoReplayFreeze && AutoReplayFrozen(GameClient(), GameClient()->m_aLocalIds[Slot]))))
			{
				m_LastPlaybackGameTick = GameTick;
				m_PlaybackTick = 0;
				g_Config.m_KrxLoadReplay = 1;
				// Rearm on repeated snaps too, without repeating side effects.
				if(NewTick)
				{
					if(g_Config.m_KrxTasAutoReplayKill && !m_Replay.m_aFrames[0].empty())
					{
						NeutralizePlayback();
						m_RestartTick = GameClient()->m_GameWorld.GameTick();
						GameClient()->SendKill();
					}
					Message("TAS: Auto replay restarting!");
				}
			}
			if(PlaybackRequested && !g_Config.m_KrxLoadReplay)
				RestorePlayback();
			if(g_Config.m_KrxTasRespawn)
			{
				const bool FentPrefix = m_FentPrefix;
				if(WarmUp(FentPrefix))
					m_FentPrefix = FentPrefix;
			}
			return false;
		}
		g_Config.m_KrxTasAutoReplay = 0;

		// SnapInput's recording branch mirrors the inactive dummy's input
		// before the TAS world receives both slots (23ed20 onwards).
		if(!g_Config.m_ClDummyHammer && m_EditorDummyFire)
		{
			GameClient()->m_DummyInput.m_Fire = (static_cast<unsigned>(m_EditorHammer.m_Fire) + 1U) & ~1U;
			m_EditorDummyFire = 0;
		}
		if(!g_Config.m_ClDummyHammer)
			Controls.m_aInputData[!Slot] = GameClient()->m_DummyInput;
		else
		{
			auto &Hammer = m_EditorHammer;
			if(m_EditorDummyFire % 25 != 0)
			{
				++m_EditorDummyFire;
				Controls.m_aInputData[!Slot] = Hammer;
			}
			++m_EditorDummyFire;
			Hammer.m_Fire = (Hammer.m_Fire + 1) | 1;
			Hammer.m_WantedWeapon = WEAPON_HAMMER + 1;
			if(!g_Config.m_ClDummyRestoreWeapon)
				GameClient()->m_DummyInput.m_WantedWeapon = WEAPON_HAMMER + 1;
			const auto *pSource = m_pWorld ? m_pWorld.get() : &GameClient()->m_PredictedWorld;
			auto *pMain = const_cast<CGameWorld *>(pSource)->GetCharacterById(GameClient()->m_aLocalIds[Slot]);
			auto *pDummy = const_cast<CGameWorld *>(pSource)->GetCharacterById(GameClient()->m_aLocalIds[!Slot]);
			if(pMain && pDummy)
			{
				const vec2 Aim = pMain->Core()->m_Pos - pDummy->Core()->m_Pos;
				Hammer.m_TargetX = (int)Aim.x;
				Hammer.m_TargetY = (int)Aim.y;
				Controls.m_aInputData[!Slot] = Hammer;
			}
		}
		if(!m_pWorld || m_Replay.m_aFrames[0].empty() || g_Config.m_KrxTasRespawn)
		{
			const bool FentPrefix = m_FentPrefix;
			if(!WarmUp(FentPrefix))
				return false;
			m_FentPrefix = FentPrefix;
			g_Config.m_KrxTasPause = 0;
		}
		m_WasRecording = true;
		m_aInputs = {Controls.m_aInputData[0], Controls.m_aInputData[1]};
		Controls.m_aLastData[Slot] = Controls.m_aInputData[Slot];
		const bool ForwardRequested = g_Config.m_KrxTasForward != 0;
		if(!ForwardRequested)
			m_ForwardHeld = false;
		if(ForwardRequested && (!m_ForwardHeld || !g_Config.m_KrxTickControlStep))
		{
			Forward(g_Config.m_KrxTickControlTicks);
			m_ForwardHeld = true;
		}
		if(g_Config.m_KrxTasAutoForward && !g_Config.m_KrxTasRewind)
		{
			auto *pCharacter = m_pWorld->GetCharacterById(GameClient()->m_aLocalIds[Slot]);
			if(pCharacter && pCharacter->m_FreezeTime > 0)
			{
				CGameWorld Probe;
				Probe.CopyWorldIsolated(m_pWorld.get());
				const int MaxTicks = pCharacter->m_FreezeTime;
				int Ticks = 0;
				for(int I = 0; I < MaxTicks; ++I)
				{
					auto *pProbe = Probe.GetCharacterById(GameClient()->m_aLocalIds[Slot]);
					if(!pProbe)
						break;
					pProbe->OnDirectInput(&m_aInputs[Slot]);
					pProbe->OnPredictedInput(&m_aInputs[Slot]);
					Probe.Tick();
					pProbe = Probe.GetCharacterById(GameClient()->m_aLocalIds[Slot]);
					if(!pProbe)
						break;
					if(pProbe->m_FreezeTime < 1 && !pProbe->Core()->m_IsInFreeze)
					{
						Ticks = I;
						break;
					}
				}
				g_Config.m_KrxTasForward = 0;
				if(!m_ForwardHeld || !g_Config.m_KrxTickControlStep)
				{
					Forward(Ticks);
					m_ForwardHeld = true;
				}
			}
		}
		if(g_Config.m_KrxTasRewind && (!m_RewindHeld || !g_Config.m_KrxTickControlStep))
			Rewind(g_Config.m_KrxTickControlTicks);
		m_RewindHeld = g_Config.m_KrxTasRewind != 0;
		AutoRewind();
		if(g_Config.m_KrxTasRewind)
			m_FinishLatched = false;
		const int64_t Now = time_get_nanoseconds().count();
		const bool Due = g_Config.m_KrxTasTps == 50 || (Now - m_LastStep) / 1000000 >= (int)(1000.0f / g_Config.m_KrxTasTps);
		if(Due && !g_Config.m_KrxTasPause && !g_Config.m_KrxTasRewind && !g_Config.m_KrxTasForward)
		{
			Step(m_aInputs, true, true);
			m_LastStep = Now;
		}
		m_EditorSlot = Slot;
		m_aEditor[Slot] = Controls.m_aInputData[Slot];
		m_aEditor[!Slot] = GameClient()->m_DummyInput;
		GameClient()->m_DummyInput = m_aBackground[!Slot];
		return true;
	}

	CNetObj_PlayerInput CKrxTas::NetworkInput() const
	{
		return m_aBackground[g_Config.m_ClDummy];
	}

	size_t CKrxTas::RewindDepth() const
	{
		const size_t Count = m_Replay.m_aFrames[0].size();
		if(!Active() || m_aIds[0] < 0 || m_vWorlds.empty() || Count != m_SnapshotOffset + m_vWorlds.size())
			return 0;
		const size_t Second = m_Replay.m_aFrames[1].size();
		if(m_aIds[1] >= 0 && Second)
		{
			if(Second > Count || Second <= m_SnapshotOffset)
				return 0;
			if(m_SnapshotOffset)
				return std::min(m_vWorlds.size() - 1, Second - m_SnapshotOffset);
		}
		return m_vWorlds.size() - 1;
	}

	void CKrxTas::Rewind(int Ticks)
	{
		const int Count = (int)m_Replay.m_aFrames[0].size();
		if(Ticks <= 0 || (size_t)Ticks > RewindDepth())
			return;
		std::array<size_t, 2> aRemoved{};
		for(int Slot = 0; Slot < 2; ++Slot)
		{
			const size_t Length = m_Replay.m_aFrames[Slot].size();
			const size_t Remove = std::min(Length, (size_t)Ticks);
			if(m_aIds[Slot] < 0 || !Remove)
				continue;
			if(Length > (size_t)Count || Length - Remove < m_SnapshotOffset)
				return;
			for(size_t I = 0; I < Remove; ++I)
			{
				const auto &pWorld = m_vWorlds[Length - 1 - I - m_SnapshotOffset].m_pWorld;
				const auto *pCharacter = pWorld ? pWorld->GetCharacterById(m_aIds[Slot]) : nullptr;
				if(!pCharacter)
					break;
				++aRemoved[Slot];
			}
		}
		if(aRemoved[0] != (size_t)Ticks)
			return;
		InvalidateAnalysis();
		const auto &Snapshot = m_vWorlds[m_vWorlds.size() - Ticks - 1];
		m_pWorld->CopyWorldIsolated(Snapshot.m_pWorld.get());
		GameClient()->m_Avoid.OnReset();
		GameClient()->m_PilotBot.OnReset();
		GameClient()->m_KrxAutoEdgeNew.OnReset();
		// Race stamps are outside the rewound world. Only the finish latch clears.
		if(g_Config.m_KrxTasRewind)
			m_FinishLatched = false;
		m_pPreviousWorld->CopyWorldIsolated(m_pWorld.get());
		for(int I = 0; I < Ticks; ++I)
		{
			m_SnapshotBytes -= m_vWorlds.back().m_Bytes;
			m_vWorlds.pop_back();
		}
		if(m_Replay.m_AimPrepared)
			ResetReplayFakeAim(m_Replay);
		for(int Slot = 0; Slot < 2; ++Slot)
			if(aRemoved[Slot])
			{
				auto &vFrames = m_Replay.m_aFrames[Slot];
				for(size_t I = vFrames.size() - aRemoved[Slot]; I < vFrames.size(); ++I)
					m_FrameJsonBytes -= ReplayFrameBytes(vFrames[I]);
				vFrames.resize(vFrames.size() - aRemoved[Slot]);
				const int Connection = m_aReplayInputSlots[Slot];
				// The removed frame may itself contain a click. Rebase all
				// edge counters on the retained track, including Copy Moves.
				auto &Controls = GameClient()->m_Controls;
				const auto &Last = vFrames.empty() ? CNetObj_PlayerInput{} : vFrames.back().m_Input;
				const bool Held = Controls.m_aPhysicalFire[Connection];
				auto RestoreCounters = [&](CNetObj_PlayerInput &Input) {
					Input.m_Fire = ((Last.m_Fire & INPUT_STATE_MASK) + ((Last.m_Fire & 1) != Held)) & INPUT_STATE_MASK;
					Input.m_NextWeapon = Last.m_NextWeapon & INPUT_STATE_MASK;
					Input.m_PrevWeapon = Last.m_PrevWeapon & INPUT_STATE_MASK;
				};
				RestoreCounters(Controls.m_aInputData[Connection]);
				RestoreCounters(Controls.m_aLastData[Connection]);
				RestoreCounters(m_aInputs[Connection]);
				if(Connection != g_Config.m_ClDummy)
				{
					RestoreCounters(GameClient()->m_DummyInput);
					RestoreCounters(m_EditorHammer);
				}
			}
		GameClient()->m_Aimbot.ResetTasAim();
		GameClient()->m_RescueBots.ResetTasAim();
		if(Ticks > 0)
			m_LastStep = time_get_nanoseconds().count();
		if(g_Config.m_KrxTickControlPause && Ticks > 0)
			g_Config.m_KrxTasPause = 1;
	}

	void CKrxTas::Forward(int Ticks)
	{
		if(!Active())
			return;
		for(int I = 0; I < Ticks && g_Config.m_KrxRecordReplay; ++I)
		{
			// Apply only track zero, even when it belongs to the dummy.
			Step(m_aInputs, true, false, 2, 1u << m_aReplayInputSlots[0]);
			m_LastStep = time_get_nanoseconds().count();
		}
		if(g_Config.m_KrxTickControlPause && Ticks > 0)
			g_Config.m_KrxTasPause = 1;
	}

	void CKrxTas::AutoRewind()
	{
		if(!Active() || !g_Config.m_KrxTasAutoRewind || g_Config.m_KrxTasRewind || m_vWorlds.size() <= 10)
			return;
		const int Id = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
		const auto *pCurrent = m_pWorld->GetCharacterById(Id);
		const auto *pPrevious = m_pPreviousWorld->GetCharacterById(Id);
		if(!pCurrent || !pPrevious ||
			(pCurrent->m_FreezeTime <= 0 && !pCurrent->Core()->m_IsInFreeze) ||
			pPrevious->m_FreezeTime != 0 || pPrevious->Core()->m_IsInFreeze)
			return;
		int BestLife = 0, BestRewind = 10;
		for(int Back = 4; Back < 10; ++Back)
			for(int Slot = 0; Slot < 2; ++Slot)
			{
				if(m_aIds[Slot] < 0 || m_Replay.m_aFrames[Slot].empty())
					continue;
				CGameWorld Probe;
				Probe.CopyWorldIsolated(m_vWorlds[m_vWorlds.size() - Back - 1].m_pWorld.get());
				auto *pInputCharacter = Probe.GetCharacterById(m_aIds[Slot]);
				if(!pInputCharacter)
					return;
				const auto Input = pInputCharacter->DiagnosticCurrentInput();
				// 2b6760 always simulates the active client, with either slot's
				// saved input. Safe is 9999; test after each of 21 physics ticks.
				int Life = 9999;
				for(int Tick = 0; Tick <= 20; ++Tick)
				{
					auto *pCharacter = Probe.GetCharacterById(Id);
					if(!pCharacter)
					{
						Life = -1;
						break;
					}
					pCharacter->OnDirectInput(&Input);
					++Probe.m_GameTick;
					pCharacter->OnPredictedInput(&Input);
					Probe.Tick();
					pCharacter = Probe.GetCharacterById(Id);
					if(!pCharacter || Frozen(pCharacter))
					{
						Life = Tick;
						break;
					}
				}
				if(Life > BestLife)
				{
					BestLife = Life;
					BestRewind = Back;
				}
			}
		Rewind(BestRewind);
	}

	const CNetObj_PlayerInput *CKrxTas::PlaybackInput(int Slot, int Tick) const
	{
		if(m_RestartTick >= 0 && m_aPlayback[Slot].m_Applied)
			return &m_aPlayback[Slot].m_Last;
		if(!g_Config.m_KrxLoadReplay || g_Config.m_KrxRecordReplay || !m_PlaybackWasActive ||
			m_LastPlaybackGameTick != Tick || m_PlaybackTick < 0)
			return nullptr;
		for(int Track = 0; Track < NUM_DUMMIES; ++Track)
			if(m_aReplayInputSlots[Track] == Slot && static_cast<size_t>(m_PlaybackTick) < m_Replay.m_aFrames[Track].size())
				return &m_Replay.m_aFrames[Track][m_PlaybackTick].m_Input;
		return nullptr;
	}

	void CKrxTas::Playback()
	{
		if(!g_Config.m_KrxLoadReplay)
		{
			if(m_PlaybackWasActive)
				m_PlaybackTick = 0;
			m_PlaybackWasActive = false;
			return;
		}
		const auto &vMain = m_Replay.m_aFrames[0];
		if(vMain.empty())
		{
			g_Config.m_KrxTasAutoReplay = 0;
			Message("TAS: Empty replay.", 2);
			g_Config.m_KrxLoadReplay = 0;
			return;
		}
		const int GameTick = Client()->PredGameTick(g_Config.m_ClDummy);
		m_LastPlaybackGameTick = GameTick;
		if(m_PlaybackTick == 0)
		{
			for(int Slot = 0; Slot < 2; ++Slot)
				if(!m_Replay.m_aFrames[Slot].empty())
					if(auto *pCharacter = GameClient()->m_GameWorld.GetCharacterById(m_aIds[Slot]))
						if(pCharacter->Core()->m_Pos != m_Replay.m_aFrames[Slot][0].m_Position)
						{
							char aMessage[128];
							str_format(aMessage, sizeof(aMessage), "TAS: Go to proper position (distance = %2.f).", distance(pCharacter->Core()->m_Pos, m_Replay.m_aFrames[Slot][0].m_Position));
							Message(aMessage, 2);
							g_Config.m_KrxLoadReplay = 0;
							return;
						}
		}
		if(!m_PlaybackWasActive)
		{
			GameClient()->m_Avoid.OnReset();
			GameClient()->m_PilotBot.OnReset();
			GameClient()->m_KrxAutoEdgeNew.OnReset();
			GameClient()->m_Aimbot.ResetTasAim();
			GameClient()->m_RescueBots.ResetTasAim();
			GameClient()->m_RocketSave.OnReset();
		}
		++m_PlaybackTick;
		m_PlaybackWasActive = true;
		if(m_PlaybackTick >= (int)vMain.size())
		{
			Message("TAS: Finished replaying!");
			g_Config.m_KrxLoadReplay = 0;
			if(!g_Config.m_KrxTasAutoReplay)
				m_PlaybackTick = 0;
			return;
		}
		const auto &vSecond = m_Replay.m_aFrames[1];
		if(!vSecond.empty() && (size_t)m_PlaybackTick >= vSecond.size())
		{
			Message("TAS: Second track ended early. Playback stopped.", 2);
			g_Config.m_KrxLoadReplay = g_Config.m_KrxTasAutoReplay = 0;
			m_PlaybackTick = 0;
			return;
		}
		for(int Track = 0; Track < 2; ++Track)
		{
			if(m_Replay.m_aFrames[Track].empty())
				continue;
			const int Slot = m_aReplayInputSlots[Track];
			auto &State = m_aPlayback[Slot];
			if(!State.m_Applied)
			{
				State.m_Applied = true;
				if(const auto *pCharacter = GameClient()->m_GameWorld.GetCharacterById(GameClient()->m_aLocalIds[Slot]))
					State.m_RestoreWeapon = pCharacter->GetActiveWeapon() + 1;
			}
			State.m_Last = m_Replay.m_aFrames[Track][m_PlaybackTick].m_Input;
			GameClient()->m_Controls.m_aInputData[Slot] = State.m_Last;
			if(Slot != g_Config.m_ClDummy)
			{
				GameClient()->m_DummyInput = State.m_Last;
				GameClient()->m_Controls.m_aLastData[Slot] = State.m_Last;
			}
		}
	}

	bool CKrxTas::MakePath(const char *pName, std::string &Path, bool Auto) const
	{
		if(!pName || !*pName || str_length(pName) > 254 || pName[0] == '/' || str_find(pName, "..") || str_find(pName, "\\") || str_find(pName, ":"))
			return false;
		Path = Auto ? "replays/auto/" : "replays/";
		Path += pName;
		if(!str_endswith(pName, ".tas") && !str_endswith(pName, ".json"))
			Path += ".tas";
		return Path.size() <= 254 + sizeof("replays/") - 1;
	}

	bool CKrxTas::OverwritePending(const char *pName) const
	{
		std::string Path;
		return !m_OverwriteName.empty() && MakePath(pName, Path, false) && Path == m_OverwriteName;
	}

	bool CKrxTas::SaveReplay(const char *pName, bool Auto, bool Overwrite)
	{
		if(!Auto && m_ConversionFuture.valid())
		{
			Message("TAS: Conversion in progress. Save again when it finishes.", 2);
			return false;
		}
		std::string Path;
		if(!MakePath(pName, Path, Auto))
		{
			if(!Auto)
				CancelOverwrite();
			Message("TAS: Invalid replay filename.", 2);
			return false;
		}
		const bool Replace = !Auto && Overwrite && m_OverwriteName == Path;
		if(!Auto && Overwrite && !Replace)
		{
			Message("TAS: No matching pending overwrite.", 2);
			return false;
		}
		if(!Auto && !Replace)
		{
			CancelOverwrite();
			if(Storage()->FileExists(Path.c_str(), IStorage::TYPE_SAVE))
			{
				if(!SafeReplayPath(Storage(), Path) || !Storage()->CalculateHashes(Path.c_str(), IStorage::TYPE_SAVE, &m_OverwriteDigest))
				{
					Message("TAS: Couldn't verify existing replay.", 2);
					return false;
				}
				m_OverwriteName = Path;
				Message("TAS: Replay exists. Click Overwrite or use krx_confirmoverwrite with the filename.");
				return false;
			}
		}

		// Encode a separate header so failed writes and autosaves never change the loaded replay.
		const bool Loaded = !m_LoadedReplayName.empty();
		CReplayFileInfo Info;
		Info.m_Author = Loaded ? m_Replay.m_Author : g_Config.m_PlayerName;
		Info.m_Map = Loaded ? m_Replay.m_Map : Client()->ServerInfo().m_aMap;
		if(Auto)
			Info.m_Description = "Auto saved by " + Info.m_Author + " for map: " + Info.m_Map + " at " + m_aRecordingStamp + ".";
		else
		{
			// The edit box only exposes a prefix of long imported descriptions.
			char aOriginal[sizeof(g_Config.m_KrxReplayFileDescription)];
			str_copy(aOriginal, m_Replay.m_Description.c_str());
			Info.m_Description = Loaded && !str_comp(aOriginal, g_Config.m_KrxReplayFileDescription) ?
				m_Replay.m_Description : g_Config.m_KrxReplayFileDescription;
		}
		char aDate[64];
		str_timestamp_format(aDate, sizeof(aDate), "%d.%m %H:%M");
		Info.m_Date = aDate;
		std::vector<unsigned char> vData;
		std::string Error;
		if(!EncodeReplayFile(m_Replay, Info, str_endswith(Path.c_str(), ".json") != nullptr, vData, Error))
		{
			Message(Error.c_str());
			return false;
		}
		if(Replace)
		{
			CancelOverwrite();
			SHA256_DIGEST Digest;
			if(!SafeReplayPath(Storage(), Path) || !Storage()->CalculateHashes(Path.c_str(), IStorage::TYPE_SAVE, &Digest) || Digest != m_OverwriteDigest)
			{
				Message("TAS: Replay changed on disk. Save again to review.", 2);
				return false;
			}
		}
		if(!SaveNewReplayFile(Storage(), Path, vData.data(), vData.size(), Replace))
		{
			Message("TAS: Couldn't save replay to file.");
			return false;
		}
		if(!Auto)
		{
			m_Replay.m_Author = std::move(Info.m_Author);
			m_Replay.m_Map = std::move(Info.m_Map);
			m_Replay.m_Date = std::move(Info.m_Date);
			m_Replay.m_Description = std::move(Info.m_Description);
		}
		Message("TAS: Successfully saved replay to file.");
		RefreshFiles();
		return true;
	}

	bool CKrxTas::LoadReplay(const char *pName, int StorageType)
	{
		std::string Path;
		if(!MakePath(pName, Path, false))
			return false;
		if(StorageType < IStorage::TYPE_ALL || StorageType >= Storage()->NumPaths())
			return false;
		IOHANDLE File = Storage()->OpenFile(Path.c_str(), IOFLAG_READ, StorageType);
		if(!File)
		{
			Message("TAS: Replay file doesn't exist.");
			return false;
		}
		const auto Size = io_length(File);
		if(Size < 5 || Size > 128 * 1024 * 1024)
		{
			io_close(File);
			Message("TAS: Replay file is corrupted or too small.");
			return false;
		}
		std::vector<unsigned char> vData(Size);
		const bool Read = io_read(File, vData.data(), vData.size()) == vData.size();
		io_close(File);
		CReplay Loaded;
		std::string Error;
		const bool Decoded = Read && (str_endswith(Path.c_str(), ".json") ? DecodeReplayJson(std::string_view((const char *)vData.data(), vData.size()), Loaded, Error) : DecodeReplay(vData, Loaded, Error));
		if(!Decoded)
		{
			Message(Error.empty() ? "TAS: Couldn't read file." : Error.c_str());
			return false;
		}
		// Validate and rebuild snapshots from the same source as 2f2cf0. An
		// offline browser can load data, but cannot reuse a previous TAS world.
		CGameWorld Source;
		const bool Online = Client()->State() == IClient::STATE_ONLINE;
		if(Online)
			Source.CopyWorldIsolated(Active() ? m_pWorld.get() : &GameClient()->m_GameWorld);
		const int ActiveSlot = g_Config.m_ClDummy;
		const std::array<int, 2> aIds = {GameClient()->m_aLocalIds[ActiveSlot], Loaded.m_aFrames[1].empty() ? -1 : GameClient()->m_aLocalIds[!ActiveSlot]};
		const bool Rebuild = Online && !Loaded.m_aFrames[0].empty();
		// Validate before replacing the current recording and its rewind history.
		if(Rebuild)
		{
			FilterReplayPlayers(Source, aIds, g_Config.m_KrxTasPlayerPrediction != 0);
			SetTasPredictionFlags(Source);
			if(!Source.GetCharacterById(aIds[0]) || !ValidateReplayPositions(Loaded, Source, aIds))
			{
				Message("TAS: Couldn't validate run information (invalid run).");
				for(int Track = 0; Track < 2; ++Track)
				{
					const auto *pTee = Source.GetCharacterById(aIds[Track]);
					const auto &vFrames = Loaded.m_aFrames[Track];
					if(!pTee || vFrames.empty() || pTee->Core()->m_Pos == vFrames.front().m_Position)
						continue;
					char aMessage[128];
					str_format(aMessage, sizeof(aMessage), "TAS: Go to proper position (distance = %2.f).", distance(pTee->Core()->m_Pos, vFrames.front().m_Position));
					Message(aMessage, 2);
				}
				return false;
			}
		}
		ClearReplay();
		m_LoadedReplayName = Path.substr(sizeof("replays/") - 1);
		m_LoadedStorageType = StorageType;
		m_Replay = std::move(Loaded);
		m_FrameJsonBytes = ReplayFramesBytes(m_Replay);
		if(!Online)
		{
			m_pWorld.reset();
			m_pPreviousWorld.reset();
			m_pInitialWorld.reset();
		}
		m_aReplayInputSlots = {ActiveSlot, !ActiveSlot};
		m_aIds = aIds;
		str_copy(g_Config.m_KrxReplayFileDescription, m_Replay.m_Description.c_str());
		Message("TAS: Successfully loaded replay from file.");
		if(Rebuild)
		{
			InitializeWorld(Source, g_Config.m_KrxTasPlayerPrediction != 0);
			const int Tracks = m_pWorld->GetCharacterById(m_aIds[1]) ? 2 : 1;
			for(size_t I = 0; I < m_Replay.m_aFrames[0].size(); ++I)
			{
				std::array<CNetObj_PlayerInput, 2> aInputs{};
				unsigned InputMask = 0;
				for(int Slot = 0; Slot < Tracks; ++Slot)
					if(I < m_Replay.m_aFrames[Slot].size())
					{
						aInputs[m_aReplayInputSlots[Slot]] = m_Replay.m_aFrames[Slot][I].m_Input;
						InputMask |= 1u << m_aReplayInputSlots[Slot];
					}
				Step(aInputs, false, false, 2, InputMask);
				StoreSnapshot(*m_pWorld, I);
			}
			g_Config.m_KrxTasPause = 1;
			if(m_SnapshotOffset)
				Message("TAS: Replay loaded with limited rewind history.");
		}
		return true;
	}

	bool CKrxTas::DeleteReplay(const char *pName)
	{
		std::string Path;
		if(!MakePath(pName, Path, false))
			return false;
		const bool Removed = Storage()->RemoveFile(Path.c_str(), IStorage::TYPE_SAVE);
		RefreshFiles();
		return Removed;
	}

	void CKrxTas::RefreshFiles()
	{
		m_vReplayFiles.clear();
		m_vConversionFiles.clear();
		struct CScan
		{
			IStorage *m_pStorage;
			std::vector<std::string> *m_pFiles;
			std::vector<std::string> *m_pConvert;
			std::string m_Path;
			int m_Depth;
			static int Callback(const char *pName, int IsDir, int Type, void *pUser)
			{
				auto &Scan = *static_cast<CScan *>(pUser);
				if(!str_comp(pName, ".") || !str_comp(pName, ".."))
					return 0;
				const std::string Name = Scan.m_Path.empty() ? pName : Scan.m_Path + "/" + pName;
				if(IsDir && Scan.m_Depth < 16)
				{
					CScan Child{Scan.m_pStorage, Scan.m_pFiles, Scan.m_pConvert, Name, Scan.m_Depth + 1};
					Scan.m_pStorage->ListDirectory(Type, ("replays/" + Name).c_str(), Callback, &Child);
				}
				else if(!IsDir)
				{
					const bool Tas = str_endswith(pName, ".tas");
					if(Tas)
						Scan.m_pFiles->push_back(Name);
					if(Type == IStorage::TYPE_SAVE && (Scan.m_Path.empty() || Scan.m_Path == "auto") && (Tas || str_endswith(pName, ".json")))
						Scan.m_pConvert->push_back(Name);
				}
				return 0;
			}
		} Scan{Storage(), &m_vReplayFiles, &m_vConversionFiles, "", 0};
		Storage()->ListDirectory(IStorage::TYPE_ALL, "replays", CScan::Callback, &Scan);
		std::sort(m_vReplayFiles.begin(), m_vReplayFiles.end(), [](const auto &A, const auto &B) { return str_comp_filenames(A.c_str(), B.c_str()) < 0; });
		m_vReplayFiles.erase(std::unique(m_vReplayFiles.begin(), m_vReplayFiles.end()), m_vReplayFiles.end());
	}

	bool CKrxTas::ValidateReplay()
	{
		if(m_Replay.m_aFrames[0].empty())
			return false;
		CGameWorld Current;
		CopyReplaySource(Current);
		const bool Valid = Current.GetCharacterById(GameClient()->m_aLocalIds[g_Config.m_ClDummy]) &&
			ValidateReplayPositions(m_Replay, Current, m_aIds);
		Message(Valid ? "TAS: Valid run!" : "TAS: Invalid run!", Valid ? 0 : 2);
		return Valid;
	}

	int CKrxTas::GetReplayTime()
	{
		CGameWorld Probe;
		Probe.CopyWorldIsolated(&GameClient()->m_GameWorld);
		FilterReplayPlayers(Probe, m_aIds, m_PredictPlayers);
		SetTasPredictionFlags(Probe);
		int Start = 0, Finish = 0, Ticks = 0;
		for(size_t I = 0; I < m_Replay.m_aFrames[0].size(); ++I)
		{
			for(int Slot = 0; Slot < 2; ++Slot)
				if(I < m_Replay.m_aFrames[Slot].size())
					if(auto *pCharacter = Probe.GetCharacterById(m_aIds[Slot]))
						pCharacter->OnDirectInput(&m_Replay.m_aFrames[Slot][I].m_Input);
			++Probe.m_GameTick;
			for(int Slot = 0; Slot < 2; ++Slot)
				if(I < m_Replay.m_aFrames[Slot].size())
					if(auto *pCharacter = Probe.GetCharacterById(m_aIds[Slot]))
						pCharacter->OnPredictedInput(&m_Replay.m_aFrames[Slot][I].m_Input);
			Probe.Tick();
			for(int Slot = 0; Slot < 2; ++Slot)
				if(I < m_Replay.m_aFrames[Slot].size())
					if(auto *pCharacter = Probe.GetCharacterById(m_aIds[Slot]))
					{
						if(TouchesRaceTile(*Collision(), *pCharacter, TILE_START))
							Start = Probe.GameTick();
						if(TouchesRaceTile(*Collision(), *pCharacter, TILE_FINISH) && !Ticks)
							Finish = Probe.GameTick();
					}
			if(Start && Finish)
			{
				Ticks = Finish - Start;
				Finish = 0;
			}
		}
		// 2f24b0 writes the last measured race time only for a completed run.
		// Replay metadata Finish Time is populated separately by 2f2cf0.
		if(Ticks)
			m_LastReplayTimeTicks = Ticks;
		return Ticks;
	}

	void CKrxTas::ConvertLegacyReplays()
	{
		// Original legacy conversion is a background task, like vault decode.
		// Keep file parsing and zlib work out of the menu/render thread.
		if(m_ConversionFuture.valid())
			return;
		RefreshFiles();
		m_ConversionCancel.store(false);
		auto *pStorage = Storage();
		m_ConversionFuture = std::async(std::launch::async, [this, pStorage, vFiles = m_vConversionFiles] {
			const auto Read = [pStorage](const std::string &Path, std::vector<unsigned char> &vData) {
				IOHANDLE File = pStorage->OpenFile(Path.c_str(), IOFLAG_READ, IStorage::TYPE_SAVE);
				if(!File)
					return false;
				const auto Size = io_length(File);
				vData.resize(Size > 0 && Size <= 128 * 1024 * 1024 ? Size : 0);
				const bool Ok = !vData.empty() && io_read(File, vData.data(), vData.size()) == vData.size();
				io_close(File);
				return Ok;
			};
			const auto Matches = [pStorage](const std::string &Path, const std::vector<unsigned char> &vData) {
				SHA256_DIGEST Digest;
				return pStorage->CalculateHashes(Path.c_str(), IStorage::TYPE_SAVE, &Digest) && Digest == sha256(vData.data(), vData.size());
			};
			int Converted = 0;
			std::vector<std::string> vOrganize;
			for(const auto &Name : vFiles)
			{
				if(m_ConversionCancel.load())
					return Converted;
				std::string Source;
				if(!MakePath(Name.c_str(), Source, false) || !SafeReplayPath(pStorage, Source))
					continue;
				if(str_endswith(Name.c_str(), ".tas"))
				{
					vOrganize.push_back(Source);
					continue;
				}
				const std::string Target = Source.substr(0, Source.size() - 5) + ".tas";
				std::vector<unsigned char> vOriginal, vEncoded;
				if(pStorage->FileExists(Target.c_str(), IStorage::TYPE_SAVE) || !Read(Source, vOriginal))
					continue;
				const std::string Backup = "replays_backup/" + Name;
				if(!SafeReplayPath(pStorage, Backup))
					continue;
				SaveNewReplayFile(pStorage, Backup, vOriginal.data(), vOriginal.size());
				std::string Error;
				const std::string_view Text((const char *)vOriginal.data(), vOriginal.size());
				if(!Matches(Backup, vOriginal) || !EncodeReplayJson(Text, vEncoded, Error) ||
					!SaveNewReplayFile(pStorage, Target, vEncoded.data(), vEncoded.size()) || !Matches(Target, vEncoded))
					continue;
				if(Matches(Source, vOriginal) && pStorage->RemoveFile(Source.c_str(), IStorage::TYPE_SAVE))
					++Converted;
				vOrganize.push_back(Target);
			}
			for(const auto &Source : vOrganize)
			{
				if(m_ConversionCancel.load())
					break;
				std::vector<unsigned char> vData;
				if(!Read(Source, vData))
					continue;
				std::string Map = ReplayMapName(vData);
				if(Map.empty() || Map == "." || Map.find("..") != std::string::npos || Map.find_first_of("/\\:") != std::string::npos || Map.find('\0') != std::string::npos)
					Map = "misc";
				const size_t Slash = Source.rfind('/');
				const std::string Target = Source.substr(0, Slash + 1) + Map + Source.substr(Slash);
				if(Target.size() > 248 || !SaveNewReplayFile(pStorage, Target, vData.data(), vData.size()))
					continue;
				if(Matches(Target, vData) && Matches(Source, vData))
					pStorage->RemoveFile(Source.c_str(), IStorage::TYPE_SAVE);
			}
			return Converted;
		});
	}

	void CKrxTas::UpdateLegacyConversion()
	{
		if(!m_ConversionFuture.valid() || m_ConversionFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return;
		const int Converted = m_ConversionFuture.get();
		RefreshFiles();
		char aMessage[128];
		str_format(aMessage, sizeof(aMessage), "TAS: Converted %d replays to new format.", Converted);
		Message(aMessage);
	}

	void CKrxTas::StopConversionWorker()
	{
		m_ConversionCancel.store(true);
		if(m_ConversionFuture.valid())
			m_ConversionFuture.get();
	}

	void CKrxTas::AnalyzeReplay()
	{
		// Keep the one-shot request queued until the previous result is drained.
		if(m_AnalysisFuture.valid())
			return;
		g_Config.m_KrxTasAnalyzerAnalyze = 0;
		if(m_Replay.m_aFrames[0].empty())
		{
			Message("Load or record a replay before analyzing stability.");
			return;
		}
		auto pInitial = std::make_unique<CGameWorld>();
		int Id = m_aIds[0];
		if(m_pFirstSnapshot)
			pInitial->CopyWorldIsolated(m_pFirstSnapshot.get());
		else
		{
			const int Slot = g_Config.m_ClDummy;
			const std::array<int, 2> aIds = m_aIds[0] >= 0 ? m_aIds : std::array<int, 2>{GameClient()->m_aLocalIds[Slot], GameClient()->m_aLocalIds[!Slot]};
			if(Client()->State() != IClient::STATE_ONLINE ||
				!PrepareReplayAnalysisWorld(m_Replay, Active() ? *m_pWorld : GameClient()->m_GameWorld, aIds, *pInitial))
			{
				Message("Replay analysis needs an online world containing each recorded tee.");
				return;
			}
			Id = aIds[0];
			m_aIds = aIds;
			// Retain the pre-input world immediately; rebuild the rewind window
			// in bounded render slices, never ticking the live collision or tuning.
			ClearSnapshots();
			StoreSnapshot(*pInitial, 0);
			if(!m_pFirstSnapshot) // Even one world can exceed the rewind budget.
				m_pFirstSnapshot = Snapshot(*pInitial);
			m_pAnalysisHistory = std::make_unique<CAnalysisHistory>();
			auto &History = *m_pAnalysisHistory;
			History.m_pCollision = pInitial->Collision()->CreateIsolatedCopy();
			std::copy_n(pInitial->TuningList(), History.m_aTuning.size(), History.m_aTuning.begin());
			History.m_World.CopyWorldIsolated(pInitial.get());
			History.m_World.RebindCollision(History.m_pCollision.get());
			History.m_World.RebindTuning(History.m_aTuning.data());
		}
		auto pCollision = pInitial->Collision()->CreateIsolatedCopy();
		pInitial->RebindCollision(pCollision.get());
		std::array<CTuningParams, 256> aTuning;
		std::copy_n(pInitial->TuningList(), aTuning.size(), aTuning.begin());
		const float Speed = g_Config.m_KrxTasAnalyzerSpeed / 100.0f;
		char aMessage[160];
		str_format(aMessage, sizeof(aMessage), "Analyzing stability for reference TAS recorded at speed %.2f...", Speed);
		Message(aMessage);
		m_AnalysisFrames = reinterpret_cast<uintptr_t>(m_Replay.m_aFrames[0].data());
		m_AnalysisCancel.store(false);
		pInitial->CapturePredictionSettings(g_Config.m_ClDummy);
		m_AnalysisFuture = std::async(std::launch::async,
			[this, Replay = m_Replay, Id, Speed, aTuning, pCollision = std::move(pCollision), pInitial = std::move(pInitial), pEngine = GameClient()->KrxEngine()]() mutable {
				pInitial->RebindTuning(aTuning.data());
				return AnalyzeReplayStability(Replay, *pInitial, Id, Speed, &m_AnalysisCancel, pEngine);
			});
	}

	void CKrxTas::InvalidateAnalysis()
	{
		// A single in-flight generation owns this flag until get(), even if
		// the worker has already finished and its result is awaiting publication.
		if(m_AnalysisFuture.valid())
			m_AnalysisCancel.store(true);
		m_pAnalysisHistory.reset();
	}

	void CKrxTas::UpdateAnalysis()
	{
		if(!m_AnalysisFuture.valid())
			return;
		// Fake Aim commits a replacement vector outside the recording pipeline.
		if(m_AnalysisFrames != reinterpret_cast<uintptr_t>(m_Replay.m_aFrames[0].data()))
			InvalidateAnalysis();
		if(m_pAnalysisHistory)
		{
			auto &History = *m_pAnalysisHistory;
			auto &World = History.m_World;
			const size_t Count = m_Replay.m_aFrames[0].size();
			for(int Step = 0; Step < 8 && History.m_Next + 1 < Count; ++Step)
			{
				const size_t I = History.m_Next++;
				for(int Track = 0; Track < 2; ++Track)
					if(I < m_Replay.m_aFrames[Track].size())
						if(auto *pTee = World.GetCharacterById(m_aIds[Track]))
							pTee->OnPredictedInput(&m_Replay.m_aFrames[Track][I].m_Input);
				World.Tick();
				World.m_PredictedEvents.clear();
				StoreSnapshot(World, History.m_Next);
				// Retained snapshots must outlive the private build buffers.
				if(!m_vWorlds.empty())
				{
					auto &Stored = *m_vWorlds.back().m_pWorld;
					Stored.RebindCollision(m_pFirstSnapshot->Collision());
					Stored.RebindTuning(m_pFirstSnapshot->TuningList());
				}
			}
			if(History.m_Next + 1 < Count)
				return;
			m_pAnalysisHistory.reset();
		}
		if(m_AnalysisFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return;
		const auto Result = m_AnalysisFuture.get();
		if(m_AnalysisCancel.load() || Result.m_Cancelled)
			return;
		if(!Result.m_Error.empty())
		{
			Message(Result.m_Error.c_str());
			return;
		}
		for(const auto &Range : Result.m_vRanges)
		{
			char aMessage[128];
			str_format(aMessage, sizeof(aMessage), "> Stable range found: [%.2f] - [%.2f]", Range.m_Min, Range.m_Max);
			Message(aMessage);
		}
		Message("Analysis complete.");
	}

	void CKrxTas::StopAnalysisWorker()
	{
		InvalidateAnalysis();
		if(m_AnalysisFuture.valid())
			m_AnalysisFuture.get();
	}

	void CKrxTas::CancelFentPrefix()
	{
		if(!m_FentPrefix)
			return;
		m_FentPrefix = false;
		if(m_Replay.m_aFrames[0].size() == 50 && !m_WasRecording)
			ClearReplay();
	}

	bool CKrxTas::PrepareForFent()
	{
		// Keep an exclusive recovery copy before a search replaces unsaved work.
		if(!m_Replay.m_aFrames[0].empty())
		{
			std::vector<unsigned char> vData;
			std::string Error;
			char aStamp[64];
			str_timestamp(aStamp, sizeof(aStamp));
			const std::string Path = std::string("replays/auto/pre-fent-") + aStamp + ".tas";
			if(!EncodeReplay(m_Replay, vData, Error) || !SaveNewReplayFile(Storage(), Path, vData.data(), vData.size()))
			{
				Message("FentBot: Could not back up the current replay. Search cancelled.", 2);
				return false;
			}
			RefreshFiles();
		}
		m_FentPrefix = WarmUp(true);
		return m_FentPrefix;
	}

	void CKrxTas::ImportInputs(const CGameWorld &Initial, int Id, const std::vector<CNetObj_PlayerInput> &vInputs)
	{
		if(!m_FentPrefix || !m_pWorld || !m_pPreviousWorld)
			return;
		m_FentPrefix = false;
		// Check the planned finish on a fresh world, not the editor's warm-up world.
		if(!vInputs.empty())
		{
			CGameWorld Probe;
			Probe.CopyWorldIsolated(&GameClient()->m_GameWorld);
			SetTasPredictionFlags(Probe);
			int StartTick = 0, FinishTick = 0, FinishTicks = 0;
			for(size_t I = 0; I < vInputs.size() + 10; ++I)
			{
				auto *pTee = Probe.GetCharacterById(Id);
				if(!pTee)
					break;
				const auto &Input = I < vInputs.size() ? vInputs[I] : vInputs.back();
				pTee->OnDirectInput(&Input);
				++Probe.m_GameTick;
				pTee->OnPredictedInput(&Input);
				Probe.Tick();
				pTee = Probe.GetCharacterById(Id);
				if(!pTee)
					break;
				if(TouchesRaceTile(*Collision(), *pTee, TILE_START))
					StartTick = Probe.GameTick();
				if(!FinishTicks && TouchesRaceTile(*Collision(), *pTee, TILE_FINISH))
					FinishTick = Probe.GameTick();
				if(StartTick && FinishTick)
				{
					FinishTicks = FinishTick - StartTick;
					FinishTick = 0;
					const float Seconds = FinishTicks / 50.0f;
					char aTime[128];
					str_format(aTime, sizeof(aTime), "TAS: Finished in %d minute(s) %5.2f second(s).", (int)Seconds / 60, std::fmod(Seconds, 60.0f));
					Message(aTime);
				}
			}
			// The plan duration is a fallback, not proof of crossing a finish.
			if(!FinishTicks)
			{
				char aFinish[96];
				str_format(aFinish, sizeof(aFinish), "FentBot - Finished in: %.2f second(s)", (float)vInputs.size() / (float)SERVER_TICK_SPEED);
				Message(aFinish, 0, "FentBot");
			}
		}
		// 2d9b00 appends to the 50-frame prefix, always into replay_local,
		// even when the active character is the dummy. Preserve that ordering.
		InvalidateAnalysis();
		m_pWorld->CopyWorldIsolated(&Initial);
		std::vector<CNetObj_PlayerInput> vAllInputs;
		vAllInputs.reserve(vInputs.size() + 1);
		vAllInputs.push_back(GameClient()->m_Controls.m_aInputData[g_Config.m_ClDummy]);
		vAllInputs.insert(vAllInputs.end(), vInputs.begin(), vInputs.end());
		const size_t Prefix = m_Replay.m_aFrames[0].size();
		bool CrossedStart = false, CrossedFinish = false;
		for(const auto &Input : vAllInputs)
		{
			m_pPreviousWorld->CopyWorldIsolated(m_pWorld.get());
			auto *pCharacter = m_pWorld->GetCharacterById(Id);
			if(!pCharacter)
				break;
			pCharacter->OnDirectInput(&Input);
			++m_pWorld->m_GameTick;
			pCharacter->OnPredictedInput(&Input);
			m_pWorld->Tick();
			pCharacter = m_pWorld->GetCharacterById(Id);
			if(!pCharacter)
				break;
			CrossedStart |= TouchesRaceTile(*Collision(), *pCharacter, TILE_START);
			CrossedFinish |= CrossedStart && TouchesRaceTile(*Collision(), *pCharacter, TILE_FINISH);
			m_Replay.m_aFrames[0].push_back({Input, pCharacter->Core()->m_Pos});
			m_FrameJsonBytes += ReplayFrameBytes(m_Replay.m_aFrames[0].back());
			StoreSnapshot(*m_pWorld, m_Replay.m_aFrames[0].size() - 1);
		}
		const auto &vFrames = m_Replay.m_aFrames[0];
		const auto *pEnd = m_pWorld->GetCharacterById(Id);
		const bool Complete = vFrames.size() == Prefix + vAllInputs.size();
		const bool Matches = Complete && ValidateReplayPositions(m_Replay, GameClient()->m_GameWorld, m_aIds);
		const char *pResult = !Complete ? "Transfer interrupted" : !Matches ? "Replay diverges from live start" :
			CrossedFinish ? "Finish reached" : pEnd && pEnd->m_FreezeTime > 0 ? "Partial route: ended frozen" : "Partial route: no finish";
		char aMessage[160];
		str_format(aMessage, sizeof(aMessage), "FentBot: %s (%d TAS frames).", pResult, (int)vFrames.size());
		Message(aMessage, Matches && CrossedFinish ? 0 : 2);
	}
}
