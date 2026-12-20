#include "combat.h"
#include <game/client/null/search_scope.h>
#include "authorized_input.h"
#include "parallel.h"

#include <base/mem.h>
#include <base/str.h>
#include <engine/map.h>

#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>
#include <game/client/avoid/simulation.h>
#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/laser.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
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
int SurfaceTick(CGameWorld &Source, const CCharacter &Self, vec2 Aim, vec2 &Hit, CBoostSolids *pSolids, vec2 Origin, int Limit)
{
	const auto &Map = *Source.Collision();
	const vec2 Start = Origin + Aim * (Self.GetProximityRadius() * 0.75f);
	const int Zone = Source.m_WorldConfig.m_UseTuneZones ? Map.IsTune(Map.GetMapIndex(Start)) : 0;
	const auto &Tune = *Source.GetTuning(Zone);
	vec2 From = Start;
	for(int Tick = 1; Tick <= Limit; ++Tick)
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
	const auto TestBlocked = [&](int Index) {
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
	// Scoped to one straight segment: no tile or switch state changes here.
	const int End = Map.GetPureMapIndex(To);
	const bool EndBlocked = TestBlocked(End);
	int LastCell = -1;
	bool LastBlocked = false;
	const auto Blocked = [&](int Index) {
		if(Index == End)
			return EndBlocked;
		if(Index != LastCell)
		{
			LastCell = Index;
			LastBlocked = TestBlocked(Index);
		}
		return LastBlocked;
	};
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

// Project onto the route before the return, not the reflected ray.
// A jump near its apex or a landing is not a request to reverse vertically.
vec2 BoostAxis(vec2 Initial, vec2 Coast, int Side)
{
	const float Y = Initial.y * Coast.y > 0.f ? std::copysign(std::min(std::abs(Initial.y), std::abs(Coast.y)), Coast.y) : 0.f;
	const float Forward = std::max(5.f, Coast.x * Side);
	// Gravity is not a request to accelerate straight down. Keep ascent
	// unchanged; while descending, lateral steering is the primary axis.
	return normalize(vec2(Side * Forward, std::min(Y, Forward * 0.65f)));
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
	std::array<int, 3> m_aTraffic{};
	int m_Traffic = 0;
	bool m_NextGrenade = false, m_NextBeam = false;
	std::array<vec2, GUARD_TICKS> m_aCoast{};
	std::array<vec2, GUARD_TICKS> m_aPosition{};
	CClientMask m_Contacts{};
	int m_Direct = -1;
	int m_ExpectedContact = -1;
	int m_Weapon = WEAPON_GRENADE;
	int m_MaxFlight = MAX_FLIGHT;
	int m_Eval = EVALUATE;
	int m_ReleaseAfter = 0;
	int m_React = 0;
	int m_Recovery = 0;
	bool m_AirRecovery = false;
	bool m_CanManeuver = false;
	bool m_WallSwing = false;
	bool m_NoSuper = false;
	bool m_Vertical = false;
	bool m_Blend = false;
	int m_FirstRisk = 0;
	int m_Tight = 0;
	int m_NoGain = 0;
	vec2 m_After{};
	float m_CoastTravel = 0.0f;
	float m_CoastEndY = 0.f;
	bool m_CheckCorridor = false;
	bool m_CoastSafe = true;
	float m_Best = 0.0f;
	float m_UpperScore = 0.0f;
	float m_ReloadCost = 0.f;
	bool m_LongRun = false;
	float m_ReadySpeed = 0.f;
	bool m_Retained = false;
	float m_CarrySpeed = 0.f;
	float m_Momentum = 0.f;
	float m_RunLoss = 0.f;
	bool m_Pruned = false;
	const std::atomic<float> *m_pBound = nullptr;
	const std::atomic<float> *m_pTailBound = nullptr;
	const std::atomic<bool> *m_pGuardFailed = nullptr;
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
	bool Trial(CNetObj_PlayerInput Input, bool Coast, bool Original, ECheck Check = ECheck::NORMAL, int RecoverAt = 0, bool InAir = false, int LateTicks = 0)
	{
		if(CClock::now() >= m_Deadline)
			return false;
		const int Delay = Check == ECheck::LATE ? std::max(1, LateTicks) : LateTicks;
		int BeamTarget = -1;
		const CLaser *pObserved = nullptr;
		bool HarmlessMiss = false;
		const bool Beam = m_Weapon == WEAPON_SHOTGUN;
		CGameWorld::CWeaponHitProbe Hits{m_Local, m_Weapon, m_Source.GameTick() + Delay, {}};
		CSearchScope Scope(&m_World.m_Core, &m_Map);
		m_World.CopyWorldIsolated(&m_Source, true);
		m_World.m_Core.m_NullNoSuper = m_NoSuper;

		auto &Config = m_World.m_WorldConfig;
		Config.m_PredictWeapons = Config.m_PredictTiles = Config.m_PredictDDRace = true;
		Config.m_NullPrediction = m_World.m_Core.m_IsNullPrediction = true;
		Config.m_KrxPrediction = Config.m_PredictEvents = false;
		Config.m_PredictFreeze = std::max(1, Config.m_PredictFreeze);
		// Use the beam observer to distinguish a spent miss from a self-hit via its own observer.
		m_World.m_pWeaponHitProbe = Coast || Beam ? nullptr : &Hits;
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
		bool Redirect = false;
		const bool Guard = Check != ECheck::NORMAL;
		// Test a continued grip through the launch and the initial arc even
		// when Avoid can release later. Never assume a release on the shot.
		const int Limit = Coast || Check == ECheck::HOLD_WALL ? m_Eval : Guard && !m_Vertical ? GUARD_TICKS : m_Horizon;
		bool Landed = false;
		int Ready = 0;
		int Settled = 0;
		bool Jumped = false;
		bool Pulling = false;
		bool Escaped = false;
		int EdgeTicks = 0;
		float Squeeze = 0.f;
	m_RunLoss = 0.f;
		const bool LongRun = m_LongRun && !Coast && !Guard && !Original;
		int ReadySample = -1;
		float NextWindow = 0.f;
		vec2 RunAxis(0, 0), RunStart(0, 0);
		float Cruise = 0.f;
		constexpr float MaxMomentum = 6.f;
		const vec2 InitialVelocity = pSelf->Core()->m_Vel;
		const bool Vector = Beam || m_Blend;
		const float VerticalWeight = std::clamp(std::abs(InitialVelocity.y) / 18.0f, 0.0f, 1.0f);
		const float HorizontalWeight = std::clamp(InitialVelocity.x * m_Side / 20.0f, -1.0f, 1.0f);
		for(int Step = 0; Step < Limit; ++Step)
		{
			if(m_pGuardFailed && m_pGuardFailed->load(std::memory_order_relaxed))
				return false;
			if((Step & 3) == 3)
			{
				if(CClock::now() >= m_Deadline)
					return false;
				// Another lane may have finished while this rollout was in
				// flight. From tick 12 on, clearance and edge penalties can
				// only get worse. Keep ties and defer losers for guard retries.
				if(m_pTailBound && !Guard && Step >= m_Eval && m_UpperScore <= m_pTailBound->load(std::memory_order_relaxed))
				{
					m_Pruned = true;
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
					Sample.m_Direction = m_Vertical && Age <= 4 ? 1 : 0;
				else if(Check == ECheck::BRAKE && Age <= 4)
					Sample.m_Direction = -m_Side;
			}
			// Check an existing wall grip through the launch and the pull.
			// A swing can be released independently of the direction keys.
			if((Beam && Check == ECheck::RELEASE && m_Held.m_Hook && Step > Delay) ||
				(m_WallSwing && Check != ECheck::HOLD_WALL && Step >= Delay + (Check == ECheck::BRAKE ? 6 : Check == ECheck::RELEASE ? 3 : LEAD_TICKS)))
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
			if(Step == Delay && !Coast && (pSelf->GetAttackTick() == Attack || pSelf->GetActiveWeapon() != m_Weapon))
				return false;
			if(LongRun && Step == Delay)
				ReadySample = std::clamp(Delay + pSelf->GetReloadTimer(), m_Eval, m_Horizon - 13);
			if(Beam && Step == Delay && !Coast)
			{
				// New entities are prepended. Observe only this isolated shot, not
				// a different beam already in flight or an unrelated velocity change.
				auto *pBeam = static_cast<CLaser *>(m_World.FindFirst(CGameWorld::ENTTYPE_LASER));
				if(!pBeam || pBeam->GetOwner() != m_Local || pBeam->GetWeaponType() != m_Weapon || pBeam->GetEvalTick() != m_World.GameTick())
					return false;
				pObserved = pBeam;
				pBeam->SetHitClientIdObserver(&BeamTarget);
			}
			++m_World.m_GameTick;
			pSelf->OnPredictedInput(&Sample);
			m_World.Tick();
			pSelf = m_World.GetCharacterById(m_Local);
			if(!pSelf)
				return false;
			const float Speed = pSelf->Core()->m_Vel.x * m_Side;
			if(!Coast && m_Traffic && Step < GUARD_TICKS)
			{
				for(int n = 0; n < m_Traffic; ++n)
				{
					auto *pOther = m_World.GetCharacterById(m_aTraffic[n]);
					if(!pOther)
						return false;
					const vec2 Delta = pOther->m_Pos - pSelf->m_Pos;
					const float Gap = Frozen(*pOther) ? 28.f : 34.f;
					if(dot(Delta, Delta) < Gap * Gap || pOther->Core()->HookedPlayer() == m_Local)
						return false;
				}
			}
			if(Coast)
			{
				m_aCoast[Step] = pSelf->Core()->m_Vel;
				m_aPosition[Step] = Before;
				if(m_CoastSafe)
					m_CoastSafe = !Unsafe(m_World, *pSelf, Before);
				m_CoastTravel = (pSelf->m_Pos.x - Start) * m_Side / m_Eval;
				m_CoastEndY = pSelf->m_Pos.y;
				continue;
			}
			if(Step < GUARD_TICKS)
				m_aPath[Step] = pSelf->m_Pos;
			if(!Step)
				Ready = std::max(GUARD_TICKS + 1, pSelf->GetReloadTimer() + 4);
			bool Freeze = false;
			int Gap = 12;
			if(Unsafe(m_World, *pSelf, Before, m_Vertical || Step < GUARD_TICKS || RecoverAt ? &Gap : nullptr, &Freeze))
			{
				++m_Unsafe;
				m_FirstRisk = Step + 1;
				// A late ordinary freeze on held input may be avoidable.
				// Validate ground braking after reload or a complete airborne
				// escape with the air jump and hook actually available.
				if(Freeze && !m_Vertical && !Guard && !Original && !RecoverAt && m_React >= 5 && Step >= GUARD_TICKS)
				{
					if(m_CanManeuver && !pSelf->IsGrounded() && pSelf->Core()->m_Vel.y > 0.0f)
					{
						m_AirRecovery = true;
						m_Recovery = std::max({m_Eval, m_Count + 1, Step - m_React});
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
			if(m_Vertical && (Gap < SAFE_GAP || (Velocity.y < -3.f && std::abs(pSelf->Core()->m_Vel.y) < 0.1f)))
				return false;
			if(Gap < SAFE_GAP)
				++EdgeTicks;
			m_Clearance = std::min(m_Clearance, Gap);
			if(RecoverAt && !InAir && Step >= RecoverAt)
				Settled = pSelf->IsGrounded() && std::abs(Speed) < 2.0f ? Settled + 1 : 0;
			if(Impact < 0)
			{
				if(Beam && BeamTarget >= 0)
				{
					if(BeamTarget != m_Local || std::abs(Speed) > 1000.f)
						return false;
					Hits.m_Detonated = true;
					Hits.m_Hits.set(m_Local);
				}
				if(!Hits.m_Detonated)
				{
					if(Step + 1 - Delay >= m_MaxFlight)
					{
						// Reversing can dodge a vertical return. Never count that as a
						// boost. It only passes a changed-input safety check once the
						// observed beam is spent and the alternate path remains safe.
						if(m_Vertical || LateTicks > 0 || !Beam || (Check != ECheck::BRAKE && Check != ECheck::RELEASE))
							return false;
						for(auto *pEnt = m_World.FindFirst(CGameWorld::ENTTYPE_LASER); pEnt; pEnt = pEnt->TypeNext())
							if(pEnt == pObserved && static_cast<CLaser *>(pEnt)->GetEnergy() >= 0.f)
								return false;
						HarmlessMiss = true;
					}
					continue;
				}
				// Only a measured direct contact can replace solid terrain. A splash
				// hit on a bystander is not evidence that the projectile hit a tee.
				const bool Solid = Beam || m_Map.CheckPoint(Hits.m_DetonationPos);
				if(!Solid && Hits.m_DirectTee >= 0 && m_Contacts.test(Hits.m_DirectTee))
					m_Direct = Hits.m_DirectTee;
				if((Guard && m_ExpectedContact >= 0 && m_Direct != m_ExpectedContact) ||
					!Hits.m_Hits.test(m_Local) || (!Original && ((Hits.m_Hits & m_Protected).any() ||
					(!Solid && m_Direct < 0) || (!Vector && (Before.x - Hits.m_DetonationPos.x) * m_Side <= 0.0f))))
					return false;
				Impact = Step;
				vec2 Axis = m_Vertical ? vec2(0, -1) : Vector ? BoostAxis(InitialVelocity, m_aCoast[Step], m_Side) : vec2(m_Side, 0.f);
				const vec2 After = pSelf->Core()->m_Vel;
				const vec2 Delta = After - m_aCoast[Step];
				// Trading fall speed for a real horizontal launch is useful even
				// if the total speed drops. Require progress again at evaluation.
				Redirect = m_Blend && !m_Vertical && InitialVelocity.y >= 5.f && m_Held.m_Direction == m_Side &&
					m_aCoast[Step].y >= 3.f && Delta.y < 0.f && Delta.x * m_Side >= 2.f &&
					After.x * m_Side >= 2.f && m_Direct < 0;
				if(Redirect)
					Axis = vec2(m_Side, 0.f);
				const float Along = dot(Delta, Axis);
				const bool Compare = !Guard || Check == ECheck::LATE;
				// Discount gravity during flight: the impulse must actually improve
				// ascent versus launch, not merely beat a slowing coast.
				if(m_Vertical && (After.y > InitialVelocity.y - 1.5f || (Compare && (std::abs(Delta.x) > 0.2f || Along < 2.f)) || m_Direct >= 0))
					return false;
				if(Vector && Compare && (Delta.x * m_Side < (std::abs(Axis.y) > 0.7f ? -1.5f : -0.75f) || Along < 0.45f || (!Redirect && length(After) <= length(m_aCoast[Step])) ||
					(std::abs(Axis.y) > 0.35f && Axis.y * After.y < -0.5f)))
					return false;
				if(!Original && (Beam || Step - Delay >= 3) && Guard && Check != ECheck::LATE && dot(After - Velocity, Axis) < 0.25f)
					return false;
				if(Check == ECheck::LATE)
				{
					m_Gain = Along;
					m_Impact = Step + 1;
				}
				if(Guard && m_Direct >= 0 && Speed - m_aCoast[Step].x * m_Side <= 0.45f)
					return false;
				if(Guard)
					continue;
				m_After = pSelf->Core()->m_Vel;
				Gain = Along;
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
			// Do not veto a useful flight for an ordinary wall beyond reload.
			// A real stop still loses carry. Never rely on a rescue after it.
			if(Step > Impact && !Landed)
				Landed = pSelf->IsGrounded() && pSelf->Core()->m_Vel.y >= 0.0f;
			const bool LateWall = LongRun && !m_Vertical && !RecoverAt && Step > ReadySample && Step >= Impact + 12;
			if(!Original && (!RecoverAt || Step < RecoverAt) && (((!Landed || Step < GUARD_TICKS) && !LateWall && Velocity.x * m_Side > 3.0f && Speed < 0.1f) ||
				(Velocity.y < -3.0f && std::abs(pSelf->Core()->m_Vel.y) < 0.1f)))
			{
				++m_Blocked;
				return false;
			}
			// Prefer a clear route along the requested side, not peak speed into
			// a step. Reuse the rollout; no extra world ticks or rescue inputs.
			const int AgeAfterHit = Step - Impact;
			if(LongRun && !m_Vertical && AgeAfterHit > 0 && AgeAfterHit < 32 && (!RecoverAt || Step < RecoverAt))
			{
				const float Weight = std::min(1.f, (32 - AgeAfterHit) / 18.f);
				const vec2 P = pSelf->m_Pos;
				if(Velocity.x * m_Side > 3.f && std::abs(Speed) < 0.1f)
				{
					const float X = P.x + m_Side * 16.f;
					if(m_Map.CheckPoint(X, P.y) || m_Map.CheckPoint(X, P.y - 14.f) || m_Map.CheckPoint(X, P.y + 14.f))
						m_RunLoss = std::max(m_RunLoss, Weight * std::min(24.f, 8.f + Velocity.x * m_Side));
				}
				else if(Speed > 5.f && AgeAfterHit <= 24 && !(AgeAfterHit & 1) && m_RunLoss < 6.f * Weight)
				{
					// Detect a new lip within eight units of the body. Continuous
					// floors/ceilings are not obstacles in the direction of travel.
					const float X = P.x + m_Side * 24.f;
					for(float Y : {P.y + 22.f, P.y - 22.f})
						if(m_Map.CheckPoint(X, Y) && !m_Map.CheckPoint(P.x, Y) && !m_Map.CheckPoint(X, P.y))
							m_RunLoss = std::max(m_RunLoss, 6.f * Weight);
				}
			}
			// Penalize only extra displacement toward a nearby surface relative
			// to coasting. Running on the floor is not itself a low-clearance shot.
			if(m_CheckCorridor && Step < m_Eval && ((Step - Impact) & 1) == 0)
			{
				const vec2 P = pSelf->m_Pos;
				const float Y = Step + 1 == m_Eval ? m_CoastEndY : m_aPosition[Step + 1].y;
				const float Push = P.y - Y;
				if(std::abs(Push) > 1.f)
				{
					const float Sign = Push < 0.f ? -1.f : 1.f;
					for(float Depth : {18.f, 26.f, 38.f, 50.f})
					{
						const float ProbeY = P.y + Sign * Depth;
						if(m_Map.CheckPoint(P.x + m_Side * 13.f, ProbeY) || m_Map.CheckPoint(P.x, ProbeY))
						{
							Squeeze = std::max(Squeeze, std::min(1.f, std::abs(Push) / 10.f) * (54.f - Depth) * 0.4f);
							break;
						}
					}
				}
			}
			// Score actual retained movement in this rollout. A high velocity
			// into a wall cannot replace distance gained after the reload.
			if(LongRun && Step == ReadySample)
			{
				m_ReadySpeed = dot(pSelf->Core()->m_Vel, RunAxis);
				// An opportunity, not a queued shot. Use only this rollout's
				// geometry at reload, not another speculative search tree.
				if(!RecoverAt && !m_Vertical && !m_Held.m_Hook && m_ReadySpeed > 4.f &&
					pSelf->GetReloadTimer() == 0 && !Frozen(*pSelf))
				{
					const vec2 P = pSelf->m_Pos;
					if(m_NextGrenade && pSelf->GetWeaponGot(WEAPON_GRENADE) && pSelf->GetWeaponAmmo(WEAPON_GRENADE) &&
						(m_Map.CheckPoint(P.x - 36.f * m_Side, P.y + 22.f) || m_Map.CheckPoint(P.x - 44.f * m_Side, P.y)))
						NextWindow = 0.65f;
					else if(m_NextBeam && pSelf->GetWeaponGot(WEAPON_SHOTGUN) && pSelf->GetWeaponAmmo(WEAPON_SHOTGUN))
					{
						const auto &Tune = *m_Source.GetTuning(pSelf->GetOverriddenTuneZone());
						const float Reach = Tune.m_LaserReach;
						if(Tune.m_LaserBounceNum > 0 && Reach >= 160.f &&
							(m_Map.CheckPoint(P.x + m_Side * 80.f, P.y) || m_Map.CheckPoint(P.x + m_Side * 38.f, P.y - 64.f)))
							NextWindow = 0.35f;
					}
				}
			}
			if(LongRun && Step == ReadySample + 12)
			{
				const float DistanceRate = dot(pSelf->m_Pos - RunStart, RunAxis) / (Step + 1 - m_Eval);
				m_CarrySpeed = dot(pSelf->Core()->m_Vel, RunAxis);
				// Only the fast-path gate uses ramp-adjusted speed. The score still
				// compares actual travel, including any loss to the velocity ramp.
				m_Retained = false;
				if(!m_Blend && !m_Vertical && !RecoverAt && !m_Held.m_Hook && m_Direct < 0 &&
					Cruise > 0.f && std::min(m_ReadySpeed, m_CarrySpeed) >= Cruise - 0.1f && Cruise >= m_After.x * m_Side - 0.1f)
				{
					const auto &Tune = *m_Source.GetTuning(pSelf->GetOverriddenTuneZone());
					const float Ramp = VelocityRamp(Cruise * 50.f, Tune.m_VelrampStart, Tune.m_VelrampRange, Tune.m_VelrampCurvature);
					m_Retained = Ramp < 1.f && DistanceRate >= Cruise * Ramp - 0.25f;
				}
				const float Sustained = 0.40f * DistanceRate + 0.30f * m_ReadySpeed + 0.30f * m_CarrySpeed;
				// A brief spike followed by a stop cannot fund the next impulse.
				// Only price lost forward momentum, not gravity at a jump apex.
				const float Loss = m_Vertical ? 0.f : std::max(0.f, std::min(Cruise, m_ReadySpeed) - m_CarrySpeed) * std::abs(RunAxis.x);
				// Discount reversed motion, collision losses and recovery-only arcs.
				// Cap the optimistic correction so pruning stays sound.
				m_Momentum = std::clamp((m_CarrySpeed > 3.f && DistanceRate > 3.f ? NextWindow : 0.f) + 0.65f * Sustained - 0.42f * Cruise - 0.23f * std::max(0.f, dot(InitialVelocity, RunAxis)) - 0.21f * Loss, -10.f, RecoverAt ? 0.f : MaxMomentum);
				// Do not eliminate the only safe launch solely because both paths
				// reach a wall or the apex of a jump after the useful impulse.
				m_Momentum = std::max(m_Momentum, -0.5f * std::max(0.f, Score));
				Score += m_Momentum;
				m_UpperScore += m_Momentum - MaxMomentum;
			}
			if(Step + 1 == m_Eval)
			{
				const float Travel = (pSelf->m_Pos.x - Start) * m_Side / m_Eval;
				// Score the useful speed after drag and the distance actually
				// gained. During a reversal the first few ticks can still be
				// backwards. Reward a faster turn once the chosen side wins.
				const vec2 Axis = m_Vertical ? vec2(0, -1) : Vector && !Redirect ? BoostAxis(InitialVelocity, m_aCoast[Impact], m_Side) : vec2(m_Side, 0.f);
				if(LongRun)
				{
					// Use one route for both weapons; do not reward falling after a jump.
					RunAxis = m_Vertical ? vec2(0, -1) : m_Blend && !Redirect ? BoostAxis(InitialVelocity, m_aCoast[Step], m_Side) : vec2(m_Side, 0);
					RunStart = pSelf->m_Pos;
					Cruise = std::max(0.f, dot(pSelf->Core()->m_Vel, RunAxis));
				}
				const float Forward = Travel - m_CoastTravel;
				const float Progress = Vector ? Forward * Axis.x * m_Side + Axis.y * (pSelf->m_Pos.y - m_CoastEndY) / m_Eval : Forward;
				if(Redirect && (Forward <= 0.f || Speed <= 0.f))
					return false;
				if(Vector && (Forward < (std::abs(Axis.y) > 0.7f ? -0.75f : -0.25f) || Progress <= 0.f))
					return false;
				const float AlongY = InitialVelocity.y < 0 ? -1.0f : 1.0f;
				const float Carry = (m_After.y - m_aCoast[Impact].y) * AlongY;
				// Discount a launch that immediately runs into another body.
				// Travel and Speed come from the simulated world, not the radial estimate.
				Score = Gain - Squeeze - m_ReloadCost + Travel + (0.65f + HorizontalWeight * 0.2f) * Speed +
					0.4f * Progress + (Vector ? 0.45f * Axis.y * (pSelf->Core()->m_Vel.y - m_aCoast[Step].y) +
					0.6f * (Progress - Forward) : VerticalWeight * 0.22f * Carry) - 0.12f * Impact - (m_Direct >= 0 ? 1.0f : 0.0f);
				if(!Original && ((!Vector && Travel <= 0 && Speed <= 0) || (m_CoastSafe &&
					(Progress < 0 || (Progress == 0 && Speed <= m_aCoast[Step].x * m_Side)))))
				{
					++m_NoGain;
					return false;
				}
				// Include the largest possible tail bonus until it is known.
				m_UpperScore = Score + (LongRun ? MaxMomentum : 0.f) - ((12 - m_Clearance) * 0.08f + (RecoverAt ? 4.0f : 0.0f) + 0.15f * EdgeTicks);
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
			return (Impact >= 0 || HarmlessMiss) && CClock::now() < m_Deadline;
		if(Coast)
			return true;
		if(RecoverAt && (InAir ? !Escaped : Settled < 6))
			return false;
		Score -= (12 - m_Clearance) * 0.08f + (RecoverAt ? 4.0f : 0.0f) + 0.15f * EdgeTicks;
		// Completing the native rescue is meaningful even when it loses
		// forward speed. A failed trial must never be scored as zero.
		if(Impact < 0 || CClock::now() >= m_Deadline)
			return false;
		// Only discount at the end so earlier pruning remains an upper bound.
		if(LongRun)
			Score -= std::min(m_RunLoss, 0.65f * std::max(0.f, Score));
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
		if((OpenKrx::NrxProfileActive() ? g_Config.m_NrxBoostPause : g_Config.m_NullBoostPause) &&
			(g_Config.m_NullGrenadeBoost || g_Config.m_NullBindGrenadeBoost || (OpenKrx::NrxProfileActive() && g_Config.m_NrxBindGrenadeBoost > 0)))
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
	if(Save ? (!g_Config.m_NullGrenadeBoost || (!Nrx && !g_Config.m_NullBoostSave)) : (!g_Config.m_NullGrenadeBoost && State.m_BoostReturn < 0))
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
		else if(Tick > State.m_BoostTick && Current == State.m_ReturnFrom)
		{
			// This is a persistent selection. Only a shot returns true and
			// requests restoration of the pre-shot input at the controls footer.
			Input.m_WantedWeapon = State.m_BoostReturn + 1;
		}
		return false;
	}

	// Physical controls are the only source of intent. Assistants may change
	// the trajectory we must validate but never the side we accelerate toward.
	const int ManualSide = (Controls.m_aInputDirectionRight[Slot] != 0) - (Controls.m_aInputDirectionLeft[Slot] != 0);
	const bool Vertical = !ManualSide && !Save && !Controls.m_aInputDirectionRight[Slot] && Held.m_Jump &&
		!Held.m_Hook && !Input.m_Hook && !pSelf->IsGrounded() && pSelf->Core()->m_Vel.y < -5.f && std::abs(pSelf->Core()->m_Vel.x) < 1.f;
	// Geometry needs a nonzero mirror sign. Never send it as input.
	const int Side = Vertical ? 1 : ManualSide;
	if(!Save)
	{
		// Count the physical jump press too, before its first airborne snapshot.
		const int Keys = ManualSide + 4 * !!Held.m_Jump + 8 * !!Held.m_Hook;
		if(State.m_MovementClient != Local || State.m_MovementKeys != Keys || Tick < State.m_MovementTick || Tick > State.m_MovementTick + 1)
			State.m_SteadyTicks = 1;
		else if(Tick != State.m_MovementTick)
			State.m_SteadyTicks = std::min(16, State.m_SteadyTicks + 1);
		State.m_MovementClient = Local;
		State.m_MovementTick = Tick;
		State.m_MovementKeys = Keys;
	}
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
	const bool PauseEnabled = Nrx ? g_Config.m_NrxBoostPause : g_Config.m_NullBoostPause;
	const bool Strict = Save || Vertical;
	bool CheckTraffic = false;
	if(PauseEnabled && Pause.m_Local == Local)
	{
		const int Now = Client()->GameTick(Slot);
		CheckTraffic = Pause.m_Crowded || Now < Pause.m_CrowdUntil;
		if(Pause.m_Crowded && Strict)
			return false;
		if(Pause.m_Hooked)
			return false;
		if(Now < Pause.m_HookUntil)
			return false;
		if(Now < Pause.m_HammerUntil)
			return false;
		if(Strict && Now < Pause.m_CrowdUntil)
			return false;
	}
	if(PauseEnabled)
	{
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
	}
	if(pSelf->GetReloadTimer() || (!Save && pServer->GetReloadTimer()))
		return false;
	// A persistent selection can survive respawn even though that weapon
	// is no longer owned. HandleWeaponSwitch cannot queue such a request.
	// Never clear live controls or override a fresh manual selection.
	const int Wanted = Input.m_WantedWeapon;
	const bool Unowned = !Save && Wanted > 0 && Wanted <= WEAPON_NINJA && Wanted != Current + 1 &&
		Wanted == Held.m_WantedWeapon && Wanted == Last.m_WantedWeapon && State.m_SteadyTicks >= 2 &&
		!pSelf->GetWeaponGot(Wanted - 1) && !pServer->GetWeaponGot(Wanted - 1);
	if(pSelf->DiagnosticQueuedWeapon() >= 0 || (!Save && (pSnap->m_Weapon != Current ||
		pServer->GetActiveWeapon() != Current || (Wanted && Wanted != Current + 1 && !Unowned))))
	{
		return false;
	}
	if(Input.m_Hook && pSelf->Core()->m_HookState != HOOK_GRABBED)
		return false;
	auto Shot = Input;
	auto Scatter = Input;
	if(Unowned)
		Shot.m_WantedWeapon = Scatter.m_WantedWeapon = 0;
	bool Grenade = pSelf->GetWeaponGot(WEAPON_GRENADE) && pSelf->GetWeaponAmmo(WEAPON_GRENADE);
	bool Shotgun = !Save && (Nrx ? g_Config.m_NrxBoostShotgun : g_Config.m_NullBoostShotgun) &&
		Source.m_WorldConfig.m_IsDDRace && !Source.m_WorldConfig.m_OldLaser && !Source.m_WorldConfig.m_IsVanilla &&
		pSelf->GetWeaponGot(WEAPON_SHOTGUN) && pSelf->GetWeaponAmmo(WEAPON_SHOTGUN);
	if(!Grenade && !Shotgun)
		return false;
	if(!Save)
	{
		State.m_BoostSearchTick = Tick;
		const bool Auto = Nrx ? g_Config.m_NrxBoostAuto : (g_Config.m_NullBoostAuto && g_Config.m_NullGodModeAutoWeapon);
		const auto Prepare = [&](int Weapon, CNetObj_PlayerInput &Packet) {
			if(Current != Weapon)
			{
				if(!Auto)
					return false;
				const auto Switch = OpenKrx::ImmediateWeaponSwitch(Game, Local, Packet, Weapon);
				if(!Switch)
					return false;
				Switch->Apply(Packet);
			}
			Packet.m_Fire = (Last.m_Fire + (Last.m_Fire & 1) + CNullPlanner::FIRE_STEP) & INPUT_STATE_MASK;
			return true;
		};
		Grenade = Grenade && Prepare(WEAPON_GRENADE, Shot);
		Shotgun = Shotgun && Prepare(WEAPON_SHOTGUN, Scatter);
		if(!Grenade && !Shotgun)
			return false;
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
	bool ClearRun = !Save && !Input.m_Hook && !Held.m_Hook &&
		!Input.m_Jump && pSelf->IsGrounded();
	bool NoSuper = true;
	for(auto *pEntity = Source.FindFirst(CGameWorld::ENTTYPE_CHARACTER); pEntity; pEntity = pEntity->TypeNext())
	{
		++Players;
		if(ClearRun && pEntity != pSelf)
		{
			const vec2 Delta = pEntity->m_Pos - pSelf->m_Pos;
			if(dot(Delta, Delta) <= 384.f * 384.f)
				ClearRun = false;
		}
		NoSuper &= !static_cast<CCharacter *>(pEntity)->Core()->m_Super;
	}
	// Leave time for the three parallel safety checks, including on crowded
	// servers where a single complete world tick costs considerably more.
	const int Budget = Save ? (Players > 20 ? 1550 : Players > 5 ? 1050 : 720) :
		Players > 20 ? 1350 : Players > 12 ? 925 : Players > 5 ? 760 : 595;
	// Legit has no preset bank: the GodMode fields still contain the last
	// selected planner's values. Keep the full weapon safety rollout.
	const bool Legit = !Nrx && g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT;
	const int AvoidHorizon = Legit ? CNullLegitAvoid::HORIZON : g_Config.m_NullGodModeHorizon;
	const int Horizon = std::max(75, AvoidHorizon);
	CBoostSearch Search{TrialSource, *pMap, Local, Side, Horizon,
		Started + std::chrono::microseconds(Budget), Held, (Save || Nrx) ? CNullMotion{} : m_Motion};
	Search.m_NoSuper = NoSuper;
	Search.m_ReleaseAfter = Nrx && Save ? ReleaseAfter : 0;
	// Never rely on future Null GodMode corrections in the NRX pipeline.
	const bool Steering = !Nrx && Game.m_GodMode.OwnsMovement();
	// Quick stop only changes neutral input; it is not steering while held.
	auto SteeringMotion = Search.m_Motion;
	SteeringMotion.m_Stop = false;
	const bool Steady = !Save && !Steering && !SteeringMotion.Active() && Held.m_Direction == ManualSide && Input.m_Direction == ManualSide &&
		Input.m_Hook == Held.m_Hook && Input.m_Jump == Held.m_Jump && Velocity.x * Side >= -0.5f;
	if(Vertical && (!Steady || State.m_SteadyTicks < 2))
		return false;
	const bool Blend = Vertical || (Steady && std::abs(Velocity.y) >= 5.f && State.m_SteadyTicks >= 2);
	const int LeadTicks = Save ? LEAD_TICKS : (Nrx ? g_Config.m_NrxBoostLead : g_Config.m_NullBoostLead);
	const int FlightLimit = Save ? MAX_FLIGHT : std::min(LeadTicks, Steady ? State.m_SteadyTicks + 1 : 2);
	// A straight single return needs two stable samples; retain the stricter
	// gate for swings and multi-bounce shots.
	Shotgun = Shotgun && Steady && State.m_SteadyTicks >= (Input.m_Hook ? 3 : 2);
	if(!Grenade && !Shotgun)
		return false;
	Search.m_Eval = Shotgun ? GUARD_TICKS : EVALUATE;
	// Never infer a clear lane from an incomplete prediction world. For
	// sparse traffic protect nearby players from blast and direct contact,
	// then check their simulated separation on each finalist and guard.
	if(CheckTraffic)
	{
		if(!Steady || Input.m_Hook || !g_Config.m_KrxPredictionPlayers || State.m_SteadyTicks < 2)
			return false;
		const float Radius = (Nrx ? g_Config.m_NrxBoostRadius : g_Config.m_NullBoostRadius) * 32.f + 48.f;
		for(int Id = 0; Id < MAX_CLIENTS; ++Id)
		{
			const auto &Other = Game.m_Snap.m_aCharacters[Id];
			if(Id == Local || !Other.m_Active)
				continue;
			const vec2 Offset = vec2(Other.m_Cur.m_X, Other.m_Cur.m_Y) - pSelf->m_Pos;
			auto *pOther = Source.GetCharacterById(Id);
			const vec2 SnapshotDelta = vec2(Other.m_Cur.m_X - pSnap->m_X, Other.m_Cur.m_Y - pSnap->m_Y);
			if(dot(SnapshotDelta, SnapshotDelta) > Radius * Radius && dot(Offset, Offset) > Radius * Radius &&
				(!pOther || distance(pSelf->m_Pos, pOther->m_Pos) > Radius))
				continue;
			if(!pOther)
				return false;
			if(!pOther->CanCollide(Local))
				continue;
			if(Search.m_Traffic >= (int)Search.m_aTraffic.size())
				return false;
			const vec2 Delta = pOther->m_Pos - pSelf->m_Pos;
			const vec2 Relative = pOther->Core()->m_Vel - Velocity;
			if(!Frozen(*pOther) && (dot(Delta, Delta) < 48.f * 48.f ||
				(dot(Delta, Relative) < 0.f && std::abs(Delta.y) < 45.f && Delta.x * Side > 0.f)))
				return false;
			Search.m_aTraffic[Search.m_Traffic++] = Id;
			Search.m_Protected.set(Id);
		}
	}
	if(!Nrx && !Save && g_Config.m_NullGodMode && !Game.m_NullHud.SuspendAvoid() && (Legit || g_Config.m_NullGodModeFreezeCost > 0) &&
		Game.m_NullAuth.ModuleReady() && Game.m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE) &&
		(g_Config.m_NullAvoidMode == CNullAvoidModes::GOD || Game.m_NullAuth.Feature(CNullAuth::FEATURE_V4)) &&
		m_Motion.m_Cling < 0 && m_Motion.m_Balance < 0 && !m_Motion.m_AnchorTicks && !m_Motion.m_JukeDirection &&
		(!Input.m_Hook || pSelf->Core()->HookedPlayer() < 0))
	{
		// Boost, Overdrive and God run the same planner with separate banks.
		// Legit can brake but cannot initiate an air jump or a hook. Never
		// assume an early wall release: Legit only cuts as a last resort.
		const int React = Legit ? AvoidHorizon : g_Config.m_NullGodModeReact;
		Search.m_React = std::clamp(React - 2, 0, std::min(12, AvoidHorizon - 1));
		Search.m_CanManeuver = !Legit && Search.m_React >= 5;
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
	if(Vertical)
		Search.m_React = 0;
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
		float m_Momentum = 0, m_ReadySpeed = 0, m_CarrySpeed = 0, m_RunLoss = 0;
		bool m_Retained = false;
		float m_Gain = 0;
		int m_Impact = 0;
		int m_Clearance = 0;
		int m_Unsafe = 0;
		int m_Blocked = 0;
		int m_Weapon = WEAPON_GRENADE;
		bool m_Deferred = false;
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
		if(!Grenade || (Vertical && Angle != pi / 2.f) || Count >= (int)aAngles.size() || CClock::now() >= Search.m_Deadline)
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
		const int Flight = SurfaceTick(Source, *pSelf, normalize(vec2(Packet.m_TargetX, Packet.m_TargetY)), Hit, Regular ? &Solids : nullptr, Pos, FlightLimit);
		if(ContactTick && (!Flight || ContactTick < Flight))
			aAngles[Count++] = {Angle, Packet, Contact, ContactTick};
		else if(Flight)
			aAngles[Count++] = {Angle, Packet, Hit, Flight};
	};
	const bool Continuing = !Vertical && !Save && State.m_TimingClient == Local && State.m_TimingSide == Side &&
		State.m_TimingLast == Tick - 1 && Tick <= State.m_TimingDue && State.m_SteadyTicks >= 2;
	// Never move the promised peak farther away on a fresh prediction.
	const int Remaining = Continuing ? State.m_TimingDue - Tick : TIMING_WINDOW;
	const bool CanWait = !Vertical && Remaining > 0 && Steady && State.m_SteadyTicks >= (Input.m_Hook ? 5 : 2) &&
		Input.m_Direction == Held.m_Direction && Input.m_Hook == Held.m_Hook && Input.m_Jump == Held.m_Jump;
	// A delayed angle is just one candidate. Rebuild its packet from the
	// current controls, rerank it and require the complete rollout again.
	if(Continuing && Grenade && State.m_TimingWeapon == WEAPON_GRENADE)
		Candidate(State.m_TimingAngle);
	if(Save)
	{
		const float Base = std::atan2((float)Input.m_TargetY, -Side * (float)Input.m_TargetX);
		for(float Offset : {2.0f, -2.0f, 5.0f, -5.0f})
			Candidate(Base + Offset * Degree);
	}
	if(Blend)
		Candidate(std::copysign(pi / 2.f, -Velocity.y));
	// At ramp speed, seed the edge of full explosion strength before
	// coarse binning instead of discovering it in a second worker pass.
	if(ClearRun && Steady && Grenade && !Blend && Velocity.x * Side > 20.f)
	{
		const float FloorGap = (TileY + 1) * 32.f - Pos.y;
		if(FloorGap > 0.f && FloorGap < 32.f)
		{
			const float Edge = std::asin((FloorGap + 0.5f) / 48.f);
			for(float Offset : {-1.f, -0.5f, 0.f, 0.5f, 1.f, 1.5f, 2.f})
				Candidate((std::round(Edge / Degree * 2.f) * 0.5f + Offset) * Degree);
		}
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
	const auto Face = [&](vec2 Point, float Reach = 140.f) {
		vec2 Delta = Point - Pos;
		if(Count >= 55 || Delta.x * Side > Lead)
			return;
		const float Distance = length(Delta);
		if(Distance > Reach)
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
	if(!Count && !Shotgun && (Save || FlightLimit <= 1))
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

	// Probe the predicted landing surface behind the tee, including
	// floors below the local four-tile scan. SurfaceTick still owns range.
	if(Grenade && Blend && !Vertical && Velocity.y >= 5.f && !Input.m_Hook && FlightLimit >= 3 && Count < 55)
	{
		for(int Step = FlightLimit - 1; Step >= 2; --Step)
		{
			const vec2 Future = Search.m_aPosition[Step];
			const int Y = (int)std::floor((Future.y + 16.f + std::max(0.f, Search.m_aCoast[Step - 1].y)) / 32.f);
			if(Y <= TileY || Y >= pMap->GetHeight())
				continue;
			bool Found = false;
			for(float Offset : {42.f, 26.f, 56.f})
			{
				const float Target = Future.x - Side * Offset;
				const int X = (int)std::floor(Target / 32.f);
				if(X >= 0 && X < pMap->GetWidth() && Solid(X, Y) && !Solid(X, Y - 1))
				{
					Face(vec2(Target, Y * 32.f + 0.5f), 240.f);
					Found = true;
				}
			}
			if(Found)
				break;
		}
	}
	// Intercept the position at detonation, including ramp, vertical
	// momentum, gravity and hook. A lead is only an aim for this packet:
	// future key presses are never queued or replayed.
	// Match each future tee position to surfaces reached by a projectile
	// at the same time. The owner moves after projectile processing, so
	// position[0] belongs to impact tick one. Include both sides of a ledge.
	const float Muzzle = pSelf->GetProximityRadius() * 0.75f;
	const float PerTick = (float)LocalTune.m_GrenadeSpeed / Source.GameTickSpeed();
	for(int Step = 0; Grenade && Step < (Save ? LEAD_TICKS : FlightLimit); ++Step)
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
	if(!Count && !Shotgun)
		return false;
	const float Strength = Source.GetTuning(pSelf->GetOverriddenTuneZone())->m_ExplosionStrength;
	// Ignore marginal ordinary launches before ranking the finalists.
	// A native rescue keeps its own measured baseline, even at low speed.
	if(!Save)
		Search.m_MinGain = 0.5f * Strength;
	const float ShotgunStrength = LocalTune.m_ShotgunStrength;
	const auto *pWeaponTune = Source.GetTuning(pSelf->GetOverriddenTuneZone());
	const auto ReloadCost = [&](int Weapon) {
		if(!Grenade || !Shotgun)
			return 0.f;
		const float Extra = pWeaponTune->GetWeaponFireDelay(Weapon) -
			std::min(pWeaponTune->GetWeaponFireDelay(WEAPON_SHOTGUN), pWeaponTune->GetWeaponFireDelay(WEAPON_GRENADE));
		return std::min(5.f, Extra * Source.GameTickSpeed() * 0.10f);
	};
	const int BounceTicks = std::max(1, 1 + (int)(Source.GameTickSpeed() * (float)LocalTune.m_LaserBounceDelay / 1000.f));
	// Geometry only seeds the search. Native CLaser resolves actual tee hits,
	// tune zones, bounce energy, movement restrictions and tick ordering.
	const auto BeamSeed = [&](vec2 Origin, int Delay, float Angle, CAngle &Result, CClock::time_point Stop) {
		auto Packet = Scatter;
		Packet.m_TargetX = round_to_int(1000 * Side * std::cos(Angle));
		Packet.m_TargetY = round_to_int(1000 * std::sin(Angle));
		vec2 Dir = normalize(vec2(Packet.m_TargetX, Packet.m_TargetY));
		float Energy = LocalTune.m_LaserReach;
		const int Bounces = std::min(3, (int)LocalTune.m_LaserBounceNum);
		for(int n = 1; n <= Bounces && Energy > 0; ++n)
		{
			if(n > 1 && !Vertical && State.m_SteadyTicks < 3)
				break;
			const int Step = Delay + n * BounceTicks - 1;
			if(Step >= GUARD_TICKS - 1 || CClock::now() >= Stop)
				break;
			vec2 End, Tile;
			int TeleNr = 0;
			const int Hit = pMap->IntersectLineTeleWeapon(Origin, Origin + Dir * Energy, &Tile, &End, pMap->TeleLayer() ? &TeleNr : nullptr);
			if(Hit <= 0 || Hit == TILE_TELEINWEAPON)
				break;
			vec2 Delta = Dir * 4.f;
			pMap->MovePoint(&End, &Delta, 1.f, nullptr);
			Energy -= distance(Origin, End) + LocalTune.m_LaserBounceCost;
			Origin = End;
			Dir = normalize(Delta);
			const vec2 Pull = End - Search.m_aPosition[Step];
			const float Along = -dot(Pull, Dir);
			const float MissBy = length(Pull + Dir * std::clamp(Along, 0.f, std::max(0.f, Energy)));
			if(MissBy > 32.f || Energy <= 0 || dot(Pull, Pull) < 1.f)
				continue;
			const vec2 Axis = Vertical ? vec2(0, -1) : BoostAxis(Velocity, Search.m_aCoast[Step], Side);
			const float Gain = ShotgunStrength * (Blend && !Vertical && Velocity.y >= 5.f && Search.m_aCoast[Step].y >= 3.f && Pull.y < 0.f ?
				Pull.x * Side : dot(Pull, Axis)) / length(Pull);
			if(Gain < 0.4f * ShotgunStrength || Pull.x * Side * ShotgunStrength < -1.5f * length(Pull))
				continue;
			// A projected first return behind a wall must not hide a second bounce.
			if(n < Bounces && Step + BounceTicks < GUARD_TICKS - 1 && Along > 28.f &&
				pMap->IntersectLine(End, End + Dir * (Along - 28.f), nullptr, nullptr))
				continue;
			Result = {std::atan2((float)Packet.m_TargetY, -Side * (float)Packet.m_TargetX), Packet, End, Step + 1 - Delay};
			Result.m_Weapon = WEAPON_SHOTGUN;
			Result.m_Priority = Gain - 0.1f * Step - 0.04f * MissBy;
			return true;
		}
		return false;
	};
	// Leave time for actual physics even on long laser-reach tunes.
	const auto SeedStop = Search.m_Deadline - std::chrono::microseconds(Budget * 2 / 5);
	const bool StraightReturn = Vertical && Shotgun && BounceTicks < GUARD_TICKS && ShotgunStrength > 0 &&
		Count < (int)aAngles.size() && BeamSeed(Pos, 0, -pi / 2.f, aAngles[Count], SeedStop);
	if(StraightReturn)
		++Count;
	else if(Shotgun && BounceTicks < GUARD_TICKS && ShotgunStrength > 0)
	{
		const int Before = Count;
		const int Limit = std::min((int)aAngles.size(), Before + 12);
		std::array<vec2, 60> aTried;
		int Tried = 0;
		const auto Probe = [&](float Aim) {
			if(Count >= Limit || Tried >= (int)aTried.size() || CClock::now() >= SeedStop)
				return;
			const vec2 Key(round_to_int(1000 * Side * std::cos(Aim)), round_to_int(1000 * std::sin(Aim)));
			for(int i = 0; i < Tried; ++i)
				if(aTried[i] == Key)
					return;
			aTried[Tried++] = Key;
			if(BeamSeed(Pos, 0, Aim, aAngles[Count], SeedStop))
				++Count;
		};
		if(Continuing && State.m_TimingWeapon == WEAPON_SHOTGUN)
			Probe(pi - State.m_TimingAngle);
		const vec2 Future = Search.m_aPosition[BounceTicks - 1];
		const float Reach = LocalTune.m_LaserReach;
		const auto AimAt = [&](vec2 Image) {
			const vec2 Ray = Image - Pos;
			if(dot(Ray, Ray) > 1.f)
				Probe(std::atan2(Ray.y, Ray.x * Side));
		};
		const auto Reflect = [](vec2 Point, vec2 Surface, vec2 Normal) {
			return Point + Normal * (2.f * dot(Surface - Point, Normal));
		};
		const vec2 aNormals[] = {vec2(Side, 0), vec2(0, -1), vec2(0, 1), vec2(-Side, 0)};
		vec2 aFirst[4];
		bool aFound[4]{};
		const auto FindFace = [&](vec2 From, vec2 Normal, vec2 &Surface) {
			return Reach > 0 && CClock::now() < SeedStop &&
				pMap->IntersectLine(From, From + Normal * std::min(1200.f, Reach), nullptr, &Surface);
		};
		for(int i = 0; i < 4; ++i)
		{
			aFound[i] = FindFace(Pos, aNormals[i], aFirst[i]);
			if(aFound[i] && i != 3 && dot(aFirst[i] - Future, aNormals[i]) > 0.f)
				AimAt(Reflect(Future, aFirst[i], aNormals[i]));
		}
		// Unfold in reverse order. The last wall is visible from the tee
		// at the second return, not necessarily from the launch position.
		const int Second = 2 * BounceTicks - 1;
		if(Second < GUARD_TICKS - 1 && (int)LocalTune.m_LaserBounceNum >= 2 && (Vertical || State.m_SteadyTicks >= 3))
		{
			const vec2 Later = Search.m_aPosition[Second];
			for(int j = 0; j < 3 && Count < Limit; ++j)
			{
				vec2 SecondWall;
				if(!FindFace(Later, aNormals[j], SecondWall))
					continue;
				const vec2 Image = Reflect(Later, SecondWall, aNormals[j]);
				for(int i = 0; i < 4; ++i)
				{
					if(!aFound[i] || i == j || dot(aFirst[i] - Image, aNormals[i]) <= 0.f)
						continue;
					const vec2 Target = Reflect(Image, aFirst[i], aNormals[i]);
					if(distance(Pos, Target) <= Reach + 32.f)
						AimAt(Target);
				}
			}
		}
		// A one-tile ledge can miss both axial rays. Walk short strips
		// around the expected contact and aim just inside exposed edges.
		const vec2 Mid = (Pos + Future) * 0.5f;
		for(int j = 0; j < 3 && Count < Limit && CClock::now() < SeedStop; ++j)
		{
			const vec2 N = aNormals[j], T(-N.y, N.x);
			for(float Shift : {0.f, -32.f, 32.f})
			{
				const vec2 Start = Mid + T * Shift;
				int X = round_to_int(Start.x) / 32, Y = round_to_int(Start.y) / 32;
				for(int k = 0; k <= 16 && k * 32.f <= Reach; ++k, X += (int)N.x, Y += (int)N.y)
				{
					if(X < 0 || X >= pMap->GetWidth() || Y < 0 || Y >= pMap->GetHeight())
						break;
					if(!Solid(X, Y))
						continue;
					const vec2 Surface = vec2(X * 32 + 15.5f, Y * 32 + 15.5f) - N * 16.5f;
					if(dot(Surface - Pos, N) > 0.f && dot(Surface - Future, N) > 0.f)
					{
						const vec2 Image = Reflect(Future, Surface, N);
						const float Fraction = dot(Surface - Pos, N) / dot(Image - Pos, N);
						const float Offset = dot(Pos + (Image - Pos) * Fraction - Surface, T);
						const int Sign = Offset > 0.f ? 1 : -1;
						if(std::abs(Offset) <= 14.f || (std::abs(Offset) <= 42.f && !Solid(X + Sign * (int)T.x, Y + Sign * (int)T.y)))
							AimAt(Surface + T * std::clamp(Offset, -14.f, 14.f));
					}
					break;
				}
			}
		}
		if(std::abs(Velocity.y) > 4.f)
			for(float Offset : {2.5f, 7.5f, 12.5f})
				Probe(std::copysign((90.f - Offset) * Degree, Velocity.y));
		for(int i = 0; i <= 36 && Count < Limit && CClock::now() < SeedStop; ++i)
			Probe(((i + 1) / 2) * (i % 2 ? 5.f : -5.f) * Degree);
	}
	const auto Rank = [&](int First) {
		int End = First;
		for(int i = First; i < Count; ++i)
		{
			auto &Angle = aAngles[i];
			if(Angle.m_Weapon == WEAPON_SHOTGUN)
			{
				aAngles[End++] = Angle;
				continue;
			}
			if(Angle.m_Flight > FlightLimit)
				continue;
			const int Step = Angle.m_Flight - 1;
			const vec2 ToTee = Search.m_aPosition[Step] - Angle.m_Hit;
			const float Dist = length(ToTee);
			if(Dist < 0.01f || Dist >= 135.0f || (!Blend && ToTee.x * Side <= 0))
				continue;
			const float Loss = std::clamp((Dist - 48.f) / 87.f, 0.0f, 1.0f);
			const vec2 Push = ToTee * (2 * Strength * (1 - Loss) / Dist);
			const vec2 V = Search.m_aCoast[Step];
			const vec2 Axis = Vertical ? vec2(0, -1) : Blend ? BoostAxis(Velocity, V, Side) : vec2(Side, 0.f);
			const bool Redirect = Blend && !Vertical && Velocity.y >= 5.f && V.y >= 3.f && Push.y < 0.f && Push.x * Side >= 2.f;
			const float Along = Redirect ? Push.x * Side : dot(Push, Axis);
			if(Blend && (Along <= 0 || (Vertical ? std::abs(Push.x) > 0.2f : Push.x * Side < -1.5f)))
				continue;
			// Prefer arcs with useful horizontal impulse. Keep the others
			// for fallback: collisions can change the analytic estimate.
			Angle.m_Priority = Along + 0.18f * (Redirect ? Along : length(V + Push) - length(V)) -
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
			if(aAngles[i].m_Weapon == State.m_TimingWeapon && std::abs(aAngles[i].m_Value - State.m_TimingAngle) < 0.0001f)
			{
				std::rotate(aAngles.begin(), aAngles.begin() + i, aAngles.begin() + i + 1);
				break;
			}
		}
	}
	if(!Count)
		return false;
	// On a clear flat run, shallow high-impulse shots can all fail the same
	// clearance check. Try one steeper floor shot before spending the budget
	// on adjacent angles. Keep the beam slot and all original candidates.
	if(ClearRun && Steady && Grenade && !Continuing && !Vertical && Search.m_CoastSafe &&
		Velocity.x * Side > 0.f && Velocity.x * Side <= 10.f && std::abs(Velocity.y) <= 0.5f &&
		Search.m_aCoast[Search.m_Eval - 1].y < 1.f)
	{
		const float Half = pSelf->GetProximityRadius() * 0.5f;
		if(pMap->CheckPoint(Pos.x - Half, Pos.y + Half + 5.f) && pMap->CheckPoint(Pos.x + Half, Pos.y + Half + 5.f))
		{
			for(int i = 0; i < Count; ++i)
			{
				const auto &A = aAngles[i];
				if(A.m_Weapon != WEAPON_GRENADE || std::abs(A.m_Value - 60.f * Degree) > 0.0001f)
					continue;
				std::rotate(aAngles.begin(), aAngles.begin() + i, aAngles.begin() + i + 1);
				break;
			}
		}
	}
	// Strong grenade candidates used to stop the queue before the first
	// beam got a trial. Keep the timing hint first, then the best rival.
	int Required = 1;
	if(Shotgun && Grenade)
	{
		int Rival = -1;
		for(int i = 1; i < Count; ++i)
			if(aAngles[i].m_Weapon != aAngles[0].m_Weapon && (Rival < 0 || aAngles[i].m_Priority > aAngles[Rival].m_Priority))
				Rival = i;
		if(Rival > 0)
		{
			std::swap(aAngles[1], aAngles[Rival]);
			Required = 2;
		}
	}

	// Do not let angular binning bury a competitive long intercept.
	// Keep the initial four, the rival and the timing hint in place.
	int LeadProbe = -1;
	// A short intercept can be the last reachable ledge before open air.
	const bool Ledge = Steady && !Vertical && !Save && !Input.m_Hook && !Input.m_Jump &&
		(Velocity.y >= 5.f || (pSelf->IsGrounded() && Search.m_aCoast[Search.m_Eval - 1].y >= 1.f));
	constexpr int LeadThreshold = 5;
	if(!Save && Grenade && Steady && FlightLimit >= LeadThreshold)
	{
		float Near = 0.f;
		for(int i = 0; i < Count; ++i)
		{
			const auto &A = aAngles[i];
			if(A.m_Weapon != WEAPON_GRENADE)
				continue;
			if(A.m_Flight < LeadThreshold)
				Near = std::max(Near, A.m_Priority);
			else if(LeadProbe < 0 || A.m_Priority > aAngles[LeadProbe].m_Priority)
				LeadProbe = i;
		}
		if(LeadProbe >= 4 && aAngles[LeadProbe].m_Priority >= std::max(Search.m_MinGain, Near - (Ledge ? 2.f : State.m_SteadyTicks >= 6 && !Input.m_Hook ? 1.25f : 0.5f)))
		{
			std::swap(aAngles[4], aAngles[LeadProbe]);
			Required = 5;
			LeadProbe = 4;
		}
	}

	// A two-to-four tick ledge intercept must not compete with the
	// independent long probe or displace the other weapon / timing hint.
	if(Ledge && Grenade && FlightLimit >= 2)
	{
		int Short = -1;
		for(int i = 0; i < Count; ++i)
		{
			const auto &A = aAngles[i];
			if(A.m_Weapon == WEAPON_GRENADE && A.m_Flight >= 2 && A.m_Flight < LeadThreshold &&
				A.m_Priority >= Search.m_MinGain && (Short < 0 || A.m_Priority > aAngles[Short].m_Priority))
				Short = i;
		}
		if(Short >= 0)
		{
			const int SlotIndex = std::min(Short, std::max(4, Required));
			std::swap(aAngles[SlotIndex], aAngles[Short]);
			if(LeadProbe == SlotIndex)
				LeadProbe = Short;
			Required = std::max(Required, SlotIndex + 1);
		}
	}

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
	// Only shorten selection when coasting is safe and the situation is
	// simple. All finalists still run the complete trajectory and guards.
	const auto StrongLaunch = [&](const CAngle &Angle) {
		const bool RampLaunch = ClearRun && Steady && !Continuing && Search.m_CoastSafe && Angle.m_Retained &&
			Angle.m_Weapon == WEAPON_GRENADE && Angle.m_Impact == 1 && Angle.m_Gain >= 1.85f * Strength;
		return Angle.m_RunLoss == 0.f && (Angle.m_Momentum >= -0.5f || RampLaunch) && Angle.m_Gain >= Strength * 1.80f && Angle.m_Clearance == 12 &&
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
		const int Initial = Players > 12 ? 6 : Players > 2 ? 8 : 10;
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
			if(!Save && !Retry && Index >= First + (First ? Lanes : std::max(Lanes, Required)) && Validated.load(std::memory_order_relaxed) &&
				CClock::now() + std::chrono::microseconds(85) >= Search.m_Deadline)
				return Count;
			if(!Save && !Retry && !First && Index >= std::max(Lanes, Required) && (Strong.load(std::memory_order_relaxed) ||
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
			Work.m_Vertical = Vertical;
			Work.m_Blend = Blend;
			std::copy_n(Search.m_aPlan.begin(), Search.m_Count, Work.m_aPlan.begin());
			Work.m_Count = Search.m_Count;
			Work.m_Protected = Search.m_Protected;
			Work.m_aTraffic = Search.m_aTraffic;
			Work.m_Traffic = Search.m_Traffic;
			Work.m_Contacts = Search.m_Contacts;
			Work.m_aCoast = Search.m_aCoast;
			Work.m_CoastSafe = Search.m_CoastSafe;
			Work.m_CoastTravel = Search.m_CoastTravel;
			Work.m_CoastEndY = Search.m_CoastEndY;
			Work.m_LongRun = !Save;
			Work.m_NextGrenade = Grenade;
			Work.m_NextBeam = Shotgun;
			Work.m_CheckCorridor = Shotgun && Grenade;
			if(Work.m_CheckCorridor)
				Work.m_aPosition = Search.m_aPosition;
			Work.m_MinGain = Search.m_MinGain;
			// Share immutable baseline data, reuse this worker's world,
			// and take another angle immediately after an early rejection.
			for(; Index < Count; Index = Claim())
			{
				auto &Angle = aAngles[Index];
				Work.m_Eval = Search.m_Eval;
				Work.m_Weapon = Angle.m_Weapon;
				Work.m_ReloadCost = ReloadCost(Angle.m_Weapon);
				Work.m_MaxFlight = Angle.m_Weapon == WEAPON_SHOTGUN ? GUARD_TICKS - 1 : FlightLimit;
				Work.m_MinGain = Angle.m_Weapon == WEAPON_SHOTGUN ? ShotgunStrength * 0.4f : Search.m_MinGain;
				Work.m_Best = Bound.load(std::memory_order_relaxed);
				Work.m_Pruned = false;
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
					Angle.m_Momentum = Work.m_Momentum;
				Angle.m_RunLoss = Work.m_RunLoss;
					Angle.m_Retained = Work.m_Retained;
					Angle.m_ReadySpeed = Work.m_ReadySpeed;
					Angle.m_CarrySpeed = Work.m_CarrySpeed;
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
				}
				Angle.m_Risk = Work.m_FirstRisk;
				Angle.m_Tight = Work.m_Tight;
				Angle.m_Weak = Work.m_NoGain;
				Angle.m_Unsafe = Work.m_Unsafe;
				Angle.m_Blocked = Work.m_Blocked;
			}
		}, true);
		for(int i = First; i < Count; ++i)
		{
			const auto &Angle = aAngles[i];
			if(Retry && !Angle.m_Deferred)
				continue;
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
				if(aAngles[i].m_Weapon != WEAPON_GRENADE || aAngles[i].m_Score <= 0 || (Center >= 0 && aAngles[i].m_Score <= aAngles[Center].m_Score))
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
	else if(Best < 0 && (Search.m_Unsafe || Search.m_Blocked || Search.m_Tight || (!Save && Search.m_NoGain)))
	{
		// A narrow passage may sit entirely between two coarse angles.
		for(int i = 0; i < Coarse && Count < Coarse + 14; ++i)
			if(aAngles[i].m_Weapon == WEAPON_GRENADE && (aAngles[i].m_Unsafe || aAngles[i].m_Blocked || aAngles[i].m_Tight || (!Save && aAngles[i].m_Weak)))
				for(float Offset : {-1.5f, 1.5f})
					Candidate(aAngles[i].m_Value + Offset * Degree);
	}
	// Refine the ray itself, not a grenade fired at the same angle. Keep
	// the original deadline and skip the pass for a centered strong return.
	if(Refine && Shotgun && !Vertical && (Best < 0 || aAngles[Best].m_Gain < ShotgunStrength * 0.94f))
	{
		int Seed = -1;
		for(int i = 0; i < Coarse; ++i)
			if(aAngles[i].m_Weapon == WEAPON_SHOTGUN && (Seed < 0 || aAngles[i].m_Priority > aAngles[Seed].m_Priority))
				Seed = i;
		if(Seed >= 0)
		{
			for(float Offset : {-0.75f, 0.75f, -1.75f, 1.75f})
			{
				if(Count >= (int)aAngles.size() || CClock::now() >= Search.m_Deadline)
					break;
				CAngle Ray{};
				if(!BeamSeed(Pos, 0, pi - aAngles[Seed].m_Value + Offset * Degree, Ray, Search.m_Deadline))
					continue;
				if(std::none_of(aAngles.begin(), aAngles.begin() + Count, [&](const CAngle &Other) {
					return Other.m_Weapon == WEAPON_SHOTGUN && Other.m_Packet.m_TargetX == Ray.m_Packet.m_TargetX && Other.m_Packet.m_TargetY == Ray.m_Packet.m_TargetY;
				}))
					aAngles[Count++] = Ray;
			}
		}
	}
	Rank(Coarse);
	if(Count > Coarse && CClock::now() + std::chrono::microseconds(!Save && Best >= 0 ? 85 : 0) < Search.m_Deadline)
		Evaluate(Coarse);
	// No winner: fill the gaps between the center and tips of a ceiling
	// tile. Only inspect undersides reachable behind the predicted tee.
	// The regular search and its winners never pay for another rollout.
	if(Best < 0 && !Save && Grenade && Steady && !Vertical && !Continuing && !Input.m_Hook &&
		!pSelf->IsGrounded() && FlightLimit >= 2 && Velocity.x * Side > 0.f &&
		CClock::now() + std::chrono::microseconds(120) < Search.m_Deadline)
	{
		const int Begin = Count;
		for(int Step = FlightLimit - 1; Step >= 1 && Count < Begin + 6; --Step)
		{
			const vec2 Future = Search.m_aPosition[Step];
			const int X = (int)std::floor((Future.x - 48.f * Side) / 32.f);
			if(X < 0 || X >= pMap->GetWidth())
				continue;
			for(int Y = TileY - 1; Y >= std::max(0, TileY - 6); --Y)
			{
				if(!Solid(X, Y) || Solid(X, Y + 1))
					continue;
				for(float Offset : {8.f, 24.f})
				{
					vec2 Delta = vec2(X * 32.f + Offset, (Y + 1) * 32.f - 0.5f) - Pos;
					const float Flight = length(Delta) - Muzzle;
					if(Delta.y + Pos.y >= Future.y || Flight <= 0.f)
						continue;
					Delta.y -= Curvature * Flight * Flight / 10000.f;
					const float Travel = length(Delta) - Muzzle;
					if(Travel < (Step - 0.25f) * PerTick || Travel > (Step + 1.25f) * PerTick)
						continue;
					Delta.y += Curvature * (Flight * Flight - Travel * Travel) / 10000.f;
					Candidate(std::atan2(Delta.y, -Side * Delta.x));
				}
			}
		}
		if(Count > Begin)
		{
			Rank(Begin);
			if(Count > Begin)
				Evaluate(Begin);
		}
	}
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
		bool ValidatedNow = false;
		while(Best >= 0 && Rejected < FINALISTS && CClock::now() < Deadline)
		{
			std::atomic<bool> GuardFailed{false};
			const auto &Choice = aAngles[Best];
			const float Ceiling = std::max(Grenade ? 2.f * Strength : 0.f, Shotgun ? ShotgunStrength : 0.f);
			const bool LookAhead = CanWait && !CheckTraffic && !Ledge && Search.m_CoastSafe &&
				Choice.m_Gain < Ceiling * 0.94f && Choice.m_Clearance >= SAFE_GAP;
			int BetterWeapon = Choice.m_Weapon;
			float BetterAngle = Choice.m_Value;
			float BestAdvantage = 0.f;
			int BetterAt = 0;
			Pool.Run(Checks, std::min(Lanes, Checks), [&](int Worker, int Index) {
				if(GuardFailed.load(std::memory_order_relaxed))
					return;
				CEntity::CScopedMemoryReuse LaneReuse;
				CBoostSearch Check{TrialSource, Frame.Map(Worker), Local, Side, Horizon, Deadline, Held, Search.m_Motion};
				Check.m_Eval = Search.m_Eval;
				Check.m_Weapon = Choice.m_Weapon;
				Check.m_MaxFlight = Choice.m_Weapon == WEAPON_SHOTGUN ? GUARD_TICKS - 1 : FlightLimit;
				Check.m_Protected = Search.m_Protected;
				Check.m_aTraffic = Search.m_aTraffic;
				Check.m_Traffic = Search.m_Traffic;
				Check.m_Contacts = Search.m_Contacts;
				Check.m_ExpectedContact = Choice.m_Direct;
				Check.m_WallSwing = Search.m_WallSwing;
				Check.m_NoSuper = NoSuper;
				Check.m_Vertical = Vertical;
				Check.m_Blend = Blend;
				std::copy_n(Search.m_aPlan.begin(), Search.m_Count, Check.m_aPlan.begin());
				Check.m_Count = Search.m_Count;
				Check.m_pGuardFailed = &GuardFailed;
				Check.m_aCoast = Search.m_aCoast;
				if(!Check.Trial(Choice.m_Packet, false, false, aChecks[Index]))
				{
					GuardFailed.store(true, std::memory_order_relaxed);
					return;
				}
			}, true);
			if(!GuardFailed.load(std::memory_order_relaxed) && CClock::now() < Deadline)
			{
				ValidatedNow = true;
				// Run optional probes only after all guards have released the maps.
				// No queued inputs: only an angle hint survives until the next tick.
				// This finalist already passed. Use only its unspent guard budget,
				// keeping time for the packet even if an optional world tick overruns.
				const auto ProbeDeadline = Deadline - std::chrono::microseconds(90);
				const auto Spare = [&] { return CClock::now() + std::chrono::microseconds(35) < ProbeDeadline; };
				if(LookAhead && Spare())
				{
					CBoostSearch Later{TrialSource, Frame.Map(0), Local, Side, Horizon, ProbeDeadline, Held, Search.m_Motion};
					Later.m_NoSuper = NoSuper;
					Later.m_Vertical = Vertical;
					Later.m_Blend = Blend;
					Later.m_Protected = Search.m_Protected;
					Later.m_aTraffic = Search.m_aTraffic;
					Later.m_Traffic = Search.m_Traffic;
					Later.m_Contacts = Search.m_Contacts;
					Later.m_aCoast = Search.m_aCoast;
					Later.m_CoastTravel = Search.m_CoastTravel;
					Later.m_CoastEndY = Search.m_CoastEndY;
					Later.m_CoastSafe = Search.m_CoastSafe;
					Later.m_CheckCorridor = Shotgun && Grenade;
					if(Later.m_CheckCorridor)
						Later.m_aPosition = Search.m_aPosition;
					Later.m_LongRun = true;
					Later.m_NextGrenade = Grenade;
					Later.m_NextBeam = Shotgun;
					Later.m_Eval = Search.m_Eval;
					Later.m_WallSwing = Search.m_WallSwing;
					// If the current grenade cannot compete even at full strength,
					// check the far edge first: a returning beam may just lack range.
					const bool FarFirst = Shotgun && Choice.m_Weapon == WEAPON_GRENADE && ShotgunStrength > 2.f * Strength;
					for(int Probe = 0; Probe < Remaining && Spare(); ++Probe)
					{
						const int Delay = FarFirst ? Remaining - Probe : Probe + 1;
						const vec2 Origin = Search.m_aPosition[Delay];
						CAngle Peak = Choice;
						float Estimate = 0;
						// Recast from the new launch point, not just the old aim.
						if(Grenade)
						{
							for(float Aim : {Choice.m_Value, 18 * Degree, 32 * Degree, -18 * Degree, -32 * Degree, 0.f, 60 * Degree, -60 * Degree})
							{
								if(!Spare())
									break;
								const vec2 Dir(-Side * std::cos(Aim), std::sin(Aim));
								vec2 Hit;
								const int Flight = SurfaceTick(Source, *pSelf, Dir, Hit, &Solids, Origin, FlightLimit);
								if(!Flight)
									continue;
								const vec2 Push = Search.m_aPosition[Delay + Flight - 1] - Hit;
								const float Dist = std::max(0.01f, length(Push));
								const vec2 Route = Blend ? BoostAxis(Velocity, Search.m_aCoast[Delay + Flight - 1], Side) : vec2(Side, 0.f);
								const float Gain = 2 * Strength * std::min(1.f, (135.f - Dist) / 87.f) * dot(Push, Route) / Dist;
								if(Dist >= 135.f || Gain <= Estimate)
									continue;
								Estimate = Gain;
								Peak = {Aim, Shot, Hit, Flight};
								Peak.m_Packet.m_TargetX = round_to_int(Dir.x * 1000);
								Peak.m_Packet.m_TargetY = round_to_int(Dir.y * 1000);
							}
						}
						if(Shotgun && Estimate < ShotgunStrength && Spare())
						{
							for(float Aim : {0.f, -10 * Degree, 10 * Degree, -30 * Degree, 30 * Degree, pi - Choice.m_Value})
							{
								CAngle Beam{};
								if(!Spare())
									break;
								if(BeamSeed(Origin, Delay, Aim, Beam, ProbeDeadline) && Beam.m_Priority > Estimate)
								{
									Estimate = Beam.m_Priority;
									Peak = Beam;
									if(Estimate >= ShotgunStrength - 0.1f * (Delay + BounceTicks - 1) - 0.01f)
										break;
								}
							}
						}
						if(!Spare() || Estimate < Choice.m_Gain + 0.45f)
							continue;
						Later.m_Clearance = 12;
						Later.m_Weapon = Peak.m_Weapon;
						Later.m_MaxFlight = Peak.m_Weapon == WEAPON_SHOTGUN ? GUARD_TICKS - Delay : FlightLimit;
						// Compare with the validated launch on the same horizon. A short
						// guard alone would miss a wall just beyond the return tick.
						Later.m_Best = Choice.m_Score;
						Later.m_ReloadCost = ReloadCost(Peak.m_Weapon);
						Later.m_MinGain = Peak.m_Weapon == WEAPON_SHOTGUN ? ShotgunStrength * 0.4f : Search.m_MinGain;
						if(!Later.Trial(Peak.m_Packet, false, false, ECheck::NORMAL, 0, false, Delay) ||
							Later.m_Direct >= 0 || Later.m_Impact != Delay + Peak.m_Flight)
							continue;
						// Avoid trading a known launch for a marginal second bounce.
						if(Peak.m_Weapon == WEAPON_SHOTGUN && Peak.m_Flight > BounceTicks &&
							(Input.m_Hook || State.m_SteadyTicks < 6))
							continue;
						const int End = Search.m_Eval - 1;
						const int Arrival = std::min(End, Delay + Peak.m_Flight - 1);
						const vec2 Axis = Blend || Peak.m_Weapon == WEAPON_SHOTGUN || Choice.m_Weapon == WEAPON_SHOTGUN ?
							BoostAxis(Velocity, Search.m_aCoast[Arrival], Side) : vec2(Side, 0.f);
						const float Extra = dot(Later.m_aPath[End] - aaPaths[Best][End], Axis);
						const float Gain = Later.m_Gain - Choice.m_Gain;
						const float Advantage = Later.m_Best - Choice.m_Score - Delay * (Input.m_Hook ? 0.65f : 0.35f);
						if(Advantage < 0.6f || (Delay > 1 && State.m_SteadyTicks < Delay + 2))
							continue;
						const bool BetterCarry = Later.m_Momentum > Choice.m_Momentum + 2.f && Extra > -2.f && Gain > 0.3f;
						if((BetterCarry || (Gain > std::max(0.8f, Choice.m_Gain * 0.12f) && Extra > 1.f)) &&
							Later.m_Clearance >= Choice.m_Clearance && Advantage > BestAdvantage)
						{
							// Do not give up a valid shot for a return that only works
							// if the player holds perfectly still on the controls.
							if(!Spare() || !Later.Trial(Peak.m_Packet, false, false, ECheck::BRAKE, 0, false, Delay) ||
								!Spare() || !Later.Trial(Peak.m_Packet, false, false, ECheck::RELEASE, 0, false, Delay))
								continue;
							// Tomorrow's shot must also survive one tick of input latency.
							// The path used for Extra was consumed above, before reusing Later.
							if((Search.m_WallSwing && (!Spare() || !Later.Trial(Peak.m_Packet, false, false, ECheck::HOLD_WALL, 0, false, Delay))) ||
								!Spare() || !Later.Trial(Peak.m_Packet, false, false, ECheck::LATE, 0, false, Delay + 1) ||
								Later.m_Gain < Choice.m_Gain + 0.3f || Later.m_Clearance < Choice.m_Clearance)
								continue;
							BestAdvantage = Advantage;
							BetterAt = Delay;
							BetterWeapon = Peak.m_Weapon;
							BetterAngle = Peak.m_Value;
						}
					}
				}
				if(BetterAt && CClock::now() < ProbeDeadline)
				{
					// No queued input. Re-evaluate the live state on the next tick.
					State.m_TimingDue = Tick + BetterAt;
					State.m_TimingLast = Tick;
					State.m_TimingClient = Local;
					State.m_TimingSide = Side;
					State.m_TimingWeapon = BetterWeapon;
					State.m_TimingAngle = BetterAngle;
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
		if(!ValidatedNow)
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
			{
				return false;
			}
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
	if(Current != Winner.m_Weapon && Current >= 0 && Current < WEAPON_NINJA &&
		pSelf->GetWeaponGot(Current))
	{
		State.m_ReturnFrom = Winner.m_Weapon;
		State.m_BoostReturn = Current;
		State.m_BoostClientId = Local;
		State.m_BoostTick = Tick;
		State.m_ReturnMap = MapCrc();
	}
	return true;
}