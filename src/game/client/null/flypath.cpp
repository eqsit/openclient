// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "flypath.h"

#include <base/math.h>

#include <engine/shared/config.h>

#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <limits>
#include <queue>

namespace {

constexpr int TILE = 32;

// The tee's collision box is 28 units across, so it fits through a one tile gap
// but not through anything narrower. Every candidate tile is tested with the box
// rather than as a point, which is what keeps routes out of places the tee would
// simply get stuck in.
constexpr float TEE_HALF_SIZE = 14.0f;

// Cost multipliers per tile of travel, in rough proportion to how long each
// actually takes.
//
// Falling is free movement the game gives away, running along the flat is the
// baseline, and climbing has to be paid for: it needs a hook, which needs
// something to hook, and even then it is slower than falling the same distance.
constexpr float COST_DOWN = 0.6f;
constexpr float COST_UP = 3.0f;

// Sideways travel costs different amounts depending on how it is done, and the
// order here is not intuition, it is the tuning: ground friction is 0.5 and air
// friction is 0.95, so a tee in the air keeps almost all of its speed from tick
// to tick while one on the ground is fighting to hold any.
//
// Swinging along past walls is therefore the fast lane and running along the
// floor is the slow one. Treating both as plain distance is what had routes
// hugging the bottom of every wide corridor, which looks like the short way and
// is the slow way.
constexpr float COST_SWING = 0.7f; // airborne with something in reach to hook
constexpr float COST_RUN = 1.0f; // along the floor
constexpr float COST_DRIFT = 1.5f; // airborne with nothing in reach: no control

// Climbing with nothing in reach to pull on is not slow, it is impossible. It is
// priced rather than forbidden so that a route can still cross a short open gap
// on jump momentum, while anything longer gets routed along a wall instead.
constexpr float COST_UNSUPPORTED_UP = 9.0f;

// How far out to look for something hookable when deciding whether a climb is
// supported. The hook reaches 380 units, but a route that only works at maximum
// extension is not one to rely on.
constexpr int SUPPORT_RANGE_TILES = 7;

// A ceiling or upper wall has to take the hook, not merely be solid.
bool CanRecover(const CCollision *pCollision, vec2 Pos, float HookReach)
{
	if(pCollision->CheckPoint(Pos + vec2(0.0f, 18.0f)))
		return true;
	constexpr vec2 aDirections[] = {{0.0f, -1.0f}, {-0.6f, -0.8f}, {0.6f, -0.8f},
		{-0.92f, -0.39f}, {0.92f, -0.39f}};
	for(const vec2 Direction : aDirections)
	{
		// Skip the per-world-unit hook ray in open air.
		for(float Along = 16.0f; Along <= HookReach; Along += 16.0f)
		{
			const vec2 Sample = Pos + Direction * Along;
			if(pCollision->GetCollisionAt(Sample.x, Sample.y) != TILE_SOLID)
				continue;
			if(pCollision->IntersectLineTeleHook(Pos, Pos + Direction * Along, nullptr, nullptr, nullptr) == TILE_SOLID)
				return true;
			break;
		}
	}
	return false;
}

class CNode
{
public:
	int m_Index;
	float m_Estimate;
	bool operator<(const CNode &Other) const { return m_Estimate > Other.m_Estimate; }
};

} // namespace

CFlyPathJob::CFlyPathJob(const CCollision &Collision, vec2 Start, vec2 Goal, int MaxNodes, float HookReach, bool AvoidTeleports, bool AllowUnfreezeJump, const CFlyPath::CSwitchState &SwitchState) :
	m_Start(Start),
	m_MaxNodes(MaxNodes),
	m_HookReach(HookReach),
	m_AvoidTeleports(AvoidTeleports),
	m_AllowUnfreezeJump(AllowUnfreezeJump),
	m_SwitchState(SwitchState),
	m_Goal(Goal)
{
	const size_t Count = (size_t)Collision.GetWidth() * Collision.GetHeight();
	m_vTiles.assign(Collision.GameLayer(), Collision.GameLayer() + Count);
	if(Collision.FrontLayer())
		m_vFront.assign(Collision.FrontLayer(), Collision.FrontLayer() + Count);
	if(Collision.TeleLayer())
		m_vTele.assign(Collision.TeleLayer(), Collision.TeleLayer() + Count);
	if(Collision.SwitchLayer())
		m_vSwitch.assign(Collision.SwitchLayer(), Collision.SwitchLayer() + Count);
	if(Collision.m_pDoor)
		m_vDoor.assign(Collision.m_pDoor, Collision.m_pDoor + Count);
	m_Collision.m_Width = Collision.GetWidth();
	m_Collision.m_Height = Collision.GetHeight();
	m_Collision.m_HighestSwitchNumber = Collision.m_HighestSwitchNumber;
	m_Collision.m_pTiles = m_vTiles.data();
	m_Collision.m_pFront = m_vFront.empty() ? nullptr : m_vFront.data();
	m_Collision.m_pTele = m_vTele.empty() ? nullptr : m_vTele.data();
	m_Collision.m_pSwitch = m_vSwitch.empty() ? nullptr : m_vSwitch.data();
	m_Collision.m_pDoor = m_vDoor.empty() ? nullptr : m_vDoor.data();
}

void CFlyPathJob::Run()
{
	m_Found = m_Path.Compute(&m_Collision, m_Start, m_Goal, m_MaxNodes, true, true, m_HookReach, m_AvoidTeleports, m_AllowUnfreezeJump, m_SwitchState.m_HasSwitchers ? &m_SwitchState : nullptr);
	m_Path.ReleaseSearchStorage();
	m_Collision.m_pTiles = m_Collision.m_pFront = nullptr;
	m_Collision.m_pTele = nullptr;
	m_Collision.m_pSwitch = nullptr;
	m_Collision.m_pDoor = nullptr;
	std::vector<CTile>().swap(m_vTiles);
	std::vector<CTile>().swap(m_vFront);
	std::vector<CTeleTile>().swap(m_vTele);
	std::vector<CSwitchTile>().swap(m_vSwitch);
	std::vector<CDoorTile>().swap(m_vDoor);
}

bool CFlyPath::IsTeleportIn(const CCollision *pCollision, int Index)
{
	if(pCollision == nullptr || Index < 0 || pCollision->TeleLayer() == nullptr)
		return false;
	return pCollision->IsTeleport(Index) != 0 ||
	       pCollision->IsEvilTeleport(Index) != 0 ||
	       pCollision->IsCheckTeleport(Index) ||
	       pCollision->IsCheckEvilTeleport(Index);
}

bool CFlyPath::IsUnfreezeTile(const CCollision *pCollision, int Index)
{
	if(pCollision == nullptr || Index < 0)
		return false;
	return pCollision->GetTileIndex(Index) == TILE_UNFREEZE ||
	       pCollision->GetFrontTileIndex(Index) == TILE_UNFREEZE;
}

bool CFlyPath::IsNormalFreezeTile(const CCollision *pCollision, int Index)
{
	if(pCollision == nullptr || Index < 0)
		return false;
	if(pCollision->GetTileIndex(Index) == TILE_FREEZE || pCollision->GetFrontTileIndex(Index) == TILE_FREEZE)
		return true;
	if(pCollision->SwitchLayer() != nullptr &&
		pCollision->GetSwitchType(Index) == TILE_FREEZE &&
		pCollision->GetSwitchNumber(Index) == 0 &&
		pCollision->GetSwitchDelay(Index) > 0)
		return true;
	return false;
}

bool CFlyPath::IsDeepOrLiveFreezeTile(const CCollision *pCollision, int Index)
{
	if(pCollision == nullptr || Index < 0)
		return false;
	const int Tile = pCollision->GetTileIndex(Index);
	const int Front = pCollision->GetFrontTileIndex(Index);
	if(Tile == TILE_DFREEZE || Front == TILE_DFREEZE || Tile == TILE_LFREEZE || Front == TILE_LFREEZE)
		return true;
	if(pCollision->SwitchLayer() != nullptr &&
		pCollision->GetSwitchType(Index) == TILE_DFREEZE &&
		pCollision->GetSwitchNumber(Index) == 0)
		return true;
	return false;
}

static bool FlyPathSwitchActiveCb(unsigned char Number, void *pUser)
{
	const auto *pState = static_cast<const CFlyPath::CSwitchState *>(pUser);
	if(!pState || !pState->m_HasSwitchers)
		return true; // Default: unswitched doors are active (closed/blocking) until deactivated.
	return pState->m_aActive[Number] != 0;
}

bool CFlyPath::StopperBlocked(const CCollision *pCollision, int FromX, int FromY, int ToX, int ToY, const CSwitchState *pSwitchState)
{
	if(pCollision == nullptr)
		return false;
	const int Dx = ToX - FromX;
	const int Dy = ToY - FromY;
	if(Dx == 0 && Dy == 0)
		return false;
	const auto MaskAt = [&](int Tx, int Ty) {
		const vec2 At(Tx * TILE + TILE / 2.0f, Ty * TILE + TILE / 2.0f);
		return pCollision->GetMoveRestrictions(FlyPathSwitchActiveCb, const_cast<CSwitchState *>(pSwitchState), At, (float)TILE);
	};
	const int Restrict = MaskAt(FromX, FromY);
	if((Dx > 0 && (Restrict & CANTMOVE_RIGHT)) ||
		(Dx < 0 && (Restrict & CANTMOVE_LEFT)) ||
		(Dy > 0 && (Restrict & CANTMOVE_DOWN)) ||
		(Dy < 0 && (Restrict & CANTMOVE_UP)))
		return true;
	if(Dx != 0 && Dy != 0)
	{
		// Diagonal step crosses both orthogonal edges; block if either intermediate edge is stopped.
		const int SideX = MaskAt(FromX + Dx, FromY);
		const int SideY = MaskAt(FromX, FromY + Dy);
		if((Dy > 0 && (SideX & CANTMOVE_DOWN)) || (Dy < 0 && (SideX & CANTMOVE_UP)) ||
			(Dx > 0 && (SideY & CANTMOVE_RIGHT)) || (Dx < 0 && (SideY & CANTMOVE_LEFT)))
			return true;
	}
	return false;
}

vec2 CFlyPath::SnapSafeGoal(const CCollision *pCollision, vec2 Goal, bool AvoidFreeze, bool AvoidTeleports, const CSwitchState *pSwitchState)
{
	if(pCollision == nullptr)
		return Goal;
	if(SegmentSafe(pCollision, Goal, Goal, AvoidFreeze, true, AvoidTeleports, pSwitchState))
		return Goal;
	const float MapW = pCollision->GetWidth() * (float)TILE;
	const float MapH = pCollision->GetHeight() * (float)TILE;
	bool Found = false;
	float BestDist = 48.0f;
	vec2 Best = Goal;
	const auto Consider = [&](vec2 Cand) {
		if(Cand.x < 16.0f || Cand.y < 16.0f || Cand.x > MapW - 16.0f || Cand.y > MapH - 16.0f)
			return;
		const float Dist = distance(Goal, Cand);
		if(Dist >= BestDist)
			return;
		if(SegmentSafe(pCollision, Cand, Cand, AvoidFreeze, true, AvoidTeleports, pSwitchState))
		{
			BestDist = Dist;
			Best = Cand;
			Found = true;
		}
	};
	const int Gx = round_to_int(Goal.x) / TILE;
	const int Gy = round_to_int(Goal.y) / TILE;
	for(int Dy = -1; Dy <= 1; ++Dy)
		for(int Dx = -1; Dx <= 1; ++Dx)
			Consider(vec2((Gx + Dx) * TILE + TILE / 2.0f, (Gy + Dy) * TILE + TILE / 2.0f));
	for(float Radius : {4.0f, 8.0f, 12.0f, 16.0f, 22.0f, 28.0f, 36.0f, 44.0f})
	{
		if(Found && Radius >= BestDist)
			break;
		for(int k = 0; k < 16; ++k)
		{
			const float Angle = (2.0f * pi * (float)k) / 16.0f;
			Consider(Goal + vec2(std::cos(Angle), std::sin(Angle)) * Radius);
		}
	}
	return Best;
}

