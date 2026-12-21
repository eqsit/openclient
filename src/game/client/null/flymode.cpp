// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "flymode.h"
#include "authorized_input.h"
#include "tier.h"
#include "aimbot.h"
#include "friend_rescue.h"

#include <base/log.h>
#include <base/math.h>
#include <base/mem.h>
#include <base/time.h>

#include <engine/graphics.h>
#include <engine/engine.h>
#include <engine/keys.h>
#include <engine/textrender.h>
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/localization.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

// Fly Mode is a Plus feature. Compiled out of the Free build (NULL_BUILD_FLY false): the
// whole path-planner and mover below is absent, and only the empty framework stubs at the
// bottom remain so the class links and its menu card shows, locked.
#if NULL_BUILD_FLY

namespace {

// How far ahead the tee is allowed to aim when cutting corners off the route.
// Seeing a point is not the same as being able to fly to it.
constexpr float MAX_SHORTCUT = 420.0f;

// Close enough to the marker, with a clear line to it, that the route has done
// its job and the tee should just settle on the spot.
constexpr float FINAL_APPROACH_DISTANCE = 320.0f;

// How far the tee may drift from its route before the route is accepted as no
// longer describing where it is, and redrawn. Generous on purpose: reacting to
// small deviations is what turned the route into a record of the drift.
constexpr float PATH_ABANDON_DISTANCE = 260.0f;

} // namespace

bool CFlyMode::HandsOffActive() const
{
#if NULL_BUILD_SERIAL
	const CGameClient *pClient = GameClient();
	const int Local = pClient->m_aLocalIds[g_Config.m_ClDummy];
	return OpenKrx::NullProfileActive() && g_Config.m_NullHandsOff && !m_ManualPaused && Client()->State() == IClient::STATE_ONLINE &&
		pClient->Predict() && Local >= 0 && Local < MAX_CLIENTS && pClient->m_Snap.m_aCharacters[Local].m_Active &&
		!pClient->m_Snap.m_SpecInfo.m_Active && !pClient->m_NullTas.Editing() && !pClient->m_NullTas.Replaying() &&
		!pClient->m_NullHud.SuspendAvoid() && pClient->m_NullAuth.ModuleReady() &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_FLY) &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_SERIAL) &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE);
#else
	return false;
#endif
}

bool CFlyMode::HandsOffSpecSelectable() const
{
#if NULL_BUILD_SERIAL
	const CGameClient *pClient = GameClient();
	return OpenKrx::NullProfileActive() && g_Config.m_NullHandsOff && !m_ManualPaused && Client()->State() == IClient::STATE_ONLINE &&
		pClient->m_Snap.m_SpecInfo.m_Active && !pClient->m_Spectator.IsActive() &&
		!pClient->m_Menus.IsActive() && !pClient->m_GameConsole.IsActive() &&
		!pClient->m_Chat.IsActive() && !pClient->m_Scoreboard.IsActive() &&
		!pClient->m_NullTas.Editing() && !pClient->m_NullTas.Replaying() &&
		pClient->m_NullAuth.ModuleReady() &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_FLY) &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_SERIAL) &&
		pClient->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE);
#else
	return false;
#endif
}

bool CFlyMode::AvoidTeleportsFor(vec2 Goal) const
{
	if(!g_Config.m_NullHandsOffAvoidTeleports || !Collision() || !Collision()->TeleLayer())
		return false;
	return !CFlyPath::IsTeleportIn(Collision(), Collision()->GetPureMapIndex(Goal));
}

CFlyPath::CSwitchState CFlyMode::CurrentSwitchState()
{
	CFlyPath::CSwitchState State;
	const int Local = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	auto *pOwn = Local >= 0 && Local < MAX_CLIENTS ? GameClient()->m_PredictedWorld.GetCharacterById(Local) : nullptr;
	const auto &aSwitchers = GameClient()->m_PredictedWorld.ReadSwitchers();
	if(pOwn && !aSwitchers.empty())
	{
		const int Team = pOwn->Team();
		const bool Super = Team == pOwn->TeamsCore()->TeamSuper();
		State.m_HasSwitchers = true;
		for(size_t i = 0; i < std::min<size_t>(aSwitchers.size(), 256); ++i)
			State.m_aActive[i] = (!Super && aSwitchers[i].m_aStatus[Team]) ? 1 : 0;
		State.m_aActive[0] = Super ? 0 : 1;
	}
	return State;
}

void CFlyMode::ResetSelection(bool KeepCommands)
{
	m_RouteStage = 0;
	m_PrecisionTravel = false;
	if(!KeepCommands) m_CombatEnabled = false;
	m_CombatGrip = false;
	m_SelectButton = 0;
	m_BoxSelecting = false;
	m_CameraFocus = {};
	m_CameraDetached = false;
	m_CameraPanning = false;
	m_CameraForceReturn = false;
	m_CameraPanTravel = 0.0f;
	m_CameraPanSpeed = 0.0f;
	m_CameraEdgeHold = 0.0f;
	m_LastPanTime = 0;
	m_UnfreezeRunup = false;
	m_UnfreezeRunupSpot = {};
	m_UnfreezeRunupApproach = {};
	m_UnfreezeRunupStartTick = -1000;
	m_UnfreezeRunupArriveTick = -1;
	m_UnfreezeFailCount = 0;
	m_LastUnfreezeRunupTick = -1000;
	m_LastUnfreezeTryTick = -100;
	m_LastEscapeTryTick = -100;
	m_EscapeFailCount = 0;
	m_TravelBasin = false;
	m_TravelBasinSpot = {};
	m_TravelBasinApproach = {};
	m_TravelBasinStartTick = -1000;
	m_TravelBasinArriveTick = -1;
	m_LastTravelBasinTick = -1000;
	m_LastSelectTime = 0;
	m_RetreatActive = false;
	m_ContactUntil = m_RetreatUntil = -1;
	m_RetreatCheckTick = -1000;
	m_CameraAway = false;
	m_LastCursorMove = m_LastCameraUpdate = 0;
	m_FriendTick = m_FriendTarget = m_FriendFireTick = m_FriendAttempt = -1;
	m_Rescuing = false;
	if(!KeepCommands) m_UserTravelOverride = false;
	m_RescueTarget = -1;
	m_RescueCheck = -1000;
	m_RescueCursor = 0;
	m_RescueClearTicks = 0;
	if(m_pRescueSim) m_pRescueSim->Clear();
	m_InteractionThreat = {};
	m_RiskField = {};
	m_Latency = {};
	m_LastLatencyTicks = 0;
	m_LastNetworkHold = false;
	m_vHeatTiles.clear();
	m_vHeatContours.clear();
	m_LastHeatTick = -1000;
	m_HeatDirty = true;
	m_RiskCursor = 0;
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		m_aContained[i] = false;
		if(!KeepCommands)
		{
			m_aEnemies[i] = false;
			m_aaSelectionNames[i][0] = 0;
		}
	}
	m_pPathJob.reset();
	m_Attack = -1;
	m_NavTick = -1;
	m_ManeuverTick = -1;
	m_LastCompoundTick = -1000;
	m_UnsafePlanTicks = 0;
	m_LastHookPress = -1;
	m_LastJumpPress = -1;
	m_LastHookHeld = false;
	m_LastJumpHeld = false;
	if(!KeepCommands) m_HasTarget = false;
	m_HasPath = false;
	m_NoRoute = false;
	m_LastPathTick = -1;
	m_Look = vec2(1.0f, 0.0f);
	m_LastProgressTick = -1;
	m_NextIdleLook = -1;
	m_VisualAim = vec2(1, 0);
	m_vManeuverPreview.clear();
	m_Path.Clear();
	if(!KeepCommands)
		for(bool &Marked : m_aMarked)
			Marked = false;
}

void CFlyMode::FinishHandsOffAttack()
{
	if(m_Attack >= 0 && m_Attack < MAX_CLIENTS)
	{
		m_aContained[m_Attack] = true;
		if(g_Config.m_NullHandsOffRemoveDefeated)
			m_aEnemies[m_Attack] = false;
	}
	m_Attack = -1;
	m_HasTarget = false;
	m_NavTick = -1;
	m_ManeuverTick = -1;
}

void CFlyMode::NotifyPlayerDeath(int Id)
{
	if(!m_WasHandsOff || Id < 0 || Id >= MAX_CLIENTS)
		return;
	if(g_Config.m_NullHandsOffRemoveDefeated)
		m_aEnemies[Id] = false;
	m_aContained[Id] = false;
	if(m_Attack == Id)
	{
		m_Attack = -1;
		m_HasTarget = false;
		m_ManeuverTick = -1;
		m_NavTick = -1;
	}
}

bool CFlyMode::Selectable() const
{
	return HandsOffActive() && !GameClient()->m_Menus.IsActive() &&
		!GameClient()->m_GameConsole.IsActive() && !GameClient()->m_Chat.IsActive();
}

vec2 CFlyMode::SelectionWorld() const
{
	const vec2 Center = GameClient()->m_Camera.m_Center;
	const CScreenRect Screen = Graphics()->MapScreenToWorld(Center.x, Center.y, 100, 100, 100, 0, 0,
		Graphics()->ScreenAspect(), GameClient()->m_Camera.m_Zoom);
	return Screen.m_TopLeft + vec2(Screen.Size().x * m_Selection.x, Screen.Size().y * m_Selection.y);
}

void CFlyMode::UpdateHandsOff()
{
	if(m_ManualPaused)
	{
		const bool UiBlocked = GameClient()->m_Menus.IsActive() || GameClient()->m_Chat.IsActive() || GameClient()->m_GameConsole.IsActive();
		if(!g_Config.m_NullHandsOff || Client()->State() != IClient::STATE_ONLINE ||
			!g_Config.m_NullHandsOffManualTakeover || g_Config.m_NullHandsOffTakeoverMode == 0 ||
			(m_HandsOffSlot >= 0 && m_HandsOffSlot != g_Config.m_ClDummy))
		{
			m_ManualPaused = false;
			for(bool &Key : m_aTakeoverKeys)
				Key = false;
		}
		else
		{
			if(UiBlocked)
			{
				for(bool &Key : m_aTakeoverKeys)
					Key = false;
			}
			const int Dummy = g_Config.m_ClDummy;
			const auto &Ctrl = GameClient()->m_Controls;
			const bool AnyKeyHeld = !UiBlocked && (
				m_aTakeoverKeys[0] || m_aTakeoverKeys[1] || m_aTakeoverKeys[2] || m_aTakeoverKeys[3] || m_aTakeoverKeys[4] ||
				Ctrl.m_aInputDirectionLeft[Dummy] != 0 || Ctrl.m_aInputDirectionRight[Dummy] != 0 ||
				Ctrl.m_aInputData[Dummy].m_Jump != 0 || Ctrl.m_aInputData[Dummy].m_Hook != 0 ||
				(Ctrl.m_aInputData[Dummy].m_Fire & 1) != 0);
			const int64_t Now = time_get();
			if(AnyKeyHeld)
			{
				m_TakeoverReleaseTime = Now;
			}
			else
			{
				const float ReleasedSec = (float)(Now - m_TakeoverReleaseTime) / (float)std::max<int64_t>(1, time_freq());
				if(null_hands_off::ManualTakeoverResumeReady(g_Config.m_NullHandsOffTakeoverMode, false, ReleasedSec,
					(float)g_Config.m_NullHandsOffTakeoverDelay))
				{
					m_ManualPaused = false;
					m_LastThinkTick = -1;
				}
			}
		}
	}
	const bool Active = HandsOffActive();
	if(Active != m_WasHandsOff || (Active && m_HandsOffSlot != g_Config.m_ClDummy))
	{
		// Death, Q toggles and temporary prediction suspension discard motion, not commands.
		ResetSelection(Client()->State() == IClient::STATE_ONLINE && m_HandsOffSlot == g_Config.m_ClDummy);
		m_aMoveKeys[0] = m_aMoveKeys[1] = m_aMoveKeys[2] = m_aMoveKeys[3] = false;
		m_Dragging = false;
		m_HasOutput = false;
		m_WasHandsOff = Active;
		m_HandsOffSlot = g_Config.m_ClDummy;
		m_LastThinkTick = -1;
	}
	if(!Active)
		return;
	if(g_Config.m_NullHandsOffNetworkGuard)
	{
		const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
		const auto *pInfo = Self >= 0 && Self < MAX_CLIENTS ? GameClient()->m_Snap.m_apPlayerInfos[Self] : nullptr;
		m_Latency.Update((double)time_get() / time_freq(), pInfo ? pInfo->m_Latency : 0,
			Client()->GetPredictionTime(), Client()->GameTick(g_Config.m_ClDummy));
	}
	else if(m_Latency.m_LastTime >= 0)
		m_Latency = {};
	const int ExtraTicks = m_Latency.ExtraTicks(Client()->GameTickSpeed());
	const bool NetworkHold = NetworkUnreliable();
	if(ExtraTicks > m_LastLatencyTicks || NetworkHold != m_LastNetworkHold)
	{
		m_ManeuverTick = -1;
		m_NavTick = -1;
	}
	m_LastLatencyTicks = ExtraTicks;
	m_LastNetworkHold = NetworkHold;

	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(Tick == m_NavTick)
		return;
	m_NavTick = Tick;
	if(!g_Config.m_NullHandsOffTargetDummy)
	{
		const int OtherLocal = GameClient()->m_aLocalIds[1 - g_Config.m_ClDummy];
		if(OtherLocal >= 0 && OtherLocal < MAX_CLIENTS)
		{
			m_aMarked[OtherLocal] = m_aEnemies[OtherLocal] = m_aContained[OtherLocal] = false;
			m_aaSelectionNames[OtherLocal][0] = 0;
			if(m_Attack == OtherLocal)
				m_Attack = -1;
		}
	}
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(!GameClient()->m_Snap.m_apPlayerInfos[i] ||
			(m_aaSelectionNames[i][0] && str_comp(m_aaSelectionNames[i], GameClient()->m_aClients[i].m_aName)))
		{
			m_aMarked[i] = m_aEnemies[i] = m_aContained[i] = false;
			m_aaSelectionNames[i][0] = 0;
		}
		if(m_aContained[i] && GameClient()->m_Snap.m_aCharacters[i].m_Active)
		{
			const auto *pTee = GameClient()->m_PredictedWorld.GetCharacterById(i);
			const vec2 Pos = pTee ? pTee->m_Pos : GameClient()->m_aClients[i].m_RenderPos;
			const int Cell = Collision()->GetPureMapIndex(Pos);
			const int Tile = Collision()->GetTileIndex(Cell), Front = Collision()->GetFrontTileIndex(Cell);
			const bool FrozenTile = Tile == TILE_FREEZE || Tile == TILE_DFREEZE || Front == TILE_FREEZE || Front == TILE_DFREEZE;
			if(!pTee || !FrozenTile || (pTee->m_FreezeTime <= 0 && !pTee->Core()->m_DeepFrozen))
				m_aContained[i] = false;
		}
	}
	if(m_Attack >= 0 && (!m_aEnemies[m_Attack] || !GameClient()->m_Snap.m_aCharacters[m_Attack].m_Active))
	{
		m_Attack = -1;
	}
	if(m_CombatEnabled && g_Config.m_NullHandsOffSmartCombat && m_Attack >= 0)
	{
		const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
		const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Self);
		const vec2 Pos = pOwn ? pOwn->m_Pos : GameClient()->m_LocalCharacterPos;
		const bool DraggingCurrent = pOwn && pOwn->Core()->HookedPlayer() == m_Attack;
		if(!DraggingCurrent)
		{
			const auto *pCur = GameClient()->m_PredictedWorld.GetCharacterById(m_Attack);
			const float CurGap = distance(Pos, pCur ? pCur->m_Pos : GameClient()->m_aClients[m_Attack].m_RenderPos);
			const bool CurFrozen = pCur && (pCur->m_FreezeTime > 0 || pCur->Core()->m_DeepFrozen);
			int Urgent = -1;
			float UrgentScore = 0.0f;
			for(int i = 0; i < MAX_CLIENTS; ++i)
			{
				if(i == m_Attack || i == Self || !m_aEnemies[i] || m_aContained[i] || !GameClient()->m_Snap.m_aCharacters[i].m_Active)
					continue;
				const auto *pOther = GameClient()->m_PredictedWorld.GetCharacterById(i);
				const vec2 At = pOther ? pOther->m_Pos : GameClient()->m_aClients[i].m_RenderPos;
				const float Gap = distance(Pos, At);
				const bool HookingUs = pOther && pOther->Core()->HookedPlayer() == Self;
				const bool FrozenFreeKill = !CurFrozen && pOther && pOther->m_FreezeTime > 0 && !pOther->Core()->m_DeepFrozen && Gap < 320.0f;
				const bool ImmediateFlanker = Gap < 130.0f && CurGap > 240.0f;
				if(!HookingUs && !FrozenFreeKill && !ImmediateFlanker)
					continue;
				const float Score = (HookingUs ? 1200.0f : 0.0f) + (FrozenFreeKill ? 650.0f : 0.0f) - Gap;
				if(Urgent < 0 || Score > UrgentScore)
				{
					Urgent = i;
					UrgentScore = Score;
				}
			}
			if(Urgent >= 0)
				m_Attack = Urgent;
		}
	}
	if(m_CombatEnabled && m_Attack < 0)
	{
		const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
		const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Self);
		const vec2 Pos = pOwn ? pOwn->m_Pos : GameClient()->m_LocalCharacterPos;
		float Best = std::numeric_limits<float>::max();
		for(int i = 0; i < MAX_CLIENTS; ++i)
			if(m_aEnemies[i] && !m_aContained[i] && GameClient()->m_Snap.m_aCharacters[i].m_Active)
			{
				const auto *pOther = GameClient()->m_PredictedWorld.GetCharacterById(i);
				const float Gap = distance(Pos, pOther ? pOther->m_Pos : GameClient()->m_aClients[i].m_RenderPos);
				const bool HookingUs = g_Config.m_NullHandsOffSmartCombat && pOther && pOther->Core()->HookedPlayer() == Self;
				const bool FrozenNearby = g_Config.m_NullHandsOffSmartCombat && pOther && pOther->m_FreezeTime > 0 && !pOther->Core()->m_DeepFrozen && Gap < 340.0f;
				const float Priority = Gap - (HookingUs ? 500.0f : 0.0f) - (FrozenNearby ? 280.0f : 0.0f);
				if(Priority < Best) { Best = Priority; m_Attack = i; }
			}
	}
	if(m_UserTravelOverride)
	{
		const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
		const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Self);
		const vec2 Pos = pOwn ? pOwn->m_Pos : GameClient()->m_LocalCharacterPos;
		if(!m_HasTarget || m_CombatEnabled || distance(Pos, m_Target) <= 44.0f)
			m_UserTravelOverride = false;
	}
	UpdateRescue();
	UpdateInteractions();
	if(m_CombatEnabled && m_Attack < 0)
		m_HasTarget = false;

	const CNetObj_PlayerInput &Last = GameClient()->m_Controls.m_aLastData[g_Config.m_ClDummy];
	if(Last.m_Hook && !m_LastHookHeld)
		m_LastHookPress = Tick;
	if(Last.m_Jump && !m_LastJumpHeld)
		m_LastJumpPress = Tick;
	m_LastHookHeld = Last.m_Hook != 0;
	m_LastJumpHeld = Last.m_Jump != 0;
	m_HandsOffWanted = {};
	m_HandsOffWanted.m_TargetX = Last.m_TargetX != 0 || Last.m_TargetY != 0 ? Last.m_TargetX : 1;
	m_HandsOffWanted.m_TargetY = Last.m_TargetY;
	m_HandsOffWanted.m_Fire = (Last.m_Fire + (Last.m_Fire & 1)) & INPUT_STATE_MASK;
	m_HandsOffWanted.m_NextWeapon = Last.m_NextWeapon;
	m_HandsOffWanted.m_PrevWeapon = Last.m_PrevWeapon;
	m_HasOutput = false;
	if(m_Attack >= 0 && !m_Rescuing && !NetworkUnreliable())
		return;

	Think();
	if(!m_HasOutput)
		return;
	m_HandsOffWanted.m_Direction = m_Output.m_Direction;
	m_HandsOffWanted.m_Jump = m_Output.m_Jump;
	m_HandsOffWanted.m_Hook = m_Output.m_Hook;
	m_HandsOffWanted.m_TargetX = m_Output.m_TargetX;
	m_HandsOffWanted.m_TargetY = m_Output.m_TargetY;
	DriveRescue(&m_HandsOffWanted);
	AssistFriend(&m_HandsOffWanted);
}

