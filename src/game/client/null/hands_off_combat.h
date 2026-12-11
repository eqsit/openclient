// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_HANDS_OFF_COMBAT_H
#define GAME_CLIENT_NULL_HANDS_OFF_COMBAT_H

#include "aim_geometry.h"
#include "aimbot.h"
#include "sim.h"
#include "threat.h"

#include <base/math.h>
#include <base/vmath.h>

#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/gameworld.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace null_combat_ho {

constexpr int TRAJ_MAX = 100;
constexpr float BLAST_EFFECTIVE = 72.0f;

inline bool FreezeTile(const CCollision *pCollision, vec2 Pos)
{
	if(!pCollision)
		return false;
	const int Index = pCollision->GetPureMapIndex(Pos);
	const int Tile = pCollision->GetTileIndex(Index);
	const int Front = pCollision->GetFrontTileIndex(Index);
	return Tile == TILE_FREEZE || Front == TILE_FREEZE ||
		Tile == TILE_DFREEZE || Front == TILE_DFREEZE ||
		Tile == TILE_LFREEZE || Front == TILE_LFREEZE;
}

inline bool DeathTile(const CCollision *pCollision, vec2 Pos)
{
	if(!pCollision)
		return false;
	const int Index = pCollision->GetPureMapIndex(Pos);
	return pCollision->GetTileIndex(Index) == TILE_DEATH ||
		pCollision->GetFrontTileIndex(Index) == TILE_DEATH;
}

inline void PredictCoreTrajectory(const CCharacter *pChar, CCollision *pCollision, vec2 FallbackPos, vec2 FallbackVel, float Gravity, int Ticks, std::array<vec2, TRAJ_MAX + 1> &aOut, bool ClearHook = false)
{
	Ticks = std::clamp(Ticks, 0, TRAJ_MAX);
	const vec2 Start = pChar ? pChar->m_Pos : FallbackPos;
	aOut.fill(Start);
	if(Ticks <= 0 || !pCollision)
		return;
	if(pChar)
	{
		CCharacterCore Core = *pChar->Core();
		Core.SetCoreWorld(nullptr, pCollision, nullptr);
		if(ClearHook)
			Core.m_HookState = HOOK_IDLE;
		if(pChar->m_FreezeTime > 0 || Core.m_DeepFrozen)
		{
			Core.m_Direction = 0;
			Core.m_HookState = HOOK_IDLE;
		}
		for(int i = 1; i <= Ticks; ++i)
		{
			Core.Tick(false);
			Core.Move();
			Core.Quantize();
			aOut[i] = Core.m_Pos;
		}
		return;
	}
	vec2 At = Start;
	vec2 Vel = FallbackVel;
	for(int i = 1; i <= Ticks; ++i)
	{
		Vel.y += Gravity;
		pCollision->MoveBox(&At, &Vel, vec2(28.0f, 28.0f), vec2(0.0f, 0.0f));
		aOut[i] = At;
	}
}

inline vec2 SampleTrajectory(const std::array<vec2, TRAJ_MAX + 1> &aTraj, int MaxTick, float Time)
{
	const float T = std::clamp(Time, 0.0f, (float)MaxTick);
	const int Index = (int)T;
	return mix(aTraj[Index], aTraj[std::min(Index + 1, MaxTick)], T - Index);
}