bool CFlyPath::UnfreezeJumpAhead(vec2 Pos, CUnfreezeJump *pOut) const
{
	if(m_vUnfreezeJumps.empty() || m_vPoints.empty())
		return false;
	for(const CUnfreezeJump &Jump : m_vUnfreezeJumps)
	{
		const int PastIdx = std::max(Jump.m_ExitIndex, Jump.m_LandIndex);
		vec2 Axis = Jump.m_ExitPos - Jump.m_EntryPos;
		if(length(Axis) > 0.001f)
			Axis = normalize(Axis);
		const bool PastPlane = length(Axis) > 0.5f && m_Anchor >= Jump.m_EntryIndex &&
			dot(Pos - Jump.m_ExitPos, Axis) >= -4.0f && distance(Pos, Jump.m_EntryPos) > 48.0f;
		const bool AlreadyCrossed = m_Anchor > PastIdx || PastPlane ||
			(m_Anchor >= Jump.m_ExitIndex &&
			 distance(Pos, Jump.m_SafeAfter) < distance(Pos, Jump.m_EntryPos) &&
			 distance(Pos, Jump.m_EntryPos) > 48.0f);
		if(AlreadyCrossed)
			continue;
		if(m_Anchor + 18 < Jump.m_EntryIndex)
			break;
		if(distance(Pos, Jump.m_EntryPos) <= 320.0f || distance(Pos, Jump.m_FreezePos) <= 320.0f ||
			(m_Anchor >= Jump.m_EntryIndex && m_Anchor <= PastIdx))
		{
			if(pOut)
				*pOut = Jump;
			return true;
		}
	}
	return false;
}

bool CFlyPath::ParkourJumpAhead(const CCollision *pCollision, vec2 Pos, float HookReach, CParkourJump *pOut) const
{
	if(pCollision == nullptr || m_vPoints.size() < 3)
		return false;
	const int N = (int)m_vPoints.size();
	const int StartIdx = std::clamp(m_Anchor, 0, N - 1);
	const int EndIdx = std::min(N - 1, StartIdx + 30);
	const float Reach = std::min(HookReach * 0.87f, 384.0f);
	const auto HasFreezeAt = [&](vec2 At) {
		const int Idx = pCollision->GetPureMapIndex(At);
		return IsNormalFreezeTile(pCollision, Idx) || IsDeepOrLiveFreezeTile(pCollision, Idx);
	};

	int AirRun = 0;
	int MaxAirRun = 0;
	for(int k = StartIdx + 1; k <= EndIdx; ++k)
	{
		const vec2 P = m_vPoints[k];
		if(HasFreezeAt(P))
			return false;

		vec2 LandPos = P;
		bool PGrounded = pCollision->CheckPoint(P + vec2(0.0f, 20.0f));
		if(!PGrounded && P.y < Pos.y - 40.0f && k + 1 < N &&
			m_vPoints[k].y <= m_vPoints[k - 1].y && m_vPoints[k + 1].y >= m_vPoints[k].y &&
			pCollision->CheckPoint(P + vec2(0.0f, 52.0f)) && !HasFreezeAt(P + vec2(0.0f, 32.0f)))
		{
			LandPos = P + vec2(0.0f, 32.0f);
			PGrounded = true;
		}
		if(!PGrounded)
		{
			if(HookReach <= 0.0f || !CanRecover(pCollision, P, Reach))
			{
				++AirRun;
				MaxAirRun = std::max(MaxAirRun, AirRun);
			}
			continue;
		}

		const float Dx = LandPos.x - Pos.x;
		const float Dy = Pos.y - LandPos.y; // positive when climbing up
		if(std::abs(Dx) < 18.0f || std::abs(Dx) > 680.0f)
		{
			AirRun = 0;
			continue;
		}
		const int Dir = Dx > 0.0f ? 1 : -1;
		int EdgeTx = round_to_int(LandPos.x) / TILE;
		const int EdgeTy = round_to_int(LandPos.y + 20.0f) / TILE;
		const int Width = pCollision->GetWidth();
		const int Height = pCollision->GetHeight();
		if(EdgeTx < 0 || EdgeTx >= Width || EdgeTy < 1 || EdgeTy >= Height)
		{
			AirRun = 0;
			continue;
		}
		for(int Step = 0; Step < 6; ++Step)
		{
			const int PrevTx = EdgeTx - Dir;
			if(PrevTx < 0 || PrevTx >= Width)
				break;
			if(pCollision->CheckPoint(vec2(PrevTx * TILE + 16.0f, EdgeTy * TILE + 16.0f)) &&
				!pCollision->CheckPoint(vec2(PrevTx * TILE + 16.0f, (EdgeTy - 1) * TILE + 16.0f)))
			{
				EdgeTx = PrevTx;
			}
			else
				break;
		}
		const float WallEdgeX = Dir > 0 ? (float)(EdgeTx * TILE) : (float)((EdgeTx + 1) * TILE);
		const float WallTopY = (float)(EdgeTy * TILE);
		const float DistToWall = (WallEdgeX - Pos.x) * (float)Dir;
		if(DistToWall < -16.0f)
		{
			AirRun = 0;
			continue;
		}

		int WallHeightTiles = 0;
		for(int r = 0; r < 14 && EdgeTy + r < Height; ++r)
		{
			const float SampleY = (EdgeTy + r) * TILE + 16.0f;
			const bool SolidFace = pCollision->CheckPoint(vec2(EdgeTx * TILE + 16.0f, SampleY));
			const int FrontTx = EdgeTx - Dir;
			const bool OpenFront = FrontTx >= 0 && FrontTx < Width &&
				!pCollision->CheckPoint(vec2(FrontTx * TILE + 16.0f, SampleY));
			if(SolidFace && OpenFront)
				++WallHeightTiles;
			else
				break;
		}

		// Require clear open headroom above the lip so tight freeze-lined ceilings stay in ExploreTravel.
		const vec2 AboveIn(WallEdgeX + Dir * 16.0f, WallTopY - 16.0f);
		const vec2 AboveOut(WallEdgeX - Dir * 16.0f, WallTopY - 16.0f);
		const bool OpenHeadroom =
			!pCollision->CheckPoint(AboveOut) &&
			!pCollision->CheckPoint(AboveOut + vec2(0.0f, -32.0f)) &&
			SegmentSafe(pCollision, AboveOut, AboveIn, true, true, m_AvoidTeleports, &m_SwitchState) &&
			SegmentSafe(pCollision, AboveIn, AboveIn + vec2(0.0f, -48.0f), true, false, m_AvoidTeleports, &m_SwitchState);
		if(!OpenHeadroom)
		{
			AirRun = 0;
			continue;
		}

		const bool WallHookable =
			pCollision->GetCollisionAt(EdgeTx * TILE + 16.0f, EdgeTy * TILE + 16.0f) == TILE_SOLID ||
			(WallHeightTiles >= 2 && pCollision->GetCollisionAt(EdgeTx * TILE + 16.0f, (EdgeTy + 1) * TILE + 16.0f) == TILE_SOLID);

		// Locate the takeoff edge along our current floor (for raised-platform gap jumps).
		vec2 TakeoffLip = Pos;
		bool FoundFloorDrop = false;
		bool OnFloor = false;
		const int FloorTy = round_to_int(Pos.y + 20.0f) / TILE;
		if(FloorTy >= 0 && FloorTy < Height)
		{
			const int CurTx = round_to_int(Pos.x) / TILE;
			if(CurTx >= 0 && CurTx < Width && pCollision->CheckPoint(vec2(CurTx * TILE + 16.0f, FloorTy * TILE + 16.0f)))
			{
				OnFloor = true;
				int LipTx = CurTx;
				for(int s = 1; s <= 12; ++s)
				{
					const int NextTx = CurTx + Dir * s;
					if(NextTx < 0 || NextTx >= Width)
						break;
					const float NextCenterX = NextTx * TILE + 16.0f;
					if((NextCenterX - WallEdgeX) * Dir >= 0.0f)
						break;
					if(pCollision->CheckPoint(vec2(NextCenterX, FloorTy * TILE + 16.0f)) &&
						!pCollision->CheckPoint(vec2(NextCenterX, (FloorTy - 1) * TILE + 16.0f)))
					{
						LipTx = NextTx;
					}
					else
					{
						FoundFloorDrop = !pCollision->CheckPoint(vec2(NextCenterX, FloorTy * TILE + 16.0f));
						break;
					}
				}
				const float LipX = Dir > 0 ? (float)((LipTx + 1) * TILE) : (float)(LipTx * TILE);
				TakeoffLip = vec2(LipX, (float)(FloorTy * TILE) - 14.0f);
			}
		}

		const float GapSpan = (WallEdgeX - TakeoffLip.x) * (float)Dir;
		const bool HasGap = (FoundFloorDrop && GapSpan >= 88.0f) || (!OnFloor && MaxAirRun >= 3);
		const float DistToLip = (TakeoffLip.x - Pos.x) * (float)Dir;
		const bool UrgentCorner = WallHeightTiles >= 3 && DistToWall <= 80.0f && Dy >= 6.0f && Dy <= 96.0f;
		const bool WallVault = WallHeightTiles >= 3 && DistToWall <= 240.0f && (Dy >= 44.0f || UrgentCorner);
		const bool GapJump = HasGap && Dy >= -64.0f && DistToLip <= 192.0f && DistToWall <= 640.0f;
		const bool UnhookableClimb = !WallHookable && WallHeightTiles >= 3 && Dy >= 80.0f && DistToWall <= 220.0f;
		if(WallVault || GapJump || UnhookableClimb)
		{
			if(pOut)
			{
				pOut->m_LandPos = vec2(WallEdgeX + Dir * 16.0f, WallTopY - 16.0f);
				pOut->m_WallCorner = vec2(WallEdgeX, WallTopY);
				pOut->m_TakeoffLip = TakeoffLip;
				pOut->m_Dir = Dir;
				pOut->m_WallHookable = WallHookable;
				pOut->m_HasWall = WallHeightTiles >= 3;
				pOut->m_HasGap = HasGap;
				pOut->m_UrgentCorner = UrgentCorner;
			}
			return true;
		}
		AirRun = 0;
	}
	return false;
}

void CFlyPath::ReleaseSearchStorage()
{
	std::vector<float>().swap(m_vCost);
	std::vector<int>().swap(m_vFrom);
	std::vector<uint32_t>().swap(m_vSeen);
	std::vector<uint32_t>().swap(m_vClosed);
	std::vector<uint8_t>().swap(m_vNoRecClimb);
	std::vector<uint8_t>().swap(m_vAirSpan);
	std::vector<int8_t>().swap(m_vPassable);
	std::vector<int8_t>().swap(m_vSupported);
	std::vector<float>().swap(m_vClearance);
	std::vector<int8_t>().swap(m_vRecovery);
	std::vector<int8_t>().swap(m_vStopMask);
	m_Width = m_Height = 0;
	m_Generation = 0;
	m_RecoveryReach = 0;
}

void CFlyPath::Reset()
{
	Clear();
	m_vCost.clear();
	m_vFrom.clear();
	m_vSeen.clear();
	m_vClosed.clear();
	m_vNoRecClimb.clear();
	m_vAirSpan.clear();
	m_vPassable.clear();
	m_vSupported.clear();
	m_vClearance.clear();
	m_vRecovery.clear();
	m_vStopMask.clear();
	m_Generation = 0;
	m_Width = 0;
	m_Height = 0;
	m_Anchor = 0;
}

bool CFlyPath::Prepare(const CCollision *pCollision, bool AvoidFreeze, bool AvoidTeleports)
{
	const int Width = pCollision->GetWidth();
	const int Height = pCollision->GetHeight();
	if(Width <= 0 || Height <= 0)
		return false;

	// A different map, or a different rule about freeze/teleports, invalidates what was
	// worked out about the terrain.
	if(Width != m_Width || Height != m_Height || AvoidFreeze != m_AvoidFreeze || AvoidTeleports != m_AvoidTeleports)
	{
		const size_t Count = (size_t)Width * Height;
		m_Width = Width;
		m_Height = Height;
		m_AvoidFreeze = AvoidFreeze;
		m_AvoidTeleports = AvoidTeleports;
		m_vCost.assign(Count, 0.0f);
		m_vFrom.assign(Count, -1);
		m_vSeen.assign(Count, 0);
		m_vClosed.assign(Count, 0);
		m_vPassable.assign(Count, -1);
		m_vSupported.assign(Count, -1);
		m_vClearance.clear();
		m_vRecovery.clear();
		m_vStopMask.assign(Count, -1);
		m_Generation = 0;
	}
	return true;
}

