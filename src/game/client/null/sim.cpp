// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "sim.h"

#include <base/dbg.h>
#include <base/mem.h>

#include <engine/shared/config.h>

#include <game/client/laser_data.h>
#include <game/client/gameclient.h>
#include <game/client/projectile_data.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/laser.h>
#include <game/client/prediction/entities/pickup.h>
#include <game/client/prediction/entities/projectile.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace {

// How far a blast still delivers its full force, taken from the engine.
//
// CGameWorld::CreateExplosion damps by distance across a band: everything inside
// forty-eight units of the centre gets the whole of the explosion strength, and
// past that it falls off linearly to nothing at a hundred and thirty-five. The
// inner figure is the one worth building on, because it is the only boundary in
// there with a meaning - outside it the danger is graded, and grading is what a
// price is for; inside it there is nothing to grade.
constexpr float EXPLOSION_INNER_RADIUS = 48.0f;

/**
 * Copies a world without joining the source's prediction chain.
 *
 * CGameWorld::CopyWorld() does not just copy: it points the source at the copy,
 * invalidates the source's previous copy and links every source entity to its
 * clone. When the source is CGameClient::m_PredictedWorld that chain belongs to
 * m_PrevPredictedWorld and drives prediction smoothing, so we remember the state,
 * copy, put it back, and then cut the copy loose. With no parents and no children
 * left, ticking the copy or throwing it away can no longer write anything into
 * the source.
 */
void CopyDetached(CGameWorld *pDst, CGameWorld *pSrc)
{
	CEntity::CScopedMemoryReuse Reuse;
	pDst->CopyWorldIsolated(pSrc, true);
	pDst->m_WorldConfig.m_NullPrediction = true;
	pDst->m_WorldConfig.m_KrxPrediction = false;
	pDst->m_WorldConfig.m_KrxAvoidDeath = false;
	pDst->m_WorldConfig.m_KrxAvoidTeles = false;
	pDst->m_Core.m_IsNullPrediction = true;
}

// Close enough that an attacker would reach for the hammer instead of the hook.
// Generous on purpose: the physics decides whether the swing actually connects,
// this only decides whether it is worth trying.
constexpr float HAMMER_THREAT_RANGE = 120.0f;

} // namespace

CNullInputSimulation::CNullInputSimulation() = default;
CNullInputSimulation::~CNullInputSimulation() = default;

CGameWorld &CNullInputSimulation::Prepare(CGameWorld &Source)
{
	if(m_pSource != &Source)
	{
		m_apMaps = {};
		m_pSeed.reset();
		m_pSource = &Source;
		if(!Source.ReadSwitchers().empty())
		{
			// Index timers once for all boost search lanes.
			m_pSeed = std::make_unique<CGameWorld>();
			m_pSeed->CopyWorldIsolated(&Source, true);
		}
	}
	return m_pSeed ? *m_pSeed : Source;
}

CCollision &CNullInputSimulation::Map(int Lane)
{
	auto &pMap = m_apMaps[Lane];
	if(!pMap)
	{
		pMap = m_pSource->Collision()->CreateSynchronousPredictionCopy();
		pMap->EnableChangeJournal();
	}
	dbg_assert(pMap->JournalTileMark() == 0, "dirty Null prediction lane");
	return *pMap;
}

CNetObj_PlayerInput NullHeldInput(CGameClient *pClient, int Dummy)
{
	CNetObj_PlayerInput Input = pClient->m_Controls.m_aInputData[Dummy];
	const bool Inactive = Dummy == !g_Config.m_ClDummy;
	const bool ProtectedHammer = Inactive && g_Config.m_ClDummyHammer && g_Config.m_NullGodModeDummy &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_DUMMY);
	if(Inactive)
	{
		Input.m_Fire = pClient->m_DummyInput.m_Fire;
		Input.m_WantedWeapon = pClient->m_DummyInput.m_WantedWeapon;
		if(ProtectedHammer && pClient->m_aLocalIds[Dummy] >= 0 && pClient->m_aLocalIds[Dummy] < MAX_CLIENTS)
		{
			Input.m_WantedWeapon = WEAPON_HAMMER + 1;
			Input.m_Fire = pClient->m_DummyFire % 25 == 0 ? (Input.m_Fire + 1) | 1 : (Input.m_Fire + 1) & ~1;
			const vec2 Aim = pClient->m_LocalCharacterPos - pClient->m_aClients[pClient->m_aLocalIds[Dummy]].m_Predicted.m_Pos;
			Input.m_TargetX = (int)Aim.x;
			Input.m_TargetY = (int)Aim.y;
		}
	}

	// Rebuilt from the live key state, because m_Direction is only folded into the
	// input when one is actually sent - without this a simulation would be a tick
	// behind the keys.
	//
	// Unless something else is holding them. Judging the player's keys while the tee
	// is being driven by something else is judging a tee that does not exist.
	//
	// Taken from the bot itself and NOT from m_aInputData, which is the correction
	// that made the safety story true rather than merely stated. The bottom of
	// SnapInput restores the player's keys into those fields once the packet has
	// been taken - so read there, god mode was watching an idle keyboard while the
	// tee walked itself into freeze. It found nothing wrong with pressing nothing,
	// and stood aside the whole way.
	if(Dummy == g_Config.m_ClDummy && pClient->m_FlyMode.HandsOffActive())
	{
		if(pClient->m_NullSerial.Driving() && pClient->m_NullSerial.Target() == pClient->m_FlyMode.HandsOffAttack())
			return pClient->m_NullSerial.Wanted();
		CNetObj_PlayerInput Wanted = Input;
		pClient->m_FlyMode.ApplyHandsOff(&Wanted);
		return Wanted;
	}
	if(pClient->m_NullSerial.Driving() && Dummy == g_Config.m_ClDummy)
		return pClient->m_NullSerial.Wanted();
	// The dummy's killer, watched by the dummy's god mode the same way - so the survival
	// side judges what the bot is really doing on the dummy, not an idle keyboard.
	if(pClient->m_NullSerialDummy.Driving() && Inactive && !ProtectedHammer)
		return pClient->m_NullSerialDummy.Wanted();
	// Copy/control already fold their desired movement into this slot. Replacing
	// its direction with the inactive keyboard would simulate a different tee.
	if(Dummy == !g_Config.m_ClDummy && (g_Config.m_ClDummyCopyMoves || g_Config.m_ClDummyControl))
		return Input;

	Input.m_Direction = 0;
	if(pClient->m_Controls.m_aInputDirectionLeft[Dummy] && !pClient->m_Controls.m_aInputDirectionRight[Dummy])
		Input.m_Direction = -1;
	else if(!pClient->m_Controls.m_aInputDirectionLeft[Dummy] && pClient->m_Controls.m_aInputDirectionRight[Dummy])
		Input.m_Direction = 1;
	if(Inactive && g_Config.m_NullSerialKillerDummy && !pClient->DummyHookHeld())
	{
		Input.m_Direction = 0;
		Input.m_Jump = 0;
		Input.m_Hook = 0;
	}
	return Input;
}

bool CNullSim::Snapshot(CGameClient *pClient, int ClientId)
{
	m_RejectFreezeContact = ClientId == pClient->m_aLocalIds[g_Config.m_ClDummy] &&
		pClient->m_FlyMode.HandsOffActive();
	m_RejectTeleports = false;
	m_pChar = nullptr;
	for(bool &HasCheckpoint : m_aHasCheckpoint)
		HasCheckpoint = false;
	m_ClientId = ClientId;
	m_pCollision = pClient->Collision();

	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	const int Slot = ClientId == pClient->m_aLocalIds[!g_Config.m_ClDummy] ? !g_Config.m_ClDummy : g_Config.m_ClDummy;
	auto &Source = pClient->NullPredictionWorld(Slot);
	if(!Source.Collision() || Source.GetCharacterById(ClientId) == nullptr)
		return false;

	m_pBranchMap = Source.Collision()->CreateSynchronousPredictionCopy();
	m_pCollision = m_pBranchMap.get();
	m_Copies++;
	CopyDetached(&m_Base, &Source);
	m_Base.RebindCollision(m_pBranchMap.get());

	// Remember the weapons the tee really owns, before the editor may hand it the whole arsenal,
	// so turning "all weapons" back off can restore exactly this set.
	for(bool &Got : m_aOrigWeaponGot)
		Got = false;
	if(CCharacter *pSelfOrig = m_Base.GetCharacterById(ClientId))
		for(int Weapon = 0; Weapon < NUM_WEAPONS; Weapon++)
			m_aOrigWeaponGot[Weapon] = pSelfOrig->GetWeaponGot(Weapon);

	// Our own weapons, made fireable in the rollout.
	//
	// The snapshot fills ammo in only for the weapon actually in hand. A DDNetCharacter
	// carries WHICH weapons we own - the got flags ReadDDNet sets - but not how much ammo
	// each holds, so every weapon we are not carrying reads as empty. That is invisible
	// until something tries to fire one: an auto-weapon switch plans a shot from a grenade
	// the sim believes has no shells, the rollout's FireWeapon declines it, and the whole
	// move scores as the switch that did nothing. On DDRace ammo is unlimited, so the
	// honest count for anything owned is infinite - setting it here is what lets a
	// switched-to weapon go off in the rollout and, read back through Char(), what lets
	// the switch be offered at all. Only the empties are filled, so a real count is left
	// as it is, and only on DDRace, where "unlimited" is true - off it ammo is finite and
	// a weapon not in hand has an amount we cannot know, so it is left alone and a switch
	// to it simply is not planned.
	if(m_Base.m_WorldConfig.m_IsDDRace)
	{
		CCharacter *pSelf = m_Base.GetCharacterById(ClientId);
		if(pSelf != nullptr)
		{
			for(int Weapon = 0; Weapon < NUM_WEAPONS; Weapon++)
				if(pSelf->GetWeaponGot(Weapon) && pSelf->GetWeaponAmmo(Weapon) == 0)
					pSelf->SetWeaponAmmo(Weapon, -1);
		}
	}

	Rewind();
	return m_pChar != nullptr;
}