bool CFlyMode::NavigateCombat(vec2 Target, CNetObj_PlayerInput *pInput, bool KeepGrip)
{
	if(!m_WasHandsOff)
		return false;
	if(!m_HasTarget || distance(Target, m_Target) > 32)
		m_Target = Target;
	m_HasTarget = true;
	const bool EffectiveGrip = KeepGrip && !m_RetreatActive;
	if(m_CombatGrip != EffectiveGrip)
		m_ManeuverTick = -1;
	m_CombatGrip = EffectiveGrip;
	Think();
	if(!m_HasOutput)
		return false;
	pInput->m_Direction = m_Output.m_Direction;
	pInput->m_Jump = m_Output.m_Jump;
	pInput->m_Hook = m_Output.m_Hook;
	pInput->m_TargetX = m_Output.m_TargetX;
	pInput->m_TargetY = m_Output.m_TargetY;
	return true;
}

bool CFlyMode::PlannedMotion(int Tick, CNetObj_PlayerInput *pInput)
{
	const int Age = Tick - m_ManeuverTick;
	if(!m_WasHandsOff || !m_HasOutput || m_ManeuverTick < 0 || Age < 0 || Age >= m_Planner.PlanTicks() || !m_Planner.WonSafe())
		return false;
	const auto Planned = m_Planner.PlanInput(*pInput, Age);
	pInput->m_Direction = Planned.m_Direction;
	pInput->m_Jump = Planned.m_Jump;
	pInput->m_Hook = Planned.m_Hook;
	pInput->m_TargetX = Planned.m_TargetX;
	pInput->m_TargetY = Planned.m_TargetY;
	return true;
}

bool CFlyMode::NetworkUnreliable() const
{
	return m_WasHandsOff && g_Config.m_NullHandsOffNetworkGuard && m_Latency.m_Unreliable;
}

void CFlyMode::UpdateInteractions()
{
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Self);
	if(!pOwn)
		return;
	const vec2 Pos = pOwn->m_Pos;
	// Always survey active combat threats when fighting or when retreat/riskmap/rescue is enabled;
	// pure solo parkour skips the 64-player scan completely for maximum FPS.
	const bool NeedThreatSurvey = m_Attack >= 0 || m_CombatEnabled ||
		g_Config.m_NullHandsOffContactRetreat || g_Config.m_NullHandsOffRiskMap || m_Rescuing;
	const bool HadThreat = m_InteractionThreat.Count() > 0;
	if(NeedThreatSurvey)
		m_InteractionThreat.Survey(GameClient(), Collision(), Self, m_Attack, 800, g_Config.m_NullGodModeReact,
			(float)g_Config.m_NullGodModeRocketThrow, true, g_Config.m_NullHandsOffNetworkGuard ? m_Latency.ExtraTicks(Client()->GameTickSpeed()) : 0);
	else if(HadThreat)
		m_InteractionThreat = {};
	const bool Threatened = NeedThreatSurvey && m_InteractionThreat.Count() > 0;
	const bool WasRetreating = m_RetreatActive;
	const vec2 PreviousRetreat = m_RetreatTarget;
	if(!g_Config.m_NullHandsOffContactRetreat || !Threatened)
	{
		m_RetreatActive = false;
		m_ContactUntil = -1;
	}
	else
	{
		const int GameTick = Client()->GameTick(g_Config.m_ClDummy);
		for(int i = 0; i < MAX_CLIENTS; ++i)
		{
			if(i == Self || !GameClient()->m_Snap.m_aCharacters[i].m_Active)
				continue;
			const auto *pOther = GameClient()->m_PredictedWorld.GetCharacterById(i);
			const auto &Snapshot = GameClient()->m_Snap.m_aCharacters[i].m_Cur;
			const vec2 At = pOther ? pOther->m_Pos : GameClient()->m_aClients[i].m_RenderPos;
			const float Gap = distance(Pos, At);
			const bool Swing = Snapshot.m_Weapon == WEAPON_HAMMER && Snapshot.m_AttackTick > 0 && Snapshot.m_AttackTick >= GameTick - 2 &&
				Snapshot.m_AttackTick <= GameTick + 1 && Gap < 82 && Collision()->IntersectLine(Pos, At, nullptr, nullptr) == 0;
			if(Gap < 42 || Swing || (pOther && pOther->Core()->HookedPlayer() == Self))
				m_ContactUntil = Tick + 20;
		}
		const float Risk = m_InteractionThreat.Exposure(Pos);
		if(m_RetreatActive && Tick > m_RetreatUntil && (Risk < 0.15f || Tick > m_RetreatUntil + 50))
			m_RetreatActive = false;
		const bool NeedEscape = (!m_RetreatActive && Tick <= m_ContactUntil && Risk > 0.2f) ||
			(m_RetreatActive && (m_InteractionThreat.Exposure(m_RetreatTarget) > 0.35f ||
				(distance(Pos, m_RetreatTarget) < 16 && Risk > 0.2f)));
		if(NeedEscape && Tick - m_RetreatCheckTick >= 5)
		{
			m_RetreatCheckTick = Tick;
			if(null_hands_off::SaferPoint(Pos, Risk,
				[&](vec2 Spot) { return m_InteractionThreat.Exposure(Spot); },
				[&](vec2 Spot) { return !CNullThreat::Deadly(Collision(), Spot) && CFlyPath::SegmentSafe(Collision(), Pos, Spot, true, true); }, &m_RetreatTarget))
			{
				m_RetreatActive = true;
				m_RetreatUntil = Tick + 20;
			}
		}
	}
	if(WasRetreating != m_RetreatActive || (m_RetreatActive && distance(PreviousRetreat, m_RetreatTarget) > 8))
	{
		m_ManeuverTick = -1;
		m_pPathJob.reset();
		m_Path.Clear();
		m_HasPath = false;
		m_PrecisionTravel = false;
		m_LastPathTick = -1;
	}
	const bool DrawRisk = g_Config.m_NullHandsOffRiskMap != 0;
	if(!DrawRisk)
		m_RiskField.m_Active = false;
	else
	{
		using Field = null_hands_off::CRiskField;
		const vec2 Origin(std::floor(Pos.x / Field::CELL) * Field::CELL + 16 - Field::WIDTH / 2 * Field::CELL,
			std::floor(Pos.y / Field::CELL) * Field::CELL + 16 - Field::WIDTH / 2 * Field::CELL);
		if(Tick < m_RiskField.m_Tick) { m_RiskField.Invalidate(); m_HeatDirty = true; }
		m_RiskField.m_Tick = Tick;
		if(!m_RiskField.m_Active)
		{
			m_RiskField.Invalidate();
			m_HeatDirty = true;
			m_RiskField.m_Origin = Origin;
			m_RiskCursor = 0;
		}
		else if(Origin != m_RiskField.m_Origin) { m_RiskField.Recenter(Origin); m_HeatDirty = true; }
		if(Threatened && !HadThreat) { m_RiskField.Invalidate(); m_HeatDirty = true; }
		if(!Threatened && HadThreat) { m_RiskField.ClearDynamic(); m_HeatDirty = true; }
		m_RiskField.m_Active = true;
		const auto Sample = [&](int Index) {
			const vec2 At = m_RiskField.Position(Index);
			const bool InMap = At.x >= 0 && At.y >= 0 && At.x < Collision()->GetWidth() * 32 && At.y < Collision()->GetHeight() * 32;
			const bool Known = m_RiskField.m_aKnown[Index];
			const bool Open = Known ? m_RiskField.m_aOpen[Index] : InMap && !Collision()->TestBox(At, vec2(28, 28));
			const bool Hazard = Known ? m_RiskField.m_aHazard[Index] : Open && CNullThreat::Deadly(Collision(), At);
			const float Risk = Hazard ? 1.0f : Open && Threatened ? m_InteractionThreat.Exposure(At) : 0;
			m_HeatDirty |= !Known || m_RiskField.Freshness(Index) < 1 || std::abs(Risk - m_RiskField.m_aRisk[Index]) > 0.001f;
			m_RiskField.Set(Index, Risk, Open, Hazard, Tick);
		};
		// Tile-aligned samples fit one-tile passages; unknown data is explicit.
		const int Center = Field::WIDTH / 2;
		for(int Y = Center - 1; Y <= Center + 1; ++Y)
			for(int X = Center - 1; X <= Center + 1; ++X)
				Sample(Y * Field::WIDTH + X);
		for(int i = 0; i < 12; ++i)
		{
			Sample(m_RiskCursor);
			m_RiskCursor = (m_RiskCursor + 1) % Field::COUNT;
		}
	}
	if(DrawRisk && m_HeatDirty && (Tick < m_LastHeatTick || Tick - m_LastHeatTick >= 3))
	{
		BuildHeatmap();
		m_HeatDirty = false;
		m_LastHeatTick = Tick;
	}
	if(!DrawRisk) { m_vHeatTiles.clear(); m_vHeatContours.clear(); }

	if(NetworkUnreliable() || (!g_Config.m_NullHandsOffSaveFriends && (!g_Config.m_NullHandsOffRescueFriends || !m_Rescuing)) || pOwn->m_FreezeTime > 0 || pOwn->Core()->m_DeepFrozen || pOwn->Core()->m_LiveFrozen ||
		!pOwn->Core()->m_aWeapons[WEAPON_LASER].m_Got || pOwn->Core()->m_aWeapons[WEAPON_LASER].m_Ammo == 0)
	{
		m_FriendTarget = -1;
		m_FriendAttempt = -1;
		return;
	}
	const auto Eligible = [&](int Id) {
		if(Id < 0 || Id >= MAX_CLIENTS || !m_aMarked[Id] || (m_Rescuing && Id != m_RescueTarget) || !GameClient()->m_Snap.m_aCharacters[Id].m_Active)
			return false;
		auto *pTee = GameClient()->m_PredictedWorld.GetCharacterById(Id);
		return pTee && distance(Pos, pTee->m_Pos) < 900 && CNullAimbot::ShouldRescue(pTee, Collision());
	};
	int Target = Eligible(m_FriendTarget) ? m_FriendTarget : -1;
	if(Target < 0)
	{
		// Failed geometry searches are throttled too. Rotate after a failure
		// so an unreachable nearby friend cannot starve every other friend.
		if(m_FriendTarget < 0 && m_FriendAttempt >= 0 && Tick >= m_FriendTick && Tick - m_FriendTick < 3)
			return;
		for(int Offset = 1; Offset <= MAX_CLIENTS; ++Offset)
		{
			const int Id = (std::max(-1, m_FriendAttempt) + Offset) % MAX_CLIENTS;
			if(Eligible(Id)) { Target = Id; break; }
		}
	}
	if(Target < 0) { m_FriendTarget = m_FriendAttempt = -1; return; }
	const vec2 To = GameClient()->m_PredictedWorld.GetCharacterById(Target)->m_Pos;
	if(Target == m_FriendAttempt && Tick >= m_FriendTick && Tick - m_FriendTick < 3 && distance(Pos, m_FriendFrom) < 8 && distance(To, m_FriendTo) < 8)
		return;
	m_FriendTarget = -1;
	m_FriendAttempt = Target;
	m_FriendTick = Tick;
	m_FriendFrom = Pos;
	m_FriendTo = To;
	if(CNullAimbot::RescueLaserAim(GameClient()->m_PredictedWorld, Collision(), Self, Target, &m_FriendAim))
		m_FriendTarget = Target;
}

void CFlyMode::UpdateRescue()
{
	const bool WasRescuing = m_Rescuing;
	const int Previous = m_RescueTarget;
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Self);
	const auto *pCurrent = GameClient()->m_PredictedWorld.GetCharacterById(m_RescueTarget);
	if(pCurrent && !null_rescue::NeedsHelp(pCurrent, Collision(), true))
		++m_RescueClearTicks;
	else
		m_RescueClearTicks = 0;
	const auto Eligible = [&](int Id) {
		return Id >= 0 && Id < MAX_CLIENTS && Id != Self && m_aMarked[Id] &&
			GameClient()->m_Snap.m_aCharacters[Id].m_Active &&
			(null_rescue::NeedsHelp(GameClient()->m_PredictedWorld.GetCharacterById(Id), Collision(), Id == m_RescueTarget) ||
			 (Id == m_RescueTarget && m_RescueClearTicks < 4 && pCurrent && !pCurrent->Core()->m_DeepFrozen && !pCurrent->Core()->m_LiveFrozen));
	};
	const bool AllowRescue = null_hands_off::AllowAutoRescue(g_Config.m_NullHandsOffRescueFriends != 0, m_UserTravelOverride);
	if(!AllowRescue || !pOwn || (!g_Config.m_NullHandsOffRescuePriority && m_Attack >= 0))
		m_RescueTarget = -1;
	else if(!Eligible(m_RescueTarget) ||
		distance(pOwn->m_Pos, GameClient()->m_PredictedWorld.GetCharacterById(m_RescueTarget)->m_Pos) > 1500.0f)
	{
		m_RescueTarget = -1;
		if(Tick < m_RescueCheck || Tick - m_RescueCheck >= 5)
		{
			m_RescueCheck = Tick;
			// Prefer the closest eligible frozen friend within practical range (1400 px)
			// instead of blindly running across the entire map in crowded servers.
			int BestId = -1;
			float BestDist = 1400.0f;
			for(int Offset = 0; Offset < MAX_CLIENTS; ++Offset)
			{
				const int Id = (m_RescueCursor + Offset) % MAX_CLIENTS;
				if(!Eligible(Id))
					continue;
				const auto *pCand = GameClient()->m_PredictedWorld.GetCharacterById(Id);
				if(!pCand)
					continue;
				const float Gap = distance(pOwn->m_Pos, pCand->m_Pos);
				if(Gap < BestDist)
				{
					BestDist = Gap;
					BestId = Id;
				}
			}
			if(BestId >= 0)
			{
				if(!m_pRescueSim) m_pRescueSim = std::make_unique<CNullSim>();
				m_RescueCursor = (BestId + 1) % MAX_CLIENTS;
				if(m_pRescueSim->Snapshot(GameClient(), BestId))
				{
					m_pRescueSim->Prune(0, 0, 0);
					if(null_rescue::NeedsExtraction(*m_pRescueSim)) m_RescueTarget = BestId;
				}
			}
		}
	}
	if(m_RescueTarget >= 0 && pOwn)
	{
		const vec2 At = GameClient()->m_PredictedWorld.GetCharacterById(m_RescueTarget)->m_Pos;
		if(Previous != m_RescueTarget || distance(At, m_RescuePoint) > (float)pOwn->GetTuning(pOwn->GetOverriddenTuneZone())->m_HookLength - 24 ||
			Collision()->IntersectLine(m_RescuePoint, At, nullptr, nullptr) ||
			!CFlyPath::SegmentSafe(Collision(), m_RescuePoint, m_RescuePoint, true, true) ||
			m_InteractionThreat.Exposure(m_RescuePoint) >= 0.72f)
		{
			m_RescueFrom = At;
			float Best = std::numeric_limits<float>::max();
			const float Reach = pOwn->GetTuning(pOwn->GetOverriddenTuneZone())->m_HookLength;
			for(float Radius : {60.0f, 112.0f, 180.0f, 260.0f})
				for(int Angle = 0; Angle < 16; ++Angle)
				{
					const float A = Angle * 2 * pi / 16;
					const vec2 Spot = At + direction(A) * Radius;
					if(Radius >= Reach - 24 || !CFlyPath::SegmentSafe(Collision(), Spot, Spot, true, true) ||
						Collision()->IntersectLine(Spot, At, nullptr, nullptr)) continue;
					const float Exposure = m_InteractionThreat.Exposure(Spot);
					// Do not suicide into a crowded enemy cluster camping on top of the frozen friend.
					if(Exposure >= 0.72f)
						continue;
					const float Score = distance(pOwn->m_Pos, Spot) + Radius * 0.15f +
						Exposure * 240.0f + std::max(0.0f, Spot.y - At.y) * 0.3f;
					if(Score < Best) { Best = Score; m_RescuePoint = Spot; }
				}
			if(Best == std::numeric_limits<float>::max()) m_RescueTarget = -1;
		}
	}
	m_Rescuing = null_rescue::TakePriority(AllowRescue,
		g_Config.m_NullHandsOffRescuePriority, m_Attack >= 0, m_RescueTarget >= 0);
	if(WasRescuing != m_Rescuing || (m_Rescuing && Previous != m_RescueTarget))
	{
		m_ManeuverTick = -1;
		m_LastThinkTick = -1;
	}
}