bool CFlyPath::Compute(const CCollision *pCollision, vec2 Start, vec2 Goal, int MaxNodes, bool AvoidFreeze, bool PreferClearance, float HookReach, bool AvoidTeleports, bool AllowUnfreezeJump, const CSwitchState *pSwitchState)
{
	Clear();
	if(pCollision == nullptr)
		return false;

	const CSwitchState ActiveSwitches = pSwitchState ? *pSwitchState : CSwitchState{};
	if(ActiveSwitches != m_SwitchState)
	{
		m_SwitchState = ActiveSwitches;
		m_vStopMask.assign(m_vStopMask.size(), -1);
	}

	const int StartX = round_to_int(Start.x) / TILE;
	const int StartY = round_to_int(Start.y) / TILE;
	const int GoalX = round_to_int(Goal.x) / TILE;
	const int GoalY = round_to_int(Goal.y) / TILE;
	const int Width = pCollision->GetWidth();
	const int Height = pCollision->GetHeight();
	const bool GoalInBounds = GoalX >= 0 && GoalY >= 0 && GoalX < Width && GoalY < Height;
	// If the user explicitly clicked a teleport entrance, allow entering it;
	// otherwise keep teleports off the route.
	const bool EffectiveAvoidTele = AvoidTeleports && !(GoalInBounds && IsTeleportIn(pCollision, GoalY * Width + GoalX));
	if(!Prepare(pCollision, AvoidFreeze, EffectiveAvoidTele))
		return false;

	HookReach = std::clamp(HookReach, 0.0f, 384.0f);
	const bool TrackUnsupClimb = PreferClearance && HookReach > 0.0f;
	if(TrackUnsupClimb && (m_vRecovery.empty() || m_RecoveryReach != HookReach))
	{
		m_RecoveryReach = HookReach;
		m_vRecovery.assign(m_vCost.size(), -1);
	}
	if(TrackUnsupClimb && m_vNoRecClimb.size() != m_vCost.size())
	{
		m_vNoRecClimb.assign(m_vCost.size(), 0);
		m_vAirSpan.assign(m_vCost.size(), 0);
	}

	const auto Inside = [&](int x, int y) {
		return x >= 0 && y >= 0 && x < m_Width && y < m_Height;
	};
	const auto Id = [&](int x, int y) { return y * m_Width + x; };
	const auto Center = [](int x, int y) {
		return vec2(x * TILE + TILE / 2.0f, y * TILE + TILE / 2.0f);
	};

	const auto BoxFits = [&](int x, int y) {
		// Center(x, y) +/- 14px lies strictly inside [x*32+2, x*32+30], so all 4 corners
		// share tile (x, y); a single collision check is exact and 4x faster.
		return !pCollision->CheckPoint(Center(x, y));
	};

	// A tile is passable when the tee's whole box fits in it and it is not
	// something that ends the trip. Answered once per tile per map.
	const auto Passable = [&](int x, int y) {
		if(!Inside(x, y))
			return false;

		int8_t &Cached = m_vPassable[Id(x, y)];
		if(Cached >= 0)
			return Cached != 0;

		if(!BoxFits(x, y))
		{
			Cached = 0;
			return false;
		}

		const int Index = Id(x, y);
		const int Tile = pCollision->GetTileIndex(Index);
		const int Front = pCollision->GetFrontTileIndex(Index);
		const bool Deadly = Tile == TILE_DEATH || Front == TILE_DEATH;
		const bool Frozen = AvoidFreeze && (IsNormalFreezeTile(pCollision, Index) || IsDeepOrLiveFreezeTile(pCollision, Index));
		const bool Tele = EffectiveAvoidTele && IsTeleportIn(pCollision, Index);
		Cached = Deadly || Frozen || Tele ? 0 : 1;
		return Cached != 0;
	};
	// Allow stepping out if the tee starts on a teleport-in tile.
	const auto PassableOrStartTele = [&](int x, int y) {
		if(Passable(x, y))
			return true;
		if(EffectiveAvoidTele && x == StartX && y == StartY && Inside(x, y) && BoxFits(x, y))
		{
			const int Index = Id(x, y);
			const int Tile = pCollision->GetTileIndex(Index);
			const int Front = pCollision->GetFrontTileIndex(Index);
			const bool Deadly = Tile == TILE_DEATH || Front == TILE_DEATH;
			const bool Frozen = AvoidFreeze && (IsNormalFreezeTile(pCollision, Index) || IsDeepOrLiveFreezeTile(pCollision, Index));
			return !Deadly && !Frozen;
		}
		return false;
	};

	// Is there anything within hook reach to climb on? A ring scan rather than
	// real ray casts: this only has to tell a wall from open sky.
	const auto Supported = [&](int x, int y) {
		int8_t &Cached = m_vSupported[Id(x, y)];
		if(Cached >= 0)
			return Cached != 0;

		Cached = 0;
		static const int s_aOffsetX[8] = {1, -1, 0, 0, 1, 1, -1, -1};
		static const int s_aOffsetY[8] = {0, 0, 1, -1, 1, -1, 1, -1};
		for(int Distance = 1; Distance <= SUPPORT_RANGE_TILES; Distance++)
		{
			for(int Dir = 0; Dir < 8; Dir++)
			{
				const int TestX = x + s_aOffsetX[Dir] * Distance;
				const int TestY = y + s_aOffsetY[Dir] * Distance;
				if(!Inside(TestX, TestY))
					continue;
				// Only hookable solid surfaces provide climbing support; NOHOOK walls do not.
				if(pCollision->GetCollisionAt(TestX * TILE + TILE / 2.0f, TestY * TILE + TILE / 2.0f) == TILE_SOLID)
				{
					Cached = 1;
					return true;
				}
			}
		}
		return false;
	};

	// Standing on something, which is what separates the slow lane from the fast
	// one.
	const auto Grounded = [&](int x, int y) {
		return Inside(x, y + 1) && pCollision->CheckPoint(x * TILE + TILE / 2.0f, (y + 1) * TILE + TILE / 2.0f);
	};
	const auto StopMask = [&](int x, int y) -> int {
		const int Index = Id(x, y);
		int8_t &Cached = m_vStopMask[Index];
		if(Cached >= 0)
			return Cached;
		Cached = (int8_t)pCollision->GetMoveRestrictions(FlyPathSwitchActiveCb, const_cast<CSwitchState *>(&m_SwitchState), Center(x, y), (float)TILE);
		return Cached;
	};

	if(PreferClearance && !SegmentSafe(pCollision, Goal, Goal, AvoidFreeze, true, EffectiveAvoidTele, &m_SwitchState))
		return false;
	if(!PassableOrStartTele(StartX, StartY) || !Passable(GoalX, GoalY))
		return false;

	// Directional heuristic: climbing costs at least COST_UP per tile, falling COST_DOWN,
	// horizontal travel COST_SWING. On long-range routes (>45 tiles) a modest 1.25x weight
	// focuses the search toward the goal and cuts node expansions 4x-8x.
	const auto Heuristic = [&](int x, int y) {
		const float Dx = std::abs((float)(x - GoalX));
		const float Up = (float)std::max(0, y - GoalY);
		const float Down = (float)std::max(0, GoalY - y);
		const float Vert = Up + Down;
		const float Diag = std::min(Dx, Vert);
		const float StraightX = Dx - Diag;
		const float Base = Up * COST_UP + Down * COST_DOWN + StraightX * COST_SWING + Diag * (0.414f * COST_DOWN);
		return (Dx + Vert > 45.0f) ? Base * 1.25f : Base;
	};

	// Charge for proximity to hazardous tiles without blocking one-tile passages.
	// These map costs supplement the controller's live physics checks.
	if(PreferClearance && m_vClearance.empty())
		m_vClearance.assign(m_vCost.size(), -1.0f);
	const auto ClearanceCost = [&](int X, int Y) {
		float &Cached = m_vClearance[Id(X, Y)];
		if(Cached >= 0.0f)
			return Cached;
		float Cost = 0.0f;
		for(int OffsetY = -1; OffsetY <= 1; ++OffsetY)
		{
			for(int OffsetX = -1; OffsetX <= 1; ++OffsetX)
			{
				const int NearX = X + OffsetX;
				const int NearY = Y + OffsetY;
				if((!OffsetX && !OffsetY) || !Inside(NearX, NearY))
					continue;
				const int Index = Id(NearX, NearY);
				if(pCollision->CheckPoint(Center(NearX, NearY)))
					Cost += OffsetX == 0 || OffsetY == 0 ? 0.18f : 0.08f;
				const bool IsDead = pCollision->GetTileIndex(Index) == TILE_DEATH || pCollision->GetFrontTileIndex(Index) == TILE_DEATH;
				const bool IsFrz = AvoidFreeze && (IsNormalFreezeTile(pCollision, Index) || IsDeepOrLiveFreezeTile(pCollision, Index));
				if(IsDead || IsFrz)
					Cost += OffsetX == 0 || OffsetY == 0 ? 0.75f : 0.30f;
				if(EffectiveAvoidTele && IsTeleportIn(pCollision, Index))
					Cost += OffsetX == 0 || OffsetY == 0 ? 0.85f : 0.35f;
			}
		}
		Cached = Cost;
		return Cached;
	};

	const auto Cost = [&](int Index) {
		return m_vSeen[Index] == m_Generation ? m_vCost[Index] : std::numeric_limits<float>::max();
	};

	constexpr uint8_t BRIDGE_NONE = 255;
	constexpr uint8_t MAX_AIR_RECOVERY = 3;
	constexpr uint8_t MAX_DROP_FREEZE = 120;
	constexpr uint8_t MAX_SIDE_FREEZE = 5;
	constexpr uint8_t MAX_UP_FREEZE = 5;
	constexpr uint8_t MAX_UP_PASSIVE = 2;
	// Exact DDNet discrete physics: ground jump (180.9px) + apex air-jump (150.0px) = 330.9px.
	// 10 tiles (320px) is the razor-edge maximum without hook support; 11+ tiles (352px) is impossible.
	// Unsupported horizontal/upward air glide (even with floor-hook slingshot) cannot exceed ~20 tiles.
	constexpr int MAX_UNSUP_CLIMB = 10;
	constexpr int MAX_UNSUP_AIR_SPAN = 20;
	std::vector<uint8_t> vAirDist;
	std::vector<uint8_t> vFreezeReach;
	std::vector<uint8_t> vFreezeToUnf;
	std::vector<uint8_t> vIsBridgeFreeze;
	std::vector<uint8_t> vFreezeStreak;
	std::vector<uint8_t> vFreezeUpStreak;
	std::vector<uint8_t> vUnfreezeAir;
	std::vector<uint8_t> vDropAir;
	uint8_t aBlockingDoors[256] = {};
	bool AnyBlockingDoor = false;

	const auto RunAStar = [&](bool UseBridge) {
		m_Generation++;
		if(UseBridge)
		{
			vFreezeStreak.assign(m_vCost.size(), 0);
			vFreezeUpStreak.assign(m_vCost.size(), 0);
		}
		std::priority_queue<CNode> Open;
		const int StartIndex = Id(StartX, StartY);
		m_vCost[StartIndex] = 0.0f;
		m_vFrom[StartIndex] = -1;
		m_vSeen[StartIndex] = m_Generation;
		if(TrackUnsupClimb)
		{
			m_vNoRecClimb[StartIndex] = 0;
			m_vAirSpan[StartIndex] = 0;
		}
		Open.push({StartIndex, Heuristic(StartX, StartY)});

		int Expanded = 0;
		while(!Open.empty())
		{
			const CNode Current = Open.top();
			Open.pop();
			if(m_vClosed[Current.m_Index] == m_Generation)
				continue;
			m_vClosed[Current.m_Index] = m_Generation;

			const int x = Current.m_Index % m_Width;
			const int y = Current.m_Index / m_Width;
			if(x == GoalX && y == GoalY)
				return true;

			if(++Expanded > MaxNodes)
				break;

			const bool CurIsBridge = UseBridge && vIsBridgeFreeze[Current.m_Index] != 0;
			const uint8_t CurStreak = UseBridge ? vFreezeStreak[Current.m_Index] : 0;
			const uint8_t CurUpStreak = UseBridge ? vFreezeUpStreak[Current.m_Index] : 0;

			for(int Dx = -1; Dx <= 1; Dx++)
			{
				for(int Dy = -1; Dy <= 1; Dy++)
				{
					if(Dx == 0 && Dy == 0)
						continue;

					const int NextX = x + Dx;
					const int NextY = y + Dy;
					if(!Inside(NextX, NextY))
						continue;
					// Respect one-way / two-way / all-way stopper tiles and active laser doors.
					const int CurStop = StopMask(x, y);
					if((Dx > 0 && (CurStop & CANTMOVE_RIGHT)) ||
						(Dx < 0 && (CurStop & CANTMOVE_LEFT)) ||
						(Dy > 0 && (CurStop & CANTMOVE_DOWN)) ||
						(Dy < 0 && (CurStop & CANTMOVE_UP)))
					{
						CDoorTile DoorTile;
						pCollision->GetDoorTile(Id(NextX, NextY), &DoorTile);
						if(DoorTile.m_Index != 0 && DoorTile.m_Number > 0 &&
							FlyPathSwitchActiveCb(DoorTile.m_Number, const_cast<CSwitchState *>(&m_SwitchState)))
						{
							aBlockingDoors[DoorTile.m_Number] = 1;
							AnyBlockingDoor = true;
						}
						continue;
					}
					if(Dx != 0 && Dy != 0)
					{
						const int SideXStop = StopMask(x + Dx, y);
						const int SideYStop = StopMask(x, y + Dy);
						if((Dy > 0 && (SideXStop & CANTMOVE_DOWN)) || (Dy < 0 && (SideXStop & CANTMOVE_UP)) ||
							(Dx > 0 && (SideYStop & CANTMOVE_RIGHT)) || (Dx < 0 && (SideYStop & CANTMOVE_LEFT)))
							continue;
					}
					const int Next = Id(NextX, NextY);
					const bool NextNormalPass = Passable(NextX, NextY);
					const bool NextIsBridge = UseBridge && !NextNormalPass &&
						vIsBridgeFreeze[Next] != 0 && vFreezeReach[Next] != BRIDGE_NONE;
					if(!NextNormalPass && !NextIsBridge)
						continue;

					const uint8_t NextStreak = NextIsBridge ? (uint8_t)(CurStreak + 1) : 0;
					const uint8_t NextUpStreak = NextIsBridge ? (uint8_t)(Dy < 0 ? CurUpStreak + 1 : CurUpStreak) : 0;
					bool NarrowChimneyStep = false;
					if(NextIsBridge)
					{
						// Physics-grounded freeze thickness limits:
						// climbing UP through freeze allows up to 5 tiles when heading into TILE_UNFREEZE
						// (hook pull vy=-15 reaches ~7 tiles), or strictly 2 tiles for passive-thaw floors.
						const uint8_t UpLimit = (!vFreezeToUnf.empty() && vFreezeToUnf[Next] != 0) ? MAX_UP_FREEZE : MAX_UP_PASSIVE;
						if(NextUpStreak > UpLimit)
							continue;
						if(Dy == 0 && NextStreak > MAX_SIDE_FREEZE && CurUpStreak > 0)
							continue;
						const uint8_t MaxStreak = Dy > 0 ? MAX_DROP_FREEZE : (Dy < 0 ? UpLimit : MAX_SIDE_FREEZE);
						if(NextStreak > MaxStreak)
							continue;
						// Climbing UP through a 1-tile solid-walled freeze chimney (solid on both left and right):
						// - Allowed when a TILE_UNFREEZE exists anywhere 1..6 tiles straight up in the clear
						//   air column above the hole (straight-up hook wakes mid-air and steers onto ledge), OR
						// - For a 1-tile thick hole (NextUpStreak == 1) when an upper right-side solid landing
						//   ledge + hookable support exist above (exploiting DDNet's [462..465.99] -> 466
						//   rightward integer-quantization extra clearance step at vy=-15!).
						// Steep cost penalty (+55) ensures normal/wider routes always win when available.
						if(Dy < 0)
						{
							const bool LeftBlocked = !Inside(NextX - 1, NextY) || !BoxFits(NextX - 1, NextY);
							const bool RightBlocked = !Inside(NextX + 1, NextY) || !BoxFits(NextX + 1, NextY);
							if(LeftBlocked && RightBlocked)
							{
								bool UnfreezeColumnAbove = false;
								for(int Up = 1; Up <= 6; ++Up)
								{
									const int Uy = NextY - Up;
									if(!Inside(NextX, Uy) || !BoxFits(NextX, Uy))
										break;
									const int UCell = Id(NextX, Uy);
									if(IsUnfreezeTile(pCollision, UCell))
									{
										UnfreezeColumnAbove = true;
										break;
									}
									if(!Passable(NextX, Uy) && !vIsBridgeFreeze[UCell])
										break;
								}
								const bool RightLedgeClimb = NextUpStreak == 1 &&
									Inside(NextX, NextY - 1) && Passable(NextX, NextY - 1) &&
									Inside(NextX + 1, NextY - 1) && Passable(NextX + 1, NextY - 1) &&
									Grounded(NextX + 1, NextY - 1) && Supported(NextX, NextY - 1);
								if(!UnfreezeColumnAbove && !RightLedgeClimb)
									continue;
								NarrowChimneyStep = true;
							}
						}
					}
					// Exiting a freeze bridge into passable air is only allowed if that exit cell
					// is within MAX_AIR_RECOVERY (3 tiles) of a TILE_UNFREEZE or grounded floor,
					// OR dropping straight down (Dx==0, Dy>0) into an open air column above a safe floor.
					bool ExitInstantWake = false;
					if(CurIsBridge && NextNormalPass)
					{
						const bool DirectDrop = Dx == 0 && Dy > 0 && !vDropAir.empty() && vDropAir[Next] != 0;
						if(vAirDist[Next] > MAX_AIR_RECOVERY && !DirectDrop)
							continue;
						ExitInstantWake = (!vUnfreezeAir.empty() && vUnfreezeAir[Next] <= MAX_AIR_RECOVERY) ||
							(Dx == 0 && Dy > 0 && !vDropAir.empty() && vDropAir[Next] == 2);
						// Thick upward freeze climbs (> 2 tiles) MUST exit into TILE_UNFREEZE!
						if(CurUpStreak > MAX_UP_PASSIVE && !ExitInstantWake)
							continue;
					}

					if(Dx != 0 && Dy != 0)
					{
						const bool CornerA = Passable(x + Dx, y) || (UseBridge && vIsBridgeFreeze[Id(x + Dx, y)] != 0);
						const bool CornerB = Passable(x, y + Dy) || (UseBridge && vIsBridgeFreeze[Id(x, y + Dy)] != 0);
						if(!CornerA || !CornerB)
						{
							const bool DiagonalAllowed = (CurIsBridge || NextIsBridge) ?
								SegmentSafe(pCollision, Center(x, y), Center(NextX, NextY), false, true, EffectiveAvoidTele) :
								(PreferClearance && SegmentSafe(pCollision, Center(x, y), Center(NextX, NextY), AvoidFreeze, true, EffectiveAvoidTele));
							if(!DiagonalAllowed)
								continue;
						}
					}

					bool NextRecovery = true;
					uint8_t NextNoRecClimb = 0;
					uint8_t NextAirSpan = 0;
					int ClimbAfterStep = 0;
					if(TrackUnsupClimb)
					{
						int8_t &Recovery = m_vRecovery[Next];
						if(Recovery < 0)
							Recovery = CanRecover(pCollision, Center(NextX, NextY), HookReach * 0.87f) ? 1 : 0;
						NextRecovery = Recovery != 0;
						if(!NextIsBridge)
						{
							int CurClimb = (int)m_vNoRecClimb[Current.m_Index];
							const int CurAir = (int)m_vAirSpan[Current.m_Index];
							// Leaving a wall/ceiling hook in midair without ground under your feet means
							// no ground jump is available (only air-jump / fling, not a full 10-tile DJ).
							if(!NextRecovery && CurClimb == 0 && !Grounded(x, y))
								CurClimb = 5;
							ClimbAfterStep = Dy < 0 ? (CurClimb + 1) : CurClimb;
							const int AirAfterStep = Dy <= 0 ? (CurAir + 1) : CurAir;
							// Enforce the physical double-jump height ceiling & unsupported air-span cap
							// BEFORE resetting on landing, rejecting 11+ tile NOHOOK walls and 21+ tile sky glides.
							if(Dy < 0 && ClimbAfterStep > MAX_UNSUP_CLIMB)
								continue;
							if(!NextRecovery && Dy <= 0 && AirAfterStep > MAX_UNSUP_AIR_SPAN)
								continue;
							if(NextRecovery)
							{
								NextNoRecClimb = 0;
								NextAirSpan = 0;
							}
							else if(Dy > 0)
							{
								// Falling into unsupported air spends ground-jump eligibility (only 4-tile DJ left).
								NextNoRecClimb = (uint8_t)std::max(CurClimb, 6);
								NextAirSpan = (uint8_t)CurAir;
							}
							else
							{
								NextNoRecClimb = (uint8_t)std::min(255, ClimbAfterStep);
								NextAirSpan = (uint8_t)std::min(255, AirAfterStep);
							}
						}
					}

					float Step = (Dx != 0 && Dy != 0) ? 1.414f : 1.0f;
					if(Dy > 0)
					{
						Step *= COST_DOWN;
					}
					else if(Dy < 0)
					{
						const bool ClimbSupported = TrackUnsupClimb ? NextRecovery : Supported(NextX, NextY);
						Step *= ClimbSupported ? COST_UP : COST_UNSUPPORTED_UP;
					}
					else if(Grounded(NextX, NextY))
					{
						Step *= COST_RUN;
					}
					else
					{
						Step *= Supported(NextX, NextY) ? COST_SWING : COST_DRIFT;
					}

					if(NextIsBridge)
					{
						Step += 24.0f + (float)vFreezeReach[Next] * 1.5f + (float)NextStreak * (Dy > 0 ? 1.0f : 4.0f) +
							(NarrowChimneyStep ? 55.0f : 0.0f);
					}
					else if(CurIsBridge && NextNormalPass)
					{
						// Strongly prefer exiting directly onto TILE_UNFREEZE (vUnfreezeAir==0),
						// penalize air-gap distance from TILE_UNFREEZE so A* routes THROUGH unfreeze
						// instead of skirting beside it, and charge +54 for passive-thaw floor drops (~3s wait).
						if(ExitInstantWake)
						{
							const uint8_t UnfD = (!vUnfreezeAir.empty() && vUnfreezeAir[Next] <= MAX_AIR_RECOVERY) ? vUnfreezeAir[Next] : MAX_AIR_RECOVERY;
							Step += (UnfD == 0) ? -6.0f : (float)UnfD * 14.0f;
						}
						else
							Step += 54.0f;
					}
					else if(PreferClearance)
					{
						Step += ClearanceCost(NextX, NextY);
						if(TrackUnsupClimb)
						{
							if(!NextRecovery)
								// Keep normal single/double jumps (1..7 tiles) reasonably priced so A*
								// never detours into cramped caves under overhangs just to save 1 tile of jump.
								Step += Dy < 0 ? 1.0f : (NextAirSpan > 8 ? 3.5f : 1.1f);
							// Stepped penalty only near the double-jump limit (8..10 tiles) so nearby
							// raised platforms beat razor-edge vertical NOHOOK climbs.
							if(Dy < 0 && ClimbAfterStep >= 8)
								Step += (ClimbAfterStep >= 10) ? 80.0f : (ClimbAfterStep == 9 ? 32.0f : 14.0f);
						}
					}
					// Strictly positive edge weight guarantees m_vCost[parent] < m_vCost[child]
					// across every relaxation, making parent-pointer cycles mathematically impossible.
					Step = std::max(0.05f, Step);
					const float Total = Cost(Current.m_Index) + Step;
					if(Total >= Cost(Next))
						continue;

					m_vCost[Next] = Total;
					m_vFrom[Next] = Current.m_Index;
					m_vSeen[Next] = m_Generation;
					if(TrackUnsupClimb)
					{
						m_vNoRecClimb[Next] = NextNoRecClimb;
						m_vAirSpan[Next] = NextAirSpan;
					}
					if(UseBridge)
					{
						vFreezeStreak[Next] = NextStreak;
						vFreezeUpStreak[Next] = NextUpStreak;
					}
					Open.push({Next, Total + Heuristic(NextX, NextY)});
				}
			}
		}
		return false;
	};

	bool Found = RunAStar(false);
	bool UsedBridge = false;
	const auto TrySwitchDoorDetour = [&]() -> bool {
		if(!AnyBlockingDoor || pCollision->SwitchLayer() == nullptr || MaxNodes <= 2000)
			return false;
		const uint32_t SearchGen = m_Generation;
		int TriedDoors = 0;
		for(int DoorNum = 1; DoorNum < 256 && TriedDoors < 6; ++DoorNum)
		{
			if(!aBlockingDoors[DoorNum])
				continue;
			++TriedDoors;
			int BestSwitch = -1;
			float BestSwitchCost = std::numeric_limits<float>::max();
			const size_t Count = (size_t)m_Width * m_Height;
			for(size_t Idx = 0; Idx < Count; ++Idx)
			{
				if(m_vClosed[Idx] != SearchGen)
					continue;
				const int SwType = pCollision->GetSwitchType((int)Idx);
				if((SwType != TILE_SWITCHCLOSE && SwType != TILE_SWITCHTIMEDCLOSE) ||
					pCollision->GetSwitchNumber((int)Idx) != DoorNum)
					continue;
				if(m_vCost[Idx] < BestSwitchCost)
				{
					BestSwitchCost = m_vCost[Idx];
					BestSwitch = (int)Idx;
				}
			}
			if(BestSwitch < 0)
				continue;
			std::vector<int> vLeg1;
			for(int At = BestSwitch; At != -1; At = m_vFrom[At])
				vLeg1.push_back(At);
			std::reverse(vLeg1.begin(), vLeg1.end());
			if(vLeg1.empty())
				continue;

			CSwitchState Opened = m_SwitchState;
			if(!Opened.m_HasSwitchers)
			{
				Opened.m_HasSwitchers = true;
				for(uint8_t &V : Opened.m_aActive)
					V = 1;
			}
			Opened.m_aActive[DoorNum] = 0;
			CFlyPath Leg2;
			const vec2 SwitchPos = Center(BestSwitch % m_Width, BestSwitch / m_Width);
			if(!Leg2.Compute(pCollision, SwitchPos, Goal, std::max(4000, MaxNodes / 2), AvoidFreeze, PreferClearance, HookReach, AvoidTeleports, AllowUnfreezeJump, &Opened))
				continue;

			m_vPoints.reserve(vLeg1.size() + Leg2.m_vPoints.size());
			for(int At : vLeg1)
				m_vPoints.push_back(Center(At % m_Width, At / m_Width));
			const int Leg1Len = (int)m_vPoints.size();
			const size_t Leg2Start = (!Leg2.m_vPoints.empty() && distance(m_vPoints.back(), Leg2.m_vPoints.front()) < 4.0f) ? 1 : 0;
			const int Offset = Leg1Len - (int)Leg2Start;
			for(size_t k = Leg2Start; k < Leg2.m_vPoints.size(); ++k)
				m_vPoints.push_back(Leg2.m_vPoints[k]);
			for(CUnfreezeJump Jump : Leg2.m_vUnfreezeJumps)
			{
				Jump.m_EntryIndex = std::max(0, Jump.m_EntryIndex + Offset);
				Jump.m_ExitIndex = std::max(0, Jump.m_ExitIndex + Offset);
				Jump.m_LandIndex = std::max(0, Jump.m_LandIndex + Offset);
				m_vUnfreezeJumps.push_back(Jump);
			}
			m_Anchor = 0;
			m_vLengths.assign(m_vPoints.size(), 0.0f);
			for(size_t i = 1; i < m_vPoints.size(); ++i)
				m_vLengths[i] = m_vLengths[i - 1] + distance(m_vPoints[i - 1], m_vPoints[i]);
			if(PreferClearance && m_vPoints.size() > 2)
				BuildDisplayPath(pCollision, AvoidFreeze);
			BuildDisplayChunks();
			return true;
		}
		return false;
	};
	if(!Found && TrySwitchDoorDetour())
		return true;
	if(!Found && AvoidFreeze && AllowUnfreezeJump)
	{
		// Normal freeze-free path failed: build bounded air-recovery fields across ALL safe
		// passable regions. Try a fast ±64-tile window around Start..Goal first (~40x faster
		// on large maps); if a winding map (like CHILL) routes through a freeze bridge outside
		// that window, fall back automatically to the full map so valid routes are never missed.
		const size_t Count = (size_t)m_Width * m_Height;
		const auto RunBridgeBox = [&](int MinX, int MaxX, int MinY, int MaxY) -> bool {
			vAirDist.assign(Count, BRIDGE_NONE);
			vUnfreezeAir.assign(Count, BRIDGE_NONE);
			vDropAir.assign(Count, 0);
			vFreezeReach.assign(Count, BRIDGE_NONE);
			vFreezeToUnf.assign(Count, 0);
			vIsBridgeFreeze.assign(Count, 0);
			std::vector<std::vector<int>> vAirBuckets(MAX_AIR_RECOVERY + 1);
			std::vector<std::vector<int>> vUnfreezeBuckets(MAX_AIR_RECOVERY + 1);
			for(int y = MinY; y <= MaxY; ++y)
			{
				for(int x = MinX; x <= MaxX; ++x)
				{
					const int Index = Id(x, y);
					if(Passable(x, y))
					{
						if(IsUnfreezeTile(pCollision, Index))
						{
							vAirDist[Index] = 0;
							vAirBuckets[0].push_back(Index);
							vUnfreezeAir[Index] = 0;
							vUnfreezeBuckets[0].push_back(Index);
						}
						else if(Grounded(x, y))
						{
							vAirDist[Index] = 1;
							vAirBuckets[1].push_back(Index);
						}
					}
					else if(BoxFits(x, y) && !(EffectiveAvoidTele && IsTeleportIn(pCollision, Index)))
					{
						const int Tile = pCollision->GetTileIndex(Index);
						const int Front = pCollision->GetFrontTileIndex(Index);
						if(Tile != TILE_DEATH && Front != TILE_DEATH &&
							!IsDeepOrLiveFreezeTile(pCollision, Index) &&
							IsNormalFreezeTile(pCollision, Index))
						{
							vIsBridgeFreeze[Index] = 1;
						}
					}
				}
			}
			// Mark passable air columns directly above a TILE_UNFREEZE (2) or Grounded floor (1)
			// (up to 14 tiles) so dropping STRAIGHT DOWN out of a freeze ceiling hole into a tall
			// room works without leaking sideways out of vertical freeze walls.
			for(int x = MinX; x <= MaxX; ++x)
			{
				int DropHeight = -1;
				uint8_t DropKind = 0;
				for(int y = MaxY; y >= MinY; --y)
				{
					const int Index = Id(x, y);
					if(!Passable(x, y))
					{
						DropHeight = -1;
						DropKind = 0;
						continue;
					}
					if(vUnfreezeAir[Index] == 0)
					{
						DropHeight = 0;
						DropKind = 2;
						vDropAir[Index] = 2;
					}
					else if(vAirDist[Index] == 1)
					{
						DropHeight = 0;
						DropKind = 1;
						vDropAir[Index] = 1;
					}
					else if(DropHeight >= 0 && DropHeight < 28)
					{
						++DropHeight;
						vDropAir[Index] = DropKind;
					}
					else
					{
						DropHeight = -1;
						DropKind = 0;
					}
				}
			}
			const auto PropagateAir = [&](std::vector<uint8_t> &vDist, std::vector<std::vector<int>> &vBuckets) {
				for(int d = 0; d < MAX_AIR_RECOVERY; ++d)
				{
					for(int Cur : vBuckets[d])
					{
						if(vDist[Cur] < d)
							continue;
						const int cx = Cur % m_Width;
						const int cy = Cur / m_Width;
						for(int Dy = -1; Dy <= 1; ++Dy)
						{
							for(int Dx = -1; Dx <= 1; ++Dx)
							{
								if(Dx == 0 && Dy == 0)
									continue;
								const int nx = cx + Dx;
								const int ny = cy + Dy;
								if(nx < MinX || nx > MaxX || ny < MinY || ny > MaxY || !Passable(nx, ny))
									continue;
								const int Next = Id(nx, ny);
								if(Dx != 0 && Dy != 0 && (!Passable(cx + Dx, cy) || !Passable(cx, cy + Dy)))
									continue;
								const uint8_t StepCost = (Dy > 0) ? 2 : 1;
								const uint8_t NextDist = (uint8_t)std::min<int>(MAX_AIR_RECOVERY + 1, d + StepCost);
								if(NextDist <= MAX_AIR_RECOVERY && NextDist < vDist[Next])
								{
									vDist[Next] = NextDist;
									vBuckets[NextDist].push_back(Next);
								}
							}
						}
					}
				}
			};
			PropagateAir(vAirDist, vAirBuckets);
			PropagateAir(vUnfreezeAir, vUnfreezeBuckets);

			// Phase B: Directional reverse-BFS inside normal/timed freeze tiles seeded from
			// freeze tiles adjacent to valid air-recovery cells.
			// Instant-wake TILE_UNFREEZE exits seed at lowest cost; passive-thaw floor exits
			// carry higher seed cost so TILE_UNFREEZE routes win decisively.
			constexpr int MAX_FREEZE_WAVE = MAX_DROP_FREEZE + 6;
			std::vector<std::vector<int>> vFreezeBuckets(MAX_FREEZE_WAVE + 1);
			bool AnySeed = false;
			for(int y = MinY; y <= MaxY; ++y)
			{
				for(int x = MinX; x <= MaxX; ++x)
				{
					const int Index = Id(x, y);
					if(!vIsBridgeFreeze[Index])
						continue;
					uint8_t BestCost = BRIDGE_NONE;
					bool SeedFromUnf = false;
					for(int Dy = -1; Dy <= 1; ++Dy)
					{
						for(int Dx = -1; Dx <= 1; ++Dx)
						{
							if(Dx == 0 && Dy == 0)
								continue;
							const int nx = x + Dx;
							const int ny = y + Dy;
							if(!Inside(nx, ny))
								continue;
							const int AdjIdx = Id(nx, ny);
							uint8_t CandCost = BRIDGE_NONE;
							bool CandUnf = false;
							if(vUnfreezeAir[AdjIdx] <= MAX_AIR_RECOVERY)
							{
								CandCost = (uint8_t)(vUnfreezeAir[AdjIdx] + 1);
								CandUnf = true;
							}
							else if(Dx == 0 && Dy == 1 && vDropAir[AdjIdx] == 2)
							{
								CandCost = (uint8_t)(MAX_AIR_RECOVERY + 1);
								CandUnf = true;
							}
							else if(vAirDist[AdjIdx] <= MAX_AIR_RECOVERY)
								CandCost = (uint8_t)(vAirDist[AdjIdx] + 5);
							else if(Dx == 0 && Dy == 1 && vDropAir[AdjIdx] == 1)
								CandCost = (uint8_t)(MAX_AIR_RECOVERY + 5);
							if(CandCost > MAX_FREEZE_WAVE)
								continue;
							if(Dx != 0 && Dy != 0 &&
								!SegmentSafe(pCollision, Center(x, y), Center(nx, ny), false, true, EffectiveAvoidTele))
								continue;
							if(CandCost < BestCost)
							{
								BestCost = CandCost;
								SeedFromUnf = CandUnf;
							}
						}
					}
					if(BestCost <= MAX_FREEZE_WAVE)
					{
						vFreezeReach[Index] = BestCost;
						vFreezeToUnf[Index] = SeedFromUnf ? 1 : 0;
						vFreezeBuckets[BestCost].push_back(Index);
						AnySeed = true;
					}
				}
			}
			if(!AnySeed)
				return false;
			for(int d = 0; d < MAX_FREEZE_WAVE; ++d)
			{
				for(int Cur : vFreezeBuckets[d])
				{
					if(vFreezeReach[Cur] < d)
						continue;
					const int cx = Cur % m_Width;
					const int cy = Cur / m_Width;
					const bool CurToUnf = vFreezeToUnf[Cur] != 0;
					for(int Dy = -1; Dy <= 1; ++Dy)
					{
						for(int Dx = -1; Dx <= 1; ++Dx)
						{
							if(Dx == 0 && Dy == 0)
								continue;
							const int nx = cx + Dx;
							const int ny = cy + Dy;
							if(!Inside(nx, ny))
								continue;
							const int Next = Id(nx, ny);
							if(!vIsBridgeFreeze[Next])
								continue;
							// Dy < 0 backward == tee falling DOWN forward (gravity-assisted, cheap: +1, up to 18 tiles).
							// Dy == 0 backward == horizontal crossing (+3, up to ~5 tiles).
							// Dy > 0 backward == tee climbing UP forward (+3 when headed to TILE_UNFREEZE up to 5 tiles,
							//                    +8 for passive-thaw floors strictly capped at 2 tiles).
							const int EdgeW = Dy < 0 ? 1 : (Dy == 0 ? 3 : (CurToUnf ? 3 : 8));
							const int NextD = d + EdgeW;
							if(NextD > MAX_FREEZE_WAVE)
								continue;
							if(Dx != 0 && Dy != 0 &&
								!SegmentSafe(pCollision, Center(cx, cy), Center(nx, ny), false, true, EffectiveAvoidTele))
								continue;
							if(NextD < vFreezeReach[Next])
							{
								vFreezeReach[Next] = (uint8_t)NextD;
								vFreezeToUnf[Next] = CurToUnf ? 1 : 0;
								vFreezeBuckets[NextD].push_back(Next);
							}
							else if(CurToUnf && !vFreezeToUnf[Next] && NextD <= MAX_FREEZE_WAVE)
							{
								vFreezeToUnf[Next] = 1;
							}
						}
					}
				}
			}
			return RunAStar(true);
		};
		const int Pad = 64;
		const int MinX = std::max(0, std::min(StartX, GoalX) - Pad);
		const int MaxX = std::min(m_Width - 1, std::max(StartX, GoalX) + Pad);
		const int MinY = std::max(0, std::min(StartY, GoalY) - Pad);
		const int MaxY = std::min(m_Height - 1, std::max(StartY, GoalY) + Pad);
		Found = RunBridgeBox(MinX, MaxX, MinY, MaxY);
		if(!Found && (MinX > 0 || MaxX < m_Width - 1 || MinY > 0 || MaxY < m_Height - 1))
			Found = RunBridgeBox(0, m_Width - 1, 0, m_Height - 1);
		UsedBridge = Found;
	}

	if(!Found && TrySwitchDoorDetour())
		return true;

	if(!Found)
		return false;

	std::vector<int> vIndices;
	for(int At = Id(GoalX, GoalY); At != -1; At = m_vFrom[At])
	{
		if(vIndices.size() >= m_vCost.size())
			return false;
		vIndices.push_back(At);
	}
	std::reverse(vIndices.begin(), vIndices.end());
	m_vPoints.reserve(vIndices.size());
	for(int At : vIndices)
		m_vPoints.push_back(Center(At % m_Width, At / m_Width));

	if(UsedBridge && !vIsBridgeFreeze.empty())
	{
		int i = 0;
		while(i < (int)vIndices.size())
		{
			if(!vIsBridgeFreeze[vIndices[i]])
			{
				++i;
				continue;
			}
			const int FirstBridge = i;
			while(i < (int)vIndices.size() && vIsBridgeFreeze[vIndices[i]])
				++i;
			const int ExitIdx = std::min((int)vIndices.size() - 1, i);
			const int EntryIdx = std::max(0, FirstBridge - 1);
			// Find the real landing/wake target past the freeze barrier:
			// 1) Check route cells [ExitIdx..ExitIdx+10] for TILE_UNFREEZE.
			// 2) Because A* prefers airborne COST_SWING (0.7) over floor COST_RUN (1.0),
			//    the route often flies 1-2 tiles ABOVE a TILE_UNFREEZE ledge (e.g. ceiling jump
			//    onto an upper platform when the clicked goal is in mid-air above it).
			//    Scan a 5-tile neighborhood in vGoalSide around ExitPos for the nearest TILE_UNFREEZE!
			// 3) Otherwise fall back to the first safe grounded cell past the barrier.
			int LandIdx = std::min((int)vIndices.size() - 1, ExitIdx + 2);
			vec2 LandPos = m_vPoints[LandIdx];
			bool HasUnfreeze = false;
			int GroundedLand = -1;
			const int ScanEnd = std::min((int)vIndices.size() - 1, ExitIdx + 10);
			for(int k = ExitIdx; k <= ScanEnd; ++k)
			{
				const int Cell = vIndices[k];
				if(IsUnfreezeTile(pCollision, Cell))
				{
					LandIdx = k;
					LandPos = m_vPoints[k];
					HasUnfreeze = true;
					break;
				}
				if(GroundedLand < 0 && Grounded(Cell % m_Width, Cell / m_Width))
					GroundedLand = k;
			}
			if(!HasUnfreeze)
			{
				const int Ex = vIndices[ExitIdx] % m_Width;
				const int Ey = vIndices[ExitIdx] / m_Width;
				float BestDist = std::numeric_limits<float>::max();
				for(int Dy = -3; Dy <= 5; ++Dy)
				{
					for(int Dx = -5; Dx <= 5; ++Dx)
					{
						const int Ux = Ex + Dx;
						const int Uy = Ey + Dy;
						if(!Inside(Ux, Uy) || !Passable(Ux, Uy))
							continue;
						const int UIdx = Id(Ux, Uy);
						if(!IsUnfreezeTile(pCollision, UIdx))
							continue;
						const vec2 Cand = Center(Ux, Uy);
						if(pCollision->IntersectLine(m_vPoints[ExitIdx], Cand, nullptr, nullptr) != 0)
							continue;
						const float Dist = distance(m_vPoints[ExitIdx], Cand) + distance(m_vPoints[LandIdx], Cand) * 0.25f;
						if(Dist < BestDist)
						{
							BestDist = Dist;
							LandPos = Cand;
							HasUnfreeze = true;
						}
					}
				}
			}
			if(!HasUnfreeze && GroundedLand >= 0)
			{
				LandIdx = GroundedLand;
				LandPos = m_vPoints[GroundedLand];
			}
			else if(!HasUnfreeze)
			{
				const int Ex = vIndices[ExitIdx] % m_Width;
				const int Ey = vIndices[ExitIdx] / m_Width;
				float BestDist = std::numeric_limits<float>::max();
				for(int Dy = -1; Dy <= 3; ++Dy)
				{
					for(int Dx = -3; Dx <= 3; ++Dx)
					{
						const int Gx = Ex + Dx;
						const int Gy = Ey + Dy;
						if(!Inside(Gx, Gy) || !Passable(Gx, Gy) || !Grounded(Gx, Gy))
							continue;
						const vec2 Cand = Center(Gx, Gy);
						if(pCollision->IntersectLine(m_vPoints[ExitIdx], Cand, nullptr, nullptr) != 0)
							continue;
						const float Dist = distance(m_vPoints[ExitIdx], Cand);
						if(Dist < BestDist)
						{
							BestDist = Dist;
							LandPos = Cand;
						}
					}
				}
			}
			const int SafeAfterIdx = std::min((int)vIndices.size() - 1, LandIdx + 2);
			CUnfreezeJump Jump;
			Jump.m_EntryIndex = EntryIdx;
			Jump.m_ExitIndex = ExitIdx;
			Jump.m_LandIndex = LandIdx;
			Jump.m_HasUnfreeze = HasUnfreeze;
			Jump.m_EntryPos = m_vPoints[EntryIdx];
			Jump.m_FreezePos = m_vPoints[FirstBridge];
			Jump.m_ExitPos = m_vPoints[ExitIdx];
			Jump.m_UnfreezePos = LandPos;
			Jump.m_SafeAfter = m_vPoints[SafeAfterIdx];
			m_vUnfreezeJumps.push_back(Jump);
		}
	}

	// Anchor availability is already part of the edge cost. Do not discard an
	// entire connected route afterwards: jumps and existing momentum can cross
	// spans without a nearby anchor. The controller verifies the actual inputs.

	m_Anchor = 0;
	m_vLengths.assign(m_vPoints.size(), 0.0f);
	for(size_t i = 1; i < m_vPoints.size(); i++)
		m_vLengths[i] = m_vLengths[i - 1] + distance(m_vPoints[i - 1], m_vPoints[i]);
	if(PreferClearance && m_vPoints.size() > 2)
		BuildDisplayPath(pCollision, AvoidFreeze);
	BuildDisplayChunks();
	return true;
}