void CNullSim::SeedFrom(CNullSim &Src)
{
	m_RejectFreezeContact = Src.m_RejectFreezeContact;
	m_RejectTeleports = Src.m_RejectTeleports;
	m_ClientId = Src.m_ClientId;
	m_pBranchMap = Src.m_pCollision->CreateSynchronousPredictionCopy();
	m_pCollision = m_pBranchMap.get();
	m_Adversarial = Src.m_Adversarial;
	m_AdversaryReleaseOnHammer = Src.m_AdversaryReleaseOnHammer;
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
		m_aAfk[Id] = Src.m_aAfk[Id];
	for(int Weapon = 0; Weapon < NUM_WEAPONS; ++Weapon)
		m_aOrigWeaponGot[Weapon] = Src.m_aOrigWeaponGot[Weapon];

	// The pristine, already-pruned snapshot. Detached like every other copy here, so
	// a worker ticking its own world can never reach back into the caller's.
	m_Copies++;
	CopyDetached(&m_Base, &Src.m_Base);
	m_Base.RebindCollision(m_pBranchMap.get());

	// Everything a rollout reads while scoring, copied verbatim so each worker judges
	// against the identical picture: the hammer list and its reaches, the rocket list
	// and which of them have committed, and both reach figures.
	m_NumHammerThreats = Src.m_NumHammerThreats;
	m_HammerReach = Src.m_HammerReach;
	for(int i = 0; i < m_NumHammerThreats; i++)
	{
		m_aHammerThreats[i] = Src.m_aHammerThreats[i];
		m_aThreatReach[i] = Src.m_aThreatReach[i];
	}
	m_NumRocketThreats = Src.m_NumRocketThreats;
	m_RocketReach = Src.m_RocketReach;
	for(int i = 0; i < m_NumRocketThreats; i++)
	{
		m_aRocketThreats[i] = Src.m_aRocketThreats[i];
		m_aRocketCommitted[i] = Src.m_aRocketCommitted[i];
	}
	m_NumAvoidRocketThreats = Src.m_NumAvoidRocketThreats;
	m_AvoidRocketReach = Src.m_AvoidRocketReach;
	for(int i = 0; i < m_NumAvoidRocketThreats; i++)
	{
		m_aAvoidRocketThreats[i] = Src.m_aAvoidRocketThreats[i];
		m_aAvoidRocketReach[i] = Src.m_aAvoidRocketReach[i];
	}

	for(bool &HasCheckpoint : m_aHasCheckpoint)
		HasCheckpoint = false;
	m_TicksSimulated = 0;
	m_pChar = nullptr;
}

void CNullSim::Prune(float Radius, float WeaponRadius, float PlayerRadius, int PreservePlayer)
{
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr)
		return;

	const vec2 Pos = pSelf->m_Pos;
	for(int Type = 0; Type < CGameWorld::NUM_ENTTYPES; Type++)
	{
		// Nearby pickups use the normal distance limit. Hearts freeze,
		// armour strips weapons and ninja can change the active weapon.
		// A shot already in the air is the one thing distance does not make safe.
		// The general radius is really a statement about time - nothing that far
		// away arrives inside the lookahead - and a grenade travels several times
		// faster than a tee, so it needs its own reach.
		const bool IsWeapon = Type == CGameWorld::ENTTYPE_PROJECTILE || Type == CGameWorld::ENTTYPE_LASER;
		const bool IsPlayer = Type == CGameWorld::ENTTYPE_CHARACTER;

		// And a tee needs one for the same reason, only more so. Distance is time
		// for something that stays put; a player walks, gets dragged and gets flung,
		// and then reaches another three hundred and eighty units past wherever it
		// ended up. Judged by the general radius the one person on the map who can
		// take hold of us is invisible until the tick they do.
		float Keep = Radius;
		if(IsWeapon)
			Keep = std::max(Radius, WeaponRadius);
		else if(IsPlayer)
			Keep = std::max(Radius, PlayerRadius);

		CEntity *pNext = nullptr;
		for(CEntity *pEntity = m_Base.FindFirst(Type); pEntity != nullptr; pEntity = pNext)
		{
			pNext = pEntity->TypeNext();
			if(pEntity == (CEntity *)pSelf)
				continue;
			// A frozen rescue target is the purpose of the rollout, not an idle
			// bystander. Keep it even beyond the generic stationary-player band.
			if(IsPlayer && ((CCharacter *)pEntity)->GetCid() == PreservePlayer)
				continue;

			vec2 EntityPos = pEntity->GetPos();
			if(Type == CGameWorld::ENTTYPE_PROJECTILE)
			{
				auto *pProjectile = static_cast<CProjectile *>(pEntity);
				// Ordinary bullets have no force in prediction. Map-generated freeze
				// or explosive bullets do, so their type alone cannot justify dropping them.
				if(pProjectile->GetWeapon() == WEAPON_GUN)
				{
					const CProjectileData Data = pProjectile->GetData();
					if(!Data.m_Freeze && !Data.m_Explosive)
					{
						pEntity->Destroy();
						continue;
					}
				}
				// CEntity::GetPos() is the launch origin for a projectile, not its
				// current position. Use the same tick age and tune-zone trajectory as
				// CProjectile::Tick, before any rollouts copy the pruned snapshot.
				const float Age = std::max(0, m_Base.GameTick() - pProjectile->GetStartTick()) / (float)m_Base.GameTickSpeed();
				EntityPos = pProjectile->GetPos(Age);
			}

			// Whatever any radius says, not the one holding us.
			//
			// A reach is an argument about what could happen next. This is not that:
			// their rope is in us at this instant, and a rollout of the next second
			// that leaves them out is a rollout of a different game - one in which
			// the drag that is happening simply stops. That is exactly the shape of
			// "somebody grabbed me and it did nothing".
			if(IsPlayer && ((CCharacter *)pEntity)->Core()->HookedPlayer() == m_ClientId)
				continue;

			const float DistSquared = distance_squared(EntityPos, Pos);

			// The crowd cull. Simulating every tee on a packed server is the whole of the
			// frame cost there - each one is cloned and ticked by every one of the hundreds of
			// rollouts a tick - and most of those tees provably cannot touch us inside the
			// lookahead. Beyond a small near band - within which anyone can round a corner,
			// collide, or be a hook target, so nobody is dropped - two cases are removed:
			//
			//   - an idle or frozen tee resting on the ground without a live hook;
			//     no input does NOT mean no motion: momentum, gravity and a rope
			//     can still bring that tee into us, including while it is frozen;
			//   - a tee with a WALL between us: no straight line to hook or hammer us, and past
			//     the near band the existing heuristic treats them as out of reach.
			//     Grenade carriers (a shell can be lobbed over the wall) and flying
			//     hooks (the tip may already have passed it) are exceptions. The
			//     line-of-sight ray is only cast for active, unfrozen players.
			//
			// Anyone active and unfrozen with a clear line is still kept out to the full player
			// radius; anyone whose rope is in us was kept above.
			if(IsPlayer && DistSquared > 320.0f * 320.0f)
			{
				CCharacter *pOther = (CCharacter *)pEntity;
				const int Cid = pOther->GetCid();
				const bool Idle = Cid >= 0 && Cid < MAX_CLIENTS && m_aAfk[Cid];
				const bool Frozen = pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen;
				bool Cull = false;
				if(Idle || Frozen)
					Cull = length_squared(pOther->Core()->m_Vel) <= 0.000001f &&
						pOther->Core()->m_HookState <= HOOK_IDLE && pOther->IsGrounded();
				else if(pOther->GetActiveWeapon() != WEAPON_GRENADE && pOther->Core()->m_HookState != HOOK_FLYING)
					Cull = m_pCollision->IntersectLine(Pos, pEntity->GetPos(), nullptr, nullptr) != 0;
				if(Cull)
				{
					pEntity->Destroy();
					continue;
				}
			}

			if(DistSquared > Keep * Keep)
				pEntity->Destroy();
		}
	}

	// No Rewind() here on purpose: this only edits the snapshot, and every
	// caller rewinds before it simulates anyway. Copying the world twice for
	// nothing is the single most expensive mistake available here.
}