// Exact physics hook aim solver for Hands-off combat.
// Uses CCharacterCore lead for both tees, body edge/corner angle sweep,
// IntersectLineTeleHook, and collision against all other active tees.
inline bool SolveCombatHook(CGameWorld &World, CCollision *pCollision, int SelfId, int TargetId, int ExtraLeadTicks, vec2 *pOutDir)
{
	if(!pCollision || !pOutDir)
		return false;
	CCharacter *pOwn = World.GetCharacterById(SelfId);
	CCharacter *pTarget = World.GetCharacterById(TargetId);
	if(!pOwn || !pTarget || pOwn->Core()->m_HookHitDisabled || !pOwn->CanCollide(TargetId))
		return false;
	const CTuningParams *pTuning = pOwn->GetTuning(pOwn->GetOverriddenTuneZone());
	const float HookLength = pTuning->m_HookLength;
	const float FireSpeed = std::max(1.0f, (float)pTuning->m_HookFireSpeed);
	const float Radius = pOwn->GetProximityRadius();
	const int LeadExtra = std::clamp(ExtraLeadTicks, 0, 8);
	const int Horizon = std::clamp((int)std::ceil(HookLength / FireSpeed) + LeadExtra + 4, 4, TRAJ_MAX);

	std::array<vec2, TRAJ_MAX + 1> aOwn, aTarget;
	PredictCoreTrajectory(pOwn, pCollision, pOwn->m_Pos, pOwn->Core()->m_Vel, pTuning->m_Gravity, Horizon, aOwn, true);
	PredictCoreTrajectory(pTarget, pCollision, pTarget->m_Pos, pTarget->Core()->m_Vel, pTuning->m_Gravity, Horizon, aTarget, false);

	const vec2 Pos = pOwn->m_Pos;
	float Ticks = std::max(0.0f, distance(Pos, pTarget->m_Pos) - Radius * 1.5f) / FireSpeed;
	vec2 Meet = SampleTrajectory(aTarget, Horizon, Ticks + (float)LeadExtra);
	for(int Pass = 0; Pass < 6; ++Pass)
	{
		Ticks = std::max(0.0f, distance(Pos, Meet) - Radius * 1.5f) / FireSpeed;
		Meet = SampleTrajectory(aTarget, Horizon, Ticks + (float)LeadExtra);
	}
	if(distance(Pos, Meet) < 1.0f || distance(Pos, Meet) > HookLength + Radius + 8.0f)
		return false;

	struct CBody
	{
		int m_Id;
		vec2 m_Pos;
		vec2 m_Vel;
	};
	std::array<CBody, MAX_CLIENTS> aBodies;
	int NumBodies = 0;
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(i == SelfId)
			continue;
		const CCharacter *pOther = World.GetCharacterById(i);
		if(!pOther || !pOwn->CanCollide(i))
			continue;
		aBodies[NumBodies++] = {i, pOther->m_Pos, pOther->Core()->m_Vel};
	}
	const auto FirstHit = [&](vec2 From, vec2 To, int Tick) {
		int BestId = -1;
		float BestGap = 0.0f;
		const float Time = (float)Tick + (float)LeadExtra;
		for(int n = 0; n < NumBodies; ++n)
		{
			const CBody &B = aBodies[n];
			vec2 Center = B.m_Id == TargetId ? SampleTrajectory(aTarget, Horizon, Time) : (B.m_Pos + B.m_Vel * std::min(Time, 4.0f));
			vec2 Closest;
			if(!closest_point_on_line(From, To, Center, Closest) || distance(Center, Closest) >= Radius + 2.0f)
				continue;
			const float Gap = distance(From, Center);
			if(BestId < 0 || Gap < BestGap)
			{
				BestId = B.m_Id;
				BestGap = Gap;
			}
		}
		return BestId;
	};

	const auto Angles = null_aim::HookAngles(pCollision, Pos, Meet, Radius);
	for(float Angle : Angles)
	{
		const vec2 Dir = null_aim::PacketDirection(vec2(std::cos(Angle), std::sin(Angle)));
		if(null_aim::TraceHook(pCollision, Pos, Dir, Radius, HookLength, FireSpeed,
			[&](int Tick) { return aOwn[std::clamp(Tick, 0, Horizon)]; },
			FirstHit) == TargetId)
		{
			*pOutDir = Dir;
			return true;
		}
	}
	return false;
}