void CFlyPath::BuildDisplayChunks()
{
	m_vDisplayChunks.clear();
	const auto &Points = DisplayPoints();
	for(size_t First = 1; First < Points.size(); First += 32)
	{
		CDisplayChunk Chunk{First, std::min(Points.size(), First + 32), Points[First - 1], Points[First - 1]};
		for(size_t I = First; I < Chunk.m_End; ++I)
		{
			Chunk.m_Min.x = std::min(Chunk.m_Min.x, Points[I].x);
			Chunk.m_Min.y = std::min(Chunk.m_Min.y, Points[I].y);
			Chunk.m_Max.x = std::max(Chunk.m_Max.x, Points[I].x);
			Chunk.m_Max.y = std::max(Chunk.m_Max.y, Points[I].y);
		}
		m_vDisplayChunks.push_back(Chunk);
	}
}

void CFlyPath::BuildDisplayPath(const CCollision *pCollision, bool AvoidFreeze)
{
	m_vDisplayPoints.push_back(m_vPoints.front());
	for(size_t i = 1; i + 1 < m_vPoints.size(); ++i)
	{
		const vec2 Corner = m_vPoints[i];
		const vec2 In = Corner - m_vPoints[i - 1];
		const vec2 Out = m_vPoints[i + 1] - Corner;
		const float InLength = length(In);
		const float OutLength = length(Out);
		if(InLength < 1.0f || OutLength < 1.0f)
		{
			m_vDisplayPoints.push_back(Corner);
			continue;
		}
		const vec2 InDirection = In / InLength;
		const vec2 OutDirection = Out / OutLength;
		if(dot(InDirection, OutDirection) > 0.999f)
			continue;

		const float Radius = std::min(22.0f, 0.47f * std::min(InLength, OutLength));
		constexpr int CURVE_STEPS = 8;
		vec2 aCurve[CURVE_STEPS + 1];
		bool Clear = false;
		for(float Scale : {1.0f, 0.6f})
		{
			const vec2 Start = Corner - InDirection * (Radius * Scale);
			const vec2 End = Corner + OutDirection * (Radius * Scale);
			const vec2 ControlIn = mix(Start, Corner, 0.6f);
			const vec2 ControlOut = mix(End, Corner, 0.6f);
			aCurve[0] = Start;
			Clear = true;
			for(int Step = 1; Step <= CURVE_STEPS; ++Step)
			{
				aCurve[Step] = bezier(Start, ControlIn, ControlOut, End, (float)Step / CURVE_STEPS);
				if(!SegmentSafe(pCollision, aCurve[Step - 1], aCurve[Step], AvoidFreeze, true, m_AvoidTeleports))
				{
					Clear = false;
					break;
				}
			}
			if(Clear)
				break;
		}
		if(Clear)
			m_vDisplayPoints.insert(m_vDisplayPoints.end(), aCurve, aCurve + CURVE_STEPS + 1);
		else
			m_vDisplayPoints.push_back(Corner);
	}
	m_vDisplayPoints.push_back(m_vPoints.back());
}

