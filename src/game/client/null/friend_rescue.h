// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_FRIEND_RESCUE_H
#define GAME_CLIENT_NULL_FRIEND_RESCUE_H

#include "sim.h"
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>
#include <limits>

namespace null_rescue {
inline bool Frozen(const CCharacter *pTee)
{
	return pTee && pTee->m_FreezeTime > 0 && !pTee->Core()->m_DeepFrozen && !pTee->Core()->m_LiveFrozen;
}
inline bool InFreeze(const CCollision *pCollision, vec2 Pos)
{
	const int Index = pCollision->GetPureMapIndex(Pos);
	return pCollision->GetTileIndex(Index) == TILE_FREEZE || pCollision->GetFrontTileIndex(Index) == TILE_FREEZE;
}
inline bool NeedsHelp(const CCharacter *pTee, const CCollision *pCollision, bool AlreadyRescuing)
{
	return pTee && !pTee->Core()->m_DeepFrozen && !pTee->Core()->m_LiveFrozen &&
		(pTee->m_FreezeTime > 0 || (AlreadyRescuing && InFreeze(pCollision, pTee->m_Pos)));
}
inline bool TakePriority(bool Enabled, bool FriendsFirst, bool Enemy, bool Friend)
{
	return Enabled && Friend && (FriendsFirst || !Enemy);
}
// Seeded with the friend's own character: gravity and map collision decide
// whether it leaves freeze without intervention, rather than a grounded guess.
inline bool NeedsExtraction(CNullSim &Sim)
{
	Sim.Rewind();
	if(!Frozen(Sim.Char()) || !InFreeze(Sim.Collision(), Sim.Char()->m_Pos)) return false;
	CNetObj_PlayerInput Idle{};
	Idle.m_TargetX = 1;
	int ClearTicks = 0;
	for(int Tick = 0; Tick < 24; ++Tick)
	{
		if(!Sim.Step(&Idle)) return true;
		ClearTicks = InFreeze(Sim.Collision(), Sim.Char()->m_Pos) ? 0 : ClearTicks + 1;
		if(ClearTicks >= 4) return false;
	}
	return true;
}
// Score actual joint physics, including the rescuer's survival and the friend's
// extraction. A transient unfreeze while still standing on freeze earns no bonus.
template<typename MOTION>
inline float EvaluateMotion(CNullSim &Sim, int Friend, vec2 Safe, CNetObj_PlayerInput Input, MOTION Motion, int Horizon = 24, bool ReleaseFirst = false)
{
	Sim.Rewind();
	if(!Sim.Char()) return -std::numeric_limits<float>::infinity();
	Sim.RejectFreezeContact(true);
	auto *pFriend = Sim.Char()->GameWorld()->GetCharacterById(Friend);
	if(!pFriend) return -std::numeric_limits<float>::infinity();
	const float Before = distance(pFriend->m_Pos, Safe);
	const auto Initial = Motion(0);
	const bool OwnHook = ReleaseFirst || Input.m_Hook != Initial.m_Hook || (Input.m_Hook &&
		(Input.m_TargetX != Initial.m_TargetX || Input.m_TargetY != Initial.m_TargetY));
	const bool OwnWeapon = Input.m_WantedWeapon != Initial.m_WantedWeapon || Input.m_Fire != Initial.m_Fire;
	float Best = -std::numeric_limits<float>::infinity();
	for(int Tick = 0; Tick < Horizon; ++Tick)
	{
		auto Step = Tick == 0 ? Input : Motion(Tick);
		// Movement follows the already planned schedule. Rescue owns only hook,
		// weapon and aim; a future walking/jump command must not be held for 24 ticks.
		if(OwnHook) Step.m_Hook = Input.m_Hook;
		if(OwnWeapon)
		{
			Step.m_WantedWeapon = Input.m_WantedWeapon;
			Step.m_Fire = Input.m_Fire;
		}
		if(OwnHook || OwnWeapon)
		{
			Step.m_TargetX = Input.m_TargetX;
			Step.m_TargetY = Input.m_TargetY;
		}
		if(ReleaseFirst && Tick == 0) Step.m_Hook = 0;
		if(!Sim.Step(&Step) || Sim.Dead() || Sim.Frozen())
			return -std::numeric_limits<float>::infinity();
		pFriend = Sim.Char()->GameWorld()->GetCharacterById(Friend);
		if(!pFriend) return -std::numeric_limits<float>::infinity();
		const int Index = Sim.Collision()->GetPureMapIndex(pFriend->m_Pos);
		if(Sim.Collision()->GetTileIndex(Index) == TILE_DEATH || Sim.Collision()->GetFrontTileIndex(Index) == TILE_DEATH ||
			pFriend->GameLayerClipped(pFriend->m_Pos)) return -std::numeric_limits<float>::infinity();
		const bool Outside = !InFreeze(Sim.Collision(), pFriend->m_Pos);
		const float Score = (Outside ? 1000.0f : 0) + (Outside && pFriend->m_FreezeTime <= 0 ? 4000.0f : 0) +
			(Before - distance(pFriend->m_Pos, Safe));
		// Judge the ending, rather than a single lucky unfreeze frame.
		if(Tick >= Horizon - 4) Best = std::min(Tick == Horizon - 4 ? Score : Best, Score);
	}
	return Best;
}
inline float Evaluate(CNullSim &Sim, int Friend, vec2 Safe, CNetObj_PlayerInput Input, int Horizon = 24, bool ReleaseFirst = false)
{
	return EvaluateMotion(Sim, Friend, Safe, Input, [Input](int) { return Input; }, Horizon, ReleaseFirst);
}
inline bool LaserMayAssist(bool Rescuing, int WantedWeapon)
{
	return !Rescuing || WantedWeapon != WEAPON_HAMMER + 1;
}
}
#endif