// Exact ballistic parabolic grenade aim solver with blast-offset optimization.
// Aims to detonate slightly behind the opponent (opposite PushDir) so explosion
// knockback violently accelerates the opponent straight into freeze/death.
inline bool SolveCombatGrenade(CGameWorld &World, CCollision *pCollision, int SelfId, int TargetId, vec2 PushDir, bool HasPush, int ExtraLeadTicks, bool AllowLob, vec2 *pOutDir, float *pOutFlightTicks = nullptr)
{
	if(!pCollision || !pOutDir)
		return false;
	CCharacter *pOwn = World.GetCharacterById(SelfId);
	CCharacter *pTarget = World.GetCharacterById(TargetId);
	if(!pOwn || !pTarget)
		return false;
	const CTuningParams *pTuning = pOwn->GetTuning(pOwn->GetOverriddenTuneZone());
	const float Curvature = pTuning->m_GrenadeCurvature;
	const float Speed = pTuning->m_GrenadeSpeed;
	const float Lifetime = pTuning->m_GrenadeLifetime;
	const float TickSpeed = (float)World.GameTickSpeed();
	const float Radius = pOwn->GetProximityRadius();
	const float TargetRadius = pTarget->GetProximityRadius();
	const int LeadExtra = std::clamp(ExtraLeadTicks, 0, 8);
	const int MaxTicks = std::clamp((int)std::floor(Lifetime * TickSpeed), 4, TRAJ_MAX);

	std::array<vec2, TRAJ_MAX + 1> aTarget;
	PredictCoreTrajectory(pTarget, pCollision, pTarget->m_Pos, pTarget->Core()->m_Vel, pTuning->m_Gravity, MaxTicks, aTarget, false);

	struct CBody { int m_Id; vec2 m_Pos; vec2 m_Vel; float m_Radius; };
	std::array<CBody, MAX_CLIENTS> aBodies;
	int NumBodies = 0;
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(i == SelfId)
			continue;
		const CCharacter *pOther = World.GetCharacterById(i);
		if(!pOther)
			continue;
		aBodies[NumBodies++] = {i, pOther->m_Pos, pOther->Core()->m_Vel, pOther->GetProximityRadius()};
	}
	const auto FirstBody = [&](vec2 From, vec2 To, float Time) {
		int BestId = -1;
		float BestGap = 0.0f;
		for(int n = 0; n < NumBodies; ++n)
		{
			const CBody &B = aBodies[n];
			const vec2 Center = B.m_Id == TargetId ? SampleTrajectory(aTarget, MaxTicks, Time + (float)LeadExtra) : (B.m_Pos + B.m_Vel * std::min(Time, 4.0f));
			vec2 Closest;
			if(!closest_point_on_line(From, To, Center, Closest) || distance(Center, Closest) >= B.m_Radius + 6.0f)
				continue;
			const float Gap = distance(From, Closest);
			if(BestId < 0 || Gap < BestGap)
			{
				BestId = B.m_Id;
				BestGap = Gap;
			}
		}
		return BestId;
	};

	const vec2 Pos = pOwn->m_Pos;
	// Verify a solved direction with real per-tick CalcPos chords.
	// Returns true when the shell impacts the target or detonates on a surface
	// within BLAST_EFFECTIVE on the desired push-opposite side.
	const auto VerifyArc = [&](vec2 Dir, float ExpectedTicks, bool RequirePushSide, float *pActualTicks) {
		if(ExpectedTicks <= 0.0f || ExpectedTicks > (float)MaxTicks)
			return false;
		Dir = null_aim::PacketDirection(Dir);
		const vec2 Origin = Pos + Dir * (Radius * 0.75f);
		if(pCollision->CheckPoint(Origin))
			return false;
		vec2 Prev = Origin;
		const int Limit = std::min(MaxTicks, (int)std::ceil(ExpectedTicks) + 4);
		for(int Tick = 1; Tick <= Limit; ++Tick)
		{
			const vec2 At = CalcPos(Origin, Dir, Curvature, Speed, Tick / TickSpeed);
			vec2 Hit = At;
			const bool Wall = pCollision->IntersectLine(Prev, At, &Hit, nullptr) != 0;
			const int Body = FirstBody(Prev, Hit, (float)Tick);
			if(Body == TargetId)
			{
				if(pActualTicks) *pActualTicks = (float)Tick;
				return true;
			}
			if(Body >= 0)
				return false;
			if(Wall)
			{
				const vec2 EnemyAt = SampleTrajectory(aTarget, MaxTicks, (float)Tick + (float)LeadExtra);
				const vec2 Knock = EnemyAt - Hit;
				const float BlastDist = length(Knock);
				if(BlastDist < BLAST_EFFECTIVE)
				{
					if(RequirePushSide && HasPush && BlastDist > 1.0f && dot(Knock / BlastDist, PushDir) < 0.25f)
						return false;
					if(pActualTicks) *pActualTicks = (float)Tick;
					return true;
				}
				return false;
			}
			Prev = At;
		}
		return false;
	};

	const auto SolvePoint = [&](vec2 Offset, bool RequirePushSide, vec2 *pDir, float *pTicks) {
		vec2 Aimed = pTarget->m_Pos + Offset - Pos;
		if(length(Aimed) < 0.001f)
			return false;
		Aimed = normalize(Aimed);
		float Ticks = 0.0f;
		bool Solved = false;
		for(int Pass = 0; Pass < 5; ++Pass)
		{
			const vec2 Origin = Pos + Aimed * (Radius * 0.75f);
			const vec2 Meet = SampleTrajectory(aTarget, MaxTicks, Ticks + (float)LeadExtra) + Offset;
			CNullAimbot::CArc aArc[2];
			const int Num = CNullAimbot::Arcs(Origin, Meet, Curvature, Speed, TickSpeed, aArc);
			if(Num == 0)
				return false;
			int Chosen = -1;
			for(int i = 0; i < Num; ++i)
			{
				if(i > 0 && !AllowLob)
					break;
				float Actual = 0.0f;
				if(VerifyArc(aArc[i].m_Dir, aArc[i].m_Ticks, RequirePushSide, &Actual))
				{
					Chosen = i;
					Ticks = Actual;
					break;
				}
			}
			if(Chosen < 0)
				return false;
			Aimed = null_aim::PacketDirection(aArc[Chosen].m_Dir);
			Solved = true;
		}
		if(!Solved)
			return false;
		float Actual = 0.0f;
		if(!VerifyArc(Aimed, Ticks, RequirePushSide, &Actual))
			return false;
		*pDir = Aimed;
		if(pTicks) *pTicks = Actual;
		return true;
	};

	// 1. Offset blast behind the opponent (opposite PushDir) for maximum knockback acceleration!
	// If a solid surface sits right behind them opposite PushDir, banking on it gives huge radial push.
	if(HasPush && length(PushDir) > 0.001f)
	{
		const vec2 UnitPush = normalize(PushDir);
		for(float Back : {34.0f, 20.0f})
		{
			const vec2 Offset = -UnitPush * Back;
			// Only aim at an offset point if either a surface detonates it near the target
			// or it's within direct splash distance (a wall/floor behind them catches the shell).
			const vec2 Probe = pTarget->m_Pos + Offset;
			if(pCollision->CheckPoint(Probe) || pCollision->CheckPoint(Probe - UnitPush * 16.0f))
			{
				if(SolvePoint(Offset, true, pOutDir, pOutFlightTicks))
					return true;
			}
		}
		// Downhill freeze: aim right at the opponent's upper edge to drive them straight down!
		if(UnitPush.y > 0.35f)
		{
			if(SolvePoint(vec2(0.0f, -TargetRadius * 0.55f), false, pOutDir, pOutFlightTicks))
				return true;
		}
	}

	// 2. Direct ballistic hit on the predicted trajectory.
	if(SolvePoint(vec2(0.0f, 0.0f), false, pOutDir, pOutFlightTicks))
		return true;

	// 3. Floor/wall splash near the target's feet when direct line is slightly blocked.
	if(SolvePoint(vec2(0.0f, TargetRadius + 6.0f), false, pOutDir, pOutFlightTicks))
		return true;

	return false;
}

