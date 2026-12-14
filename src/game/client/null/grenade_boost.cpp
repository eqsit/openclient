#include "combat.h"
#include "authorized_input.h"
#include "parallel.h"

#include <base/str.h>
#include <engine/map.h>

#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>
#include <game/client/avoid/simulation.h>
#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>

#if defined(__linux__) && !defined(__ANDROID__)
#include <sched.h>
#endif

namespace
{
using CClock = std::chrono::steady_clock;
constexpr int MAX_FLIGHT = 8;
constexpr int LEAD_TICKS = 5;
constexpr int EVALUATE = 12;
constexpr int GUARD_TICKS = 20;
constexpr int TIMING_WINDOW = 3;
static_assert(MAX_FLIGHT + TIMING_WINDOW <= EVALUATE);
constexpr int SAFE_GAP = 8;
constexpr int MAX_PLAN = 40;
constexpr int FINALISTS = 4;

// Per search, not per map: a switch, a tile change or a new prediction
// must never reuse old geometry. Only solidity is cached, never player hits.
struct CBoostSolids
{
	static constexpr int RADIUS = 12;
	static constexpr int WIDTH = RADIUS * 2 + 1;
	const CCollision &m_Map;
	int m_X, m_Y;
	unsigned char m_aCells[WIDTH * WIDTH]{};

	bool Solid(int X, int Y)
	{
		const int Dx = X - m_X + RADIUS, Dy = Y - m_Y + RADIUS;
		if(Dx < 0 || Dy < 0 || Dx >= WIDTH || Dy >= WIDTH)
			return m_Map.CheckPoint(X * 32 + 16, Y * 32 + 16);
		auto &Cell = m_aCells[Dy * WIDTH + Dx];
		if(!Cell)
			Cell = m_Map.CheckPoint(X * 32 + 16, Y * 32 + 16) ? 2 : 1;
		return Cell == 2;
	}

	bool Empty(vec2 A, vec2 B)
	{
		// Enclose every sample of IntersectLine, including rounding at a
		// tile boundary. Unusual tunes and map edges take the exact path.
		const int Left = (round_to_int(std::min(A.x, B.x)) - 1) / 32;
		const int Right = (round_to_int(std::max(A.x, B.x)) + 1) / 32;
		const int Top = (round_to_int(std::min(A.y, B.y)) - 1) / 32;
		const int Bottom = (round_to_int(std::max(A.y, B.y)) + 1) / 32;
		if(Left < 0 || Top < 0 || Right >= m_Map.GetWidth() || Bottom >= m_Map.GetHeight() ||
			Right - Left > 2 || Bottom - Top > 2)
			return false;
		for(int y = Top; y <= Bottom; ++y)
			for(int x = Left; x <= Right; ++x)
				if(Solid(x, y))
					return false;
		return true;
	}
};

// Cull open air before copying a world. Use the same muzzle offset, tune
// zone and discrete projectile segments as prediction. A ray alone never
// authorizes a shot — the rollout must still observe the actual self-hit.
int SurfaceTick(CGameWorld &Source, const CCharacter &Self, vec2 Aim, vec2 &Hit, CBoostSolids *pSolids)
{
	const auto &Map = *Source.Collision();
	const vec2 Start = Self.m_Pos + Aim * (Self.GetProximityRadius() * 0.75f);
	const int Zone = Source.m_WorldConfig.m_UseTuneZones ? Map.IsTune(Map.GetMapIndex(Start)) : 0;
	const auto &Tune = *Source.GetTuning(Zone);
	vec2 From = Start;
	for(int Tick = 1; Tick <= MAX_FLIGHT; ++Tick)
	{
		const vec2 To = CalcPos(Start, Aim, Tune.m_GrenadeCurvature, Tune.m_GrenadeSpeed, (float)Tick / Source.GameTickSpeed());
		if((!pSolids || !pSolids->Empty(From, To)) && Map.IntersectLine(From, To, &Hit, nullptr))
			return Tick;
		From = To;
	}
	return 0;
}

bool Frozen(const CCharacter &Self)
{
	return Self.m_FreezeTime > 0 || Self.Core()->m_DeepFrozen || Self.Core()->m_LiveFrozen;
}

bool Unsafe(CGameWorld &World, CCharacter &Self, vec2 From, int *pClearance = nullptr, bool *pFreeze = nullptr, const vec2 *pEnd = nullptr)
{
	const CCollision &Map = *World.Collision();
	const vec2 To = pEnd ? *pEnd : Self.m_Pos;
	if(Self.GameLayerClipped(To) || Self.Core()->m_DeepFrozen || Self.Core()->m_LiveFrozen)
		return true;
	const auto Hazard = [](int Tile) {
		return Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Tile == TILE_LFREEZE || Tile == TILE_DEATH;
	};
	const auto Blocked = [&](int Index) {
		if(Hazard(Map.GetTileIndex(Index)) || Hazard(Map.GetFrontTileIndex(Index)) ||
			Map.IsTeleport(Index) || Map.IsEvilTeleport(Index) || Map.IsCheckTeleport(Index) || Map.IsCheckEvilTeleport(Index))
			return true;
		if(!Hazard(Map.GetSwitchType(Index)))
			return false;
		const int Number = Map.GetSwitchNumber(Index);
		const int Team = Self.Team();
		return !Number || (Team >= 0 && Team < MAX_CLIENTS && Number > 0 &&
			Number < (int)World.ReadSwitchers().size() && World.ReadSwitchers()[Number].m_aStatus[Team]);
	};
	const int End = Map.GetPureMapIndex(To);
	if(Blocked(End) || Frozen(Self))
	{
		const int Tile = Map.GetTileIndex(End);
		const int Front = Map.GetFrontTileIndex(End);
		if(pFreeze && (Tile == TILE_FREEZE || Front == TILE_FREEZE) &&
			(Tile == TILE_FREEZE || !Hazard(Tile)) && (Front == TILE_FREEZE || !Hazard(Front)))
			*pFreeze = true;
		return true;
	}
	// Include diagonal neighbors and the part between endpoints. A center
	// crossing alone misses near-grazes when a player or input moves one tick.
	if(pClearance && *pClearance > 0)
	{
		const int Width = Map.GetWidth();
		const int Height = Map.GetHeight();
		const int Steps = From == To ? 0 : 1 + (int)(distance(From, To) / 6.0f);
		for(int n = 0; n <= Steps; ++n)
		{
			const vec2 P = Steps ? mix(From, To, (float)n / Steps) : From;
			const int Cell = Map.GetPureMapIndex(P);
			const int X = Cell % Width;
			const int Y = Cell / Width;
			const int Dx = round_to_int(P.x) - (X * 32 + 16);
			const int Dy = round_to_int(P.y) - (Y * 32 + 16);
			const int Sx = Dx < 0 ? -1 : 1;
			const int Sy = Dy < 0 ? -1 : 1;
			const int GapX = std::max(0, 16 - std::abs(Dx));
			const int GapY = std::max(0, 16 - std::abs(Dy));
			const bool CheckX = GapX < *pClearance && X + Sx >= 0 && X + Sx < Width;
			const bool CheckY = GapY < *pClearance && Y + Sy >= 0 && Y + Sy < Height;
			if(CheckX && Blocked(Cell + Sx))
				*pClearance = GapX;
			if(CheckY && GapY < *pClearance && Blocked(Cell + Sy * Width))
				*pClearance = GapY;
			if(CheckX && CheckY && std::max(GapX, GapY) < *pClearance && Blocked(Cell + Sx + Sy * Width))
				*pClearance = std::max(GapX, GapY);
		}
	}
	// Check the tiles crossed between ticks, including a fast diagonal
	// crossing where neither endpoint is frozen.
	const int Start = Map.GetPureMapIndex(From);
	// Orthogonal neighbors have no intervening cell. The destination
	// was checked above; keep the exact one-unit sweep on diagonals.
	const int Width = Map.GetWidth();
	const int Span = std::abs(End - Start);
	if(Span && Span != Width && !(Span == 1 && Start / Width == End / Width))
	{
		// GetMapIndices omits plain death tiles. Walk only distinct
		// cells along the same one-unit sweep as DDNet's tile handling.
		const float Distance = distance(From, To);
		int Last = Start;
		for(int i = 1; i < Distance; ++i)
		{
			const int Index = Map.GetPureMapIndex(mix(From, To, i / Distance));
			if(Index != Last && Blocked(Index))
				return true;
			Last = Index;
		}
	}
	const float Radius = Self.GetProximityRadius() / 3.0f;
	// The grid clamps each axis independently. Opposite corners give
	// the other two by row offset. Do not query the same tile four times.
	const int TL = Map.GetPureMapIndex(To - vec2(Radius, Radius));
	const int BR = Map.GetPureMapIndex(To + vec2(Radius, Radius));
	const auto Death = [&](int Index) {
		return Index != End && (Map.GetTileIndex(Index) == TILE_DEATH || Map.GetFrontTileIndex(Index) == TILE_DEATH);
	};
	if(TL == BR)
		return false;
	if(Death(TL) || Death(BR))
		return true;
	const int Rows = (BR / Width - TL / Width) * Width;
	return Rows && TL + Rows != BR && (Death(TL + Rows) || Death(BR - Rows));
}

struct CBoostSearch
{
	CGameWorld &m_Source;
	CCollision &m_Map;
	const int m_Local;
	const int m_Side;
	const int m_Horizon;
	const CClock::time_point m_Deadline;
	CNetObj_PlayerInput m_Held;
	CNullMotion m_Motion;
	std::array<CNetObj_PlayerInput, MAX_PLAN> m_aPlan{};
	int m_Count = 0;
	CGameWorld m_World;
	CClientMask m_Protected{};
	std::array<vec2, EVALUATE> m_aCoast{};
	std::array<vec2, EVALUATE> m_aPosition{};
	CClientMask m_Contacts{};
	int m_Direct = -1;
	int m_ExpectedContact = -1;
	int m_ReleaseAfter = 0;
	int m_React = 0;
	int m_Recovery = 0;
	bool m_AirRecovery = false;
	bool m_CanManeuver = false;
	bool m_WallSwing = false;
	bool m_NoSuper = false;
	int m_FirstRisk = 0;
	int m_Tight = 0;
	int m_NoGain = 0;
	vec2 m_After{};
	float m_CoastTravel = 0.0f;
	bool m_CoastSafe = true;
	float m_Best = 0.0f;
	float m_UpperScore = 0.0f;
	bool m_Pruned = false;
	const std::atomic<float> *m_pBound = nullptr;
	const std::atomic<float> *m_pTailBound = nullptr;
	const std::atomic<bool> *m_pGuardFailed = nullptr;
	bool m_TailPruned = false;
	int m_Clearance = 12;
	float m_Gain = 0;
	float m_MinGain = 0;
	int m_Impact = 0;
	int m_Unsafe = 0;
	int m_Blocked = 0;
	std::array<vec2, GUARD_TICKS> m_aPath{};

