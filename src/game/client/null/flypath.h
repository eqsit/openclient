// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_FLYPATH_H
#define GAME_CLIENT_NULL_FLYPATH_H

#include <base/vmath.h>
#include <engine/shared/jobs.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <cstdint>
#include <vector>

class CCollision;

struct CFlySteering
{
	vec2 m_Entry = {};
	vec2 m_Incoming = {};
	vec2 m_Outgoing = {};
	bool m_Turn = false;
	bool m_Rejoin = false;
	bool m_Narrow = false;
	bool m_HasGate = false;
	vec2 m_Gate = {};
	vec2 m_GateAxis = {};
	float m_PassageSpeed = 0.0f;

	float MomentumCost(vec2 Pos, vec2 Velocity) const;
	float GateCost(vec2 Pos, vec2 Velocity) const;
	bool IsShortDrop(vec2 Pos, vec2 Waypoint, vec2 Velocity) const;
	bool IsOpenStraight(const CCollision *pCollision, vec2 Pos, vec2 Waypoint, bool Grounded) const;
};

/**
 * Works out a route through the map for fly mode to follow.
 *
 * This only ever produces a list of points. It does not decide what the tee
 * does, does not touch the controller, and cannot make it move in a way the
 * controller would not have chosen on its own: fly mode simply aims at the
 * furthest point of the route it can already see, and when the marker is in
 * plain sight that is the marker itself, so the behaviour is unchanged.
 *
 * The search is A* over tiles, but the cost is time rather than distance,
 * because in this game those are very different things. Falling is nearly free,
 * running along is cheap, and climbing is expensive and only possible at all
 * where there is something within hook reach to pull on. A shortest path that
 * goes straight up an open shaft is not a path; a longer one that follows a wall
 * is. Encoding that asymmetry in the edge cost is what keeps the routes to
 * things the tee can actually do.
 *
 * The working arrays cover the whole map and are kept between searches. Entries
 * carry the number of the search that wrote them, so a new search invalidates
 * everything at once by incrementing a counter instead of clearing megabytes.
 * That is what makes a route from one end of a map to the other affordable.
 */
class CFlyPath
{
	friend struct CNullFlyPathTestAccess;
public:
	struct CSwitchState
	{
		bool m_HasSwitchers = false;
		uint8_t m_aActive[256] = {};
		bool operator==(const CSwitchState &Other) const
		{
			if(m_HasSwitchers != Other.m_HasSwitchers)
				return false;
			if(!m_HasSwitchers)
				return true;
			for(int i = 0; i < 256; ++i)
				if(m_aActive[i] != Other.m_aActive[i])
					return false;
			return true;
		}
		bool operator!=(const CSwitchState &Other) const { return !(*this == Other); }
	};
	struct CDisplayChunk
	{
		size_t m_First, m_End;
		vec2 m_Min, m_Max;
		bool Visible(vec2 Min, vec2 Max, float Margin) const
		{
			return m_Max.x + Margin >= Min.x && m_Max.y + Margin >= Min.y &&
				m_Min.x - Margin <= Max.x && m_Min.y - Margin <= Max.y;
		}
	};
	struct CUnfreezeJump
	{
		int m_EntryIndex = 0;
		int m_ExitIndex = 0;
		int m_LandIndex = 0;
		bool m_HasUnfreeze = false;
		vec2 m_EntryPos = {};
		vec2 m_FreezePos = {};
		vec2 m_ExitPos = {};
		vec2 m_UnfreezePos = {};
		vec2 m_SafeAfter = {};
	};
	struct CParkourJump
	{
		vec2 m_LandPos = {};
		vec2 m_WallCorner = {};
		vec2 m_TakeoffLip = {};
		int m_Dir = 1;
		bool m_WallHookable = false;
		bool m_HasWall = false;
		bool m_HasGap = false;
		bool m_UrgentCorner = false;
	};
	const std::vector<CDisplayChunk> &DisplayChunks() const { return m_vDisplayChunks; }
	const std::vector<CUnfreezeJump> &UnfreezeJumps() const { return m_vUnfreezeJumps; }
	bool HasUnfreezeJump() const { return !m_vUnfreezeJumps.empty(); }
	bool UnfreezeJumpAhead(vec2 Pos, CUnfreezeJump *pOut = nullptr) const;
	bool ParkourJumpAhead(const CCollision *pCollision, vec2 Pos, float HookReach, CParkourJump *pOut = nullptr) const;
	/**
	 * Recomputes the route. Returns false when no route exists, when the goal is
	 * somewhere the tee could not fit, or when the search hit its node budget.
	 */
	bool Compute(const CCollision *pCollision, vec2 Start, vec2 Goal, int MaxNodes, bool AvoidFreeze, bool PreferClearance = false, float HookReach = 0.0f, bool AvoidTeleports = false, bool AllowUnfreezeJump = false, const CSwitchState *pSwitchState = nullptr);
	void SetSwitchState(const CSwitchState &State) { m_SwitchState = State; }
	const CSwitchState &SwitchState() const { return m_SwitchState; }
	// Async searches do not reuse their workspace. Release it on the worker,
	// retaining only the geometry needed for following/drawing the finished route.
	void ReleaseSearchStorage();

