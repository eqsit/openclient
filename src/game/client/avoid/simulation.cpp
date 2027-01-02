#include "simulation.h"

#include <engine/engine.h>
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/krx/parallel_prediction.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/pickup.h>
#include <game/collision.h>
#include <game/mapitems.h>

namespace OpenKrx
{
	int WeaponOnDirectInput(const CGameWorld &Source, int ClientId, const CNetObj_PlayerInput &Input)
	{
		const auto *pSource = const_cast<CGameWorld &>(Source).GetCharacterById(ClientId);
		if(!pSource)
			return -1;
		// No switch in flight needs no copy. New WantedWeapon alone must not
		// be treated as ready: DDNet HandleWeaponSwitch reads m_Input's previous
		// wanted weapon, while OnDirectInput has only updated m_LatestInput.
		const int Active = pSource->GetActiveWeapon();
		const int Pending = pSource->DiagnosticCurrentInput().m_WantedWeapon;
		if(pSource->DiagnosticReloadTimer() != 0 ||
			((Pending <= 0 || Pending == Active + 1) && pSource->DiagnosticQueuedWeapon() < 0 &&
				Input.m_NextWeapon == pSource->DiagnosticLatestInput().m_NextWeapon &&
				Input.m_PrevWeapon == pSource->DiagnosticLatestInput().m_PrevWeapon))
			return Active;
		CGameWorld Probe;
		Probe.CopyWorldIsolated(&Source);
		auto *pCharacter = Probe.GetCharacterById(ClientId);
		pCharacter->OnDirectInput(&Input);
		return pCharacter->GetActiveWeapon();
	}

	std::optional<CImmediateWeaponSwitch> ImmediateWeaponSwitch(CGameClient &Client, int ClientId,
		const CNetObj_PlayerInput &Input, int Weapon)
	{
		const auto *pSnap = Client.m_Snap.m_pLocalCharacter;
		const int Slot = g_Config.m_ClDummy;
		if(!pSnap || ClientId < 0 || ClientId != Client.m_Snap.m_LocalClientId ||
			ClientId != Client.m_aLocalIds[Slot] || Client.m_Tas.Active() || Client.m_NullTas.Editing() || Client.m_NullTas.Replaying() ||
			g_Config.m_KrxRecordReplay || g_Config.m_KrxLoadReplay ||
			(Input.m_PlayerFlags & (PLAYERFLAG_CHATTING | PLAYERFLAG_SPEC_CAM)) ||
			Weapon < WEAPON_HAMMER || Weapon >= WEAPON_NINJA)
			return std::nullopt;
		const int Current = pSnap->m_Weapon;
		const auto &Character = Client.m_Snap.m_aCharacters[ClientId];
		const auto &Last = Client.m_Controls.m_aLastData[Slot];
		if(Current < WEAPON_HAMMER || Current >= WEAPON_NINJA || Current == Weapon || !Character.m_HasExtendedData ||
			(Input.m_WantedWeapon && Input.m_WantedWeapon != Current + 1) ||
			Input.m_NextWeapon != Last.m_NextWeapon || Input.m_PrevWeapon != Last.m_PrevWeapon)
			return std::nullopt;

		constexpr std::array<int, NUM_WEAPONS> aFlags = {
			CHARACTERFLAG_WEAPON_HAMMER, CHARACTERFLAG_WEAPON_GUN, CHARACTERFLAG_WEAPON_SHOTGUN,
			CHARACTERFLAG_WEAPON_GRENADE, CHARACTERFLAG_WEAPON_LASER, CHARACTERFLAG_WEAPON_NINJA};
		const int Flags = Character.m_ExtendedData.m_Flags;
		if(!(Flags & aFlags[Current]) || !(Flags & aFlags[Weapon]) || (Flags & aFlags[WEAPON_NINJA]))
			return std::nullopt;
		for(auto *pWorld : {&Client.KrxGameWorld(), &Client.KrxPredictedWorld()})
		{
			const auto *pLocal = pWorld->GetCharacterById(ClientId);
			if(!pLocal || pLocal->GetActiveWeapon() != Current || pLocal->DiagnosticQueuedWeapon() >= 0 ||
				pLocal->DiagnosticReloadTimer() != 0 || pLocal->DiagnosticNumInputs() < 2 ||
				pLocal->m_FreezeTime > 0 || pLocal->Core()->m_DeepFrozen || pLocal->Core()->m_LiveFrozen ||
				pLocal->Core()->m_aWeapons[Weapon].m_Ammo == 0)
				return std::nullopt;
			const auto &Latest = pLocal->DiagnosticLatestInput();
			if(Latest.m_NextWeapon != Last.m_NextWeapon || Latest.m_PrevWeapon != Last.m_PrevWeapon)
				return std::nullopt;
			for(int Id = 0; Id < NUM_WEAPONS; ++Id)
				if(pLocal->Core()->m_aWeapons[Id].m_Got != ((Flags & aFlags[Id]) != 0))
					return std::nullopt;
		}

		// Direct weapon selection can read the previous tick's WantedWeapon.
		// With WantedWeapon cleared, the server consumes relative presses before Fire.
		const auto Steps = [&](int Direction) {
			int Presses = 1;
			for(int Id = (Current + Direction + NUM_WEAPONS) % NUM_WEAPONS; Id != Weapon;
				Id = (Id + Direction + NUM_WEAPONS) % NUM_WEAPONS)
				Presses += (Flags & aFlags[Id]) != 0;
			return Presses;
		};
		const int Next = Steps(1), Prev = Steps(-1);
		CImmediateWeaponSwitch Switch{Input.m_NextWeapon, Input.m_PrevWeapon};
		if(Next <= Prev)
			Switch.m_NextWeapon = (Switch.m_NextWeapon + 2 * Next) & INPUT_STATE_MASK;
		else
			Switch.m_PrevWeapon = (Switch.m_PrevWeapon + 2 * Prev) & INPUT_STATE_MASK;
		return Switch;
	}