void CNullSim::Rewind()
{
	m_Copies++;
	CopyDetached(&m_Work, &m_Base);
	m_TicksSimulated = 0;
	Bind();
}

void CNullSim::Rebase()
{
	m_Copies++;
	CopyDetached(&m_Base, &m_Work);
	for(bool &HasCheckpoint : m_aHasCheckpoint)
		HasCheckpoint = false;
	m_TicksSimulated = 0;
}

void CNullSim::Checkpoint(int Slot, bool RestartClock)
{
	dbg_assert(Slot >= 0 && Slot < NUM_CHECKPOINTS, "invalid checkpoint slot");
	m_Copies++;
	CopyDetached(&m_aCheckpoints[Slot], &m_Work);
	m_aCheckpointTicks[Slot] = RestartClock ? 0 : m_TicksSimulated;
	m_aHasCheckpoint[Slot] = true;
}

void CNullSim::Restore(int Slot)
{
	dbg_assert(Slot >= 0 && Slot < NUM_CHECKPOINTS, "invalid checkpoint slot");
	if(!m_aHasCheckpoint[Slot])
	{
		Rewind();
		return;
	}
	m_Copies++;
	CopyDetached(&m_Work, &m_aCheckpoints[Slot]);
	m_TicksSimulated = m_aCheckpointTicks[Slot];
	Bind();
}

void CNullSim::RestoreFrom(CNullSim &Source, int Slot)
{
	dbg_assert(Slot >= 0 && Slot < NUM_CHECKPOINTS && Source.m_aHasCheckpoint[Slot], "missing shared branch checkpoint");
	m_Copies++;
	CopyDetached(&m_Work, &Source.m_aCheckpoints[Slot]);
	m_TicksSimulated = Source.m_aCheckpointTicks[Slot];
	Bind();
}

void CNullSim::Clear()
{
	m_Work.Clear();
	for(CGameWorld &Checkpoint : m_aCheckpoints)
		Checkpoint.Clear();
	m_Base.Clear();
	m_pChar = nullptr;
	for(bool &HasCheckpoint : m_aHasCheckpoint)
		HasCheckpoint = false;
	m_TicksSimulated = 0;
}

void CNullSim::ImportCheckpoint(CNullSim &Source, int Slot)
{
	dbg_assert(Slot >= 0 && Slot < NUM_CHECKPOINTS && Source.m_aHasCheckpoint[Slot], "missing shared branch checkpoint");
	m_Copies++;
	CopyDetached(&m_aCheckpoints[Slot], &Source.m_aCheckpoints[Slot]);
	m_aCheckpointTicks[Slot] = Source.m_aCheckpointTicks[Slot];
	m_aHasCheckpoint[Slot] = true;
}

void CNullSim::CopyCheckpointOut(int Slot, CGameWorld *pDst, int *pTicks)
{
	dbg_assert(Slot >= 0 && Slot < NUM_CHECKPOINTS && m_aHasCheckpoint[Slot], "missing checkpoint for export");
	m_Copies++;
	CopyDetached(pDst, &m_aCheckpoints[Slot]);
	if(pTicks)
		*pTicks = m_aCheckpointTicks[Slot];
}

void CNullSim::LoadWorkingWorld(CGameWorld *pSrc, int Ticks)
{
	m_Copies++;
	CopyDetached(&m_Work, pSrc);
	m_TicksSimulated = Ticks;
	Bind();
}

void CNullSim::Bind()
{
	if(m_pBranchMap && m_Work.Collision() != m_pBranchMap.get())
		m_Work.RebindCollision(m_pBranchMap.get());
	m_pChar = m_Work.GetCharacterById(m_ClientId);
}

bool CNullSim::HasOthers()
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i != m_ClientId && m_Work.GetCharacterById(i) != nullptr)
			return true;
	}
	return false;
}

bool CNullSim::HasOthersPruned()
{
	// Deliberately the pristine copy, not the working one. Prune() edits only
	// m_Base, and the working world is not refreshed from it until the next
	// Rewind, so asking m_Work here reports players the simulation is about to
	// throw away - and then the attacker rollouts have nobody to drive.
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i != m_ClientId && m_Base.GetCharacterById(i) != nullptr)
			return true;
	}
	return false;
}

int CNullSim::NumOthersPruned()
{
	// The pristine copy, for the same reason every other question about who is
	// around asks it: the working world is not refreshed until the next rewind, so
	// it would report players the simulation has already thrown away.
	int Count = 0;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i != m_ClientId && m_Base.GetCharacterById(i) != nullptr)
			Count++;
	}
	return Count;
}

void CNullSim::SetHammerThreats(int Mode)
{
	m_NumHammerThreats = 0;
	m_HammerReach = 0.0f;
	if(Mode == HAMMER_NONE)
		return;

	// The pristine copy, like every other question about who is around: the working
	// world is a rollout in progress and would answer about a future.
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr)
		return;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Base.GetCharacterById(i);
		if(pOther == nullptr)
			continue;

		// A frozen tee has no input at all, so it is nobody's threat whatever it is
		// carrying. Read rather than assumed.
		if(pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen)
			continue;

		// A tee that cannot swing is not a threat, and this is read rather than
		// assumed: the server says whether hammer hit is off here.
		//
		// The grenade used to be counted here too and that was the wrong home for
		// it, for a reason worth writing down because it looked right. A blast and a
		// swing are both instant and both answered by not being there, so they seem
		// to be one feature - but the two halves of this setting say otherwise. Mode
		// 0 is "only somebody whose rope is in me", which is exactly right for a
		// hammer, because the rope is how a swing gets lined up. Nobody needs a rope
		// to throw a grenade at you. So anyone playing on mode 0 - which is the
		// default - got nothing at all against being walked up to and blown up, and
		// the answer for the two is not the same manoeuvre anyway.
		if(pOther->Core()->m_HammerHitDisabled)
			continue;

		// Somebody whose rope is in us is the case this exists for, whatever they
		// are carrying - the rope is how the swing gets lined up. Anybody else has
		// to actually have the hammer in hand, which is the one weapon fact a
		// snapshot carries.
		const bool Holding = pOther->Core()->HookedPlayer() == m_ClientId;
		// An idle tee swings at nobody - unless its rope is already in us, which is a live
		// hold whatever its idle timer says, so that one stays counted.
		if(m_aAfk[i] && !Holding)
			continue;
		if(!Holding)
		{
			if(Mode != HAMMER_ANYONE || pOther->GetActiveWeapon() != WEAPON_HAMMER)
				continue;
		}

		// CCharacter::FireWeapon swings from a point three quarters of a radius
		// ahead and looks within half a radius of it, and FindEntities counts the
		// target's own radius on top - 1.25 of theirs plus ours, about sixty-three,
		// and not a number anybody picked.
		const float Reach = pOther->GetProximityRadius() * 1.25f + pSelf->GetProximityRadius();
		m_aThreatReach[m_NumHammerThreats] = Reach;
		m_aHammerThreats[m_NumHammerThreats++] = i;
		m_HammerReach = std::max(m_HammerReach, Reach);
	}
}