void CFlyMode::DriveRescue(CNetObj_PlayerInput *pInput)
{
	if(!m_Rescuing || NetworkUnreliable() || m_RetreatActive) return;
	const int Self = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Self);
	auto *pFriend = GameClient()->m_PredictedWorld.GetCharacterById(m_RescueTarget);
	if(!pOwn || !null_rescue::NeedsHelp(pFriend, Collision(), true) || null_rescue::Frozen(pOwn) || !pOwn->CanCollide(m_RescueTarget)) return;
	const vec2 Delta = pFriend->m_Pos - pOwn->m_Pos;
	const float Gap = length(Delta);
	const float Reach = pOwn->GetTuning(pOwn->GetOverriddenTuneZone())->m_HookLength;
	if(Gap < 0.001f || Gap >= Reach) return;
	if(!m_pRescueSim) m_pRescueSim = std::make_unique<CNullSim>();
	// Think prepares the rescue branch before movement pruning. No second live
	// snapshot or full-world rewind is needed here.
	if(!m_pRescueSim) return;

	const auto Aim = [&](CNetObj_PlayerInput &Input) {
		Input.m_TargetX = round_to_int(Delta.x / Gap * 1000);
		Input.m_TargetY = round_to_int(Delta.y / Gap * 1000);
	};
	const CNetObj_PlayerInput Base = *pInput;
	CNetObj_PlayerInput BestInput = Base;
	const int Age = Client()->PredGameTick(g_Config.m_ClDummy) - m_ManeuverTick;
	const auto Motion = [&](int Step) {
		return m_ManeuverTick >= 0 && Age >= 0 && Age + Step < m_Planner.PlanTicks() ? m_Planner.PlanInput(Base, Age + Step) : Base;
	};
	float Best = null_rescue::EvaluateMotion(*m_pRescueSim, m_RescueTarget, m_RescuePoint, Base, Motion);
	const bool HookingFriend = pOwn->Core()->m_HookState == HOOK_GRABBED && pOwn->Core()->HookedPlayer() == m_RescueTarget;
	const auto Consider = [&](CNetObj_PlayerInput Input, bool ReleaseFirst = false) {
		const float Score = null_rescue::EvaluateMotion(*m_pRescueSim, m_RescueTarget, m_RescuePoint, Input, Motion, 24, ReleaseFirst);
		const bool ContinuingGrip = Input.m_Hook && HookingFriend &&
			Input.m_WantedWeapon == Base.m_WantedWeapon && Input.m_Fire == Base.m_Fire;
		if(std::isfinite(Score) && (Score > Best + 1.0f || (ContinuingGrip && Score >= Best - 0.5f)))
		{
			Best = Score;
			BestInput = Input;
			if(ReleaseFirst) BestInput.m_Hook = 0;
		}
	};
	const int Hook = pOwn->Core()->m_HookState;
	if(Gap < Reach - 16 && !Collision()->IntersectLine(pOwn->m_Pos, pFriend->m_Pos, nullptr, nullptr))
	{
		auto Input = Base;
		Input.m_Hook = 1;
		if(Hook != HOOK_FLYING && Hook != HOOK_GRABBED)
			Aim(Input);
		Consider(Input);
		if(Hook == HOOK_RETRACTED || (Hook == HOOK_GRABBED && pOwn->Core()->HookedPlayer() != m_RescueTarget))
		{
			Aim(Input);
			Consider(Input, true); // Simulate the release and the following throw together.
		}
	}
	if(Gap < 63 && pOwn->GetWeaponGot(WEAPON_HAMMER) &&
		!Collision()->IntersectLine(pOwn->m_Pos, pFriend->m_Pos, nullptr, nullptr) &&
		(!Base.m_Hook || Hook == HOOK_GRABBED))
	{
		auto Input = Base;
		Input.m_WantedWeapon = WEAPON_HAMMER + 1;
		Aim(Input);
		if(pOwn->GetActiveWeapon() == WEAPON_HAMMER && pOwn->GetReloadTimer() == 0)
			Input.m_Fire = ((Input.m_Fire + 3) & ~1) & INPUT_STATE_MASK;
		Consider(Input);
		// Switching has no physical benefit this tick, but prepares a validated swing.
		if(BestInput.m_WantedWeapon == Base.m_WantedWeapon && pOwn->GetActiveWeapon() != WEAPON_HAMMER)
		{
			Input.m_Fire = ((Base.m_Fire + 3) & ~1) & INPUT_STATE_MASK;
			const float Score = null_rescue::EvaluateMotion(*m_pRescueSim, m_RescueTarget, m_RescuePoint, Input, Motion);
			if(std::isfinite(Score) && Score > Best + 1) BestInput.m_WantedWeapon = WEAPON_HAMMER + 1;
		}
	}
	if(BestInput.m_Hook != Base.m_Hook || (BestInput.m_Hook && Hook == HOOK_IDLE && (BestInput.m_TargetX != Base.m_TargetX || BestInput.m_TargetY != Base.m_TargetY)))
		m_ManeuverTick = -1; // A rescued-player grip supersedes the old terrain-hook schedule.
	*pInput = BestInput;
}

void CFlyMode::BuildHeatmap()
{
	using Field = null_hands_off::CRiskField;
	m_vHeatTiles.clear();
	m_vHeatContours.clear();
	m_HeatCoverage = 0;
	if(!m_RiskField.m_Active) return;
	constexpr int Stride = Field::WIDTH + 1;
	std::array<Field::CDisplaySample, Stride * Stride> Samples;
	const vec2 Base = m_RiskField.m_Origin - vec2(16, 16);
	const auto Visible = [&](vec2 From, vec2 To) {
		return To.x >= 0 && To.y >= 0 && To.x < Collision()->GetWidth() * 32 && To.y < Collision()->GetHeight() * 32 &&
			!CNullThreat::Deadly(Collision(), To) && !Collision()->CheckPoint(To) &&
			CFlyPath::SegmentSafe(Collision(), From, To, true, false);
	};
	for(int Y = 0; Y < Stride; ++Y)
		for(int X = 0; X < Stride; ++X)
		{
			const vec2 At = Base + vec2(X, Y) * 32.0f;
			if(!Collision()->CheckPoint(At) && !CNullThreat::Deadly(Collision(), At))
				Samples[Y * Stride + X] = m_RiskField.Display(At, [&](vec2 Node) { return Visible(At, Node); });
		}
	int OpenTiles = 0;
	for(int Y = 0; Y < Field::WIDTH; ++Y)
		for(int X = 0; X < Field::WIDTH; ++X)
		{
			const vec2 At = Base + vec2(X, Y) * 32.0f;
			const vec2 Center = At + vec2(16, 16);
			if(Center.x < 0 || Center.y < 0 || Center.x >= Collision()->GetWidth() * 32 || Center.y >= Collision()->GetHeight() * 32 || Collision()->CheckPoint(Center)) continue;
			CHeatTile Tile;
			Tile.m_Pos = At;
			Tile.m_Hazard = CNullThreat::Deadly(Collision(), Center);
			const vec2 Corners[] = {At, At + vec2(32, 0), At + vec2(32, 32), At + vec2(0, 32)};
			const int Indices[] = {Y * Stride + X, Y * Stride + X + 1, (Y + 1) * Stride + X + 1, (Y + 1) * Stride + X};
			for(int I = 0; I < 4; ++I)
			{
				Tile.m_aRisk[I] = Samples[Indices[I]].m_Risk;
				Tile.m_aCoverage[I] = Samples[Indices[I]].m_Coverage;
			}
			if(Tile.m_Hazard)
			{
				const vec2 Directions[] = {vec2(0, -32), vec2(32, 0), vec2(0, 32), vec2(-32, 0)};
				for(int I = 0; I < 4; ++I)
					if(!CNullThreat::Deadly(Collision(), Center + Directions[I]))
						m_vHeatContours.push_back({Corners[I], Corners[(I + 1) % 4], -1});
			}
			else
			{
				++OpenTiles;
				float Coverage = 0;
				for(float Value : Tile.m_aCoverage) Coverage += Value * 0.25f;
				m_HeatCoverage += Coverage;
				m_vHeatTiles.push_back(Tile);
				if(Coverage >= 0.6f)
					for(float Level : {0.35f, 0.7f})
					{
						vec2 Crossings[4]; int Count = 0;
						for(int I = 0; I < 4; ++I)
						{
							const int J = (I + 1) % 4;
							const float A = Tile.m_aRisk[I], B = Tile.m_aRisk[J];
							if((A < Level) != (B < Level)) Crossings[Count++] = mix(Corners[I], Corners[J], (Level - A) / (B - A));
						}
						for(int I = 0; I + 1 < Count; I += 2) m_vHeatContours.push_back({Crossings[I], Crossings[I + 1], Level});
					}
			}
		}
	if(OpenTiles) m_HeatCoverage /= OpenTiles;
}

void CFlyMode::AssistFriend(CNetObj_PlayerInput *pInput)
{
	if(!m_WasHandsOff || NetworkUnreliable() || (!g_Config.m_NullHandsOffSaveFriends && !m_Rescuing) || m_FriendTarget < 0 || !m_aMarked[m_FriendTarget])
		return;
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(!null_rescue::LaserMayAssist(m_Rescuing, pInput->m_WantedWeapon)) return;
	const auto &Last = GameClient()->m_Controls.m_aLastData[g_Config.m_ClDummy];
	const int Released = (Last.m_Fire + (Last.m_Fire & 1)) & INPUT_STATE_MASK;
	if(pInput->m_Fire != Released)
		return; // Never redirect a combat shot which is already queued.
	const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(GameClient()->m_aLocalIds[g_Config.m_ClDummy]);
	auto *pTee = GameClient()->m_PredictedWorld.GetCharacterById(m_FriendTarget);
	if(!pOwn || !pTee || pOwn->m_FreezeTime > 0 || pOwn->Core()->m_DeepFrozen || pOwn->Core()->m_LiveFrozen ||
		Tick < m_FriendTick || Tick - m_FriendTick > 2 || distance(pOwn->m_Pos, m_FriendFrom) > 8 ||
		distance(pTee->m_Pos, m_FriendTo) > 8 || !CNullAimbot::ShouldRescue(pTee, Collision()))
		return;
	// A release/rethrow turn is part of the committed movement schedule.
	// Do not consume its aim for a friendly shot.
	if(m_Planner.TravelSequence() && m_ManeuverTick >= 0 && !pInput->m_Hook &&
		m_Planner.PlanInput(*pInput, Tick - m_ManeuverTick + 1).m_Hook)
		return;
	vec2 Aim = m_FriendAim;
	const int Owner = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	if(CNullAimbot::RescueLaserAim(GameClient()->m_PredictedWorld, Collision(), Owner, m_FriendTarget, &Aim, true))
		CNullAimbot::WriteRescueInput(pOwn, pInput, Aim, Tick, &m_FriendFireTick);
}

void CFlyMode::ApplyHandsOff(CNetObj_PlayerInput *pInput) const
{
	const int Flags = pInput->m_PlayerFlags & ~(PLAYERFLAG_INPUT_MANUAL | PLAYERFLAG_INPUT_ABSOLUTE);
	if(m_WasHandsOff && m_HandsOffSlot == g_Config.m_ClDummy)
		*pInput = m_HandsOffWanted;
	else
	{
		const auto &Last = GameClient()->m_Controls.m_aLastData[g_Config.m_ClDummy];
		*pInput = {};
		pInput->m_TargetX = 1;
		pInput->m_Fire = (Last.m_Fire + (Last.m_Fire & 1)) & INPUT_STATE_MASK;
		pInput->m_NextWeapon = Last.m_NextWeapon;
		pInput->m_PrevWeapon = Last.m_PrevWeapon;
	}
	pInput->m_PlayerFlags = Flags;
}

void CFlyMode::OnReset()
{
	ResetSelection();
	m_WasHandsOff = false;
	m_ManualPaused = false;
	m_TakeoverReleaseTime = 0;
	for(bool &Key : m_aTakeoverKeys)
		Key = false;
	m_Sim.Clear();
	m_HasTarget = false;
	m_HasOutput = false;
	m_Dragging = false;
	m_Held = false;
	m_LastThinkTick = -1;
	m_Error = 0.0f;
	for(bool &Key : m_aMoveKeys)
		Key = false;
}

bool CFlyMode::Engaged() const
{
	return g_Config.m_NullFlyMode != 0 || m_Held;
}

void CFlyMode::SetHeld(bool On)
{
	m_Held = On;
	// The hold flies by dragging, so the mouse moves the marker exactly as the left
	// button does. Releasing stops the drag; Think hands the tee back to the player.
	m_Dragging = On;
}

void CFlyMode::OnMapLoad()
{
	// The route cache describes the terrain of one particular map.
	ResetSelection();
	m_ManualPaused = false;
	m_TakeoverReleaseTime = 0;
	for(bool &Key : m_aTakeoverKeys)
		Key = false;
	m_Path.Reset();
	m_HasPath = false;
	m_HasTarget = false;
}

bool CFlyMode::OnInput(const IInput::CEvent &Event)
{
	const auto TakeoverKeyIndex = [](int Key) -> int {
		switch(Key)
		{
		case KEY_W: return 0;
		case KEY_A: return 1;
		case KEY_S: return 2;
		case KEY_D: return 3;
		case KEY_SPACE: return 4;
		default: return -1;
		}
	};
	const int KeyIdx = TakeoverKeyIndex(Event.m_Key);
	const bool MovementKey = KeyIdx >= 0 && KeyIdx < 4;
	const bool UiBlocked = GameClient()->m_Menus.IsActive() || GameClient()->m_Chat.IsActive() || GameClient()->m_GameConsole.IsActive();
	if(OpenKrx::NullProfileActive() && g_Config.m_NullHandsOff && Client()->State() == IClient::STATE_ONLINE)
	{
		if(KeyIdx >= 0 && (Event.m_Flags & IInput::FLAG_RELEASE))
		{
			m_aTakeoverKeys[KeyIdx] = false;
			if(m_ManualPaused)
				m_TakeoverReleaseTime = time_get();
		}
		else if(KeyIdx >= 0 && (Event.m_Flags & IInput::FLAG_PRESS) && m_ManualPaused && !UiBlocked)
		{
			m_aTakeoverKeys[KeyIdx] = true;
			m_TakeoverReleaseTime = time_get();
		}
		else if(null_hands_off::ManualTakeover(g_Config.m_NullHandsOffManualTakeover, (Event.m_Flags & IInput::FLAG_PRESS) != 0, MovementKey, UiBlocked))
		{
			if(g_Config.m_NullHandsOffTakeoverMode == 0)
			{
				g_Config.m_NullHandsOff = g_Config.m_NullFlyMode = g_Config.m_NullSerialKiller = 0;
				m_ManualPaused = false;
				for(bool &Key : m_aTakeoverKeys)
					Key = false;
				m_Held = m_Dragging = m_HasOutput = m_WasHandsOff = false;
				ResetSelection(true);
				GameClient()->m_NullSerial.OnReset();
				return false; // The very same key press continues to normal controls/binds.
			}
			else if(HandsOffActive())
			{
				m_ManualPaused = true;
				m_TakeoverReleaseTime = time_get();
				if(KeyIdx >= 0)
					m_aTakeoverKeys[KeyIdx] = true;
				m_HandsOffSlot = g_Config.m_ClDummy;
				m_Held = m_Dragging = m_HasOutput = m_WasHandsOff = false;
				ResetSelection(true);
				GameClient()->m_NullSerial.OnReset();
				return false; // The very same key press continues to normal controls/binds.
			}
		}
	}

	if(HandsOffSpecSelectable())
	{
		if((Event.m_Key == KEY_MOUSE_WHEEL_UP || Event.m_Key == KEY_MOUSE_WHEEL_DOWN) && (Event.m_Flags & IInput::FLAG_PRESS))
		{
			if(GameClient()->m_Camera.ZoomAllowed())
			{
				const float Current = GameClient()->m_Camera.m_Zooming ? GameClient()->m_Camera.m_ZoomSmoothingTarget : GameClient()->m_Camera.m_Zoom;
				const float Factor = Event.m_Key == KEY_MOUSE_WHEEL_UP ? CCamera::ZOOM_STEP : (1.0f / CCamera::ZOOM_STEP);
				GameClient()->m_Camera.SetZoom(Current * Factor, g_Config.m_ClSmoothZoomTime, true);
			}
			return true;
		}
		if(Event.m_Key == KEY_MOUSE_1 && (Event.m_Flags & IInput::FLAG_PRESS))
		{
			m_CombatEnabled = false;
			m_Attack = -1;
			m_Rescuing = false;
			m_RescueTarget = -1;
			m_UserTravelOverride = true;
			const vec2 Clicked = GameClient()->m_Camera.m_Center;
			m_Target = CFlyPath::SnapSafeGoal(Collision(), Clicked, true, AvoidTeleportsFor(Clicked));
			m_HasTarget = true;
			m_HandsOffSlot = g_Config.m_ClDummy;
			m_TargetPulseTime = LocalTime();
			m_HasPath = false;
			m_NoRoute = false;
			m_UnfreezeRunup = false;
			m_UnfreezeFailCount = 0;
			m_TravelBasin = false;
			m_EscapeFailCount = 0;
			m_LastPathTick = m_LastProgressTick = -1;
			m_Path.Clear();
			m_pPathJob.reset();
			m_ManeuverTick = -1;
			m_NavTick = -1;
			return true;
		}
		if(Event.m_Key == KEY_MOUSE_2 && (Event.m_Flags & IInput::FLAG_PRESS) && m_HasTarget)
		{
			m_HasTarget = false;
			m_HasPath = false;
			m_NoRoute = false;
			m_UnfreezeRunup = false;
			m_TravelBasin = false;
			m_Path.Clear();
			m_pPathJob.reset();
			return true;
		}
		return false;
	}

	if(HandsOffActive())
	{
		if(!Selectable())
			return false;
		if((Event.m_Key == KEY_MOUSE_WHEEL_UP || Event.m_Key == KEY_MOUSE_WHEEL_DOWN) && (Event.m_Flags & IInput::FLAG_PRESS))
		{
			if(GameClient()->m_Camera.ZoomAllowed())
			{
				const float Current = GameClient()->m_Camera.m_Zooming ? GameClient()->m_Camera.m_ZoomSmoothingTarget : GameClient()->m_Camera.m_Zoom;
				const float Factor = Event.m_Key == KEY_MOUSE_WHEEL_UP ? CCamera::ZOOM_STEP : (1.0f / CCamera::ZOOM_STEP);
				GameClient()->m_Camera.SetZoom(Current * Factor, g_Config.m_ClSmoothZoomTime, true);
				m_LastCursorMove = time_get();
			}
			return true;
		}
		if(Event.m_Key == KEY_MOUSE_3)
		{
			if(Event.m_Flags & IInput::FLAG_PRESS)
			{
				m_CameraPanning = true;
				m_CameraPanTravel = 0.0f;
				m_CameraPanSpeed = 0.0f;
				m_CameraForceReturn = false;
				m_LastPanTime = time_get();
				m_LastCursorMove = m_LastPanTime;
			}
			else if(Event.m_Flags & IInput::FLAG_RELEASE)
			{
				if(m_CameraPanning && m_CameraPanTravel < 6.0f)
				{
					m_CameraForceReturn = true;
					m_CameraAway = false;
				}
				m_CameraPanning = false;
				m_CameraPanSpeed = 0.0f;
				m_LastPanTime = 0;
			}
			return true;
		}
		if(Event.m_Key != KEY_MOUSE_1 && Event.m_Key != KEY_MOUSE_2)
			return false;
		if(Event.m_Flags & IInput::FLAG_PRESS)
		{
			m_SelectButton = Event.m_Key;
			m_SelectStart = SelectionWorld();
			m_SelectStartScreen = m_Selection;
			m_BoxSelecting = false;
			m_SelectionTravel = 0;
		}
		else if((Event.m_Flags & IInput::FLAG_RELEASE) && m_SelectButton == Event.m_Key)
		{
			CompleteSelection(SelectionWorld());
			m_SelectButton = 0;
			m_BoxSelecting = false;
		}
		return true;
	}
	if(!Engaged() || GameClient()->m_Menus.IsActive() || GameClient()->m_GameConsole.IsActive())
		return false;

	const bool Pressed = (Event.m_Flags & IInput::FLAG_PRESS) != 0;
	switch(Event.m_Key)
	{
	case KEY_W: m_aMoveKeys[0] = Pressed; return true;
	case KEY_A: m_aMoveKeys[1] = Pressed; return true;
	case KEY_S: m_aMoveKeys[2] = Pressed; return true;
	case KEY_D: m_aMoveKeys[3] = Pressed; return true;
	case KEY_MOUSE_1: m_Dragging = Pressed; return true;
	default: return false;
	}
}