	enum class ECheck
	{
		NORMAL,
		RELEASE,
		BRAKE,
		LATE,
		HOLD_WALL,
	};

	// Compare with the same movement without a shot. A rescue may already
	// have an excellent angle, so score the unchanged packet first as well.
	bool Trial(CNetObj_PlayerInput Input, bool Coast, bool Original, ECheck Check = ECheck::NORMAL, int RecoverAt = 0, bool InAir = false, int LateTicks = 1)
	{
		if(CClock::now() >= m_Deadline)
			return false;
		const int Delay = Check == ECheck::LATE ? LateTicks : 0;
		CGameWorld::CWeaponHitProbe Hits{m_Local, WEAPON_GRENADE, m_Source.GameTick() + Delay, {}};
		m_World.CopyWorldIsolated(&m_Source, true);
		m_World.m_Core.m_NullNoSuper = m_NoSuper;
		m_World.RebindCollision(&m_Map);
		auto &Config = m_World.m_WorldConfig;
		Config.m_PredictWeapons = Config.m_PredictTiles = Config.m_PredictDDRace = true;
		Config.m_NullPrediction = m_World.m_Core.m_IsNullPrediction = true;
		Config.m_KrxPrediction = Config.m_PredictEvents = false;
		Config.m_PredictFreeze = std::max(1, Config.m_PredictFreeze);
		m_World.m_pWeaponHitProbe = Coast ? nullptr : &Hits;
		struct CReset
		{
			CGameWorld &m_World;
			CCollision &m_Map;
			int m_Mark;
			~CReset()
			{
				m_World.m_pWeaponHitProbe = nullptr;
				m_Map.RewindJournalTo(m_Mark);
			}
		} Reset{m_World, m_Map, m_Map.JournalTileMark()};

		auto *pSelf = m_World.GetCharacterById(m_Local);
		if(!pSelf)
			return false;
		auto Motion = m_Motion;
		auto Sample = Input;
		m_Direct = -1;
		const int Attack = pSelf->GetAttackTick();
		const float Start = pSelf->m_Pos.x;
		float Gain = 0.0f;
		float Score = 0.0f;
		int Impact = -1;
		const bool Guard = Check != ECheck::NORMAL;
		// Test a continued grip through the launch and the initial arc even
		// when Avoid can release later. Never assume a release on the shot.
		const int Limit = Coast || Check == ECheck::HOLD_WALL ? EVALUATE : Guard ? GUARD_TICKS : m_Horizon;
		bool Landed = false;
		int Ready = 0;
		int Settled = 0;
		bool Jumped = false;
		bool Pulling = false;
		bool Escaped = false;
		int EdgeTicks = 0;
		const vec2 InitialVelocity = pSelf->Core()->m_Vel;
		const float VerticalWeight = std::clamp(std::abs(InitialVelocity.y) / 18.0f, 0.0f, 1.0f);
		const float HorizontalWeight = std::clamp(InitialVelocity.x * m_Side / 20.0f, -1.0f, 1.0f);
		for(int Step = 0; Step < Limit; ++Step)
		{
			if((Step & 3) == 3)
			{
				if(CClock::now() >= m_Deadline || (m_pGuardFailed && m_pGuardFailed->load(std::memory_order_relaxed)))
					return false;
				// Another lane may have finished while this rollout was in
				// flight. From tick 12 on, clearance and edge penalties can
				// only get worse. Keep ties and defer losers for guard retries.
				if(m_pTailBound && !Guard && Step >= EVALUATE && m_UpperScore <= m_pTailBound->load(std::memory_order_relaxed))
				{
					m_TailPruned = m_Pruned = true;
					return false;
				}
			}
			if(Step < Delay)
				Sample = m_Held;
			else if(Step == Delay)
				Sample = Input;
			else
			{
				const int Age = Step - Delay;
				if(!Coast && Age == m_ReleaseAfter && (Sample.m_Fire & 1))
					Sample.m_Fire = (Sample.m_Fire + 1) & INPUT_STATE_MASK;
				const auto &Next = Age <= m_Count ? m_aPlan[Age - 1] : m_Held;
				Sample.m_Direction = Next.m_Direction;
				Sample.m_Jump = Next.m_Jump;
				Sample.m_Hook = Next.m_Hook;
				Sample.m_TargetX = Next.m_TargetX;
				Sample.m_TargetY = Next.m_TargetY;
				if(Age > m_Count && Motion.Active())
					Motion.Advance(m_World, *pSelf, Sample);
				if(Check == ECheck::RELEASE)
					Sample.m_Direction = 0;
				else if(Check == ECheck::BRAKE && Age <= 4)
					Sample.m_Direction = -m_Side;
			}
			// Check an existing wall grip through the launch and the pull.
			// A swing can be released independently of the direction keys.
			if(m_WallSwing && Check != ECheck::HOLD_WALL && Step >= Delay + (Check == ECheck::BRAKE ? 6 : Check == ECheck::RELEASE ? 3 : LEAD_TICKS))
				Sample.m_Hook = 0;
			if(InAir && Step >= RecoverAt)
			{
				// A free-fall forecast is not conclusive in Gores. Probe a
				// recoverable arc in the same world using available inputs.
				// These inputs are never sent or reserved for a future tick.
				const auto *pCore = pSelf->Core();
				const float Vy = pCore->m_Vel.y;
				Sample.m_Jump = Sample.m_Hook = 0;
				const float Vx = pCore->m_Vel.x;
				Sample.m_Direction = std::abs(Vx) < 2.0f ? 0 : Vx > 0 ? -1 : 1;
				if(!Jumped && Vy > 2.0f && !(pCore->m_Jumped & 3) && pCore->m_Jumps > 0)
				{
					Sample.m_Jump = 1;
					Jumped = true;
				}
				else if(Step > RecoverAt && (Pulling ? Vy > -4.0f : Vy > 5.0f))
				{
					Pulling = true;
					Sample.m_Hook = 1;
					Sample.m_TargetX = -m_Side * 350;
					Sample.m_TargetY = -1000;
				}
				else
					Pulling = false;
				Escaped |= Vy < -2.0f || pSelf->IsGrounded();
			}
			else if(RecoverAt && Step >= RecoverAt)
			{
				if(Step == RecoverAt && (pSelf->GetReloadTimer() || Sample.m_Hook))
					return false;
				const float Vx = pSelf->Core()->m_Vel.x;
				Sample.m_Direction = std::abs(Vx) < 2.0f ? 0 : Vx > 0 ? -1 : 1;
				Sample.m_Jump = 0;
			}
			const vec2 Before = pSelf->m_Pos;
			const vec2 Velocity = pSelf->Core()->m_Vel;
			pSelf->OnDirectInput(&Sample);
			if(Step == Delay && !Coast && (pSelf->GetAttackTick() == Attack || pSelf->GetActiveWeapon() != WEAPON_GRENADE))
				return false;
			++m_World.m_GameTick;
			pSelf->OnPredictedInput(&Sample);
			m_World.Tick();
			pSelf = m_World.GetCharacterById(m_Local);
			if(!pSelf)
				return false;
			const float Speed = pSelf->Core()->m_Vel.x * m_Side;
			if(Coast)
			{
				m_aCoast[Step] = pSelf->Core()->m_Vel;
				m_aPosition[Step] = Before;
				if(m_CoastSafe)
					m_CoastSafe = !Unsafe(m_World, *pSelf, Before);
				m_CoastTravel = (pSelf->m_Pos.x - Start) * m_Side / EVALUATE;
				continue;
			}
			if(Step < GUARD_TICKS)
				m_aPath[Step] = pSelf->m_Pos;
			if(!Step)
				Ready = std::max(GUARD_TICKS + 1, pSelf->GetReloadTimer() + 4);
			bool Freeze = false;
			int Gap = 12;
			if(Unsafe(m_World, *pSelf, Before, Step < GUARD_TICKS || RecoverAt ? &Gap : nullptr, &Freeze))
			{
				++m_Unsafe;
				m_FirstRisk = Step + 1;
				// A late ordinary freeze on held input may be avoidable.
				// Validate ground braking after reload or a complete airborne
				// escape with the air jump and hook actually available.
				if(Freeze && !Guard && !Original && !RecoverAt && m_React >= 5 && Step >= GUARD_TICKS)
				{
					if(m_CanManeuver && !pSelf->IsGrounded() && pSelf->Core()->m_Vel.y > 0.0f)
					{
						m_AirRecovery = true;
						m_Recovery = std::max({EVALUATE, m_Count + 1, Step - m_React});
						if(m_Recovery + 5 > Step)
							m_Recovery = 0;
					}
					else if(!m_Held.m_Hook && Step >= Ready + 5)
						m_Recovery = std::max(Ready, Step - m_React);
				}
				return false;
			}
			// A blast next to freeze is legal. Allow a tee already grazing a
			// tile to leave it, but never let it drift closer or stay there.
			if(Gap < (Guard ? 3 : SAFE_GAP) && !Original)
			{
				const int LastEdge = LEAD_TICKS + Delay;
				if(Step > LastEdge)
				{
					++m_Tight;
					return false;
				}
				int BeforeGap = 12;
				int EndGap = 12;
				Unsafe(m_World, *pSelf, pSelf->m_Pos, &EndGap);
				Unsafe(m_World, *pSelf, Before, &BeforeGap, nullptr, &Before);
				// At a freeze lip the tee may travel parallel to it while
				// the projectile is still in flight. Require the blast to
				// move away and reject any closing gap or actual contact.
				const bool Waiting = Impact < 0 && !Hits.m_Detonated && Step < LastEdge;
				if(Gap < BeforeGap || EndGap < BeforeGap || (EndGap == BeforeGap && !Waiting))
				{
					++m_Tight;
					return false;
				}
			}
			if(Gap < SAFE_GAP)
				++EdgeTicks;
			m_Clearance = std::min(m_Clearance, Gap);
			if(RecoverAt && !InAir && Step >= RecoverAt)
				Settled = pSelf->IsGrounded() && std::abs(Speed) < 2.0f ? Settled + 1 : 0;
			if(Impact < 0)
			{
				if(!Hits.m_Detonated)
				{
					if(Step + 1 - Delay >= MAX_FLIGHT)
						return false;
					continue;
				}
				// Only a measured direct contact can replace solid terrain. A splash
				// hit on a bystander is not evidence that the projectile hit a tee.
				const bool Solid = m_Map.CheckPoint(Hits.m_DetonationPos);
				if(!Solid && Hits.m_DirectTee >= 0 && m_Contacts.test(Hits.m_DirectTee))
					m_Direct = Hits.m_DirectTee;
				if((Guard && m_ExpectedContact >= 0 && m_Direct != m_ExpectedContact) ||
					!Hits.m_Hits.test(m_Local) || (!Original && ((Hits.m_Hits & m_Protected).any() ||
					(!Solid && m_Direct < 0) || (Before.x - Hits.m_DetonationPos.x) * m_Side <= 0.0f)))
					return false;
				Impact = Step;
				if(Check == ECheck::LATE)
					m_Gain = Speed - m_aCoast[Step].x * m_Side;
				if(Guard && m_Direct >= 0 && Speed - m_aCoast[Step].x * m_Side <= 0.45f)
					return false;
				if(Guard)
					continue;
				m_After = pSelf->Core()->m_Vel;
				Gain = Speed - m_aCoast[Step].x * m_Side;
				// Rocket Save already checked the baseline with its own release clock.
				// Measure only its impulse here. The replacement still needs both
				// a complete boost rollout and Rocket Save's ShotLife comparison.
				if(Original && OpenKrx::NrxProfileActive())
				{
					m_Gain = Gain;
					return CClock::now() < m_Deadline;
				}
				if(!Original && (Gain < 0.45f || Gain <= m_MinGain))
				{
					++m_NoGain;
					return false;
				}
			}
			if(Guard)
				continue;
			// A solid wall encountered by walking after landing is unrelated
			// to the flight. Death and freeze still veto the entire horizon.
			if(Step > Impact && !Landed)
				Landed = pSelf->IsGrounded() && pSelf->Core()->m_Vel.y >= 0.0f;
			if(!Original && (!RecoverAt || Step < RecoverAt) && (((!Landed || Step < GUARD_TICKS) && Velocity.x * m_Side > 3.0f && Speed < 0.1f) ||
				(Velocity.y < -3.0f && std::abs(pSelf->Core()->m_Vel.y) < 0.1f)))
			{
				++m_Blocked;
				return false;
			}
			if(Step + 1 == EVALUATE)
			{
				const float Travel = (pSelf->m_Pos.x - Start) * m_Side / EVALUATE;
				// Score the useful speed after drag and the distance actually
				// gained. During a reversal the first few ticks can still be
				// backwards. Reward a faster turn once the chosen side wins.
				const float Progress = Travel - m_CoastTravel;
				const float AlongY = InitialVelocity.y < 0 ? -1.0f : 1.0f;
				const float Carry = (m_After.y - m_aCoast[Impact].y) * AlongY;
				// Discount a launch that immediately runs into another body.
				// Travel and Speed come from the simulated world, not the radial estimate.
				Score = Gain + Travel + (0.65f + HorizontalWeight * 0.2f) * Speed +
					0.4f * Progress + VerticalWeight * 0.22f * Carry - 0.12f * Impact - (m_Direct >= 0 ? 1.0f : 0.0f);
				if(!Original && ((Travel <= 0 && Speed <= 0) || (m_CoastSafe &&
					(Progress < 0 || (Progress == 0 && Speed <= m_aCoast[Step].x * m_Side)))))
				{
					++m_NoGain;
					return false;
				}
				// Everything after this sample can only subtract from the
				// score. The recovery branch starts no earlier than tick 12.
				m_UpperScore = Score - ((12 - m_Clearance) * 0.08f + (RecoverAt ? 4.0f : 0.0f) + 0.15f * EdgeTicks);
				if(m_pBound)
					m_Best = m_pBound->load(std::memory_order_relaxed);
				if(!Original && m_UpperScore <= m_Best)
				{
					m_Pruned = m_UpperScore > 0;
					return false;
				}
			}
		}
		if(Guard)
			return Impact >= 0 && CClock::now() < m_Deadline;
		if(Coast)
			return true;
		if(RecoverAt && (InAir ? !Escaped : Settled < 6))
			return false;
		Score -= (12 - m_Clearance) * 0.08f + (RecoverAt ? 4.0f : 0.0f) + 0.15f * EdgeTicks;
		// Completing the native rescue is meaningful even when it loses
		// forward speed. A failed trial must never be scored as zero.
		if(Impact < 0 || CClock::now() >= m_Deadline)
			return false;
		if(!Original && Score <= m_Best)
		{
			m_Pruned = Score > 0;
			return false;
		}
		m_Best = std::max(m_Best, Score);
		m_Gain = Gain;
		m_Impact = Impact + 1;
		return true;
	}
};
}