void CNullSim::SetAvoidRocketThreats(int Mode)
{
	m_NumAvoidRocketThreats = 0;
	m_AvoidRocketReach = 0.0f;
	if(Mode == AVOIDROCKET_NONE)
		return;

	// The pristine copy, like every other question about who is around.
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr)
		return;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Base.GetCharacterById(i);
		if(pOther == nullptr)
			continue;

		// A frozen tee has no input at all, so it throws at nobody whatever it is
		// carrying. Read rather than assumed.
		if(pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen)
			continue;

		// Whose rope is in us. A grenade needs no rope to be aimed - unlike a hammer
		// swing - so the rope is not what makes somebody a threat here; it is only
		// what mode 0 narrows the field to.
		const bool Holding = pOther->Core()->HookedPlayer() == m_ClientId;

		// An idle tee throws at nobody - unless its rope is already in us, which is a
		// live hold whatever its idle timer says, so that one stays counted.
		if(m_aAfk[i] && !Holding)
			continue;

		// A rocket in hand is required of every threat, because a rocket is the whole
		// point of this list. The one weapon fact a snapshot carries.
		if(pOther->GetActiveWeapon() != WEAPON_GRENADE)
			continue;

		// Mode 0 narrows "anyone with a rocket" down to "whoever has a rocket and
		// their hook in us"; mode 1 counts every rocket holder near enough.
		if(Mode != AVOIDROCKET_ANYONE && !Holding)
			continue;

		// The same contact circle a hammer swing is answered at: 1.25 of their radius
		// plus ours. The mechanic is identical to the hammer dodge, only the weapon in
		// hand differs - so the region avoided is the same shape and the same size.
		const float Reach = pOther->GetProximityRadius() * 1.25f + pSelf->GetProximityRadius();
		m_aAvoidRocketReach[m_NumAvoidRocketThreats] = Reach;
		m_aAvoidRocketThreats[m_NumAvoidRocketThreats++] = i;
		m_AvoidRocketReach = std::max(m_AvoidRocketReach, Reach);
	}
}

void CNullSim::SetRocketThreats(float Range, float Near, int Lookahead)
{
	m_NumRocketThreats = 0;
	m_RocketReach = 0.0f;
	if(Range <= 0.0f)
		return;

	// The pristine copy, like every other question about who is around.
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr)
		return;

	const vec2 Pos = pSelf->m_Pos;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Base.GetCharacterById(i);
		if(pOther == nullptr)
			continue;

		// A frozen tee has no input, so it throws nothing.
		if(pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen)
			continue;

		// An idle tee is not walking a grenade at anybody; a shell it has already thrown is
		// a live entity god mode watches on its own, so leaving the thrower out is free.
		if(m_aAfk[i])
			continue;

		// The grenade in hand, and near enough for the shell to arrive before
		// anything can be done about it. No rope is required and that is the point:
		// needing one is what a hammer needs, and reading a grenade through the same
		// rule left the whole of this case uncovered.
		if(pOther->GetActiveWeapon() != WEAPON_GRENADE)
			continue;
		if(distance(pOther->m_Pos, Pos) > Range)
			continue;

		// Watched, but not yet counted. Being on the map with a grenade is not a
		// threat; being ON YOU with one is, and so is being on the way.
		//
		// This is the distinction the report asked for in as many words - "it cannot
		// tell who is heading at me" - and it is the difference between a range wide
		// enough to see somebody dive from across a room and a range that makes every
		// grenade carrier in that room expensive to stand near. The range decides who
		// is looked at; this decides who counts.
		const float Gap = distance(pOther->m_Pos, Pos);
		bool Committed = Gap <= Near;

		if(!Committed && Lookahead > 0)
		{
			// Walked forward rather than extrapolated in a line, and the split in how
			// is the honest part: what a player CONTROLS is assumed to continue and
			// what they do not is simulated. Horizontal speed is a choice, so it is
			// carried; gravity is not, so it is applied; and it stops at the first
			// wall, because a wall is the one thing that makes an approach not an
			// approach.
			//
			// The rollout cannot answer this. Other tees coast there - nobody knows
			// their keys - so somebody sprinting at you slows to a stop inside a few
			// ticks of simulation while in the game they keep coming, and the margin
			// never counts down.
			const CTuningParams *pTuning = pSelf->GetTuning(pSelf->GetOverriddenTuneZone());
			vec2 Walk = pOther->m_Pos;
			vec2 Vel = pOther->Core()->m_Vel;
			for(int Tick = 1; Tick <= Lookahead; Tick++)
			{
				Vel.y += pTuning->m_Gravity;
				const vec2 Next = Walk + Vel;
				if(m_pCollision->IntersectLine(Walk, Next, nullptr, nullptr) != 0)
					break;
				Walk = Next;
				if(distance(Walk, Pos) <= Near)
				{
					Committed = true;
					break;
				}
			}
		}

		m_aRocketCommitted[m_NumRocketThreats] = Committed;
		m_aRocketThreats[m_NumRocketThreats++] = i;
		m_RocketReach = std::max(m_RocketReach, Near);
	}
}

int CNullSim::TicksToRocketContact(int Max)
{
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr || m_RocketReach <= 0.0f || Max <= 0)
		return -1;

	const CTuningParams *pTuning = pSelf->GetTuning(pSelf->GetOverriddenTuneZone());
	const float Gravity = pTuning->m_Gravity;
	const vec2 Ours = pSelf->m_Pos;

	// Whether somebody is really coming, walked forward rather than guessed at.
	//
	// Three things were wrong with reading it off the velocity in a straight line.
	// A tee jumping at you travels an arc, so the line says it is going over your
	// head right up until it lands on you. A tee sprinting past you closes for
	// several ticks and then leaves, and a straight line calls that an approach. And
	// a tee running at you from behind a wall is not approaching at all, whatever
	// its velocity says.
	//
	// So the motion is integrated, and the split in how is the honest part: what a
	// player CONTROLS is assumed to continue, and what they do not is simulated.
	// Horizontal speed is a choice - somebody walking at you keeps walking - so it
	// is carried unchanged. Vertical speed is not: gravity applies whatever anybody
	// wants. This is also why the rollout cannot answer the question at all. There,
	// nobody presses anything, so friction stops an attacker inside a few ticks and
	// the margin never counts down; here the only assumption is that a person doing
	// something goes on doing it, which is the weakest one available that is not
	// simply false.
	//
	// And it stops at walls, because a wall is the one thing that makes an approach
	// not an approach.
	int Best = -1;
	for(int i = 0; i < m_NumRocketThreats; i++)
	{
		CCharacter *pOther = m_Base.GetCharacterById(m_aRocketThreats[i]);
		if(pOther == nullptr)
			continue;

		if(distance(pOther->m_Pos, Ours) <= m_RocketReach)
			return 0;

		vec2 At = pOther->m_Pos;
		vec2 Vel = pOther->Core()->m_Vel;
		for(int Tick = 1; Tick <= Max; Tick++)
		{
			Vel.y += Gravity;
			const vec2 Next = At + Vel;

			vec2 Hit;
			if(m_pCollision->IntersectLine(At, Next, &Hit, nullptr) != 0)
			{
				// Stopped by geometry. Whatever they meant to do, from here it
				// takes a decision this cannot see, and guessing at one is the
				// thing being avoided.
				At = Hit;
				break;
			}
			At = Next;

			if(distance(At, Ours) <= m_RocketReach)
			{
				if(Best < 0 || Tick < Best)
					Best = Tick;
				break;
			}
		}
	}
	return Best;
}

int CNullSim::NearestCommittedRocketThreat(vec2 *pAt)
{
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr)
		return -1;

	int Closest = -1;
	float Best = 0.0f;
	for(int i = 0; i < m_NumRocketThreats; i++)
	{
		if(!m_aRocketCommitted[i])
			continue;
		CCharacter *pOther = m_Base.GetCharacterById(m_aRocketThreats[i]);
		if(pOther == nullptr)
			continue;
		const float Distance = distance(pOther->m_Pos, pSelf->m_Pos);
		if(Closest < 0 || Distance < Best)
		{
			Closest = m_aRocketThreats[i];
			Best = Distance;
			*pAt = pOther->m_Pos;
		}
	}
	return Closest;
}