bool CFlyMode::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(Selectable())
	{
		if(m_CameraPanning)
		{
			const float Zoom = GameClient()->m_Camera.m_Zoom;
			const int64_t Now = time_get();
			const float Dist = std::sqrt(x * x + y * y);
			const float Dt = m_LastPanTime ? std::clamp((float)(Now - m_LastPanTime) / (float)std::max<int64_t>(1, time_freq()), 0.002f, 0.05f) : 0.016f;
			m_LastPanTime = Now;
			const float InstSpeed = Dist / Dt;
			m_CameraPanSpeed = mix(m_CameraPanSpeed, InstSpeed, 1.0f - std::exp(-Dt * 24.0f));
			const float Gain = null_hands_off::CameraPanGain(std::max(InstSpeed, m_CameraPanSpeed));
			if(!m_CameraDetached)
				m_CameraFocus = GameClient()->m_Camera.m_Center;
			m_CameraFocus -= vec2(x, y) * (Zoom * Gain);
			m_CameraDetached = true;
			m_CameraAway = true;
			m_CameraForceReturn = false;
			m_CameraPanTravel += Dist;
			m_LastCursorMove = Now;
			return true;
		}
		m_Selection.x = std::clamp(m_Selection.x + x / std::max(1, Graphics()->ScreenWidth()), 0.015f, 0.985f);
		m_Selection.y = std::clamp(m_Selection.y + y / std::max(1, Graphics()->ScreenHeight()), 0.015f, 0.985f);
		if(std::abs(x) + std::abs(y) > 0.001f)
		{
			m_LastCursorMove = time_get();
			m_CameraForceReturn = false;
		}
		if(m_SelectButton)
			m_SelectionTravel += std::sqrt(x * x + y * y);
		if(m_SelectButton && (std::abs(m_Selection.x - m_SelectStartScreen.x) * Graphics()->ScreenWidth() > 5 ||
			std::abs(m_Selection.y - m_SelectStartScreen.y) * Graphics()->ScreenHeight() > 5 || m_SelectionTravel > 5))
			m_BoxSelecting = true;
		return true;
	}
	if(!Engaged() || !m_Dragging || !m_HasTarget)
		return false;
	if(GameClient()->m_Menus.IsActive() || GameClient()->m_GameConsole.IsActive())
		return false;

	// The cursor delta is in screen pixels; the marker lives in world units, so
	// it is scaled by however much of the world is currently on screen.
	const float Zoom = GameClient()->m_Camera.m_Zoom;
	m_Target += vec2(x, y) * Zoom;
	return true;
}

void CFlyMode::CompleteSelection(vec2 At)
{
	bool Picked = false;
	int Nearest = -1;
	float Best = 28;
	const int Local = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	const int OtherLocal = GameClient()->m_aLocalIds[1 - g_Config.m_ClDummy];
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if(!null_hands_off::CanSelectTarget(i, Local, OtherLocal, g_Config.m_NullHandsOffTargetDummy != 0) ||
			!GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const vec2 Pos = GameClient()->m_aClients[i].m_RenderPos;
		if(!m_BoxSelecting)
		{
			const float Gap = distance(Pos, At);
			if(Gap < Best) { Best = Gap; Nearest = i; }
			continue;
		}
		if(!null_hands_off::Inside(Pos, m_SelectStart, At))
			continue;
		null_hands_off::Mark(m_aEnemies[i], m_aMarked[i], m_SelectButton == KEY_MOUSE_2);
		m_aContained[i] = false;
		str_copy(m_aaSelectionNames[i], GameClient()->m_aClients[i].m_aName);
		Picked = true;
	}
	if(Nearest >= 0)
	{
		null_hands_off::Mark(m_aEnemies[Nearest], m_aMarked[Nearest], m_SelectButton == KEY_MOUSE_2);
		m_aContained[Nearest] = false;
		str_copy(m_aaSelectionNames[Nearest], GameClient()->m_aClients[Nearest].m_aName);
		Picked = true;
	}
	if(Picked)
	{
		if(m_SelectButton == KEY_MOUSE_1)
		{
			m_CombatEnabled = true;
			m_HasTarget = false;
			m_Attack = Nearest;
		}
		else if(m_Attack >= 0 && !m_aEnemies[m_Attack])
			m_Attack = -1;
	}
	else if(m_SelectButton == KEY_MOUSE_1 && !m_BoxSelecting)
	{
		m_CombatEnabled = false;
		m_Attack = -1;
		m_Rescuing = false;
		m_RescueTarget = -1;
		m_UserTravelOverride = true;
		m_Target = CFlyPath::SnapSafeGoal(Collision(), At, true, AvoidTeleportsFor(At));
		m_HasTarget = true;
		m_TargetPulseTime = LocalTime();
		m_LastSelectTime = time_get();
		m_HasPath = false;
		m_NoRoute = false;
		m_UnfreezeRunup = false;
		m_UnfreezeFailCount = 0;
		m_TravelBasin = false;
		m_EscapeFailCount = 0;
		m_LastUnfreezeTryTick = -100;
		m_LastParkourTryTick = -100;
		m_LastEscapeTryTick = -100;
		if(m_Planner.ParkourPlan())
			m_Planner.DropPlan();
		m_LastPathTick = m_LastProgressTick = -1;
		m_Path.Clear();
		m_pPathJob.reset();
	}
	else if(Picked)
	{
		m_LastSelectTime = time_get();
	}
	m_ManeuverTick = -1;
	m_NavTick = -1;
}

void CFlyMode::UpdateSelectionCamera(vec2 *pCenter)
{
	const int64_t Now = time_get();
	const float Dt = m_LastCameraUpdate ? std::clamp((float)(Now - m_LastCameraUpdate) / time_freq(), 0.0f, 0.05f) : 0;
	m_LastCameraUpdate = Now;
	if(!Selectable())
	{
		m_CameraFocus = {};
		m_CameraDetached = false;
		m_CameraAway = false;
		m_CameraPanning = false;
		m_CameraForceReturn = false;
		m_LastSelectTime = 0;
		m_SelectButton = 0;
		return;
	}
	const auto Screen = Graphics()->MapScreenToWorld(pCenter->x, pCenter->y, 100, 100, 100, 0, 0, Graphics()->ScreenAspect(), GameClient()->m_Camera.m_Zoom);
	const vec2 Size = Screen.Size();
	if(!m_CameraDetached)
		m_CameraFocus = *pCenter;
	const float Idle = m_LastCursorMove ? (float)(Now - m_LastCursorMove) / time_freq() : 10;
	const float SinceSelect = m_LastSelectTime ? (float)(Now - m_LastSelectTime) / time_freq() : 10;
	// Right after clicking a destination/player, return quickly (0.22s) if the cursor stays still;
	// if the user keeps moving the mouse to look around, keep the comfortable 1.6s inspection window.
	const bool CursorMovedAfterSelect = m_LastSelectTime != 0 && m_LastCursorMove > m_LastSelectTime + time_freq() / 12;
	const bool QuickReturnAfterClick = m_LastSelectTime != 0 && !CursorMovedAfterSelect && SinceSelect > 0.22f && Idle > 0.18f;
	const vec2 Relative = GameClient()->m_LocalCharacterPos - m_CameraFocus;
	const bool TeeInside = std::abs(Relative.x) < Size.x * 0.43f && std::abs(Relative.y) < Size.y * 0.43f;
	const bool Pan = !m_CameraPanning && length(null_hands_off::AdvanceView({}, m_Selection, Size, Dt, false)) > 0.001f;
	const bool HoldingView = m_CameraPanning || m_SelectButton != 0 || Pan;
	const bool Return = m_CameraForceReturn || (!HoldingView && (QuickReturnAfterClick || Idle > 1.6f || (m_CameraAway && TeeInside)));
	if(!TeeInside)
		m_CameraAway = true;
	if(Pan && !Return)
	{
		m_CameraDetached = true;
		m_CameraEdgeHold = std::min(1.0f, m_CameraEdgeHold + Dt * 1.15f);
	}
	else
	{
		m_CameraEdgeHold = 0.0f;
	}
	if(!m_CameraPanning)
	{
		const float EdgeBoost = Return ? 1.0f : (1.0f + 1.6f * m_CameraEdgeHold * m_CameraEdgeHold);
		m_CameraFocus = null_hands_off::AdvanceCamera(m_CameraFocus, *pCenter, m_Selection, Size, Dt * EdgeBoost, Return);
	}
	if(Return)
	{
		if(distance(m_CameraFocus, *pCenter) < 1)
		{
			m_CameraFocus = *pCenter;
			m_CameraAway = false;
			m_CameraDetached = false;
			m_CameraForceReturn = false;
			m_LastSelectTime = 0;
		}
	}
	const vec2 Desired = m_CameraFocus;
	const vec2 Clamped(std::clamp(Desired.x, 0.0f, Collision()->GetWidth() * 32.0f), std::clamp(Desired.y, 0.0f, Collision()->GetHeight() * 32.0f));
	m_CameraFocus = Clamped;
	*pCenter = Clamped;
}

void CFlyMode::UpdatePath(vec2 Pos, float HookReach, vec2 Goal)
{
	if(m_pPathJob && m_pPathJob->State() == IJob::STATE_DONE)
	{
		bool CanAdopt = m_pPathJob->m_Found && distance(m_pPathJob->m_Goal, Goal) < 8.0f;
		if(CanAdopt)
		{
			m_pPathJob->m_Path.Anchor(Pos, Collision());
			const vec2 Entry = m_pPathJob->m_Path.FurthestVisible(Collision(), Pos, Pos, 176.0f, true, true, HookReach);
			CanAdopt = distance(Pos, Entry) > 1.0f || distance(Pos, Goal) < 24.0f ||
				m_pPathJob->m_Path.UnfreezeJumpAhead(Pos, nullptr);
		}
		if(CanAdopt)
		{
			m_Path = std::move(m_pPathJob->m_Path);
			m_RouteStage = 0;
			m_PrecisionTravel = false;
			m_UnfreezeRunup = false;
			m_UnfreezeFailCount = 0;
			m_TravelBasin = false;
			m_EscapeFailCount = 0;
			m_Path.Anchor(Pos, Collision());
			m_HasPath = true;
			m_PathGoal = m_pPathJob->m_Goal;
			m_LastProgressTick = -1;
			m_ManeuverTick = -1;
			m_LastPathTick = Client()->PredGameTick(g_Config.m_ClDummy);
		}
		m_pPathJob.reset();
	}
	// The point the controller is asked to hold. Everything below only ever
	// changes this one value, and when the marker is in plain sight it *is* the
	// marker, so with nothing in the way the tee flies exactly as it did before
	// there was a pathfinder at all.
	m_Waypoint = Goal;
	const bool HandsOff = m_WasHandsOff;
	const bool AvoidFreeze = HandsOff || g_Config.m_NullFlyModePathAvoidFreeze != 0;
	const bool AvoidTele = HandsOff && AvoidTeleportsFor(Goal);
	const bool AllowUnfreezeJump = HandsOff && g_Config.m_NullHandsOffUnfreezeJump != 0;
	if(!HandsOff && !g_Config.m_NullFlyModePathfinder)
	{
		m_HasPath = false;
		m_Path.Clear();
		return;
	}

	const float TargetDistance = distance(Pos, Goal);
	const CFlyPath::CSwitchState LiveSwitches = HandsOff ? CurrentSwitchState() : CFlyPath::CSwitchState{};
	bool DoorStateChanged = false;
	if(HandsOff && m_HasPath && LiveSwitches.m_HasSwitchers && m_Path.SwitchState() != LiveSwitches)
	{
		// Keep FurthestVisible/SegmentSafe synced with newly opened/closed laser doors;
		// only force immediate replan if a previously open door re-closed on us.
		for(int i = 1; i < 256; ++i)
			if(LiveSwitches.m_aActive[i] && !m_Path.SwitchState().m_aActive[i])
				DoorStateChanged = true;
		m_Path.SetSwitchState(LiveSwitches);
	}
	// With an existing far route this result is never consumed. Do not walk a
	// world-unit collision ray all the way to a remote goal every tick.
	const bool CheckDirect = !m_HasPath || TargetDistance < (HandsOff ? 48.0f : FINAL_APPROACH_DISTANCE);
	const bool NeedsFootholds = HandsOff && Goal.y < Pos.y - 64.0f;
	const bool DirectSafe = CheckDirect && !NeedsFootholds && CFlyPath::SegmentSafe(Collision(), Pos, Goal, AvoidFreeze, HandsOff, AvoidTele, LiveSwitches.m_HasSwitchers ? &LiveSwitches : nullptr) &&
		(!HandsOff || CFlyPath::SupportedSpan(Collision(), Pos, Goal, HookReach));

	// A route is only dropped on the final approach, never just because the line
	// to the marker happened to open up for a moment.
	//
	// Clearing it the instant anything came into view was the cause of the
	// stopping and doubling back: as the tee moves, that line flickers in and out
	// of existence, and every flicker swapped the objective between "make
	// progress along the route" and "get to the marker and stop". Two different
	// goals, alternating several times a second.
	const bool DirectGate = HandsOff && !m_HasPath && DirectSafe && TargetDistance >= 48.0f &&
		m_Path.Steering(Collision(), Pos, Goal).m_HasGate;
	if(DirectSafe && !DirectGate && TargetDistance < (HandsOff && m_HasPath ? (m_PrecisionTravel ? 28.0f : 48.0f) : FINAL_APPROACH_DISTANCE))
	{
		m_HasPath = false;
		m_NoRoute = false;
		m_Path.Clear();
		return;
	}

	// Nothing in the way and nothing already planned: no reason to search.
	if(DirectSafe && !m_HasPath && !HandsOff)
		return;

	// How far the tee currently is from the route it is meant to be on.
	float Lateral = 0.0f;
	if(m_HasPath)
	{
		// Re-anchor from where the tee actually is, before any candidate is
		// simulated, so every candidate is measured against the same stretch.
		m_Path.Anchor(Pos, HandsOff ? Collision() : nullptr);
	}
	const float Progress = !m_HasPath ? 0.0f :
		(HandsOff ? m_Path.FollowProgress(Pos, &Lateral, Collision()) : m_Path.Progress(Pos, &Lateral));

	// A route is a commitment, not a mirror.
	//
	// It used to be recomputed on a timer, always starting from wherever the tee
	// happened to be - which closes a loop: the tee sags a little, the next route
	// is drawn from the lower position, the tee follows it down, and the route
	// sags again. Within a few seconds the whole plan has slid to the floor, and
	// nothing about it was ever a decision. Now it is only redrawn when it has
	// actually stopped describing the situation.
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(HandsOff)
	{
		const float Remaining = m_HasPath ? -Progress : distance(Pos, Goal);
		if(m_LastProgressTick == -1 || Remaining < m_BestDistance - 12.0f)
		{
			m_BestDistance = Remaining;
			m_LastProgressTick = Tick;
		}
	}
	const bool ActiveBasin = HandsOff &&
		((m_UnfreezeRunup && Tick >= m_UnfreezeRunupStartTick && Tick - m_UnfreezeRunupStartTick <= 95) ||
		 (m_TravelBasin && Tick >= m_TravelBasinStartTick && Tick - m_TravelBasinStartTick <= 95));
	const bool Stalled = HandsOff && !ActiveBasin && m_LastProgressTick >= 0 && Tick - m_LastProgressTick >= 55;
	const bool GoalMoved = distance(m_PathGoal, Goal) > 64.0f;
	const bool LostRoute = HandsOff && !ActiveBasin && m_HasPath && (m_NoRoute || Lateral > 96.0f || m_UnsafePlanTicks >= 8);
	const bool Strayed = !ActiveBasin && m_HasPath && Lateral > PATH_ABANDON_DISTANCE;
	const bool TooOld = !HandsOff && Tick - m_LastPathTick >= g_Config.m_NullFlyModePathInterval * 20;
	const bool MayReplan = !HandsOff || m_LastPathTick == -1 || DoorStateChanged || Tick - m_LastPathTick >= (LostRoute ? 8 : 25);
	if(!m_pPathJob && MayReplan && (GoalMoved || LostRoute || Strayed || TooOld || !m_HasPath || Stalled || DoorStateChanged))
	{
		const bool RetryMissingRoute = HandsOff && (!m_HasPath || LostRoute) && m_LastPathTick >= 0 && !GoalMoved;
		const int InitialBudget = TargetDistance > 900.0f ? 60000 : 24000;
		const int NodeBudget = HandsOff ?
			std::min(g_Config.m_NullFlyModePathNodes, RetryMissingRoute ? 72000 : InitialBudget) :
			g_Config.m_NullFlyModePathNodes;
		m_LastPathTick = Tick;
		m_PathGoal = Goal;
		if(HandsOff)
		{
			m_pPathJob = std::make_shared<CFlyPathJob>(*Collision(), Pos, Goal, NodeBudget, HookReach, AvoidTele, AllowUnfreezeJump, LiveSwitches);
			Engine()->AddJob(m_pPathJob);
		}
		else
		{
			m_HasPath = m_Path.Compute(Collision(), Pos, Goal, NodeBudget, AvoidFreeze);
			if(m_HasPath)
				m_Path.Anchor(Pos);
		}
	}

	m_NoRoute = HandsOff && !m_HasPath && !DirectSafe;
	if(m_HasPath)
	{
		const bool PreviousPrecision = m_PrecisionTravel;
		CFlyPath::CUnfreezeJump NextJump;
		const bool JumpAhead = AllowUnfreezeJump && m_Path.UnfreezeJumpAhead(Pos, &NextJump);
		// Keep PrecisionTravel active through narrow freeze corridors ON THE WAY to an
		// unfreeze jump (fixes grazing 1-tile freeze gaps before reaching EntryPos!).
		// Only hand off from PrecisionTravel once close to EntryPos with a clear safe line.
		const bool JumpLaunchZone = JumpAhead && distance(Pos, NextJump.m_EntryPos) <= 96.0f &&
			CFlyPath::SegmentSafe(Collision(), Pos, NextJump.m_EntryPos, true, true, AvoidTele);
		m_PrecisionTravel = HandsOff && !JumpLaunchZone && m_Path.PrecisionTravel(Collision(), Pos, m_Sim.Char()->Core()->m_Vel, PreviousPrecision, &m_RouteStage);
		if(PreviousPrecision != m_PrecisionTravel)
			m_ManeuverTick = -1;
		m_Waypoint = m_PrecisionTravel ? m_Path.StageTarget(Collision(), Pos, &m_RouteStage) :
			m_Path.FurthestVisible(Collision(), Pos, HandsOff ? Pos : Goal, HandsOff ? 176.0f : MAX_SHORTCUT, AvoidFreeze, HandsOff, HandsOff ? HookReach : 0.0f);
		m_NoRoute = HandsOff && distance(Pos, m_Waypoint) < 1.0f && !JumpAhead;
		if(HandsOff && !m_PrecisionTravel && !m_NoRoute)
		{
			const auto Guide = m_Path.Steering(Collision(), Pos, m_Waypoint);
			const vec2 Relative = Pos - Guide.m_Gate;
			const vec2 Across(-Guide.m_GateAxis.y, Guide.m_GateAxis.x);
			const float Along = dot(Relative, Guide.m_GateAxis);
			if(Guide.m_Rejoin)
				m_Waypoint = Guide.m_Entry;
			else if(Guide.m_HasGate && Along < -8.0f && Along > -112.0f &&
				std::abs(dot(Relative, Across)) > 8.0f &&
				dot(m_Waypoint - Guide.m_Gate, Guide.m_GateAxis) > 12.0f &&
				CFlyPath::SegmentSafe(Collision(), Pos, Guide.m_Gate, AvoidFreeze, true, AvoidTele))
				m_Waypoint = Guide.m_Gate;
		}
	}
	else if(m_NoRoute)
		m_Waypoint = Pos;
}

