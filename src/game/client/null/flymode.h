// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_FLYMODE_H
#define GAME_CLIENT_NULL_FLYMODE_H

#include <base/color.h>
#include <base/vmath.h>

#include <game/client/component.h>

#include "flypath.h"
#include "plan.h"
#include "sim.h"
#include "hands_off.h"
#include "threat.h"

/**
 * Parks the tee on a point you steer around the map.
 *
 * The marker is moved with WASD, or by dragging with the left mouse button, and
 * the tee then holds itself as close to the middle of it as the physics allows,
 * using left/right and the hook.
 *
 * Nothing here is sampled or guessed: the searching is done by CNullPlanner,
 * which plays out every move the tee can make with the real physics and returns
 * the one that turns out best. God mode uses the same planner against the same
 * kind of goal, because holding a point and staying alive turned out to be the
 * same problem.
 *
 * What is left here is only the part that is actually about flying: where the
 * marker is, how it is steered, which point on the route is currently being
 * held, and what gets drawn.
 */
class CFlyMode : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void OnMapLoad() override;
	void OnRender() override;
	bool OnInput(const IInput::CEvent &Event) override;
	bool OnCursorMove(float x, float y, IInput::ECursorType CursorType) override;

	/** Whether the mode is on and actually driving a character. */
	bool IsActive() const { return m_HasOutput; }

	/**
	 * Drive fly mode from a held key: on while the key is down, off when released,
	 * with the marker following the mouse the whole time. Separate from the config
	 * toggle so a hold does not leave the toggle stuck on. Called by CNullBinds.
	 */
	void SetHeld(bool On);

	bool HandsOffActive() const;
	bool HandsOffSpecSelectable() const;
	vec2 VisualAim() const { return m_VisualAim; }
	void UpdateHandsOff();
	int HandsOffAttack() const { return m_Rescuing ? -1 : m_Attack; }
	void FinishHandsOffAttack();
	void NotifyPlayerDeath(int Id);
	void ApplyHandsOff(CNetObj_PlayerInput *pInput) const;
	void UpdateSelectionCamera(vec2 *pCenter);
	bool NavigateCombat(vec2 Target, CNetObj_PlayerInput *pInput, bool KeepGrip);
	void AssistFriend(CNetObj_PlayerInput *pInput);
	const CNullThreat &InteractionThreat() const { return m_InteractionThreat; }
	bool PlannedMotion(int Tick, CNetObj_PlayerInput *pInput);
	bool SafetyRepositioning() const { return m_RetreatActive; }
	bool NetworkUnreliable() const;
	int CheckCommittedPlan(CNullSim *pSim, const CNetObj_PlayerInput &Input, int Tick, int MinimumTicks);

	/**
	 * Called from CControls::SnapInput() once the input for this tick is final.
	 * Applies the decision made in Think(); it does no work of its own, because
	 * time spent on the send path is measured as latency and paid for in
	 * prediction margin.
	 */
	void OverrideInput(CNetObj_PlayerInput *pInput, int Dummy);