bool CNullSim::RocketExposed(float Throw, float SpreadDegrees)
{
	if(m_NumRocketThreats == 0 || m_pChar == nullptr || Throw <= 0.0f)
		return false;

	// Which side the freeze is on, which turns out to be the whole question.
	//
	// The previous model was "freeze within three tiles, and somebody armed nearby".
	// It named both halves of the danger and still got it wrong, because it left out
	// the only thing that decides whether the pair is lethal: WHERE the freeze is
	// relative to the person. A blast pushes you away from where it lands, so what
	// kills is freeze BEHIND you - on the far side of you from them. Freeze between
	// you and them is not a threat, it is cover.
	//
	// Undirected, the test fires on almost any DDRace map: freeze is everywhere
	// within three tiles, so anybody carrying a grenade anywhere near made the whole
	// area expensive and the tee spent the game being nudged out of ground it was
	// perfectly safe on. That is the interference, and it was not a weight.
	//
	// It also answers the case from below. Somebody dropping in from above pushes
	// you DOWN; staying under them keeps the line pointing into the floor of freeze
	// and no amount of shuffling sideways along it helps. Directed, the tee can see
	// that the way out is off the line rather than along it.
	const vec2 Pos = m_pChar->m_Pos;
	const float Half = std::max(0.0f, SpreadDegrees) * 0.5f * pi / 180.0f;

	for(int i = 0; i < m_NumRocketThreats; i++)
	{
		if(!m_aRocketCommitted[i])
			continue;

		CCharacter *pOther = m_Work.GetCharacterById(m_aRocketThreats[i]);
		if(pOther == nullptr)
			continue;

		const vec2 Away = Pos - pOther->m_Pos;
		const float Span = length(Away);
		if(Span < 0.001f)
			return true;
		const float Facing = std::atan2(Away.y, Away.x);

		// A fan rather than a single line, because they choose where the shell
		// lands. A grenade put down a little to one side pushes at an angle to the
		// line between the two tees, and an attacker who has done this before does
		// exactly that. Five rays across the spread is enough at this range - the
		// gaps between them are narrower than a tile long before the far end.
		constexpr int RAYS = 5;
		for(int r = 0; r < RAYS; r++)
		{
			const float Offset = RAYS > 1 ? (-Half + 2.0f * Half * r / (RAYS - 1)) : 0.0f;
			const vec2 Dir(std::cos(Facing + Offset), std::sin(Facing + Offset));

			// Walked in short steps rather than sampled at the end, so a tile clipped
			// halfway along is not missed - and stopped at the first wall, because a
			// wall is what a shove puts you against rather than through.
			//
			// The step is a good deal shorter than a tile (so nothing is skipped), which
			// means consecutive steps land in the SAME tile again and again. Everything
			// tested - the wall, the freeze, the death - is a property of the tile, so a
			// step that lands in the tile the last one already tested has nothing new to
			// say. Skipping it is not an approximation: each distinct tile the ray crosses
			// is still tested, in order, exactly once, and the answer is identical. It just
			// stops asking the collision the same question two or three times in a row,
			// which is most of the work in the one scan that runs every tick a blast is near.
			constexpr float STEP = 12.0f;
			int LastIndex = -1;
			for(float Along = STEP; Along <= Throw; Along += STEP)
			{
				const vec2 At = Pos + Dir * Along;
				const int Index = m_pCollision->GetPureMapIndex(At);
				if(Index == LastIndex)
					continue; // still inside the tile the last step already tested
				LastIndex = Index;

				if(m_pCollision->CheckPoint(At))
					break;

				const int Tile = m_pCollision->GetTileIndex(Index);
				const int Front = m_pCollision->GetFrontTileIndex(Index);
				if(Tile == TILE_FREEZE || Front == TILE_FREEZE ||
					Tile == TILE_DFREEZE || Front == TILE_DFREEZE ||
					Tile == TILE_DEATH || Front == TILE_DEATH)
					return true;
			}
		}
	}
	return false;
}

bool CNullSim::InHammerReach()
{
	if(m_NumHammerThreats == 0 || m_pChar == nullptr)
		return false;

	const vec2 Pos = m_pChar->m_Pos;
	for(int i = 0; i < m_NumHammerThreats; i++)
	{
		// Where they are comes from the rollout, because they move in it. Whether
		// they count came from the snapshot, because that does not change inside a
		// lookahead.
		CCharacter *pOther = m_Work.GetCharacterById(m_aHammerThreats[i]);
		if(pOther != nullptr && distance(pOther->m_Pos, Pos) < m_aThreatReach[i])
			return true;
	}
	return false;
}

bool CNullSim::InAvoidRocketReach()
{
	if(m_NumAvoidRocketThreats == 0 || m_pChar == nullptr)
		return false;

	const vec2 Pos = m_pChar->m_Pos;
	for(int i = 0; i < m_NumAvoidRocketThreats; i++)
	{
		// Where they are comes from the rollout; whether they count came from the
		// snapshot. Exactly as InHammerReach reads its list.
		CCharacter *pOther = m_Work.GetCharacterById(m_aAvoidRocketThreats[i]);
		if(pOther != nullptr && distance(pOther->m_Pos, Pos) < m_aAvoidRocketReach[i])
			return true;
	}
	return false;
}

bool CNullSim::IsHookedByOther()
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Work.GetCharacterById(i);
		if(pOther != nullptr && pOther->Core()->HookedPlayer() == m_ClientId)
			return true;
	}
	return false;
}

bool CNullSim::HookerPos(vec2 *pOut, int *pId)
{
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Work.GetCharacterById(i);
		if(pOther != nullptr && pOther->Core()->HookedPlayer() == m_ClientId)
		{
			if(pOut != nullptr)
				*pOut = pOther->m_Pos;
			if(pId != nullptr)
				*pId = i;
			return true;
		}
	}
	return false;
}

bool CNullSim::IsHookedIntoOther() const
{
	return m_pChar != nullptr && m_pChar->Core()->HookedPlayer() >= 0;
}

bool CNullSim::NearestOther(float Radius, vec2 *pPos)
{
	if(m_pChar == nullptr)
		return false;

	const vec2 MyPos = m_pChar->m_Pos;
	float Best = Radius;
	bool Found = false;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Work.GetCharacterById(i);
		if(pOther == nullptr)
			continue;

		const float Distance = distance(pOther->m_Pos, MyPos);
		if(Distance > Best)
			continue;
		Best = Distance;
		*pPos = pOther->m_Pos;
		Found = true;
	}
	return Found;
}

void CNullSim::UseSandboxTuning(CTuningParams *pTunings)
{
	if(!pTunings)
		return;
	m_Base.SetTuningList(pTunings);
	Rewind();
}

void CNullSim::EnableSandboxWeapons(bool GiveAll)
{
	if(m_ClientId < 0)
		return;
	// Force weapon prediction ON: the live world may have it off (antiping gunfire disabled),
	// and then CCharacter::FireWeapon returns immediately - the shot is never created and the
	// grenade "does not fire". The sandbox always predicts weapons.
	m_Base.m_WorldConfig.m_PredictWeapons = true;

	// Applied to the base (never-ticked) world, so a rewind - which restores from the base -
	// brings the change back with it rather than losing it on the first scrub.
	CCharacter *pChar = m_Base.GetCharacterById(m_ClientId);
	if(pChar != nullptr)
	{
		if(GiveAll)
		{
			pChar->GiveAllWeapons();
		}
		else
		{
			// Undo the arsenal: put back exactly the weapons the tee really owned. Anything it
			// picked up from the MAP during the run is re-added by the re-sim (Rewind + the recorded
			// steps replay the pickups), so those stay while the freebies vanish.
			for(int Weapon = 0; Weapon < NUM_WEAPONS; Weapon++)
				pChar->SetWeaponGot(Weapon, m_aOrigWeaponGot[Weapon]);
			// If the tee was holding one of the weapons just removed, fall back to a weapon it still
			// owns so the active slot is never an empty one.
			if(!pChar->GetWeaponGot(pChar->GetActiveWeapon()))
				pChar->SetWeapon(pChar->GetWeaponGot(WEAPON_GUN) ? WEAPON_GUN : WEAPON_HAMMER);
		}
		for(int Weapon = 0; Weapon < NUM_WEAPONS; Weapon++)
			if(pChar->GetWeaponGot(Weapon))
				pChar->SetWeaponAmmo(Weapon, -1); // endless ammo on what it owns

		// Start the run from REST: a recorded run that begins with leftover velocity can only be
		// replayed from that exact velocity, which the on-server auto-align (which settles the
		// tee to a near-stop on the mark) cannot reproduce - so the run would diverge and die.
		// Beginning at rest is a state the align CAN match, so the replay stays faithful.
		pChar->SetVelocity(vec2(0.0f, 0.0f));
		pChar->ResetSandboxInput();
	}
	Rewind(); // re-derive the working world from the updated base
}

void CNullSim::IsolateSandbox()
{
	for(int Type : {CGameWorld::ENTTYPE_CHARACTER, CGameWorld::ENTTYPE_PROJECTILE, CGameWorld::ENTTYPE_LASER, CGameWorld::ENTTYPE_PLASMA, CGameWorld::ENTTYPE_PICKUP, CGameWorld::ENTTYPE_FLAG})
	{
		for(CEntity *pEntity = m_Base.FindFirst(Type), *pNext; pEntity; pEntity = pNext)
		{
			pNext = pEntity->TypeNext();
			if(Type != CGameWorld::ENTTYPE_CHARACTER || pEntity != m_Base.GetCharacterById(m_ClientId)) pEntity->Destroy();
		}
	}
	if(auto *pSelf = m_Base.GetCharacterById(m_ClientId)) pSelf->ResetHook();
	Rewind();
}

void CNullSim::SetSandboxStart(vec2 Position)
{
	CCharacter *pChar = m_Base.GetCharacterById(m_ClientId);
	if(!pChar)
		return;
	CCharacterCore Core = pChar->GetCore();
	Core.m_Pos = Position;
	pChar->SetCore(Core);
	pChar->m_Pos = pChar->m_PrevPos = pChar->m_PrevPrevPos = Position;
	Rewind();
}

