// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "threat.h"
#include "hands_off.h"

#include <base/math.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <cmath>

namespace {

// Half a tile. A ray sampled coarser than this can pass clean between two tiles
// and report open ground through a wall of freeze, which is the one error worth
// spending arithmetic to avoid: it is the error that says a place is safe.
constexpr float STEP = 14.0f;

// How fast a grenade travels, per tick. The tuning is in units per second and
// there are fifty ticks in one, so the shell that decides whether there is time
// to think covers twenty units between two of them.
constexpr float SHELL_SPEED = 20.0f;

// How fast a hook is fired, per tick, from the same place.
constexpr float ROPE_SPEED = 80.0f;

// The spread of places somebody can put a shell so that the blast still catches
// us, in degrees. They choose where it lands, and one put down a little to the
// side pushes at an angle to the line between the two tees - which is exactly
// what anybody who has done this before does.
constexpr float SPREAD = 70.0f;
constexpr int RAYS = 3;

// How fast a tee walks on the ground, per tick. Only ever used for somebody we
// are already fighting: it is what turns "they are twelve tiles away" into a
// number of ticks rather than into a promise.
constexpr float WALK = 10.0f;

/**
 * How much of a danger is left once there is time to answer it.
 *
 * Linear, and to zero exactly at the window rather than asymptotically, because
 * the window is not a preference - it is where god mode's own reaction begins.
 * Past it there is a mechanism whose entire job is this, and a second opinion
 * priced on top of it is the same danger paid for twice.
 */
float Imminence(int Delay, int Window)
{
	if(Delay < 0 || Window <= 0)
		return 0.0f;
	return std::clamp(1.0f - (float)Delay / (float)Window, 0.0f, 1.0f);
}

/**
 * How little room is left, once a push has started.
 *
 * Squared on purpose, and the shape is the anti-cowardice half of this file.
 * Freeze at a third of the throw is not a third of the danger: there is most of a
 * shove between us and it, which is ticks, which is what a rescue is made of.
 * What actually kills is the tile that is already there, so the curve is nearly
 * flat far out and steep close in.
 */
float Tightness(float Room, float Throw)
{
	if(Throw <= 0.0f)
		return 0.0f;
	const float Left = 1.0f - std::clamp(Room / Throw, 0.0f, 1.0f);
	return Left * Left;
}

} // namespace

bool CNullThreat::Deadly(const CCollision *pCollision, vec2 At)
{
	if(pCollision == nullptr)
		return false;
	const int Index = pCollision->GetPureMapIndex(At);
	const int Tile = pCollision->GetTileIndex(Index);
	const int Front = pCollision->GetFrontTileIndex(Index);
	return Tile == TILE_FREEZE || Front == TILE_FREEZE ||
	       Tile == TILE_DFREEZE || Front == TILE_DFREEZE ||
	       Tile == TILE_DEATH || Front == TILE_DEATH;
}

float CNullThreat::Room(vec2 From, vec2 Dir, float Max) const
{
	if(m_pCollision == nullptr || Max <= 0.0f)
		return Max;
	const float Span = length(Dir);
	if(Span < 0.001f)
		return Max;
	const vec2 Along = Dir / Span;

	for(float At = STEP; At <= Max; At += STEP)
	{
		const vec2 Point = From + Along * At;

		// A wall ends the push rather than continuing it. Whatever is behind one is
		// not on the far side of anything, and calling it dangerous is how a tee
		// ends up refusing to stand in the safest corner on the map.
		if(m_pCollision->CheckPoint(Point))
			return Max;

		if(Deadly(m_pCollision, Point))
			return At;
	}
	return Max;
}