// DDRace shotgun pull solver (NEVER uses laser against enemies!).
// In DDRace, shotgun is a bouncing beam that pulls the hit target toward the
// beam's origin / last bounce point with m_ShotgunStrength.
// Supports both direct pulls (when we sit on the freeze side) and wall-bounce pulls
// (bouncing off a wall behind freeze to yank the enemy directly into freeze!).
inline bool SolveCombatShotgun(CGameWorld &World, CCollision *pCollision, int SelfId, int TargetId, vec2 PushDir, bool HasPush, int ExtraLeadTicks, vec2 *pOutDir, vec2 *pOutPullDir = nullptr)
{
	if(!pCollision || !pOutDir || !World.m_WorldConfig.m_IsDDRace)
		return false;
	CCharacter *pOwn = World.GetCharacterById(SelfId);
	CCharacter *pTarget = World.GetCharacterById(TargetId);
	if(!pOwn || !pTarget || !pOwn->GetWeaponGot(WEAPON_SHOTGUN) || pOwn->GetWeaponAmmo(WEAPON_SHOTGUN) == 0)
		return false;
	if(pOwn->ShotgunHitDisabled() || !pOwn->CanCollide(TargetId))
		return false;

	const CTuningParams *pTuning = pOwn->GetTuning(pOwn->GetOverriddenTuneZone());
	const float Reach = pTuning->m_LaserReach;
	const float BounceCost = pTuning->m_LaserBounceCost;
	const int MaxBounces = std::clamp((int)pTuning->m_LaserBounceNum, 0, 2);
	const vec2 Pos = pOwn->m_Pos;
	const float TargetRadius = pTarget->GetProximityRadius();

	std::array<vec2, TRAJ_MAX + 1> aTarget;
	const int Lead = std::clamp(ExtraLeadTicks, 0, 6);
	PredictCoreTrajectory(pTarget, pCollision, pTarget->m_Pos, pTarget->Core()->m_Vel, pTuning->m_Gravity, Lead, aTarget, false);
	const vec2 Meet = aTarget[Lead];
	const vec2 UnitPush = HasPush && length(PushDir) > 0.001f ? normalize(PushDir) : vec2(0.0f, 0.0f);

	float BestScore = -1e30f;
	vec2 BestDir(1.0f, 0.0f);
	vec2 BestPull(0.0f, 0.0f);
	bool Found = false;

	// Helper: check if direct segment Pos -> End hits TargetId first.
	const auto SegmentHitsTarget = [&](vec2 Origin, vec2 End, bool IgnoreSelf) {
		vec2 HitPos;
		CCharacter *pHit = World.IntersectCharacter(Origin, End, 0.0f, HitPos, IgnoreSelf ? pOwn : nullptr, SelfId);
		if(pHit)
			return pHit->GetCid() == TargetId;
		// Also accept lead-predicted target position if static world missed due to motion.
		vec2 Closest;
		return closest_point_on_line(Origin, End, Meet, Closest) && distance(Meet, Closest) < TargetRadius * 0.9f;
	};

	// 1. Direct shotgun pull (pulls target toward Pos).
	const vec2 Direct = Meet - Pos;
	const float DirectDist = length(Direct);
	if(DirectDist > 1.0f && DirectDist <= Reach)
	{
		const vec2 PullDir = -Direct / DirectDist; // normalize(Pos - Meet)
		const float Align = HasPush ? dot(PullDir, UnitPush) : 0.0f;
		if(!HasPush || Align > 0.35f)
		{
			const vec2 Dir = null_aim::PacketDirection(Direct / DirectDist);
			vec2 End = Pos + Dir * Reach;
			pCollision->IntersectLineTeleWeapon(Pos, End, nullptr, &End);
			if(SegmentHitsTarget(Pos, End, true))
			{
				Found = true;
				BestScore = HasPush ? (Align * 100.0f + 10.0f) : 10.0f;
				BestDir = Dir;
				BestPull = PullDir;
			}
		}
	}

	// 2. Wall-bounce shotgun pull (pulls target toward the bounce wall point!).
	// Only useful when HasPush is known (we want a bounce behind freeze).
	if(HasPush && MaxBounces > 0 && distance(Pos, Meet) <= Reach)
	{
		const auto TryShotgunRay = [&](vec2 InitialDir) {
			vec2 Dir = null_aim::PacketDirection(InitialDir);
			const vec2 FiredDir = Dir;
			vec2 Origin = Pos;
			float Energy = Reach;
			for(int Bounce = 0; Bounce <= MaxBounces && Energy > 0.0f; ++Bounce)
			{
				const vec2 To = Origin + Dir * Energy;
				vec2 Hit = To, Before = To;
				const int Res = pCollision->IntersectLineTeleWeapon(Origin, To, &Hit, &Before);
				const vec2 SegEnd = Res != 0 ? Before : To;
				if(Bounce > 0)
				{
					vec2 Closest;
					if(closest_point_on_line(Origin, SegEnd, Meet, Closest) && distance(Meet, Closest) <= TargetRadius * 0.92f)
					{
						// Check no other player blocks this segment first.
						vec2 BodyHit;
						CCharacter *pFirst = World.IntersectCharacter(Origin, SegEnd, 0.0f, BodyHit, nullptr, SelfId);
						if(!pFirst || pFirst->GetCid() == TargetId)
						{
							const vec2 Pull = Origin - Meet;
							const float PullLen = length(Pull);
							if(PullLen > 1.0f)
							{
								const vec2 PullUnit = Pull / PullLen;
								const float Align = dot(PullUnit, UnitPush);
								const float Score = Align * 100.0f - Bounce * 8.0f;
								if(Align > 0.45f && Score > BestScore)
								{
									Found = true;
									BestScore = Score;
									BestDir = FiredDir;
									BestPull = PullUnit;
								}
							}
						}
						break;
					}
				}
				else
				{
					vec2 BodyHit;
					CCharacter *pFirst = World.IntersectCharacter(Origin, SegEnd, 0.0f, BodyHit, pOwn, SelfId);
					if(pFirst)
						break;
				}
				if(Res == 0 || Res == -1)
					break;
				vec2 TempPos = Before;
				vec2 TempDir = Dir * 4.0f;
				pCollision->MovePoint(&TempPos, &TempDir, 1.0f, nullptr);
				const float SegLen = distance(Origin, TempPos);
				if(SegLen < 0.001f)
					break;
				Energy -= SegLen + BounceCost;
				Origin = TempPos;
				Dir = normalize(TempDir);
			}
		};

		// Analytical mirror-image rays off the 4 cardinal walls around Meet for exact precision at any range.
		const vec2 aCardinals[4] = {vec2(1, 0), vec2(-1, 0), vec2(0, 1), vec2(0, -1)};
		for(vec2 Axis : aCardinals)
		{
			vec2 WallHit, WallBefore;
			if(pCollision->IntersectLineTeleWeapon(Meet, Meet + Axis * (Reach * 0.65f), &WallHit, &WallBefore) != 0)
			{
				const float DistToWall = dot(WallBefore - Meet, Axis);
				if(DistToWall > 8.0f)
				{
					const vec2 Mirrored = Meet + Axis * (2.0f * DistToWall);
					const vec2 AimVec = Mirrored - Pos;
					if(length(AimVec) > 1.0f)
						TryShotgunRay(normalize(AimVec));
				}
			}
		}

		// Bounded angular sweep for 2-bounce and non-cardinal wall geometry (48 rays + 4 exact cardinal mirrors).
		constexpr int RAYS = 48;
		for(int Ray = 0; Ray < RAYS; ++Ray)
		{
			const float Angle = 2.0f * pi * Ray / RAYS;
			TryShotgunRay(vec2(std::cos(Angle), std::sin(Angle)));
		}
	}

	if(!Found)
		return false;
	*pOutDir = BestDir;
	if(pOutPullDir)
		*pOutPullDir = BestPull;
	return true;
}