// Hammer hit events carry a position but no victim id. The server places
// the effect half a tee radius from the victim. Check the segment between
// snapshots so that a fast knockback does not move us out of range.
bool CNullCombat::BoostHammerHit(vec2 Hit) const
{
	const auto &Snap = GameClient()->m_Snap;
	const auto *pNow = Snap.m_pLocalCharacter;
	if(!pNow)
		return false;
	const vec2 To(pNow->m_X, pNow->m_Y);
	const auto *pPrev = Snap.m_pLocalPrevCharacter;
	const vec2 From = pPrev ? vec2(pPrev->m_X, pPrev->m_Y) : To;
	vec2 Closest = To;
	if(distance(From, To) < 160.0f)
		closest_point_on_line(From, To, Hit, Closest);
	return distance(Closest, Hit) <= CCharacterCore::PhysicalSize() * 0.5f + 3.0f;
}

void CNullCombat::UpdateBoostPause()
{
	auto &Pause = m_aBoost[g_Config.m_ClDummy].m_BoostPause;
	const auto &Snap = GameClient()->m_Snap;
	const auto *pSelf = Snap.m_pLocalCharacter;
	if(!pSelf || Snap.m_LocalClientId < 0 || Snap.m_SpecInfo.m_Active)
	{
		Pause = {};
		return;
	}
	const int Tick = Client()->GameTick(g_Config.m_ClDummy);
	if(Pause.m_Local != Snap.m_LocalClientId || Tick < Pause.m_Tick)
		Pause = {};
	if(Tick == Pause.m_Tick)
		return;
	const int Previous = Pause.m_Tick >= 0 ? Pause.m_Tick : Tick - 2;
	Pause.m_Tick = Tick;
	Pause.m_Local = Snap.m_LocalClientId;
	const bool WasHooked = Pause.m_Hooked;
	Pause.m_Hooked = false;
	const bool Nrx = OpenKrx::NrxProfileActive();
	const float Radius = (Nrx ? g_Config.m_NrxBoostRadius : g_Config.m_NullBoostRadius) * 32.0f;
	const int Limit = Nrx ? g_Config.m_NrxBoostCrowd : g_Config.m_NullBoostCrowd;
	const auto Ticks = [&](int Ms) { return (Ms * Client()->GameTickSpeed() + 999) / 1000; };
	int Nearby = 0;
	bool CheckHammer = false;
	for(int Id = 0; Id < MAX_CLIENTS; ++Id)
	{
		const auto &Other = Snap.m_aCharacters[Id];
		if(Id == Pause.m_Local || !Other.m_Active)
			continue;
		const auto &Chr = Other.m_Cur;
		Pause.m_Hooked |= Chr.m_HookState == HOOK_GRABBED && Chr.m_HookedPlayer == Pause.m_Local;
		const vec2 Delta = vec2(Chr.m_X, Chr.m_Y) - vec2(pSelf->m_X, pSelf->m_Y);
		if(dot(Delta, Delta) <= Radius * Radius)
			++Nearby;
		// Avoid scanning event items on normal movement ticks. A swing
		// alone cannot start the timer, the server must report a hit.
		CheckHammer |= (Chr.m_Weapon == WEAPON_HAMMER || Other.m_Prev.m_Weapon == WEAPON_HAMMER) &&
			Chr.m_AttackTick > 0 && Chr.m_AttackTick >= Previous - 2 && Chr.m_AttackTick <= Tick;
	}
	// Use the last release, even if the puller changes during the grab.
	// A slot that was inactive for a full second has no fresh release edge.
	if(WasHooked && !Pause.m_Hooked && Tick - Previous < Client()->GameTickSpeed())
		Pause.m_HookUntil = Tick + Ticks(Nrx ? g_Config.m_NrxBoostHookMs : g_Config.m_NullBoostHookMs);
	const bool Crowded = Limit && Nearby >= Limit;
	if(!Limit)
		Pause.m_CrowdUntil = -1;
	else if(Pause.m_Crowded && !Crowded)
		Pause.m_CrowdUntil = Tick + Ticks(Nrx ? g_Config.m_NrxBoostCrowdMs : g_Config.m_NullBoostCrowdMs);
	Pause.m_Crowded = Crowded;
	if(CheckHammer)
	{
		const int Count = Client()->SnapNumItems(IClient::SNAP_CURRENT);
		for(int i = 0; i < Count; ++i)
		{
			const auto Item = Client()->SnapGetItem(IClient::SNAP_CURRENT, i);
			if(Item.m_Type != NETEVENTTYPE_HAMMERHIT)
				continue;
			const auto *pEvent = static_cast<const CNetEvent_HammerHit *>(Item.m_pData);
			if(BoostHammerHit(vec2(pEvent->m_X, pEvent->m_Y)))
			{
				Pause.m_HammerUntil = Tick + Ticks(Nrx ? g_Config.m_NrxBoostHammerMs : g_Config.m_NullBoostHammerMs);
				break;
			}
		}
	}
}