	std::vector<CBlatantPlan> CGameWorldSimulation::SearchCandidates(const std::vector<CNetObj_PlayerInput> &vInputs, int CheckTicks) const
	{
		return EvaluateBatch(vInputs, CheckTicks, std::nullopt);
	}

	CBlatantPlan CGameWorldSimulation::Continuation(const CNetObj_PlayerInput &Input, int CheckTicks, std::optional<vec2> Anchor) const
	{
		auto vPlans = EvaluateBatch({Input}, CheckTicks, Anchor);
		return std::move(vPlans.front());
	}

	std::vector<CBlatantPlan> CGameWorldSimulation::EvaluateBatch(const std::vector<CNetObj_PlayerInput> &vInputs, int CheckTicks, std::optional<vec2> Anchor) const
	{
		if(vInputs.empty())
			return {};
	const int Count = static_cast<int>(vInputs.size());
	std::vector<CBlatantPlan> vResults(Count);
	RunPredictionRanges(m_pJobEngine, Count, [&](int Begin, int End) {
		for(int Index = Begin; Index < End; ++Index)
			vResults[Index] = CBlatantPlanner::Greedy(*this, vInputs[Index], CheckTicks, Anchor);
	});
		return vResults;
	}

	std::unique_ptr<IBlatantSimulation> CGameWorldSimulation::Clone() const
	{
		auto pResult = std::make_unique<CGameWorldSimulation>();
		pResult->CopyFrom(m_World, m_LocalClientId);
		pResult->m_pGameClient = m_pGameClient;
		pResult->m_pJobEngine = m_pJobEngine;
		pResult->m_LimitAutomaticFire = m_LimitAutomaticFire;
		pResult->m_AllowImmediateShot = m_AllowImmediateShot;
		pResult->m_AutomaticFireStep = m_AutomaticFireStep;
		return pResult;
	}