private:
	friend class CNullAutopsy;
	friend struct CNullFlyModeTestAccess;
	CNetObj_PlayerInput m_HandsOffWanted{};
	vec2 m_Selection = vec2(0.5f, 0.5f);
	vec2 m_Look = vec2(1.0f, 0.0f);
	vec2 m_VisualAim = vec2(1.0f, 0.0f);
	vec2 m_IdleLook = vec2(120.0f, 0.0f);
	int m_NextIdleLook = -1;
	std::vector<vec2> m_vManeuverPreview;
	bool m_aMarked[MAX_CLIENTS] = {};
	bool m_aEnemies[MAX_CLIENTS] = {};
	bool m_aContained[MAX_CLIENTS] = {};
	char m_aaSelectionNames[MAX_CLIENTS][MAX_NAME_LENGTH] = {};
	bool m_CombatEnabled = false;
	bool m_CombatGrip = false;
	int m_SelectButton = 0;
	bool m_BoxSelecting = false;
	float m_SelectionTravel = 0;
	vec2 m_SelectStart = {}, m_SelectStartScreen = {};
	vec2 m_CameraFocus = {};
	bool m_CameraDetached = false;
	bool m_CameraAway = false;
	bool m_CameraPanning = false;
	bool m_CameraForceReturn = false;
	float m_CameraPanTravel = 0.0f;
	float m_CameraPanSpeed = 0.0f;
	float m_CameraEdgeHold = 0.0f;
	int64_t m_LastPanTime = 0;
	float m_TargetPulseTime = -10.0f;
	bool m_UnfreezeRunup = false;
	vec2 m_UnfreezeRunupSpot = {};
	vec2 m_UnfreezeRunupApproach = {};
	int m_UnfreezeRunupStartTick = -1000;
	int m_UnfreezeRunupArriveTick = -1;
	int m_UnfreezeFailCount = 0;
	int m_LastUnfreezeRunupTick = -1000;
	int m_LastUnfreezeTryTick = -100;
	vec2 m_LastUnfreezeTryPos = {};
	vec2 m_LastUnfreezeTryVel = {};
	int m_LastParkourTryTick = -100;
	vec2 m_LastParkourTryPos = {};
	vec2 m_LastParkourTryVel = {};
	bool m_LastParkourTryGrounded = false;
	int m_LastEscapeTryTick = -100;
	int m_EscapeFailCount = 0;
	bool m_TravelBasin = false;
	vec2 m_TravelBasinSpot = {};
	vec2 m_TravelBasinApproach = {};
	int m_TravelBasinStartTick = -1000;
	int m_TravelBasinArriveTick = -1;
	int m_LastTravelBasinTick = -1000;
	vec2 m_LastCompletedJumpPos = {};
	int m_LastCompletedJumpTick = -1000;
	int64_t m_LastSelectTime = 0;
	int64_t m_LastCursorMove = 0, m_LastCameraUpdate = 0;
	int m_FriendTick = -1, m_FriendFireTick = -1, m_FriendTarget = -1, m_FriendAttempt = -1;
	bool m_Rescuing = false;
	bool m_UserTravelOverride = false;
	int m_RescueTarget = -1, m_RescueCheck = -1000, m_RescueCursor = 0, m_RescueClearTicks = 0;
	vec2 m_RescuePoint = {}, m_RescueFrom = {};
	std::unique_ptr<CNullSim> m_pRescueSim;
	void UpdateRescue();
	void DriveRescue(CNetObj_PlayerInput *pInput);
	vec2 m_FriendAim = {}, m_FriendFrom = {}, m_FriendTo = {};
	CNullThreat m_InteractionThreat;
	null_hands_off::CRiskField m_RiskField;
	null_hands_off::CLatencyGuard m_Latency;
	int m_LastLatencyTicks = 0;
	bool m_LastNetworkHold = false;
	struct CHeatTile { vec2 m_Pos; float m_aRisk[4] = {}, m_aCoverage[4] = {}; bool m_Hazard = false; };
	struct CHeatContour { vec2 m_A, m_B; float m_Level; };
	std::vector<CHeatTile> m_vHeatTiles;
	std::vector<CHeatContour> m_vHeatContours;
	float m_HeatCoverage = 0;
	int m_LastHeatTick = -1000;
	bool m_HeatDirty = true;
	void BuildHeatmap();
	int m_RiskCursor = 0;
	bool m_RetreatActive = false;
	vec2 m_RetreatTarget = {};
	int m_ContactUntil = -1, m_RetreatUntil = -1, m_RetreatCheckTick = -1000;
	void UpdateInteractions();
	void CompleteSelection(vec2 At);
	bool m_WasHandsOff = false;
	bool m_ManualPaused = false;
	bool m_aTakeoverKeys[5] = {};
	int64_t m_TakeoverReleaseTime = 0;
	bool m_NoRoute = false;
	int m_HandsOffSlot = -1;
	int m_Attack = -1;
	int m_NavTick = -1;
	int m_LastProgressTick = -1;
	float m_BestDistance = 0.0f;
	int m_ManeuverTick = -1;
	int m_LastCompoundTick = -1000;
	int m_UnsafePlanTicks = 0;
	int m_LastHookPress = -1;
	int m_LastJumpPress = -1;
	bool m_LastHookHeld = false;
	bool m_LastJumpHeld = false;
	vec2 m_ManeuverGoal = {};
	vec2 SelectionWorld() const;
	bool Selectable() const;
	bool AvoidTeleportsFor(vec2 Goal) const;
	CFlyPath::CSwitchState CurrentSwitchState();
	void ResetSelection(bool KeepCommands = false);
	void DrawHandsOff() const;
	void DrawHandsOffSpec() const;
	void DrawTargetMarker(vec2 Pos, float Zoom, ColorRGBA Color, float Pulse, float RippleAge, int State = 0) const;
	void DrawCrosshair(vec2 Pos, float Arm, float Gap, float Thickness, ColorRGBA Color, bool Shadow = false) const;
	bool PathSearching() const { return m_pPathJob != nullptr && !m_HasPath; }

	CNullSim m_Sim;
	CNullPlanner m_Planner;
	int m_RouteStage = 0;
	bool m_PrecisionTravel = false;

	vec2 m_Target = vec2(0.0f, 0.0f);
	bool m_HasTarget = false;

	// The route, and the point on it the controller is actually asked to hold.
	//
	// This is the entire extent of the pathfinder's influence. It does not touch
	// the cost function, the candidate set or anything else about how the tee is
	// flown; it only answers "which point are we holding". With the marker in
	// plain sight that point is the marker, so nothing changes at all.
	CFlyPath m_Path;
	std::shared_ptr<CFlyPathJob> m_pPathJob;
	vec2 m_Waypoint = vec2(0.0f, 0.0f);
	vec2 m_PathGoal = vec2(0.0f, 0.0f);
	int m_LastPathTick = -1;
	bool m_HasPath = false;

	// W, A, S, D held state. Tracked here rather than through binds because the
	// mode takes those keys over completely while it is on.
	bool m_aMoveKeys[4] = {};
	bool m_Dragging = false;
	// Held by a bind key rather than the config toggle. Fly is engaged when either is
	// set (see Engaged()), so a hold key flies without touching the toggle state.
	bool m_Held = false;
	bool Engaged() const;

	// What planning actually costs. Every judgement about how wide or how deep the
	// search can afford to be rests on the price of one simulated tick, and that
	// price has never been measured - only assumed.
	int m_ProfilePlans = 0;
	int m_ProfileTicks = 0;
	int m_ProfileDeadEnds = 0;
	int64_t m_ProfileNanos = 0;
	int64_t m_ProfileWorstNanos = 0;

	CNetObj_PlayerInput m_Output;
	bool m_HasOutput = false;
	int m_LastThinkTick = -1;
	float m_Error = 0.0f;

	void Think();
	void Profile(int64_t Nanos, int Moves, bool Survived);
	void MoveTarget();
	void UpdatePath(vec2 Pos, float HookReach, vec2 Goal);
	void DrawRing(vec2 Pos, float Radius, float Thickness, ColorRGBA Color) const;
};

#endif