void CFlyMode::MoveTarget()
{
	if(!m_HasTarget)
		return;

	vec2 Move = vec2(0.0f, 0.0f);
	if(m_aMoveKeys[0])
		Move.y -= 1.0f;
	if(m_aMoveKeys[2])
		Move.y += 1.0f;
	if(m_aMoveKeys[1])
		Move.x -= 1.0f;
	if(m_aMoveKeys[3])
		Move.x += 1.0f;

	if(Move == vec2(0.0f, 0.0f))
		return;

	// Frame rate independent, and diagonals do not travel faster than straights.
	m_Target += normalize(Move) * (float)g_Config.m_NullFlyModeSpeed * Client()->RenderFrameTime();
}

int CFlyMode::CheckCommittedPlan(CNullSim *pSim, const CNetObj_PlayerInput &Input, int Tick, int MinimumTicks)
{
	const int Age = Tick - m_ManeuverTick;
	const int Remaining = m_Planner.PlanTicks() - Age;
	if(!m_WasHandsOff || !m_HasOutput || m_ManeuverTick < 0 || Age < 0 || !m_Planner.WonSafe())
		return -1;
	if(m_Planner.UnfreezePlan())
	{
		if(Remaining <= 0)
			return -1;
		const auto Planned = m_Planner.PlanInput(Input, Age);
		if(Planned.m_Direction != Input.m_Direction || Planned.m_Jump != Input.m_Jump || Planned.m_Hook != Input.m_Hook ||
			((Input.m_Hook || Input.m_WantedWeapon > 0 || (Input.m_Fire & 1)) && (Planned.m_TargetX != Input.m_TargetX || Planned.m_TargetY != Input.m_TargetY)))
			return -1;
		return m_Planner.PlanSurvivesUnfreeze(pSim, Input, Age, Remaining) ? std::max(Remaining, MinimumTicks) : -1;
	}
	if(Remaining < std::max(6, MinimumTicks))
		return -1;
	const auto Planned = m_Planner.PlanInput(Input, Age);
	if(Planned.m_Direction != Input.m_Direction || Planned.m_Jump != Input.m_Jump || Planned.m_Hook != Input.m_Hook ||
		((Input.m_Hook || Input.m_WantedWeapon > 0 || (Input.m_Fire & 1)) && (Planned.m_TargetX != Input.m_TargetX || Planned.m_TargetY != Input.m_TargetY)))
		return -1;
	return m_Planner.PlanSurvives(pSim, Input, Age, Remaining, true) ? Remaining : -1;
}