bool CFlyPath::SegmentSafe(const CCollision *pCollision, vec2 From, vec2 To, bool AvoidFreeze, bool CheckBody, bool AvoidTeleports, const CSwitchState *pSwitchState)
{
	if(pCollision == nullptr)
		return false;

	if(CheckBody)
	{
		const float Width = pCollision->GetWidth() * (float)TILE;
		const float Height = pCollision->GetHeight() * (float)TILE;
		if(From.x < 0 || From.y < 0 || To.x < 0 || To.y < 0 || From.x >= Width || To.x >= Width || From.y >= Height || To.y >= Height)
			return false;
		// A resting tee can be exactly on the floor boundary.
		constexpr float Interior = TEE_HALF_SIZE;
		for(const vec2 Offset : {vec2(-Interior, -Interior), vec2(Interior, -Interior),
				vec2(-Interior, Interior), vec2(Interior, Interior)})
		{
			if(pCollision->IntersectLine(From + Offset, To + Offset, nullptr, nullptr))
				return false;
		}
	}

	vec2 Hit;
	if(pCollision->IntersectLine(From, To, &Hit, nullptr) != 0)
		return false;

	// IntersectLine only knows about solid tiles. A line that clears every wall
	// can still run straight through freeze or through a kill tile, and taking
	// that as a shortcut is how a route that carefully avoided both ends up
	// flying the tee into them anyway.
	const float Length = distance(From, To);
	const int Steps = std::max(1, (int)std::ceil(Length / (CheckBody ? 1.0f : TILE / 2.0f)));
	int PrevTx = round_to_int(From.x) / TILE;
	int PrevTy = round_to_int(From.y) / TILE;
	for(int i = 0; i <= Steps; i++)
	{
		const vec2 Pos = mix(From, To, (float)i / (float)Steps);
		const int CurTx = round_to_int(Pos.x) / TILE;
		const int CurTy = round_to_int(Pos.y) / TILE;
		if(i > 0 && (CurTx != PrevTx || CurTy != PrevTy))
		{
			if(StopperBlocked(pCollision, PrevTx, PrevTy, CurTx, CurTy, pSwitchState))
				return false;
			PrevTx = CurTx;
			PrevTy = CurTy;
		}
		const int Index = pCollision->GetPureMapIndex(Pos);
		const int Tile = pCollision->GetTileIndex(Index);
		const int Front = pCollision->GetFrontTileIndex(Index);
		const bool Deadly = Tile == TILE_DEATH || Front == TILE_DEATH;
		const bool Frozen = AvoidFreeze && (IsNormalFreezeTile(pCollision, Index) ||
			Tile == TILE_DFREEZE || Front == TILE_DFREEZE ||
			(pCollision->SwitchLayer() != nullptr && pCollision->GetSwitchType(Index) == TILE_DFREEZE && pCollision->GetSwitchNumber(Index) == 0) ||
			(CheckBody && (Tile == TILE_LFREEZE || Front == TILE_LFREEZE)));
		if(Deadly || Frozen)
			return false;
		if(AvoidTeleports && IsTeleportIn(pCollision, Index))
			return false;
		if(CheckBody)
		{
			constexpr float DeathReach = TEE_HALF_SIZE * 2.0f / 3.0f;
			for(const vec2 Offset : {vec2(-DeathReach, -DeathReach), vec2(DeathReach, -DeathReach),
					vec2(-DeathReach, DeathReach), vec2(DeathReach, DeathReach)})
			{
				const int Corner = pCollision->GetPureMapIndex(Pos + Offset);
				if(pCollision->GetTileIndex(Corner) == TILE_DEATH || pCollision->GetFrontTileIndex(Corner) == TILE_DEATH)
					return false;
			}
		}
	}
	return true;
}

