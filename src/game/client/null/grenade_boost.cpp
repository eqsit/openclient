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

// A fast rising tee can overtake a grenade just before it hits the
// ceiling. Aim slightly below its underside on the preceding tick.
// SurfaceTick and the full rollout still verify the actual impact.
template<typename F>
void AirFaceAngles(CBoostSolids &Solids, vec2 Pos, vec2 Future, int Side, float Radius, float Drop, F &&Add)
{
	const int Row = (int)std::floor(Future.y / 32.f);
	for(int Y = Row - 1; Y >= Row - 3 && Y >= 0; --Y)
	{
		const float Dy = (Y + 1) * 32.f + 2.f - Pos.y - Drop;
		if(Dy <= -Radius)
			break;
		if(Dy >= 0.f || Y + 1 >= Solids.m_Map.GetHeight())
			continue;
		const float Dx = std::sqrt(Radius * Radius - Dy * Dy);
		const float Behind = (Future.x - Pos.x) * Side - Dx;
		if(Behind <= 0.f || Behind >= 135.f)
			continue;
		const int Col = (int)std::floor((Pos.x + Dx * Side) / 32.f);
		if(Col >= 0 && Col < Solids.m_Map.GetWidth() && Solids.Solid(Col, Y) && !Solids.Solid(Col, Y + 1))
			Add(std::atan2(Dy, -Dx));
	}
}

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