void CFlyMode::Think()
{
	m_HasOutput = false;

	if((!Engaged() && !m_WasHandsOff) || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_FLY) || !GameClient()->m_NullAuth.ModuleReady())
	{
		m_HasTarget = false;
		return;
	}

	// Layer 3+4: 0 past the fly gate on a real armed session; non-zero and poison-feeding if it
	// is patched to fly unarmed, so the taken-over aim in Apply() (a different function) drifts.
	GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_FLY));
	// Decoy: a per-feature "unlock" bool nothing sets - flipping it unlocks nothing and primes the
	// poison on an unarmed session. Spreads the honeypot into this file too.
	static volatile bool s_FlyUnlocked = false;
	GameClient()->m_NullAuth.DecoyTrip(s_FlyUnlocked);
	if(Client()->State() != IClient::STATE_ONLINE)
		return;

	CGameClient *pClient = GameClient();
	if(!pClient->Predict() || pClient->m_Snap.m_SpecInfo.m_Active)
		return;

	const int Dummy = m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy;
	const int ClientId = pClient->m_aLocalIds[Dummy];
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return;
	if(!pClient->m_Snap.m_aCharacters[ClientId].m_Active)
		return;

	// Fast idle short-circuit BEFORE expensive CGameWorld snapshot/prune when resting at target!
	if(m_WasHandsOff && m_HasTarget && !m_RetreatActive && !m_Rescuing && !NetworkUnreliable() && !m_Planner.UnfreezePlan() && !m_Planner.ParkourPlan())
	{
		if(CCharacter *pLive = pClient->m_PredictedWorld.GetCharacterById(ClientId))
		{
			const float LiveError = distance(pLive->m_Pos, m_Target);
			if(pLive->IsGrounded() && length(pLive->Core()->m_Vel) < 0.75f && LiveError < 24.0f)
			{
				m_Error = LiveError;
				m_Output = m_HandsOffWanted;
				const int Tick = Client()->PredGameTick(Dummy);
				if(m_NextIdleLook < 0)
				{
					m_Look = vec2(m_Output.m_TargetX, m_Output.m_TargetY);
					m_IdleLook = m_Look;
					m_NextIdleLook = Tick + 250 + (int)random_float(600.0f);
				}
				if(g_Config.m_NullHandsOffIdleLook)
				{
					if(Tick >= m_NextIdleLook)
					{
						const float Turn = random_float() < 0.12f ? pi : random_float(-0.3f, 0.3f);
						m_IdleLook = direction(angle(m_Look) + Turn) * 120.0f;
						m_NextIdleLook = Tick + 250 + (int)random_float(600.0f);
					}
					m_Look = mix(m_Look, m_IdleLook, 0.08f);
				}
				m_Output.m_TargetX = round_to_int(m_Look.x);
				m_Output.m_TargetY = round_to_int(m_Look.y);
				m_HasOutput = true;
				m_vManeuverPreview.clear();
				return;
			}
		}
	}

	if(!m_Sim.Snapshot(pClient, ClientId))
		return;

	// Keep imminent combat motion in the autonomous rollout, while ordinary Fly
	// continues to solve its marker against terrain.
	bool PrepareRescue = false;
	if(m_WasHandsOff)
		m_Sim.SetAdversarial(CNullSim::ADVERSARY_COMMITTED);
	if(m_Rescuing)
	{
		const auto *pFriend = pClient->m_PredictedWorld.GetCharacterById(m_RescueTarget);
		auto *pOwn = m_Sim.Char();
		if(pOwn && pFriend)
		{
			const float Gap = distance(pOwn->m_Pos, pFriend->m_Pos);
			PrepareRescue = Gap < (float)pOwn->GetTuning(pOwn->GetOverriddenTuneZone())->m_HookLength;
			if(PrepareRescue)
			{
				if(!m_pRescueSim) m_pRescueSim = std::make_unique<CNullSim>();
				// Branch once before pruning: rescue retains its relevant map entities
				// without making every movement candidate simulate a larger world.
				m_pRescueSim->SeedFrom(m_Sim);
				m_pRescueSim->Prune(600, 800, std::max(600.0f, Gap + 32), m_RescueTarget);
				m_pRescueSim->EnableWeaponPrediction();
			}
		}
	}
	m_Sim.Prune((float)g_Config.m_NullFlyModeSimRadius, m_WasHandsOff ? 800.0f : 0.0f,
		m_WasHandsOff ? 480.0f : 0.0f, PrepareRescue ? m_RescueTarget : -1);
	if(!m_Sim.Alive())
		return;

	CCharacter *pChar = m_Sim.Char();
	const vec2 Pos = pChar->m_Pos;
	if(!m_HasTarget)
	{
		// Park it where the tee already is, so switching the mode on does not
		// yank anyone anywhere.
		m_Target = Pos;
		m_HasTarget = true;
	}
	const float HookLength = pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength;
	const vec2 NavigationTarget = NetworkUnreliable() ? Pos : m_RetreatActive ? m_RetreatTarget : m_Rescuing ? m_RescuePoint : m_Target;
	const bool AvoidTele = m_WasHandsOff && AvoidTeleportsFor(NavigationTarget) &&
		!CFlyPath::IsTeleportIn(Collision(), Collision()->GetPureMapIndex(Pos));
	m_Sim.RejectTeleports(AvoidTele);
	m_Error = distance(Pos, NavigationTarget);
	UpdatePath(Pos, HookLength, NavigationTarget);

	CFlyPath::CUnfreezeJump UnfreezeJump;
	const bool UnfreezeAhead = m_WasHandsOff && g_Config.m_NullHandsOffUnfreezeJump && !m_RetreatActive &&
		!NetworkUnreliable() && m_HasPath && m_Path.UnfreezeJumpAhead(Pos, &UnfreezeJump);
	if(!UnfreezeAhead)
	{
		m_UnfreezeRunup = false;
		m_UnfreezeFailCount = 0;
	}

	if(m_WasHandsOff && pChar->IsGrounded() && length(pChar->Core()->m_Vel) < 0.75f &&
		(m_Error < 24.0f || (m_NoRoute && !UnfreezeAhead)))
	{
		m_Output = m_HandsOffWanted;
		if(m_NoRoute)
		{
			m_Output.m_Direction = 0;
			m_Output.m_Jump = 0;
			m_Output.m_Hook = 0;
		}
		const int Tick = Client()->PredGameTick(Dummy);
		if(m_NextIdleLook < 0)
		{
			m_Look = vec2(m_Output.m_TargetX, m_Output.m_TargetY);
			m_IdleLook = m_Look;
			m_NextIdleLook = Tick + 250 + (int)random_float(600.0f);
		}
		if(g_Config.m_NullHandsOffIdleLook)
		{
			if(Tick >= m_NextIdleLook)
			{
				const float Turn = random_float() < 0.12f ? pi : random_float(-0.3f, 0.3f);
				m_IdleLook = direction(angle(m_Look) + Turn) * 120.0f;
				m_NextIdleLook = Tick + 250 + (int)random_float(600.0f);
			}
			m_Look = mix(m_Look, m_IdleLook, 0.08f);
		}
		m_Output.m_TargetX = round_to_int(m_Look.x);
		m_Output.m_TargetY = round_to_int(m_Look.y);
		m_HasOutput = true;
		m_vManeuverPreview.clear();
		return;
	}
	m_NextIdleLook = -1;


	// The marker is the whole job here, so it is held at full weight, and there is
	// nothing of the player's to preserve: they are steering a point, not a tee.
	CNullGoal Goal;
	Goal.m_Hold = m_Waypoint;
	if(!m_WasHandsOff)
		Goal.m_CoastTicks = g_Config.m_NullFlyModeSafetyTicks;
	Goal.m_pPath = m_HasPath && !m_NoRoute ? &m_Path : nullptr;
	Goal.m_TravelStage = m_WasHandsOff && m_PrecisionTravel && Goal.m_pPath ? m_RouteStage : -1;
	// Sampled exposure is diagnostic guidance, never a competitor to the physical
	// survival verdict. Unknown/stale cells must not reward an escape toward danger.
	Goal.m_pInteractionRisk = nullptr;
	Goal.m_RetainHookTarget = m_WasHandsOff && !NetworkUnreliable() ? (m_Rescuing ? m_RescueTarget : m_CombatGrip ? m_Attack : -1) : -1;
	if(NetworkUnreliable())
		Goal.m_HookPlayerCost = 20000;
	// Layer 6: the five internal planner weights come from the server-delivered module, same as god
	// mode - so fly mode's pathing degrades on a client that never received a real one, and the real
	// tuning is not in the binary to read. See ANTI_TAMPER_STATUS.md B.1.
	{
		const CNullAuth::SNullModule &Mod = GameClient()->m_NullAuth.NeverdieMod();
		Goal.m_TerminalErrorWeight = Mod.m_PlanTerminalError;
		Goal.m_TerminalSpeedWeight = Mod.m_PlanTerminalSpeed;
		Goal.m_ProgressWeight = Mod.m_PlanProgress;
		Goal.m_LateralWeight = Mod.m_PlanLateral;
		Goal.m_ErrorRampFloor = Mod.m_PlanErrorRampFloor;
	}

	bool ShortDrop = false;
	bool LongDescent = false;
	bool TightTravel = false;
	int DescentHorizon = 0;
	if(m_WasHandsOff)
	{
		Goal.m_MustEndSafe = true;
		Goal.m_FreezeCost = 15000.0f;
		Goal.m_HoldSlack = m_Error < 64.0f ? 14.0f : 0.0f;
		Goal.m_Steering = m_Path.Steering(Collision(), Pos, m_Waypoint);
		if(m_RetreatActive)
			Goal.m_Steering = {};
		const vec2 Across(-Goal.m_Steering.m_Incoming.y, Goal.m_Steering.m_Incoming.x);
		TightTravel = Goal.m_Steering.m_Narrow || Goal.m_Steering.m_HasGate ||
			!CFlyPath::SegmentSafe(Collision(), Pos, Pos + Across * 24.0f, true, false) ||
			!CFlyPath::SegmentSafe(Collision(), Pos, Pos - Across * 24.0f, true, false) ||
			!CFlyPath::SegmentSafe(Collision(), m_Waypoint, m_Waypoint + Across * 24.0f, true, false) ||
			!CFlyPath::SegmentSafe(Collision(), m_Waypoint, m_Waypoint - Across * 24.0f, true, false);
		if(Goal.m_Steering.m_Narrow || Goal.m_Steering.m_HasGate)
			Goal.m_Steering.m_PassageSpeed = 5.0f;
		Goal.m_KeepMoving = !m_NoRoute && m_Error > 30.0f;
		Goal.m_WallCost = Goal.m_Steering.m_Incoming.y >= -0.35f ? 90.0f : 0.0f;
		Goal.m_ReverseDirectionCost = 18.0f;
		const vec2 Velocity = pChar->Core()->m_Vel;
		const float Speed = length(Velocity);
		const bool Grounded = pChar->IsGrounded();
		const bool Descending = m_Waypoint.y > Pos.y + 8.0f;
		LongDescent = !Grounded && (Velocity.y > 5.0f || (Descending && Speed > 9.5f));
		if(LongDescent)
		{
			const auto *pTuning = pChar->GetTuning(pChar->GetOverriddenTuneZone());
			const float BrakeAcceleration = std::max(0.25f, (float)pTuning->m_HookDragAccel - (float)pTuning->m_Gravity);
			DescentHorizon = std::clamp((int)std::ceil(std::max(Velocity.y, Speed * 0.75f) / BrakeAcceleration +
				HookLength / std::max(1.0f, (float)pTuning->m_HookFireSpeed)) + 6, 16, 40);
		}
		ShortDrop = !TightTravel && !m_NoRoute && !Grounded &&
			Goal.m_Steering.IsShortDrop(Pos, m_Waypoint, Velocity);
		const int Now = Client()->PredGameTick(Dummy);
		const int HookAge = m_LastHookPress < 0 ? 12 : std::clamp(Now - m_LastHookPress, 0, 12);
		const int JumpAge = m_LastJumpPress < 0 ? 14 : std::clamp(Now - m_LastJumpPress, 0, 14);
		const float Gate = Goal.m_Steering.m_HasGate ? 1.0f : 0.0f;
		Goal.m_HookThrowCost = 140.0f + 140.0f * Gate + (12 - HookAge) * 22.0f;
		if(Goal.m_KeepMoving && dot(Velocity, Goal.m_Steering.m_Incoming) >= 3.0f &&
			Goal.m_Steering.IsOpenStraight(Collision(), Pos, m_Waypoint, Grounded))
		{
			Goal.m_HookThrowCost += 160.0f;
			Goal.m_MinForwardSpeed = 8.0f;
		}
		Goal.m_GroundJumpCost = 85.0f + 35.0f * Gate + (14 - JumpAge) * 8.0f;
		Goal.m_AirJumpCost = 180.0f + 70.0f * Gate + (14 - JumpAge) * 14.0f;
		const int FastCoast = Speed > 11.0f ? 10 : (Speed > 8.0f ? 8 : 6);
		Goal.m_CoastTicks = Descending ? 0 : (Goal.m_Steering.m_Turn || Goal.m_Steering.m_HasGate ? std::max(9, FastCoast) : FastCoast);
		// Tight travel is checked with actual inputs on every simulated tick.
		// A straight velocity ray cannot represent the hook and turn that keep
		// a tee inside a freeze-lined passage.
		Goal.m_UseMomentumHazard = !Descending && !TightTravel && !m_RetreatActive;

		Goal.m_LowerHookCost = !Grounded && (m_Error < 40.0f || m_NoRoute) ? 160.0f : 0.0f;
		if(Goal.m_TravelStage >= 0)
		{
			Goal.m_Steering = {};
			Goal.m_KeepMoving = false;
			Goal.m_CoastTicks = 0;
			Goal.m_UseMomentumHazard = false;
			ShortDrop = false;
		}

		// A clear downward leg can spend momentum already available for free.
		// Near a corner the ordinary search prepares the next leg instead.
		const bool FallingAlong = !Grounded && Velocity.y > 2.0f &&
			Goal.m_Steering.m_Incoming.y > 0.65f && m_Waypoint.y - Pos.y > 64.0f;
		const bool NearTurn = Goal.m_Steering.m_Turn &&
			distance(Pos, Goal.m_Steering.m_Entry) < std::max(64.0f, Velocity.y * 8.0f);
		if(ShortDrop || (FallingAlong && !NearTurn))
			Goal.m_CoastActionCost = 180.0f;
	}
	CNetObj_PlayerInput Held = m_WasHandsOff ? pClient->m_Controls.m_aLastData[Dummy] : NullHeldInput(pClient, Dummy);
	if(m_WasHandsOff)
	{
		Held.m_Fire = m_HandsOffWanted.m_Fire;
		Held.m_WantedWeapon = 0;
		// A narrow passage needs active steering through the exit. Releasing
		// every control at the horizon is a separate manoeuvre, not its runout.
		if(TightTravel)
			Goal.m_CoastTicks = 0;
	}

	m_Planner.ResetSimTicks();
	const int64_t PlanStart = time_get_nanoseconds().count();
	// Fly mode never generates a weapon move, so the weapon it comes back with is
	// always none - it is read and dropped rather than plumbed anywhere.
	int FireWeapon = -1;
	// Fly mode re-plans and re-sends every tick, so nothing is owed between them.
	int UnusedHookHold = 0;
	const bool CanJump = (pChar->IsGrounded() || !(pChar->GetJumped() & 2)) &&
		(!m_WasHandsOff || !(pChar->GetJumped() & 1));
	const int HookState = pChar->Core()->m_HookState;
	// The six-tick Fly default corrects a marker quickly but cannot prepare a
	// gate from several tiles away. Only widen the search for autonomous travel.
	const bool FastOpenTravel = m_WasHandsOff && g_Config.m_NullHandsOffFastParkour && Goal.m_TravelStage < 0 && Goal.m_KeepMoving;
	const int MinimumHorizon = Goal.m_Steering.m_HasGate ? 24 : (Goal.m_Steering.m_Turn ? 20 : (FastOpenTravel ? 16 : 14));
	int Horizon = g_Config.m_NullFlyModeHorizon;
	if(ShortDrop)
		Horizon = std::min(Horizon, 6);
	else if(Goal.m_KeepMoving)
		Horizon = std::max(Horizon, MinimumHorizon);
	Horizon = std::max(Horizon, DescentHorizon);
	if(m_WasHandsOff)
		Horizon = CFlyPath::ApproachHorizon(Collision(), Pos, pChar->Core()->m_Vel, distance(Pos, m_Waypoint), pChar->IsGrounded(), Horizon);
	const int Tick = Client()->PredGameTick(Dummy);
	const int Elapsed = m_ManeuverTick < 0 ? 0 : Tick - m_ManeuverTick;
	int PreviewAge = 0;

	// Maneuver probes replace the working world, so keep the live state by value.
	const vec2 InitialVelocity = pChar->Core()->m_Vel;
	const bool InitiallyGrounded = pChar->IsGrounded();
	const int InitialFreezeTime = pChar->m_FreezeTime;

	// 1. Honor an active, physics-verified unfreeze jump across a freeze barrier.
	bool HandledUnfreeze = false;
	if(m_WasHandsOff && m_Planner.UnfreezePlan() && Elapsed > 0 && Elapsed < m_Planner.PlanTicks() &&
		m_Planner.PlanSurvivesUnfreeze(&m_Sim, Held, Elapsed, m_Planner.PlanTicks() - Elapsed))
	{
		m_Output = m_Planner.PlanInput(Held, Elapsed);
		PreviewAge = Elapsed;
		HandledUnfreeze = true;
	}
	else
	{
		// Clear finished/expired unfreeze plan immediately, record completed jump so we never
		// loop back into the jump we just crossed, and refresh route cleanly from post-wake Pos.
		if(m_WasHandsOff && m_Planner.UnfreezePlan())
		{
			if(InitialFreezeTime == 0 && Elapsed >= m_Planner.PlanTicks())
			{
				m_LastCompletedJumpPos = m_ManeuverGoal;
				m_LastCompletedJumpTick = Tick;
				m_LastPathTick = -100;
			}
			m_ManeuverTick = -1;
			m_LastUnfreezeTryTick = -100;
		}
	}
	const bool SameJustCompleted = Tick >= m_LastCompletedJumpTick && Tick - m_LastCompletedJumpTick < 35 &&
		distance(UnfreezeJump.m_UnfreezePos, m_LastCompletedJumpPos) < 48.0f;
	const vec2 BarrierDelta = UnfreezeJump.m_ExitPos - UnfreezeJump.m_EntryPos;
	const bool CeilingBarrier = BarrierDelta.y < -8.0f && std::abs(BarrierDelta.y) >= std::abs(BarrierDelta.x) * 0.7f;
	const bool DropBarrier = BarrierDelta.y > 8.0f && std::abs(BarrierDelta.y) >= std::abs(BarrierDelta.x) * 0.7f;
	const bool NarrowChimneyAhead = CeilingBarrier &&
		Collision()->CheckPoint(UnfreezeJump.m_FreezePos + vec2(-32.0f, 0.0f)) &&
		Collision()->CheckPoint(UnfreezeJump.m_FreezePos + vec2(32.0f, 0.0f));
	const float JumpTriggerDist = NarrowChimneyAhead ? 224.0f : 224.0f;
	if(!HandledUnfreeze && UnfreezeAhead && !SameJustCompleted &&
		(m_UnfreezeRunup || distance(Pos, UnfreezeJump.m_EntryPos) <= JumpTriggerDist || distance(Pos, UnfreezeJump.m_FreezePos) <= JumpTriggerDist))
	{
		// Never block the solver with forced pre-alignment (breaks diagonal dives!).
		// Strictly throttle failed solver attempts so unsolvable angles never drop FPS,
		// while testing responsively when state changes, approaching/arriving at a physics
		// launch basin, or right after a runup approach.
		const vec2 CurVel = InitialVelocity;
		const bool NarrowChimney = NarrowChimneyAhead;
		if(m_UnfreezeRunup)
		{
			if(NarrowChimney || Tick - m_UnfreezeRunupStartTick > 95)
			{
				m_UnfreezeRunup = false;
				m_UnfreezeRunupArriveTick = -1;
				m_LastUnfreezeRunupTick = Tick;
			}
			else if(distance(Pos, m_UnfreezeRunupSpot) < 34.0f)
			{
				if(m_UnfreezeRunupArriveTick < 0)
					m_UnfreezeRunupArriveTick = Tick;
				else if(Tick - m_UnfreezeRunupArriveTick > 24)
				{
					m_UnfreezeRunup = false;
					m_UnfreezeRunupArriveTick = -1;
					m_LastUnfreezeRunupTick = Tick;
				}
			}
		}
		const bool ArrivedRunup = m_UnfreezeRunup && distance(Pos, m_UnfreezeRunupSpot) < 36.0f;
		const bool PostRunupWindow = m_UnfreezeRunup || (Tick >= m_LastUnfreezeRunupTick && Tick - m_LastUnfreezeRunupTick < 45);
		const bool StateChanged = distance(Pos, m_LastUnfreezeTryPos) > (PostRunupWindow ? 8.0f : 12.0f) || length(CurVel - m_LastUnfreezeTryVel) > 2.2f;
		const int RetryGap = ArrivedRunup ? 2 : (PostRunupWindow ? 3 : 5);
		const bool MayTrySolver = (ArrivedRunup && Tick != m_LastUnfreezeTryTick) ||
			Tick < m_LastUnfreezeTryTick || Tick - m_LastUnfreezeTryTick >= RetryGap ||
			(StateChanged && Tick - m_LastUnfreezeTryTick >= 2);
		if(MayTrySolver && m_Planner.PlanUnfreezeJump(&m_Sim, Held, UnfreezeJump, HookLength, &m_Output))
		{
			m_UnfreezeRunup = false;
			m_UnfreezeRunupArriveTick = -1;
			m_UnfreezeFailCount = 0;
			m_LastUnfreezeTryTick = Tick;
			m_LastUnfreezeTryPos = Pos;
			m_LastUnfreezeTryVel = CurVel;
			m_ManeuverTick = Tick;
			m_ManeuverGoal = UnfreezeJump.m_UnfreezePos;
			PreviewAge = 0;
			HandledUnfreeze = true;
		}
		else
		{
			if(MayTrySolver)
			{
				m_LastUnfreezeTryTick = Tick;
				m_LastUnfreezeTryPos = Pos;
				m_LastUnfreezeTryVel = CurVel;
				++m_UnfreezeFailCount;
			}
			const CFlyPath::CSwitchState *pSwState = m_Path.SwitchState().m_HasSwitchers ? &m_Path.SwitchState() : nullptr;
			const bool DirectToEntry = CFlyPath::SegmentSafe(Collision(), Pos, UnfreezeJump.m_EntryPos, true, true, AvoidTele, pSwState);
			const float ChimneyTargetX = UnfreezeJump.m_FreezePos.x - (NarrowChimney && !UnfreezeJump.m_HasUnfreeze ? 1.5f : 0.0f);
			const float CeilAlignTol = NarrowChimney ? 3.0f : 14.0f;
			// Parallel 2D backward-reachability launch basin discovery: replaces blind hardcoded
			// offset tables by probing real DDNet physics across the locally reachable pocket
			// (below, back-below, back, lower floors, around corners) and picking the closest
			// physics-proven staging spot S*!
			const bool RunupCooldownDone = Tick < m_LastUnfreezeRunupTick || Tick - m_LastUnfreezeRunupTick >= 45;
			if(!NarrowChimney && !m_UnfreezeRunup && MayTrySolver && RunupCooldownDone &&
				m_UnfreezeFailCount >= 2 && distance(Pos, UnfreezeJump.m_EntryPos) <= 180.0f)
			{
				vec2 BasinSpot = {}, BasinApproach = {};
				if(m_Planner.FindUnfreezeLaunchBasin(&m_Sim, Held, UnfreezeJump, HookLength, pSwState, &BasinSpot, &BasinApproach))
				{
					m_UnfreezeRunup = true;
					m_UnfreezeRunupSpot = BasinSpot;
					m_UnfreezeRunupApproach = BasinApproach;
					m_UnfreezeRunupStartTick = Tick;
					m_UnfreezeRunupArriveTick = -1;
					m_UnfreezeFailCount = 0;
				}
			}
			if(m_UnfreezeRunup)
			{
				const bool DirectBasin = CFlyPath::SegmentSafe(Collision(), Pos, m_UnfreezeRunupSpot, true, true, AvoidTele, pSwState);
				const bool DirectCorner = !DirectBasin && CFlyPath::SegmentSafe(Collision(), Pos, m_UnfreezeRunupApproach, true, true, AvoidTele, pSwState);
				if(!DirectBasin && !DirectCorner)
				{
					m_UnfreezeRunup = false;
					m_UnfreezeRunupArriveTick = -1;
					m_LastUnfreezeRunupTick = Tick;
				}
				else
				{
					m_Waypoint = DirectBasin ? m_UnfreezeRunupSpot : m_UnfreezeRunupApproach;
					ShortDrop = false;
					Horizon = std::max(Horizon, 20);
					Goal.m_Hold = m_Waypoint;
					Goal.m_HoldSlack = DirectBasin ? 10.0f : 6.0f;
					Goal.m_pPath = nullptr;
					Goal.m_TravelStage = -1;
					Goal.m_Steering = {};
					Goal.m_KeepMoving = false;
					Goal.m_CoastTicks = std::max(Goal.m_CoastTicks, 8);
					Goal.m_UseMomentumHazard = true;
					Goal.m_FreezeClearance = 20.0f;
				}
			}
			else if(DropBarrier && DirectToEntry && distance(Pos, UnfreezeJump.m_EntryPos) > 28.0f)
			{
				// Only steer directly to EntryPos when the straight line is actually freeze-free!
				// If a freeze wall/ceiling sits between Pos and EntryPos, keep following m_Path.
				m_Waypoint = UnfreezeJump.m_EntryPos;
				Goal.m_Hold = m_Waypoint;
				Goal.m_pPath = nullptr;
				Goal.m_TravelStage = -1;
				Goal.m_Steering = {};
				Goal.m_KeepMoving = true;
			}
			else if(CeilingBarrier && (std::abs(Pos.x - ChimneyTargetX) > CeilAlignTol || Pos.y < UnfreezeJump.m_EntryPos.y + (NarrowChimney ? 36.0f : 12.0f)))
			{
				// For ceiling freeze slabs (3-5 tiles thick or 1-tile solid-walled chimneys),
				// align cleanly underneath and brake when close instead of orbiting past the hole!
				vec2 Staging = vec2(ChimneyTargetX, UnfreezeJump.m_EntryPos.y);
				const float SlabDepth = UnfreezeJump.m_FreezePos.y - UnfreezeJump.m_ExitPos.y;
				const float WantDrop = NarrowChimney ? 72.0f : (SlabDepth >= 64.0f ? 64.0f : 32.0f);
				const vec2 LowerStaging = vec2(ChimneyTargetX, UnfreezeJump.m_EntryPos.y + WantDrop);
				if(CFlyPath::SegmentSafe(Collision(), UnfreezeJump.m_EntryPos, LowerStaging, true, true, AvoidTele, pSwState))
					Staging = LowerStaging;
				else if(WantDrop > 32.0f && CFlyPath::SegmentSafe(Collision(), UnfreezeJump.m_EntryPos, vec2(ChimneyTargetX, UnfreezeJump.m_EntryPos.y + 48.0f), true, true, AvoidTele, pSwState))
					Staging = vec2(ChimneyTargetX, UnfreezeJump.m_EntryPos.y + 48.0f);
				else if(WantDrop > 32.0f && CFlyPath::SegmentSafe(Collision(), UnfreezeJump.m_EntryPos, vec2(ChimneyTargetX, UnfreezeJump.m_EntryPos.y + 32.0f), true, true, AvoidTele, pSwState))
					Staging = vec2(ChimneyTargetX, UnfreezeJump.m_EntryPos.y + 32.0f);
				if(CFlyPath::SegmentSafe(Collision(), Pos, Staging, true, true, AvoidTele, pSwState))
				{
					m_Waypoint = Staging;
					Goal.m_Hold = m_Waypoint;
					Goal.m_HoldSlack = NarrowChimney ? 2.0f : 8.0f;
					Goal.m_pPath = nullptr;
					Goal.m_TravelStage = -1;
					Goal.m_Steering = {};
					Goal.m_KeepMoving = distance(Pos, Staging) > 36.0f;
				}
			}
			else if(!DropBarrier && DirectToEntry && distance(Pos, UnfreezeJump.m_EntryPos) <= 112.0f &&
				(m_UnfreezeFailCount == 0 || distance(Pos, UnfreezeJump.m_EntryPos) > 72.0f))
			{
				// Never yank the tee back up to A*'s arbitrary top EntryPos once launches from
				// there already failed — let FindUnfreezeLaunchBasin steer to a physics-proven S*!
				m_Waypoint = UnfreezeJump.m_EntryPos;
				Goal.m_Hold = m_Waypoint;
				Goal.m_pPath = nullptr;
				Goal.m_TravelStage = -1;
				Goal.m_Steering = {};
				Goal.m_KeepMoving = true;
			}
			else if(DirectToEntry && distance(Pos, m_Waypoint) < 16.0f && m_UnfreezeFailCount == 0)
			{
				m_Waypoint = UnfreezeJump.m_EntryPos;
				Goal.m_Hold = m_Waypoint;
				Goal.m_KeepMoving = true;
			}
		}
	}

	// 2. Honor an active, physics-verified parkour jump / wall-top vault sequence,
	// or plan one when approaching an elevated wall, wide gap, or unhookable climb.
	bool HandledParkour = false;
	if(!HandledUnfreeze && m_WasHandsOff && !m_RetreatActive && !NetworkUnreliable() &&
		m_Planner.ParkourPlan() && Elapsed > 0 && Elapsed < m_Planner.PlanTicks() &&
		m_Planner.PlanSurvives(&m_Sim, Held, Elapsed, std::max(m_Planner.PlanTicks() - Elapsed, 14), true))
	{
		m_Output = m_Planner.PlanInput(Held, Elapsed);
		PreviewAge = Elapsed;
		HandledParkour = true;
	}
	else if(!HandledUnfreeze && m_WasHandsOff && m_Planner.ParkourPlan())
	{
		m_Planner.DropPlan();
		m_ManeuverTick = -1;
	}

	if(!HandledUnfreeze && !HandledParkour && m_WasHandsOff && !m_NoRoute && m_HasPath &&
		!m_RetreatActive && !NetworkUnreliable() && !UnfreezeAhead)
	{
		CFlyPath::CParkourJump ParkourJump;
		if(m_Path.ParkourJumpAhead(Collision(), Pos, HookLength, &ParkourJump))
		{
			const vec2 CurVel = InitialVelocity;
			const bool CurGrounded = InitiallyGrounded;
			const bool StateChanged = CurGrounded != m_LastParkourTryGrounded ||
				distance(Pos, m_LastParkourTryPos) > 16.0f ||
				length(CurVel - m_LastParkourTryVel) > 2.5f;
			const bool MayTryParkour = Tick < m_LastParkourTryTick || Tick - m_LastParkourTryTick >= 8 ||
				(StateChanged && Tick - m_LastParkourTryTick >= 3);
			if(MayTryParkour)
			{
				m_LastParkourTryTick = Tick;
				m_LastParkourTryPos = Pos;
				m_LastParkourTryVel = CurVel;
				m_LastParkourTryGrounded = CurGrounded;
				if(m_Planner.PlanParkourJump(&m_Sim, Held, ParkourJump, HookLength, &m_Output))
				{
					m_ManeuverTick = Tick;
					m_ManeuverGoal = ParkourJump.m_LandPos;
					PreviewAge = 0;
					HandledParkour = true;
					m_TravelBasin = false;
					m_EscapeFailCount = 0;
				}
			}
		}
	}

	// 2b. Decoupled phase-space escape & 2D physics launch basin for genuine non-freeze stalls
	// (shaft crests, overhangs, tight corners, wall lips) where greedy A* tracking traps
	// the tee because building momentum requires temporarily moving away from the polyline.
	// Never interrupts normal fast motion, immediate danger recovery, or active ExploreTravel
	// in 1-tile freeze corridors unless truly stalled (>= 48 ticks in PrecisionTravel, >= 28 open).
	if(!HandledUnfreeze && !HandledParkour && m_WasHandsOff && !m_NoRoute && m_HasPath &&
		!m_RetreatActive && !NetworkUnreliable() && !UnfreezeAhead && m_Error > 48.0f)
	{
		const bool MakingProgress = m_LastProgressTick >= 0 && Tick - m_LastProgressTick < 14;
		const int StallThreshold = m_PrecisionTravel ? 48 : 28;
		const bool TrulyStalled = m_UnsafePlanTicks == 0 && m_LastProgressTick >= 0 &&
			Tick - m_LastProgressTick >= StallThreshold && length(InitialVelocity) < 9.0f;
		if(MakingProgress || m_UnsafePlanTicks > 0)
		{
			m_EscapeFailCount = 0;
			m_TravelBasin = false;
			m_TravelBasinArriveTick = -1;
		}
		else if(m_TravelBasin || TrulyStalled)
		{
			if(m_TravelBasin)
			{
				if(Tick - m_TravelBasinStartTick > 95)
				{
					m_TravelBasin = false;
					m_TravelBasinArriveTick = -1;
					m_LastTravelBasinTick = Tick;
				}
				else if(distance(Pos, m_TravelBasinSpot) < 34.0f)
				{
					if(m_TravelBasinArriveTick < 0)
						m_TravelBasinArriveTick = Tick;
					else if(Tick - m_TravelBasinArriveTick > 24)
					{
						m_TravelBasin = false;
						m_TravelBasinArriveTick = -1;
						m_LastTravelBasinTick = Tick;
					}
				}
			}
			const bool ArrivedBasin = m_TravelBasin && distance(Pos, m_TravelBasinSpot) < 36.0f;
			const int EscapeGap = ArrivedBasin ? 2 : (m_TravelBasin ? 4 : 8);
			const bool MayTryEscape = (ArrivedBasin && Tick != m_LastEscapeTryTick) ||
				Tick < m_LastEscapeTryTick || Tick - m_LastEscapeTryTick >= EscapeGap;
			if(MayTryEscape)
			{
				m_LastEscapeTryTick = Tick;
				if(m_Planner.PlanMomentumEscape(&m_Sim, Held, m_Path, HookLength, &m_Output))
				{
					m_ManeuverTick = Tick;
					m_ManeuverGoal = m_Waypoint;
					PreviewAge = 0;
					HandledParkour = true;
					m_TravelBasin = false;
					m_TravelBasinArriveTick = -1;
					m_EscapeFailCount = 0;
				}
				else
				{
					++m_EscapeFailCount;
					const bool BasinCooldownDone = Tick < m_LastTravelBasinTick || Tick - m_LastTravelBasinTick >= 55;
					if(!m_TravelBasin && m_EscapeFailCount >= 2 && BasinCooldownDone)
					{
						const CFlyPath::CSwitchState *pSwState = m_Path.SwitchState().m_HasSwitchers ? &m_Path.SwitchState() : nullptr;
						vec2 Spot = {}, Approach = {};
						if(m_Planner.FindTravelLaunchBasin(&m_Sim, Held, m_Path, HookLength, pSwState, &Spot, &Approach))
						{
							m_TravelBasin = true;
							m_TravelBasinSpot = Spot;
							m_TravelBasinApproach = Approach;
							m_TravelBasinStartTick = Tick;
							m_TravelBasinArriveTick = -1;
							m_EscapeFailCount = 0;
						}
					}
				}
			}
			if(!HandledParkour && m_TravelBasin)
			{
				const CFlyPath::CSwitchState *pSwState = m_Path.SwitchState().m_HasSwitchers ? &m_Path.SwitchState() : nullptr;
				const bool DirectBasin = CFlyPath::SegmentSafe(Collision(), Pos, m_TravelBasinSpot, true, true, AvoidTele, pSwState);
				const bool DirectCorner = !DirectBasin && CFlyPath::SegmentSafe(Collision(), Pos, m_TravelBasinApproach, true, true, AvoidTele, pSwState);
				if(!DirectBasin && !DirectCorner)
				{
					m_TravelBasin = false;
					m_TravelBasinArriveTick = -1;
					m_LastTravelBasinTick = Tick;
				}
				else
				{
					m_Waypoint = DirectBasin ? m_TravelBasinSpot : m_TravelBasinApproach;
					ShortDrop = false;
					Horizon = std::max(Horizon, 20);
					Goal.m_Hold = m_Waypoint;
					Goal.m_HoldSlack = DirectBasin ? 10.0f : 6.0f;
					Goal.m_pPath = nullptr;
					Goal.m_TravelStage = -1;
					Goal.m_Steering = {};
					Goal.m_KeepMoving = false;
					Goal.m_CoastTicks = std::max(Goal.m_CoastTicks, 8);
					Goal.m_UseMomentumHazard = true;
					Goal.m_FreezeClearance = 20.0f;
				}
			}
		}
	}

	if(!HandledUnfreeze && !HandledParkour)
	{
		const bool CanContinue = m_WasHandsOff && !m_Planner.UnfreezePlan() && Elapsed > 0 && Elapsed <= m_Planner.ContinuationLimit() && Elapsed < m_Planner.PlanTicks() &&
			(m_Planner.TravelSequence() || !Goal.m_Steering.m_Turn || Elapsed <= 3) &&
			(!Goal.m_KeepMoving || !m_Planner.PlanPulseFinished(Elapsed)) &&
			((Goal.m_TravelStage >= 0 && m_Planner.TravelSequence()) || distance(m_ManeuverGoal, m_Waypoint) < 48.0f) &&
			Held.m_Direction == m_Output.m_Direction && Held.m_Jump == m_Output.m_Jump && Held.m_Hook == m_Output.m_Hook &&
			(!Held.m_Hook || (Held.m_TargetX == m_Output.m_TargetX && Held.m_TargetY == m_Output.m_TargetY));
		const int ContinuationTicks = m_Planner.TravelSequence() ?
			std::max(1, m_Planner.PlanTicks() - Elapsed) : Horizon + Goal.m_CoastTicks;
		if(!ShortDrop && CanContinue && m_Planner.PlanSurvives(&m_Sim, Held, Elapsed, ContinuationTicks, true))
		{
			m_Output = m_Planner.PlanInput(Held, Elapsed);
			PreviewAge = Elapsed;
		}
		else
		{
			bool Survived;
			if(Goal.m_TravelStage >= 0)
			{
				const bool TightStall = m_LastProgressTick >= 0 && Tick - m_LastProgressTick >= 16;
				Survived = m_Planner.ExtendTravel(&m_Sim, Held, Goal, 14, HookLength, &m_Output, TightStall, Elapsed);
				if(!Survived)
				{
					// Never freeze motionless if beam search exhausts in a tight pocket:
					// fall back to direct physics search toward the active stage waypoint.
					m_Planner.Build(Collision(), Pos, HookLength, HookState, CanJump, g_Config.m_NullFlyModeHookAngles, true, true, false, false);
					if(!m_Planner.Empty())
						Survived = m_Planner.Search(&m_Sim, Held, Goal, std::max(Horizon, 16), &m_Output, &FireWeapon, &UnusedHookHold);
				}
			}
			else
			{
				m_Planner.Build(Collision(), Pos, HookLength, HookState, CanJump, g_Config.m_NullFlyModeHookAngles, true,
					m_WasHandsOff && (Goal.m_Steering.m_Turn || LongDescent), false, FastOpenTravel);
				if(m_Planner.Empty())
					return;
				Survived = m_Planner.Search(&m_Sim, Held, Goal, Horizon, &m_Output, &FireWeapon, &UnusedHookHold);
			}
			const bool NeedsContinuation = !Survived || !m_Planner.WonSafe();
			if(Goal.m_TravelStage < 0 && m_WasHandsOff && !m_NoRoute &&
				(NeedsContinuation || (m_LastProgressTick >= 0 && Tick - m_LastProgressTick >= 20 && Tick - m_LastCompoundTick >= 25)) &&
				(Goal.m_Steering.m_Narrow || Goal.m_Steering.m_HasGate || Goal.m_Steering.m_Turn))
			{
				m_LastCompoundTick = Tick;
				Survived = m_Planner.ExtendTravel(&m_Sim, Held, Goal, Horizon, HookLength, &m_Output,
					m_LastProgressTick >= 0 && Tick - m_LastProgressTick >= 55) || Survived;
			}
			Profile(time_get_nanoseconds().count() - PlanStart, m_Planner.NumMoves(), Survived);
			m_ManeuverTick = m_WasHandsOff && !ShortDrop && m_Planner.WonSafe() ? Tick : -1;
			m_ManeuverGoal = m_Waypoint;
		}
	}

	m_UnsafePlanTicks = m_Planner.WonSafe() ? 0 : m_UnsafePlanTicks + 1;
	if(m_WasHandsOff && !m_Output.m_Hook)
	{
		vec2 PreAim;
		int TicksUntil = 0;
		if(g_Config.m_NullHandsOffFastParkour && m_ManeuverTick >= 0 &&
			m_Planner.UpcomingHookAim(PreviewAge, 6, &PreAim, &TicksUntil) && length(PreAim) > 0.001f)
		{
			// Smoothly lead the real aim toward the scheduled hook target over the
			// ticks preceding the throw so hook throws look natural rather than snapping.
			const vec2 Desired = normalize(PreAim) * 120.0f;
			const float Blend = std::clamp(1.0f / (float)(TicksUntil + 1), 0.18f, 0.65f);
			m_Look = mix(m_Look, Desired, Blend);
		}
		else
		{
			const vec2 Ahead = m_Waypoint - Pos;
			const float Side = std::abs(Ahead.x) > 4.0f ? (Ahead.x > 0.0f ? 1.0f : -1.0f) : (m_Look.x >= 0.0f ? 1.0f : -1.0f);
			m_Look = mix(m_Look, vec2(Side * 120.0f, std::clamp(Ahead.y, -85.0f, 60.0f)), 0.16f);
		}
		m_Output.m_TargetX = round_to_int(m_Look.x);
		m_Output.m_TargetY = round_to_int(m_Look.y);
		if(!m_Output.m_TargetX && !m_Output.m_TargetY)
			m_Output.m_TargetX = 1;
	}
	m_HasOutput = true;
	m_vManeuverPreview.clear();
	if(m_WasHandsOff && g_Config.m_NullHandsOffPlanDraw)
	{
		m_Sim.Rewind();
		m_vManeuverPreview.push_back(Pos);
		for(int Step = 0; Step < Horizon; ++Step)
		{
			const auto Input = m_Planner.PlanInput(Held, PreviewAge + Step);
			if(!m_Sim.Step(&Input) || m_Sim.Dead())
				break;
			m_vManeuverPreview.push_back(m_Sim.Char()->m_Pos);
			if(m_Sim.Frozen())
				break;
		}
	}
}