// Checks whether a frozen enemy will stay trapped in freeze/death under gravity
// rather than sliding/falling out onto safe ground and thawing.
inline bool EnemyTrappedInFreeze(CNullSim &Sim, int TargetId, int Ticks = 18)
{
	Sim.Rewind();
	auto *pEnemy = Sim.Char() ? Sim.Char()->GameWorld()->GetCharacterById(TargetId) : nullptr;
	if(!pEnemy)
		return true;
	if(pEnemy->Core()->m_DeepFrozen)
		return true;
	if(pEnemy->m_FreezeTime <= 0 || !FreezeTile(Sim.Collision(), pEnemy->m_Pos))
		return false;
	CNetObj_PlayerInput Idle{};
	Idle.m_TargetX = 1;
	int ClearTicks = 0;
	for(int t = 0; t < Ticks; ++t)
	{
		if(!Sim.Step(&Idle))
			break;
		pEnemy = Sim.Char() ? Sim.Char()->GameWorld()->GetCharacterById(TargetId) : nullptr;
		if(!pEnemy || DeathTile(Sim.Collision(), pEnemy->m_Pos) || pEnemy->GameLayerClipped(pEnemy->m_Pos))
			return true;
		if(pEnemy->Core()->m_DeepFrozen)
			return true;
		const bool InFrz = FreezeTile(Sim.Collision(), pEnemy->m_Pos);
		ClearTicks = InFrz ? 0 : ClearTicks + 1;
		if(ClearTicks >= 3)
			return false; // They slide/fall out of freeze -> NOT trapped!
	}
	return true;
}