bool CNullSim::PrepareProbeAt(vec2 Position, vec2 Velocity, bool GroundedSnap, int CheckpointSlot)
{
	Rewind();
	if(!Alive() || !m_pCollision)
		return false;
	CCharacter *pChar = Char();
	CCharacterCore Core = pChar->GetCore();
	const int OrigJumped = Core.m_Jumped;
	vec2 ProbePos = Position;
	if(GroundedSnap)
	{
		const int TileY = round_to_int(Position.y + 18.0f) / 32;
		if(TileY >= 1 && TileY < m_pCollision->GetHeight() &&
			m_pCollision->CheckPoint(vec2(Position.x, TileY * 32.0f + 16.0f)))
		{
			ProbePos.y = TileY * 32.0f - 15.0f;
		}
	}
	Core.SetHookedPlayer(-1);
	Core.m_Pos = ProbePos;
	Core.m_Vel = Velocity;
	Core.m_HookState = HOOK_IDLE;
	Core.m_HookPos = ProbePos;
	Core.m_HookDir = vec2(0.0f, 0.0f);
	Core.m_HookTick = 0;
	// Physically honest jump budget: grounded probes refill both jumps; mid-air probes
	// preserve whether the live tee already exhausted its air-jump (bit 2).
	Core.m_Jumped = GroundedSnap ? 0 : (OrigJumped & 2);
	Core.m_JumpedTotal = GroundedSnap ? 0 : ((OrigJumped & 2) ? Core.m_Jumps : 1);
	Core.m_FreezeStart = 0;
	Core.m_FreezeEnd = 0;
	Core.m_IsInFreeze = false;
	Core.m_DeepFrozen = false;
	Core.m_LiveFrozen = false;
	pChar->SetCore(Core);
	pChar->m_Pos = pChar->m_PrevPos = pChar->m_PrevPrevPos = ProbePos;
	pChar->m_FreezeTime = 0;
	Checkpoint(CheckpointSlot);
	return true;
}

void CNullSim::Shots(std::vector<CShot> *pvOut, float SubTick, bool WithPath)
{
	pvOut->clear();
	for(CEntity *pEntity = m_Work.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEntity != nullptr; pEntity = pEntity->TypeNext())
	{
		CProjectile *pProj = (CProjectile *)pEntity;

		// Worked out from the launch, not read off m_Pos.
		//
		// A projectile in this engine does not carry its current position. m_Pos is
		// where it was fired from and is only rewritten when it bounces; every tick
		// in between, CProjectile::Tick recomputes where it is from the start tick
		// and throws the answer away. So GetPos() returns the muzzle for the whole
		// flight - which, sampled once a tick, is the same point over and over, and
		// draws as nothing at all with a marker at the end.
		// SubTick pulls the sample back into the gap before this tick, so a slow-motion drawing
		// interpolates the flight instead of jumping a whole tick at a time.
		float Time = (m_Work.GameTick() - pProj->GetStartTick() - (1.0f - SubTick)) / (float)m_Work.GameTickSpeed();
		if(Time < 0.0f)
			Time = 0.0f;

		CShot Shot;
		Shot.m_Id = pEntity->GetId();
		Shot.m_Pos = pProj->GetPos(Time);
		// Direction of travel, from where it is a hair later - GetPos is analytic, so this is
		// exact, and it points the sprite and its trail the way the shot is actually flying.
		Shot.m_Vel = pProj->GetPos(Time + 0.001f) - Shot.m_Pos;
		Shot.m_Ours = pProj->GetOwner() == m_ClientId;
		Shot.m_Weapon = pProj->GetWeapon();

		if(WithPath)
		{
			// The REMAINING flight, sampled off the shell's own parabola (GetPos) from now
			// forward, stopped at the first wall. This is the exact path it will fly - not a
			// fresh arc re-launched from here, which ignored its speed and gravity and drew a
			// straight line the grenade never takes.
			const float Step = 0.5f / (float)m_Work.GameTickSpeed(); // half-tick samples
			Shot.m_vPath.push_back(Shot.m_Pos);
			vec2 Prev = Shot.m_Pos;
			for(int k = 1; k <= 90; k++)
			{
				const vec2 P = pProj->GetPos(Time + k * Step);
				vec2 Hit;
				if(m_pCollision != nullptr && m_pCollision->IntersectLine(Prev, P, &Hit, nullptr) != 0)
				{
					Shot.m_vPath.push_back(Hit);
					break;
				}
				Shot.m_vPath.push_back(P);
				Prev = P;
			}
		}
		pvOut->push_back(Shot);
	}
}

void CNullSim::Lasers(std::vector<CLaserData> *pvOut)
{
	pvOut->clear();
	for(CEntity *pEntity = m_Work.FindFirst(CGameWorld::ENTTYPE_LASER); pEntity != nullptr; pEntity = pEntity->TypeNext())
	{
		CLaser *pLaser = dynamic_cast<CLaser *>(pEntity);
		if(pLaser != nullptr)
			pvOut->push_back(pLaser->GetData());
	}
}

void CNullSim::Pickups(std::vector<CNetObj_Pickup> *pvOut)
{
	pvOut->clear();
	for(CEntity *pEntity = m_Work.FindFirst(CGameWorld::ENTTYPE_PICKUP); pEntity != nullptr; pEntity = pEntity->TypeNext())
	{
		CPickup *pPickup = (CPickup *)pEntity;
		CNetObj_Pickup Data;
		mem_zero(&Data, sizeof(Data));
		pPickup->FillInfo(&Data);
		pvOut->push_back(Data);
	}
}

bool CNullSim::HasOwnProjectile()
{
	// The pristine copy, like every other question about what is around: the
	// working world is a rollout in progress and would answer about a future.
	for(CEntity *pEntity = m_Base.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEntity != nullptr; pEntity = pEntity->TypeNext())
	{
		if(((CProjectile *)pEntity)->GetOwner() == m_ClientId)
			return true;
	}
	return false;
}

bool CNullSim::HasProjectile(CProjectile *pShot)
{
	// Compare against the original prediction, never a later rollout.
	for(auto *pEntity = m_Base.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEntity; pEntity = pEntity->TypeNext())
	{
		auto *pKnown = static_cast<CProjectile *>(pEntity);
		if(pKnown->GetOwner() == pShot->GetOwner() && pKnown->GetId() == pShot->GetId() &&
			pKnown->GetDirection() == pShot->GetDirection() && pKnown->Match(pShot))
			return true;
	}
	return false;
}

// Only classify threats here. Own shots must still participate in every
// world tick. Preserve map shots and unknown owners on legacy servers.
bool CNullSim::HasExternalWeapon(CGameWorld &World, int Local)
{
	for(auto *p = World.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); p; p = p->TypeNext())
		if(static_cast<CProjectile *>(p)->GetOwner() != Local)
			return true;
	for(auto *p = World.FindFirst(CGameWorld::ENTTYPE_LASER); p; p = p->TypeNext())
	{
		const auto *pLaser = static_cast<CLaser *>(p);
		if(pLaser->GetOwner() != Local && pLaser->GetEnergy() > 0.f)
			return true;
	}
	return false;
}

bool CNullSim::HasWeaponEntities()
{
	// The pristine copy, for the same reason HasOthersPruned() uses it: the
	// working world is not refreshed until the next rewind, so asking it reports
	// the world as it was before the prune rather than the one about to be
	// simulated.
	return m_Base.FindFirst(CGameWorld::ENTTYPE_PROJECTILE) != nullptr ||
	       m_Base.FindFirst(CGameWorld::ENTTYPE_LASER) != nullptr;
}