	void CGameWorldSimulation::CopyFrom(const CGameWorld &SourceWorld, int LocalClientId, bool PredictWeapons)
	{
		m_World.CopyWorldIsolated(&SourceWorld);
		m_World.m_WorldConfig.m_PredictWeapons |= PredictWeapons;
		// Avoid and Rocket share the recovered KRX speculative projectile rules.
		// The live DDNet world keeps its normal rules unless explicitly opted in.
		m_World.m_WorldConfig.m_KrxPrediction = true;
		m_World.m_WorldConfig.m_KrxAvoidDeath = KrxAvoidAgentsActive() && g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 2 && g_Config.m_AvoidBlatantDeath;
		m_World.m_WorldConfig.m_KrxAvoidTeles = KrxAvoidAgentsActive() && g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 2 && g_Config.m_AvoidBlatantTeles;
		m_LocalClientId = LocalClientId;
		m_pLocal = LocalClientId >= 0 ? m_World.GetCharacterById(LocalClientId) : nullptr;
		m_pGameClient = nullptr;
		m_pJobEngine = nullptr;
		m_LimitAutomaticFire = m_AllowImmediateShot = false;
		m_AutomaticFireStep = 0;
	}

	void CGameWorldSimulation::PreparePlayers(bool PredictPlayers, CGameClient *pGameClient)
	{
		m_pGameClient = pGameClient;
		m_pJobEngine = pGameClient ? pGameClient->KrxEngine() : nullptr;
		if(pGameClient)
		{
			// 21e3c0 uses the active local tuning, not the projectile owner's zone.
			m_World.m_WorldConfig.m_KrxExplosionStrengthValid = true;
			m_World.m_WorldConfig.m_KrxExplosionStrength = pGameClient->m_aTuning[g_Config.m_ClDummy].m_ExplosionStrength;
		}
		const int SnapId = pGameClient ? pGameClient->m_Snap.m_LocalClientId : m_LocalClientId;
		const auto *pCenter = m_World.GetCharacterById(SnapId);
		if(!m_pLocal || !pCenter || (pGameClient && !pGameClient->m_Snap.m_aCharacters[SnapId].m_Active))
		{
			m_pLocal = nullptr;
			return;
		}
		// The snapshot tee sets the radius origin; the active slot is exempt.
		const vec2 Center = pCenter->m_Pos;
		const float Radius = HookLength() + 56.0f;
		for(int Id = 0; Id < MAX_CLIENTS; ++Id)
		{
			auto *pCharacter = m_World.GetCharacterById(Id);
			if(!pCharacter || Id == m_LocalClientId || pCharacter->m_IsLocal)
				continue;
			if(!PredictPlayers || distance(Center, pCharacter->m_Pos) > Radius ||
				(pGameClient && ((!pGameClient->m_Snap.m_aCharacters[Id].m_Active && pCharacter->m_SnapTicks > 10) || pGameClient->IsOtherTeam(Id))))
				delete pCharacter;
		}
	}

	void CGameWorldSimulation::Tick(const CNetObj_PlayerInput &Input)
	{
		if(!m_pLocal)
			return;
		CNetObj_PlayerInput Copy = Input;
		if(m_LimitAutomaticFire && (!m_AllowImmediateShot || m_AutomaticFireStep > 0))
		{
			// Use the world's current counter, not the candidate's possibly stale
			// NSIF counter: jumping between even counters can still create presses.
			Copy.m_Fire = m_pLocal->DiagnosticLatestInput().m_Fire;
			if(Copy.m_Fire & 1)
				Copy.m_Fire = (Copy.m_Fire + 1) & INPUT_STATE_MASK;
		}
		++m_AutomaticFireStep;
		m_pLocal->OnDirectInput(&Copy);
		m_World.m_GameTick++;
		m_pLocal->OnPredictedInput(&Copy);
		m_World.Tick();
		m_pLocal = m_World.GetCharacterById(m_LocalClientId);
	}