// Finds up to 2 best upward/retreat solid hook anchors (TILE_SOLID) for instant
// vertical escape or high-ground repositioning during 1vN crossfire / low-ping pressure.
// Checks that the hook pull corridor stays completely free of freeze/death.
inline int SolveEscapeWallHooks(const CCollision *pCollision, const CNullThreat *pThreat,
	vec2 Pos, vec2 ThreatDir, float HookLength, vec2 aOutDirs[2])
{
	if(!pCollision || HookLength < 48.0f)
		return 0;
	const vec2 Away = length(ThreatDir) > 0.001f ? -normalize(ThreatDir) : vec2(0.0f, -1.0f);
	constexpr int ANGLES = 20;
	struct CAnchor
	{
		vec2 m_Dir;
		float m_Score;
	};
	CAnchor aBest[2] = {{{0, -1}, -1e30f}, {{0, -1}, -1e30f}};
	int Found = 0;

	for(int i = 0; i < ANGLES; ++i)
	{
		const float A = 2.0f * pi * i / ANGLES;
		const vec2 Dir(std::cos(A), std::sin(A));
		// Escape hooks should pull upward or horizontally away from danger, never straight down.
		if(Dir.y > 0.25f)
			continue;
		vec2 Hit;
		if(pCollision->IntersectLineTeleHook(Pos, Pos + Dir * (HookLength * 0.94f), &Hit, nullptr, nullptr) != TILE_SOLID)
			continue;
		const float Dist = distance(Pos, Hit);
		if(Dist < 48.0f)
			continue;
		// Verify pull corridor is freeze/death-free up to 160px along the rope.
		const float CheckLen = std::min(Dist - 22.0f, 160.0f);
		bool Clear = true;
		for(float Step = 16.0f; Step <= CheckLen; Step += 16.0f)
		{
			const vec2 Sample = Pos + Dir * Step;
			if(FreezeTile(pCollision, Sample) || DeathTile(pCollision, Sample))
			{
				Clear = false;
				break;
			}
		}
		if(!Clear)
			continue;
		const vec2 PullSpot = Pos + Dir * std::min(Dist - 24.0f, 112.0f);
		const float Exposure = pThreat ? (pThreat->Exposure(PullSpot) + pThreat->PinchExposure(PullSpot, 440.0f) * 1.3f) : 0.0f;
		// Reward upward lift (high ground beats ground hammers/blasts!) + moving away from threat + low exposure.
		const float Score = (-Dir.y) * 1.15f + dot(Dir, Away) * 0.95f + std::clamp(Dist / HookLength, 0.0f, 1.0f) * 0.25f - Exposure * 2.2f;

		// Keep 2 angularly distinct best anchors (>= ~35 degrees apart).
		if(Found == 0 || Score > aBest[0].m_Score)
		{
			if(Found > 0 && dot(Dir, aBest[0].m_Dir) < 0.82f)
			{
				aBest[1] = aBest[0];
				Found = 2;
			}
			else if(Found == 0)
			{
				Found = 1;
			}
			aBest[0] = {Dir, Score};
		}
		else if((Found == 1 || Score > aBest[1].m_Score) && dot(Dir, aBest[0].m_Dir) < 0.82f)
		{
			aBest[1] = {Dir, Score};
			Found = 2;
		}
	}
	for(int k = 0; k < Found; ++k)
		aOutDirs[k] = null_aim::PacketDirection(aBest[k].m_Dir);
	return Found;
}