void CNullThreat::Survey(CGameClient *pClient, const CCollision *pCollision, int SelfId, int Engaged,
	float Range, int Window, float Throw, bool AccountLatency, int UncertaintyTicks)
{
	m_Num = 0;
	m_pCollision = pCollision;
	m_Range = Range;
	m_Window = std::clamp(Window, 0, (int)LOOKAHEAD);
	m_Throw = Throw;

	if(pClient == nullptr || pCollision == nullptr || SelfId < 0 || SelfId >= MAX_CLIENTS)
		return;

	CCharacter *pSelf = pClient->m_PredictedWorld.GetCharacterById(SelfId);
	m_SelfRadius = pSelf != nullptr ? pSelf->GetProximityRadius() : 28.0f;
	m_IsDDRace = pClient->m_PredictedWorld.m_WorldConfig.m_IsDDRace;
	m_LaserReach = 800.0f;
	if(pSelf != nullptr)
	{
		const CTuningParams *pTuning = pSelf->GetTuning(pSelf->GetOverriddenTuneZone());
		m_HookLength = pTuning->m_HookLength;
		m_Gravity = pTuning->m_Gravity;
		m_LaserReach = pTuning->m_LaserReach;
	}
	const vec2 Ours = pSelf ? pSelf->m_Pos : pClient->m_aClients[SelfId].m_RenderPos;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == SelfId || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;

		CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		const vec2 At = pOther ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
		if(distance(At, Ours) > Range)
			continue;

		// An idle player threatens nobody, so it need not be walked forward or priced -
		// unless it is the one we are fighting, which is watched whatever its idle timer
		// says. A shell it already threw is a live entity handled elsewhere, and the moment
		// it moves it is live here again.
		if(i != Engaged && pClient->m_NullAfk.IsAfk(i))
			continue;

		CFoe Foe;
		const auto *pOurs = pClient->m_Snap.m_apPlayerInfos[SelfId];
		const auto *pTheirs = pClient->m_Snap.m_apPlayerInfos[i];
		const int OwnPing = pOurs ? pOurs->m_Latency : 0;
		const int TheirPing = pTheirs ? pTheirs->m_Latency : OwnPing;
		const int Extra = AccountLatency ? std::min(24, (pOurs ? null_hands_off::BlindWindowTicks(OwnPing, TheirPing, pClient->Client()->GameTickSpeed()) : 0) + std::clamp(UncertaintyTicks, 0, 10)) : 0;
		Foe.m_LowPing = AccountLatency && pOurs != nullptr && null_hands_off::IsLowPingThreat(OwnPing, TheirPing);
		Foe.m_Window = std::min((int)LOOKAHEAD, m_Window + Extra);
		Foe.m_Throw = m_Throw + Extra * 9.0f + (Foe.m_LowPing ? 24.0f : 0.0f);
		Foe.m_Id = i;
		Foe.m_Pos = At;
		Foe.m_Engaged = i == Engaged;
		Foe.m_Reach = 28.0f * 1.25f + m_SelfRadius;

		if(pOther != nullptr)
		{
			// A frozen tee has no input at all, so it is nobody's threat whatever it
			// is carrying. Read rather than assumed, exactly the way the simulation
			// reads it - the two have to agree about who is dangerous, or this will
			// refuse ground god mode is perfectly happy with.
			if(pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen)
				continue;

			Foe.m_Vel = pOther->Core()->m_Vel;
			// Against a low-ping opponent, enlarge effective contact reach to reflect
			// steps they can take on the server before our client sees the motion.
			Foe.m_Reach = pOther->GetProximityRadius() * 1.25f + m_SelfRadius + (Foe.m_LowPing ? 14.0f : 0.0f);
			Foe.m_Holding = pOther->Core()->HookedPlayer() == SelfId;
			Foe.m_HookBusy = pOther->Core()->m_HookState != HOOK_IDLE && !Foe.m_Holding;

			// Whose hammer counts, and the rule is the one the simulation already
			// settled on with one addition. Somebody whose rope is in us counts
			// whatever is in their hand, because the rope is how a swing gets lined
			// up. Anybody else has to have it out - except at contact range, where
			// the switch costs one tick and anybody meaning to use it has made it
			// already.
			const bool InHand = pOther->GetActiveWeapon() == WEAPON_HAMMER;
			const bool Touching = distance(At, Ours) <= Foe.m_Reach * (Foe.m_LowPing ? 2.6f : 2.0f);
			Foe.m_Hammer = !pOther->Core()->m_HammerHitDisabled &&
				       (InHand || Foe.m_Holding || Touching);

			const bool HasGrenadeReady = pOther->GetActiveWeapon() == WEAPON_GRENADE &&
					pOther->GetWeaponAmmo(WEAPON_GRENADE) != 0;
			const bool EngagedOwnsGrenade = AccountLatency && (Foe.m_Engaged || Foe.m_LowPing) &&
					pOther->GetWeaponGot(WEAPON_GRENADE) && pOther->GetWeaponAmmo(WEAPON_GRENADE) != 0;
			Foe.m_Grenade = HasGrenadeReady || EngagedOwnsGrenade;

			const bool HasShotgunReady = m_IsDDRace && !pOther->ShotgunHitDisabled() &&
					pOther->GetActiveWeapon() == WEAPON_SHOTGUN &&
					pOther->GetWeaponAmmo(WEAPON_SHOTGUN) != 0;
			Foe.m_Shotgun = HasShotgunReady;
		}
		else
		{
			// Outside the predicted world there is a snapshot and nothing else. It
			// carries a velocity and a weapon and no core at all, so what can be
			// answered is answered and the rest is left alone rather than invented.
			const CNetObj_Character &Cur = pClient->m_Snap.m_aCharacters[i].m_Cur;
			Foe.m_Vel = vec2(Cur.m_VelX / 256.0f, Cur.m_VelY / 256.0f);
			Foe.m_Hammer = Cur.m_Weapon == WEAPON_HAMMER;
			Foe.m_Grenade = Cur.m_Weapon == WEAPON_GRENADE;
			Foe.m_Shotgun = m_IsDDRace && Cur.m_Weapon == WEAPON_SHOTGUN;
		}

		// And where their own momentum takes them, walked forward once here rather
		// than again for every spot being compared.
		//
		// Integrated rather than extrapolated in a line, and the split in how is the
		// honest part: what a player CONTROLS is assumed to continue and what they do
		// not is simulated. Horizontal speed is a choice, so it is carried; gravity
		// is not, so it is applied; and it stops at the first wall, because a wall is
		// the one thing that makes an approach not an approach.
		{
			vec2 Walk = Foe.m_Pos;
			vec2 Vel = Foe.m_Vel;
			for(int Tick = 0; Tick < Foe.m_Window; Tick++)
			{
				Vel.y += m_Gravity;
				const vec2 Next = Walk + Vel;
				if(pCollision->IntersectLine(Walk, Next, nullptr, nullptr) != 0)
					break;
				Walk = Next;
				Foe.m_aWalk[Foe.m_Walked++] = Walk;
			}
		}

		m_aFoes[m_Num++] = Foe;
	}
}