void CNullSim::DriveAttackers()
{
	if(m_Adversarial == ADVERSARY_NONE || m_pChar == nullptr)
		return;

	// Hammer force is implemented in the prediction, but CCharacter::FireWeapon
	// returns immediately unless the world predicts weapons, and that flag
	// mirrors the player's own antiping settings, which are off by default. What
	// an attacker can do to us does not depend on our antiping setting, so it is
	// forced on for exactly the window in which they act - and restored right
	// after, so our own weapons are not simulated and no projectile can appear to
	// break the single-entity assumption the fast paths rest on.
	const bool PredictWeapons = m_Work.m_WorldConfig.m_PredictWeapons;
	m_Work.m_WorldConfig.m_PredictWeapons = true;

	const vec2 MyPos = m_pChar->m_Pos;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == m_ClientId)
			continue;
		CCharacter *pOther = m_Work.GetCharacterById(i);
		if(pOther == nullptr || pOther->Core()->m_HookHitDisabled)
			continue;

		// Only the ones who have already committed, unless told otherwise.
		//
		// A rope in us, or one in the air, is something that is happening. Driving
		// those is not an assumption about intent - it is the only way to simulate
		// what is already true, because a character whose hook key is not held lets
		// go on the first tick of every rollout, and a drag that politely stops is
		// not the drag we are in.
		//
		// Anybody else is the "he might attack" hypothesis, and applied to every
		// candidate it kills every candidate. That is not caution, it is a search
		// with no survivors left to choose between - so it drops to the tier that
		// is allowed to ignore the player entirely and answers with whatever is
		// cheapest, which is how a quiet moment on a rope ends in a cut hook and a
		// grenade.
		const int State = pOther->Core()->m_HookState;
		const bool Committed = pOther->Core()->HookedPlayer() == m_ClientId || State == HOOK_FLYING;
		if(m_Adversarial != ADVERSARY_ALL && !Committed)
			continue;

		const vec2 Delta = MyPos - pOther->m_Pos;
		if(length(Delta) < 0.001f)
			continue;

		// Close in, aim at us and hold the hook. Whether they would is
		// unknowable; whether they could is what is being tested.
		CNetObj_PlayerInput Input;
		mem_zero(&Input, sizeof(Input));
		Input.m_Hook = 1;
		Input.m_Direction = Delta.x > 0.0f ? 1 : (Delta.x < 0.0f ? -1 : 0);
		Input.m_TargetX = (int)Delta.x;
		Input.m_TargetY = (int)Delta.y;
		if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
			Input.m_TargetX = 1;

		// Within arm's length, hammer as well. At close range a hammer puts
		// someone into freeze faster than a hook drag can, and it is what
		// actually gets used for it. m_Fire is a counter and a change reads as a
		// press, so stepping it every tick means hammering as fast as the reload
		// allows.
		if(length(Delta) < HAMMER_THREAT_RANGE && !pOther->Core()->m_HammerHitDisabled)
		{
			// FireWeapon also refuses to fire a weapon with no ammo, and the
			// snapshot only fills in ammo for whichever weapon was actually
			// selected, so someone holding a grenade has an empty hammer.
			pOther->SetWeaponGot(WEAPON_HAMMER, true);
			pOther->SetWeaponAmmo(WEAPON_HAMMER, -1);
			pOther->SetActiveWeapon(WEAPON_HAMMER);
			Input.m_WantedWeapon = WEAPON_HAMMER + 1;
			Input.m_Fire = m_TicksSimulated + 1;
			if(m_AdversaryReleaseOnHammer)
				Input.m_Hook = 0;
		}
		else if(m_AdversaryReleaseOnHammer && m_TicksSimulated == 0 &&
			length(Delta) <= 260.0f &&
			pOther->GetActiveWeapon() == WEAPON_GRENADE &&
			pOther->GetWeaponAmmo(WEAPON_GRENADE) != 0 &&
			pOther->GetReloadTimer() == 0 &&
			!pOther->Core()->m_GrenadeHitDisabled &&
			m_pCollision->IntersectLine(pOther->m_Pos, MyPos, nullptr, nullptr) == 0)
		{
			// Against a low-ping opponent holding a ready grenade within short range,
			// assume they ALREADY fired directly at us during our blind window!
			Input.m_WantedWeapon = WEAPON_GRENADE + 1;
			Input.m_Fire = 1;
			Input.m_Hook = 0;
		}

		// The hammer swing happens inside OnDirectInput, which is why the flag
		// only has to cover this loop.
		pOther->OnDirectInput(&Input);
		pOther->OnPredictedInput(&Input);
	}

	m_Work.m_WorldConfig.m_PredictWeapons = PredictWeapons;
}

bool CNullSim::Step(const CNetObj_PlayerInput *pInput)
{
	if(m_pChar == nullptr)
		return false;

	DriveAttackers();

	// Mirrors the per-tick order of CGameClient::OnPredict().
	m_pChar->OnDirectInput(pInput);
	m_Work.m_GameTick = m_Work.GameTick() + 1;
	m_pChar->OnPredictedInput(pInput);
	m_Work.Tick();
	m_TicksSimulated++;
	m_Steps++;

	// Ticking the world can destroy entities, so never hold the pointer across
	// a tick.
	Bind();
	return m_pChar != nullptr;
}

bool CNullSim::IsSolo()
{
	// The pristine copy, for the same reason HasOthersPruned() and
	// HasWeaponEntities() use it, and it matters more here than in either.
	//
	// Prune() edits only m_Base; the working world is not refreshed from it until
	// the next Rewind, and every caller asks this straight after pruning. Asked of
	// m_Work it therefore answers about the world as it was *before* the prune -
	// so a single pickup or laser door anywhere on the map, however far away, made
	// this false. Which meant the cheap single-entity path was essentially never
	// taken, and the whole affordability argument for enumerating futures
	// exhaustively - two orders of magnitude between a world clone and one object
	// copy - was being paid for and never collected.
	CCharacter *pSelf = m_Base.GetCharacterById(m_ClientId);
	if(pSelf == nullptr)
		return false;

	for(int Type = 0; Type < CGameWorld::NUM_ENTTYPES; Type++)
	{
		for(CEntity *pEntity = m_Base.FindFirst(Type); pEntity != nullptr; pEntity = pEntity->TypeNext())
		{
			if(pEntity != (CEntity *)pSelf)
				return false;
		}
	}
	return true;
}

bool CNullSim::NearFreeze(float Clearance) const
{
	if(m_pChar == nullptr || Clearance <= 0.0f)
		return false;

	// Eight points on a ring and the centre, which is enough because of what is
	// being asked. A freeze tile is thirty-two units across, so a ring of samples
	// spaced less than a tile apart cannot pass through one without landing in it -
	// and at any clearance worth setting, eight points around a circle are closer
	// together than that. Anything finer would be measuring a distance nobody
	// asked for; what is wanted is only whether there is freeze about this close.
	//
	// Nine tile lookups, and only on the rollouts of a goal that asked for it - the
	// clearance is zero for everything except the jobs that have the option of not
	// being done at all.
	static const vec2 s_aRing[] = {
		vec2(0.0f, 0.0f),
		vec2(1.0f, 0.0f), vec2(-1.0f, 0.0f), vec2(0.0f, 1.0f), vec2(0.0f, -1.0f),
		vec2(0.707f, 0.707f), vec2(-0.707f, 0.707f),
		vec2(0.707f, -0.707f), vec2(-0.707f, -0.707f)};

	const vec2 Pos = m_pChar->m_Pos;
	for(const vec2 &Offset : s_aRing)
	{
		const vec2 At = Pos + Offset * Clearance;

		// A wall in the way means the freeze behind it is not somewhere the tee can
		// reach from here, and charging for it would have the tee refuse to stand
		// next to perfectly solid ground.
		if(m_pCollision->CheckPoint(At))
			continue;

		const int Index = m_pCollision->GetPureMapIndex(At);
		const int Tile = m_pCollision->GetTileIndex(Index);
		const int Front = m_pCollision->GetFrontTileIndex(Index);
		if(Tile == TILE_FREEZE || Front == TILE_FREEZE ||
			Tile == TILE_DFREEZE || Front == TILE_DFREEZE)
			return true;
	}
	return false;
}

bool CNullSim::Dead() const
{
	if(m_pChar == nullptr)
		return true;
	if(m_pChar->IsSuper() || m_pChar->Core()->m_Invincible)
		return false;
	if(m_pChar->GameLayerClipped(m_pChar->m_Pos))
		return true;

	const int Index = m_pCollision->GetPureMapIndex(m_pChar->m_Pos);
	return m_pCollision->GetTileIndex(Index) == TILE_DEATH || m_pCollision->GetFrontTileIndex(Index) == TILE_DEATH;
}