	/** Drops everything, including the cached map shape. Call on map load. */
	void Reset();

	void Clear()
	{
		m_vPoints.clear();
		m_vDisplayPoints.clear();
		m_vDisplayChunks.clear();
		m_vUnfreezeJumps.clear();
		m_Anchor = 0;
		m_AnchorKnown = false;
	}
	bool Empty() const { return m_vPoints.empty(); }
	const std::vector<vec2> &Points() const { return m_vPoints; }
	const std::vector<vec2> &DisplayPoints() const { return m_vDisplayPoints.empty() ? m_vPoints : m_vDisplayPoints; }

	/**
	 * The furthest point on the route with an unobstructed line to From, or the
	 * final goal if the route is empty. Aiming at that rather than at the next
	 * point in sequence is what stops the tee from crawling along every corner
	 * of the grid: it cuts straight across whenever it can see across.
	 */
	vec2 FurthestVisible(const CCollision *pCollision, vec2 From, vec2 Fallback, float MaxDistance, bool AvoidFreeze, bool CheckBody = false, float HookReach = 0.0f) const;

	/**
	 * How far along the route a position is, in world units from the start.
	 *
	 * This is what turns "get to a point" into "make progress", and it is the
	 * difference between a controller that arrives and stops and one that builds
	 * speed. Aiming at a single near point gives no reason at all to accelerate:
	 * arriving slowly scores exactly as well as arriving fast.
	 */
	float Progress(vec2 Pos, float *pLateral) const;
	float FollowProgress(vec2 Pos, float *pLateral, const CCollision *pCollision = nullptr) const;
	vec2 StageTarget(const CCollision *pCollision, vec2 Pos, int *pStage) const;
	float StageProgress(vec2 Pos, int Stage, vec2 Target) const;
	bool PrecisionTravel(const CCollision *pCollision, vec2 Pos, vec2 Velocity, bool Previous, int *pStage) const;

	/**
	 * Re-anchors where along the route the tee currently is.
	 *
	 * Progress is measured near this anchor rather than over the whole route,
	 * because a winding map folds the route back alongside itself: standing in
	 * one corridor, a point in the corridor below can easily be the nearest one
	 * of all, and it belongs a long way further along. Taking it would make
	 * progress leap forward for standing still, and the controller would act on
	 * a number that means nothing.
	 */
	void Anchor(vec2 Pos, const CCollision *pCollision = nullptr);
	CFlySteering Steering(const CCollision *pCollision, vec2 Pos, vec2 Goal) const;

	/** Whether a map index holds a tee-teleporting entrance tile. */
	static bool IsTeleportIn(const CCollision *pCollision, int Index);
	/** Whether a map index holds an unfreeze tile on game or front layer. */
	static bool IsUnfreezeTile(const CCollision *pCollision, int Index);
	/** Whether a map index holds a normal/timed (thawable) freeze tile on game, front, or switch layer. */
	static bool IsNormalFreezeTile(const CCollision *pCollision, int Index);
	/** Whether a map index holds a deep or live freeze tile. */
	static bool IsDeepOrLiveFreezeTile(const CCollision *pCollision, int Index);