int CNullThreat::Closes(const CFoe &Foe, vec2 Where, float Reach, int Window, vec2 *pAt) const
{
	*pAt = Foe.m_Pos;
	const float Gap = distance(Foe.m_Pos, Where);
	if(Gap <= Reach)
		return 0;
	if(Window <= 0)
		return -1;

	// Their own momentum first, read off the walk taken in Survey.
	for(int Tick = 0; Tick < Foe.m_Walked && Tick < Window; Tick++)
	{
		if(distance(Foe.m_aWalk[Tick], Where) <= Reach)
		{
			*pAt = Foe.m_aWalk[Tick];
			return Tick + 1;
		}
	}

	// And then the walk they have not started yet, for the one person it is honest
	// about. A stranger who might sprint at us makes every spot on the map fatal,
	// and a controller that believes that stops playing. Somebody we are in a fight
	// with is going to close, and pretending otherwise is how a bot ends up standing
	// exactly one step outside somebody's reach with its back to freeze.
	//
	// The arithmetic before the line trace, and the order is worth keeping: most
	// candidates fail on the distance, and tracing a line to each of three dozen of
	// them before finding that out is the expensive way to learn nothing.
	if(!Foe.m_Engaged)
		return -1;

	const int Ticks = (int)((Gap - Reach) / WALK);
	if(Ticks > Window)
		return -1;

	// Only along a line they can actually take. Going round costs time this is not
	// able to count, and a threat that has to go round is not a sudden one.
	if(m_pCollision->IntersectLine(Foe.m_Pos, Where, nullptr, nullptr) != 0)
		return -1;

	*pAt = Foe.m_Pos + normalize(Where - Foe.m_Pos) * (Gap - Reach);
	return Ticks;
}