bool CNullSim::Frozen() const
{
	if(m_pChar == nullptr)
		return false;
	if(m_RejectFreezeContact)
	{
		const int Team = m_pChar->Team();
		const bool Super = m_pChar->IsSuper() || m_pChar->Core()->m_Invincible;
		const auto FreezeAt = [&](int Index) {
			if(Super || Index < 0)
				return false;
			const int Tile = m_pCollision->GetTileIndex(Index);
			if(Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_LFREEZE)
				return true;
			const int Front = m_pCollision->GetFrontTileIndex(Index);
			if(Front == TILE_FREEZE || Front == TILE_DFREEZE || Front == TILE_LFREEZE)
				return true;
			if(m_pCollision->SwitchLayer() != nullptr && Team != m_pChar->TeamsCore()->TeamSuper())
			{
				const int SwitchType = m_pCollision->GetSwitchType(Index);
				if((SwitchType == TILE_FREEZE && m_pCollision->GetSwitchDelay(Index) > 0) || SwitchType == TILE_DFREEZE)
				{
					const int SwitchNum = m_pCollision->GetSwitchNumber(Index);
					const auto &vSwitchers = m_Work.ReadSwitchers();
					if(SwitchNum == 0 || (SwitchNum < (int)vSwitchers.size() && vSwitchers[SwitchNum].m_aStatus[Team]))
						return true;
				}
			}
			return false;
		};
		const vec2 To = m_pChar->m_Pos;
		const int RoundedEnd = m_pCollision->GetPureMapIndex(To);
		if(FreezeAt(RoundedEnd))
			return true;
		if(g_Config.m_NullHandsOffSweptFreeze)
		{
			const vec2 From = m_pChar->m_PrevPos;
			const int Width = m_pCollision->GetWidth(), Height = m_pCollision->GetHeight();
			if(Width > 0 && Height > 0)
			{
				const int X0 = std::clamp((int)From.x / 32, 0, Width - 1);
				const int Y0 = std::clamp((int)From.y / 32, 0, Height - 1);
				const int X1 = std::clamp((int)To.x / 32, 0, Width - 1);
				const int Y1 = std::clamp((int)To.y / 32, 0, Height - 1);
				const int First = Y0 * Width + X0;
				if(First != RoundedEnd && FreezeAt(First))
					return true;
				if(X0 != X1 || Y0 != Y1)
				{
					const int Last = Y1 * Width + X1;
					if(Last != RoundedEnd && FreezeAt(Last))
						return true;
					const int Dx = X1 - X0;
					const int Dy = Y1 - Y0;
					const int AbsDx = std::abs(Dx);
					const int AbsDy = std::abs(Dy);
					if(AbsDx + AbsDy > 1)
					{
						if(AbsDx == 1 && AbsDy == 1)
						{
							const int MidX = Y0 * Width + X1;
							const int MidY = Y1 * Width + X0;
							if(FreezeAt(MidX) && FreezeAt(MidY))
							{
								// True checkerboard freeze seam (both orthogonal corners are freeze):
								// match DDNet's exact CCollision::GetMapIndices discrete 1-unit sweep
								// instead of an infinitely thin continuous Cross==0 check that falsely
								// rejects physically legal DDNet diagonal seam crossings (Image 2).
								const float d = distance(From, To);
								const int End = (int)(d + 1.0f);
								for(int i = 0; i < End; ++i)
								{
									const vec2 Tmp = mix(From, To, (float)i / d);
									const int Nx = std::clamp((int)Tmp.x / 32, 0, Width - 1);
									const int Ny = std::clamp((int)Tmp.y / 32, 0, Height - 1);
									if(FreezeAt(Ny * Width + Nx))
										return true;
								}
							}
							else
							{
								// 2x2 diagonal step around a single freeze corner: exact cross-product
								// identifies the single orthogonal cell crossed, with zero sqrt/loop.
								const float CornerX = (float)(std::max(X0, X1) * 32);
								const float CornerY = (float)(std::max(Y0, Y1) * 32);
								const float Cross = (CornerX - From.x) * (To.y - From.y) - (CornerY - From.y) * (To.x - From.x);
								if(std::abs(Cross) > 1e-4f)
								{
									const bool ThroughX = (Dx * Dy > 0) ? (Cross < 0.0f) : (Cross > 0.0f);
									const int Mid = ThroughX ? MidX : MidY;
									if(FreezeAt(Mid))
										return true;
								}
							}
						}
						else
						{
							// Multi-tile fast grid DDA: visits only distinct crossed cells.
							const int StepX = Dx > 0 ? 1 : -1;
							const int StepY = Dy > 0 ? 1 : -1;
							const float Vx = To.x - From.x;
							const float Vy = To.y - From.y;
							float TMaxX = Vx != 0.0f ? (((X0 + (StepX > 0 ? 1 : 0)) * 32.0f - From.x) / Vx) : 2.0f;
							float TMaxY = Vy != 0.0f ? (((Y0 + (StepY > 0 ? 1 : 0)) * 32.0f - From.y) / Vy) : 2.0f;
							const float TDeltaX = Vx != 0.0f ? std::abs(32.0f / Vx) : 2.0f;
							const float TDeltaY = Vy != 0.0f ? std::abs(32.0f / Vy) : 2.0f;
							int Cx = X0, Cy = Y0;
							const int MaxSteps = AbsDx + AbsDy;
							for(int Step = 0; Step < MaxSteps; ++Step)
							{
								if(TMaxX < TMaxY)
								{
									Cx += StepX;
									TMaxX += TDeltaX;
								}
								else
								{
									Cy += StepY;
									TMaxY += TDeltaY;
								}
								if(Cx == X1 && Cy == Y1)
									break;
								if(Cx >= 0 && Cx < Width && Cy >= 0 && Cy < Height && FreezeAt(Cy * Width + Cx))
									return true;
							}
						}
					}
				}
			}
		}
	}
	return m_pChar->m_FreezeTime > 0 || m_pChar->Core()->m_DeepFrozen || m_pChar->Core()->m_LiveFrozen;
}

int CNullSim::FreezeTicksLeft() const
{
	return m_pChar != nullptr ? m_pChar->m_FreezeTime : 0;
}

bool CNullSim::InTeleport() const
{
	if(m_pChar == nullptr || m_pCollision == nullptr || m_pCollision->TeleLayer() == nullptr)
		return false;
	const auto TeleAt = [&](int Index) {
		if(Index < 0)
			return false;
		return m_pCollision->IsTeleport(Index) != 0 ||
		       m_pCollision->IsEvilTeleport(Index) != 0 ||
		       m_pCollision->IsCheckTeleport(Index) ||
		       m_pCollision->IsCheckEvilTeleport(Index);
	};
	const vec2 To = m_pChar->m_Pos;
	const int RoundedEnd = m_pCollision->GetPureMapIndex(To);
	if(TeleAt(RoundedEnd))
		return true;
	const vec2 From = m_pChar->m_PrevPos;
	const int Width = m_pCollision->GetWidth(), Height = m_pCollision->GetHeight();
	if(Width <= 0 || Height <= 0)
		return false;
	const int X0 = std::clamp((int)From.x / 32, 0, Width - 1);
	const int Y0 = std::clamp((int)From.y / 32, 0, Height - 1);
	const int X1 = std::clamp((int)To.x / 32, 0, Width - 1);
	const int Y1 = std::clamp((int)To.y / 32, 0, Height - 1);
	const int First = Y0 * Width + X0;
	if(First != RoundedEnd && TeleAt(First))
		return true;
	if(X0 == X1 && Y0 == Y1)
		return false;
	const int Last = Y1 * Width + X1;
	if(Last != RoundedEnd && TeleAt(Last))
		return true;
	const int Dx = X1 - X0, Dy = Y1 - Y0;
	const int AbsDx = std::abs(Dx), AbsDy = std::abs(Dy);
	if(AbsDx + AbsDy <= 1)
		return false;
	if(AbsDx == 1 && AbsDy == 1)
	{
		const float CornerX = (float)(std::max(X0, X1) * 32);
		const float CornerY = (float)(std::max(Y0, Y1) * 32);
		const float Cross = (CornerX - From.x) * (To.y - From.y) - (CornerY - From.y) * (To.x - From.x);
		if(std::abs(Cross) > 1e-4f)
		{
			const bool ThroughX = (Dx * Dy > 0) ? (Cross < 0.0f) : (Cross > 0.0f);
			const int Mid = ThroughX ? (Y0 * Width + X1) : (Y1 * Width + X0);
			if(TeleAt(Mid))
				return true;
		}
		return false;
	}
	const int StepX = Dx > 0 ? 1 : -1;
	const int StepY = Dy > 0 ? 1 : -1;
	const float Vx = To.x - From.x;
	const float Vy = To.y - From.y;
	float TMaxX = Vx != 0.0f ? (((X0 + (StepX > 0 ? 1 : 0)) * 32.0f - From.x) / Vx) : 2.0f;
	float TMaxY = Vy != 0.0f ? (((Y0 + (StepY > 0 ? 1 : 0)) * 32.0f - From.y) / Vy) : 2.0f;
	const float TDeltaX = Vx != 0.0f ? std::abs(32.0f / Vx) : 2.0f;
	const float TDeltaY = Vy != 0.0f ? std::abs(32.0f / Vy) : 2.0f;
	int Cx = X0, Cy = Y0;
	const int MaxSteps = AbsDx + AbsDy;
	for(int Step = 0; Step < MaxSteps; ++Step)
	{
		if(TMaxX < TMaxY) { Cx += StepX; TMaxX += TDeltaX; }
		else { Cy += StepY; TMaxY += TDeltaY; }
		if(Cx == X1 && Cy == Y1)
			break;
		if(Cx >= 0 && Cx < Width && Cy >= 0 && Cy < Height && TeleAt(Cy * Width + Cx))
			return true;
	}
	return false;
}