	/** Whether moving from tile (FromX, FromY) to (ToX, ToY) is blocked by a directional stopper or active laser door tile. */
	static bool StopperBlocked(const CCollision *pCollision, int FromX, int FromY, int ToX, int ToY, const CSwitchState *pSwitchState = nullptr);
	/** Snap a click slightly inside/near a wall or hazard to the closest valid tee center within ~46 px. */
	static vec2 SnapSafeGoal(const CCollision *pCollision, vec2 Goal, bool AvoidFreeze, bool AvoidTeleports = false, const CSwitchState *pSwitchState = nullptr);

	/** Straight line between two points that crosses nothing that hurts. */
	static bool SegmentSafe(const CCollision *pCollision, vec2 From, vec2 To, bool AvoidFreeze, bool CheckBody = false, bool AvoidTeleports = false, const CSwitchState *pSwitchState = nullptr);

	/** Whether a shortcut keeps a floor or usable hook within reach along exposed spans. */
	static bool SupportedSpan(const CCollision *pCollision, vec2 From, vec2 To, float HookReach);
	static int ApproachHorizon(const CCollision *pCollision, vec2 Pos, vec2 Velocity, float WaypointDistance, bool Grounded, int Horizon);

private:
	std::vector<vec2> m_vPoints;
	std::vector<vec2> m_vDisplayPoints;
	// Distance from the start of the route to each point, so progress along it
	// can be read off directly.
	std::vector<float> m_vLengths;
	// Index the tee was last known to be at, used to keep the progress reading on
	// the right part of a route that doubles back near itself.
	int m_Anchor = 0;
	bool m_AnchorKnown = false;
	std::vector<CDisplayChunk> m_vDisplayChunks;
	std::vector<CUnfreezeJump> m_vUnfreezeJumps;

	// Per search, stamped with m_Generation.
	std::vector<float> m_vCost;
	std::vector<int> m_vFrom;
	std::vector<uint32_t> m_vSeen;
	std::vector<uint32_t> m_vClosed;
	std::vector<uint8_t> m_vNoRecClimb;
	std::vector<uint8_t> m_vAirSpan;

	// Properties of the map itself, so they survive across searches. Only the
	// freeze or teleport rules can change them, and that resets the cache.
	std::vector<int8_t> m_vPassable;
	std::vector<int8_t> m_vSupported;
	std::vector<float> m_vClearance;
	std::vector<int8_t> m_vRecovery;
	std::vector<int8_t> m_vStopMask;
	float m_RecoveryReach = 0.0f;

	uint32_t m_Generation = 0;
	int m_Width = 0;
	int m_Height = 0;
	bool m_AvoidFreeze = false;
	bool m_AvoidTeleports = false;
	CSwitchState m_SwitchState;

	bool Prepare(const CCollision *pCollision, bool AvoidFreeze, bool AvoidTeleports);
	void BuildDisplayPath(const CCollision *pCollision, bool AvoidFreeze);
	void BuildDisplayChunks();
};

class CFlyPathJob final : public IJob
{
	std::vector<CTile> m_vTiles;
	std::vector<CTile> m_vFront;
	std::vector<CTeleTile> m_vTele;
	std::vector<CSwitchTile> m_vSwitch;
	std::vector<CDoorTile> m_vDoor;
	CCollision m_Collision;
	vec2 m_Start;
	int m_MaxNodes;
	float m_HookReach;
	bool m_AvoidTeleports;
	bool m_AllowUnfreezeJump;
	CFlyPath::CSwitchState m_SwitchState;

	void Run() override;

public:
	CFlyPath m_Path;
	const vec2 m_Goal;
	bool m_Found = false;
	CFlyPathJob(const CCollision &Collision, vec2 Start, vec2 Goal, int MaxNodes, float HookReach, bool AvoidTeleports = false, bool AllowUnfreezeJump = false, const CFlyPath::CSwitchState &SwitchState = {});
};

#endif