	bool CGameWorldSimulation::Frozen() const
	{
		// 2cc900/cd750 read character+318 (tile contact) and +319 (deep),
		// not +31a (persistent live freeze).
		if(!m_pLocal)
			return true;
		return m_pLocal->m_FreezeTime > 0 || m_pLocal->Core()->m_DeepFrozen || m_pLocal->Core()->m_IsInFreeze;
	}

	bool CGameWorldSimulation::OnUnfreezeTile() const
	{
		if(!m_pLocal)
			return false;
		// KRX's custom 0x14023cd10 returns the raw game-layer tile. DDNet's
		// GetCollisionAt filters out tile 11 entirely, so it cannot be used here.
		const vec2 Pos(static_cast<int>(m_pLocal->m_Pos.x), static_cast<int>(m_pLocal->m_Pos.y));
		return m_World.Collision()->GetTileIndex(m_World.Collision()->GetPureMapIndex(Pos)) == TILE_UNFREEZE;
	}

	vec2 CGameWorldSimulation::Position() const
	{
		return m_pLocal ? m_pLocal->m_Pos : vec2(0.0f, 0.0f);
	}

	float CGameWorldSimulation::HookLength() const
	{
		// 2cd0c0/2b3980/4460 read client+55a0b4 directly: HookLength at
		// offset 8*sizeof(int) in the first tuning slot (base+55a094).
		// This is independent of the local character's tune zone and dummy slot.
		if(m_pGameClient)
			return m_pGameClient->m_aTuning[0].m_HookLength;
		return m_pLocal ? m_pLocal->GlobalTuning()->m_HookLength : 380.0f;
	}

	std::optional<vec2> FindBlatantHookPoint(const CCollision *pCollision, CGameClient *pGameClient,
		int ClientId, vec2 Position, vec2 Aim, float HookLength)
	{
		const vec2 QuantizedAim(static_cast<int>(Aim.x), static_cast<int>(Aim.y));
		const vec2 To = Position + normalize(QuantizedAim) * (HookLength - 28.0f);
		vec2 HitPos = To;
		// Use interpolated live players, independently of speculative movement.
		if(pGameClient && pGameClient->IntersectCharacter(Position, To, HitPos, ClientId, nullptr, false) != -1)
			return std::nullopt;
		int TeleNumber = 0;
		const int Hit = pCollision->IntersectLineTeleHook(Position, To, &HitPos, nullptr, &TeleNumber);
		if(Hit == TILE_SOLID && HitPos != vec2(0, 0))
			return HitPos;
		return std::nullopt;
	}

	std::optional<vec2> CGameWorldSimulation::HookPoint(vec2 Aim) const
	{
		if(!m_pLocal)
			return std::nullopt;
		return FindBlatantHookPoint(m_World.Collision(), m_pGameClient, m_LocalClientId, m_pLocal->m_Pos, Aim, HookLength());
	}

	std::unique_ptr<IBlatantSimulation> CreateSimulation(CGameClient *pGameClient, int ClientId, bool PredictPlayers, bool PendingAutomaticFire, bool AllowImmediateShot)
	{
		auto pResult = std::make_unique<CGameWorldSimulation>();
		// 0x1402cd0c0 always starts from the predicted world (client+0x5b3f38).
		// Player prediction only decides whether the snapshot contains other tees.
		// A missing predicted local tee makes cd0c0 fail. Falling back to the
		// authoritative world would silently plan from a different point in time.
		pResult->CopyFrom(pGameClient->KrxPredictedWorld(), ClientId);
		pResult->PreparePlayers(PredictPlayers, pGameClient);
		if(PendingAutomaticFire)
			pResult->LimitPendingAutomaticFire(AllowImmediateShot);
		return pResult;
	}
}

std::optional<vec2> OpenKrx::CGameWorldSimulation::DragAim()
{
	if(!m_pGameClient || !m_pLocal)
		return std::nullopt;
	// FindDragAim binds a private probe to this tee, including in NRX.
	return m_pGameClient->m_Aimbot.FindDragAim(m_World, m_LocalClientId, m_pGameClient,
		m_pGameClient->m_Controls.m_aMousePos[g_Config.m_ClDummy]);
}