float CNullThreat::Hammer(const CFoe &Foe, vec2 Where, int Window, float Throw) const
{
	if(!Foe.m_Hammer)
		return 0.0f;

	vec2 From;
	const int Delay = Closes(Foe, Where, Foe.m_Reach, Window, &From);
	if(Delay < 0)
		return 0.0f;

	// Where a swing sends us, out of the engine rather than out of taste. The force
	// is normalize(us - them) plus a bias upward that is longer than the unit
	// direction - which is why nobody can be hammered downward, and why the tile
	// that matters is nearly always the one above and behind.
	vec2 Dir = Where - From;
	const float Span = length(Dir);
	Dir = Span > 0.001f ? Dir / Span : vec2(0.0f, -1.0f);
	const vec2 Impulse = normalize(Dir + vec2(0.0f, -1.1f));

	return Imminence(Delay, Window) * Tightness(Room(Where, Impulse, Throw), Throw);
}

float CNullThreat::Rocket(const CFoe &Foe, vec2 Where, int Window, float Throw) const
{
	if(!Foe.m_Grenade)
		return 0.0f;

	const vec2 Away = Where - Foe.m_Pos;
	const float Gap = length(Away);
	if(Gap < 0.001f)
		return 1.0f;

	const float Sudden = Imminence((int)(Gap / SHELL_SPEED), Window);
	if(Sudden <= 0.0f)
		return 0.0f;

	const float Facing = std::atan2(Away.y, Away.x);
	const float Half = SPREAD * 0.5f * pi / 180.0f;
	float Worst = 0.0f;
	for(int r = 0; r < RAYS; r++)
	{
		const float Offset = RAYS > 1 ? (-Half + 2.0f * Half * r / (RAYS - 1)) : 0.0f;
		const vec2 Dir(std::cos(Facing + Offset), std::sin(Facing + Offset));
		Worst = std::max(Worst, Tightness(Room(Where, Dir, Throw), Throw));
	}
	if(Worst <= 0.0f)
		return 0.0f;

	// A shell can be arced over things, and an arced one is not the case this is
	// about: the arc IS the time. What has no answer is the one fired straight at
	// somebody standing in the open a few tiles away, and that one needs the line.
	//
	// Asked last on purpose. It is the only expensive question here and the tiles
	// above have already thrown out most of the map: with nothing behind us to be
	// pushed into, whether they can see us does not matter.
	if(m_pCollision->IntersectLine(Foe.m_Pos, Where, nullptr, nullptr) != 0)
		return 0.0f;

	return Sudden * Worst;
}

float CNullThreat::Hook(const CFoe &Foe, vec2 Where, int Window, float Throw) const
{
	const vec2 Pull = Foe.m_Pos - Where;
	const float Gap = length(Pull);
	if(Gap < 0.001f || Gap > m_HookLength)
		return 0.0f;

	// Already in us is not a delay at all - it is happening. Otherwise the rope has
	// to fly, and one that has to be let go of first has to do that as well.
	const int Delay = Foe.m_Holding ? 0 : (int)(Gap / ROPE_SPEED) + (Foe.m_HookBusy ? 2 : 0);
	const float Sudden = Imminence(Delay, Window);
	if(Sudden <= 0.0f)
		return 0.0f;

	// The drag pulls us at them, and it pulls hard: the hooked player takes six
	// times what the holder does, every tick, for as long as it is held. So the
	// tile that matters is the one on the line between us and them - and that is
	// the case which has nothing at all to do with where the freeze is relative to
	// the floor, which is why a controller looking only at its own footing cannot
	// see it.
	//
	// Never further than they are: a rope cannot drag anybody past its own anchor.
	const float Farthest = std::min(Throw, Gap);
	const float Tight = Tightness(Room(Where, Pull / Gap, Farthest), Farthest);
	if(Tight <= 0.0f)
		return 0.0f;

	// A rope stops at the first thing it touches, so one thrown through a wall is
	// one stuck in the wall. No line, no drag - and asked here rather than at the
	// top for the reason the blast asks it last: it is the expensive question, and
	// the tiles have already answered most of them.
	if(m_pCollision->IntersectLine(Where, Foe.m_Pos, nullptr, nullptr) != 0)
		return 0.0f;

	return Sudden * Tight;
}