bool CFlyPath::SupportedSpan(const CCollision *pCollision, vec2 From, vec2 To, float HookReach)
{
	const float Length = distance(From, To);
	// A short hop can coast across an opening. Longer cuts need recovery points,
	// EXCEPT when jumping horizontally/downward off a supported ledge/wall onto a
	// landing across a normal jump+air-jump gap (~6 tiles / 192px).
	const float Reach = std::min(HookReach * 0.87f, 384.0f);
	const bool Climbing = To.y < From.y - 48.0f;
	const bool AnchoredJump = !Climbing && HookReach > 0.0f &&
		(CanRecover(pCollision, From, Reach) || CanRecover(pCollision, To, Reach));
	const float FreeGlide = AnchoredJump ? 192.0f : 80.0f;
	if(Length <= FreeGlide || HookReach <= 0.0f)
		return true;
	const int Samples = (int)std::ceil(Length / 48.0f);
	const float Step = Length / Samples;
	float Unsupported = 0.0f;
	for(int i = 1; i <= Samples; ++i)
	{
		const vec2 At = mix(From, To, (float)i / Samples);
		if(CanRecover(pCollision, At, Reach))
			Unsupported = 0.0f;
		else if((Unsupported += Step) > FreeGlide)
			return false;
	}
	return true;
}