// Worst-case ping-blindness & 1vN counter-attack verifier.
// Temporarily drives EVERY active nearby opponent in Sim (ADVERSARY_ALL) to
// immediately hook, hammer (releasing hook on swing!), or fire a ready short-range
// grenade at us starting on tick 0, simulating a 0ms-ping enemy or 1vN flankers
// acting during our network blind window.
// Fast enough to run on the top surviving combat candidates (< 0.15ms/tick).
inline bool SurvivesWorstCaseAdversary(CNullSim &Sim, const CNetObj_PlayerInput &Base,
	const CNetObj_PlayerInput &Action, int Horizon, bool ReleaseHookFirst, int ReleaseHookAtTick = -1)
{
	const int PrevAdv = Sim.Adversarial();
	Sim.SetAdversarial(CNullSim::ADVERSARY_ALL);
	Sim.SetAdversaryReleaseOnHammer(true);
	Sim.Rewind();
	Sim.RejectFreezeContact(true);
	if(!Sim.Alive())
	{
		Sim.SetAdversaryReleaseOnHammer(false);
		Sim.SetAdversarial(PrevAdv);
		return false;
	}

	const bool Fires = Action.m_Fire != Base.m_Fire;
	const bool Switches = Action.m_WantedWeapon != 0 && Action.m_WantedWeapon != Base.m_WantedWeapon;
	const int TargetWeapon = Action.m_WantedWeapon - 1;
	const bool NeedsSwitchWait = Fires && Action.m_WantedWeapon > 0 && Sim.Char()->GetActiveWeapon() != TargetWeapon;
	const int FireOnTick = NeedsSwitchWait ? std::max(1, Sim.Char()->GetReloadTimer()) : 0;

	bool Ok = true;
	for(int Tick = 0; Tick < Horizon; ++Tick)
	{
		CNetObj_PlayerInput Step = Base;
		if(Tick == 0)
		{
			Step = Action;
			if(ReleaseHookFirst)
				Step.m_Hook = 0;
			if(NeedsSwitchWait)
				Step.m_Fire = Base.m_Fire;
		}
		else
		{
			Step.m_Direction = Action.m_Direction;
			Step.m_Jump = 0;
			Step.m_Hook = (ReleaseHookAtTick >= 0 && Tick >= ReleaseHookAtTick) ? 0 : Action.m_Hook;
			if(ReleaseHookFirst && Tick == 1 && Action.m_Hook)
			{
				Step.m_TargetX = Action.m_TargetX;
				Step.m_TargetY = Action.m_TargetY;
			}
			if(Switches)
				Step.m_WantedWeapon = Action.m_WantedWeapon;
			if(Fires && Tick >= FireOnTick)
			{
				Step.m_Fire = Action.m_Fire;
				if(Tick == FireOnTick)
				{
					Step.m_TargetX = Action.m_TargetX;
					Step.m_TargetY = Action.m_TargetY;
				}
			}
			if(Tick >= Horizon - 3)
				Step.m_Direction = 0;
		}
		if(!Sim.Step(&Step) || Sim.Dead() || Sim.Frozen())
		{
			Ok = false;
			break;
		}
	}
	Sim.SetAdversaryReleaseOnHammer(false);
	Sim.SetAdversarial(PrevAdv);
	return Ok;
}