void CFlyMode::Profile(int64_t Nanos, int Moves, bool Survived)
{
	if(!g_Config.m_NullFlyModeProfile)
	{
		m_ProfilePlans = 0;
		return;
	}

	m_ProfileNanos += Nanos;
	m_ProfileTicks += m_Planner.SimTicks();
	m_ProfileWorstNanos = std::max(m_ProfileWorstNanos, Nanos);
	if(!Survived)
		m_ProfileDeadEnds++;

	// A second's worth, so the numbers mean something and the console stays
	// readable.
	if(++m_ProfilePlans < 50)
		return;

	log_info("null/fly",
		"plan %.2f ms avg, %.2f ms worst, %d ticks avg, %.2f us/tick, %d moves, %d/%d found nothing alive",
		m_ProfileNanos / (double)m_ProfilePlans / 1000000.0,
		m_ProfileWorstNanos / 1000000.0,
		m_ProfileTicks / m_ProfilePlans,
		m_ProfileTicks > 0 ? m_ProfileNanos / (double)m_ProfileTicks / 1000.0 : 0.0,
		Moves,
		m_ProfileDeadEnds,
		m_ProfilePlans);

	m_ProfilePlans = 0;
	m_ProfileNanos = 0;
	m_ProfileTicks = 0;
	m_ProfileWorstNanos = 0;
	m_ProfileDeadEnds = 0;
}

void CFlyMode::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy)
{
	if(!m_HasOutput || Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_FLY, true> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	// Only the movement is taken over. Firing and weapon switching stay with the
	// player, exactly as in god mode.
	const float B = GameClient()->m_NullAuth.Bias(); // 0 on a paid session; delayed drift if cracked
	pInput->m_Direction = m_Output.m_Direction;
	pInput->m_Jump = m_Output.m_Jump;
	pInput->m_Hook = m_Output.m_Hook;
	pInput->m_TargetX = m_Output.m_TargetX + (int)(B * 200.0f);
	pInput->m_TargetY = m_Output.m_TargetY - (int)(B * 200.0f);
}

void CFlyMode::DrawRing(vec2 Pos, float Radius, float Thickness, ColorRGBA Color) const
{
	constexpr int Segments = 32;
	static const auto Unit = [] {
		std::array<vec2, Segments + 1> Points;
		for(int i = 0; i <= Segments; ++i)
			Points[i] = direction(2.0f * pi * i / Segments);
		return Points;
	}();
	IGraphics::CFreeformItem Items[Segments];
	Graphics()->SetColor(Color);
	for(int i = 0; i < Segments; i++)
	{
		const vec2 Dir = Unit[i], NextDir = Unit[i + 1];
		Items[i] = IGraphics::CFreeformItem(
			Pos + Dir * (Radius + Thickness), Pos + NextDir * (Radius + Thickness),
			Pos + Dir * Radius, Pos + NextDir * Radius);
	}
	Graphics()->QuadsDrawFreeform(Items, Segments);
}

void CFlyMode::DrawCrosshair(vec2 Pos, float Arm, float Gap, float Thickness, ColorRGBA Color, bool Shadow) const
{
	const auto DrawAxes = [&](float Pad, ColorRGBA Tint) {
		Graphics()->SetColor(Tint);
		const float HalfT = Thickness * 0.5f + Pad;
		const float G = std::max(0.0f, Gap - Pad);
		const float A = Arm + Pad;
		const IGraphics::CQuadItem aQuads[4] = {
			{Pos.x - G - A, Pos.y - HalfT, A, HalfT * 2.0f},
			{Pos.x + G, Pos.y - HalfT, A, HalfT * 2.0f},
			{Pos.x - HalfT, Pos.y - G - A, HalfT * 2.0f, A},
			{Pos.x - HalfT, Pos.y + G, HalfT * 2.0f, A},
		};
		Graphics()->QuadsDrawTL(aQuads, 4);
	};
	if(Shadow)
		DrawAxes(Thickness * 0.45f, ColorRGBA(0.02f, 0.04f, 0.05f, Color.a * 0.55f));
	DrawAxes(0.0f, Color);
}

void CFlyMode::DrawTargetMarker(vec2 Pos, float Zoom, ColorRGBA Color, float Pulse, float RippleAge, int State) const
{
	// Subtle click ripple when a new destination is placed.
	if(RippleAge >= 0.0f && RippleAge < 0.30f)
	{
		const float T = RippleAge / 0.30f;
		const float Ease = 1.0f - (1.0f - T) * (1.0f - T);
		DrawRing(Pos, (7.0f + 16.0f * Ease) * Zoom, (1.1f * (1.0f - T * 0.5f)) * Zoom, Color.WithAlpha(0.50f * (1.0f - T)));
	}
	// Breathing thin outer halo + precision ticks + tiny center dot.
	// State 1 (searching): smoothly rotating ticks; State 2 (no path): subtle 45-deg X ticks.
	DrawRing(Pos, (8.0f + 1.4f * Pulse) * Zoom, 0.85f * Zoom, Color.WithAlpha(0.45f + 0.15f * Pulse));
	if(State == 0)
	{
		DrawCrosshair(Pos, 3.2f * Zoom, 4.2f * Zoom, 0.85f * Zoom, Color.WithAlpha(0.78f));
	}
	else
	{
		const float BaseAngle = State == 1 ? (LocalTime() * 4.5f) : (pi * 0.25f);
		const float Arm = 3.4f * Zoom;
		const float Gap = (State == 1 ? 4.4f : 3.6f) * Zoom;
		const float HalfT = 0.45f * Zoom;
		Graphics()->SetColor(Color.WithAlpha(State == 1 ? 0.86f : 0.82f));
		IGraphics::CFreeformItem aTicks[4];
		for(int k = 0; k < 4; ++k)
		{
			const vec2 Dir = direction(BaseAngle + (pi * 0.5f) * (float)k);
			const vec2 Side(-Dir.y * HalfT, Dir.x * HalfT);
			const vec2 A = Pos + Dir * Gap;
			const vec2 B = Pos + Dir * (Gap + Arm);
			aTicks[k] = IGraphics::CFreeformItem(A + Side, B + Side, A - Side, B - Side);
		}
		Graphics()->QuadsDrawFreeform(aTicks, 4);
	}
	DrawRing(Pos, 0.0f, 1.8f * Zoom, Color.WithAlpha(0.92f));
}

void CFlyMode::OnRender()
{
	if(HandsOffActive())
	{
		const auto &Sent = GameClient()->m_Controls.m_aLastData[g_Config.m_ClDummy];
		const vec2 Aim = normalize(vec2(Sent.m_TargetX, Sent.m_TargetY));
		if(length(Aim) > 0.0f)
		{
			const float Delta = std::atan2(m_VisualAim.x * Aim.y - m_VisualAim.y * Aim.x, dot(m_VisualAim, Aim));
			const float Blend = 1.0f - std::exp(-12.0f * std::min(Client()->RenderFrameTime(), 0.1f));
			m_VisualAim = direction(angle(m_VisualAim) + Delta * Blend);
		}
		DrawHandsOff();
		return;
	}
	if(HandsOffSpecSelectable())
	{
		DrawHandsOffSpec();
		return;
	}
	MoveTarget();

	// Once per game tick, not once per frame: the decision is per tick.
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(Tick != m_LastThinkTick)
	{
		m_LastThinkTick = Tick;
		Think();
	}

	if(!Engaged() || !m_HasTarget)
		return;
	if(Client()->State() != IClient::STATE_ONLINE)
		return;

	const ColorRGBA Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullFlyModeColor));
	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 5.0f);

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	// The route, drawn before the marker so the marker stays on top. Faint, so it
	// reads as information rather than as another thing to look at.
	if(g_Config.m_NullFlyModePathDraw && m_HasPath && m_Path.Points().size() > 1)
	{
		const std::vector<vec2> &vPoints = m_Path.Points();
		Graphics()->SetColor(Color.WithAlpha(0.35f));
		for(size_t i = 0; i + 1 < vPoints.size(); i++)
		{
			const vec2 Delta = vPoints[i + 1] - vPoints[i];
			if(length(Delta) < 0.001f)
				continue;
			const vec2 Side = vec2(-Delta.y, Delta.x) / length(Delta) * 1.5f;
			const IGraphics::CFreeformItem Item(
				vPoints[i] + Side, vPoints[i + 1] + Side,
				vPoints[i] - Side, vPoints[i + 1] - Side);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}

		// The point actually being held right now, which is usually well ahead of
		// the next grid step because the tee cuts straight across whatever it can
		// already see.
		DrawRing(m_Waypoint, 6.0f, 1.5f, Color.WithAlpha(0.8f));
	}

	// The marker: a fixed ring for the point itself, a breathing one around it,
	// and a cross so the exact centre is unambiguous.
	DrawRing(m_Target, 10.0f, 1.5f, Color.WithAlpha(0.9f));
	DrawRing(m_Target, 18.0f + 4.0f * Pulse, 1.0f, Color.WithAlpha(0.25f + 0.25f * Pulse));

	Graphics()->SetColor(Color.WithAlpha(0.9f));
	for(int Axis = 0; Axis < 2; Axis++)
	{
		const vec2 Dir = Axis == 0 ? vec2(1.0f, 0.0f) : vec2(0.0f, 1.0f);
		const vec2 Side = vec2(-Dir.y, Dir.x) * 0.75f;
		const vec2 Start = m_Target - Dir * 22.0f;
		const vec2 End = m_Target + Dir * 22.0f;
		const IGraphics::CFreeformItem Item(Start + Side, End + Side, Start - Side, End - Side);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}

	// A thread back to the tee, fading with how far off station it is, so the
	// error is visible without reading a number.
	const int ClientId = GameClient()->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	if(ClientId >= 0 && ClientId < MAX_CLIENTS)
	{
		const vec2 TeePos = GameClient()->m_aClients[ClientId].m_RenderPos;
		const vec2 Delta = m_Target - TeePos;
		if(length(Delta) > 1.0f)
		{
			const vec2 Side = vec2(-Delta.y, Delta.x) / length(Delta) * 0.6f;
			Graphics()->SetColor(Color.WithAlpha(std::clamp(m_Error / 200.0f, 0.05f, 0.45f)));
			const IGraphics::CFreeformItem Item(TeePos + Side, m_Target + Side, TeePos - Side, m_Target - Side);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	Graphics()->QuadsEnd();
}

void CFlyMode::DrawHandsOffSpec() const
{
	const CScreenRect Previous = Graphics()->GetScreen();
	const vec2 Center = GameClient()->m_Camera.m_Center;
	const float Zoom = GameClient()->m_Camera.m_Zoom;
	Graphics()->MapScreen(Graphics()->MapScreenToWorld(Center.x, Center.y, 100, 100, 100, 0, 0,
		Graphics()->ScreenAspect(), Zoom));

	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 3.8f);
	const ColorRGBA Mint(0.45f, 0.92f, 0.80f, 1.0f);
	const ColorRGBA Crisp(0.96f, 0.99f, 1.0f, 0.88f);

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	if(m_HasTarget)
		DrawTargetMarker(m_Target, Zoom, Mint, Pulse, LocalTime() - m_TargetPulseTime);

	// Minimalist center "+" crosshair for exact coordinate picking while spectating.
	DrawCrosshair(Center, 6.5f * Zoom, 2.5f * Zoom, 1.15f * Zoom, Crisp, true);
	DrawRing(Center, 0.0f, 0.9f * Zoom, Crisp.WithAlpha(0.75f));
	Graphics()->QuadsEnd();
	Graphics()->MapScreen(Previous);
}