void CNullCombat::OnNewSnapshot()
{
	if(m_IsForDummy)
		return;
	const int Active = g_Config.m_ClDummy;
	const int Tick = Client()->GameTick(Active);
	if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
	{
		if(g_Config.m_NullGrenadeBoost)
			NullParallel().Init();
		if(g_Config.m_NullGrenadeBoost || g_Config.m_NullBindGrenadeBoost || (OpenKrx::NrxProfileActive() && g_Config.m_NrxBindGrenadeBoost > 0))
			UpdateBoostPause();
		else
			m_aBoost[Active].m_BoostPause = {};
	}
	for(int Slot = 0; Slot < NUM_DUMMIES; ++Slot)
	{
		auto &State = m_aBoost[Slot];
		const int Local = GameClient()->m_aLocalIds[Slot];
		if(State.m_BoostReturn >= 0 && (Local != State.m_BoostClientId || Tick - State.m_BoostTick > 2 * Client()->GameTickSpeed()))
		{
			State.m_BoostReturn = -1;
		}
	}
}

void CNullCombat::ManualWeapon(int Tick)
{
	const int Slot = g_Config.m_ClDummy;
	auto &State = m_aBoost[Slot];
	State.m_BoostReturn = -1;
	State.m_BoostSearchTick = Tick;
}