float CNullThreat::Shotgun(const CFoe &Foe, vec2 Where, int Window, float Throw) const
{
	if(!Foe.m_Shotgun || !m_IsDDRace)
		return 0.0f;

	const vec2 Pull = Foe.m_Pos - Where;
	const float Gap = length(Pull);
	if(Gap < 0.001f || Gap > m_LaserReach)
		return 0.0f;

	// A DDRace shotgun beam is hitscan (0 travel ticks) and yanks us toward the shooter.
	const float Farthest = std::min(Throw * 0.9f, Gap);
	const float Tight = Tightness(Room(Where, Pull / Gap, Farthest), Farthest);
	if(Tight <= 0.0f)
		return 0.0f;

	if(m_pCollision->IntersectLine(Where, Foe.m_Pos, nullptr, nullptr) != 0)
		return 0.0f;

	return Imminence(0, Window) * Tight * 0.85f;
}

int CNullThreat::NearbyCount(vec2 Where, float Range) const
{
	int Count = 0;
	for(int i = 0; i < m_Num; ++i)
		if(distance(m_aFoes[i].m_Pos, Where) <= Range)
			++Count;
	return Count;
}

float CNullThreat::PinchExposure(vec2 Where, float Range) const
{
	if(m_Num < 2 || m_pCollision == nullptr)
		return 0.0f;
	vec2 aDirs[12];
	float aClose[12];
	int N = 0;
	for(int i = 0; i < m_Num && N < 12; ++i)
	{
		const vec2 D = m_aFoes[i].m_Pos - Where;
		const float Dist = length(D);
		if(Dist < 1.0f || Dist > Range)
			continue;
		if(m_pCollision->IntersectLine(Where, m_aFoes[i].m_Pos, nullptr, nullptr) != 0)
			continue;
		aDirs[N] = D / Dist;
		aClose[N] = 1.0f - std::clamp(Dist / Range, 0.0f, 1.0f);
		++N;
	}
	if(N < 2)
		return 0.0f;
	float Worst = 0.0f;
	for(int a = 0; a < N; ++a)
	{
		for(int b = a + 1; b < N; ++b)
		{
			// Opposite-side enemies (dot < 0) form a lethal crossfire/pinch.
			const float Opp = std::clamp((-dot(aDirs[a], aDirs[b]) + 0.15f) / 1.15f, 0.0f, 1.0f);
			const float Strength = Opp * (0.4f + 0.6f * std::min(aClose[a], aClose[b]));
			Worst = std::max(Worst, Strength);
		}
	}
	return std::clamp(Worst, 0.0f, 1.0f);
}

float CNullThreat::Exposure(vec2 Where) const
{
	if(m_pCollision == nullptr || m_Num == 0)
		return 0.0f;

	float Worst = 0.0f;
	float Rest = 0.0f;
	for(int i = 0; i < m_Num; i++)
	{
		const CFoe &Foe = m_aFoes[i];

		// The cheap gate first. Almost everybody on the map fails it, and everything
		// past it walks rays over the tile grid.
		if(distance(Foe.m_Pos, Where) > m_Range)
			continue;

		float Danger = Hammer(Foe, Where, Foe.m_Window, Foe.m_Throw);
		if(Danger < 1.0f)
			Danger = std::max(Danger, Hook(Foe, Where, Foe.m_Window, Foe.m_Throw));
		if(Danger < 1.0f)
			Danger = std::max(Danger, Rocket(Foe, Where, Foe.m_Window, Foe.m_Throw));
		if(Danger < 1.0f)
			Danger = std::max(Danger, Shotgun(Foe, Where, Foe.m_Window, Foe.m_Throw));

		if(Danger > Worst)
		{
			Rest += Worst;
			Worst = Danger;
		}
		else
		{
			Rest += Danger;
		}
	}

	return std::clamp(Worst + Rest * 0.5f, 0.0f, 1.0f);
}