vec2 CFlyPath::FurthestVisible(const CCollision *pCollision, vec2 From, vec2 Fallback, float MaxDistance, bool AvoidFreeze, bool CheckBody, float HookReach) const
{
	if(m_vPoints.empty() || pCollision == nullptr)
		return Fallback;

	// Walk backwards so the first hit is the furthest one reachable in a
	// straight line. The tee then flies the direct line and only follows the
	// grid where the geometry actually forces it to.
	//
	// Capped, because being able to see a point is not the same as being able to
	// get to it. On a staircase a spot high above is in plain sight and utterly
	// unreachable in a straight line, and aiming at it means throwing the hook
	// straight up over and over while the route it should have followed runs off
	// sideways.
	const size_t First = CheckBody ? (size_t)m_Anchor : 0;
	size_t End = CheckBody ? std::min(m_vPoints.size(), (size_t)m_Anchor + 9) : m_vPoints.size();
	if(CheckBody)
	{
		// A visible point beyond a drop can turn the whole approach into a
		// sideways shortcut. Keep the first lower point in view until we enter.
		for(size_t i = (size_t)m_Anchor; i + 2 < End && i <= (size_t)m_Anchor + 2; ++i)
		{
			const vec2 Entry = m_vPoints[i];
			const vec2 Exit = m_vPoints[i + 1];
			const vec2 Drop = normalize(Exit - Entry);
			const vec2 Next = normalize(m_vPoints[i + 2] - Exit);
			if(Drop.y < 0.65f || Next.y >= 0.65f || From.y > Entry.y + 8.0f ||
				distance(From, Entry) > 96.0f || !SegmentSafe(pCollision, From, Exit, AvoidFreeze, true, m_AvoidTeleports, &m_SwitchState))
				continue;
			End = i + 2;
			break;
		}
	}
	for(size_t i = End; i-- > First;)
	{
		const float Distance = distance(From, m_vPoints[i]);
		if(Distance > MaxDistance)
			continue;
		if(SegmentSafe(pCollision, From, m_vPoints[i], AvoidFreeze, CheckBody, m_AvoidTeleports, &m_SwitchState) &&
			SupportedSpan(pCollision, From, m_vPoints[i], HookReach))
			return m_vPoints[i];
	}
	if(CheckBody)
	{
		// A seam may only be visible from its grid-aligned entry. When the tee
		// is already there, give the physics planner the exit as its objective;
		// the planner still has to find a freeze-free input sequence from the
		// actual position and velocity.
		const int Entry = std::clamp(m_Anchor, 0, (int)m_vPoints.size() - 1);
		if(Entry + 1 < (int)m_vPoints.size() && distance(From, m_vPoints[Entry]) < 12.0f)
		{
			const vec2 Exit = m_vPoints[Entry + 1];
			const vec2 Delta = Exit - m_vPoints[Entry];
			if(std::abs(Delta.x) == TILE && std::abs(Delta.y) == TILE &&
				SegmentSafe(pCollision, m_vPoints[Entry], Exit, AvoidFreeze, true, m_AvoidTeleports, &m_SwitchState))
				return Exit;
		}
		// A close visible entry is still useful when a farther one is hidden.
		// A Hold-at-self fallback here used to strand the tee short of the gate.
		if(distance(From, m_vPoints[Entry]) > 1.0f &&
			SegmentSafe(pCollision, From, m_vPoints[Entry], AvoidFreeze, true, m_AvoidTeleports, &m_SwitchState))
			return m_vPoints[Entry];
		// Clear the corner on one axis before asking for the next diagonal.
		// Returning an obstructed next point here made the tee push into the wall.
		for(const vec2 Approach : {vec2(m_vPoints[Entry].x, From.y), vec2(From.x, m_vPoints[Entry].y)})
		{
			if(distance(From, Approach) > 1.0f &&
				SegmentSafe(pCollision, From, Approach, AvoidFreeze, true, m_AvoidTeleports, &m_SwitchState) &&
				SegmentSafe(pCollision, Approach, m_vPoints[Entry], AvoidFreeze, true, m_AvoidTeleports, &m_SwitchState))
				return Approach;
		}
		return Fallback;
	}
	return m_vPoints.front();
}

namespace {

// How far either side of the anchor progress is measured. Wide enough to cover
// anything reachable within a lookahead, narrow enough that a corridor folded
// back alongside this one is out of reach.
constexpr int ANCHOR_WINDOW = 48;

} // namespace

void CFlyPath::Anchor(vec2 Pos, const CCollision *pCollision)
{
	if(m_vPoints.empty())
		return;

	// Full scan only when there is nothing to go on; afterwards the anchor moves
	// with the tee.
	const int First = !m_AnchorKnown ? 0 : std::max(0, m_Anchor - ANCHOR_WINDOW);
	const int Last = !m_AnchorKnown ? (int)m_vPoints.size() - 1 : std::min((int)m_vPoints.size() - 1, m_Anchor + ANCHOR_WINDOW);

	float BestDistance = std::numeric_limits<float>::max();
	for(int i = First; i <= Last; i++)
	{
		const float Distance = distance(Pos, m_vPoints[i]);
		if(Distance >= BestDistance)
			continue;
		if(pCollision && pCollision->IntersectLine(Pos, m_vPoints[i], nullptr, nullptr))
			continue;
		BestDistance = Distance;
		m_Anchor = i;
	}
	if(BestDistance < std::numeric_limits<float>::max()) m_AnchorKnown = true;
}

vec2 CFlyPath::StageTarget(const CCollision *pCollision, vec2 Pos, int *pStage) const
{
	if(m_vPoints.empty())
		return Pos;
	*pStage = std::clamp(*pStage, 0, (int)m_vPoints.size() - 1);
	while(*pStage + 1 < (int)m_vPoints.size())
	{
		const int Stage = *pStage;
		const vec2 Gate = m_vPoints[Stage], Next = m_vPoints[Stage + 1];
		if(distance(Gate, Next) < 0.01f)
		{
			++*pStage;
			continue;
		}
		const vec2 Incoming = Stage ? normalize(Gate - m_vPoints[Stage - 1]) : normalize(Next - Gate);
		const vec2 Across(-Incoming.y, Incoming.x);
		const vec2 Delta = Pos - Gate;
		const bool Crossed = dot(Delta, Incoming) >= -2.0f && std::abs(dot(Delta, Across)) <= 8.0f;
		const bool Straight = Stage > 0 && dot(Incoming, normalize(Next - Gate)) > 0.97f && distance(Pos, Next) <= 176;
		const vec2 Outgoing = normalize(Next - Gate);
		const bool Exited = dot(Delta, Outgoing) >= 0 && std::abs(dot(Delta, vec2(-Outgoing.y, Outgoing.x))) <= 8;
		const vec2 Exit = Gate + normalize(Next - Gate) * std::min(32.0f, distance(Gate, Next));
		const bool DiagonalStep = std::abs(Next.x - Gate.x) > 16.0f && std::abs(Next.y - Gate.y) > 16.0f;
		bool DiagonalFreezeSeam = false;
		if(DiagonalStep)
		{
			const vec2 SideX(Next.x, Gate.y);
			const vec2 SideY(Gate.x, Next.y);
			if(!pCollision->CheckPoint(SideX) && !pCollision->CheckPoint(SideY))
			{
				const int Ix = pCollision->GetPureMapIndex(SideX);
				const int Iy = pCollision->GetPureMapIndex(SideY);
				DiagonalFreezeSeam = (IsNormalFreezeTile(pCollision, Ix) || IsDeepOrLiveFreezeTile(pCollision, Ix)) &&
					(IsNormalFreezeTile(pCollision, Iy) || IsDeepOrLiveFreezeTile(pCollision, Iy));
			}
		}
		const bool CanEnterDiagonal = DiagonalFreezeSeam && (Crossed || Exited || distance(Pos, Gate) <= 22.0f) &&
			!pCollision->IntersectLine(Pos, Next, nullptr, nullptr) &&
			SegmentSafe(pCollision, Gate, Next, true, true, m_AvoidTeleports, &m_SwitchState);
		const bool CanAdvance = CanEnterDiagonal ||
			((Crossed || Straight || Exited || distance(Pos, Gate) <= 32) &&
			 SegmentSafe(pCollision, Pos, Exit, true, true, m_AvoidTeleports, &m_SwitchState));
		if(!CanAdvance)
		{
			const float Ahead = dot(Gate - Pos, Incoming);
			const float Side = dot(Delta, Across);
			if(Incoming.y > 0.9f && Ahead > 4 && Ahead < 96 && std::abs(Side) > 0.5f && std::abs(Side) < 28 &&
				!SegmentSafe(pCollision, Pos, Gate, true, true, m_AvoidTeleports, &m_SwitchState))
			{
				// A body still over the lip must first clear it horizontally.
				// Alignment used to be considered only AFTER passing this gate.
				const vec2 Aligned = Pos - Across * Side;
				if(SegmentSafe(pCollision, Pos, Aligned, true, true, m_AvoidTeleports, &m_SwitchState) && SegmentSafe(pCollision, Aligned, Gate, true, true, m_AvoidTeleports, &m_SwitchState))
					return Aligned;
			}
			const float Along = dot(Delta, Outgoing);
			const vec2 Alignment = Gate + Outgoing * std::clamp(Along, 0.0f, distance(Gate, Next));
			// Enter the next corridor at the current longitudinal position. Going
			// back to the corner's exact center is unnecessary when only height
			// or lateral alignment remains to be corrected.
			if(Along > 0 && distance(Pos, Alignment) <= 128 && SegmentSafe(pCollision, Pos, Alignment, true, true, m_AvoidTeleports, &m_SwitchState))
				return Alignment;
			break;
		}
		++*pStage;
	}
	return m_vPoints[*pStage];
}

bool CFlyPath::PrecisionTravel(const CCollision *pCollision, vec2 Pos, vec2 Velocity, bool Previous, int *pStage) const
{
	if(!pCollision || m_vPoints.empty())
		return false;
	// Open-space shortcuts may already have passed several route vertices.
	// Preserve ordered stages while inside a passage, resync only in open travel.
	if(!Previous)
		*pStage = std::max(*pStage, m_Anchor);
	const bool FastParkour = g_Config.m_NullHandsOffFastParkour != 0;
	const int First = std::clamp(*pStage, 0, (int)m_vPoints.size() - 1);
	float Remaining = std::clamp(128.0f + length(Velocity) * 10.0f, 128.0f, 320.0f) + (Previous ? 64.0f : 0.0f);
	const float Clearance = (Previous ? 64.0f : 48.0f) + TEE_HALF_SIZE;
	// Position-invariant total corridor width threshold for FastParkour:
	// 1-tile (32px) and 2-tile (64px) passages enter PrecisionTravel regardless of
	// which row the route center sits on, while 3-tile-high corridors (96px) stay
	// in fast open-space flow instead of slowing down as if narrow.
	const float MaxNarrowWidth = Previous ? 88.0f : 76.0f;
	const auto Guide = Steering(pCollision, Pos, m_vPoints.back());
	// A lip can constrain only one side of a turn. The two-sided corridor
	// test alone would miss descending below it before moving sideways.
	if((Guide.m_Turn || Guide.m_Rejoin) && Guide.m_HasGate && distance(Pos, Guide.m_Gate) <= Remaining)
		return true;
	vec2 From = Pos;
	for(int i = First; i < (int)m_vPoints.size() && Remaining > 0; ++i)
	{
		const vec2 Delta = m_vPoints[i] - From;
		const float Span = length(Delta);
		if(Span < 0.01f)
			continue;
		const vec2 Axis = Delta / Span;
		const vec2 Across(-Axis.y, Axis.x);
		const float Reach = std::min(Span, Remaining);
		const int Samples = std::max(1, (int)std::ceil(Reach / 24.0f));
		for(int Sample = 0; Sample <= Samples; ++Sample)
		{
			const vec2 Probe = From + Axis * (Reach * Sample / Samples);
			if(FastParkour)
			{
				const auto SideRoom = [&](vec2 Dir) {
					for(float d = 20.0f; d <= 68.0f; d += 16.0f)
						if(!SegmentSafe(pCollision, Probe, Probe + Dir * d, true, false))
							return d;
					return 84.0f;
				};
				if(SideRoom(Across) + SideRoom(-Across) <= MaxNarrowWidth)
					return true;
			}
			else if(!SegmentSafe(pCollision, Probe, Probe + Across * Clearance, true, false) &&
				!SegmentSafe(pCollision, Probe, Probe - Across * Clearance, true, false))
			{
				return true;
			}
		}
		Remaining -= Reach;
		From = m_vPoints[i];
	}
	return false;
}