bool Unsafe(CGameWorld &World, CCharacter &Self, vec2 From, int *pClearance = nullptr, bool *pFreeze = nullptr, const vec2 *pEnd = nullptr, bool ClassifyCrossing = false)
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
			{
				if(ClassifyCrossing && pFreeze && Map.GetTileIndex(Index) == TILE_FREEZE && !Map.GetFrontTileIndex(Index))
					*pFreeze = true;
				return true;
			}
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
	bool m_CheckedRescue = false;
	int m_React = 0;
	int m_Recovery = 0;
	bool m_AirRecovery = false;
	bool m_CanManeuver = false;
	bool m_FastRun = false;
	bool m_WallSwing = false;
	bool m_ManualGrip = false;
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
	bool m_RouteBoost = false;
	bool m_FlyingHook = false;
	bool m_SteepLift = false;

	float RecoveryCost(int At) const
	{
		if(!At)
			return 0.f;
		if(!m_RouteBoost)
			return 4.f;
		// Lower bound until we know which actions the rollout actually used.
		return 1.f + std::clamp((40 - At) / 20.f, 0.f, 1.f);
	}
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
		HELD_LIFT,
		HOOK_LIFT,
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
		float ForwardBonus = 0.f;
		float Score = 0.0f;
		int Impact = -1;
		bool Redirect = false;
		const bool Guard = Check != ECheck::NORMAL;
		const bool HookLift = Check == ECheck::HOOK_LIFT;
		const bool HeldLift = Check == ECheck::HELD_LIFT;
		if(!Guard)
			m_SteepLift = false;
		if(Guard && Beam)
			m_Impact = 0;
		// Test a continued grip through the launch and the initial arc even
		// when Avoid can release later. Never assume a release on the shot.
		const int Limit = Coast || Check == ECheck::HOLD_WALL ? m_Eval : HookLift ? GUARD_TICKS + 12 :
			Guard && !m_Vertical && !HeldLift ? GUARD_TICKS : m_Horizon;
		bool Landed = false;
		int Ready = 0;
		int Settled = 0;
		bool Jumped = false;
		bool Pulling = false;
		bool UsedHook = false;
		bool Escaped = false;
		int EdgeTicks = 0;
		// Route scoring uses only the closest near miss below the safety margin.
		// Count neither time alongside the same edge nor spare clearance.
		// Keep the pruning bound and final score on the same scale.
		const auto PathPenalty = [&]() {
			const float Edge = m_RouteBoost ? 0.08f * std::max(0, SAFE_GAP - m_Clearance) :
				0.08f * (12 - m_Clearance) + 0.15f * EdgeTicks;
			const float Actions = m_RouteBoost && RecoverAt ? (Jumped ? 0.75f : 0.f) + (UsedHook ? 1.25f : 0.f) : 0.f;
			return Edge + RecoveryCost(RecoverAt) + Actions;
		};
		float Squeeze = 0.f;
		m_RunLoss = 0.f;
		const bool LongRun = m_LongRun && !Coast && !Guard && !Original;
		int ReadySample = -1;
		float NextWindow = 0.f;
		vec2 RunAxis(0, 0), RunStart(0, 0);
		float Cruise = 0.f;
		constexpr float MaxMomentum = 1.5f;
		// A late fall after clearing a ledge can be caught by a forward
		// hook without jumping back into the ceiling. Probe only, never
		// queue inputs. Keep the normal escape for imminent hazards.
		const bool RunningCatch = InAir && m_FastRun && RecoverAt >= GUARD_TICKS + 8;
		const vec2 InitialVelocity = pSelf->Core()->m_Vel;
		const bool Vector = Beam || m_Blend;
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
				// A forecast may release the rope before a reflected beam
				// returns. Independently test the actual held controls.
				if(Beam && Check == ECheck::HOLD_WALL && m_Held.m_Hook && m_ManualGrip)
				{
					Sample.m_Direction = m_Held.m_Direction;
					Sample.m_Jump = m_Held.m_Jump;
					Sample.m_Hook = 1;
					Sample.m_TargetX = m_Held.m_TargetX;
					Sample.m_TargetY = m_Held.m_TargetY;
				}
				// Probe a manual hook just after firing, before the beam returns.
				if(HookLift)
					Sample.m_Hook = 1;
				if(Check == ECheck::RELEASE)
					Sample.m_Direction = m_Vertical && Age <= 4 ? 1 : 0;
				else if(Check == ECheck::BRAKE && Age <= 4)
					Sample.m_Direction = -m_Side;
			}
			// Check an existing wall grip through the launch and the pull.
			// A swing can be released independently of the direction keys.
			if(((Beam || m_FlyingHook) && Check == ECheck::RELEASE && m_Held.m_Hook && Step > Delay) ||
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
				Sample.m_Direction = RunningCatch ? m_Side : std::abs(Vx) < 2.0f ? 0 : Vx > 0 ? -1 : 1;
				if(!RunningCatch && !Jumped && Vy > 2.0f && !(pCore->m_Jumped & 3) && pCore->m_Jumps > 0)
				{
					Sample.m_Jump = 1;
					Jumped = true;
				}
				else if(Step > RecoverAt && (Pulling ? Vy > -4.0f : Vy > 5.0f))
				{
					Pulling = UsedHook = true;
					Sample.m_Hook = 1;
					Sample.m_TargetX = m_Side * (RunningCatch ? 1000 : -350);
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
			// A hook teleporter reads the current aim again on exit.
			if(m_FlyingHook && Step == Delay && !Coast && pSelf->Core()->m_NewHook)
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
			if(Unsafe(m_World, *pSelf, Before, m_Vertical || m_SteepLift || Step < GUARD_TICKS || RecoverAt ? &Gap : nullptr, &Freeze, nullptr, m_FastRun))
			{
				++m_Unsafe;
				m_FirstRisk = Step + 1;
				// A late ordinary freeze on held input may be avoidable.
				// Validate ground braking after reload or a complete airborne
				// escape with the air jump and hook actually available.
				if(Freeze && !m_Vertical && !m_SteepLift && !Guard && !Original && !RecoverAt && m_React >= 5 && Step >= GUARD_TICKS)
				{
					if(m_CanManeuver && !pSelf->IsGrounded() && pSelf->Core()->m_Vel.y > 0.0f)
					{
						m_AirRecovery = true;
						m_Recovery = std::max({m_Eval, m_Count + 1, Step - m_React + (m_FastRun ? 1 : 0)});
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
			// NRX rechecks the replacement with the native rescue clock. Allow
			// narrow positive gaps, never contact or a shorter survival time.
			// Before a late catch the ordinary rollout already cleared this
			// segment. Keep positive near misses as a score penalty there.
			const bool PastGuard = RunningCatch && Step >= GUARD_TICKS && Step < RecoverAt;
			const int MinGap = PastGuard ? 1 : (Guard || m_CheckedRescue ? 3 : SAFE_GAP);
			if(Gap < MinGap && !Original)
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
			if(!m_RouteBoost && Gap < SAFE_GAP)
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
				// A held direction does not make a nearly vertical return horizontal.
				// Do not accept a lift that relies on a later rescue or a planned hook.
				if(m_RouteBoost && !Guard && !Original)
				{
					m_SteepLift = m_Vertical || (After.y < -5.f && Delta.y <= -3.f && -Delta.y > std::abs(Delta.x));
					if(m_SteepLift && (RecoverAt || m_Clearance < SAFE_GAP))
						return false;
				}
				if(!Original && (Beam || Step - Delay >= 3) && Guard && Check != ECheck::LATE && dot(After - Velocity, Axis) < 0.25f)
					return false;
				if(Guard && Beam)
					m_Impact = Step + 1;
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
				// Keep the full ascent and reversal checks. Reward horizontal
				// impulse only when steering, never for a vertical jump boost.
				if(m_RouteBoost && !m_Vertical && m_Held.m_Direction == m_Side)
					ForwardBonus = 0.3f * std::clamp(Delta.x * m_Side - Along, -5.f, 5.f);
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
				// Reload is a tie-breaker. Do not charge the same lost speed
				// again as a wall penalty, a cruise loss and a carry loss.
				const float Window = m_CarrySpeed > 3.f && DistanceRate > 3.f ? NextWindow : 0.f;
				// Velocity ramp reduces distance even when the tee retains all its speed.
				const float TargetRate = m_Retained ? DistanceRate : Cruise;
				m_Momentum = std::clamp(Window + 0.15f * (DistanceRate - TargetRate), -1.5f, RecoverAt ? 0.f : MaxMomentum);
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
				// Reward impulse along the intended route first. Compare progress
				// against the same no-shot world for both weapons. A short hop
				// is cheap unless it actually costs movement or safety.
				const float Useful = std::clamp(Progress, -4.f, 8.f);
				Score = 1.5f * Gain + ForwardBonus + 0.4f * Useful - 0.08f * Impact - m_ReloadCost -
					std::min(1.5f, Squeeze * 0.25f) - (m_Direct >= 0 ? 1.f : 0.f);
				if(!Original && ((!Vector && Travel <= 0 && Speed <= 0) || (m_CoastSafe &&
					(Progress < 0 || (Progress == 0 && Speed <= m_aCoast[Step].x * m_Side)))))
				{
					++m_NoGain;
					return false;
				}
				// Include the largest possible tail bonus until it is known.
				m_UpperScore = Score + (LongRun ? MaxMomentum : 0.f) - PathPenalty();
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
		Score -= PathPenalty();
		// Completing the native rescue is meaningful even when it loses
		// forward speed. A failed trial must never be scored as zero.
		if(Impact < 0 || CClock::now() >= m_Deadline)
			return false;
		// Only discount at the end so earlier pruning remains an upper bound.
		if(LongRun)
			Score -= std::min(m_RunLoss * 0.4f, 0.4f * std::max(0.f, Score));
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
	// A predicted shot can precede both reload timers by a snapshot.
	// Keep manual fire, rescue and the weapon return above independent.
	if(!Save && State.m_BoostTick >= 0 && Tick >= State.m_BoostTick &&
		(Tick - State.m_BoostTick <= 3 || (Tick - State.m_BoostTick <= 8 && Client()->GameTick(Slot) <= State.m_BoostTick + 1)) &&
		State.m_BoostClientId == Local && State.m_ReturnMap == MapCrc())
		return false;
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
	// A launch shares aim with the shot. Wait until both worlds see
	// the same established flight, never borrow a fresh hook press.
	// Both profiles search the same launch routes. Only NRX has KRX agents;
	// Null contributes its own movement forecast and recovery limits below.
	const bool RouteBoost = !Save && (!Nrx || !g_Config.m_AvoidFreeze ||
		!OpenKrx::KrxAvoidAgentsActive() || g_Config.m_AvoidAgentType <= 2);
	const bool HookOwned = Nrx ? Game.m_Avoid.Diagnostic().m_OwnedHookAfter : Game.m_GodMode.ReservesInput();
	const bool FlyingHook = RouteBoost && Input.m_Hook && Held.m_Hook && Last.m_Hook &&
		pSelf->Core()->m_HookState == HOOK_FLYING && pServer->Core()->m_HookState == HOOK_FLYING &&
		!pSelf->Core()->m_NewHook && !HookOwned;
	if(Input.m_Hook && pSelf->Core()->m_HookState != HOOK_GRABBED && !FlyingHook)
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
		const bool Auto = Nrx ? g_Config.m_NrxBoostAuto : g_Config.m_NullBoostAuto;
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
	const bool ManualPath = !Save && (Nrx ?
		(!g_Config.m_AvoidFreeze || !OpenKrx::KrxAvoidAgentsActive() || g_Config.m_AvoidAgentType <= 1) :
		(!g_Config.m_NullGodMode || Game.m_NullHud.SuspendAvoid()));
	const bool PeakDue = RouteBoost && State.m_TimingClient == Local && State.m_TimingSide == Side &&
		State.m_TimingDue == Tick && State.m_TimingLast == Tick - 1;
	const int RouteBudget = PeakDue || Players > 5 ? 1500 :
		Players > 2 || FlyingHook ? 1350 :
		Grenade && ClearRun && pSelf->IsGrounded() && State.m_SteadyTicks <= 5 ? 1000 :
		Grenade && Shotgun ? 1350 : 1100;
	const int Budget = RouteBoost ? RouteBudget : Save ? (Players > 20 ? 1550 : Players > 5 ? 1050 : 720) :
		Players > 20 ? 1350 : Players > 12 ? 925 : Players > 5 ? 760 : 595;
	// Legit has no preset bank: the GodMode fields still contain the last
	// selected planner's values. Keep the full weapon safety rollout.
	const bool Legit = !Nrx && g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT;
	const int AvoidHorizon = Legit ? CNullLegitAvoid::HORIZON : g_Config.m_NullGodModeHorizon;
	const int Horizon = std::max(75, AvoidHorizon);
	CBoostSearch Search{TrialSource, *pMap, Local, Side, Horizon,
		Started + std::chrono::microseconds(Budget), Held, Save ? CNullMotion{} : m_Motion};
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
	// Compare all ordinary launches at the same tick, even if a weapon
	// is temporarily unavailable. Rescue uses its original clock.
	Search.m_Eval = Save ? EVALUATE : GUARD_TICKS;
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
	// Basic, Legit and manual movement can also clear a distant lip.
	// Probe a physically reachable exit, without ever scheduling controls.
	if(ManualPath && !Vertical && (!Input.m_Hook || pSelf->Core()->HookedPlayer() < 0))
	{
		Search.m_React = 12;
		Search.m_CanManeuver = true;
		Search.m_FastRun = ClearRun && Steady && !Blend && Velocity.x * Side > 20.f;
	}
	Search.m_ManualGrip = !Save && Input.m_Hook && Held.m_Hook &&
		pSelf->Core()->m_HookState == HOOK_GRABBED && !HookOwned;
	if(!Nrx && ClearRun && Steady && !Blend && Search.m_CanManeuver && Velocity.x * Side > 20.f)
		Search.m_FastRun = true;
	if(Vertical)
		Search.m_React = 0;
	if(Nrx && !Save && !Search.m_Motion.Active())
		Search.m_Count = Game.m_Avoid.CopyMovementForecast(Input, Search.m_aPlan.data(), (int)Search.m_aPlan.size());
	// A neutral Greedy forecast describes coasting without a shot.
	// Blatant replans after launch. On a sustained run compare both
	// weapons against the same held direction, preserving active corrections.
	if(Nrx && ClearRun && Steady && !Blend && Search.m_CanManeuver && Velocity.x * Side > 0.f &&
		Search.m_Count >= GUARD_TICKS && std::all_of(Search.m_aPlan.begin(), Search.m_aPlan.begin() + Search.m_Count,
			[](const auto &Next) { return !Next.m_Direction && !Next.m_Hook && !Next.m_Jump; }))
	{
		Search.m_FastRun = Velocity.x * Side > 20.f;
		Search.m_Count = 0;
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
		float m_MissBy = 0.f;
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
		bool m_SteepLift = false;
		bool m_Tested = false;
		bool m_Deferred = false;
	};
	// Preserve room for geometry, the 3/5 degree union, six local
	// sweeps and the rival weapon even on densely tiled maps.
	constexpr int Capacity = 448;
	const int LimitAngles = RouteBoost ? Capacity : 128;
	std::array<CAngle, Capacity> aAngles;
	// Candidate order is fixed before a pass starts. Keep the heavy paths
	// out of angle deduplication, compaction, sorting and bin selection.
	std::array<std::array<vec2, GUARD_TICKS>, Capacity> aaPaths;
	// Exact quantized packet keys, including misses. A full table falls back
	// to linear comparison; hashing never merges neighboring directions.
	std::array<unsigned, 1024> aKeys{};
	// Leave room for ricochets even on densely tiled maps.
	int GrenadeLimit = 128 - (Shotgun ? 12 : 0);
	const vec2 Pos = pSelf->m_Pos;
	const int TileX = round_to_int(Pos.x) / 32;
	const int TileY = round_to_int(Pos.y) / 32;
	CBoostSolids Solids{*Source.Collision(), TileX, TileY};
	int Count = 0;
	const auto Candidate = [&](float Angle, int ContactTick = 0, vec2 Contact = vec2(0, 0)) {
		if(!Grenade || (Vertical && Angle != pi / 2.f) || Count >= GrenadeLimit || CClock::now() >= Search.m_Deadline)
			return;
		const vec2 Aim(-Side * std::cos(Angle), std::sin(Angle));
		auto Packet = Shot;
		Packet.m_TargetX = round_to_int(1000 * Aim.x);
		Packet.m_TargetY = round_to_int(1000 * Aim.y);
		bool NeedScan = true;
		if(!ContactTick)
		{
			const unsigned Key = ((Packet.m_TargetX + 1024u) << 11) | (Packet.m_TargetY + 1024u);
			unsigned Index = (Key * 2654435761u) >> 22;
			for(int n = 0; n < 8; ++n, Index = (Index + 1) & (aKeys.size() - 1))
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
		const int Flight = SurfaceTick(Source, *pSelf, normalize(vec2(Packet.m_TargetX, Packet.m_TargetY)), Hit, &Solids, Pos, FlightLimit);
		if(ContactTick && (!Flight || ContactTick < Flight))
			aAngles[Count++] = {Angle, Packet, Contact, ContactTick};
		else if(Flight)
			aAngles[Count++] = {Angle, Packet, Hit, Flight};
	};
	// On a ground start the blast adds to the speed at impact. Compare
	// launching now with the first ticks at cruising speed. All candidates
	// use the player's actual keys, including on the way to the launch.
	const bool GroundRun = RouteBoost && ClearRun && Steady && Grenade && !Vertical &&
		!CheckTraffic && !Held.m_Jump && Velocity.x * Side > 0.f;
	constexpr int RunWindow = 5;
	static_assert(RunWindow + MAX_FLIGHT < GUARD_TICKS);
	const bool Continuing = !Vertical && !Save && State.m_TimingClient == Local && State.m_TimingSide == Side &&
		State.m_TimingLast == Tick - 1 && Tick <= State.m_TimingDue && State.m_SteadyTicks >= 2;
	// An intermediate tick can have no viable launch at all. Retain the
	// verified deadline only while the same ground run is uninterrupted.
	if(Continuing && GroundRun && State.m_TimingWeapon == WEAPON_GRENADE && Tick < State.m_TimingDue)
	{
		State.m_TimingLast = Tick;
		return false;
	}
	// Never move the promised peak farther away on a fresh prediction.
	const int Remaining = Continuing ? State.m_TimingDue - Tick : GroundRun ? RunWindow : TIMING_WINDOW;
	const bool CanWait = !FlyingHook && !Vertical && Remaining > 0 && Steady && State.m_SteadyTicks >= (Input.m_Hook ? 5 : 2) &&
		Input.m_Direction == Held.m_Direction && Input.m_Hook == Held.m_Hook && Input.m_Jump == Held.m_Jump;
	// A delayed angle is just one candidate. Rebuild its packet from the
	// current controls, rerank it and require the complete rollout again.
	if(Continuing && Grenade && State.m_TimingWeapon == WEAPON_GRENADE)
		Candidate(State.m_TimingAngle);
	if(Save)
	{
		const float Base = std::atan2((float)Input.m_TargetY, -Side * (float)Input.m_TargetX);
		for(float Offset : {0.5f, -0.5f, 1.f, -1.f, 2.f, -2.f, 5.f, -5.f, 10.f, -10.f})
			Candidate(Base + Offset * Degree);
	}
	if(Blend)
		Candidate(std::copysign(pi / 2.f, -Velocity.y));
	// At ramp speed, seed the edge of full explosion strength before
	// coarse binning instead of discovering it in a second worker pass.
	if(ClearRun && Steady && Grenade && !Blend && Velocity.x * Side > 20.f)
	{
		if(Search.m_FastRun)
			for(int Angle : {24, 28, 32, 36, 38})
				Candidate(Angle * Degree);
		const float FloorGap = (TileY + 1) * 32.f - Pos.y;
		if(FloorGap > 0.f && FloorGap < 32.f)
		{
			const float Edge = std::asin((FloorGap + 0.5f) / 48.f);
			for(float Offset : {-1.f, -0.5f, 0.f, 0.5f, 1.f, 1.5f, 2.f})
				Candidate((std::round(Edge / Degree * 2.f) * 0.5f + Offset) * Degree);
		}
	}
	// A steep floor impulse can clear a lip without overshooting the
	// landing on held input. The usual ten-degree grid misses narrow arcs.
	const bool SteepFloor = RouteBoost && Grenade && Steady && !Vertical && !Input.m_Hook && pSelf->IsGrounded();
	if(GroundRun)
		for(int Angle : {34, 36, 39, 42, 43, 46, 54})
			Candidate(Angle * Degree);
	if(SteepFloor)
		for(int Angle : {65, 72, 74, 75, 77})
			Candidate(Angle * Degree);
	for(int Angle : {20, 0, 25, 30, 15, 18, -18, 40, -20, 60, -40, 10, 50, 70, -10, -60, 80, -70, -30, -50, -80, 88, -88})
		Candidate(Angle * Degree);
	// Aim at exposed tile faces, including short ledges ahead of a moving
	// tee. The explosion must be behind us at impact, not at launch.
	CBoostSolids FaceSolids{*pMap, TileX, TileY};
	const auto Solid = [&](int X, int Y) {
		return FaceSolids.Solid(X, Y);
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
	if(!RouteBoost && !Count && !Shotgun && FlightLimit <= 1)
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
	if(Grenade && (Steady || Save) && !Vertical && !pSelf->IsGrounded() && Velocity.y >= -2.f && FlightLimit >= 3 && Count < 55)
	{
		for(int Step = FlightLimit - 1; Step >= 2; --Step)
		{
			const vec2 Future = Search.m_aPosition[Step];
			// Include floors one or two tiles below the future body.
			// Only seed exposed faces within splash range.
			const int FirstY = (int)std::floor((Future.y + 14.f) / 32.f);
			for(int Y = FirstY; Y <= FirstY + 2 && Y < pMap->GetHeight(); ++Y)
			{
				if(Y <= 0)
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
	}
	// Intercept the position at detonation, including ramp, vertical
	// momentum, gravity and hook. A lead is only an aim for this packet:
	// future key presses are never queued or replayed.
	// Match each future tee position to surfaces reached by a projectile
	// at the same time. The owner moves after projectile processing, so
	// position[0] belongs to impact tick one. Include both sides of a ledge.
	const float Muzzle = pSelf->GetProximityRadius() * 0.75f;
	const float PerTick = (float)LocalTune.m_GrenadeSpeed / Source.GameTickSpeed();
	const bool AirFaces = Steady && !Input.m_Hook && !Vertical && !pSelf->IsGrounded() && Velocity.y < 0.f && Velocity.x * Side > PerTick;
	for(int Step = 0; Grenade && Step < FlightLimit; ++Step)
	{
		const vec2 Future = Search.m_aPosition[Step];
		if(AirFaces && Step >= 2)
		{
			const float Before = Step * PerTick;
			AirFaceAngles(FaceSolids, Pos, Future, Side, Muzzle + Before, Curvature * Before * Before / 10000.f, Candidate);
		}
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
	if(RouteBoost && Grenade && !Vertical)
	{
		GrenadeLimit = LimitAngles - 144;
		// Muzzle-relative angles. Duplicate quantized packets are skipped.
		for(int Degrees = -180; Degrees < 180; ++Degrees)
			if(Degrees % 3 == 0 || Degrees % 5 == 0)
				Candidate(Degrees * Degree);
		GrenadeLimit = LimitAngles - 8;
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
			Result.m_MissBy = MissBy;
			Result.m_Priority = Gain - 0.1f * Step - 0.04f * MissBy;
			return true;
		}
		return false;
	};
	// Leave time for actual physics even on long laser-reach tunes.
	const auto SeedStop = Search.m_Deadline - std::chrono::microseconds(Budget * 2 / 5);
	const bool StraightReturn = Vertical && Shotgun && BounceTicks < GUARD_TICKS && ShotgunStrength > 0 &&
		Count < LimitAngles && BeamSeed(Pos, 0, -pi / 2.f, aAngles[Count], SeedStop);
	if(StraightReturn)
		++Count;
	else if(Shotgun && BounceTicks < GUARD_TICKS && ShotgunStrength > 0)
	{
		const int Before = Count;
		const int Limit = std::min(LimitAngles, Before + (RouteBoost ? 20 : 12));
		std::array<vec2, 160> aTried;
		int Tried = 0;
		const auto Probe = [&](float Aim) {
			if(Count >= Limit || Tried >= (RouteBoost ? (int)aTried.size() : 60) || CClock::now() >= SeedStop)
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
		if(RouteBoost)
			for(int Degrees = 3; Degrees < 90 && Count < Limit; Degrees += 3)
			{
				Probe(Degrees * Degree);
				Probe(-Degrees * Degree);
			}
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
			if(RouteBoost && Blend && !Vertical && Held.m_Direction == Side)
				Angle.m_Priority += 0.2f * std::clamp(Push.x * Side - Along, -5.f, 5.f);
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
		if(First == 0)
		{
			// Keep distinct flight times and weapons in the first batch.
			std::array<bool, 120> aSeen{};
			int Front = 0;
			for(int i = 0; i < Count && Front < (RouteBoost ? 20 : 12); ++i)
			{
				const auto &A = aAngles[i];
				const int Group = A.m_Weapon == WEAPON_SHOTGUN ? 2 : A.m_Flight >= 4 ? 1 : 0;
				const int Bin = 40 * Group + std::clamp((int)((A.m_Value / Degree + 180.f) / 10.f), 0, 39);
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
	if(Search.m_FastRun && !Continuing)
	{
		// Cover two different launch arcs before the shallow edge consumes
		// the time budget. The rival weapon still gets its reserved slot.
		for(int Degrees : {36, 30})
		{
			auto It = std::find_if(aAngles.begin(), aAngles.begin() + Count, [&](const CAngle &A) {
				return A.m_Weapon == WEAPON_GRENADE && std::abs(A.m_Value - Degrees * Degree) < 0.0001f;
			});
			if(It != aAngles.begin() + Count)
				std::rotate(aAngles.begin(), It, It + 1);
		}
	}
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

	// Preserve the best launch and the rival weapon. Reserve different
	// floor arcs before the search spends its budget on adjacent angles.
	if(SteepFloor)
	{
		const auto ReserveFloor = [&](float Degrees) {
			for(int i = 0; i < Count; ++i)
			{
				const auto &A = aAngles[i];
				if(A.m_Weapon != WEAPON_GRENADE || A.m_Flight != 1 || std::abs(A.m_Value - Degrees * Degree) > 0.0001f)
					continue;
				if(i >= Required && Required < 4)
				{
					std::swap(aAngles[Required], aAngles[i]);
					++Required;
				}
				break;
			}
		};
		if(GroundRun && !Continuing && Velocity.x * Side >= 7.f && Velocity.x * Side <= 12.f)
		{
			ReserveFloor(39.f);
			ReserveFloor(44.f);
		}
		ReserveFloor(75.f);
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
		if(LeadProbe >= 4 && aAngles[LeadProbe].m_Priority >= std::max(Search.m_MinGain, Near - (Ledge ? 2.5f : 1.75f)))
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
	const float ImpulseCeiling = std::max(Grenade ? 2.f * Strength : 0.f, Shotgun ? ShotgunStrength : 0.f);
	// Keep a terrain blast in contention until the return is verified.
	// A second bounce, a long wait or a grazing ray makes a predicted
	// self-hit sensitive to even a small change of position in the air.
	const bool AirborneLaunch = !Save && !Vertical && !pSelf->IsGrounded();
	const bool AirMix = AirborneLaunch && Grenade && Shotgun;
	const auto Fragile = [&](const CAngle &A, int Arrival) {
		return AirMix && A.m_Weapon == WEAPON_SHOTGUN &&
			(Arrival != A.m_Flight || Arrival > BounceTicks || Arrival > Source.GameTickSpeed() / 5 ||
				A.m_MissBy > pSelf->GetProximityRadius() * 0.65f);
	};
	const auto StrongLaunch = [&](const CAngle &Angle) {
		if(AirMix && Angle.m_Weapon == WEAPON_SHOTGUN)
			return false;
		// A revalidated timing hint with a strong retained impulse can
		// proceed directly to the independent input guards.
		if(PeakDue && GroundRun && Angle.m_Weapon == WEAPON_GRENADE && Angle.m_Clearance == 12 &&
			Angle.m_Gain >= 1.4f * Strength && Angle.m_ReadySpeed >= Angle.m_After.x * Side - 0.1f &&
			!Angle.m_EscapeAt && !Angle.m_BrakeAt)
			return true;
		const bool RampLaunch = ClearRun && Steady && !Continuing && Search.m_CoastSafe && Angle.m_Retained &&
			Angle.m_Weapon == WEAPON_GRENADE && Angle.m_Impact == 1 && Angle.m_Gain >= 1.85f * Strength;
		return Angle.m_RunLoss == 0.f && (Angle.m_Momentum >= -0.5f || RampLaunch) && Angle.m_Gain >= ImpulseCeiling * 0.90f && Angle.m_Clearance == 12 &&
			!Angle.m_EscapeAt && !Angle.m_BrakeAt;
	};
	// Defer lower-scoring trials until a finalist actually fails a guard.
	// Keep the initial search deadline and the independent final guard budget.
	const auto Evaluate = [&](int First, bool Retry = false) {
		const int Jobs = std::min(Count - First, Lanes);
		std::atomic<int> Next{First};
		std::atomic<float> Bound{Retry || AirMix ? 0.0f : Search.m_Best};
		std::atomic<float> TailBound{0.0f};
		std::atomic<int> FirstComplete{-1};
		std::atomic<int> Validated{0};
		std::atomic<bool> Strong{false};
		// On a clear straightaway two successful trajectories suffice
		// before refinement. Keep the full search near obstacles and tees.
		const int Initial = Players > 12 || (ClearRun && Steady && !Shotgun && Search.m_CoastSafe && Velocity.x * Side > 20.f) ? 6 : Players > 2 ? 8 : 10;
		const int MaxTrials = RouteBoost || Save || Retry ? Count : First ? (Players > 5 ? 4 : 8) :
			Players > 12 ? 12 : Players > 2 ? 20 : 32;
		const auto Claim = [&]() {
			if(CClock::now() >= Search.m_Deadline)
				return Count;
			int Index = Next.fetch_add(1, std::memory_order_relaxed);
			while(Retry && Index < Count && !aAngles[Index].m_Deferred)
				Index = Next.fetch_add(1, std::memory_order_relaxed);
			if(Index >= Count || Index - First >= MaxTrials)
				return Count;
			// Reserve the last third for refinement. Unvisited coarse
			// candidates rejoin the second pass after the new angles.
			if(RouteBoost && !Retry && !First && Index >= std::max(Required, Lanes) &&
				CClock::now() + std::chrono::microseconds(Budget / 3) >= Search.m_Deadline)
				return Count;
			if(!RouteBoost && !Save && !Retry && Index >= First + (First ? Lanes : std::max(Lanes, Required)) && Validated.load(std::memory_order_relaxed) &&
				CClock::now() + std::chrono::microseconds(85) >= Search.m_Deadline)
				return Count;
			if(!RouteBoost && !Save && !Retry && !First && Index >= std::max(Lanes, Required) && (Strong.load(std::memory_order_relaxed) ||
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
			Work.m_CheckedRescue = Save && Nrx && !!ValidateSave;
			Work.m_React = Search.m_React;
			Work.m_FastRun = Search.m_FastRun;
			Work.m_CanManeuver = Search.m_CanManeuver;
			Work.m_WallSwing = Search.m_WallSwing;
			Work.m_ManualGrip = Search.m_ManualGrip;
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
			Work.m_RouteBoost = RouteBoost;
			Work.m_FlyingHook = FlyingHook;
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
				const bool Stable = !(Work.m_WallSwing || (Work.m_ManualGrip && Angle.m_Weapon == WEAPON_SHOTGUN)) ||
					Work.Trial(Angle.m_Packet, false, false, CBoostSearch::ECheck::HOLD_WALL);
				Work.m_Clearance = 12;
				bool Valid = Stable && Work.Trial(Angle.m_Packet, false, false);
				if(!Valid && Work.m_Recovery && Work.m_UpperScore - Work.RecoveryCost(Work.m_Recovery) <= Bound.load(std::memory_order_relaxed))
					Work.m_Pruned = Work.m_UpperScore > Work.RecoveryCost(Work.m_Recovery);
				else if(!Valid && Work.m_Recovery && CClock::now() < Work.m_Deadline)
				{
					if(Work.m_AirRecovery)
						Angle.m_EscapeAt = Work.m_Recovery;
					else
						Angle.m_BrakeAt = Work.m_Recovery;
					Work.m_Clearance = 12;
					Valid = Work.Trial(Angle.m_Packet, false, false, CBoostSearch::ECheck::NORMAL, Work.m_Recovery, Work.m_AirRecovery);
				}
				// A near-vertical pull into the floor can score well along a
				// falling velocity vector even though it stalls the held run.
				if(Valid && RouteBoost && !Vertical && Held.m_Direction == Side &&
					Velocity.y > 0.f && Work.m_After.y > Velocity.y && Work.m_After.x * Side < 1.f &&
					Work.m_ReadySpeed < 1.f)
				{
					++Work.m_NoGain;
					Valid = false;
				}
				// A second airborne return leaves time for a new hook or jump.
				// Require a stable launch and useful speed through reload before
				// this candidate can prune faster returns or terrain shots.
				if(Valid && AirborneLaunch && Angle.m_Weapon == WEAPON_SHOTGUN && Work.m_Impact > BounceTicks &&
					((State.m_SteadyTicks < 4 && Work.m_CarrySpeed <= std::abs(Velocity.x)) || Work.m_After.y > 5.f ||
						Work.m_ReadySpeed < std::abs(Velocity.x) * 0.75f))
				{
					++Work.m_NoGain;
					Valid = false;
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
					Angle.m_SteepLift = Work.m_SteepLift;
					const int Completed = Validated.fetch_add(1, std::memory_order_relaxed) + 1;
					int Anchor = -1;
					if(!Save && !Retry && !First && Players <= 5)
						FirstComplete.compare_exchange_strong(Anchor, Index, std::memory_order_acq_rel);
					if(!RouteBoost && StrongLaunch(Angle))
						Strong.store(true, std::memory_order_relaxed);
					if(!Retry && (!AirMix || (Angle.m_Weapon == WEAPON_GRENADE && Angle.m_Direct < 0)) && (Index >= 3 || Players > 8))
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
					Angle.m_Deferred = !Valid && Work.m_Pruned;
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
	int Coarse = Count;
	if(RouteBoost)
		while(Coarse && !aAngles[Coarse - 1].m_Tested)
			--Coarse;
	const int Pending = Count - Coarse;
	// Keep the coarse winner when another full pass would eat into validation.
	const bool Refine = RouteBoost || (!Nrx && Save) || CClock::now() + std::chrono::microseconds(Budget / 4) < Search.m_Deadline;
	if(RouteBoost && Grenade && !Vertical && Coarse > 0)
	{
		// Spread the budget over independent arcs. Fill spare centers
		// with promising rejected arcs to search across narrow boundaries.
		std::array<float, 6> aCenters{};
		int Centers = 0;
		const int MaxCenters = Players > 5 ? 4 : 6;
		for(int Pass = 0; Pass < 2; ++Pass)
		{
			while(Centers < MaxCenters)
			{
				int Pick = -1;
				float RankValue = -1e9f;
				for(int i = 0; i < Coarse; ++i)
				{
					const auto &A = aAngles[i];
					if(A.m_Weapon != WEAPON_GRENADE || (Pass == 0 && A.m_Score <= 0.f))
						continue;
					const float Value = Pass ? A.m_Priority : A.m_Score;
					if(Value <= RankValue || std::any_of(aCenters.begin(), aCenters.begin() + Centers, [&](float Center) {
						return std::abs(std::remainder(A.m_Value - Center, 2.f * pi)) < 7.f * Degree;
					}))
						continue;
					Pick = i;
					RankValue = Value;
				}
				if(Pick < 0)
					break;
				aCenters[Centers++] = aAngles[Pick].m_Value;
			}
		}
		for(int Half = 1; Half <= 10; ++Half)
			for(int i = 0; i < Centers; ++i)
				for(int Sign : {-1, 1})
					Candidate(aCenters[i] + Sign * Half * 0.5f * Degree);
	}
	else if(!RouteBoost && Refine && Best >= 0 && (Save || (Players <= 5 && !StrongLaunch(aAngles[Best]))))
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
	else if(!RouteBoost && Best < 0 && (Search.m_Unsafe || Search.m_Blocked || Search.m_Tight || (!Save && Search.m_NoGain)))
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
				if(Count >= LimitAngles || CClock::now() >= Search.m_Deadline)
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
	// Preserve already evaluated indices and their recorded paths.
	// Rank the additions independently so the dense grid cannot starve them.
	Rank(Coarse + Pending);
	if(LeadProbe >= Coarse)
		LeadProbe += Count - Coarse - Pending;
	if(Pending)
		std::rotate(aAngles.begin() + Coarse, aAngles.begin() + Coarse + Pending, aAngles.begin() + Count);
	if(Count > Coarse && CClock::now() + std::chrono::microseconds(!RouteBoost && !Save && Best >= 0 ? 85 : 0) < Search.m_Deadline)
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
	const bool CompareRun = GroundRun && CanWait && Search.m_CoastSafe && Search.m_Count == 0 &&
		Search.m_aCoast[RunWindow - 1].x * Side > Velocity.x * Side + 1.f;
	const auto Deadline = Started + std::chrono::microseconds(Budget + (PeakDue ? 650 : Players > 12 || RouteBoost ? 500 : 300));
	int Rejected = 0;
	if(!Save)
	{
		using ECheck = CBoostSearch::ECheck;
		constexpr std::array aChecks = {ECheck::RELEASE, ECheck::BRAKE, ECheck::LATE, ECheck::HELD_LIFT, ECheck::HOOK_LIFT};
		constexpr int Checks = (int)aChecks.size();
		bool ValidatedNow = false;
		int ValidatedBeam = -1;
		const auto BestTerrain = [&] {
			int Pick = -1;
			for(int i = 0; i < Count; ++i)
			{
				const auto &A = aAngles[i];
				if(A.m_Weapon == WEAPON_GRENADE && A.m_Direct < 0 && A.m_Score > 0.f &&
					(Pick < 0 || A.m_Score > aAngles[Pick].m_Score))
					Pick = i;
			}
			return Pick;
		};
		while(Best >= 0 && Rejected < FINALISTS && CClock::now() < Deadline)
		{
			// An unreliable ray stays available if the grenade fails its guards.
			const int Terrain = AirMix && aAngles[Best].m_Weapon == WEAPON_SHOTGUN ? BestTerrain() : -1;
			if(Terrain >= 0 && Fragile(aAngles[Best], aAngles[Best].m_Impact))
				Best = Terrain;
			std::atomic<bool> GuardFailed{false};
			std::array<bool, Checks> aMiss{};
			const auto &Choice = aAngles[Best];
			const bool ProbeHook = Choice.m_SteepLift && !Held.m_Hook && Held.m_TargetY < 0;
			const int NumChecks = ProbeHook ? 5 : Choice.m_SteepLift ? 4 : 3;
			const bool LookAhead = CanWait && !CheckTraffic && !Ledge && Search.m_CoastSafe &&
				(CompareRun || Choice.m_Gain < ImpulseCeiling * 0.94f) && Choice.m_Clearance >= SAFE_GAP;
			int BetterWeapon = Choice.m_Weapon;
			float BetterAngle = Choice.m_Value;
			float BestAdvantage = 0.f;
			int BetterAt = 0;
			Pool.Run(NumChecks, std::min(Lanes, NumChecks), [&](int Worker, int Index) {
				if(GuardFailed.load(std::memory_order_relaxed))
					return;
				CEntity::CScopedMemoryReuse LaneReuse;
				CBoostSearch Check{TrialSource, Frame.Map(Worker), Local, Side, Horizon, Deadline, Held, Search.m_Motion};
				Check.m_FlyingHook = FlyingHook;
				Check.m_SteepLift = Choice.m_SteepLift;
				Check.m_Eval = Search.m_Eval;
				Check.m_Weapon = Choice.m_Weapon;
				Check.m_MaxFlight = Choice.m_Weapon == WEAPON_SHOTGUN ? GUARD_TICKS - 1 : FlightLimit;
				Check.m_Protected = Search.m_Protected;
				Check.m_aTraffic = Search.m_aTraffic;
				Check.m_Traffic = Search.m_Traffic;
				Check.m_Contacts = Search.m_Contacts;
				Check.m_ExpectedContact = Choice.m_Direct;
				Check.m_WallSwing = !Choice.m_SteepLift && Search.m_WallSwing;
				Check.m_NoSuper = NoSuper;
				Check.m_Vertical = Vertical;
				Check.m_Blend = Blend;
				std::copy_n(Search.m_aPlan.begin(), Search.m_Count, Check.m_aPlan.begin());
				// Even a safe Blatant forecast can depend on a forced catch.
				// Validate the real keys independently of that forecast.
				Check.m_Count = Choice.m_SteepLift ? 0 : Search.m_Count;
				Check.m_pGuardFailed = &GuardFailed;
				Check.m_aCoast = Search.m_aCoast;
				if(!Check.Trial(Choice.m_Packet, false, false, aChecks[Index]) ||
					(aChecks[Index] == ECheck::HELD_LIFT && Choice.m_Weapon == WEAPON_SHOTGUN && Check.m_Impact != Choice.m_Impact))
				{
					GuardFailed.store(true, std::memory_order_relaxed);
					return;
				}
				// A spent beam can be harmless yet miss under braking or release.
				if(Terrain >= 0 && Choice.m_Weapon == WEAPON_SHOTGUN && aChecks[Index] != ECheck::HOOK_LIFT)
					aMiss[Index] = Check.m_Impact != Choice.m_Impact + (aChecks[Index] == ECheck::LATE);
			}, true);
			if(!GuardFailed.load(std::memory_order_relaxed) && CClock::now() < Deadline)
			{
				if(std::find(aMiss.begin(), aMiss.end(), true) != aMiss.end())
				{
					ValidatedBeam = Best;
					Best = Terrain;
					continue;
				}
				ValidatedNow = true;
				// Run optional probes only after all guards have released the maps.
				// No queued inputs: only an angle hint survives until the next tick.
				// Allow a bounded extra pass at takeoff. Other shots use
				// only the remaining guard time.
				const auto ProbeDeadline = Deadline + std::chrono::microseconds(CompareRun ? 950 : -90);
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
					Later.m_RouteBoost = RouteBoost;
					Later.m_NextGrenade = Grenade;
					Later.m_NextBeam = Shotgun;
					Later.m_Eval = Search.m_Eval;
					Later.m_WallSwing = Search.m_WallSwing;
					Later.m_ManualGrip = Search.m_ManualGrip;
					// Probe several arcs, since the largest impulse may overshoot
					// the landing. Never delay for a hypothetical escape or a change
					// of keys. Only the better angle and its expiry survive this tick.
					if(CompareRun)
					{
						// Use the measured acceleration curve, including tune zones.
						int Delay = 1;
						float Previous = Velocity.x * Side;
						while(Delay < Remaining && Search.m_aCoast[Delay - 1].x * Side > Previous + 0.1f)
						{
							Previous = Search.m_aCoast[Delay - 1].x * Side;
							++Delay;
						}
						const int End = Search.m_Eval - 1;
						for(float Aim : {39.f * Degree, 42.f * Degree, 46.f * Degree, 30.f * Degree, 36.f * Degree, 50.f * Degree})
						{
							if(!Spare())
								break;
							auto Packet = Shot;
							Packet.m_TargetX = round_to_int(-1000 * Side * std::cos(Aim));
							Packet.m_TargetY = round_to_int(1000 * std::sin(Aim));
							Later.m_Weapon = WEAPON_GRENADE;
							Later.m_MaxFlight = FlightLimit;
							Later.m_MinGain = Search.m_MinGain;
							Later.m_ReloadCost = ReloadCost(WEAPON_GRENADE);
							// A slightly smaller impulse after accelerating can carry
							// much more speed. Include its maximum bonus in pruning.
							constexpr float MaxCarryBonus = 3.f;
							Later.m_Best = std::max(0.f, Choice.m_Score - MaxCarryBonus);
							Later.m_Clearance = 12;
							if(!Later.Trial(Packet, false, false, ECheck::NORMAL, 0, false, Delay) ||
								Later.m_Direct >= 0 || Later.m_Clearance < Choice.m_Clearance ||
								Later.m_ReadySpeed < Choice.m_ReadySpeed + (Choice.m_EscapeAt || Choice.m_BrakeAt ? 0.f : 1.f) ||
								(Later.m_aPath[End].x - aaPaths[Best][End].x) * Side <= 4.f)
								continue;
							const float CarryBonus = std::clamp(0.75f * (Later.m_ReadySpeed - Choice.m_ReadySpeed), 0.f, MaxCarryBonus);
							const float Advantage = Later.m_Best - Choice.m_Score + CarryBonus - 0.25f * Delay;
							if(Advantage <= BestAdvantage + 0.5f || !Spare() ||
								!Later.Trial(Packet, false, false, ECheck::BRAKE, 0, false, Delay) ||
								!Later.Trial(Packet, false, false, ECheck::RELEASE, 0, false, Delay) ||
								!Later.Trial(Packet, false, false, ECheck::LATE, 0, false, Delay + 1))
								continue;
							BetterAt = Delay;
							BetterAngle = Aim;
							BetterWeapon = WEAPON_GRENADE;
							BestAdvantage = Advantage;
							break;
						}
					}
					// If the current grenade cannot compete even at full strength,
					// check the far edge first: a returning beam may just lack range.
					const bool FarFirst = Shotgun && Choice.m_Weapon == WEAPON_GRENADE && ShotgunStrength > 2.f * Strength;
					const int Probes = BetterAt ? 0 : std::min(Remaining, TIMING_WINDOW);
					for(int Probe = 0; Probe < Probes && Spare(); ++Probe)
					{
						const int Delay = FarFirst ? Probes - Probe : Probe + 1;
						const vec2 Origin = Search.m_aPosition[Delay];
						CAngle Peak = Choice;
						float Estimate = 0;
						// Recast from the new launch point, not just the old aim.
						if(Grenade)
						{
							// A small change around the winning arc often crosses a
							// tile seam before any of the coarse directions does.
							for(float Aim : {Choice.m_Value, Choice.m_Value - 2 * Degree, Choice.m_Value + 2 * Degree,
								    18 * Degree, 32 * Degree, -18 * Degree, -32 * Degree, 0.f, 60 * Degree, -60 * Degree})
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
						if(Fragile(Peak, Peak.m_Flight) || (Peak.m_Weapon == WEAPON_SHOTGUN && Peak.m_Flight > BounceTicks &&
							(Input.m_Hook || State.m_SteadyTicks < 6)))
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
							const auto StableAt = [&](ECheck Mode) {
								return Spare() && Later.Trial(Peak.m_Packet, false, false, Mode, 0, false, Delay) &&
									(!AirMix || Peak.m_Weapon != WEAPON_SHOTGUN || Later.m_Impact == Delay + Peak.m_Flight);
							};
							if(!StableAt(ECheck::BRAKE) || !StableAt(ECheck::RELEASE))
								continue;
							// Tomorrow's shot must also survive one tick of input latency.
							// The path used for Extra was consumed above, before reusing Later.
							if(((Search.m_WallSwing || (Search.m_ManualGrip && Peak.m_Weapon == WEAPON_SHOTGUN)) && (!Spare() || !Later.Trial(Peak.m_Packet, false, false, ECheck::HOLD_WALL, 0, false, Delay))) ||
								!Spare() || !Later.Trial(Peak.m_Packet, false, false, ECheck::LATE, 0, false, Delay + 1) ||
								(AirMix && Peak.m_Weapon == WEAPON_SHOTGUN && Later.m_Impact != Delay + 1 + Peak.m_Flight) ||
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
			if(ValidatedBeam >= 0)
			{
				Best = BestTerrain();
				continue;
			}
			Best = -1;
			for(int i = 0; i < Count; ++i)
				if(aAngles[i].m_Score > 0 && (Best < 0 || aAngles[i].m_Score > aAngles[Best].m_Score))
					Best = i;
		}
		if(!ValidatedNow && ValidatedBeam >= 0 && CClock::now() < Deadline)
		{
			Best = ValidatedBeam;
			ValidatedNow = true;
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
	}
	State.m_BoostClientId = Local;
	State.m_BoostTick = Tick;
	State.m_ReturnMap = MapCrc();
	return true;
}