bool CNullCombat::ApplyGrenadeBoost(CNetObj_PlayerInput &Input, const CNetObj_PlayerInput &Held, int Slot, bool Save, CNullInputSimulation *pSimulation,
	const std::function<bool(const CNetObj_PlayerInput &)> &ValidateSave, int ReleaseAfter)
{
	const bool Nrx = OpenKrx::NrxProfileActive();
	if(Slot != g_Config.m_ClDummy || m_IsForDummy || (!Nrx && !OpenKrx::NullProfileActive()) || (Nrx && Save && !ValidateSave) || Client()->State() != IClient::STATE_ONLINE)
		return false;
	auto &State = m_aBoost[Slot];
	if(Save ? (!g_Config.m_NullGrenadeBoost || (!Nrx && !g_Config.m_NullBoostSave)) : (g_Config.m_NullGrenadeBoost != 2 && State.m_BoostReturn < 0))
		return false;
	auto &Game = *GameClient();
	const auto &Controls = Game.m_Controls;
	const auto &Last = Controls.m_aLastData[Slot];
	const auto *pSnap = Game.m_Snap.m_pLocalCharacter;
	const int Local = Game.m_aLocalIds[Slot];
	const int Tick = Client()->PredGameTick(Slot);
	if(!pSnap || Game.m_Snap.m_LocalClientId != Local || Game.m_Snap.m_SpecInfo.m_Active ||
		Game.m_Tas.Active() || Game.m_NullTas.Editing() || Game.m_NullTas.Replaying() ||
		Game.m_FlyMode.HandsOffActive() || Game.m_NullSerial.Driving() ||
		Game.m_Chat.IsActive() || Game.m_Menus.IsActive() || Controls.m_aPhysicalFire[Slot] ||
		(Held.m_Fire & 1) || CountInput(Last.m_Fire, Held.m_Fire).m_Presses ||
		Held.m_NextWeapon != Last.m_NextWeapon || Held.m_PrevWeapon != Last.m_PrevWeapon)
		return false;

	auto &Source = Game.NullPredictionWorld(Slot);
	auto *pSelf = Source.GetCharacterById(Local);
	auto *pServer = Game.KrxGameWorld().GetCharacterById(Local);
	if(!pSelf || !pServer || Frozen(*pSelf) || Frozen(*pServer))
		return false;
	const int Current = pSelf->GetActiveWeapon();
	const auto MapCrc = [&]() { return Game.Map() && Game.Map()->IsLoaded() ? Game.Map()->Crc() : 0u; };
	if(!Save && State.m_BoostReturn >= 0)
	{
		const bool Valid = State.m_BoostClientId == Local && State.m_ReturnMap == MapCrc() &&
			Tick >= State.m_BoostTick && Tick - State.m_BoostTick <= 2 * Source.GameTickSpeed() &&
			pSelf->GetWeaponGot(State.m_BoostReturn);
		const bool Restored = Valid && Current == State.m_BoostReturn && pSnap->m_Weapon == Current && Tick > State.m_BoostTick + 2;
		if(!Valid || Restored)
		{
			State.m_BoostReturn = -1;
		}
		else if(Tick > State.m_BoostTick && Current == WEAPON_GRENADE)
		{
			// This is a persistent selection. Only a shot returns true and
			// requests restoration of the pre-shot input at the controls footer.
			Input.m_WantedWeapon = State.m_BoostReturn + 1;
		}
		return false;
	}

	// Physical controls are the only source of intent. Assistants may change
	// the trajectory we must validate but never the side we accelerate toward.
	const int Side = (Controls.m_aInputDirectionRight[Slot] != 0) - (Controls.m_aInputDirectionLeft[Slot] != 0);
	if(!Side)
		return false;
	if(!Game.m_NullAuth.Feature(CNullAuth::FEATURE_DODGING) || (!Save && State.m_BoostSearchTick == Tick) ||
		!Source.Collision() || Source.Collision()->GetWidth() <= 0 || Source.Collision()->GetHeight() <= 0)
		return false;
	// Use the same velocity magnitude on the ground and in the air.
	const vec2 Velocity = pSelf->Core()->m_Vel;
	// Preserve Null's existing rescue-angle guard independently of the launch slider.
	const float MinSpeed = Save ? 10.f : (float)(Nrx ? g_Config.m_NrxBoostSpeed : g_Config.m_NullBoostSpeed);
	// NRX has already committed the rescue pulse. Its angle can help
	// from a standstill too; never use that exception to start a shot.
	if(!(Nrx && Save) && dot(Velocity, Velocity) < MinSpeed * MinSpeed)
		return false;
	// Only the boost is paused. Pending weapon restoration above still
	// runs, and a native Avoid rescue keeps its original packet.
	const auto &Pause = State.m_BoostPause;
	if(Pause.m_Local == Local)
	{
		const int Now = Client()->GameTick(Slot);
		if(Pause.m_Crowded)
			return false;
		if(Pause.m_Hooked)
			return false;
		if(Now < Pause.m_HookUntil)
			return false;
		if(Now < Pause.m_HammerUntil)
			return false;
		if(Now < Pause.m_CrowdUntil)
			return false;
	}
	// The reverse set can retain a removed or re-used client id. Verify
	// the forward link in the same prediction world; leave physics intact.
	// Only the authoritative snapshot above starts the release cooldown.
	for(int Id : pSelf->Core()->m_AttachedPlayers)
	{
		if(Id < 0 || Id >= MAX_CLIENTS || Id == Local)
			continue;
		const auto *pPuller = Source.GetCharacterById(Id);
		if(pPuller && pPuller->Core()->m_HookState == HOOK_GRABBED && pPuller->Core()->HookedPlayer() == Local)
			return false;
	}
	if(pSelf->GetReloadTimer() || (!Save && pServer->GetReloadTimer()))
		return false;
	if(!pSelf->GetWeaponGot(WEAPON_GRENADE) || !pSelf->GetWeaponAmmo(WEAPON_GRENADE))
		return false;
	if(pSelf->DiagnosticQueuedWeapon() >= 0 || (!Save && (pSnap->m_Weapon != Current ||
		pServer->GetActiveWeapon() != Current || (Input.m_WantedWeapon && Input.m_WantedWeapon != Current + 1))))
		return false;
	if(Input.m_Hook && pSelf->Core()->m_HookState != HOOK_GRABBED)
		return false;
	auto Shot = Input;
	if(!Save)
	{
		State.m_BoostSearchTick = Tick;
		if(Current != WEAPON_GRENADE)
		{
			if(!(Nrx ? g_Config.m_NrxBoostAuto : (g_Config.m_NullBoostAuto && g_Config.m_NullGodModeAutoWeapon)))
				return false;
			const auto Switch = OpenKrx::ImmediateWeaponSwitch(Game, Local, Input, WEAPON_GRENADE);
			if(!Switch)
				return false;
			Switch->Apply(Shot);
		}
		Shot.m_Fire = (Last.m_Fire + (Last.m_Fire & 1) + CNullPlanner::FIRE_STEP) & INPUT_STATE_MASK;
	}

	// This search is synchronous. Borrow the current layers and detach
	// only on a write, so the first shot never needs a full map clone.
	const auto Started = CClock::now();
	CNullInputSimulation LocalSimulation;
	auto &Frame = pSimulation ? *pSimulation : LocalSimulation;
	CEntity::CScopedMemoryReuse Reuse;
	auto &TrialSource = Frame.Prepare(Source);
	auto *pMap = &Frame.Map(0);

	// Include the landing and the next reload even on short Avoid presets.
	int Players = 0;
	bool SimplePath = !Save && (Nrx ? g_Config.m_NrxBoostLite : g_Config.m_NullBoostLite) && !Input.m_Hook && !Held.m_Hook &&
		!Input.m_Jump && pSelf->IsGrounded();
	bool NoSuper = true;
	for(auto *pEntity = Source.FindFirst(CGameWorld::ENTTYPE_CHARACTER); pEntity; pEntity = pEntity->TypeNext())
	{
		++Players;
		if(SimplePath && pEntity != pSelf)
		{
			const vec2 Delta = pEntity->m_Pos - pSelf->m_Pos;
			if(dot(Delta, Delta) <= 384.f * 384.f)
				SimplePath = false;
		}
		NoSuper &= !static_cast<CCharacter *>(pEntity)->Core()->m_Super;
	}
	// Leave time for the three parallel safety checks, including on crowded
	// servers where a single complete world tick costs considerably more.
	const int Budget = Save ? (Players > 20 ? 1550 : Players > 5 ? 1050 : 720) :
		Players > 20 ? 1350 : Players > 12 ? 925 : Players > 5 ? 760 : 595;
	const int Horizon = std::max(75, g_Config.m_NullGodModeHorizon);
	CBoostSearch Search{TrialSource, *pMap, Local, Side, Horizon,
		Started + std::chrono::microseconds(Budget), Held, (Save || Nrx) ? CNullMotion{} : m_Motion};
	Search.m_NoSuper = NoSuper;
	Search.m_ReleaseAfter = Nrx && Save ? ReleaseAfter : 0;
	// Never rely on future Null GodMode corrections in the NRX pipeline.
	const bool Steering = !Nrx && Game.m_GodMode.OwnsMovement();
	if(!Nrx && !Save && g_Config.m_NullGodMode && !Game.m_NullHud.SuspendAvoid() && g_Config.m_NullGodModeFreezeCost > 0 &&
		m_Motion.m_Cling < 0 && m_Motion.m_Balance < 0 && !m_Motion.m_AnchorTicks && !m_Motion.m_JukeDirection &&
		(!Input.m_Hook || pSelf->Core()->HookedPlayer() < 0))
	{
		Search.m_React = std::clamp(g_Config.m_NullGodModeReact - 2, 0, std::min(12, g_Config.m_NullGodModeHorizon - 1));
		Search.m_CanManeuver = g_Config.m_NullAvoidMode == CNullAvoidModes::GOD &&
			Game.m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE);
		Search.m_WallSwing = Search.m_CanManeuver && g_Config.m_NullGodModeLetGo &&
			Input.m_Hook && Held.m_Hook && pSelf->Core()->m_HookState == HOOK_GRABBED &&
			pSelf->Core()->HookedPlayer() < 0 && !Steering;
	}
	if(Nrx && OpenKrx::KrxAvoidAgentsActive() && g_Config.m_AvoidFreeze &&
		g_Config.m_AvoidAgentType == 2 && g_Config.m_AvoidBlatantDirection &&
		(!Input.m_Hook || pSelf->Core()->HookedPlayer() < 0))
	{
		// Retry late freeze paths with only the corrections Blatant can use.
		const int Window = std::min(g_Config.m_AvoidKickInTicks, g_Config.m_AvoidBlatantCheckTicks);
		Search.m_React = std::clamp(Window - 2, 0, 12);
		Search.m_CanManeuver = g_Config.m_AvoidBlatantHook && Search.m_React >= 5;
		Search.m_WallSwing = Search.m_CanManeuver && Input.m_Hook && Held.m_Hook &&
			pSelf->Core()->m_HookState == HOOK_GRABBED && !Game.m_Avoid.Diagnostic().m_OwnedHookAfter;
	}
	if(!Nrx && (Save || Steering))
	{
		for(auto &Next : Search.m_aPlan)
		{
			if(!Game.m_GodMode.FinishMotion(Search.m_Count + 1, Held, Next))
				break;
			++Search.m_Count;
		}
	}
	constexpr float Degree = pi / 180.0f;
	struct CAngle
	{
		float m_Value;
		CNetObj_PlayerInput m_Packet;
		vec2 m_Hit;
		int m_Flight;
		int m_Direct = -1;
		float m_Priority = 0;
		int m_Risk = 0;
		int m_Tight = 0;
		int m_Weak = 0;
		int m_BrakeAt = 0;
		int m_EscapeAt = 0;
		vec2 m_After{};
		float m_Score = 0;
		float m_Gain = 0;
		int m_Impact = 0;
		int m_Clearance = 0;
		int m_Unsafe = 0;
		int m_Blocked = 0;
		bool m_Tested = false;
		bool m_Deferred = false;
		bool m_TailPruned = false;
	};
	std::array<CAngle, 128> aAngles;
	// Candidate order is fixed before a pass starts. Keep the heavy paths
	// out of angle deduplication, compaction, sorting and bin selection.
	std::array<std::array<vec2, GUARD_TICKS>, 128> aaPaths;
	// Exact quantized packet keys, including misses. A full table falls back
	// to linear comparison; hashing never merges neighboring directions.
	std::array<unsigned, 256> aKeys{};
	const bool Regular = !Save;
	const vec2 Pos = pSelf->m_Pos;
	const int TileX = round_to_int(Pos.x) / 32;
	const int TileY = round_to_int(Pos.y) / 32;
	CBoostSolids Solids{*Source.Collision(), TileX, TileY};
	int Count = 0;
	const auto Candidate = [&](float Angle, int ContactTick = 0, vec2 Contact = vec2(0, 0)) {
		if(Count >= (int)aAngles.size() || CClock::now() >= Search.m_Deadline)
			return;
		const vec2 Aim(-Side * std::cos(Angle), std::sin(Angle));
		auto Packet = Shot;
		Packet.m_TargetX = round_to_int(1000 * Aim.x);
		Packet.m_TargetY = round_to_int(1000 * Aim.y);
		bool NeedScan = true;
		if(!ContactTick)
		{
			const unsigned Key = ((Packet.m_TargetX + 1024u) << 11) | (Packet.m_TargetY + 1024u);
			unsigned Index = (Key * 2654435761u) >> 24;
			for(int n = 0; n < 8; ++n, Index = (Index + 1) & 255)
			{
				if(aKeys[Index] == Key)
					return;
				if(!aKeys[Index])
				{
					aKeys[Index] = Key;
					NeedScan = Search.m_Contacts.any();
					break;
				}
			}
		}
		if(NeedScan)
			for(int i = 0; i < Count; ++i)
				if(aAngles[i].m_Packet.m_TargetX == Packet.m_TargetX && aAngles[i].m_Packet.m_TargetY == Packet.m_TargetY)
				{
					if(ContactTick && ContactTick < aAngles[i].m_Flight)
					{
						aAngles[i].m_Flight = ContactTick;
						aAngles[i].m_Hit = Contact;
					}
					return;
				}
		vec2 Hit;
		const int Flight = SurfaceTick(Source, *pSelf, normalize(vec2(Packet.m_TargetX, Packet.m_TargetY)), Hit, Regular ? &Solids : nullptr);
		if(ContactTick && (!Flight || ContactTick < Flight))
			aAngles[Count++] = {Angle, Packet, Contact, ContactTick};
		else if(Flight)
			aAngles[Count++] = {Angle, Packet, Hit, Flight};
	};
	const bool Continuing = !Save && State.m_TimingClient == Local && State.m_TimingSide == Side &&
		State.m_TimingLast == Tick - 1 && Tick >= State.m_TimingStart;
	const int WindowStart = Continuing ? State.m_TimingStart : Tick;
	const int Remaining = TIMING_WINDOW - (Tick - WindowStart);
	const bool CanWait = Remaining > 0 && !Steering && !Search.m_Motion.Active() &&
		Input.m_Direction == Held.m_Direction && Input.m_Hook == Held.m_Hook && Input.m_Jump == Held.m_Jump;
	// A delayed angle is just one candidate. Rebuild its packet from the
	// current controls, rerank it and require the complete rollout again.
	if(Continuing)
		Candidate(State.m_TimingAngle);
	if(Save)
	{
		const float Base = std::atan2((float)Input.m_TargetY, -Side * (float)Input.m_TargetX);
		for(float Offset : {2.0f, -2.0f, 5.0f, -5.0f})
			Candidate(Base + Offset * Degree);
	}
	for(int Angle : {20, 0, 25, 30, 15, 18, -18, 40, -20, 60, -40, 10, 50, 70, -10, -60, 80, -70, -30, -50, -80, 88, -88})
		Candidate(Angle * Degree);
	// Aim at exposed tile faces, including short ledges ahead of a moving
	// tee. The explosion must be behind us at impact, not at launch.
	CBoostSolids FaceSolids{*pMap, TileX, TileY};
	const auto Solid = [&](int X, int Y) {
		return Regular ? FaceSolids.Solid(X, Y) : pMap->CheckPoint(X * 32 + 16, Y * 32 + 16);
	};
	const float Lead = std::clamp(Velocity.x * Side * MAX_FLIGHT + 16.f, 0.0f, 192.0f);
	const auto &LocalTune = *Source.GetTuning(Source.m_WorldConfig.m_UseTuneZones ? pMap->IsTune(pMap->GetMapIndex(Pos)) : 0);
	const float Curvature = LocalTune.m_GrenadeCurvature;
	const auto Face = [&](vec2 Point) {
		vec2 Delta = Point - Pos;
		if(Count >= 55 || Delta.x * Side > Lead)
			return;
		const float Distance = length(Delta);
		if(Distance > 140.0f)
			return;
		const float Flight = std::max(0.0f, Distance - pSelf->GetProximityRadius() * 0.75f);
		Delta.y -= Curvature * Flight * Flight / 10000.0f;
		const float Angle = std::atan2(Delta.y, -Side * Delta.x);
		for(int i = 0; i < Count; ++i)
			if(std::abs(Angle - aAngles[i].m_Value) < 0.8f * Degree)
				return;
		Candidate(Angle);
	};
	for(int Ring = 0; Ring <= 4; ++Ring)
		for(int y = TileY - Ring; y <= TileY + Ring; ++y)
			for(int x = TileX - Ring; x <= TileX + Ring; ++x)
			{
				if(std::max(std::abs(x - TileX), std::abs(y - TileY)) != Ring ||
					x < 0 || y < 0 || x >= pMap->GetWidth() || y >= pMap->GetHeight())
					continue;
				const vec2 Center(x * 32 + 16, y * 32 + 16);
				if(!Solid(x, y))
					continue;
				for(float Sign : {-1.0f, 1.0f})
				{
					if((Pos.y - Center.y) * Sign >= 16 && !Solid(x, y + (int)Sign))
						for(float Offset : {-14.0f, 0.0f, 14.0f})
							Face(Center + vec2(Offset, 15 * Sign));
					if((Pos.x - Center.x) * Sign >= 16 && !Solid(x + (int)Sign, y))
						for(float Offset : {-14.0f, 0.0f, 14.0f})
							Face(Center + vec2(15 * Sign, Offset));
				}
			}
	if(Lead > 16)
		for(int Angle : {90, 95, 100, 110, 125, 145})
			for(int Sign : {-1, 1})
				Candidate(Angle * Sign * Degree);
	for(int Angle : {5, 35, 45, 55, 65, 75, 85, -5, -15, -25, -35, -45, -55, -65, -75, -85})
		Candidate(Angle * Degree);
	// No extra world copies: seed at most six angles from two nearby bodies.
	// The short linear lead only ranks candidates. Projectile::Tick, collision,
	// hook pull and the full coast comparison decide whether an arc is usable.
	const int Contacts = Nrx ? g_Config.m_NrxBoostContacts : g_Config.m_NullBoostContacts;
	if(!Save && Contacts && Players > 1 && g_Config.m_KrxPredictionPlayers &&
		!Source.m_WorldConfig.m_IsSolo && !pSelf->GrenadeHitDisabled())
	{
		struct CSeed { float m_Dist = 160.f * 160.f; CCharacter *m_pTee = nullptr; };
		std::array<CSeed, 2> aSeeds{};
		for(auto *pEnt = Source.FindFirst(CGameWorld::ENTTYPE_CHARACTER); pEnt; pEnt = pEnt->TypeNext())
		{
			auto *pOther = static_cast<CCharacter *>(pEnt);
			const vec2 Delta = pOther->m_Pos - Pos;
			const float Dist = dot(Delta, Delta);
			if(pOther == pSelf || pOther->GetCid() < 0 || pOther->GetCid() >= MAX_CLIENTS || Dist >= aSeeds[1].m_Dist || Dist < 1.f || !pOther->CanCollide(Local) ||
				Search.m_Protected.test(pOther->GetCid()) || !Game.m_Snap.m_aCharacters[pOther->GetCid()].m_Active)
				continue;
			const vec2 Vel = pOther->Core()->m_Vel;
			if(Contacts == 1 && dot(Vel, Vel) > 4.f)
				continue;
			aSeeds[1] = {Dist, pOther};
			if(Dist < aSeeds[0].m_Dist)
				std::swap(aSeeds[0], aSeeds[1]);
		}
		for(const auto &Seed : aSeeds)
		{
			if(!Seed.m_pTee)
				break;
			auto *pOther = Seed.m_pTee;
			Search.m_Contacts.set(pOther->GetCid());
			const float PerTick = std::max(1.f, (float)LocalTune.m_GrenadeSpeed / Source.GameTickSpeed());
			const int Flight = std::clamp((int)std::ceil((std::sqrt(Seed.m_Dist) - 21.f) / PerTick), 1, 4);
			const vec2 Delta = pOther->m_Pos - Pos + pOther->Core()->m_Vel * (float)(Flight - 1);
			const float Base = std::atan2(Delta.y, -Side * Delta.x);
			for(float Offset : {0.f, 6.f, -6.f})
				Candidate(Base + Offset * Degree, Flight, Pos + Delta);
		}
	}
	if(!Count)
		return false;

	auto Coast = Input;
	Coast.m_Fire = Held.m_Fire;
	if(!Search.Trial(Coast, true, false))
		return false;
	if(Save)
	{
		if(!Search.Trial(Shot, false, true))
			return false;
		// A better overall score alone cannot justify a weaker boost.
		Search.m_MinGain = Search.m_Gain;
	}

	// Intercept the position at detonation, including ramp, vertical
	// momentum, gravity and hook. A lead is only an aim for this packet:
	// future key presses are never queued or replayed.
	// Match each future tee position to surfaces reached by a projectile
	// at the same time. The owner moves after projectile processing, so
	// position[0] belongs to impact tick one. Include both sides of a ledge.
	const float Muzzle = pSelf->GetProximityRadius() * 0.75f;
	const float PerTick = (float)LocalTune.m_GrenadeSpeed / Source.GameTickSpeed();
	for(int Step = 0; Step < LEAD_TICKS; ++Step)
	{
		const vec2 Future = Search.m_aPosition[Step];
		const float Travel = (Step + 0.5f) * PerTick;
		for(float Behind : {32.f, 47.f})
		{
			const float Dx = Future.x - Side * Behind - Pos.x;
			const float Radius = Muzzle + Travel;
			if(std::abs(Dx) >= Radius)
				continue;
			const float Dy = std::sqrt(Radius * Radius - Dx * Dx);
			for(float Sign : {-1.f, 1.f})
			{
				const vec2 Offset(Dx, Sign * Dy);
				const float Y = Pos.y + Offset.y + Curvature * Travel * Travel / 10000.0f;
				if(std::abs(Future.y - Y) < 112.f)
					Candidate(std::atan2(Offset.y, -Side * Offset.x));
			}
		}
	}
	const float Strength = Source.GetTuning(pSelf->GetOverriddenTuneZone())->m_ExplosionStrength;
	// Ignore marginal ordinary launches before ranking the finalists.
	// A native rescue keeps its own measured baseline, even at low speed.
	if(!Save)
		Search.m_MinGain = 0.5f * Strength;
	const auto Rank = [&](int First) {
		int End = First;
		for(int i = First; i < Count; ++i)
		{
			auto &Angle = aAngles[i];
			const int Step = Angle.m_Flight - 1;
			const vec2 ToTee = Search.m_aPosition[Step] - Angle.m_Hit;
			const float Dist = length(ToTee);
			if(Dist < 0.01f || Dist >= 135.0f || ToTee.x * Side <= 0)
				continue;
			const float Loss = std::clamp((Dist - 48.f) / 87.f, 0.0f, 1.0f);
			const vec2 Push = ToTee * (2 * Strength * (1 - Loss) / Dist);
			const vec2 V = Search.m_aCoast[Step];
			const float Along = Push.x * Side;
			// Prefer arcs with useful horizontal impulse. Keep the others
			// for fallback: collisions can change the analytic estimate.
			Angle.m_Priority = Along + 0.18f * (length(V + Push) - length(V)) -
				0.12f * Step + 0.04f * std::min(0.f, (V.x + Push.x) * Side);
			if((Nrx || !Save) && Along < Search.m_MinGain)
				Angle.m_Priority -= Strength;
			if(End != i)
				aAngles[End] = Angle;
			++End;
		}
		Count = End;
		std::sort(aAngles.begin() + First, aAngles.begin() + Count, [](const auto &A, const auto &B) {
			return A.m_Priority == B.m_Priority ? A.m_Value < B.m_Value : A.m_Priority > B.m_Priority;
		});
		// Adjacent angles on the same flat face tend to give the same
		// flight. Test distinct arcs first, retaining the rest for narrow
		// gaps. This ordering never substitutes for the full rollout.
		if(!Save && First == 0)
		{
			std::array<bool, 40> aSeen{};
			int Front = 0;
			for(int i = 0; i < Count && Front < 12; ++i)
			{
				const auto &A = aAngles[i];
				const int Bin = std::clamp((int)((A.m_Value / Degree + 180.f) / 10.f), 0, 39);
				if(aSeen[Bin])
					continue;
				aSeen[Bin] = true;
				if(Front != i)
					std::swap(aAngles[Front], aAngles[i]);
				++Front;
			}
		}
	};
	Rank(0);
	if(Continuing)
	{
		for(int i = 1; i < Count; ++i)
		{
			if(aAngles[i].m_Value == State.m_TimingAngle)
			{
				std::rotate(aAngles.begin(), aAngles.begin() + i, aAngles.begin() + i + 1);
				break;
			}
		}
	}
	if(!Count)
		return false;

	// Rank in candidate order after the barrier. A slow lane must never
	// publish an incomplete path or win a tie through scheduling.
	auto &Pool = NullParallel();
	int Lanes = std::min({Count, Players > 2 ? 6 : 4, Pool.Count()});