float CFlyPath::StageProgress(vec2 Pos, int Stage, vec2 Target) const
{
	if(m_vPoints.empty())
		return 0;
	Stage = std::clamp(Stage, 0, (int)m_vPoints.size() - 1);
	return m_vLengths[Stage] - distance(Pos, Target);
}

CFlySteering CFlyPath::Steering(const CCollision *pCollision, vec2 Pos, vec2 Goal) const
{
	CFlySteering Result;
	vec2 Toward = Goal - Pos;
	if(length(Toward) < 1.0f)
		return Result;
	Result.m_Incoming = normalize(Toward);

	const auto Tight = [&](vec2 Probe, vec2 Direction) {
		const vec2 Across(-Direction.y, Direction.x);
		return !SegmentSafe(pCollision, Probe, Probe + Across * 11.0f, true, true) ||
			!SegmentSafe(pCollision, Probe, Probe - Across * 11.0f, true, true);
	};
	if(m_vPoints.size() >= 2)
	{
		int First = std::clamp(m_Anchor, 0, (int)m_vPoints.size() - 2);
		if(First > 0 && dot(Pos - m_vPoints[First], m_vPoints[First + 1] - m_vPoints[First]) < -32.0f)
			--First;
		Result.m_Incoming = normalize(m_vPoints[First + 1] - m_vPoints[First]);
		for(int i = First; i + 1 < (int)m_vPoints.size() && i <= First + 4; ++i)
		{
			const vec2 Axis = normalize(m_vPoints[i + 1] - m_vPoints[i]);
			const vec2 Probe = (m_vPoints[i] + m_vPoints[i + 1]) * 0.5f;
			if(!Tight(Probe, Axis))
				continue;
			Result.m_HasGate = true;
			Result.m_Gate = m_vPoints[i];
			Result.m_GateAxis = Axis;
			Result.m_Narrow = i == First;
			break;
		}
		for(int i = First + 1; i + 1 < (int)m_vPoints.size(); ++i)
		{
			if(m_vLengths[i] - m_vLengths[First] > 144.0f)
				break;
			const vec2 Next = normalize(m_vPoints[i + 1] - m_vPoints[i]);
			if(dot(Next, Result.m_Incoming) > 0.75f)
				continue;
			Result.m_Entry = m_vPoints[i];
			Result.m_Outgoing = Next;
			Result.m_Turn = true;
			break;
		}
	}

	else
	{
		const float Limit = std::min(112.0f, length(Toward));
		for(float Ahead = std::min(16.0f, Limit); Ahead <= Limit; Ahead += 24.0f)
		{
			const vec2 Probe = Pos + Result.m_Incoming * Ahead;
			if(!Tight(Probe, Result.m_Incoming))
				continue;
			Result.m_Gate = Probe;
			Result.m_GateAxis = Result.m_Incoming;
			Result.m_HasGate = true;
			Result.m_Narrow = Ahead <= 24.0f;
			break;
		}
	}
	if(m_vPoints.size() >= 2 && m_Anchor == 0)
	{
		const vec2 Entry = m_vPoints.front();
		const vec2 Approach = Entry - Pos;
		const vec2 Exit = normalize(m_vPoints[1] - Entry);
		if(length(Approach) > 24.0f && length(Approach) <= 176.0f &&
			dot(Approach, Exit) > 4.0f && SegmentSafe(pCollision, Pos, Entry, true, true))
		{
			Result.m_Rejoin = true;
			Result.m_Entry = Entry;
			Result.m_Incoming = normalize(Approach);
			Result.m_Outgoing = Exit;
			Result.m_Turn = dot(Result.m_Incoming, Exit) <= 0.75f;
		}
	}
	if(!Result.m_Rejoin && !Result.m_Turn && Result.m_HasGate)
		Result.m_Entry = Result.m_Gate;
	return Result;
}

bool CFlySteering::IsShortDrop(vec2 Pos, vec2 Waypoint, vec2 Velocity) const
{
	const vec2 Ahead = Waypoint - Pos;
	return !m_Turn && !m_HasGate && Ahead.y >= 12.0f && length(Ahead) <= 72.0f &&
		std::abs(Velocity.x) <= 5.0f && Velocity.y >= -2.0f && Velocity.y <= 4.0f;
}

bool CFlySteering::IsOpenStraight(const CCollision *pCollision, vec2 Pos, vec2 Waypoint, bool Grounded) const
{
	const vec2 Ahead = Waypoint - Pos;
	if(m_Turn || m_HasGate || m_Rejoin || std::abs(m_Incoming.x) < 0.95f ||
		std::abs(Ahead.x) < 96.0f || std::abs(Ahead.y) > 12.0f)
		return false;

	const vec2 End = Pos + vec2(std::copysign(96.0f, Ahead.x), Ahead.y * (96.0f / std::abs(Ahead.x)));
	return CFlyPath::SegmentSafe(pCollision, Pos, End, true, true) &&
		CFlyPath::SegmentSafe(pCollision, Pos - vec2(0, 16), End - vec2(0, 16), true, true) &&
		(Grounded || CFlyPath::SegmentSafe(pCollision, Pos + vec2(0, 16), End + vec2(0, 16), true, true));
}

float CFlySteering::MomentumCost(vec2 Pos, vec2 Velocity) const
{
	if(!m_Turn && !m_Narrow)
		return 0.0f;

	const vec2 Relative = Pos - m_Entry;
	if(length(Relative) > 128.0f)
		return 0.0f;

	const float Along = dot(Relative, m_Incoming);
	const float Forward = dot(Velocity, m_Incoming);
	float Cost = 0.0f;
	if(m_Turn)
	{
		// Charge residual speed that would run past the corner in the next four
		// ticks, or push away from the next leg after reaching the corner.
		const float Bend = 1.0f - std::max(0.0f, dot(m_Incoming, m_Outgoing));
		if(Along <= 12.0f && dot(Relative, m_Outgoing) <= 24.0f)
			Cost += 18.0f * Bend * std::max(0.0f, Forward * 4.0f + Along - 12.0f);
		if(Along >= -32.0f)
			Cost += 16.0f * std::max(0.0f, -dot(Velocity, m_Outgoing));
	}
	if(m_Narrow && std::abs(Along) < 64.0f)
	{
		const vec2 Axis = m_Turn && Along >= -16.0f && dot(Relative, m_Outgoing) > 0.0f ? m_Outgoing : m_Incoming;
		const vec2 Across(-Axis.y, Axis.x);
		Cost += 20.0f * std::abs(dot(Velocity, Across));
		if(m_PassageSpeed > 0.0f)
		{
			const float Excess = std::max(0.0f, dot(Velocity, Axis) - m_PassageSpeed);
			Cost += 8.0f * Excess * Excess;
		}
	}
	return Cost;
}

float CFlySteering::GateCost(vec2 Pos, vec2 Velocity) const
{
	if(!m_HasGate)
		return 0.0f;
	const vec2 Relative = Pos - m_Gate;
	const float Along = dot(Relative, m_GateAxis);
	if(Along < -104.0f || Along > 16.0f || length(Relative) > 144.0f)
		return 0.0f;

	const vec2 Across(-m_GateAxis.y, m_GateAxis.x);
	const float Offset = dot(Relative, Across);
	const float Drift = dot(Velocity, Across);
	const float Forward = dot(Velocity, m_GateAxis);
	const float ProjectTicks = Forward > 0.5f ? std::clamp(-Along / Forward, 0.0f, 6.0f) : 0.0f;
	const float Weight = std::clamp((104.0f + Along) / 72.0f, 0.0f, 1.0f);
	const float Excess = m_PassageSpeed > 0.0f ? std::max(0.0f, Forward - m_PassageSpeed) : 0.0f;
	return Weight * (7.0f * std::abs(Offset) + 11.0f * std::abs(Offset + Drift * ProjectTicks) +
		14.0f * std::abs(Drift) + 14.0f * std::max(0.0f, -Forward) + 8.0f * Excess * Excess);
}

int CFlyPath::ApproachHorizon(const CCollision *pCollision, vec2 Pos, vec2 Velocity, float WaypointDistance, bool Grounded, int Horizon)
{
	const float SpeedSq = length_squared(Velocity);
	if(Grounded || SpeedSq <= 36.0f)
		return Horizon;
	if(WaypointDistance < 64.0f)
	{
		if(!SegmentSafe(pCollision, Pos, Pos + Velocity * 6.0f, true, true))
			return std::max(Horizon, 24);
		return Horizon;
	}
	// High-speed transit forward lookahead: when flying fast (>10 u/t) in open travel,
	// project the gravity-adjusted ballistic arc 12 ticks ahead so predictable hazards
	// just past the short horizon widen physics planning early without slowing open flight.
	if(SpeedSq > 100.0f)
	{
		const vec2 Mid = Pos + Velocity * 6.0f + vec2(0.0f, 9.0f);
		if(!SegmentSafe(pCollision, Pos, Mid, true, true))
			return std::max(Horizon, 24);
		const vec2 Far = Pos + Velocity * 12.0f + vec2(0.0f, 36.0f);
		if(!SegmentSafe(pCollision, Mid, Far, true, true))
			return std::max(Horizon, 22);
	}
	return Horizon;
}

float CFlyPath::FollowProgress(vec2 Pos, float *pLateral, const CCollision *pCollision) const
{
	if(m_vPoints.size() < 2)
		return Progress(Pos, pLateral);

	const int First = std::max(0, m_Anchor - 4);
	const int Last = std::min((int)m_vPoints.size() - 1, m_Anchor + 12);
	float Best = std::numeric_limits<float>::max();
	float Along = 0.0f;
	for(int i = First; i < Last; ++i)
	{
		const vec2 Edge = m_vPoints[i + 1] - m_vPoints[i];
		const float T = std::clamp(dot(Pos - m_vPoints[i], Edge) / dot(Edge, Edge), 0.0f, 1.0f);
		const vec2 Delta = Pos - (m_vPoints[i] + Edge * T);
		const float Squared = dot(Delta, Delta);
		if(Squared >= Best)
			continue;
		if(pCollision && pCollision->IntersectLine(Pos, m_vPoints[i] + Edge * T, nullptr, nullptr))
			continue;
		Best = Squared;
		// Before the first segment, getting closer to its start is progress too.
		Along = i == 0 && T == 0.0f ? -std::sqrt(Squared) : mix(m_vLengths[i], m_vLengths[i + 1], T);
	}
	if(Best == std::numeric_limits<float>::max())
	{
		const int Entry = std::clamp(m_Anchor, 0, (int)m_vPoints.size() - 1);
		*pLateral = distance(Pos, m_vPoints[Entry]);
		return m_vLengths[Entry] - *pLateral;
	}
	*pLateral = std::sqrt(Best);
	return Along;
}

float CFlyPath::Progress(vec2 Pos, float *pLateral) const
{
	if(m_vPoints.empty())
	{
		*pLateral = 0.0f;
		return 0.0f;
	}

	const int First = std::max(0, m_Anchor - ANCHOR_WINDOW);
	const int Last = std::min((int)m_vPoints.size() - 1, m_Anchor + ANCHOR_WINDOW);

	float BestDistance = std::numeric_limits<float>::max();
	float BestProgress = 0.0f;
	for(int i = First; i <= Last; i++)
	{
		const float Distance = distance(Pos, m_vPoints[i]);
		if(Distance >= BestDistance)
			continue;
		BestDistance = Distance;
		BestProgress = m_vLengths[i];
	}

	*pLateral = BestDistance;
	return BestProgress;
}