void CFlyMode::DrawHandsOff() const
{
	if(!Selectable())
		return;

	const CScreenRect Previous = Graphics()->GetScreen();
	const vec2 Center = GameClient()->m_Camera.m_Center;
	const float Zoom = GameClient()->m_Camera.m_Zoom;
	Graphics()->MapScreen(Graphics()->MapScreenToWorld(Center.x, Center.y, 100, 100, 100, 0, 0,
		Graphics()->ScreenAspect(), Zoom));

	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 3.8f);
	const ColorRGBA Mint(0.45f, 0.92f, 0.80f, 1.0f);
	const ColorRGBA Ice(0.42f, 0.84f, 1.0f, 1.0f);
	const ColorRGBA Red(0.98f, 0.36f, 0.40f, 1.0f);
	const ColorRGBA Amber(0.98f, 0.72f, 0.34f, 1.0f);
	const ColorRGBA Crisp(0.95f, 0.98f, 1.0f, 1.0f);
	const bool Searching = PathSearching();
	const bool ShowNoRoute = m_NoRoute && !Searching;
	const ColorRGBA RouteColor = (ShowNoRoute || m_RetreatActive || NetworkUnreliable()) ? Amber :
		(m_Planner.UnfreezePlan() ? Ice : Mint);

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	if(g_Config.m_NullHandsOffRiskMap && m_RiskField.m_Active)
	{
		const auto View = Graphics()->GetScreen();
		for(const auto &Tile : m_vHeatTiles)
		{
			if(Tile.m_Pos.x + 32 < View.m_TopLeft.x || Tile.m_Pos.y + 32 < View.m_TopLeft.y || Tile.m_Pos.x > View.m_BottomRight.x || Tile.m_Pos.y > View.m_BottomRight.y) continue;
			ColorRGBA aColors[4];
			bool Draw = false;
			for(int I = 0; I < 4; ++I)
			{
				const float Risk = std::clamp(Tile.m_aRisk[I], 0.0f, 1.0f);
				const float Alpha = Risk > 0.02f ? (0.03f + Risk * 0.20f) * Tile.m_aCoverage[I] : 0;
				aColors[I] = ColorRGBA( 1.0f, 0.78f - Risk * 0.62f, 0.18f + Risk * 0.04f, Alpha);
				Draw |= Alpha > 0.005f;
			}
			if(!Draw) continue;
			Graphics()->SetColor4(aColors[0], aColors[1], aColors[3], aColors[2]);
			const IGraphics::CQuadItem Quad(Tile.m_Pos, vec2(32, 32));
			Graphics()->QuadsDrawTL(&Quad, 1);
		}
		for(const auto &Line : m_vHeatContours)
		{
			if(std::max(Line.m_A.x, Line.m_B.x) < View.m_TopLeft.x || std::min(Line.m_A.x, Line.m_B.x) > View.m_BottomRight.x ||
				std::max(Line.m_A.y, Line.m_B.y) < View.m_TopLeft.y || std::min(Line.m_A.y, Line.m_B.y) > View.m_BottomRight.y) continue;
			const vec2 Delta = Line.m_B - Line.m_A;
			if(length(Delta) < 0.01f) continue;
			const vec2 Normal = normalize(vec2(-Delta.y, Delta.x));
			const ColorRGBA Color = Line.m_Level < 0 ? ColorRGBA(0.67f, 0.53f, 1.0f, 0.48f) : ColorRGBA(1.0f, Line.m_Level > 0.5f ? 0.24f : 0.65f, 0.2f, 0.62f);
			const int Passes = Line.m_Level < 0 ? 1 : 2;
			for(int Pass = 0; Pass < Passes; ++Pass)
			{
				const vec2 Side = Normal * Zoom * (Pass == 0 && Passes == 2 ? 1.8f : 0.55f);
				Graphics()->SetColor(Pass == 0 && Passes == 2 ? Color.WithAlpha(0.07f) : Color);
				const IGraphics::CFreeformItem Segment(Line.m_A + Side, Line.m_B + Side, Line.m_A - Side, Line.m_B - Side);
				Graphics()->QuadsDrawFreeform(&Segment, 1);
			}
		}
	}

	// Minimalist drag-selection frame with subtle fill and corner brackets.
	if(m_SelectButton && m_BoxSelecting)
	{
		const vec2 At = SelectionWorld();
		const vec2 A(std::min(At.x, m_SelectStart.x), std::min(At.y, m_SelectStart.y));
		const vec2 B(std::max(At.x, m_SelectStart.x), std::max(At.y, m_SelectStart.y));
		const float W = B.x - A.x;
		const float H = B.y - A.y;
		const ColorRGBA Color = m_SelectButton == KEY_MOUSE_1 ? Red : Mint;
		Graphics()->SetColor(Color.WithAlpha(0.06f));
		const IGraphics::CQuadItem Fill(A.x, A.y, W, H);
		Graphics()->QuadsDrawTL(&Fill, 1);
		Graphics()->SetColor(Color.WithAlpha(0.45f));
		const float Line = std::max(0.5f, 0.75f * Zoom);
		const IGraphics::CQuadItem Border[] = {{A.x, A.y, W, Line}, {A.x, B.y - Line, W, Line},
			{A.x, A.y, Line, H}, {B.x - Line, A.y, Line, H}};
		Graphics()->QuadsDrawTL(Border, 4);
		const float Corner = std::min(8.0f * Zoom, std::min(W, H) * 0.35f);
		const float Thick = Line * 1.6f;
		if(Corner > 1.0f)
		{
			Graphics()->SetColor(Color.WithAlpha(0.92f));
			const IGraphics::CQuadItem aBrackets[8] = {
				{A.x, A.y, Corner, Thick}, {A.x, A.y, Thick, Corner},
				{B.x - Corner, A.y, Corner, Thick}, {B.x - Thick, A.y, Thick, Corner},
				{A.x, B.y - Thick, Corner, Thick}, {A.x, B.y - Corner, Thick, Corner},
				{B.x - Corner, B.y - Thick, Corner, Thick}, {B.x - Thick, B.y - Corner, Thick, Corner},
			};
			Graphics()->QuadsDrawTL(aBrackets, 8);
		}
	}

	if(g_Config.m_NullHandsOffPlanDraw)
	{
		const ColorRGBA PlanCol = m_Planner.UnfreezePlan() ? Ice : ColorRGBA(0.45f, 0.76f, 1.0f, 1.0f);
		for(size_t i = 1; i < m_vManeuverPreview.size(); ++i)
		{
			const vec2 From = m_vManeuverPreview[i - 1], To = m_vManeuverPreview[i];
			const vec2 Delta = To - From;
			if(length(Delta) < 0.01f)
				continue;
			const vec2 Side = normalize(vec2(-Delta.y, Delta.x)) * (0.75f * Zoom);
			const float Fade = 1.0f - 0.55f * ((float)i / (float)std::max<size_t>(1, m_vManeuverPreview.size()));
			Graphics()->SetColor(PlanCol.WithAlpha(0.75f * Fade));
			const IGraphics::CFreeformItem Segment(From + Side, To + Side, From - Side, To - Side);
			Graphics()->QuadsDrawFreeform(&Segment, 1);
		}
	}

	if(m_HasTarget)
	{
		const vec2 DisplayTarget = m_RetreatActive ? m_RetreatTarget : m_Rescuing ? m_RescuePoint : m_Target;
		const auto &vPoints = m_Path.DisplayPoints();
		if(vPoints.empty() && !m_NoRoute)
		{
			const int Local = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
			const vec2 From = GameClient()->m_aClients[Local].m_RenderPos;
			const vec2 Delta = DisplayTarget - From;
			if(length(Delta) > 16.0f)
			{
				const vec2 Normal = normalize(vec2(-Delta.y, Delta.x));
				const vec2 HaloSide = Normal * (1.8f * Zoom);
				const vec2 CoreSide = Normal * (0.55f * Zoom);
				Graphics()->SetColor(RouteColor.WithAlpha(0.08f));
				const IGraphics::CFreeformItem Halo(From + HaloSide, DisplayTarget + HaloSide, From - HaloSide, DisplayTarget - HaloSide);
				Graphics()->QuadsDrawFreeform(&Halo, 1);
				Graphics()->SetColor(RouteColor.WithAlpha(0.32f));
				const IGraphics::CFreeformItem Core(From + CoreSide, DisplayTarget + CoreSide, From - CoreSide, DisplayTarget - CoreSide);
				Graphics()->QuadsDrawFreeform(&Core, 1);
			}
		}
		if(vPoints.size() > 1)
		{
			const auto View = Graphics()->GetScreen();
			const auto Normal = [](vec2 Delta) { return normalize(vec2(-Delta.y, Delta.x)); };
			// Single-pass miter calculation for both faint halo and thin core (2x fewer normalizes per frame).
			const float HaloW = 2.0f * Zoom;
			const float CoreW = 0.72f * Zoom;
			const ColorRGBA HaloCol = RouteColor.WithAlpha(0.09f);
			const ColorRGBA CoreCol = RouteColor.WithAlpha(0.48f);
			for(const auto &Chunk : m_Path.DisplayChunks())
			{
				if(!Chunk.Visible(View.m_TopLeft, View.m_BottomRight, Zoom * 4)) continue;
				for(size_t i = Chunk.m_First; i < Chunk.m_End; ++i)
				{
					const vec2 A = vPoints[i - 1], B = vPoints[i];
					if(std::max(A.x, B.x) + Zoom * 4 < View.m_TopLeft.x || std::max(A.y, B.y) + Zoom * 4 < View.m_TopLeft.y ||
						std::min(A.x, B.x) - Zoom * 4 > View.m_BottomRight.x || std::min(A.y, B.y) - Zoom * 4 > View.m_BottomRight.y) continue;
					const vec2 In = Normal(B - A);
					const vec2 Previous = i > 1 ? Normal(A - vPoints[i - 2]) : In;
					const vec2 Out = i + 1 < vPoints.size() ? Normal(vPoints[i + 1] - B) : In;
					const vec2 PrevDir = i == 1 ? In : (Previous + In) * (1.0f / std::max(0.75f, 1.0f + dot(Previous, In)));
					const vec2 CurDir = (In + Out) * (1.0f / std::max(0.75f, 1.0f + dot(In, Out)));
					Graphics()->SetColor(HaloCol);
					const IGraphics::CFreeformItem Halo(A + PrevDir * HaloW, B + CurDir * HaloW, A - PrevDir * HaloW, B - CurDir * HaloW);
					Graphics()->QuadsDrawFreeform(&Halo, 1);
					Graphics()->SetColor(CoreCol);
					const IGraphics::CFreeformItem Core(A + PrevDir * CoreW, B + CurDir * CoreW, A - PrevDir * CoreW, B - CurDir * CoreW);
					Graphics()->QuadsDrawFreeform(&Core, 1);
				}
			}
			// Subtle ice-blue accent on planned unfreeze-jump bridges and landing tiles.
			for(const auto &Jump : m_Path.UnfreezeJumps())
			{
				const vec2 aArc[4] = {Jump.m_EntryPos, Jump.m_FreezePos, Jump.m_ExitPos, Jump.m_UnfreezePos};
				Graphics()->SetColor(Ice.WithAlpha(0.78f));
				for(int k = 0; k < 3; ++k)
				{
					const vec2 Delta = aArc[k + 1] - aArc[k];
					if(length(Delta) < 1.0f)
						continue;
					const vec2 Side = Normal(Delta) * (1.0f * Zoom);
					const IGraphics::CFreeformItem Bridge(aArc[k] + Side, aArc[k + 1] + Side, aArc[k] - Side, aArc[k + 1] - Side);
					Graphics()->QuadsDrawFreeform(&Bridge, 1);
				}
				// Minimal diamond reticle on the target TILE_UNFREEZE tile.
				const float R = 5.5f * Zoom;
				const float T = 0.85f * Zoom;
				const vec2 aPts[4] = {
					Jump.m_UnfreezePos + vec2(0.0f, -R),
					Jump.m_UnfreezePos + vec2(R, 0.0f),
					Jump.m_UnfreezePos + vec2(0.0f, R),
					Jump.m_UnfreezePos + vec2(-R, 0.0f),
				};
				Graphics()->SetColor(Ice.WithAlpha(0.85f));
				for(int k = 0; k < 4; ++k)
				{
					const vec2 P0 = aPts[k], P1 = aPts[(k + 1) & 3];
					const vec2 S = Normal(P1 - P0) * (T * 0.5f);
					const IGraphics::CFreeformItem Edge(P0 + S, P1 + S, P0 - S, P1 - S);
					Graphics()->QuadsDrawFreeform(&Edge, 1);
				}
			}
		}

		const int MarkerState = Searching ? 1 : (ShowNoRoute ? 2 : 0);
		DrawTargetMarker(DisplayTarget, Zoom, RouteColor, Pulse, LocalTime() - m_TargetPulseTime, MarkerState);
		if(m_RetreatActive)
			DrawRing(m_RetreatTarget, 12.0f * Zoom, 0.8f * Zoom, Amber.WithAlpha(0.55f));
	}

	// Minimalist precision selection cursor (clean crosshair + tiny dot; subtle ring when panning).
	const vec2 Cursor = SelectionWorld();
	if(m_CameraPanning)
	{
		DrawRing(Cursor, 5.5f * Zoom, 0.9f * Zoom, Crisp.WithAlpha(0.70f));
		DrawRing(Cursor, 0.0f, 1.2f * Zoom, Crisp.WithAlpha(0.90f));
	}
	else
	{
		DrawCrosshair(Cursor, 4.5f * Zoom, 2.2f * Zoom, 0.95f * Zoom, Crisp.WithAlpha(0.92f), true);
		DrawRing(Cursor, 0.0f, 1.0f * Zoom, Crisp.WithAlpha(0.92f));
	}

	// Subtle, native-looking enemy / friend indicators (no noisy duplicate text).
	for(int i = 0; i < MAX_CLIENTS; ++i)
	{
		if((!m_aEnemies[i] && !m_aMarked[i]) || !GameClient()->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const vec2 Pos = GameClient()->m_aClients[i].m_RenderPos;
		const bool ActiveTarget = i == m_Attack;
		const ColorRGBA RingCol = m_aEnemies[i] ? Red : Mint;
		const float Radius = ActiveTarget ? (29.5f + 1.0f * Pulse) : 26.5f;
		DrawRing(Pos, Radius, (ActiveTarget ? 0.9f : 0.65f) * Zoom, RingCol.WithAlpha(ActiveTarget ? 0.68f : 0.34f));
		if(ActiveTarget)
			DrawCrosshair(Pos, 4.0f * Zoom, Radius + 2.0f * Zoom, 0.9f * Zoom, RingCol.WithAlpha(0.75f));
	}
	Graphics()->QuadsEnd();
	if(m_HasTarget && ShowNoRoute && !m_RetreatActive && !m_Rescuing)
	{
		const char *pNoPath = Localize("no path");
		const float FontSize = 8.5f * Zoom;
		const float Width = TextRender()->TextWidth(FontSize, pNoPath);
		const vec2 LabelPos(m_Target.x - Width * 0.5f, m_Target.y + 13.0f * Zoom);
		TextRender()->TextColor(ColorRGBA(0.04f, 0.05f, 0.06f, 0.60f));
		TextRender()->Text(LabelPos.x + 0.7f * Zoom, LabelPos.y + 0.7f * Zoom, FontSize, pNoPath);
		TextRender()->TextColor(Amber.WithAlpha(0.82f));
		TextRender()->Text(LabelPos.x, LabelPos.y, FontSize, pNoPath);
		TextRender()->TextColor(TextRender()->DefaultTextColor());
	}
	Graphics()->MapScreen(Previous);
}

#else // NULL_BUILD_FLY

bool CFlyMode::HandsOffActive() const { return false; }
bool CFlyMode::HandsOffSpecSelectable() const { return false; }
void CFlyMode::UpdateHandsOff() {}
void CFlyMode::FinishHandsOffAttack() {}
void CFlyMode::NotifyPlayerDeath(int) {}
void CFlyMode::ApplyHandsOff(CNetObj_PlayerInput *pInput) const { (void)pInput; }
void CFlyMode::UpdateSelectionCamera(vec2 *) {}
bool CFlyMode::NavigateCombat(vec2, CNetObj_PlayerInput *, bool) { return false; }
bool CFlyMode::PlannedMotion(int, CNetObj_PlayerInput *) { return false; }
bool CFlyMode::NetworkUnreliable() const { return false; }
void CFlyMode::AssistFriend(CNetObj_PlayerInput *) {}
void CFlyMode::UpdateRescue() {}
void CFlyMode::DriveRescue(CNetObj_PlayerInput *) {}
int CFlyMode::CheckCommittedPlan(CNullSim *, const CNetObj_PlayerInput &, int, int) { return -1; }

// Plus feature absent from this build. Empty framework stubs so the component still links;
// the flight planner and mover are not compiled at all.
void CFlyMode::OnReset() {}
void CFlyMode::OnMapLoad() {}
void CFlyMode::OnRender() {}
bool CFlyMode::OnInput(const IInput::CEvent &Event)
{
	(void)Event;
	return false;
}
bool CFlyMode::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	(void)x;
	(void)y;
	(void)CursorType;
	return false;
}
void CFlyMode::SetHeld(bool On)
{
	(void)On;
}
void CFlyMode::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy)
{
	(void)pInput;
	(void)Dummy;
}

#endif // NULL_BUILD_FLY