#if defined(__linux__) && !defined(__ANDROID__)
	// hardware_concurrency can exceed the CPUs available to the client.
	// Limit wakeups for this search only, not the shared Avoid pool.
	static const int s_Available = [] {
		cpu_set_t Mask;
		return sched_getaffinity(0, sizeof(Mask), &Mask) == 0 ? std::max(1, CPU_COUNT(&Mask)) : 6;
	}();
	Lanes = std::min(Lanes, s_Available);
#endif
	int Best = -1;
	int Tested = 0;
	int TailStops = 0;
	// Only shorten selection when coasting is safe and the situation is
	// simple. All finalists still run the complete trajectory and guards.
	const bool Lite = SimplePath && Search.m_CoastSafe && !Continuing;
	const auto StrongLaunch = [&](const CAngle &Angle) {
		return Angle.m_Gain >= Strength * (Lite ? 1.0f : 1.80f) && Angle.m_Clearance == 12 &&
			!Angle.m_EscapeAt && !Angle.m_BrakeAt;
	};
	// Defer lower-scoring trials until a finalist actually fails a guard.
	// Keep the initial search deadline and the independent final guard budget.
	const auto Evaluate = [&](int First, bool Retry = false) {
		const int Jobs = std::min(Count - First, Lanes);
		std::atomic<int> Next{First};
		std::atomic<float> Bound{Retry ? 0.0f : Search.m_Best};
		std::atomic<float> TailBound{0.0f};
		std::atomic<int> FirstComplete{-1};
		std::atomic<int> Validated{0};
		std::atomic<bool> Strong{false};
		const int Initial = Lite ? 4 : Players > 12 ? 6 : Players > 2 ? 8 : 10;
		const int MaxTrials = Save || Retry ? Count : First ? (Players > 5 ? 4 : 8) :
			Players > 12 ? 12 : Players > 2 ? 20 : 32;
		const auto Claim = [&]() {
			if(CClock::now() >= Search.m_Deadline)
				return Count;
			int Index = Next.fetch_add(1, std::memory_order_relaxed);
			while(Retry && Index < Count && !aAngles[Index].m_Deferred)
				Index = Next.fetch_add(1, std::memory_order_relaxed);
			if(Index >= Count || Index - First >= MaxTrials)
				return Count;
			if(!Save && !Retry && !First && Index >= Lanes && (Strong.load(std::memory_order_relaxed) ||
				(Index >= Initial && Validated.load(std::memory_order_relaxed) >= 2)))
				return Count;
			return Index;
		};
		Pool.Run(Jobs, Jobs, [&](int Worker, int) {
			int Index = Claim();
			if(Index == Count)
				return;
			// The world and its entities are destroyed on their allocating
			// thread. Map layers detach on write, never touching live tiles.
			CEntity::CScopedMemoryReuse LaneReuse;
			CBoostSearch Work{TrialSource, Frame.Map(Worker), Local, Side, Horizon, Search.m_Deadline, Held, Search.m_Motion};
			Work.m_pBound = &Bound;
			Work.m_ReleaseAfter = Search.m_ReleaseAfter;
			Work.m_React = Search.m_React;
			Work.m_CanManeuver = Search.m_CanManeuver;
			Work.m_WallSwing = Search.m_WallSwing;
			Work.m_NoSuper = NoSuper;
			Work.m_aPlan = Search.m_aPlan;
			Work.m_Count = Search.m_Count;
			Work.m_Protected = Search.m_Protected;
			Work.m_Contacts = Search.m_Contacts;
			Work.m_aCoast = Search.m_aCoast;
			Work.m_CoastSafe = Search.m_CoastSafe;
			Work.m_CoastTravel = Search.m_CoastTravel;
			Work.m_MinGain = Search.m_MinGain;
			// Share immutable baseline data, reuse this worker's world,
			// and take another angle immediately after an early rejection.
			for(; Index < Count; Index = Claim())
			{
				auto &Angle = aAngles[Index];
				Work.m_Best = Bound.load(std::memory_order_relaxed);
				Work.m_Pruned = false;
				Work.m_TailPruned = false;
				// Keep the first three arcs available as distinct refinement
				// centers. Native rescues and retries always finish their tails.
				Work.m_pTailBound = !Save && !Retry && Index >= 3 ? &TailBound : nullptr;
				Work.m_Clearance = 12;
				Work.m_Unsafe = Work.m_Blocked = 0;
				Work.m_AirRecovery = false;
				Work.m_Tight = Work.m_NoGain = Work.m_FirstRisk = Work.m_Recovery = 0;
				// Reject angles that pull the tee back into freeze on a held
				// rope before they can prune a slower but safe alternative.
				const bool Stable = !Work.m_WallSwing ||
					Work.Trial(Angle.m_Packet, false, false, CBoostSearch::ECheck::HOLD_WALL);
				Work.m_Clearance = 12;
				bool Valid = Stable && Work.Trial(Angle.m_Packet, false, false);
				if(!Valid && Work.m_Recovery && Work.m_UpperScore - 4.0f <= Bound.load(std::memory_order_relaxed))
					Work.m_Pruned = Work.m_UpperScore > 4.0f;
				else if(!Valid && Work.m_Recovery && CClock::now() < Work.m_Deadline)
				{
					if(Work.m_AirRecovery)
						Angle.m_EscapeAt = Work.m_Recovery;
					else
						Angle.m_BrakeAt = Work.m_Recovery;
					Work.m_Clearance = 12;
					Valid = Work.Trial(Angle.m_Packet, false, false, CBoostSearch::ECheck::NORMAL, Work.m_Recovery, Work.m_AirRecovery);
				}
				if(Valid)
				{
					Angle.m_Direct = Work.m_Direct;
					Angle.m_Score = Work.m_Best;
					Angle.m_Gain = Work.m_Gain;
					Angle.m_Impact = Work.m_Impact;
					Angle.m_Clearance = Work.m_Clearance;
					if(!Save)
						aaPaths[Index] = Work.m_aPath;
					Angle.m_After = Work.m_After;
					const int Completed = Validated.fetch_add(1, std::memory_order_relaxed) + 1;
					int Anchor = -1;
					if(!Save && !Retry && !First && Players <= 5)
						FirstComplete.compare_exchange_strong(Anchor, Index, std::memory_order_acq_rel);
					if(StrongLaunch(Angle))
						Strong.store(true, std::memory_order_relaxed);
					if(!Retry && (Index >= 3 || Players > 8))
					{
						// Preserve equal scores for the ordered reduction.
						float Value = Bound.load(std::memory_order_relaxed);
						const float Lower = std::nextafter(Work.m_Best, 0.0f);
						while(Value < Lower && !Bound.compare_exchange_weak(Value, Lower, std::memory_order_relaxed))
						{
						}
						if(!Save && Completed >= 2)
						{
							float Cutoff = Bound.load(std::memory_order_relaxed);
							if(!First && Players <= 5)
							{
								// The second refinement center must lie at least 7°
								// from the winner. Two completed arcs 14° apart
								// guarantee that at least one will remain eligible.
								Cutoff = Anchor >= 0 && std::abs(Angle.m_Value - aAngles[Anchor].m_Value) > 14 * Degree ?
									std::nextafter(std::min(Angle.m_Score, aAngles[Anchor].m_Score), 0.0f) : 0.0f;
							}
							Value = TailBound.load(std::memory_order_relaxed);
							while(Value < Cutoff && !TailBound.compare_exchange_weak(Value, Cutoff, std::memory_order_relaxed))
							{
							}
						}
					}
				}
				if(!Retry)
				{
					Angle.m_Deferred = !Valid && Work.m_Pruned;
					Angle.m_TailPruned = Work.m_TailPruned;
				}
				Angle.m_Risk = Work.m_FirstRisk;
				Angle.m_Tight = Work.m_Tight;
				Angle.m_Weak = Work.m_NoGain;
				Angle.m_Tested = true;
				Angle.m_Unsafe = Work.m_Unsafe;
				Angle.m_Blocked = Work.m_Blocked;
			}
		}, true);
		for(int i = First; i < Count; ++i)
		{
			const auto &Angle = aAngles[i];
			if(Retry && !Angle.m_Deferred)
				continue;
			TailStops += !Retry && Angle.m_TailPruned;
			Tested += Angle.m_Tested;
			Search.m_Unsafe += Angle.m_Unsafe;
			Search.m_Tight += Angle.m_Tight;
			Search.m_NoGain += Angle.m_Weak;
			Search.m_Blocked += Angle.m_Blocked;
			if(Angle.m_Score > Search.m_Best)
			{
				Best = i;
				Search.m_Best = Angle.m_Score;
			}
		}
	};
	Evaluate(0);
	const int Coarse = Count;
	// Keep the coarse winner when another full pass would eat into validation.
	const bool Refine = (!Nrx && Save) || CClock::now() + std::chrono::microseconds(Budget / 4) < Search.m_Deadline;
	if(Refine && Best >= 0 && (Save || (Players <= 5 && !StrongLaunch(aAngles[Best]))))
	{
		// Probe distinct launches, including a higher arc when a flat
		// shot just grazes a freeze edge. Refine them in one parallel pass.
		std::array<float, 2> aCenters{};
		for(int n = 0; n < (int)aCenters.size(); ++n)
		{
			int Center = -1;
			for(int i = 0; i < Coarse; ++i)
			{
				if(aAngles[i].m_Score <= 0 || (Center >= 0 && aAngles[i].m_Score <= aAngles[Center].m_Score))
					continue;
				bool Distinct = true;
				for(int j = 0; j < n; ++j)
					Distinct &= std::abs(aAngles[i].m_Value - aCenters[j]) >= 7 * Degree;
				if(Distinct)
					Center = i;
			}
			if(Center < 0)
				break;
			aCenters[n] = aAngles[Center].m_Value;
			for(float Offset : {-1.f, 1.f, -2.f, 2.f, -0.5f, 0.5f})
				Candidate(aCenters[n] + Offset * Degree);
		}
	}
	else if(Best < 0 && (Search.m_Unsafe || Search.m_Blocked || Search.m_Tight))
	{
		// A narrow passage may sit entirely between two coarse angles.
		for(int i = 0; i < Coarse && Count < Coarse + 14; ++i)
			if(aAngles[i].m_Unsafe || aAngles[i].m_Blocked || aAngles[i].m_Tight)
				for(float Offset : {-1.5f, 1.5f})
					Candidate(aAngles[i].m_Value + Offset * Degree);
	}
	Rank(Coarse);
	if(Count > Coarse && CClock::now() < Search.m_Deadline)
		Evaluate(Coarse);
	if(Best < 0)
		return false;
	// Re-run finalists with changed input and timing in independent worlds.
	// An ordinary boost must survive even if Avoid cannot rescue it. A save
	// already follows its committed movement, so preserve that plan.
	const auto Deadline = Started + std::chrono::microseconds(Budget + (Players > 12 ? 500 : 300));
	int Rejected = 0;
	if(!Save)
	{
		using ECheck = CBoostSearch::ECheck;
		constexpr std::array aChecks = {ECheck::RELEASE, ECheck::BRAKE, ECheck::LATE};
		constexpr int Checks = (int)aChecks.size();
		while(Best >= 0 && Rejected < FINALISTS && CClock::now() < Deadline)
		{
			std::atomic<bool> GuardFailed{false};
			const auto &Choice = aAngles[Best];
			const bool LookAhead = CanWait && Search.m_CoastSafe && Choice.m_Gain < Strength * 1.5f;
			int BetterAt = 0;
			float BetterGain = 0;
			Pool.Run(Checks, std::min(Lanes, Checks), [&](int Worker, int Index) {
				if(GuardFailed.load(std::memory_order_relaxed))
					return;
				CEntity::CScopedMemoryReuse LaneReuse;
				CBoostSearch Check{TrialSource, Frame.Map(Worker), Local, Side, Horizon, Deadline, Held, Search.m_Motion};
				Check.m_Protected = Search.m_Protected;
				Check.m_Contacts = Search.m_Contacts;
				Check.m_ExpectedContact = Choice.m_Direct;
				Check.m_WallSwing = Search.m_WallSwing;
				Check.m_NoSuper = NoSuper;
				Check.m_aPlan = Search.m_aPlan;
				Check.m_Count = Search.m_Count;
				Check.m_pGuardFailed = &GuardFailed;
				Check.m_aCoast = Search.m_aCoast;
				if(!Check.Trial(Choice.m_Packet, false, false, aChecks[Index]))
				{
					GuardFailed.store(true, std::memory_order_relaxed);
					return;
				}
				// Only the late guard writes these results. Compare progress at
				// the same absolute tick, including the cost of waiting. Optional
				// probes must never consume the reserve for mandatory guards.
				if(aChecks[Index] != ECheck::LATE || !LookAhead)
					return;
				for(int Delay = 1; Delay <= Remaining; ++Delay)
				{
					if(Delay > 1)
					{
						// No improving trend and a good launch now. Leave the
						// remaining time for another finalist if a guard fails.
						if(Check.m_Gain <= Choice.m_Gain && Choice.m_Gain >= Strength)
							break;
						if(CClock::now() + std::chrono::microseconds(100) >= Search.m_Deadline || GuardFailed.load(std::memory_order_relaxed))
							break;
						Check.m_Clearance = 12;
						if(!Check.Trial(Choice.m_Packet, false, false, ECheck::LATE, 0, false, Delay))
							break;
					}
					const float Extra = (Check.m_aPath[EVALUATE - 1].x - aaPaths[Best][EVALUATE - 1].x) * Side;
					if(Check.m_Gain > Choice.m_Gain + 0.2f * Strength && Extra > 1.f && Check.m_Clearance >= Choice.m_Clearance)
					{
						BetterAt = Delay;
						BetterGain = Check.m_Gain;
						break;
					}
				}
			}, true);
			if(!GuardFailed.load(std::memory_order_relaxed))
			{
				if(BetterAt)
				{
					// No queued input. Re-evaluate the live state on the next tick.
					State.m_TimingStart = WindowStart;
					State.m_TimingLast = Tick;
					State.m_TimingClient = Local;
					State.m_TimingSide = Side;
					State.m_TimingAngle = Choice.m_Value;
					return false;
				}
				break;
			}
			++Rejected;
			aAngles[Best].m_Score = 0;
			if(Rejected == 1 && CClock::now() < Search.m_Deadline &&
				std::any_of(aAngles.begin(), aAngles.begin() + Count, [](const auto &A) { return A.m_Deferred; }))
				Evaluate(0, true);
			Best = -1;
			for(int i = 0; i < Count; ++i)
				if(aAngles[i].m_Score > 0 && (Best < 0 || aAngles[i].m_Score > aAngles[Best].m_Score))
					Best = i;
		}
		if(Best < 0 || Rejected >= FINALISTS || CClock::now() >= Deadline)
			return false;
	}
	State.m_TimingClient = -1;
	if(Save && ValidateSave)
	{
		// Check distinct runners-up if the best impulse loses survival time.
		for(int Attempt = 1; !ValidateSave(aAngles[Best].m_Packet); ++Attempt)
		{
			aAngles[Best].m_Score = 0;
			Best = -1;
			for(int i = 0; i < Count; ++i)
				if(aAngles[i].m_Score > 0 && (Best < 0 || aAngles[i].m_Score > aAngles[Best].m_Score))
					Best = i;
			if(Best < 0 || Attempt >= FINALISTS || CClock::now() >= Deadline)
				return false;
		}
	}
	const auto &Winner = aAngles[Best];
	CNullAuthorizedInput<CNullAuth::FEATURE_DODGING> Authorized(Game.m_NullAuth, &Input);
	if(!Authorized.Permitted())
		return false;
	if(Save)
	{
		Input.m_TargetX = Winner.m_Packet.m_TargetX;
		Input.m_TargetY = Winner.m_Packet.m_TargetY;
		return true;
	}
	Input = Winner.m_Packet;
	// Only undo a switch made by this shot. GetLastWeapon() can be a
	// previous manual choice and must never override an equipped grenade.
	if(Current != WEAPON_GRENADE && Current >= 0 && Current < WEAPON_NINJA &&
		pSelf->GetWeaponGot(Current))
	{
		State.m_BoostReturn = Current;
		State.m_BoostClientId = Local;
		State.m_BoostTick = Tick;
		State.m_ReturnMap = MapCrc();
	}
	return true;
}