// Joint-physics rollout evaluator for close/mid combat decisions.
// Evaluates both our own survival (strict zero-freeze/zero-death constraint + end-state
// threat/pinch exposure) AND how effectively the action traps/accelerates the enemy
// into unrecoverable freeze.
inline float EvaluateCombatAction(CNullSim &Sim, int TargetId, vec2 GravePos, bool HasGrave, vec2 PushDir, bool HasPush,
	const CNetObj_PlayerInput &Base, const CNetObj_PlayerInput &Action, int Horizon, bool ReleaseHookFirst, bool *pSelfSafe,
	const CNullThreat *pThreat = nullptr, float ThreatWeight = 0.0f, int ReleaseHookAtTick = -1)
{
	*pSelfSafe = false;
	Sim.Rewind();
	Sim.RejectFreezeContact(true);
	if(!Sim.Alive())
		return -std::numeric_limits<float>::infinity();
	const auto *pEnemyStart = Sim.Char()->GameWorld()->GetCharacterById(TargetId);
	if(!pEnemyStart)
		return -std::numeric_limits<float>::infinity();

	const bool StartedFrozen = pEnemyStart->m_FreezeTime > 0 || pEnemyStart->Core()->m_DeepFrozen;
	const bool StartedHookedByOther = Sim.IsHookedByOther();
	const bool StartedHoldingTarget = Sim.Char()->Core()->HookedPlayer() == TargetId;
	const float StartGraveDist = HasGrave ? distance(pEnemyStart->m_Pos, GravePos) : 0.0f;
	const vec2 UnitPush = HasPush && length(PushDir) > 0.001f ? normalize(PushDir) : vec2(0.0f, 0.0f);

	const bool Fires = Action.m_Fire != Base.m_Fire;
	const bool Switches = Action.m_WantedWeapon != 0 && Action.m_WantedWeapon != Base.m_WantedWeapon;
	const int TargetWeapon = Action.m_WantedWeapon - 1;
	const bool NeedsSwitchWait = Fires && Action.m_WantedWeapon > 0 && Sim.Char()->GetActiveWeapon() != TargetWeapon;
	const int FireOnTick = NeedsSwitchWait ? std::max(1, Sim.Char()->GetReloadTimer()) : 0;
	float PeakPushSpeed = 0.0f;
	int EnemyFreezeTicks = 0;
	int EnemyTrapTicks = 0;
	bool EnemyDied = false;
	bool EnemyDeepFrozen = false;
	bool WokeEnemy = false;
	bool GrabbedTarget = false;
	vec2 EndEnemyPos = pEnemyStart->m_Pos;
	vec2 EndEnemyVel = pEnemyStart->Core()->m_Vel;
	bool EndEnemyFrozen = StartedFrozen;
	bool EndEnemyGroundedInFreeze = false;

	for(int Tick = 0; Tick < Horizon; ++Tick)
	{
		CNetObj_PlayerInput Step = Base;
		if(Tick == 0)
		{
			Step = Action;
			if(ReleaseHookFirst)
				Step.m_Hook = 0;
			if(NeedsSwitchWait)
				Step.m_Fire = Base.m_Fire;
		}
		else
		{
			Step.m_Direction = Action.m_Direction;
			Step.m_Jump = 0;
			// Keep the chosen hook state through the short combat window (or release at ReleaseHookAtTick for slingshot whips!).
			Step.m_Hook = (ReleaseHookAtTick >= 0 && Tick >= ReleaseHookAtTick) ? 0 : Action.m_Hook;
			if(ReleaseHookFirst && Tick == 1 && Action.m_Hook)
			{
				Step.m_TargetX = Action.m_TargetX;
				Step.m_TargetY = Action.m_TargetY;
			}
			// Keep weapon switch active; fire once on FireOnTick and hold counter afterwards.
			if(Switches)
				Step.m_WantedWeapon = Action.m_WantedWeapon;
			if(Fires && Tick >= FireOnTick)
			{
				Step.m_Fire = Action.m_Fire;
				if(Tick == FireOnTick)
				{
					Step.m_TargetX = Action.m_TargetX;
					Step.m_TargetY = Action.m_TargetY;
				}
			}
			if(Tick >= Horizon - 4)
				Step.m_Direction = 0;
		}
		if(!Sim.Step(&Step) || Sim.Dead() || Sim.Frozen())
			return -std::numeric_limits<float>::infinity();

		if(!StartedHoldingTarget && Sim.Char()->Core()->HookedPlayer() == TargetId)
			GrabbedTarget = true;

		auto *pEnemy = Sim.Char()->GameWorld()->GetCharacterById(TargetId);
		if(!pEnemy || DeathTile(Sim.Collision(), pEnemy->m_Pos) || pEnemy->GameLayerClipped(pEnemy->m_Pos))
		{
			EnemyDied = true;
			break;
		}
		EndEnemyPos = pEnemy->m_Pos;
		EndEnemyVel = pEnemy->Core()->m_Vel;
		const bool InFrz = FreezeTile(Sim.Collision(), EndEnemyPos);
		EndEnemyFrozen = pEnemy->m_FreezeTime > 0 || pEnemy->Core()->m_DeepFrozen || InFrz;
		if(pEnemy->Core()->m_DeepFrozen)
			EnemyDeepFrozen = true;
		if(StartedFrozen && !EndEnemyFrozen)
			WokeEnemy = true;
		if(EndEnemyFrozen)
			++EnemyFreezeTicks;
		if(EndEnemyFrozen && InFrz)
			++EnemyTrapTicks;
		EndEnemyGroundedInFreeze = EndEnemyFrozen && InFrz && pEnemy->IsGrounded();
		if(HasPush)
			PeakPushSpeed = std::max(PeakPushSpeed, dot(EndEnemyVel, UnitPush));
	}

	*pSelfSafe = true;
	float Score = 0.0f;
	if(EnemyDied)
		Score += 100000.0f;
	if(EnemyDeepFrozen)
		Score += 60000.0f;
	if(WokeEnemy)
		Score -= 50000.0f;
	if(EndEnemyFrozen)
		Score += 12000.0f;
	if(EndEnemyFrozen && FreezeTile(Sim.Collision(), EndEnemyPos))
		Score += 28000.0f;
	if(EndEnemyGroundedInFreeze)
		Score += 18000.0f;
	Score += EnemyFreezeTicks * 180.0f + EnemyTrapTicks * 350.0f;
	if(GrabbedTarget)
		Score += 1400.0f;
	if(StartedHookedByOther && !Sim.IsHookedByOther())
		Score += 2200.0f;
	if(HasPush)
	{
		const float EndPush = dot(EndEnemyVel, UnitPush);
		Score += PeakPushSpeed * 180.0f + EndPush * 240.0f;
	}
	if(HasGrave)
	{
		const float EndDist = distance(EndEnemyPos, GravePos);
		Score += (StartGraveDist - EndDist) * 40.0f;
	}
	if(pThreat != nullptr && ThreatWeight > 0.0f && Sim.Alive())
	{
		const vec2 EndSelf = Sim.Char()->m_Pos;
		const float EndExposure = pThreat->Exposure(EndSelf);
		const float EndPinch = pThreat->PinchExposure(EndSelf, 440.0f);
		Score -= EndExposure * ThreatWeight + EndPinch * ThreatWeight * 1.35f;
	}
	// Small cost for spending grenade's 25-tick shared reload unless it clearly helps.
	if(Fires && Action.m_WantedWeapon == WEAPON_GRENADE + 1)
		Score -= 140.0f;
	return Score;
}

} // namespace null_combat_ho

#endif
