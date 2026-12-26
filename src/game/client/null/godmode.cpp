// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "godmode.h"
#include "authorized_input.h"
#include "hands_off.h"
#include "tier.h"

#include <base/math.h>
#include <base/time.h>
#include <base/mem.h>

#include <engine/graphics.h>
#include <engine/shared/client_profile.h>
#include <engine/config.h>
#include <engine/demo.h>
#include <engine/map.h>
#include <engine/shared/config.h>
#include <engine/textrender.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/laser.h>
#include <game/client/prediction/entities/projectile.h>
#include <game/client/projectile_data.h>
#include <game/collision.h>

#include <base/io.h>
#include <base/log.h>

#include <engine/storage.h>

#include <algorithm>
#include <cmath>

namespace {

constexpr int NRX_DEFENSE_US = 5000;
constexpr int NRX_RESCUE_RESERVE_US = 3000;

// A step in velocity big enough that something acted on the tee rather than the
// tee acting on itself. Nothing a player can press moves them this much in one
// tick from a standing start; a hammer, a blast or a hook catching all do.
constexpr float SHOCK_THRESHOLD = 6.0f;

// How long after firing a grenade of our own the boost it throws still counts as ours,
// in ticks. The shell-in-air check is exact while the shell exists but can miss the
// launch itself, so a recent grenade owns whatever step it puts in our velocity for
// this long - long enough to cover the flight, the blast and the coast off it. It only
// suppresses holding-your-ground, never the survival search, so a generous window
// costs nothing but a moment of not being hauled back onto a spot we left on purpose.
constexpr int OWN_BOOST_TICKS = 20;

// What dropping a hook the player has in somebody else is worth, in the same
// units as the rest of the deviation - one key changed is one. Three, because it
// is not one key: it is the fight they are currently having.
constexpr float HOOK_OWNERSHIP_COST = 3.0f;

// Close enough that swinging back is worth a rollout. Whether the swing connects
// is settled by playing it out with the real physics; this only decides whether
// the option is worth generating. The real hammer reaches about a tee and a half.
constexpr float HAMMER_COUNTER_RANGE = 90.0f;

// How fast something has to be carrying the tee off its ground before resisting
// is worth a search. Measured outward from the anchor, so drifting back towards
// it never counts.
constexpr float KNOCKBACK_MIN_SPEED = 2.0f;

// Where the black box is written. Beside the settings, so it is somewhere the
// player can already find, and appended so several deaths sit side by side.
const char *TRACE_FILE = "null_trace.txt";

/**
 * How much of the world is worth copying, capped by what can actually arrive.
 *
 * The settings below are numbers somebody picked; the lookahead is not. Nothing
 * can reach us from further away than it can travel before the window is over, so
 * everything past that is copied several hundred times a tick to make no
 * difference to any answer - and that copy is a new and a delete PER ENTITY per
 * rollout, because CGameWorld::CopyWorld builds every entity with its copy
 * constructor and the destination clears itself first.
 *
 * That is the whole mechanism behind "some places make it stutter". It is not the
 * geometry, it is the entity count: a room with a plasma turret in it, or a
 * corridor lined with pickups, multiplies a per-rollout cost by however many of
 * them happen to be within a radius that was never derived from anything.
 *
 * The numbers are the ones the game already uses. A tee runs at about ten units a
 * tick and is thrown at rather more; a shell covers twenty; a rope reaches its own
 * length on top of wherever its owner got to. And these are only ever CAPS, so a
 * setting can still ask for less - it just can no longer ask for more world than
 * can possibly matter.
 */
float NullReachIn(float PerTick, float Extra)
{
	return (float)g_Config.m_NullGodModeHorizon * PerTick + Extra;
}

float NullSimRadius()
{
	return std::min((float)g_Config.m_NullGodModeSimRadius, NullReachIn(20.0f, 160.0f));
}

float NullWeaponRadius()
{
	return std::min((float)g_Config.m_NullGodModeWeaponRadius, NullReachIn(24.0f, 200.0f));
}

float NullPlayerRadius()
{
	// A tee, plus the rope it carries with it. The hook length is a tuning value and
	// this is a budget rather than a rule, so the tuned default is used - being
	// wrong about it costs a few tiles of margin, not a decision.
	return std::min((float)g_Config.m_NullGodModePlayerRadius, NullReachIn(20.0f, 380.0f + 200.0f));
}

// The normal watch already found a failure. Replay the same held input
// through that tick without foreign shots. Keep players, their hooks, map
// physics and our own boosts identical. Only edit the disposable working copy.
bool ExternalShotAdvancesFailure(CNullSim &Sim, const CNetObj_PlayerInput &Held, int FailureTick, bool FailOnFreeze)
{
	Sim.Rewind();
	if(!Sim.Char())
		return false;
	auto *pWorld = Sim.Char()->GameWorld();
	const int Local = Sim.Char()->GetCid();
	for(int Type : {CGameWorld::ENTTYPE_PROJECTILE, CGameWorld::ENTTYPE_LASER})
	{
		for(CEntity *p = pWorld->FindFirst(Type), *pNext; p; p = pNext)
		{
			pNext = p->TypeNext();
			if(Type == CGameWorld::ENTTYPE_PROJECTILE)
			{
				if(static_cast<CProjectile *>(p)->GetOwner() != Local)
					p->Destroy();
			}
			else
			{
				auto *pLaser = static_cast<CLaser *>(p);
				if(pLaser->GetOwner() != Local && pLaser->GetEnergy() > 0.f)
					p->Destroy();
			}
		}
	}
	CNullPlanner::COutcome Without;
	const bool Survived = CNullPlanner::Survives(&Sim, Held, FailureTick + 1, FailOnFreeze, &Without);
	Sim.Rewind();
	return Survived;
}
} // namespace

void CGodMode::OnReset()
{
	m_AnswerTarget = -1;
	m_LegitAvoid.Reset();
	m_vVisualFrames.clear();
	m_vSceneFrames.clear();
	m_VisualSceneActive = false;
	m_VisualScenePlayed = false;
	m_VisualRevision = m_Planner.VisualRevision();
	m_Planner.CaptureVisuals(false);
	m_Sim.Clear();
	m_HasOutput = false;
	m_LastThinkTick = -1;
	m_NrxDefenseSlot = m_NrxDefenseClient = -1;
	m_NrxShotThreat = false;
	m_Forecast = {};
	m_CorrectionTick = -1000;
	m_RescueJumpTick = m_RescueHookTick = -1;
	m_EarlyRescue = false;
	m_Engaged = false;
	m_Watching = false;
	m_Watch = CNullPlanner::COutcome();
	m_React = 0;
	m_Doomed = false;
	m_Urgent = false;
	m_HasVeto = false;
	m_AutonomousJumpTick = -1;
	m_AutonomousPlanSafe = false;
	m_HookFatal = false;
	m_PendingFireWeapon = -1;
	m_RestoreWeapon = -1;
	m_Firing = false;
	m_LetGo = false;
	m_Cut = 0;
	m_LastVelTick = -1;
	m_LastJumpedTick = -1000;
	m_OwnShellTick = m_ShoveTick = -1000;
	m_OwnShell = m_Resisting = false;
	m_HookerId = -1;
	m_HookCounterLatched = false;
	m_RestoreTick = -1;
	m_AutoWanted = 0;
	m_WasFrozen = m_WasAlive = false;
	m_LastSlowDumpTick = m_LastDumpTick = -1000;
	m_TraceHead = m_TraceCount = 0;
	m_Planner.DropPlan();
	m_Shock = 0.0f;
	m_HookCommit = 0;
	m_HookOpportunistic = false;
	m_CutCommit = 0;
	m_HookAimNeeded = false;
	m_HasLast = false;
	m_HookAge = 0;
	// Not merely zeroed: the origin is a valid coordinate, so a stale anchor and an
	// unset one have to be distinguishable or the next map inherits this one's.
	m_HasHold = false;
	m_PlanTick = 0;
	m_PlanLen = 0;
	m_Reason = REASON_NONE;
}

void CGodMode::OnConsoleInit()
{
	if(!m_IsForDummy)
		ConfigManager()->RegisterCallback([](IConfigManager *pConfig, void *pUser) {
			static_cast<CGodMode *>(pUser)->m_AvoidModes.SaveConfig(pConfig);
		}, this);
	// Only the tee-facing instance owns the recording command. Two instances registering
	// the same name asserts, and the black box is one tee's story anyway - the dummy
	// instance shares neither the command nor the file.
	if(m_IsForDummy)
		return;
	Console()->Register("null_rescue_capture", "", CFGFLAG_CLIENT, ConCaptureVisualScene, this, "Keep the latest real rescue calculation for a demo scene (this session only)");
	Console()->Register("null_rescue_scene", "", CFGFLAG_CLIENT, ConPlayVisualScene, this, "Pause a matching demo, reveal the captured calculation, then resume");
	Console()->Register("rescue_scene", "", CFGFLAG_CLIENT, ConPlayVisualScene, this, "Replay the saved rescue calculation in the matching demo");
	Console()->Register("null_rescue_scene_stop", "", CFGFLAG_CLIENT, ConStopVisualScene, this, "Stop the rescue scene and restore previous demo pause state");
	Console()->Register("null_delete_blackbox", "", CFGFLAG_CLIENT, ConDeleteBlackBox, this,
		"Delete the god mode recording and start a fresh one");
	Console()->Register("null_trace_dump", "", CFGFLAG_CLIENT, [](IConsole::IResult *, void *pUser) {
		auto *pThis = static_cast<CGodMode *>(pUser);
		if(OpenKrx::NullProfileActive() && pThis->m_TraceCount)
			pThis->DumpTrace("manual");
	}, this, "Save the recent Avoid trace");
	Console()->Register("null_trace_clear", "", CFGFLAG_CLIENT, ConDeleteBlackBox, this, "Clear the saved Avoid trace");
}

bool CGodMode::NrxPvp() const
{
	return !m_IsForDummy && OpenKrx::NrxProfileActive();
}

bool CGodMode::NrxDefenseEnabled() const
{
	return NrxPvp() && g_Config.m_AvoidAgentType == 2 && g_Config.m_AvoidFreeze &&
		(g_Config.m_NullGodModeKnockback || g_Config.m_NullGodModeWeapons || g_Config.m_NullGodModeHammerDodge ||
			g_Config.m_NullGodModeAvoidRocket || g_Config.m_NullGodModeHookCounter) &&
		!GameClient()->m_Menus.IsActive() && !GameClient()->m_Tas.Active() &&
		!g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay && !OpenKrx::NrxFlySelected();
}

void CGodMode::ReleaseNrxHook()
{
	m_HookCommit = 0;
	m_HookOpportunistic = false;
	m_HookAimNeeded = false;
	if(m_HasOutput && m_Output.m_Hook)
	{
		m_HasOutput = m_HasLast = false;
		m_PlanTick = m_PlanLen = 0;
		m_Planner.DropPlan();
	}
}

// Only propose motion. Blatant evaluates the actual packet, and Rocket Save owns rescue fire.
bool CGodMode::ProposeDefense(CNetObj_PlayerInput &Input, bool HookReserved)
{
	const int Age = Client()->PredGameTick(g_Config.m_ClDummy) - m_LastThinkTick;
	if(!NrxDefenseEnabled() || !m_Watching || Age < 0 || Age > 1 ||
		m_NrxDefenseSlot != g_Config.m_ClDummy || m_NrxDefenseClient != GameClient()->m_aLocalIds[g_Config.m_ClDummy])
		return false;
	if(!m_HasOutput && m_HookCommit > 0 && !HookReserved && !Input.m_Hook && !(Input.m_Fire & 1))
	{
		Input.m_Hook = 1;
		if(m_HookAimNeeded)
		{
			Input.m_TargetX = m_HookAimX;
			Input.m_TargetY = m_HookAimY;
		}
		return true;
	}
	// Think runs before the next packet. A changed key invalidates the
	// shot-only prediction, even when the previous decision is one tick old.
	const bool Shots = m_NrxShotThreat && g_Config.m_NullGodModeWeapons &&
		Input.m_Direction == m_NrxShotInput.m_Direction && Input.m_Jump == m_NrxShotInput.m_Jump &&
		Input.m_Hook == m_NrxShotInput.m_Hook;
	if(!m_HasOutput || (!Knockback() && !Dodging() && !(m_Hooked && EffHookCounter()) && !Shots))
		return false;
	Input.m_Direction = m_Output.m_Direction;
	Input.m_Jump |= m_Output.m_Jump;
	if(!HookReserved && !Input.m_Hook && !(Input.m_Fire & 1) && m_Output.m_Hook)
	{
		Input.m_Hook = 1;
		Input.m_TargetX = m_Output.m_TargetX;
		Input.m_TargetY = m_Output.m_TargetY;
	}
	return true;
}

bool CGodMode::Armed() const
{
	if(GameClient()->m_NullHud.SuspendAvoid())
		return false;
	if(m_IsForDummy)
#if NULL_BUILD_DUMMY
		return !GameClient()->DummyHookHeld() && (g_Config.m_NullGodModeDummy || (OpenKrx::NrxProfileActive() && g_Config.m_NullSerialKillerDummy)) &&
			(!OpenKrx::NrxProfileActive() || (!OpenKrx::NrxManualDummy() && !GameClient()->NrxPairFlyOwnsDummy() &&
				!GameClient()->m_Tas.Active() && !g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay)) &&
		       GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DUMMY);
#else
		// Running the survival stack on the dummy is Elite; not compiled into this build,
		// so the dummy instance is never armed here.
		return false;
#endif
	if(NrxPvp())
		return NrxDefenseEnabled();
	return g_Config.m_NullGodMode != 0 || GameClient()->m_FlyMode.HandsOffActive();
}

bool CGodMode::EffFailOnFreeze() const
{
	// Freeze is death for any dummy. The player can free the
	// steered tee from freeze; a tee standing on its own cannot free itself, so it sits
	// there frozen and dies - which is exactly the "protects itself a while, then walks
	// into freeze and kills itself" that a lone dummy was doing. So a dummy avoids
	// freeze whatever the price setting says, and the watch steps in for it the same way
	// it steps in for a kill tile. The steered tee still obeys the price: freeze there
	// is the player's own call, and they can get themselves out of it.
	return g_Config.m_NullGodModeFreezeCost > 0 || m_IsForDummy || m_WasHandsOff;
}

float CGodMode::EffFreezeCost() const
{
	// And it is priced into the plans, not merely refused by the watch, so that given
	// two ways to survive the one that grazes freeze is not the one chosen. A firm price
	// for any dummy, so it prefers dry ground; the setting as written for the steered tee.
	if(m_IsForDummy || m_WasHandsOff)
		return std::max((float)g_Config.m_NullGodModeFreezeCost, 100.0f);
	return (float)g_Config.m_NullGodModeFreezeCost;
}

int CGodMode::EffKnockback() const
{
	// Holding your ground is a paid feature, so it is off for an account without it
	// however the config reads - the runtime half of the menu lock, so a cvar set from
	// the console or a shared profile still cannot switch it on.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HOLDING))
		return 0;
	return g_Config.m_NullGodModeKnockback;
}

int CGodMode::EffHookCounter() const
{
	// Gated on the Serial-Killer licence, the Elite combat grant - so it is off for an
	// account without it however the cvar reads (the runtime half of the menu lock), and
	// its gameplay is compiled out below Elite. A separate toggle from Serial itself: it
	// answers being hooked, and runs whether or not the killer is switched on.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_SERIAL))
		return 0;
	return g_Config.m_NullGodModeHookCounter;
}

int CGodMode::EffReact() const
{
	// Nerfing free by react/horizon backfired: react 8 / horizon 20 turned out to survive
	// gores BETTER than the defaults, not worse (the default over-intervenes; reacting
	// later and watching less lets the player flow). Those values are kept as a good
	// preset, not a nerf - see the memory note - so this is back to the setting, and the
	// real free nerf lives where it belongs, in what a rescue is ALLOWED to do (no rope).
	return g_Config.m_NullGodModeReact;
}

int CGodMode::EffHorizon() const
{
	return g_Config.m_NullGodModeHorizon;
}

bool CGodMode::Deep() const
{
	// Gated on the tuning tier like every other "how it searches" number: the whole
	// point is it does not run for someone whose config merely says so.
	return g_Config.m_NullGodModeDeep && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE_TUNE);
}

int CGodMode::EffPlanHorizon() const
{
	// The deeper horizon while deep, but never shorter than the ordinary one, so the
	// setting can only ever add depth. A rescue is only a believable account of the
	// future for so long, so this is a longer look, not an unbounded one - enough to
	// see the second and third move of a crowd escape.
	if(Deep())
		return std::max(g_Config.m_NullGodModeDeepHorizon, g_Config.m_NullGodModePlanHorizon);
	return g_Config.m_NullGodModePlanHorizon;
}

int CGodMode::EffChain() const
{
	// More continuations chained from the survivors while deep, so more of the "step
	// out and then hook" pairs a crowd needs actually get looked at. Off (0) stays off -
	// deep does not switch chaining on, it only widens it where it already runs - and
	// it never narrows below the ordinary setting.
	const int Chain = g_Config.m_NullGodModeChain;
	if(Deep() && Chain > 0)
		return std::max(g_Config.m_NullGodModeDeepChain, Chain);
	return Chain;
}

float CGodMode::EffHookCost() const
{
	// The free nerf, dialled back from a wall to a lean. Taking the rope away entirely
	// left free flailing with jumps and dying; so the rope stays, but on free it is
	// priced high enough that a rescue reaches for it last and walks out wherever walking
	// works at all. It will still throw when a throw is the only thing that lives -
	// survival always wins - so the tee is not helpless, only worse at the saves that
	// wanted a confident early hook, which is exactly the difference a paid tier should
	// buy. The paid account gets the configured price it can tune.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE_TUNE))
		return std::max((float)g_Config.m_NullGodModeHookCost, 4000.0f);
	return (float)g_Config.m_NullGodModeHookCost;
}

int CGodMode::EffKnockbackGrip() const
{
	return g_Config.m_NullGodModeKnockbackGrip;
}

void CGodMode::ConDeleteBlackBox(IConsole::IResult *pResult, void *pUserData)
{
	CGodMode *pThis = (CGodMode *)pUserData;

	// The ring goes with the file.
	//
	// It holds the ticks either side of this moment, and they belong to the run
	// being thrown away. Left in place, the first record written to the fresh file
	// would be half old - which is the one thing a recording must never be, since
	// the whole reason it exists is that nobody can tell by eye.
	pThis->m_TraceHead = 0;
	pThis->m_TraceCount = 0;
	pThis->m_LastDumpTick = -1000;
	pThis->m_LastSlowDumpTick = -1000;

	// Both boxes: the steered tee's and the dummy's. Deleting one and leaving the other
	// is how a "fresh" recording ends up half old on the tee you forgot about.
	const bool Removed = pThis->Storage()->RemoveFile(TRACE_FILE, IStorage::TYPE_SAVE);
	const bool RemovedDummy = pThis->Storage()->RemoveFile("null_trace_dummy.txt", IStorage::TYPE_SAVE);
	if(Removed || RemovedDummy)
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/god", "black box deleted");
	else
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/god", "no black box to delete");
}

bool CGodMode::FinishMotion(int Step, const CNetObj_PlayerInput &Held, CNetObj_PlayerInput &Out)
{
	if(!OwnsMovement())
		return false;
	if(m_CutCommit > 0)
	{
		Out = Step < m_CutCommit ? ApplyCut(Held, m_CutKeys) : Held;
		return Step <= m_CutCommit;
	}
	const int Age = m_PlanTick + Step - 1;
	if(!m_HasOutput || m_PlanTick <= 0 || Age >= m_PlanLen || Age >= m_Planner.PlanTicks())
		return false;
	Out = m_Planner.PreviewInput(Held, Age);
	return true;
}

int CGodMode::FinishSafetyTicks() const
{
	return Armed() ? g_Config.m_NullGodModeVetoFire : 0;
}

bool CGodMode::CanAnswerRocket(const CNetObj_PlayerInput &Input, int Weapon, int Target)
{
	// An optional counter must not borrow a manual press, change weapons,
	// or take over the other tee. Check again at send time.
	auto *pClient = GameClient();
	if(NrxPvp() || m_IsForDummy || m_WasHandsOff || m_RestoreWeapon >= 0 || !g_Config.m_NullGodModeRocketDodge ||
		!g_Config.m_NullGodModeRocketAnswer || !g_Config.m_NullGodModeWeapons ||
		!((Weapon == WEAPON_GRENADE && g_Config.m_NullGodModeGrenade) ||
			(Weapon == WEAPON_HAMMER && g_Config.m_NullGodModeHammer)) ||
		pClient->m_NullSerial.Driving() || pClient->m_Chat.IsActive() || pClient->m_Menus.IsActive() ||
		Input.m_Hook || (Input.m_Fire & 1) || (Input.m_WantedWeapon && Input.m_WantedWeapon != Weapon + 1))
		return false;
	const int Slot = g_Config.m_ClDummy;
	if(pClient->m_Controls.m_aPhysicalFire[Slot] ||
		Target < 0 || Target >= MAX_CLIENTS || Target == pClient->m_aLocalIds[!Slot] ||
		!pClient->m_Snap.m_aCharacters[Target].m_Active || pClient->m_aClients[Target].m_Friend)
		return false;
	const auto &Last = pClient->m_Controls.m_aLastData[Slot];
	if(Last.m_Fire != Input.m_Fire || Last.m_NextWeapon != Input.m_NextWeapon ||
		Last.m_PrevWeapon != Input.m_PrevWeapon || Last.m_WantedWeapon != Input.m_WantedWeapon)
		return false;
	const int Cid = pClient->m_aLocalIds[Slot];
	auto *pSelf = Cid >= 0 && Cid < MAX_CLIENTS ? pClient->NullPredictionWorld(Slot).GetCharacterById(Cid) : nullptr;
	const auto *pSnap = pClient->m_Snap.m_pLocalCharacter;
	const auto *pOther = pClient->NullPredictionWorld(Slot).GetCharacterById(Target);
	return pSelf && pOther && pOther->GetActiveWeapon() == WEAPON_GRENADE && pSelf->CanCollide(Target) &&
		pSnap && pClient->m_Snap.m_LocalClientId == Cid && pSnap->m_Weapon == Weapon &&
		pSelf->GetActiveWeapon() == Weapon && pSelf->GetReloadTimer() == 0 &&
		pSelf->m_FreezeTime == 0 && pSelf->GetWeaponAmmo(Weapon) != 0;
}

void CGodMode::ManualWeapon()
{
	if(m_Reason == REASON_ROCKET && m_PendingFireWeapon >= 0)
	{
		m_PendingFireWeapon = -1;
		m_HasOutput = m_Firing = false;
	}
	m_RestoreWeapon = -1;
	m_AutoWanted = 0;
	m_RestoreTick = -1;
}

void CGodMode::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy)
{
	SyncAvoidMode();
	if(m_RestoreWeapon >= 0 && (!g_Config.m_NullGodModeAutoWeapon || !g_Config.m_NullGodModeRestoreWeapon || !Armed()))
		ManualWeapon();
	// Deliberately does no work. CClient::SendInput() samples the timestamp it
	// will record for this input *before* calling in here, then packs and sends
	// the packet afterwards, so anything spent on this call leaves the packet late
	// while claiming it was made on time. The server's timing reply then reads
	// that delay as network latency and the client answers by raising the
	// prediction margin. Searching here cost several milliseconds every single
	// input and inflated prediction by multiples.
	//
	// The decision is made in Think(), off the send path, and only applied here.
	if(!Armed() || !GameClient()->m_NullAuth.ModuleReady() || Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_NEVERDIE, true, CNullAuth::FEATURE_DUMMY> AuthorizedInput(GameClient()->m_NullAuth, pInput, m_IsForDummy, !m_IsForDummy && g_Config.m_NullAvoidMode != CNullAvoidModes::GOD);
	if(!m_IsForDummy && !GameClient()->m_FlyMode.HandsOffActive() && g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT)
	{
		m_LegitAvoid.Apply(pInput);
		return;
	}

	// WantedWeapon persists in the input buffer. Our own request to switch
	// must survive until prediction sees the switch, even on repeated polls.
	if(m_RestoreWeapon >= 0)
	{
		const int Tick = Client()->PredGameTick(Dummy);
		const int Cid = GameClient()->m_aLocalIds[Dummy];
		auto *pMe = Cid >= 0 && Cid < MAX_CLIENTS ?
			GameClient()->NullPredictionWorld(Dummy).GetCharacterById(Cid) : nullptr;
		const int Wanted = pInput->m_WantedWeapon;
		if(!pMe || !pMe->GetWeaponGot(m_RestoreWeapon) || Tick < m_RestoreTick ||
			Tick - m_RestoreTick > 2 * Client()->GameTickSpeed() ||
			(Wanted && Wanted != m_AutoWanted && Wanted != m_RestoreWeapon + 1))
			ManualWeapon();
		else if(pMe->GetActiveWeapon() != m_RestoreWeapon)
			pInput->m_WantedWeapon = m_RestoreWeapon + 1;
		else if(Wanted != m_AutoWanted || Tick > m_RestoreTick + 2)
		{
			if(Wanted == m_AutoWanted)
				pInput->m_WantedWeapon = m_RestoreWeapon + 1;
			ManualWeapon();
		}
	}

	if(m_Reason == REASON_ROCKET && m_PendingFireWeapon >= 0 &&
		(!CanAnswerRocket(*pInput, m_PendingFireWeapon, m_AnswerTarget) ||
			(pInput->m_Direction && pInput->m_Direction != m_Output.m_Direction) ||
			(pInput->m_Jump && !m_Output.m_Jump) ||
			static_cast<unsigned>(pInput->m_Fire) + CNullPlanner::FIRE_STEP != static_cast<unsigned>(m_Output.m_Fire) ||
			pInput->m_NextWeapon != m_Output.m_NextWeapon || pInput->m_PrevWeapon != m_Output.m_PrevWeapon))
	{
		m_PendingFireWeapon = -1;
		m_HasOutput = m_Firing = false;
	}

	if(m_HasVeto && !m_HasOutput)
	{
		const int Direction = std::clamp(pInput->m_Direction, -1, 1);
		if(m_aDirectionFatal[Direction + 1])
			pInput->m_Direction = 0;

		// Not jumping is always available, so this one needs no fallback. Neither
		// is not hooking, and the hook needs this more than anything else does:
		// tapped keys are what the gap between deciding and sending is blind to,
		// and a right click into freeze is over before Think has seen it once.
		if(m_JumpFatal)
			pInput->m_Jump = 0;
		if(m_HookFatal)
			pInput->m_Hook = 0;

		// The shot, and it takes two lines rather than one because fire is a counter
		// and not a key.
		//
		// Zeroing it is meaningless - the server reads the difference between
		// consecutive inputs, so any value it has not seen before is a press. What
		// stops a shot is sending the value that already went out, unchanged. And
		// the parity has to go with it: an odd counter means the button is down, and
		// the grenade is full auto, so a held odd value fires again by itself every
		// time the weapon reloads without anything ever being stepped. Bumped even
		// once, the button reads as released and stays released while the veto does.
		//
		// It heals on its own afterwards. The key bindings write this field
		// directly, and the next press finds it even and steps it back to odd, so
		// the cost of a refused shot is that it has to be pressed again - which is
		// what a refusal is.
		if(m_FireFatal)
		{
			// Combat and boost run after this filter. Use the final packet
			// for this tee, including a possible wrap from 63 to 0 on release.
			const unsigned Last = m_IsForDummy ? GameClient()->m_LastDummyPacket.m_Fire :
				GameClient()->m_Controls.m_aLastData[Dummy].m_Fire;
			pInput->m_Fire = (Last + (Last & 1U)) & INPUT_STATE_MASK;
		}
	}

	if(!m_HasOutput)
	{
		// Hold a one-tick rescue jump for one more sample only if the
		// predicted air jump is already latched and spent. Do this before
		// combat checks so they see the actual input, including the latch.
		const int Previous = Client()->PredGameTick(Dummy) - 1;
		if(m_RescueJumpTick == Previous && Previous >= 0 && m_Forecast.m_Tick == Previous &&
			m_Forecast.m_Slot == Dummy && m_Forecast.m_Id == GameClient()->m_aLocalIds[Dummy] &&
			!m_CutCommit && !(m_HasVeto && m_JumpFatal) && m_Forecast.m_Jumped == 3 &&
			m_Forecast.m_Vel.y < 0.0f && GameClient()->m_Controls.m_aLastData[Dummy].m_Jump &&
			!GameClient()->m_Controls.m_PhysicalJump && m_Watching && LiveAvoid())
			pInput->m_Jump = 1;

		// The rest of a rescue's hook, on the ticks god mode is otherwise standing
		// aside. A plan that throws a hook is scored over the ticks it holds one,
		// and only its first tick is ever sent - so without this the throw is
		// released before it has pulled, the tee falls back into the trouble it was
		// pulled out of, and the next tick throws another. That loop is what the
		// up-down-up-down is, and each turn of it hands the tee more speed than the
		// last.
		//
		// Another lookup and nothing else. Whether holding on is still right was
		// settled in Think(), which asked the whole watch about this exact input.
		// The rest of a release, before the rest of a throw: a cut that took the
		// rope has to win over a debt that was holding it, or the two undo each
		// other every tick.
		if(m_CutCommit > 0)
		{
			if(m_CutKeys & CUT_HOOK)
				pInput->m_Hook = 0;
			if(m_CutKeys & CUT_JUMP)
				pInput->m_Jump = 0;
			if(m_CutKeys & CUT_DIRECTION)
				pInput->m_Direction = 0;
			return;
		}

		if(m_HookCommit > 0)
		{
			pInput->m_Hook = 1;
			// The crosshair only while the rope is still in the air. Once it has
			// bitten, where it is pointed changes nothing about the physics and
			// everything about where the player is looking.
			if(m_HookAimNeeded)
			{
				pInput->m_TargetX = m_HookAimX;
				pInput->m_TargetY = m_HookAimY;
			}
		}
		return;
	}

	const auto HeldBeforeRescue = *pInput;
	// Movement is taken over wholesale.
	// Bias() is exactly 0 on a paid, armed session, so the taken-over aim is the one the plan
	// scored; on a patched-unarmed run it is the delayed, wandering drift seeded in the watch, so
	// the survival hook/aim pulls off its mark now and then and the "god mode" quietly stops saving.
	const float B = GameClient()->m_NullAuth.Bias();
	pInput->m_Direction = m_Output.m_Direction;
	pInput->m_Jump = m_Output.m_Jump;
	pInput->m_Hook = m_Output.m_Hook;
	pInput->m_TargetX = m_Output.m_TargetX + (int)(B * 200.0f);
	pInput->m_TargetY = m_Output.m_TargetY - (int)(B * 200.0f);

	// Firing is not, except when the plan that won was one that fires.
	//
	// One step, once. What makes that enough is that pInput is not a fresh input
	// built from the player's keys - it is CControls::m_aInputData, the client's
	// own running copy, which is edited in place and kept from tick to tick. A
	// step added to it is therefore already permanent, and the counter carries on
	// from the new value by itself.
	//
	// It also means nothing here may ever use +=' on a running total. An earlier
	// version kept an offset and re-applied it on every input, reasoning that a
	// step once taken must not be dropped. Against a persistent counter that adds
	// the offset again every tick, so the counter climbs without stopping and the
	// server reads an unbroken stream of presses - which is a weapon firing
	// continuously and forever.
	if(m_PendingFireWeapon >= 0)
	{
		// The weapon the plan chose, which auto-weapon may make one that is not in hand.
		// Read the character here rather than trust a flag from Think(): the reload runs
		// down every tick, so whether the swap can complete THIS tick is a fact only
		// this tick has - and it is two derefs, which the send-path budget can carry.
		const int ClientId = GameClient()->m_aLocalIds[Dummy];
		const CCharacter *pSelf = ClientId >= 0 && ClientId < MAX_CLIENTS ?
						  GameClient()->NullPredictionWorld(m_IsForDummy ? !g_Config.m_ClDummy : g_Config.m_ClDummy).GetCharacterById(ClientId) :
						  nullptr;
		const int Active = pSelf != nullptr ? pSelf->GetActiveWeapon() : m_PendingFireWeapon;

		m_AutoWanted = m_PendingFireWeapon + 1;
		if(Active != m_PendingFireWeapon)
		{
			// A rescue is about to take us off the weapon in hand - remember it, so the
			// restore above can put it back once the danger is over. Only the first switch
			// of a rescue records it; the weapon we are leaving now is the player's own.
			if(g_Config.m_NullGodModeAutoWeapon && g_Config.m_NullGodModeRestoreWeapon &&
				m_RestoreWeapon < 0 && Active >= 0 && Active < WEAPON_NINJA)
			{
				m_RestoreWeapon = Active;
				m_RestoreTick = Client()->PredGameTick(Dummy);
			}

			// Not the weapon we want yet: ask for the switch and hold the shot. The swap
			// does NOT take on the tick it is asked for - the engine reads the wanted
			// weapon out of m_Input, set a tick behind the switch that runs off it - so a
			// shot fired now leaves the OLD weapon, which is exactly the "it will not use
			// a weapon it is not holding" symptom. The request is made here on the real
			// input; the search re-runs every tick a switch is pending (never committed),
			// so the shot returns next tick, by which point the weapon has changed under
			// us and the press finally lands on the one we asked for.
			pInput->m_WantedWeapon = m_PendingFireWeapon + 1;
		}
		else
		{
			// The weapon is in hand - fire it. But pin it to that weapon for this one tick, or a
			// weapon switch the player happens to be making on the very same tick lands first and the
			// shot leaves the wrong barrel. CCharacter::HandleWeaponSwitch runs before FireWeapon and
			// a direct m_WantedWeapon overrides any Next/Prev press that tick (see character.cpp), so
			// this both cancels the player's mid-switch for this instant and guarantees the rescue
			// shot - the rocket boost we are staking our life on - fires the weapon we checked was in
			// hand. It is only ever set on the tick god mode actually fires, so the player keeps full
			// control of weapon switching every other tick; this is the momentary lock, nothing more.
			pInput->m_WantedWeapon = m_PendingFireWeapon + 1;
			pInput->m_Fire += CNullPlanner::FIRE_STEP;
			// Only re-aim the grenade that Avoid already committed to firing.
			if(!m_IsForDummy && m_Reason != REASON_ROCKET && g_Config.m_NullGrenadeBoost && Active == WEAPON_GRENADE)
				GameClient()->m_NullCombat.ApplyGrenadeBoost(*pInput, HeldBeforeRescue, Dummy, true);
		}
		m_PendingFireWeapon = -1;
	}
}

bool CGodMode::JumpCutSurvives(CNullSim &Sim, CNetObj_PlayerInput Input)
{
	CNullPlanner::COutcome Outcome;
	Input.m_Jump = 1;
	Sim.Rewind();
	if(CNullPlanner::Survives(&Sim, Input, 6, true, &Outcome))
		return false;
	Input.m_Jump = 0;
	Sim.Rewind();
	return CNullPlanner::Survives(&Sim, Input, 6, true, &Outcome);
}

void CGodMode::PrepareAutonomousJump()
{
	m_AutonomousJumpTick = -1;
	if(!m_WasHandsOff || !m_Watching)
		return;
	if(m_AutonomousPlanSafe && !m_HasOutput)
		return;
	CNetObj_PlayerInput Input = NullHeldInput(GameClient(), g_Config.m_ClDummy);
	if(m_HasOutput)
		Input = m_Output;
	else if(m_HookCommit > 0 && m_HookAimNeeded)
	{
		Input.m_TargetX = m_HookAimX;
		Input.m_TargetY = m_HookAimY;
	}
	if(!Input.m_Jump)
		return;
	m_Sim.Rewind();
	if(!m_Sim.Alive())
		return;
	m_AutonomousJumpAimX = Input.m_TargetX;
	m_AutonomousJumpAimY = Input.m_TargetY;
	for(int Direction = -1; Direction <= 1; ++Direction)
		for(int Hook = 0; Hook <= 1; ++Hook)
		{
			Input.m_Direction = Direction;
			Input.m_Hook = Hook;
			m_aAutonomousJumpCut[Direction + 1][Hook] = JumpCutSurvives(m_Sim, Input);
		}
	m_AutonomousJumpTick = Client()->PredGameTick(g_Config.m_ClDummy);
}

void CGodMode::FilterAutonomousJump(CNetObj_PlayerInput *pInput) const
{
	if(!pInput->m_Jump || m_AutonomousJumpTick != Client()->PredGameTick(g_Config.m_ClDummy))
		return;
	if(pInput->m_Hook && (pInput->m_TargetX != m_AutonomousJumpAimX || pInput->m_TargetY != m_AutonomousJumpAimY))
		return;
	if(m_aAutonomousJumpCut[std::clamp(pInput->m_Direction, -1, 1) + 1][pInput->m_Hook ? 1 : 0])
		pInput->m_Jump = 0;
}

int CGodMode::ReactThreshold() const
{
	int React = EffReact();

	// Somebody's rope being in us, which is a measurement and not a forecast.
	//
	// The two terms below cover being fast and being hit. A drag is neither. A hook
	// pulls with a steady acceleration, so the step in velocity between any two
	// ticks stays down in the noise - the recordings show a shock of half a unit
	// through an entire drag - and the tee's own speed climbs only once the drag
	// has been running for a while. So the one situation in which the tee has least
	// control over where it is going was also the one in which the reaction point
	// never moved at all, and god mode waited exactly as long as it would have if
	// the player were walking around on their own.
	//
	// Being pulled by somebody else is the case this feature exists for. Nothing is
	// being guessed here: their hook is attached to us at this instant, and the
	// engine says so.
	if(m_Hooked)
		React += g_Config.m_NullGodModeReactHooked;

	// Speed first. The threshold is a number of ticks, and what a tick is worth in
	// room depends entirely on how fast the tee is already moving - which is a
	// measurement, not a forecast.
	const float Speed = length(m_LastVel);
	React += (int)(Speed * g_Config.m_NullGodModeReactSpeed / 100.0f);

	// And a squared term on top, for very fast movement. The linear term treats a tick as
	// worth a fixed amount of speed, but the runway a tick of warning actually buys shrinks
	// faster than speed grows - at forty units a tick there is a fraction of the room there is
	// at twenty. So this stays near nothing at walking pace and pulls the reaction point sharply
	// forward when something has really flung the tee, which is exactly where the linear term
	// alone was too slow.
	React += (int)(Speed * Speed * GameClient()->m_NullAuth.NeverdieMod().m_ReactSpeedFast / 10000.0f);

	// Then whatever just happened to it. A large step in velocity between two
	// ticks means something acted on the tee, and the situations that produce one
	// - a blast, a hammer, a hook catching - are the ones where the remaining
	// margin is smallest.
	React += (int)(m_Shock * g_Config.m_NullGodModeReactShock / 100.0f);

	// A rope in us AND an incoming blast or a hammer already in reach is a combo in
	// progress, not a forecast - every part of it is measured, this instant: the engine
	// says the hook is attached, the shot is a real one in the air, the swinger is inside
	// range. It is also the exact shape that beats the ordinary threshold: the drag holds
	// the tee still while the blast or the swing lands, so the two terms above stay quiet
	// - a steady pull barely moves velocity - and the margin goes from safe to gone in a
	// handful of ticks with nothing to warn of it. When they stack, react as early as the
	// window allows. It only changes WHEN god mode
	// steps in; the search still only ever picks a move that survives, so it cannot fight
	// the player for no reason - there has to be a rope in them and a weapon on the way.
	if(m_Hooked && (m_RocketDanger || m_NumHammerThreats > 0 || m_NumAvoidRocketThreats > 0))
		React += EffHorizon();

	// Hands-off ping asymmetry margin: when fighting or close to a lower-ping opponent
	// (especially <=25ms), their hammer/hook already ran on the server before we see it,
	// so step in earlier by the measured blind-window margin.
	if(m_WasHandsOff && m_HandsOffPingMargin > 0)
		React += m_HandsOffPingMargin;

	// Never past the window it is being compared against: a threshold beyond the
	// end of what was watched would mean stepping in permanently.
	return std::clamp(React, 1, EffHorizon());
}

int CGodMode::HammerThreatMode() const
{
	if(!g_Config.m_NullGodModeHammerDodge)
		return (int)CNullSim::HAMMER_NONE;
	int Mode = g_Config.m_NullGodModeHammerDodgeMode;
	// "Only who holds you" (mode 0) is the higher-tier pick; an account without it is
	// forced to watch anyone with a hammer (mode 1), so a hand-edited config cannot
	// buy the tighter mode back.
	if(Mode == 0 && !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HAMMER_HOLDER))
		Mode = 1;
	return Mode;
}

int CGodMode::AvoidRocketThreatMode() const
{
	if(!g_Config.m_NullGodModeAvoidRocket || !NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4))
		return (int)CNullSim::AVOIDROCKET_NONE;
	int Mode = g_Config.m_NullGodModeAvoidRocketMode;
	// "Only who holds you" (mode 0) is the higher-tier pick, exactly as it is for the
	// hammer dodge; an account without it is forced to "anyone with a rocket" (mode 1),
	// so a hand-edited config cannot buy the tighter mode back.
	if(Mode == 0 && !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HAMMER_HOLDER))
		Mode = 1;
	return Mode;
}

bool CGodMode::LiveAvoid() const
{
	return !m_IsForDummy && !m_WasHandsOff && OpenKrx::NullProfileActive() && !GameClient()->m_FlyMode.IsActive() &&
		g_Config.m_NullAvoidMode != CNullAvoidModes::LEGIT && !GameClient()->m_NullSerial.Driving() &&
		!GameClient()->m_NullTas.Replaying() && !GameClient()->m_NullTas.Editing();
}

bool CGodMode::CForecast::Changed(const CCharacterCore &Core) const
{
	// Compare two predictions for the SAME tick. Normal gravity, jumping and
	// acceleration between adjacent ticks are not prediction errors.
	return distance(m_Pos, Core.m_Pos) >= 2.0f || distance(m_Vel, Core.m_Vel) >= 1.0f ||
		m_Jumped != Core.m_Jumped || m_HookState != Core.m_HookState ||
		m_Hooked != Core.HookedPlayer() ||
		(m_HookState == HOOK_GRABBED && distance(m_HookPos, Core.m_HookPos) >= 2.0f);
}

bool CGodMode::RefreshNeeded(int Tick)
{
	const int Slot = g_Config.m_ClDummy;
	if(m_Forecast.m_Tick != Tick || m_Forecast.m_Slot != Slot || !m_Watching ||
		m_Forecast.m_Snap == Client()->GameTick(Slot))
		return false;
	if(!LiveAvoid() || !Armed() || GameClient()->m_aLocalIds[Slot] != m_Forecast.m_Id)
		return false;
	auto &World = GameClient()->m_PredictedWorld;
	const auto *pSelf = World.GetCharacterById(m_Forecast.m_Id);
	if(World.GameTick() != Tick || !pSelf)
		return false;
	m_Forecast.m_Snap = Client()->GameTick(Slot);
	if(m_Forecast.Changed(*pSelf->Core()) || pSelf->m_FreezeTime > 0 || pSelf->Core()->m_DeepFrozen)
		return true;
	if(!m_Hooked && !pSelf->Core()->m_AttachedPlayers.empty())
		return true;
	// A newly visible projectile can arrive before our velocity has changed.
	if(g_Config.m_NullGodModeWeapons)
	{
		for(auto *pEntity = World.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEntity; pEntity = pEntity->TypeNext())
		{
			auto *pShot = static_cast<CProjectile *>(pEntity);
			if(pShot->GetWeapon() != WEAPON_GRENADE || pShot->GetOwner() == m_Forecast.m_Id)
				continue;
			const float Age = std::max(0, Tick - pShot->GetStartTick()) / (float)Client()->GameTickSpeed();
			if(distance(pShot->GetPos(Age), m_Forecast.m_Pos) <= 200.0f && !m_Sim.HasProjectile(pShot))
				return true;
		}
	}
	return false;
}

bool CGodMode::TrackForecast(int Tick, int Slot, int Id, bool Refresh)
{
	auto &World = GameClient()->m_PredictedWorld;
	const auto *pSelf = World.GetCharacterById(Id);
	if(!LiveAvoid() || !pSelf || World.GameTick() != Tick || pSelf->m_FreezeTime > 0 || pSelf->Core()->m_DeepFrozen)
	{
		m_Forecast = {};
		m_CorrectionTick = -1000;
		return false;
	}
	const bool Consecutive = m_Forecast.m_Tick == Tick - 1 && m_Forecast.m_Id == Id && m_Forecast.m_Slot == Slot;
	const bool Corrected = Refresh || (Consecutive && m_Forecast.Changed(GameClient()->m_PredictedPrevChar));
	if(!Consecutive && !Refresh)
		m_CorrectionTick = -1000;
	if(Corrected)
	{
		m_CorrectionTick = Tick;
		// Invalidate only the old route. A real, still attached hook remains usable.
		m_PlanTick = m_PlanLen = 0;
		m_HasLast = false;
		m_CutCommit = m_CutKeys = 0;
		if(pSelf->Core()->m_HookState != HOOK_GRABBED && pSelf->Core()->m_HookState != HOOK_FLYING)
			m_HookCommit = 0;
	}
	const auto &Core = *pSelf->Core();
	m_Forecast = {Tick, Client()->GameTick(Slot), Id, Slot, Core.m_Pos, Core.m_Vel,
		Core.m_HookPos, Core.m_HookState, Core.HookedPlayer(), Core.m_Jumped};
	return Corrected;
}

// Request one additional sample while the rescue press is still down.
// Never replay a previous packet or overwrite the final input.
bool CGodMode::FinalizeRescue(const CNetObj_PlayerInput &Input, int Slot)
{
	const int Tick = Client()->PredGameTick(Slot);
	if(!m_Watching || !LiveAvoid() || !Armed() || Slot != m_Forecast.m_Slot ||
		m_Forecast.m_Tick != Tick - 1 || m_LastThinkTick != Tick - 1 ||
		GameClient()->m_aLocalIds[Slot] != m_Forecast.m_Id)
	{
		m_RescueJumpTick = m_RescueHookTick = -1;
		return false;
	}
	const auto &Last = GameClient()->m_Controls.m_aLastData[Slot];
	const bool Repeat = (m_RescueHookTick == Tick - 1 && Last.m_Hook && Input.m_Hook) ||
		(m_RescueJumpTick == Tick - 1 && Last.m_Jump && Input.m_Jump);
	if(m_HasOutput && m_Engaged && !Knockback() && !Dodging())
	{
		if(m_EarlyRescue && m_Output.m_Jump && Input.m_Jump && !Last.m_Jump)
			m_RescueJumpTick = Tick;
		if(m_Output.m_Hook && Input.m_Hook && !Last.m_Hook)
			m_RescueHookTick = Tick;
	}
	if(!NrxPvp() && g_Config.m_NullGodModeTrace && m_TraceCount)
	{
		auto &Trace = m_aTrace[(m_TraceHead + TRACE_LENGTH - 1) % TRACE_LENGTH];
		if(Trace.m_Tick == Tick - 1)
		{
			Trace.m_InputTick = Tick;
			Trace.m_InputKeys = (Input.m_Direction + 1) | (Input.m_Jump ? 4 : 0) | (Input.m_Hook ? 8 : 0);
		}
	}
	return Repeat;
}

void CGodMode::Think(bool Refresh)
{
	// Leave time for Blatant and the input packet. Finish in-flight candidates.
	m_NrxShotThreat = false;
	const int64_t Deadline = NrxPvp() ? time_get_nanoseconds().count() + NRX_DEFENSE_US * 1000 : 0;
	m_EarlyRescue = false;
	m_AutonomousPlanSafe = false;
	// The survival machine is a paid feature like the rest, so it runs only for a
	// live, key-bearing session. Placed first, before any state is even read: when
	// disarmed there is nothing to watch and nothing to hold, and a lapsed session
	// mid-game simply hands the tee back to the player rather than keeping a
	// protection they are no longer entitled to. It is also the honest degrade -
	// no session, no never-die - and it means a cracked binary with the checks
	// patched out still has no god mode unless it obtained a real key.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE) || !GameClient()->m_NullAuth.ModuleReady())
	{
		m_Engaged = false;
		m_HasOutput = false;
		m_Watching = false;
		m_Reason = REASON_NONE;
		return;
	}

	// Layer 3+4: the survival gate as a value. Zero on a real armed session, so the plan this
	// watch builds is applied exactly as scored; but if the gate above is patched to watch while
	// unarmed, the word is non-zero and feeds the poison. The rescue hook that Apply() sends -
	// a different function entirely - then aims a touch off once the delay in Bias() elapses, so
	// a cracked god mode "sometimes just misses the save" with no line near the login patch to blame.
	GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_NEVERDIE));
	// Redundant code-integrity: a SECOND consumer of the self-checksum, folded into the poison from
	// here instead of the seal. 0 on a clean, stamped build (no drift); a .text patch (login bypass,
	// an "adc->adj" gate flip) makes it non-zero and primes the same silent, delayed drift - so
	// cutting the seal fold in guard's Taint() is no longer enough, the patch also has to be hidden
	// from this check in a different file. Amortised, so it costs nothing on a clean run.
#if !NULL_OPEN_SOURCE
	GameClient()->m_NullAuth.Feed(::null_guard::CodeIntegrityWord());
#endif
	// Decoy: a per-feature "unlock" bool nothing sets - flipping it unlocks nothing and primes the
	// poison on an unarmed session. Spreads the honeypot into this file too.
	static volatile bool s_GodModeUnlocked = false;
	GameClient()->m_NullAuth.DecoyTrip(s_GodModeUnlocked);

	// The survival core is free, but its tuning is not, so the numbers are held at
	// their defaults for anyone without the tuning tiers - every frame, so neither a
	// hand-edited config file nor a runtime console command can buy tuned behaviour
	// the menu already refuses to let them set. NEVERDIE_TUNE gates the whole tuning;
	// NEVERDIE_SPEND gates just the spend prices (Plus tunes the rest, Elite the lot).
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE_TUNE))
	{
		static const char *const s_apTune[] = {
			"null_godmode_react", "null_godmode_hysteresis", "null_godmode_horizon",
			"null_godmode_last_moment", "null_godmode_grace", "null_godmode_freeze_cost",
			"null_godmode_cut_hold", "null_godmode_cut_window",
			"null_godmode_hold", "null_godmode_hold_slack", "null_godmode_anchor_speed", "null_godmode_anchor_leash",
			"null_godmode_react_speed", "null_godmode_react_shock", "null_godmode_react_hooked",
			"null_godmode_antiknockback", "null_godmode_veto_ticks", "null_godmode_veto_hook",
			"null_godmode_plan_horizon", "null_godmode_deep", "null_godmode_deep_horizon", "null_godmode_deep_chain",
			"null_godmode_deviation", "null_godmode_continuity",
			"null_godmode_settle", "null_godmode_travel", "null_godmode_coast",
			"null_godmode_hazard_speed", "null_godmode_hand_back"};
		for(const char *pName : s_apTune)
			ConfigManager()->Reset(pName);
		// The free tier keeps its margin fixed at 2 ticks specifically (the tuned
		// default is 3), per the package spec.
		g_Config.m_NullGodModeGrace = 2;
	}
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE_SPEND))
	{
		static const char *const s_apSpend[] = {
			"null_godmode_commitment", "null_godmode_hook_cost", "null_godmode_tee_hook_cost",
			"null_godmode_hook_age", "null_godmode_air_jump", "null_godmode_wall_cost", "null_godmode_chain"};
		for(const char *pName : s_apSpend)
			ConfigManager()->Reset(pName);
	}

	// Whether it was steering a tick ago, before this tick overwrites it.
	//
	// Almost everything here is deliberately memoryless - the plan is rebuilt from
	// scratch every tick precisely so that a stale decision cannot outlive the
	// world it was made in. Engagement is the exception, and it has to be, because
	// taking over and handing back are not two independent decisions. Judged
	// afresh each tick against one threshold, they are a switch sitting exactly on
	// its own trip point, and what a switch does there is chatter.
	const bool WasEngaged = !Refresh && m_Engaged;

	m_HasOutput = false;
	m_Doomed = false;
	m_Watching = false;
	m_Reason = REASON_NONE;
	m_KnockWhy = KNOCKWHY_BUSY;
	m_NumHammerThreats = 0;
	m_HammerIn = -1;
	m_NumAvoidRocketThreats = 0;
	m_AvoidRocketIn = -1;
	// Cleared on every path out of here. A stale veto would keep refusing a key
	// on the strength of ground the tee has long since left, and a stale shot
	// would go off a tick after the plan that wanted it was abandoned.
	m_HasVeto = false;
	m_PendingFireWeapon = -1;
	m_Firing = false;
	m_LetGo = false;
	m_Cut = 0;
	m_Standby = STANDBY_ACTING;
	m_Blind = false;
	m_Holding = false;

	// One tick of the owed hook is spent by getting here, since this runs exactly
	// once per game tick. Counted down before it is read, so the plan that asked
	// for six ticks of hook gets six and not seven.
	if(!Refresh && m_HookCommit > 0)
		m_HookCommit--;
	if(!Refresh && m_CutCommit > 0)
		m_CutCommit--;

	if(!Armed() || Client()->State() != IClient::STATE_ONLINE)
	{
		m_Engaged = false;
		m_HookCommit = 0;
		m_CutCommit = 0;
		return;
	}

	CGameClient *pClient = GameClient();
	// Without prediction there is no world to search, and while spectating our
	// input does not move anything.
	if(!pClient->Predict() || pClient->m_Snap.m_SpecInfo.m_Active)
	{
		m_Engaged = false;
		return;
	}

	const int Dummy = m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy;
	const int ClientId = pClient->m_aLocalIds[Dummy];
	// NRX can predict its inactive tee from that connection's own snapshot.
	const bool OwnSnapshot = &pClient->NullPredictionWorld(Dummy) != &pClient->m_PredictedWorld;
	if(ClientId < 0 || ClientId >= MAX_CLIENTS ||
		(!OwnSnapshot && !pClient->m_Snap.m_aCharacters[ClientId].m_Active) ||
		!m_Sim.Snapshot(pClient, ClientId))
	{
		// A tee that was alive last tick and cannot be read this one has died outright -
		// a kill tile, a fall, the server taking it - and the freeze transition further
		// down never sees it, because there is no character left to snapshot. This was the
		// hole the dummy's deaths were falling through: it fights hard, dies hard, and the
		// black box recorded everything except the moment that mattered. Catch it here so
		// the ticks leading in are kept. Timed on the steered clock like every other dump.
		if(!NrxPvp() && g_Config.m_NullGodModeTrace && m_WasAlive && m_TraceCount > 0)
		{
			const int NowTick = Client()->PredGameTick(g_Config.m_ClDummy);
			if(NowTick > m_LastDumpTick + 10)
			{
				m_LastDumpTick = NowTick;
				DumpTrace("died");
			}
		}
		m_WasAlive = false;
		m_Engaged = false;
		return;
	}

	// Shots keep their own, larger reach. The general radius says "nothing this
	// far away can arrive in time", which is true of tees and false of grenades.
	const float WeaponRadius = g_Config.m_NullGodModeWeapons ? NullWeaponRadius() : 0.0f;
	// And players keep their own, larger one again. A tee is the thing that takes
	// hold of us, and it arrives under its own power with three hundred and eighty
	// units of rope on the end of it - which is a great deal more ground than the
	// general radius was ever meant to cover.
	const float PlayerRadius = NullPlayerRadius();
	// Mark who is idle BEFORE pruning, so the prune can drop them from the simulated world
	// entirely - not merely from the threat scans. This is the crowd win: an idle tee within the
	// player radius was still cloned and ticked by every one of the hundreds of rollouts a tick,
	// which is the whole of "a full server tanks the frame rate". Set by client id from CNullAfk,
	// independent of the prune; it persists for the rest of this tick's scans and is refilled next.
	// A tee whose rope is in us, or one close enough to matter, is kept regardless (see Prune).
	for(int i = 0; i < MAX_CLIENTS; i++)
		m_Sim.SetAfk(i, GameClient()->m_NullAfk.IsAfk(i));

	m_Sim.Prune(NullSimRadius(), WeaponRadius, PlayerRadius);
	if(!m_Sim.Alive())
	{
		m_Engaged = false;
		return;
	}

	// What another player will do is not knowable, and no amount of computation
	// will make it so. What they *can* do is exactly knowable - hook range, drag
	// strength and collision force are fixed numbers in the tuning - so every
	// other tee left in the simulation is driven at us inside that envelope.
	// Surviving that is a property of the plan, not a guess about the opponent.
	// Whether there is anybody to model, asked of the players rather than of the
	// world being otherwise empty.
	//
	// IsSolo() answers "is there nothing else at all", which is a different
	// question and was standing in for this one - so a single pickup anywhere in
	// range turned the attacker model on with nobody to drive, and the reading of
	// it told you nothing about whether a person was being accounted for. The
	// function written for this has been sitting here unused since it was added.
	// Who could swing at us, worked out once from the world as it stands.
	//
	// Who is a threat does not change inside a lookahead - whose rope is in us, what
	// is in whose hand - so it is settled here, and only where they are is read from
	// the rollout. That is what makes a per-tick check affordable: the list is
	// almost always empty or one long. (Idle players were marked above, before the prune.)
	m_Sim.SetHammerThreats(HammerThreatMode());
	m_Sim.SetAvoidRocketThreats(AvoidRocketThreatMode());
	m_Sim.SetRocketThreats((!NrxPvp() && g_Config.m_NullGodModeRocketDodge) ?
				       (float)g_Config.m_NullGodModeRocketRange :
				       0.0f,
		(float)g_Config.m_NullGodModeRocketNear, g_Config.m_NullGodModeRocketLookahead);
	m_NumRocketThreats = m_Sim.NumRocketThreats();

	// And whether any of that matters here, decided once and used everywhere.
	//
	// An explosion is a shove; what makes it lethal is what it shoves you into. So
	// the whole question is settled in one place - somebody with a grenade is close,
	// and there is freeze or a kill tile near enough for a shove to reach - and every
	// consumer reads the answer instead of asking again.
	// Only the "somebody armed is around" half here. The other half - whether the tee
	// is near freeze - belongs inside the rollout, because it is about where the tee
	// WILL be rather than where it is, and that is the whole point of pricing it per
	// tick instead of gating on it once.
	m_RocketDanger = m_NumRocketThreats > 0;

	m_NumHammerThreats = m_Sim.NumHammerThreats();
	for(int i = 0; i < m_NumHammerThreats; i++)
	{
		m_aHammerThreats[i] = m_Sim.HammerThreat(i);
		m_aHammerReach[i] = m_Sim.ThreatReach(i);
	}
	m_HammerReach = m_Sim.HammerReach();

	m_NumAvoidRocketThreats = m_Sim.NumAvoidRocketThreats();
	for(int i = 0; i < m_NumAvoidRocketThreats; i++)
	{
		m_aAvoidRocketThreats[i] = m_Sim.AvoidRocketThreat(i);
		m_aAvoidRocketReach[i] = m_Sim.AvoidRocketThreatReach(i);
	}
	m_AvoidRocketReach = m_Sim.AvoidRocketReach();

	m_Adversaries = m_Sim.NumOthersPruned();
	m_Sim.SetAdversarial(m_Sim.HasOthersPruned() ? g_Config.m_NullGodModeAdversarial : (int)CNullSim::ADVERSARY_NONE);

	CCharacter *pChar = m_Sim.Char();
	const vec2 Pos = pChar->m_Pos;

	// During Hands-off with active nearby opponents, measure the worst ping blindspot
	// (especially against <=25ms opponents) so ReactThreshold steps in BEFORE their
	// server-side instant hammer/hook lands unreactably. Zero cost in solo parkour.
	m_HandsOffPingMargin = 0;
	if(m_WasHandsOff && g_Config.m_NullHandsOffSmartCombat && m_Adversaries > 0)
	{
		const auto *pSelfInfo = pClient->m_Snap.m_apPlayerInfos[ClientId];
		const int OwnPing = pSelfInfo ? std::clamp(pSelfInfo->m_Latency, 0, 300) : 0;
		const int TickSpeed = Client()->GameTickSpeed();
		int NearbyHostiles = 0;
		for(int i = 0; i < MAX_CLIENTS; ++i)
		{
			if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active || pClient->m_NullAfk.IsAfk(i))
				continue;
			const CCharacter *pOther = pClient->NullPredictionWorld(m_IsForDummy ? !g_Config.m_ClDummy : g_Config.m_ClDummy).GetCharacterById(i);
			if(pOther && (pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen))
				continue;
			const vec2 At = pOther ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
			if(distance(At, Pos) > 440.0f)
				continue;
			++NearbyHostiles;
			const auto *pOtherInfo = pClient->m_Snap.m_apPlayerInfos[i];
			const int TheirPing = pOtherInfo ? std::clamp(pOtherInfo->m_Latency, 0, 300) : OwnPing;
			const int Blind = null_hands_off::BlindWindowTicks(OwnPing, TheirPing, TickSpeed);
			const int Margin = std::min(8, (Blind + 1) / 2 + (null_hands_off::IsLowPingThreat(OwnPing, TheirPing) ? 2 : 0));
			m_HandsOffPingMargin = std::max(m_HandsOffPingMargin, Margin);
		}
		// 1vN crossfire bonus: facing 2+ live enemies simultaneously cuts escape options, so react 2 ticks earlier.
		if(NearbyHostiles >= 2)
			m_HandsOffPingMargin = std::min(10, m_HandsOffPingMargin + 2);
	}

	// The anchor has to be a place before anything is weighed against it. Until the
	// first tick god mode spends standing aside it is the map origin, and after a
	// map change it is a coordinate from the previous one - so an engagement on the
	// first tick would be spent hauling the tee towards a corner of the world, with
	// a goal so distant that every other term in the cost function rounds away
	// beside it.
	if(!m_HasHold)
	{
		m_Hold = Pos;
		m_HasHold = true;
	}

	// The moment it went wrong, caught while the reason for it is still in the ring.
	//
	// The gap between dumps is short on purpose. The trigger is already a
	// transition, so it cannot fire twice for one freeze, and a full second of
	// quiet meant two deaths in quick succession left one record - which is
	// precisely the pair worth comparing.
	//
	// Freezing and dying are both ends of a run, and both take one tick. What
	// explains either is the twenty ticks before it, which is not something anybody
	// can watch for at fifty a second - so the transition is what triggers the
	// dump, and it is read off the same snapshot everything else here is read off.
	// The dump throttle and the black box are timed on the steered connection's clock
	// (see Record and OnRender), so this has to be too - the un-steered dummy tick does
	// not advance, and mixing the two domains left every freeze and death dump on the
	// dummy suppressed forever by a threshold it could never cross.
	const int NowTick = Client()->PredGameTick(g_Config.m_ClDummy);
	const bool FrozenNow = m_Sim.Frozen();
	const bool Corrected = !m_IsForDummy && TrackForecast(NowTick, Dummy, ClientId, Refresh);
	const bool DeadNow = m_Sim.Dead();
	if(!NrxPvp() && g_Config.m_NullGodModeTrace && m_TraceCount > 0 &&
		((FrozenNow && !m_WasFrozen) || (DeadNow && m_WasAlive)) &&
		NowTick > m_LastDumpTick + 10)
	{
		m_LastDumpTick = NowTick;
		DumpTrace(DeadNow ? "died" : "frozen");
	}
	m_WasFrozen = FrozenNow;
	m_WasAlive = !DeadNow;

	// Nothing the input says reaches a frozen tee: the server ignores its keys until it
	// thaws, so every rollout, veto and rescue search below would be spent deciding a
	// move that cannot be made. Hand back and skip the lot - Think runs again next tick
	// and picks straight back up the instant the tee can move. Placed after the black
	// box has caught the freeze transition above, so the recording still sees it. This
	// is the single biggest waste on the client when a fight ends in the ice, and it
	// doubles once the dummy is running its own survival, which is what made it worth
	// spending the check.
	if(FrozenNow)
	{
		m_Engaged = false;
		m_HasOutput = false;
		m_Watching = false;
		m_Reason = REASON_NONE;
		m_Hold = Pos; // stay pinned to the tee, so the thaw starts from where it is now
		m_HasHold = true;
		return;
	}

	// A debt on a rope that is no longer doing anything is not a debt.
	//
	// The point of owing ticks is that a throw gets to finish pulling before it is
	// released. A hook that flew, hit nothing and is on its way back has already
	// finished; holding the key down for the rest of the count buys nothing, blocks
	// a fresh throw for as long as it lasts, and leaves the tee waiting out a
	// commitment to an event that is over.
	if(m_HookCommit > 0)
	{
		const int State = pChar->Core()->m_HookState;
		if(State != HOOK_FLYING && State != HOOK_GRABBED)
			m_HookCommit = 0;
		m_HookAimNeeded = State != HOOK_GRABBED;
	}

	// What the player is holding, and what will actually be sent.
	//
	// They are the same thing except while a rescue's hook is still owed ticks, and
	// keeping them apart matters in both directions. Everything that plays the
	// future forward has to be asked about Held - the input that really goes out -
	// or it is answering about a tee that does not exist. Everything that measures
	// how much god mode is imposing has to be measured against Player, because a
	// hook god mode is holding is not something the player asked for and preferring
	// to keep it would be the controller quietly agreeing with itself.
	CNetObj_PlayerInput Player = NullHeldInput(pClient, Dummy);
	if(LiveAvoid())
	{
		// Mirror SnapInput without consuming the pending sub-tick click.
		const auto &Controls = pClient->m_Controls;
		const vec2 Action = Controls.m_aMousePosOnAction[Dummy];
		const vec2 Aim = g_Config.m_ClSubTickAiming && Action != vec2(0, 0) ? Action : Controls.m_aMousePos[Dummy];
		Player.m_TargetX = (int)Aim.x;
		Player.m_TargetY = (int)Aim.y;
		if(!Player.m_TargetX && !Player.m_TargetY)
			Player.m_TargetX = 1;
	}
	CNetObj_PlayerInput Held = Player;
	if(m_HookCommit > 0 && Player.m_Hook == 0)
	{
		Held.m_Hook = 1;
		Held.m_TargetX = m_HookAimX;
		Held.m_TargetY = m_HookAimY;
	}
	else
	{
		// The player reaching for the hook themselves ends the commitment: it is
		// theirs again, and two owners of one key is how a fight starts.
		m_HookCommit = 0;
	}

	// A release still owed ticks is part of what will really be sent, so it goes in
	// before anything looks at anything. Releasing the mouse must not erase the
	// remaining hook cut: an immediate re-press would otherwise bypass cut_hold.
	ApplyPendingCut(Player, &Held);

	// How long god mode has been holding a hook nobody asked it for.
	//
	// Only its own: a hook the player is holding is theirs, however long they hold
	// it, and charging for its age would be god mode deciding when somebody else's
	// grip has gone on long enough. What is being counted here is the rope the
	// controller put up and keeps choosing to keep, which is the thing that quietly
	// turns into hanging off a wall.
	const bool HookIsOurs = ((m_HasLast && m_Last.m_Hook != 0) || m_HookCommit > 0) && Player.m_Hook == 0;
	m_HookAge = HookIsOurs ? m_HookAge + (Refresh ? 0 : 1) : 0;

	// Everything the plan needs to know about the character is read here, before a
	// single tick is simulated, and nothing reaches for the character again
	// afterwards.
	//
	// Two separate reasons, both of which bite. Rewinding replaces every entity in
	// the working world, so a pointer taken before it does not survive it. And the
	// watch rollout that runs next carries the tee up to forty ticks away from the
	// state a rescue has to be built from - the hook it has, the jump it has left
	// and the weapon in its hand belong to the tee as it is now, not to whatever it
	// had become at the end of a lookahead.
	const float HookLength = pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength;
	const int HookState = pChar->Core()->m_HookState;
	// Whether there is anything under the tee's feet. The anchor is defined as the
	// ground the player was standing on, so this is what decides when it may sink.
	const bool Grounded = pChar->IsGrounded();
	const bool CanJump = Grounded || !(pChar->GetJumped() & 2);
	const bool HoldingPlayer = pChar->Core()->HookedPlayer() >= 0;

	// Whether somebody's hook is in us, read from the world as it is now.
	//
	// This used to be asked after the watch rollout had run, which left it looking
	// at a world up to forty ticks away - or, if the rollout ended early, at
	// whatever tick the tee died on. Either way it was not a statement about the
	// present, and it is combined below with the velocity step, which is. Half a
	// measurement and half a projection is the one thing this design is not allowed
	// to be, and it fed the anti-knockback weight and the rule that decides whether
	// the anchor follows the tee - so both were being told they were being dragged
	// on the strength of a hook that had not been thrown yet, and told they were
	// free while one was in them.
	// HookerPos, not IsHookedByOther: the same scan, but it also captures where the puller
	// is right now (and who they are), so the hook counter further down places itself
	// against the present world rather than reaching back into a rolled-out one, and can
	// tell one hold from the next. m_HookerPos is only read while m_Hooked is true.
	int HookerId = -1;
	const bool Dragged = m_Sim.HookerPos(&m_HookerPos, &HookerId);
	// Kept, because the reaction threshold is worked out further down and has no
	// way back to the world by then.
	m_Hooked = Dragged;
	// A hold ending, or a different tee taking over the rope, re-decides which side the
	// counter holds; a single continuous hold keeps the side it chose at the start.
	if(!Dragged || HookerId != m_HookerId)
		m_HookCounterLatched = false;
	m_HookerId = Dragged ? HookerId : -1;

	// Where to swing a hammer, if anybody is close enough to be worth swinging at.
	//
	// Taken here for the same reason as everything else in this block: the second
	// pass at weapon moves runs after a whole search has been played out, so the
	// working world it would otherwise be read from is the tail of some rollout
	// rather than the world the tee is in.
	vec2 HammerTarget;
	const bool HasHammerTarget = m_Sim.NearestOther(HAMMER_COUNTER_RANGE, &HammerTarget);

	// The weapon in hand, and only that one.
	//
	// A snapshot marks exactly one weapon as held - whichever is equipped (see
	// CCharacter::Read) - so everything else is unknown rather than absent. Asking
	// for a switch to a weapon the simulation does not believe in does not fail
	// quietly: HandleWeaponSwitch() declines, and FireWeapon() then fires whatever
	// was already in hand instead. The simulation and the server would be
	// answering different questions, which is exactly the kind of guess this whole
	// design exists to avoid. So the only shot ever planned is one with the weapon
	// already held, and no switch is ever requested.
	// Whether a shot is even available this tick.
	//
	// This is also the whole of the rate limiting, and it is the engine's own
	// answer rather than a delay invented here. A plan is rebuilt from scratch
	// every tick, so if firing looks like the best thing to do it will look that
	// way again on the next tick and the one after - and a rescue that re-decides
	// to fire sixty times a second is a weapon held down, not a rescue. Once the
	// shot is away the reload timer is running, no weapon move is offered until it
	// clears, and the tee gets on with the plan it already made.
	const int ActiveWeapon = pChar->GetActiveWeapon();
	const bool CanFire = pChar->GetReloadTimer() == 0 && pChar->m_FreezeTime == 0 &&
			     pChar->GetWeaponAmmo(ActiveWeapon) != 0;
	m_TraceWeapon = ActiveWeapon;
	m_TraceCanFire = CanFire;

	// How hard the world just hit us.
	//
	// One subtraction between two consecutive ticks, and it separates the two
	// situations that look identical from a position alone: drifting somewhere
	// bad, and being thrown there. Only meaningful between adjacent ticks - after
	// a gap the difference is not an acceleration, so it is thrown away rather
	// than believed.
	const vec2 Vel = pChar->Core()->m_Vel;
	m_Shock = m_LastVelTick == NowTick - 1 ? distance(Vel, m_LastVel) : 0.0f;

	// Whether that step took speed away or added it.
	//
	// Being carried off your ground and being brought to a halt are both large
	// steps in velocity and only one of them is a shove. Landing from a fall is
	// fifteen units to nothing in a tick; a wall stopping a run is the same; so is
	// bumping into somebody you walked into, because a collision pushes back along
	// the way you were going. None of those is moving you anywhere - they are the
	// world stopping you - and a signal that cannot tell them from a hammer fires
	// on all of them.
	const bool SpeedUp = length(Vel) > length(m_LastVel);

	m_LastVel = Vel;
	m_LastVelTick = NowTick;

	// And whether the step is something we asked for.
	//
	// "Nothing you can press moves you that much in one tick" was written next to
	// the threshold and it is simply untrue: a ground jump is an impulse of 13.2 in
	// a single tick, against a threshold of 6. So the jump key - by itself, from a
	// standstill, on flat ground - reads as somebody shoving you, and what follows
	// is anti-knockback undoing a jump you asked for. Reported exactly that way:
	// "durduk yere zıplarsam oluyor".
	//
	// Read off the character rather than off the keyboard: m_Jumped changes on the
	// tick a jump is actually performed, so this catches it whoever pressed it and
	// does not care whether the input reached the server. Our own rope counts too -
	// while it is attached or flying, what it does to us is ours to stop by letting
	// go - and our own shell already did.
	const int Jumped = pChar->GetJumped();
	const bool OurJump = m_LastJumpedTick == NowTick - 1 && Jumped != m_LastJumped;
	m_LastJumped = Jumped;
	m_LastJumpedTick = NowTick;
	const bool OurRope = HookState == HOOK_GRABBED || HookState == HOOK_FLYING;

	// Whether the step in our velocity is our own doing.
	//
	// A blast we asked for is not a knockback, it is us relocating - and it is the one
	// large step in velocity that must never be resisted. Two signals, because either
	// alone leaves a gap the recordings kept falling into:
	//
	// - A shell of ours in the air, told apart by the projectile's owner. Exact while
	//   the shell exists, and the tick after it stops existing is the tick its blast
	//   lands, so that one is covered too.
	// - That WE fired a grenade recently. The owner check misses the launch when the
	//   shell is gone from the world a tick before its force reaches us, or was never
	//   tracked as ours at all - and that gap is exactly an idle rocket boost, which
	//   then read as a shove and got hauled straight back down. The attack tick has no
	//   such gap: it says we fired, whatever became of the shell. It suppresses only
	//   holding-your-ground, never the survival search, so it can be generous.
	if(m_Sim.HasOwnProjectile())
		m_OwnShellTick = NowTick;
	const CCharacter *pPred = pClient->NullPredictionWorld(m_IsForDummy ? !g_Config.m_ClDummy : g_Config.m_ClDummy).GetCharacterById(ClientId);
	const int SinceAttack = pPred != nullptr ? NowTick - pPred->GetAttackTick() : OWN_BOOST_TICKS + 1;
	// Every weapon that can throw us is ours to own here, not the grenade alone. A
	// laser or a DDRace shotgun fired into a wall bounces back and drags us the same
	// way a blast does, and on those the boost is the whole point - so all three count.
	// A pistol barely nudges and a hammer is melee, so neither is worth the window.
	const int OwnWeapon = pPred != nullptr ? pPred->GetActiveWeapon() : -1;
	const bool OwnBoost = (OwnWeapon == WEAPON_GRENADE || OwnWeapon == WEAPON_SHOTGUN || OwnWeapon == WEAPON_LASER) &&
			      SinceAttack >= 0 && SinceAttack <= OWN_BOOST_TICKS;
	m_OwnShell = (NowTick >= m_OwnShellTick && NowTick - m_OwnShellTick <= 1) || OwnBoost;

	m_OurDoing = OurJump || OurRope || m_OwnShell;
	m_SpeedUp = SpeedUp;

	// Blatant already checks the terrain. Without a hold point to maintain,
	// an active plan or a combat threat, no NRX action needs a second rollout.
	if(NrxPvp() && !EffKnockback() && !(Dragged && EffHookCounter()) &&
		!m_NumHammerThreats && !m_NumAvoidRocketThreats &&
		!(g_Config.m_NullGodModeWeapons && m_Sim.HasExternalWeapon()) &&
		!m_HookCommit && !m_CutCommit && m_PlanTick >= m_PlanLen)
	{
		m_Engaged = m_Urgent = m_Resisting = false;
		m_Standby = STANDBY_CALM;
		m_Hold = Pos;
		return;
	}

	// Shot visualization rewinds and advances the working world. All reads
	// from its original character must be finished before this rollout.
	if(!NrxPvp())
		TraceShots(Held);

	// Watch first.
	//
	// The player is holding these keys, so playing them forward is not a guess
	// about what they will do - it is what happens if nobody steps in. That is
	// why this window can be long where a plan's cannot: it is a description,
	// not a fiction. While it survives, god mode does nothing whatsoever and the
	// whole tick costs a single rollout.
	//
	// Freeze is not death, but on a run it ends things just the same, and it is
	// the one the player is far more likely to meet. Whether it counts as trouble
	// is exactly the freeze price: at zero god mode lets you walk into it, above
	// zero it steps in for it as well.
	const bool FailOnFreeze = EffFailOnFreeze();

	// Whether the freeze it is being asked to avoid can be seen at all.
	//
	// Two separate switches turn it off, and neither of them is god mode's. The
	// client's own freeze prediction is forced on while god mode runs, so what is
	// left is the server: without DDRace tile prediction, HandleTiles() returns
	// before it ever looks at a freeze tile, and no simulation on this client can
	// know about one. Every rollout then survives its whole window and god mode
	// reports calm forever, which is exactly what a broken feature looks like. It
	// is not fixable from here, so it is reported instead of hidden.
	const auto &WorldConfig = pClient->NullPredictionWorld(m_IsForDummy ? !g_Config.m_ClDummy : g_Config.m_ClDummy).m_WorldConfig;
	m_Blind = FailOnFreeze && (!WorldConfig.m_PredictTiles || WorldConfig.m_PredictFreeze == 0);

	PhaseBegin();
	m_Sim.Rewind();
	if(m_WasHandsOff)
	{
		// Do not let a terrain travel schedule suppress HookCounter or active
		// hammer/rocket dodges when an opponent is actively hooking or threatening us.
		const bool ActiveCombat = pClient->m_FlyMode.HandsOffAttack() >= 0;
		const bool ImmediateDanger = m_Hooked ||
			((ActiveCombat || m_Sim.InHammerReach() || m_Sim.InAvoidRocketReach()) &&
				(m_NumHammerThreats > 0 || m_NumAvoidRocketThreats > 0)) ||
			(m_RocketDanger && (ActiveCombat || m_Sim.RocketExposed((float)g_Config.m_NullGodModeRocketThrow, (float)g_Config.m_NullGodModeRocketSpread))) ||
			(ActiveCombat && m_HandsOffPingMargin >= 4 && m_Sim.HasOthersPruned());
		const bool BypassCommitted = g_Config.m_NullHandsOffSmartCombat && ImmediateDanger;
		const int Required = std::max(EffPlanHorizon(), ReactThreshold() + g_Config.m_NullGodModeGrace);
		const int Covered = BypassCommitted ? -1 : pClient->m_FlyMode.CheckCommittedPlan(&m_Sim, Player, NowTick, Required);
		if(Covered >= Required)
		{
			// The autonomous controller owns a checked schedule, not a held key.
			// Revalidate it in this protection world's current threat snapshot.
			m_Watch = CNullPlanner::COutcome();
			m_Watch.m_Ticks = Covered;
			m_Watch.m_Speed = length(m_Sim.Char()->Core()->m_Vel);
			m_React = ReactThreshold();
			m_AutonomousPlanSafe = true;
			m_Engaged = m_Urgent = m_HasOutput = m_HasVeto = m_Holding = m_Doomed = m_LetGo = false;
			m_Watching = true;
			m_HookCommit = m_CutCommit = m_CutKeys = m_Cut = 0;
			m_PlanTick = m_PlanLen = 0;
			m_Reason = REASON_NONE;
			m_Standby = STANDBY_CALM;
			PhaseEnd(PHASE_WATCH);
			return;
		}
		m_Sim.Rewind();
	}
	CNullPlanner::Survives(&m_Sim, Held, EffHorizon(), FailOnFreeze, &m_Watch);
	PhaseEnd(PHASE_WATCH);
	m_React = ReactThreshold();

	// Nothing here tries to work out whether the player meant to go where they are
	// going.
	//
	// An earlier version did: it read the speed at the moment the tee arrived in
	// freeze and, below the fastest a tee can walk, called it intentional and stood
	// aside. That is a reasonable-sounding rule and it gutted the whole feature.
	// Walking pace is ten units a tick, and a tee at the top of a jump, on a short
	// fall, or simply running along the ground is under it - which is very nearly
	// every way anybody has ever landed in freeze. God mode watched them all go by.
	//
	// The lesson is worth keeping: whether the player wants to be somewhere is not
	// something to be inferred from the physics, because a wrong inference here is
	// silent and costs the run. It is already a setting, and a clearer one - a
	// freeze price of 0 says "leave me alone about freeze" exactly. Wanting to
	// arrive somewhere gently is served by what the plans are scored on, not by
	// declining to make one.

	m_Watching = true;

	// Whether something is acting on us rather than us acting. Needed before the
	// cut, because it decides whether the anchor follows the tee. Both halves are
	// measurements of the world as it stands: a hook that is in us right now, and
	// the step our velocity actually took since the last tick.
	//
	// Something is being done to us that we did not ask for. This is what wakes the
	// hold-weight and the urgent search, so it has to mean a real external effect and
	// nothing else - otherwise the mode spends its search resisting things nobody did.
	//
	// It is the same signal that arms the latch below (Shoved), and for the same
	// reasons: a shove GAINS us speed (SpeedUp), so a wall stopping a run or a landing
	// from a fall - both large steps in velocity that only take speed away - are not it;
	// and it must not be our own doing (OurDoing = our jump, our rope, our own blast),
	// or a plain ground jump's 13.2 impulse reads as a shove and anti-knockback undoes a
	// jump we asked for. A drag by somebody's rope is theirs by definition and always
	// counts, shell in the air or not. Before this, Pushed asked only "a shock, not our
	// own shell", which fired on every jump, landing and wall - the "it engages when
	// nothing is on me" that made it burn the search for no reason.
	const bool Pushed = Dragged || (m_Shock >= SHOCK_THRESHOLD && m_SpeedUp && !m_OurDoing);

	// A shove outlives the tick it landed on, and the anchor has to know.
	//
	// Kept here rather than inside the resisting itself, because the ground being
	// defended is decided here: if the anchor goes on following the tee while it is
	// being carried off, then by the time anybody objects the spot to return to has
	// been carried off with it and there is nothing left to defend. That was the
	// second half of "it does not come back" - the first was the travel brake
	// pointing the wrong way.
	//
	// The rope half needs no memory; the blow half is over in one tick and is what
	// this exists for.
	// A shove is a step in velocity that gained us speed and that we did not cause.
	// Their rope being in us needs none of that: it is theirs by definition.
	const bool Shoved = Dragged || (m_Shock >= SHOCK_THRESHOLD && m_SpeedUp && !m_OurDoing);
	// Firing a rocket to boost is a move, and it has to end any resist that was
	// running or the latch outlives the launch and drags us straight back down onto
	// the ground we just left. Excluding our own blast from a NEW shove (m_OurDoing,
	// above) is not enough on its own: a shove from a moment earlier is still latched,
	// and the boost is exactly when the player most wants to be let go of. So the
	// latch is dropped while the shell is ours. A real drag re-arms it next tick.
	if(m_OwnShell)
		m_ShoveTick = -1000;
	if(EffKnockback() != 0 && Shoved)
		m_ShoveTick = NowTick;
	m_Resisting = EffKnockback() != 0 && NowTick >= m_ShoveTick &&
		      NowTick - m_ShoveTick <= g_Config.m_NullGodModeKnockbackHold;

	// Hands off the keyboard and the mouse button. Not an inference about intent -
	// it is the input, read directly - and it is what separates the two halves of
	// anti-knockback: with nothing held there is nothing of theirs to protect, so
	// holding the ground can be done at full strength.
	const bool Idle = Player.m_Direction == 0 && Player.m_Jump == 0 && Player.m_Hook == 0;

	// The hook is cut on its own schedule. Everything else waits for the threshold.
	//
	// This is the one asymmetry in the whole design and it is not arbitrary. A
	// hook builds something: held, it winds speed and height into the tee, and the
	// stretch over which letting go is still enough runs out long before the
	// threshold below notices anything - which is how somebody swinging at a
	// ceiling gets carried past the last moment and glued to it. Cutting it is
	// also self-limiting: once it is gone there is no hook left to cut.
	//
	// A direction is the opposite on both counts. It builds nothing - walking is
	// undone by not walking - and cutting it is not an event but a refusal that
	// repeats for as long as the key is held. Run without a threshold it stops
	// being a rescue and becomes a standing ban on walking, which is exactly what
	// happened in every corridor with freeze in it. So it stays behind the
	// threshold, where trouble is already close enough that a refusal is warranted.
	// Two different questions, and deliberately not the same standard.
	//
	// "Is letting go good enough" deserves the strict answer, coasted past its own
	// ending like everything else. "Has the moment passed" deserves the most
	// generous one there is, because answering it strictly cuts the rope before it
	// had to - the stricter the test, the sooner it starts failing, and the sooner
	// it fails the earlier the cut fires. Adding the coast to both is what made the
	// cut come a touch early.
	//
	// Hoisted out of the if purely so the cost of asking can be attributed to the
	// cut rather than smeared over the tick. The && chain is unchanged, so the
	// second probe still only runs when the first one says yes.
	// How far the hook release looks. The survival horizon (40 by default) is a long look for this
	// one decision: a rope winds speed in fast, so judging "will holding this end badly" over 40 ticks
	// fires the cut while freeze is still far, and a player deliberately swinging toward a ledge below
	// the ceiling gets released early and bounced at a fixed distance, over and over. A shorter cut
	// look lets the rope carry them closer before it is cut. 0 keeps the old behaviour exactly (uses
	// the full horizon); lowering it trades "cuts too early" for the opposite risk if taken too far.
	const int CutTicks = g_Config.m_NullGodModeCutTicks > 0 ? g_Config.m_NullGodModeCutTicks : g_Config.m_NullGodModeHorizon;
	PhaseBegin();
	const bool LetGoNow = !NrxPvp() && g_Config.m_NullGodModeLetGo && Held.m_Hook != 0 &&
			      m_Watch.m_Ticks < CutTicks &&
			      CutSurvives(Held, CUT_HOOK, FailOnFreeze, false, true, CutTicks) &&
			      !CutSurvives(Held, CUT_HOOK, FailOnFreeze, true, false, CutTicks);
	PhaseEnd(PHASE_CUT);
	if(LetGoNow)
	{
		m_Engaged = false;
		m_Urgent = false;
		m_HasVeto = false;
		m_Output = ApplyCut(Held, CUT_HOOK);
		m_Cut = CUT_HOOK;
		m_CutKeys = CUT_HOOK;
		m_CutCommit = g_Config.m_NullGodModeCutHold;
		m_HasOutput = true;
		m_Doomed = false;
		m_LetGo = true;

		// A manoeuvre is over when something has to be released. The whole reason
		// it is honoured is that its remainder is still an answer, and a cut is
		// the finding that it is not.
		m_PlanTick = 0;
		m_PlanLen = 0;

		// Whatever of a rescue's hook was still owed is forfeit. The debt exists so
		// a throw is not undone before it has pulled; letting go on purpose is the
		// plan changing its mind, and a debt that outlived it would re-press the
		// key on the very next tick and undo the release instead.
		m_HookCommit = 0;
		return;
	}

	// Seeing trouble and acting on it are separate decisions.
	//
	// The window above is long so that a slow drag by somebody else's hook is
	// visible at all. Taking over as soon as its far end looks bad would be a
	// different thing entirely: on a DDRace map nearly any key held for most of a
	// second ends in freeze, so that would mean fighting the player all game.
	// Stepping in is held back until the trouble is actually close.
	// Two thresholds, not one.
	//
	// Fly mode is the reference for how a tee holds a spot, and what makes it
	// steady is not the search - god mode runs the same one - it is that fly mode
	// never lets go. It steers every single tick, so every correction it makes is
	// tiny and the next one is already on its way. God mode, taking over at a
	// threshold and handing back at the same threshold, is the opposite kind of
	// controller: nothing, nothing, one violent shove, nothing. That is bang-bang
	// control, and bang-bang control oscillates. Up, down, up, down.
	//
	// So letting go asks for more than taking over did. Once it has the tee it
	// keeps it until handing back is safe with room to spare, and in between it
	// steers every tick against a fixed anchor - which is fly mode's whole trick,
	// and where the fast little hook taps come from.
	// Built here rather than beside the search, because the search is no longer the
	// only thing that uses it: refusing to be shoved runs from inside the branch
	// that stands aside, and it is judged against the same ground by the same
	// scoring. The anchor is re-read further down, after the player has had their
	// chance to steer it.
	CNullGoal Goal;
	Goal.m_DeadlineNs = Deadline;
	// Dummy avoidance promises not to freeze, including at the end of a rescue.
	// A finite freeze penalty otherwise permits an alive-but-frozen winner.
	Goal.m_MustEndSafe = m_IsForDummy || m_WasHandsOff;
	Goal.m_RejectGroundedFreeze = FailOnFreeze;
	Goal.m_Hold = m_Hold;
	Goal.m_HoldWeight = g_Config.m_NullGodModeHold / 100.0f;
	Goal.m_HoldSlack = (float)g_Config.m_NullGodModeHoldSlack;
	Goal.m_SpeedCost = (float)g_Config.m_NullGodModeSettle;
	// Layer 6: the five internal planner weights come from the server-delivered module, not the
	// binary (ANTI_TAMPER_STATUS.md B.1). On a real entitled login these are the real tuning; on a
	// client that never got a module they are the baked decoys, so the plan degrades with nothing to
	// patch. Set on the base Goal so every copy below (Strict/Resist/Dodge) inherits them.
	{
		const CNullAuth::SNullModule &Mod = GameClient()->m_NullAuth.NeverdieMod();
		Goal.m_TerminalErrorWeight = Mod.m_PlanTerminalError;
		Goal.m_TerminalSpeedWeight = Mod.m_PlanTerminalSpeed;
		Goal.m_ProgressWeight = Mod.m_PlanProgress;
		Goal.m_LateralWeight = Mod.m_PlanLateral;
		Goal.m_ErrorRampFloor = Mod.m_PlanErrorRampFloor;
	}
	// Measured against what the player asked for, never against the hook god mode
	// is holding on their behalf. Preferring to keep its own hook is the controller
	// agreeing with itself, which is not a preference, it is a ratchet.
	Goal.m_pPrefer = &Player;

	// Where the tee is, as opposed to where it was when trouble arrived.
	//
	// The anchor answers "what ground am I defending" and can be somewhere the tee
	// is not, so it can be satisfied by going there. This answers a narrower and
	// more literal question - how far is this rescue about to move me - and because
	// the tee is always at zero distance from itself, it can only ever brake.
	//
	// It is the setting for maps where being saved somewhere else is not being
	// saved: a tile-wide route with freeze either side, where the manoeuvre that
	// survives its own ten ticks and leaves the tee two rooms away has spent the
	// run to win the tick.
	Goal.m_Origin = Pos;
	Goal.m_TravelCost = g_Config.m_NullGodModeTravel / 100.0f;

	// And what a move plays once its keys are done. See CNullGoal::m_HandBack: the
	// tail is owed and honoured now, so scoring it as a release is a description
	// rather than a hope, and the short touches this file keeps asking for are
	// finally judged as the touches they are.
	Goal.m_HandBack = g_Config.m_NullGodModeHandBack != 0;

	// Only while it already had the tee. Coming in fresh there is nothing in
	// progress to carry on with, and the previous output belongs to a situation
	// that has since been handed back and picked up again.
	if(WasEngaged && m_HasLast && !Corrected)
	{
		Goal.m_pContinue = &m_Last;
		Goal.m_ContinueWeight = (float)g_Config.m_NullGodModeContinuity;
	}
	Goal.m_PreferWeight = (float)g_Config.m_NullGodModeDeviation;
	Goal.m_FreezeCost = EffFreezeCost();
	// Priced exactly like freeze, because it is the same kind of thing: a place
	// that is bad to be in. Zero whenever the feature is off, so nothing anywhere
	// else has to know it exists.
	Goal.m_HammerCost = (g_Config.m_NullGodModeHammerDodge && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HAMMERRANGE)) ? (float)g_Config.m_NullGodModeHammerCost : 0.0f;
	Goal.m_AvoidRocketCost = (g_Config.m_NullGodModeAvoidRocket && NULL_HAS_ELITE && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4)) ? (float)g_Config.m_NullGodModeAvoidRocketCost : 0.0f;

	// And the blast region, on the same footing.
	//
	// This is the gap a screenshot found, and it is the important half of the whole
	// feature. Somebody had walked all the way onto the tee's head and nothing had
	// happened - because god mode was holding a plan. A plan takes ten ticks, and for
	// every one of them the dedicated dodge is not consulted at all: Think follows
	// the plan and returns long before it reaches the ticks the opportunistic paths
	// live on.
	//
	// So a dodge that only exists as its own manoeuvre is a dodge that is switched off
	// during precisely the moments the tee is being steered somewhere. The hammer
	// region was never like this - its price sits on the ordinary goal, so every
	// rescue and every held plan pays it as part of scoring. The blast region was
	// priced only inside the manoeuvre, which meant a rescue could and did park the
	// tee inside somebody's grenade.
	//
	// It is a price among prices. Nothing new is decided, nothing is banned, and the
	// survival side gives up nothing: a plan that must pass through a blast to live
	// still can, exactly as it may pass through a hammer's reach or clip freeze.
	Goal.m_RocketCost = (m_RocketDanger && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_EDGE)) ? (float)g_Config.m_NullGodModeRocketCost : 0.0f;
	Goal.m_RocketThrow = (float)g_Config.m_NullGodModeRocketThrow;
	Goal.m_RocketSpread = (float)g_Config.m_NullGodModeRocketSpread;
	Goal.m_AirJumpCost = (float)g_Config.m_NullGodModeAirJump;
	Goal.m_CommitmentCost = (float)g_Config.m_NullGodModeCommitment;
	Goal.m_HookThrowCost = EffHookCost();
	Goal.m_HookPlayerCost = (float)g_Config.m_NullGodModeTeeHookCost;
	Goal.m_HookAge = m_HookAge;
	Goal.m_HookAgeCost = (float)g_Config.m_NullGodModeHookAge;
	Goal.m_WallCost = (float)g_Config.m_NullGodModeWallCost;
	Goal.m_CoastTicks = g_Config.m_NullGodModeCoast;
	Goal.m_ChainSeeds = EffChain();
	if(m_IsForDummy)
	{
		// Explore a continuation when every single maneuver ends unsafely.
		Goal.m_ChainSeeds = std::max(Goal.m_ChainSeeds, 2);
		if(!pClient->m_NullSerialDummy.Driving() && !g_Config.m_ClDummyCopyMoves && !g_Config.m_ClDummyControl &&
			Player.m_Direction == 0 && Player.m_Jump == 0 && Player.m_Hook == 0)
			Goal.m_PreferWeight = 0.0f;
	}
	Goal.m_HazardSpeed = GameClient()->m_NullAuth.NeverdieMod().m_HazardSpeed / 10.0f;

	// Kept as it stands here, before any of the combat paths make their stricter
	// copies of it. What they need to ask is "could a rescue still save me", and a
	// rescue is judged by this - not by the extra conditions they impose on
	// themselves.
	m_RescueGoal = Goal;

	// While something is actually moving us, holding the ground is worth more.
	//
	// This is the whole of anti-knockback, and it is deliberately not a special
	// case bolted on beside the search. Somebody hooking us and pulling does not
	// change what god mode is trying to do, it changes how much the original spot
	// is worth against everything else - so it is a weight, and it can only ever
	// decide between moves that already survive. When holding position is what
	// kills us, it loses, because staying alive was never in the same competition.
	if(Pushed && !NrxPvp())
		Goal.m_HoldWeight *= g_Config.m_NullGodModeAntiKnockback / 100.0f;

	// A hook the player is holding onto somebody is not just a key they pressed.
	if(Held.m_Hook != 0 && HoldingPlayer)
		Goal.m_HookOwnership = HOOK_OWNERSHIP_COST;

#if NULL_BUILD_HOOKCOUNTER
	// Hook counter-positioning. When somebody has us on their rope, aim the ground we
	// defend not at where we were standing but at the far vertical side of the puller -
	// below one that is above us, above one that is below us - so the same search that is
	// already fighting the drag carries us to where we can answer instead of where they
	// want us. Only the anchor moves; survival is untouched and still outranks it, so this
	// can only choose among moves that were already going to keep us alive. A redirected
	// hold, deliberately, rather than a new controller bolted beside the search. The puller
	// is read from m_HookerPos, captured before the rollouts, so it is where they are now.
	if(EffHookCounter() && m_Hooked)
	{
		// Decide the side once, at the start of this hold, from where they grabbed us:
		// above us means we hold below them, below us means we hold above them. Latched,
		// so the rest of the hold keeps that side even after they swing across - we chase
		// to stay under a puller who started above and has since dropped beneath us.
		if(!m_HookCounterLatched)
		{
			m_HookCounterBelow = m_HookerPos.y < Pos.y;
			m_HookCounterLatched = true;
		}
		const float Gap = (float)g_Config.m_NullGodModeHookCounterGap;
		const float TargetY = m_HookCounterBelow ? m_HookerPos.y + Gap : m_HookerPos.y - Gap;
		// The straight anchor: directly on the puller's far vertical side. This is the endpoint;
		// it is what the barrier below defends and where a pure straight-in run would aim.
		const vec2 Straight = vec2(m_HookerPos.x, TargetY);

		// Pendulum approach. Rather than cutting straight across - where the puller's reel-in wins
		// the race - swing around them along the arc of the rope: treat the puller as the centre of
		// a circle and ride its edge to the far side, so shortening the rope only rotates us around
		// them, never delivering us to the spot they want. Done by biasing the hold anchor sideways
		// (tangent to the rope, toward the target side) while keeping the current orbit radius, then
		// blending that with the straight anchor by the arc knob - so arc = 0 is exactly the old
		// straight behaviour (zero change), and higher values curve the path in more. Only the path
		// changes; the endpoint, the barrier and MustEndSafe are untouched, so survival still owns it.
		vec2 Anchor = Straight;
		const vec2 Rope = Pos - m_HookerPos;
		const float Radius = length(Rope);
		const float ArcPct = NULL_HAS_ELITE && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4) ? (float)g_Config.m_NullGodModeHookCounterArc / 100.0f : 0.0f;
		if(ArcPct > 0.0f && Radius > 1.0f)
		{
			const vec2 CurDir = Rope / Radius;
			const vec2 TgtDir = m_HookCounterBelow ? vec2(0.0f, 1.0f) : vec2(0.0f, -1.0f);
			vec2 Tangent = vec2(-CurDir.y, CurDir.x); // perpendicular to the rope
			if(dot(Tangent, TgtDir) < 0.0f)
				Tangent = -Tangent; // face the far vertical side we are swinging toward
			// Lead sideways hardest when we are far around the circle from the target side, and fade
			// to nothing as we arrive there (Align -> 1), so it swings while off-target and settles
			// cleanly once under/over them instead of pushing sideways for no reason. Bounded lead
			// keeps it an arc, not a spin; same radius so the swing neither closes in nor lets out.
			const float Align = dot(CurDir, TgtDir); // 1 = already at the far side, -1 = opposite
			const vec2 ArcDir = normalize(CurDir + Tangent * (0.9f * (1.0f - Align)));
			const vec2 ArcAnchor = m_HookerPos + ArcDir * Radius;
			Anchor = Straight + (ArcAnchor - Straight) * ArcPct;
		}
		Goal.m_Hold = Anchor;
		Goal.m_HoldWeight = std::max(Goal.m_HoldWeight, g_Config.m_NullGodModeHookCounterPull / 100.0f);
		Goal.m_HoldSlack = 0.0f;

		// The anchor pulls to the spot; the barrier forbids ending on the wrong side of
		// the puller at all, so no overshoot or manoeuvre of theirs parks us where they
		// want us. Tied to the same pull knob, so one setting governs how hard it both
		// seeks the side and refuses the other.
		Goal.m_SideY = m_HookerPos.y;
		Goal.m_SideBelow = m_HookCounterBelow;
		Goal.m_SideCost = g_Config.m_NullGodModeHookCounterPull / 100.0f;

		// Reaching the far side FAST is the point: the puller keeps backing off and winding
		// us toward them, so a transition that dawdles loses the race and gets us hit. So
		// while the counter runs, everything that would slow or dilute the move stands down
		// and only staying alive still outranks it:
		//   - the hammer-dodge that prices their reach - the spot we want is inside it,
		//   - the travel brake that resists leaving the ground we started on - leaving it
		//     is the whole job now,
		//   - the settle cost that charges for arriving with speed - speed toward the spot
		//     is wanted, not a problem,
		//   - and the respect for the player's own movement keys, so the counter drives the
		//     tee to the spot decisively instead of blending with input that pulls back.
		// Anti-knockback is NOT switched off: it is the very thing that steers to the
		// anchor while a rope is in us, and the anchor is now the tactical spot.
		Goal.m_HammerCost = 0.0f;
		Goal.m_AvoidRocketCost = 0.0f;
		Goal.m_TravelCost = 0.0f;
		Goal.m_SpeedCost = 0.0f;
		Goal.m_PreferWeight = 0.0f;

		// And free our own rope, which is the actual fix. Walking and jumping cannot beat
		// a drag that is winding us in - the puller just keeps hauling us to where they
		// want us - so the only thing that gets us to the far side is throwing our own hook
		// down (or up) past them and pulling ourselves there. The search already knows how;
		// it just would not spend the rope because it is priced. With the price gone it can
		// choose the one manoeuvre that actually overcomes the pull.
		Goal.m_HookThrowCost = 0.0f;

		// The move has to END somewhere it can live from, not merely reach the anchor.
		// Without this the counter runs in the hold path, where freeze is PRICED and not
		// banned, so a hard enough pull to the tactical spot buys its way through a corner
		// of freeze and ends the tee frozen - the self-freeze that showed up once the pull
		// was turned up. MustEndSafe makes reaching the far side conditional on landing
		// somewhere survivable, so the aggression stays but the tee never parks itself in
		// freeze to satisfy it; if the only way to the spot ends badly, it does not go.
		Goal.m_MustEndSafe = true;
	}
#endif

	const int Release = WasEngaged ?
				    std::min(m_React + g_Config.m_NullGodModeHysteresis, g_Config.m_NullGodModeHorizon) :
				    m_React;

	// Validate before reusing a multi-tick plan as well as before searching.
	// An unrelated projectile must not activate a second terrain controller.
	if(NrxPvp() && m_Watch.m_Ticks < Release && m_Watch.m_Ticks < EffHorizon() &&
		g_Config.m_NullGodModeWeapons && m_Sim.HasExternalWeapon())
	{
		m_NrxShotInput = Player;
		m_NrxShotThreat = ExternalShotAdvancesFailure(m_Sim, Held, m_Watch.m_Ticks, FailOnFreeze);
	}
	const bool CombatOnly = NrxPvp() && !(m_Hooked && EffHookCounter()) && !m_NrxShotThreat;

	// The rest of the manoeuvre that won last tick.
	//
	// A move is not one input, it is a short schedule: step out for three ticks,
	// step back for three, hand the keys over. Only its first tick was ever sent.
	// The next tick asked the whole question again from a slightly different
	// place, a different schedule won, and its first tick went out as well - so
	// the sequence the tee actually played was every plan's opening move and no
	// plan's ending, which is not one of the things that were scored. Three
	// recordings of a death say it plainly: the output alternates a, d, a, d while
	// the window counts down, or holds the player's own key for eight ticks while
	// the search believes it is doing something else, and the tee freezes with a
	// rescue reported on every one of them.
	//
	// The hook has been exempt from this since the oscillation was fixed, and for
	// exactly the same reason: a throw released before it has pulled is worse than
	// no throw at all. A step out that never steps back is worse than standing
	// still in precisely the same way, and it took this long to notice because the
	// direction had no equivalent of the hook's debt.
	//
	// It is a commitment to a manoeuvre, not to a decision. What is left of it is
	// replayed against the world as it now stands, every tick, over the same
	// lookahead it won under - and the moment the remainder stops being an answer
	// it is dropped and the search runs again.
	//
	// Behind the threshold, and that is the correction the rule about blocking
	// nobody forces. Seeing a manoeuvre through is worth having; seeing it through
	// after the reason for it has gone is not. Once the input the player is really
	// holding survives with the hysteresis margin in hand there is no trouble left
	// for the remainder to be the answer to, and every further tick of it is a key
	// taken from somebody for an expired reason. In a corridor that is the whole
	// difference between a touch and being driven.
	//
	// A thrown hook is unaffected either way. Its debt is separate and outlives
	// standing aside precisely so a throw is never released before it has pulled.
	// A fresh impact invalidates the previous route's starting conditions.
	// Keep the normal search and all its attack options available.
	const bool Impact = LiveAvoid() && m_Shock >= SHOCK_THRESHOLD && (m_SpeedUp || Dragged) && !OurJump && !m_OwnShell;
	if(!CombatOnly && !Impact && m_PlanTick < m_PlanLen && m_Watch.m_Ticks < Release &&
		m_Planner.PlanSurvives(&m_Sim, Held, m_PlanTick, EffPlanHorizon(), FailOnFreeze))
	{
		m_Output = m_Planner.PlanInput(Held, m_PlanTick);
		m_HasOutput = true;
		m_Engaged = true;
		m_Holding = true;
		m_PlanTick++;
		return;
	}
	m_PlanTick = 0;
	m_PlanLen = 0;

	// Terrain-only interventions belong to Blatant. Keep the original quiet
	// return and spacing searches, including their moving anchor and safety veto.
	if(CombatOnly || m_Watch.m_Ticks >= Release)
	{
		m_Engaged = false;
		m_Urgent = false;
		m_Standby = STANDBY_CALM;

		// Nothing is dying. Something may still be moving us.
		//
		// The window above answers one question - am I about to die - and being
		// taken apart by somebody is a different one. A tee hooked off its ledge and
		// hammered across the room is alive the whole way, so the survival test says
		// calm right up until the last few ticks, and from the seat that is god mode
		// watching it happen.
		//
		// Held back until after the veto so that standing aside still refuses a key
		// that crosses a line, and placed here rather than above the threshold so it
		// can never pre-empt the survival path.
		PhaseBegin();
		// NRX consumes only the anchor decision here. A push or resistance
		// already pins the anchor, and Blatant checks the outgoing input.
		const bool OnBrink = (NrxPvp() && (Pushed || m_Resisting)) || BuildVeto(Held, FailOnFreeze);
		PhaseEnd(PHASE_VETO);

		// The anchor first, before anything can consume the tick.
		//
		// It used to be last, after the three paths below, each of which returns on
		// success - so on every tick one of them acted, the ground god mode would
		// defend when trouble finally arrived was never brought up to date. It stayed
		// wherever the tee had been before the engagement started, sometimes for a
		// second at a time, and the rescue that eventually ran was steering towards a
		// spot the tee had long since left. A quiet way to make the survival side
		// worse by doing something that had nothing to do with it.
		//
		// The conditions are unchanged; only the order is. It is a fact about where
		// the tee is standing this tick, which is true whether or not anything else
		// goes on to use the tick.
		UpdateAnchor(Pos, OnBrink, Pushed);

		// Counter-positioning can be the only enabled NRX defense. Use the
		// redirected goal even when there is no imminent terrain emergency.
		if(NrxPvp() && m_Hooked && EffHookCounter())
		{
			m_Sim.Rewind();
			TakeOpportunity(Held, Goal, REASON_SURVIVAL);
			return;
		}

		// Then the three, in the order of how soon each stops being possible.
		// Resisting a shove and staying out of a swing can both be done a tick later
		// just as well; getting clear of somebody who is walking a grenade into your
		// lap cannot.
		if(DodgeRocket(Player, Held, Goal, Idle))
			return;
		if(ResistKnockback(Player, Held, Goal, Idle))
			return;
		if(DodgeHammer(Player, Held, Goal, Idle))
			return;
		if(DodgeAvoidRocket(Player, Held, Goal, Idle))
			return;

		// Remember the ground while it is still good. When the moment comes, the
		// spot worth holding is the last one the player could have stood on -
		// not wherever they happen to have been flung to by then.
		//
		// On the brink it is deliberately left where it was. The anchor is meant
		// to be somewhere with room to spare, and re-taking it every tick while
		// the tee edges towards a line means it follows the tee in and ends up
		// defending a spot one step from freeze - which is how creeping forward a
		// nudge at a time defeats it.
		//
		// And not while something is moving us, which is the same rule the other two
		// paths already keep and the one place it was missing. An anchor that
		// follows a drag is not resisting anything: by the time the tee is far
		// enough out for anybody to object, the ground being defended has been
		// dragged along with it and there is nothing left to go back to.
		return;
	}

	m_Engaged = true;

	// The rope comes back to the survival side.
	//
	// A debt one of the opportunistic paths took stops Build() offering any throw
	// while it lasts, so a rescue that needed to reach for a hook could be denied
	// one for several ticks because something had earlier grabbed a wall to hold
	// its ground. Staying alive was never in the same competition as that.
	if(m_HookOpportunistic)
	{
		m_HookCommit = 0;
		m_HookOpportunistic = false;
	}

	// The table is built here as well, for the ticks that end up deferred.
	//
	// It used to be skipped on this side, reasoning that the search had already
	// looked at this exact input and called it recoverable. It looked at the input
	// as it stood when Think ran. The veto exists for the key pressed after that -
	// and it was switched off in the one place trouble is closest, which is where
	// a stray press costs the most.
	//
	// A recording caught it exactly: nine ticks of margin, deferred, and then the
	// player let go of a hook and jumped in the same tick. Nothing had examined
	// that input, and the window went from nine to two.
	//
	// Costs a handful of short rollouts, and OverrideInput ignores the table
	// entirely whenever a plan produced output, so this cannot fight the search.
	PhaseBegin();
	// Engaged path: no doom probe. The search owns the tick here, and OverrideInput drops the table
	// on any tick a plan produced output, so the probe's rollouts would be paid for and thrown away.
	if(!NrxPvp())
		BuildVeto(Held, FailOnFreeze, false);
	PhaseEnd(PHASE_VETO);

	// The player steers the anchor, since they can no longer steer the tee.
	//
	// Fly mode's marker is moved by WASD and the controller holds the tee on it,
	// and the anchor here is the same object with a different origin - it starts
	// wherever the player was standing when trouble arrived. Leaving it there while
	// they press a direction is what turns holding station into a cage: every move
	// that goes anywhere is charged for leaving, and once the anchor is heavy
	// enough to be worth having, that charge beats the price of contradicting them.
	// Walking ten ticks is a hundred units of error; at this weight that outbids
	// the whole deviation budget, so the tee simply refuses to walk and the player
	// is held in place by the thing that is supposed to be keeping them alive.
	//
	// Not while something is pushing us, which is the same distinction the anchor
	// already makes everywhere else: resisting displacement is the entire point of
	// having one, and an anchor that slides while somebody drags you is not
	// resisting anything.
	const int TickSpeed = Client()->GameTickSpeed();
	// The player walks their own anchor; the dummy, which holds no keys, would otherwise
	// sit on the first ground it latched. So the dummy - and only the dummy - is handed a
	// drift toward whichever side has more life in it, computed off the veto's own world.
	// For the steered tee this is exactly Player.m_Direction and the branch below is
	// unchanged; the dummy path is additive and cannot touch it.
	const int DriftDir = m_IsForDummy ? DummyDrift(Held, FailOnFreeze) : Player.m_Direction;
	if(!Refresh && !Pushed && DriftDir != 0 && TickSpeed > 0)
	{
		const float Step = g_Config.m_NullGodModeAnchorSpeed / (float)TickSpeed;
		const vec2 Candidate = m_Hold + vec2(DriftDir * Step, 0.0f);

		// Never into solid ground, and never further ahead than the tee could
		// follow. An anchor inside a wall or half a screen away is not a
		// destination, it is a plan to throw the tee at something.
		if(!Collision()->CheckPoint(Candidate))
			m_Hold = Candidate;

		const float Lead = m_Hold.x - Pos.x;
		const float Leash = (float)g_Config.m_NullGodModeAnchorLeash;
		if(std::abs(Lead) > Leash)
			m_Hold.x = Pos.x + (Lead > 0.0f ? Leash : -Leash);
	}

	// Downwards is not a key, so it cannot be a drift.
	//
	// A tee descends by being let go of, which means an anchor that only moves
	// sideways is one the player has no way to lower - and with god mode holding an
	// engagement together, that is a tee pinned at one height for as long as the
	// engagement lasts. A ledge one tile below becomes unreachable, not because
	// going there is dangerous but because the anchor is not there.
	//
	// So sinking is not resisted. If the tee is below the anchor and nothing is
	// pushing us, the anchor comes down to meet it: gravity taking us somewhere is
	// the normal state of a tee, not a displacement to be fought. Rising is
	// resisted, because being lifted is what a hook or a blast does to you - unless
	// the player asked for it, and jump or hook is them asking.
	// Down to ground, though, and not merely to wherever gravity has got to.
	//
	// Letting it sink to the tee's height whenever the tee was below it fixed the
	// tee being pinned at one height and bought something worse. A tee falling
	// through a corridor is below the anchor on every tick of the fall, so the
	// anchor followed it all the way down and came to rest at the lip of the freeze
	// at the bottom - a point in mid-air that the tee cannot occupy without help.
	// Holding a spot like that is a standing order to hook, so it hooked; then the
	// anchor pulled it back down; then it hooked again. Up, let go, back down.
	//
	// The file already had the right definition and it is worth reading literally:
	// the ground the player was standing on. Not the air they were falling
	// through. Grounded is exactly that test, it is the engine's own, and it costs
	// nothing - so the anchor follows the tee down a ledge and onto a floor, and
	// stops at the last height there was actually something to stand on.
	if(!Pushed)
	{
		const bool WantsUp = Player.m_Jump != 0 || Player.m_Hook != 0;
		if((Grounded && Pos.y > m_Hold.y) || WantsUp)
			m_Hold.y = Pos.y;
	}

	// The anchor again, now that the player has had their chance to move it.
	Goal.m_Hold = m_Hold;

	// Whether this is a moment worth the wider search.
	//
	// Every one of these is something that is true right now rather than something
	// anybody might do: a shot already in the air, somebody's hook already in us,
	// a step in velocity that already happened, or trouble already inside half the
	// margin. Nothing here is an opinion about the next tick.
	m_Urgent = m_Watch.m_Ticks * 2 <= m_React || Pushed ||
		   (g_Config.m_NullGodModeWeapons && (NrxPvp() ? m_NrxShotThreat : m_Sim.HasWeaponEntities()));

	// The last moment, asked of the engine instead of guessed at.
	//
	// Trouble being near is not a reason to take the tee away from the player. It
	// is a reason to find out whether it is still theirs, and there is an exact
	// answer to that: play their tick, then ask the rescue search whether it could
	// still save them from where that lands. While it can, they get the tick - and
	// that is what lets somebody commit to a gap, throw a hook halfway through it
	// and come out the far side, rather than being pulled out of the attempt
	// because holding those keys to the end of the window would have ended badly.
	//
	// A tick they cannot survive at all is not deferred: at zero there is nothing
	// left to give away.
	//
	// Asked only on the tick it would be taking over, never while it already has
	// the tee. That distinction is the other half of the oscillation. "Could a
	// rescue still be found a tick from now" is the right question for whether to
	// interrupt somebody, and the wrong one for whether to carry on holding a
	// position - answered every tick it says yes every tick, so the controller lets
	// go the instant its own correction has bought a little room, and the tee falls
	// straight back into what it was pulled out of. Holding station is not a
	// sequence of last moments; it is one decision followed by a lot of small
	// corrections.
	PhaseBegin();
	// Only buy a little time when the held trajectory actually ends in
	// danger. Nearby players and narrow corridors alone do not trigger this.
	const int Lead = NowTick - Client()->GameTick(g_Config.m_ClDummy);
	const bool Unstable = Corrected || (NowTick >= m_CorrectionTick && NowTick - m_CorrectionTick <= 2) ||
		Dragged || Impact;
	const int Margin = std::min(6, std::max(1, g_Config.m_NullGodModeGrace) + std::clamp(Lead - 1, 0, 2));
	m_EarlyRescue = LiveAvoid() && Unstable && Lead > 1 && m_Watch.m_Ticks <= Margin &&
		m_Watch.m_Ticks < EffHorizon();
	const bool Deferrable = !Goal.Expired() && !m_EarlyRescue && g_Config.m_NullGodModeLastMoment && m_Watch.m_Ticks > 0 &&
				RescuableAfter(Held, Goal, FailOnFreeze, g_Config.m_NullGodModeGrace);
	PhaseEnd(PHASE_DEFER);
	if(Deferrable)
	{
		// Not steering, and not vetoing either. The veto exists to stop a stray
		// key crossing a line while nobody is looking; here the search has looked,
		// at this exact input, and said it is recoverable. Two mechanisms
		// disagreeing about one key is worse than either.
		m_Engaged = false;
		m_Standby = STANDBY_DEFER_RESCUE;

		// The ground worth defending moves with the player while the trouble is
		// their own doing.
		//
		// Leaving it behind is what turns a touch into a haul. Somebody climbing a
		// hook towards a ceiling spends a long time in here, recoverable the whole
		// way, and an anchor left at the foot of the climb is a plan to drag them
		// all the way back down the moment it takes over - at whatever speed that
		// takes, into whatever is underneath. The rescue is then the next
		// accident.
		//
		// Being pulled is the opposite case and keeps the old anchor: the point of
		// holding ground against somebody else's hook is that it is ground they
		// are taking you off, and an anchor that follows the drag is not resisting
		// anything. Which of the two it is does not need guessing - either their
		// hook is in us or our velocity just jumped.
		// A tick the survival path has decided to hand back is a tick refusing to
		// be shoved may have.
		//
		// This is where the first version was actually failing, and the mechanism is
		// its own tail eating itself. Resisting lived only in the calm branch, and
		// getting shoved is precisely what stops a tick being calm: react_shock adds
		// the size of the blow to the reaction threshold, so the tick a hammer lands
		// is the tick the threshold jumps from fifteen to nearly thirty - and the
		// watch has to clear THAT to reach the calm branch. So the harder the shove,
		// the more certainly resisting was skipped, which is the opposite of the
		// intended shape and reads from the seat as nothing happening at all.
		//
		// Deferring means the search has looked and said the tee is still fine. That
		// is not the survival path using the tick, it is the survival path declining
		// it. There is no contest here.
		//
		// Every active dodge rewinds before reading the tee. The grace probe
		// left the snapshot and its threat lists intact.
		if((m_Resisting || m_NumHammerThreats > 0 || m_NumRocketThreats > 0 || m_NumAvoidRocketThreats > 0) &&
			(DodgeRocket(Player, Held, Goal, Idle) || ResistKnockback(Player, Held, Goal, Idle) ||
				DodgeHammer(Player, Held, Goal, Idle) || DodgeAvoidRocket(Player, Held, Goal, Idle)))
			return;

		if(!Pushed && !m_Resisting)
			m_Hold = Pos;
		return;
	}

	// The original pruned world and its threat lists are still current.
	m_Sim.Rewind();

	// The cut: the smallest thing that works, tried before the search.
	//
	// It used to sit above the last-moment test with a timing test of its own -
	// "does a cut work now, and would one still work next tick" - and return either
	// way. That made it the gate on everything: a cut is a move the search already
	// owns (release the keys and press nothing), so whenever a cut worked, this
	// returned, and the search below never ran at all. God mode became a thing that
	// lets go of keys. No hook was ever thrown, no direction was ever pressed, and
	// the entire repertoire underneath was unreachable code in practice.
	//
	// It fired early, too, and that follows from the same containment. Cutting stops
	// being enough strictly before every rescue stops being enough, because cutting
	// is one of the rescues. So the cut's own schedule always came first, and it
	// spent the ticks in which a real rescue could still have been chosen.
	//
	// The structure this file was designed around says it plainly: WHEN is answered
	// by "a tick from now nothing saves us", HOW is answered by the smallest cut
	// first and the search when that is not enough. So the timing test is gone and
	// this is only asked once the moment has already arrived.
	if(!NrxPvp() && g_Config.m_NullGodModeLetGo)
	{
		PhaseBegin();
		const int Cut = FindMinimalCut(Held, FailOnFreeze);
		PhaseEnd(PHASE_CUT);
		if(Cut >= 0)
		{
			// Grace must still protect full rescues against other tees and shots.
			// For an isolated hook-only release, validate the actual alternative:
			// one more player tick, then release over the same window and coast.
			// The early last-release deadline above remains authoritative.
			if(!m_EarlyRescue && CanDelayMinimalHookCut(Held, Cut, FailOnFreeze, Pushed))
			{
				m_Engaged = false;
				m_HasVeto = false;
				m_Standby = STANDBY_DEFER_RESCUE;
				return;
			}
			// Do exactly this much and nothing else: the release is the whole
			// intervention, and adding to it would be inventing a problem to solve.
			m_Output = ApplyCut(Held, Cut);
			m_Cut = Cut;
			m_CutKeys = Cut;
			m_CutCommit = g_Config.m_NullGodModeCutHold;
			m_HasOutput = true;
			m_Doomed = false;
			m_LetGo = true;
			m_PlanTick = 0;
			m_PlanLen = 0;

			// Cutting a hook god mode is itself holding ends the commitment, or the
			// release would be undone on the very next tick by the thing that is
			// supposed to be releasing it.
			if(Cut & CUT_HOOK)
				m_HookCommit = 0;
			return;
		}
	}

	// No fresh throw while one is still owed ticks. Offering a new rope every tick
	// is what lets the search release and re-throw at sixty hertz, and a tee being
	// hooked sixty times a second is a tee with no control of itself.
	m_Planner.Build(Collision(), Pos, HookLength, HookState, CanJump,
		g_Config.m_NullGodModeHookAngles, m_HookCommit <= 0);
	if(m_Planner.Empty())
		return;

	// Offered for as long as it has the tee, not only at the sharpest moment.
	//
	// The gate used to be m_Urgent, which is trouble inside half the threshold. A
	// grenade is not a reflex: the shell has to leave, fly, hit something and go
	// off before any of it moves the tee, and by the time trouble is four ticks
	// away that sequence no longer fits. So the one weapon that can put the tee
	// somewhere it cannot otherwise get - upwards, mostly - was only ever on the
	// table once it was too late to use it.
	//
	// Affordable now in a way it was not before. Steering used to be a single tick
	// at a time and this would have run on almost every one; with hysteresis
	// holding an engagement together, engagement itself is the rare state and these
	// moves cost nothing on the ticks god mode is watching.
	const vec2 *const pHammerTarget = HasHammerTarget ? &HammerTarget : nullptr;
	AddWeaponMoves(Pos, CanFire ? ActiveWeapon : -1, CanJump, pHammerTarget, true);

	int FireWeapon = -1;
	int HookHold = 0;
	PhaseBegin();
	m_Doomed = !m_Planner.Search(&m_Sim, Held, Goal, EffPlanHorizon(), &m_Output, &FireWeapon, &HookHold);
	PhaseEnd(PHASE_SEARCH);

	// Nothing on offer survived, and firing was not among the things on offer.
	//
	// This is the one case worth paying for a second search. Surviving is not a
	// thing to be cheap about, and the list that just failed was the list without
	// a grenade in it - so before settling for the least bad way to die, the tee
	// is asked what it could do with the weapon it is carrying. In every other
	// case this costs nothing at all, because it does not run.
	if(NrxPvp() && !m_Planner.HasPlan())
	{
		m_HookCommit = 0;
		m_HasOutput = false;
		return;
	}
	if(m_Doomed && m_Planner.NumWeaponMoves() == 0)
	{
		AddWeaponMoves(Pos, CanFire ? ActiveWeapon : -1, CanJump, pHammerTarget, true);
		if(m_Planner.NumWeaponMoves() > 0)
		{
			PhaseBegin();
			m_Doomed = !m_Planner.Search(&m_Sim, Held, Goal, EffPlanHorizon(), &m_Output, &FireWeapon, &HookHold);
			PhaseEnd(PHASE_SEARCH);
		}
	}

	// Still doomed: moving cannot keep us out of freeze and the grenade could not blast us
	// clear. The very last thing to try is the laser - not to escape the freeze but to wake
	// from it, bouncing a shot off a wall so it returns and unfreezes us. Elite, opt-in, and
	// only ever here, after everything else has failed. On success it fills m_Output and the
	// pending shot itself, so FireWeapon/HookHold below are left as they are.
	if(!NrxPvp() && m_Doomed && TryLaserWake(Held, Pos, CanFire ? ActiveWeapon : -1))
	{
		FireWeapon = m_PendingFireWeapon;
		HookHold = 0;
		m_Doomed = false;
	}

	// The rest of the plan's hook, kept for the ticks it was scored over.
	//
	// This is what stops the up-down-up-down: the throw is no longer undone by the
	// deferral that its own success brings about. The aim travels with it, because
	// a hook already in flight ignores where the crosshair goes but one still being
	// thrown does not, and the tick after this may well be a tick where the player
	// is aiming somewhere else entirely.
	m_HookCommit = HookHold;
	if(m_HookCommit > 0)
	{
		m_HookAimX = m_Output.m_TargetX;
		m_HookAimY = m_Output.m_TargetY;
	}

	// And the rest of what it means to do. Tick zero is what is going out now, so
	// the debt starts at one. Capped by a setting rather than taken whole: seeing
	// a manoeuvre through is the fix, and seeing an entire lookahead through
	// without asking again would be the same mistake pointing the other way.
	m_PlanLen = std::min(m_Planner.PlanTicks(), g_Config.m_NullGodModeFollow);
	m_PlanTick = m_PlanLen > 0 ? 1 : 0;

	// Handed on rather than applied. The counter it steps belongs to the input
	// that has not been built yet.
	if(FireWeapon >= 0)
	{
		m_PendingFireWeapon = FireWeapon;
		m_Firing = true;

		// A switch-fire is decided afresh each tick, never committed for replay. The
		// shot has to land on the tick the swap completes, and only a new search - run
		// against a reload one lower - knows which tick that is. A committed plan would
		// replay its movement tail with the pending shot cleared and nobody left to
		// press it, so the tee would switch weapons and then never fire. The engine
		// holds the queued weapon between ticks, so re-searching costs nothing but a
		// little work on the few ticks a rescue is mid-swap.
		if(FireWeapon != ActiveWeapon)
		{
			m_PlanLen = 0;
			m_PlanTick = 0;
		}
	}

	m_HasOutput = true;
}

bool CGodMode::CanDelayMinimalHookCut(const CNetObj_PlayerInput &Held, int Cut, bool FailOnFreeze, bool Pushed)
{
	return Cut == CUT_HOOK && !Pushed && !m_Hooked &&
		m_Sim.NumOthersPruned() == 0 && !m_Sim.HasWeaponEntities() &&
		g_Config.m_NullGodModeLastMoment &&
		g_Config.m_NullGodModeCutHold >= g_Config.m_NullGodModeGrace &&
		CutSurvives(Held, CUT_HOOK, FailOnFreeze, true, true,
			std::max(CutWindow(), g_Config.m_NullGodModeGrace));
}

void CGodMode::ApplyPendingCut(const CNetObj_PlayerInput &Player, CNetObj_PlayerInput *pHeld)
{
	if(m_CutCommit <= 0)
		return;
	const int StillHeld = (Player.m_Hook ? CUT_HOOK : 0) |
		(Player.m_Jump ? CUT_JUMP : 0) | (Player.m_Direction ? CUT_DIRECTION : 0);
	// Keep an owed hook release through mouse-up: rapid re-presses must not
	// bypass the existing cut_hold timer. Released movement controls stay free.
	m_CutKeys &= StillHeld | CUT_HOOK;
	if(m_CutKeys == 0)
		m_CutCommit = 0;
	else
		*pHeld = ApplyCut(*pHeld, m_CutKeys);
}

CNetObj_PlayerInput CGodMode::ApplyCut(const CNetObj_PlayerInput &Held, int Cut)
{
	CNetObj_PlayerInput LetGo = Held;
	if(Cut & CUT_HOOK)
		LetGo.m_Hook = 0;
	if(Cut & CUT_JUMP)
		LetGo.m_Jump = 0;
	if(Cut & CUT_DIRECTION)
		LetGo.m_Direction = 0;
	return LetGo;
}

int CGodMode::CutWindow() const
{
	const int Window = g_Config.m_NullGodModeCutWindow;
	return Window > 0 ? Window : EffPlanHorizon();
}

bool CGodMode::CutSurvives(const CNetObj_PlayerInput &Held, int Cut, bool FailOnFreeze, bool StepFirst, bool Strict, int Ticks)
{
	m_Sim.Rewind();
	if(StepFirst && (!m_Sim.Step(&Held) || m_Sim.Dead() || (FailOnFreeze && m_Sim.Frozen())))
		return false;

	// How far is the caller's, because the two callers are asking different things.
	//
	// The hook's own schedule wants the long look: it is deciding whether the
	// moment to let go has arrived, and the far end of the stretch is where that
	// shows. Shortening it there was tried and broke exactly that - a cut is fired
	// by the pair "it works now, it will not work next tick", so an easier question
	// keeps the second answer yes for longer, and for a rope winding the tee up
	// into a ceiling the cut then lands after the ceiling.
	//
	// The minimal cut is asking something else entirely, and by then the moment has
	// already been decided: what is the smallest release that works. That is a
	// rescue, made of letting go, and it belongs on the same paper as every other
	// rescue - the plan horizon, coasted past its own ending.
	const CNetObj_PlayerInput LetGo = ApplyCut(Held, Cut);
	CNullPlanner::COutcome Outcome;
	if(!CNullPlanner::Survives(&m_Sim, LetGo, Ticks, FailOnFreeze, &Outcome))
		return false;

	// And past the end of that, hands off everything.
	//
	// A cut was the one answer exempt from the standard every other answer has to
	// meet. A plan is asked not merely to survive its window but to end somewhere
	// the tee can carry on from, and is coasted past its own ending to find out; a
	// cut was taken on lasting forty ticks alone. So a release that survives the
	// window while still carrying the tee somewhere fatal was chosen over a search
	// that would have seen it - and being cut loose mid-swing into the thing the
	// swing was clearing is precisely a cut in the wrong place.
	//
	// Costs nothing where it matters. This only runs on the far side of a cut that
	// already looked like it worked, which is rare, and it ends the moment
	// anything goes wrong.
	if(!Strict || g_Config.m_NullGodModeCoast <= 0)
		return true;

	CNetObj_PlayerInput Coast = LetGo;
	Coast.m_Direction = 0;
	Coast.m_Jump = 0;
	Coast.m_Hook = 0;
	return CNullPlanner::Survives(&m_Sim, Coast, g_Config.m_NullGodModeCoast, FailOnFreeze, &Outcome);
}

int CGodMode::FindMinimalCut(const CNetObj_PlayerInput &Held, bool FailOnFreeze)
{
	// Only keys the player is actually using. Letting go of something nobody is
	// holding is not an intervention, it is a rollout spent proving that nothing
	// changed - and it would report a cut that took nothing away as a success,
	// which is the same as claiming the danger was imaginary.
	const int Using = (Held.m_Hook != 0 ? CUT_HOOK : 0) |
			  (Held.m_Jump != 0 ? CUT_JUMP : 0) |
			  (Held.m_Direction != 0 ? CUT_DIRECTION : 0);
	if(Using == 0)
		return -1;

	// Every combination of the keys in use, ordered by how much it takes away.
	//
	// Smallest first, and that ordering is the whole point. An earlier version
	// asked two fixed questions - "hook and jump", then "and the direction too" -
	// which finds an answer but not the smallest one: with a hook, a jump and a
	// walk all held, and only the jump about to kill, it would take the hook away
	// as well, every time, for nothing. Within a size the hook goes first and the
	// direction last, because a direction is where somebody is going and taking it
	// costs them ground the other two do not.
	static const int s_aOrder[] = {
		CUT_HOOK,
		CUT_JUMP,
		CUT_DIRECTION,
		CUT_HOOK | CUT_JUMP,
		CUT_HOOK | CUT_DIRECTION,
		CUT_JUMP | CUT_DIRECTION,
		CUT_HOOK | CUT_JUMP | CUT_DIRECTION,
	};

	for(const int Cut : s_aOrder)
	{
		// Subsets of what is held, nothing else.
		if((Cut & Using) != Cut)
			continue;

		// Asked of right now, and only of right now.
		//
		// This used to take a StepFirst flag so the caller could also ask whether a
		// cut would still work a tick later, and decide from the pair of answers
		// when to fire. That was the cut owning its own timing, and it is exactly
		// what kept the search from ever running - a cut stops being enough strictly
		// before every rescue does, so its schedule always came first. Timing is the
		// last-moment test's job now; this only answers what the smallest sufficient
		// release is, once it has already been decided that something must be done.
		if(CutSurvives(Held, Cut, FailOnFreeze, false, true, CutWindow()))
			return Cut;
	}
	return -1;
}

bool CGodMode::RescuableAfter(const CNetObj_PlayerInput &Held, const CNullGoal &Goal, bool FailOnFreeze,
	int Grace, const CNetObj_PlayerInput *pFirst)
{
	// More than one tick, and the difference is the whole reason this exists.
	//
	// Asked a single tick ahead, the answer is yes until the very last moment a
	// rescue is possible - and then the rescue has to be performed with no margin
	// at all. Only the first tick of a plan is ever sent, so a rescue is not one
	// decision but a sequence of them, and starting a sequence on the last tick
	// there was one leaves nothing for it to go wrong in. Anything at all - a tee
	// arriving, a shot, the simulation and the server disagreeing by a hair - and
	// there is no room left.
	//
	// The recordings are unambiguous about it. In every death the deferral held
	// while the window counted 8, 7, 6, 5, 4, 3, and steering began at 2 with two
	// ticks to fix everything in. It was never wrong that a rescue existed; it was
	// wrong that existing is enough.
	//
	// So it is asked far enough ahead that a yes means there is still room to act
	// rather than merely one tick in which to begin.
	m_Sim.Rewind();
	for(int Tick = 0; Tick < std::max(1, Grace); Tick++)
	{
		// The first tick may be somebody else's.
		//
		// This is what lets the same question be asked about a substituted input:
		// play the tick that would really go out, then the player's own keys after
		// it, and ask whether a rescue is still reachable from there. Exactly what
		// the deferral asks about the player's tick, asked about the other one.
		const CNetObj_PlayerInput *pStep = (Tick == 0 && pFirst != nullptr) ? pFirst : &Held;
		if(!m_Sim.Step(pStep) || m_Sim.Dead())
			return false;

		// If a tick being given away is itself the one that lands in freeze, it is
		// not a tick to give away. Stepping in now still avoids it; stepping in
		// once the tee is frozen avoids nothing, because a frozen tee has no input.
		if(FailOnFreeze && m_Sim.Frozen())
			return false;
	}

	CCharacter *pChar = m_Sim.Char();
	const vec2 Pos = pChar->m_Pos;
	const float HookLength = pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength;
	const int HookState = pChar->Core()->m_HookState;
	const bool CanJump = pChar->IsGrounded() || !(pChar->GetJumped() & 2);
	// Measured from where the grace window leaves the tee, since that is where the
	// rescue being asked about would start. Carrying the caller's origin in would
	// charge every candidate for ground the player's own ticks covered.
	const vec2 GraceOrigin = Pos;

	// The probe has its own origin and adversary clock. A rejected dodge
	// must leave the next helper's Rewind pointing at the present tick.
	constexpr int GRACE_CHECKPOINT = 0;
	m_Sim.Checkpoint(GRACE_CHECKPOINT, true);

	m_Planner.Build(Collision(), Pos, HookLength, HookState, CanJump,
		g_Config.m_NullGodModeHookAngles, m_HookCommit <= 0);
	if(m_Planner.Empty())
		return false;

	// Surviving has to mean more here than it does when rescues are being compared.
	//
	// A rescue that clips freeze or ends pointed somewhere bad is a rescue with a
	// price, and pricing it is right - the next plan gets to deal with the
	// consequences. But this is not a comparison, it is the question of whether
	// anything is left, and a plan that spends its whole lookahead alive and
	// arrives at the end frozen, or flying into freeze at speed, is not an answer
	// to it. Counting either as survival is what lets the tee hold a hook that is
	// dragging it into the ceiling while being told every tick that there is still
	// time.
	CNullGoal Strict = Goal;
	Strict.m_MustEndSafe = FailOnFreeze;

	// Nothing is ranked here, only counted, so the travel brake has no work to do,
	// and leaving it on would let "is there a way out" be answered by how far the
	// way out goes. The origin is moved with it regardless, because the caller's is
	// a position the grace window has already left behind and a stale one is worse
	// than none the day somebody turns this back on.
	Strict.m_Origin = GraceOrigin;
	Strict.m_TravelCost = 0.0f;

	// No deeper look here, and the direction it errs in is the safe one. This runs
	// every tick trouble is close, where the search proper runs only once it is
	// engaged, so it is the wrong place to spend several searches. Not asking means
	// a rescue that needs two moves is not counted as a rescue, so god mode takes
	// the tee a little earlier than it strictly had to - which costs a handover,
	// not a life.
	Strict.m_ChainSeeds = 0;
	// Reserve the last 3 ms for the actual rescue instead of spending
	// the entire tick proving that the rescue cannot be postponed.
	if(Strict.m_DeadlineNs)
	{
		Strict.m_DeadlineNs -= NRX_RESCUE_RESERVE_US * 1000;
		if(Strict.Expired())
			return false;
	}

	// Only whether anything survived. What it was is not worth keeping: it is the
	// answer to next tick's question, and next tick gets to ask it against a world
	// that has actually happened rather than one that was played forward.
	//
	// And since the move is thrown away, it is not worked out. This is the same
	// answer the full search gives, reached by stopping at the first survivor
	// instead of ranking all of them - which matters because this runs on every
	// tick trouble is anywhere near, and the search proper runs only on the ticks
	// god mode actually takes over.
	return m_Planner.ProbeSurvivors(&m_Sim, Held, Strict, EffPlanHorizon(), GRACE_CHECKPOINT);
}

void CGodMode::TraceShots(const CNetObj_PlayerInput &Held)
{
	m_vShotPaths.clear();
	if(!g_Config.m_NullGodModeShotPath || !m_Sim.HasWeaponEntities())
		return;

	// The same rollout everything else is made of, played with the input that is
	// really going out. So what ends up on screen is where the shells go - the
	// bounces, the gravity and the tick they go off - rather than a line drawn
	// along the direction one happened to be launched in.
	//
	// It leaves the working world part way through a flight, which costs nothing:
	// every rollout in this file rewinds before it starts.
	std::vector<CNullSim::CShot> vShots;
	m_Sim.Rewind();
	m_Sim.Shots(&vShots);
	for(const CNullSim::CShot &Shot : vShots)
	{
		CShotPath Path;
		Path.m_Id = Shot.m_Id;
		Path.m_Ours = Shot.m_Ours;
		Path.m_Weapon = Shot.m_Weapon;
		Path.m_vPoints.push_back(Shot.m_Pos);
		m_vShotPaths.push_back(Path);
	}
	if(m_vShotPaths.empty())
		return;

	const int Ticks = g_Config.m_NullGodModeShotPathTicks;
	for(int Tick = 0; Tick < Ticks; Tick++)
	{
		if(!m_Sim.Step(&Held))
			break;
		m_Sim.Shots(&vShots);

		// Claimed rather than searched, and each shell claimed once.
		//
		// The id was doing this on its own and it cannot: a projectile created inside
		// prediction - which is every shell of ours, from the moment it is fired
		// until the server confirms it - is built with CEntity's default id of -1. So
		// two shells in the air at once are two shells with the SAME id, and a search
		// by id hands both of their lines the first one it finds. The second line is
		// seeded at its own shell and then jumps to the other one, which draws as a
		// long straight segment from where the shell is to where the other shell is,
		// standing there for a frame and then gone.
		//
		// That is "a straight line appears between me and where it lands and goes
		// back again", and no amount of care about the flight itself could have fixed
		// it, because the flight was never the thing being drawn wrong.
		//
		// So: a shell may be claimed by one line only, the claim goes to whichever
		// line it continues most plausibly, and a continuation that is not plausible
		// at all is not a continuation. A shell moves its own speed in a tick and no
		// further; anything past that is a different shell wearing the same number.
		static std::vector<bool> s_vClaimed;
		s_vClaimed.assign(vShots.size(), false);

		for(CShotPath &Path : m_vShotPaths)
		{
			if(Path.m_Burst)
				continue;

			constexpr float A_TICK_OF_FLIGHT = 400.0f;
			int Best = -1;
			float Nearest = 0.0f;
			for(size_t i = 0; i < vShots.size(); i++)
			{
				if(s_vClaimed[i] || vShots[i].m_Id != Path.m_Id)
					continue;
				const float Off = distance(vShots[i].m_Pos, Path.m_vPoints.back());
				if(Off > A_TICK_OF_FLIGHT)
					continue;
				if(Best < 0 || Off < Nearest)
				{
					Best = (int)i;
					Nearest = Off;
				}
			}

			// Nothing to carry on to means it went off, and where it was last seen is
			// where that happened - which is the point actually worth drawing.
			if(Best < 0)
			{
				Path.m_Burst = true;
				continue;
			}
			s_vClaimed[Best] = true;
			Path.m_vPoints.push_back(vShots[Best].m_Pos);
		}
	}
}

void CGodMode::DrawHammerReach() const
{
	if(!g_Config.m_NullGodModeHammerRing || m_NumHammerThreats == 0 || m_HammerReach <= 0.0f)
		return;

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	// A thin ring and nothing else. The point is to make one refusal legible, not
	// to put a target on somebody - a filled circle at this size covers the tee it
	// belongs to and everything it is standing on.
	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 4.0f);
	Graphics()->SetColor(ColorRGBA(1.0f, 0.45f, 0.35f, 0.16f + 0.10f * Pulse));

	constexpr int Segments = 36;
	constexpr float Thickness = 0.5f;
	for(int i = 0; i < m_NumHammerThreats; i++)
	{
		const int ClientId = m_aHammerThreats[i];
		if(ClientId < 0 || ClientId >= MAX_CLIENTS)
			continue;

		// The rendered position, so the ring sits on the tee the player can see
		// rather than on the predicted one a few pixels away from it.
		//
		// And that tee's own reach, not the largest on the field. A hammer and a
		// grenade are answered at different distances now, and one ring drawn at the
		// bigger of them would put a line where nothing happens on one tee and no
		// line where something does on another - a picture that is wrong about
		// exactly the thing it exists to show.
		const vec2 At = GameClient()->m_aClients[ClientId].m_RenderPos;
		const float Reach = m_aHammerReach[i];
		for(int Segment = 0; Segment < Segments; Segment++)
		{
			const float Angle = 2.0f * pi * Segment / Segments;
			const float Next = 2.0f * pi * (Segment + 1) / Segments;
			const vec2 A(std::cos(Angle), std::sin(Angle));
			const vec2 B(std::cos(Next), std::sin(Next));

			const IGraphics::CFreeformItem Item(
				At + A * (Reach - Thickness), At + B * (Reach - Thickness),
				At + A * (Reach + Thickness), At + B * (Reach + Thickness));
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	Graphics()->QuadsEnd();
}

void CGodMode::DrawAvoidRocketReach() const
{
	if(!g_Config.m_NullGodModeAvoidRocketRing || m_NumAvoidRocketThreats == 0 || m_AvoidRocketReach <= 0.0f)
		return;

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	// A thin ring, exactly like the hammer one, but a different hue so the two are
	// told apart when both features are on and a tee is holding both weapons in turn.
	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 4.0f);
	Graphics()->SetColor(ColorRGBA(1.0f, 0.65f, 0.20f, 0.16f + 0.10f * Pulse));

	constexpr int Segments = 36;
	constexpr float Thickness = 0.5f;
	for(int i = 0; i < m_NumAvoidRocketThreats; i++)
	{
		const int ClientId = m_aAvoidRocketThreats[i];
		if(ClientId < 0 || ClientId >= MAX_CLIENTS)
			continue;

		// The rendered position, so the ring sits on the tee the player can see, and
		// that tee's own reach.
		const vec2 At = GameClient()->m_aClients[ClientId].m_RenderPos;
		const float Reach = m_aAvoidRocketReach[i];
		for(int Segment = 0; Segment < Segments; Segment++)
		{
			const float Angle = 2.0f * pi * Segment / Segments;
			const float Next = 2.0f * pi * (Segment + 1) / Segments;
			const vec2 A(std::cos(Angle), std::sin(Angle));
			const vec2 B(std::cos(Next), std::sin(Next));

			const IGraphics::CFreeformItem Item(
				At + A * (Reach - Thickness), At + B * (Reach - Thickness),
				At + A * (Reach + Thickness), At + B * (Reach + Thickness));
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	Graphics()->QuadsEnd();
}

void CGodMode::DrawShots() const
{
	if(m_vShotPaths.empty())
		return;

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 6.0f);

	const auto Fade = [](const ColorRGBA &From, const ColorRGBA &To, float T) {
		return ColorRGBA(mix(From.r, To.r, T), mix(From.g, To.g, T),
			mix(From.b, To.b, T), mix(From.a, To.a, T));
	};

	for(const CShotPath &Path : m_vShotPaths)
	{
		if(Path.m_vPoints.size() < 2)
			continue;

		// Which of them are wanted. Not every shell is worth a line: a room full of
		// pistol fire is a room full of lines, and what somebody usually wants drawn
		// is the one weapon that arcs and explodes.
		if(!Path.m_Ours && g_Config.m_NullBulletLineSelfOnly)
			continue;
		bool Wanted = true;
		switch(Path.m_Weapon)
		{
		case WEAPON_GUN: Wanted = g_Config.m_NullBulletLineGun != 0; break;
		case WEAPON_SHOTGUN: Wanted = g_Config.m_NullBulletLineShotgun != 0; break;
		case WEAPON_GRENADE: Wanted = g_Config.m_NullBulletLineGrenade != 0; break;
		default: break;
		}
		if(!Wanted)
			continue;

		// Ours and theirs told apart, because they are opposite kinds of news. A
		// shell of ours is a plan in progress; one of theirs is the thing to be
		// somewhere else for by the time it arrives.
		const float Alpha = g_Config.m_NullBulletLineAlpha / 100.0f;
		const ColorRGBA Near = Path.m_Ours ? ColorRGBA(0.4f, 0.9f, 1.0f, Alpha) :
						     ColorRGBA(1.0f, 0.55f, 0.2f, Alpha);
		const ColorRGBA Far = Path.m_Ours ? ColorRGBA(0.4f, 0.9f, 1.0f, Alpha * 0.2f) :
						    ColorRGBA(1.0f, 0.3f, 0.2f, Alpha * 0.25f);

		const size_t Num = Path.m_vPoints.size();
		for(size_t i = 0; i + 1 < Num; i++)
		{
			const vec2 Current = Path.m_vPoints[i];
			const vec2 Next = Path.m_vPoints[i + 1];
			const vec2 Delta = Next - Current;
			if(length(Delta) < 0.001f)
				continue;

			// Thinner and fainter the further out, the same way the path line
			// reports its own confidence - except here the far end is not less
			// certain, it is only further away in time.
			const float A = (float)i / (float)(Num - 1);
			const float B = (float)(i + 1) / (float)(Num - 1);
			const vec2 Normal = normalize(vec2(-Delta.y, Delta.x));
			const float WidthA = mix(2.5f, 1.0f, A);
			const float WidthB = mix(2.5f, 1.0f, B);

			const ColorRGBA ColorA = Fade(Near, Far, A);
			const ColorRGBA ColorB = Fade(Near, Far, B);
			Graphics()->SetColor4(ColorA, ColorB, ColorA, ColorB);
			const IGraphics::CFreeformItem Item(
				Current + Normal * WidthA, Next + Normal * WidthB,
				Current - Normal * WidthA, Next - Normal * WidthB);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}

		// And the tick it goes off, which is the only part of a grenade's flight
		// that does anything to anybody.
		if(Path.m_Burst)
		{
			const vec2 At = Path.m_vPoints.back();
			const float Radius = 7.0f + 3.0f * Pulse;
			Graphics()->SetColor(Path.m_Ours ? ColorRGBA(0.5f, 1.0f, 1.0f, 0.5f + 0.3f * Pulse) :
							   ColorRGBA(1.0f, 0.35f, 0.2f, 0.5f + 0.35f * Pulse));
			const IGraphics::CFreeformItem Burst(
				At + vec2(-Radius, 0.0f), At + vec2(0.0f, -Radius),
				At + vec2(0.0f, Radius), At + vec2(Radius, 0.0f));
			Graphics()->QuadsDrawFreeform(&Burst, 1);
		}
	}

	Graphics()->QuadsEnd();
}

bool CGodMode::ResistKnockback(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
	const CNullGoal &Goal, bool Idle)
{
	if(EffKnockback() == 0 || (!Idle && g_Config.m_NullGodModeKnockbackMode == 0))
	{
		m_KnockWhy = KNOCKWHY_OFF;
		return false;
	}

	// Something has to actually be doing it. Both halves are read off the world:
	// their rope is attached to us, or our velocity took a step in one tick that no
	// key can produce. Neither is an opinion about what anybody meant.
	//
	// Our own blast is excluded, and that is the one exception the whole idea needs:
	// being thrown by a grenade we fired is not being knocked back, it is the plan
	// working, and a controller that cannot tell those apart spends its time undoing
	// its own best move.
	//
	// And it has to outlive the tick it happened on, which is the whole of why the
	// first version did nothing. A hammer is one large step in velocity and then it
	// is over: the shock is back in the noise on the very next tick. So the trigger
	// was true for exactly one tick, one tick of resisting does nothing, and from
	// the seat that is a tee that gets hit and simply stays where it was put. A
	// rope is continuous and a blow is not, but what they leave behind is the same
	// thing - a tee off its ground - and that is what is being answered.
	//
	// Cleared by getting back rather than by a clock. The cap underneath is a cap
	// and not a model: after a second, wherever the tee is, that is where it lives
	// now, and carrying on would be a search a tick forever.
	if(!m_Resisting)
	{
		m_KnockWhy = KNOCKWHY_QUIET;
		return false;
	}

	// Back to the snapshot before a single thing is read off it.
	//
	// This runs straight after the veto, and the veto's last act is to play a hook
	// forward for a dozen ticks - so the working world is a dozen ticks into a
	// future nobody is in, and the character in it is standing wherever that future
	// put it. Everything below asks the world where the tee is and what it is
	// holding; asked there, every one of those answers is about somebody else.
	//
	// The same mistake this file has already made twice and written up both times.
	// It costs one world copy and it is needed anyway, since the search rewinds
	// before its first rollout regardless.
	m_Sim.Rewind();
	if(!m_Sim.Alive())
	{
		m_KnockWhy = KNOCKWHY_OFF;
		return false;
	}

	// And it has to be moving us somewhere. Inside the fence, with nothing carrying
	// us out of it, there is no ground being lost and nothing to defend - and a
	// controller that runs a search anyway is one that never leaves you alone.
	const vec2 Away = m_Sim.Char()->m_Pos - m_Hold;
	const float Offset = length(Away);
	const float Outward = Offset > 0.001f ? dot(m_LastVel, Away / Offset) : length(m_LastVel);
	m_KnockOffset = Offset;
	m_KnockOutward = Outward;
	if(Offset <= (float)g_Config.m_NullGodModeHoldSlack && Outward < KNOCKBACK_MIN_SPEED)
	{
		// Home, and nothing carrying us out again. That is the job finished, so the
		// latch goes with it rather than idling until its cap runs out.
		m_ShoveTick = -1000;
		m_KnockWhy = KNOCKWHY_HOME;
		return false;
	}

	CNullGoal Resist = Goal;

	// Two things, and the second one is the half that was missing.
	//
	// Damping the blow is already here and was already right: the settle price
	// charges only the speed carrying the tee AWAY from its ground, so a move that
	// kills the velocity somebody just put into us is cheap and one that rides it
	// is expensive, and coming back costs nothing at all.
	//
	// Getting back is the anchor, and at the weight the rest of the file uses it
	// could never win. Fifteen percent of fly mode's marker, times the knockback
	// multiplier, is about two points per unit of displacement - against forty per
	// unit of speed from settle. So the search damped the hit and then stood
	// wherever the hit had left it, which is exactly "it does not bring me back".
	//
	// It can be heavy HERE, and the reason is the distinction this file draws
	// everywhere else: a heavy anchor is dangerous because a position controller
	// always has somewhere to be and therefore always has something to do, and one
	// that always has something to do never leaves you alone. This one has nothing
	// to do at all unless something measurably took our ground - the latch is shut
	// otherwise - and even then it may only pick moves that survive and end safe,
	// and mid-fight it may only add. It is a damper with a spring bolted on for as
	// long as somebody is pushing, and no longer.
	Resist.m_HoldWeight = EffKnockbackGrip() / 100.0f;

	// And the player's keys stop being the top of the ranking, which is the whole
	// reason none of this did anything.
	//
	// The recording is unambiguous: three thousand ticks of "ACT", every one of them
	// sending nothing, and a search phase of a hundred steps - ten moves out of two
	// hundred, so the band search stopped in the FIRST band and never looked at the
	// rest. That band is deviation zero, which with hands off the keys is the move
	// that presses nothing. Deviation is the top tier and wins outright, so among
	// everything that survives, "do what they are doing" beat every move that
	// actually held the ground, however heavy the anchor was - because the anchor
	// lives in the cost, and the cost is only consulted between moves that take the
	// SAME amount from the player.
	//
	// So the mode was structurally incapable of moving the tee. Not mistuned:
	// outranked, by a rule that is right everywhere else.
	//
	// It is right everywhere else because there the alternative to respecting the
	// keys is dying. Here the player has asked for nothing at all - there is nothing
	// of theirs to respect - and mid-fight what protects them is the filter above,
	// which removes anything that takes something away before it is ever scored.
	// Ranking cannot do that job: ranked, "add nothing" wins by definition.
	//
	// m_pPrefer stays, because the filter reads it. Only its weight goes.
	Resist.m_PreferWeight = 0.0f;

	// With that weight gone, the only thing left pricing a hop is the bare ground-jump
	// cost, and at forty it loses to a heavy return anchor - so a tee that was stood still
	// and hooked straight and let go bounces on the spot on its way home instead of
	// stepping back. Idle, the honest return is a walk, so price the ground jump out of it
	// entirely: walking back is free here (the keys are not the player's) and always wins,
	// and if a jump were ever truly needed to survive that is the rescue path's call, not
	// this optional one. Left alone while actually playing, where a hop can be wanted.
	if(Idle)
		Resist.m_GroundJumpCost = 100000.0f;

	// And the travel brake comes off, because here it is pointing the wrong way.
	//
	// It charges distance from where the tee IS, which is exactly right for a
	// rescue - do not carry me somewhere else - and exactly backwards for this one,
	// where the entire job is to go back to where the tee WAS. At the default
	// prices it also wins: three points a unit against the anchor's two and a
	// quarter. So the move that returns is more expensive than the move that stays
	// put, and the tee stays where it was thrown. That is "it does not come back",
	// in one line of cost function.
	Resist.m_TravelCost = 0.0f;

	// And it keeps its distance from freeze, which the survival path is not allowed
	// to do and this one is.
	//
	// The difference is that this job has an alternative. A rescue must be free to
	// pass close: on a map made of freeze the line through is a tile wide, and a
	// controller that refuses to go near it refuses to save anybody - which is why
	// freeze is priced there and never banned. Getting your ground back is optional.
	// If the way back runs along a corner of freeze, the honest answer is to stay
	// where you were thrown.
	//
	// That is the whole of the third technique people found. Dragged along a wall
	// towards a corner, the return path clips it: the plan survives the ten ticks it
	// is judged over, and the tee arrives in the freeze a few ticks later, or
	// arrives beside whoever has been waiting there. Priced per tick and at a
	// fraction of freeze itself, so given two ways back the one with room wins and
	// given only a close one it is still available.
	Resist.m_FreezeClearance = (float)g_Config.m_NullGodModeKnockbackClearance;

	// And freeze itself refused outright rather than priced, for the reason spelled
	// out at the same line in the blast dodge: a price is something that can be
	// outbid, and holding your ground is optional, so there is never a reason to pay
	// for it in freeze.
	Resist.m_MustEndSafe = EffFailOnFreeze();

	// And it may not take anything. With nothing held that is vacuous and the full
	// repertoire is available; mid-fight it is the difference between help and
	// losing the duel for somebody. See CNullGoal::m_AdditiveOnly.
	Resist.m_AdditiveOnly = !Idle;

	if(!TakeOpportunity(Held, Resist, Idle ? REASON_KNOCKBACK_IDLE : REASON_KNOCKBACK_ACTIVE))
	{
		m_KnockWhy = KNOCKWHY_NOPLAN;
		return false;
	}
	m_KnockWhy = KNOCKWHY_ACTING;
	return true;
}

bool CGodMode::DodgeHammer(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
	const CNullGoal &Goal, bool Idle)
{
	(void)Player;
	// An Elite behaviour. Never Die's base is Plus, but staying out of hammer range
	// is not - so a Plus session does not get this even if the config is on, which
	// the menu already shows locked and the console cannot reach past.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HAMMERRANGE))
		return false;
	if(!g_Config.m_NullGodModeHammerDodge || g_Config.m_NullGodModeHammerCost <= 0)
		return false;

	// Nobody to avoid, before anything is copied. A rewind is a whole world, and
	// paying for one to discover the threat list is empty is the most expensive way
	// available to do nothing.
	if(m_Sim.NumHammerThreats() == 0)
		return false;

	// The snapshot, for the reason everywhere else takes one: the veto and the
	// deferral both leave the working world somewhere in a future.
	m_Sim.Rewind();
	if(!m_Sim.Alive())
		return false;

	// How soon the input that is really going out puts us in reach.
	//
	// Asking only "am I in it now" is what made this react late, and the comparison
	// the report reached for is the right one: freeze is not answered by noticing
	// you are frozen. It is answered because the watch plays the held input forward
	// and ENDS at the tile - so the margin counts down while the tee is still
	// walking towards it, and the reaction point is crossed before anything has
	// happened. Standing in the reach is the equivalent of being frozen already,
	// which is exactly one tick too late for a hammer.
	//
	// So the same question, asked the same way: play what is going out and find the
	// tick it walks into somebody's swing. Only as far as the setting says, because
	// unlike a freeze tile a person moves, and a reach half a second out is a guess
	// about where they will be rather than a fact about where they are.
	//
	// Costs nothing on a tick with nobody around: the threat list is empty and the
	// loop below is skipped entirely.
	m_HammerIn = -1;
	if(m_Sim.InHammerReach())
	{
		m_HammerIn = 0;
	}
	else if(m_Sim.NumHammerThreats() > 0)
	{
		PhaseBegin();
		for(int Tick = 0; Tick < g_Config.m_NullGodModeHammerLookahead; Tick++)
		{
			if(!m_Sim.Step(&Held) || m_Sim.Dead())
				break;
			if(m_Sim.InHammerReach())
			{
				m_HammerIn = Tick + 1;
				break;
			}
		}
		PhaseEnd(PHASE_WATCH);

		// Everything below plans from where the tee actually is.
		m_Sim.Rewind();
		if(!m_Sim.Alive())
			return false;
	}
	if(m_HammerIn < 0)
		return false;

	CNullGoal Dodge = Goal;

	// Pricing the region was never going to be enough on its own.
	//
	// A price is read while a search runs, and the search runs when the survival
	// path has taken the tee. Standing next to somebody with a hammer is not fatal,
	// so the watch says calm, nothing is searched, and the price is never consulted
	// - which is exactly what "the ring draws and nothing happens" was. The price
	// nudges a rescue that was going to happen anyway; it cannot begin one.
	Dodge.m_HammerCost = (float)g_Config.m_NullGodModeHammerCost;

	// Freeze refused outright rather than priced. Staying out of somebody's reach is
	// optional, so paying for it in freeze is never the right trade.
	Dodge.m_MustEndSafe = EffFailOnFreeze();

	// And the same trap the resisting fell into: deviation is the top tier and wins
	// outright, so with the player idle the move that presses nothing takes the
	// first band and the search stops there, whatever anything under it is worth.
	// The keys are protected by the filter below, not by the ranking.
	Dodge.m_PreferWeight = 0.0f;

	// Never takes anything while somebody is playing. A tee that stays out of
	// hammer range and loses the duel for you has not helped either.
	Dodge.m_AdditiveOnly = !Idle;

	return TakeOpportunity(Held, Dodge, REASON_HAMMER);
}

bool CGodMode::DodgeAvoidRocket(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
	const CNullGoal &Goal, bool Idle)
{
	(void)Player;
	// The rocket twin of DodgeHammer, and gated the same way: an Elite behaviour off
	// the same feature, so a Plus session does not get it even with the config on.
	if(!NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4))
		return false;
	if(!g_Config.m_NullGodModeAvoidRocket || g_Config.m_NullGodModeAvoidRocketCost <= 0)
		return false;

	// Nobody holding a rocket to avoid, before anything is copied. A rewind is a whole
	// world, and paying for one to find the list empty is the most expensive way to do
	// nothing.
	if(m_Sim.NumAvoidRocketThreats() == 0)
		return false;

	// The snapshot, for the reason everywhere else takes one.
	m_Sim.Rewind();
	if(!m_Sim.Alive())
		return false;

	// How soon the input really going out puts us inside a rocket holder's reach.
	// Asked the same way DodgeHammer asks its own question: standing in the reach is
	// already one tick too late, so play the held input forward and find the tick it
	// walks in, only as far as the setting says because a person moves.
	m_AvoidRocketIn = -1;
	if(m_Sim.InAvoidRocketReach())
	{
		m_AvoidRocketIn = 0;
	}
	else if(m_Sim.NumAvoidRocketThreats() > 0)
	{
		PhaseBegin();
		for(int Tick = 0; Tick < g_Config.m_NullGodModeAvoidRocketLookahead; Tick++)
		{
			if(!m_Sim.Step(&Held) || m_Sim.Dead())
				break;
			if(m_Sim.InAvoidRocketReach())
			{
				m_AvoidRocketIn = Tick + 1;
				break;
			}
		}
		PhaseEnd(PHASE_WATCH);

		// Everything below plans from where the tee actually is.
		m_Sim.Rewind();
		if(!m_Sim.Alive())
			return false;
	}
	if(m_AvoidRocketIn < 0)
		return false;

	CNullGoal Dodge = Goal;

	// The region, priced - the same nudge-a-rescue-that-was-happening role the hammer
	// price has, given its own reason to act by the watch above.
	Dodge.m_AvoidRocketCost = (float)g_Config.m_NullGodModeAvoidRocketCost;

	// Freeze refused outright rather than priced: staying out of reach is optional, so
	// paying for it in freeze is never the right trade.
	Dodge.m_MustEndSafe = EffFailOnFreeze();

	// Deviation is the top tier and wins outright, so with the player idle the move
	// that presses nothing would take the first band and stop the search; the keys are
	// protected by the filter, not the ranking.
	Dodge.m_PreferWeight = 0.0f;

	// Never takes anything while somebody is playing.
	Dodge.m_AdditiveOnly = !Idle;

	return TakeOpportunity(Held, Dodge, REASON_AVOID_ROCKET);
}

bool CGodMode::DodgeRocket(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
	const CNullGoal &Goal, bool Idle)
{
#if NULL_BUILD_EDGE
	(void)Player;
	m_RocketIn = -1;
	// An Elite behaviour, like the hammer dodge above it - stepping off the edge is
	// not part of the Plus survival core.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_EDGE))
		return false;
	if(NrxPvp() || !g_Config.m_NullGodModeRocketDodge || g_Config.m_NullGodModeRocketCost <= 0)
		return false;

	// Nobody carrying one, before anything is copied.
	if(m_Sim.NumRocketThreats() == 0)
		return false;

	m_Sim.Rewind();
	if(!m_Sim.Alive())
		return false;

	// Nothing to be thrown into, nothing to answer.
	//
	// An explosion is not dangerous; it is a shove. Standing in the open, being
	// blown across the room costs a few tiles of position and no more, and a tee
	// that runs from everybody carrying a grenade in an empty room is doing
	// something no player would recognise - which is exactly the report. What makes
	// a blast lethal is what it throws you into, so the question is not "is somebody
	// near me with a grenade" but "is there anywhere near me worth being thrown
	// into".
	//
	// One tile scan a tick, and only while somebody with a grenade is already
	// within range.
	if(!m_RocketDanger)
		return false;

	// In it, or walking into it, and nothing at all otherwise.
	//
	// This is the correction the first version needed and it is a correction of
	// shape rather than of tuning. That version named a point above their head and
	// pulled towards it, which is a destination - and a destination is something the
	// tee has a reason to move towards from any distance at all. So somebody picking
	// up a grenade four tiles away was enough to start the tee climbing, which is
	// neither dangerous nor anything a person would do, and from the seat it is
	// simply erratic.
	//
	// A region says nothing until the tee is in it. The lookahead is what makes it
	// act before rather than after, exactly as it does for freeze and for a hammer:
	// play what is really going out and find the tick it walks into the blast.
	m_RocketIn = -1;
	if(m_Sim.RocketExposed((float)g_Config.m_NullGodModeRocketThrow,
		   (float)g_Config.m_NullGodModeRocketSpread))
	{
		m_RocketIn = 0;
	}
	else
	{
		// Two questions, because there are two ways to end up inside a blast and
		// each is blind to the other.
		//
		// The rollout answers "do I walk into it": it plays the input really going
		// out against the real physics, so a tee stepping backwards into somebody is
		// seen exactly. What it cannot answer is "does HE walk into me". Other tees
		// coast in a rollout - nobody knows their keys - so an attacker who is
		// actually running at you slows to a stop inside a few ticks of simulation
		// while in the game he keeps coming. Asked only that way, the margin never
		// counts down and the first tick anything is noticed is the tick he arrives.
		//
		// The second question is answered from the speed the gap is shrinking at
		// right now. That is measured, not predicted: two positions and two
		// velocities. It is a statement about the present - he is moving at me this
		// fast, so at this speed he arrives in N ticks - and if he stops, the number
		// stops counting down by itself.
		//
		// Whichever sees it first wins, since they are two views of one event.
		const int Closing = m_Sim.TicksToRocketContact(g_Config.m_NullGodModeRocketLookahead);

		PhaseBegin();
		for(int Tick = 0; Tick < g_Config.m_NullGodModeRocketLookahead; Tick++)
		{
			if(!m_Sim.Step(&Held) || m_Sim.Dead())
				break;
			if(m_Sim.RocketExposed((float)g_Config.m_NullGodModeRocketThrow,
				   (float)g_Config.m_NullGodModeRocketSpread))
			{
				m_RocketIn = Tick + 1;
				break;
			}
		}
		PhaseEnd(PHASE_WATCH);

		if(Closing >= 0 && (m_RocketIn < 0 || Closing < m_RocketIn))
			m_RocketIn = Closing;

		m_Sim.Rewind();
		if(!m_Sim.Alive())
			return false;
	}
	if(m_RocketIn < 0)
		return false;

	CNullGoal Dodge = Goal;

	// The region, priced. Not a circle: the part directly above them is free,
	// because a blast throws you along the line out from its centre and upward is a
	// direction a tee is happy to travel. Nothing steers towards that - the search
	// finds it because it is the cheap part of the region it is already standing in.
	Dodge.m_RocketCost = (float)g_Config.m_NullGodModeRocketCost;

	// The hammer region as well, at whatever it is normally worth. Somebody who has
	// walked a grenade into your lap is usually also within arm's reach, and a
	// manoeuvre that steps out of the blast and into the swing has moved for
	// nothing.
	Dodge.m_HammerCost = g_Config.m_NullGodModeHammerDodge ? (float)g_Config.m_NullGodModeHammerCost : 0.0f;

	// Room around freeze, for the reason resisting gets it: this job is optional,
	// and an escape that ends against a freeze ceiling has traded one way of being
	// finished for another.
	Dodge.m_FreezeClearance = (float)g_Config.m_NullGodModeKnockbackClearance;

	// And freeze itself is refused outright here, not priced.
	//
	// A price is something that can be outbid, and this one was: the region costs a
	// tick of standing in it, and over a ten tick plan that adds up to many times
	// what a brief clip of freeze costs - so the cheapest way out of somebody's
	// blast was through the freeze beside it. From the seat that is the tee killing
	// itself to avoid being pushed, which is the worst thing in this file.
	//
	// It is refused rather than priced because this job is optional. A rescue has to
	// be allowed to clip freeze, since sometimes that is the only line there is and
	// the alternative is dying. Getting out of somebody's way has an alternative -
	// not getting out of it - so there is never a reason to pay in freeze for it,
	// and a plan that touches any is simply not one of the answers.
	Dodge.m_MustEndSafe = EffFailOnFreeze();

	// Deviation is the top tier and wins outright, so with the player idle the move
	// that presses nothing takes the first band and the search stops there. The keys
	// are protected by the filter below, not by the ranking.
	Dodge.m_PreferWeight = 0.0f;

	// Never takes anything while somebody is playing.
	Dodge.m_AdditiveOnly = !Idle;

	// And this one may answer back, which none of the other opportunistic paths may.
	//
	// The reason is that here there is often nothing else. Somebody who is already
	// inside the blast reach cannot always be walked away from - they are as fast as
	// the tee is, and they chose the moment - so the repertoire that contains only
	// ways of moving contains only ways of losing slowly. A hammer throws them off,
	// which is precisely the answer a person would use, and it is the answer this
	// file has been unable to reach for.
	//
	// It is safe to offer because it is not a decision: the shot competes against
	// every move that fires nothing, on the same scale, played out with the real
	// physics. It wins only where it is genuinely better, and the guard afterwards
	// still requires that the tick leaves the tee somewhere a rescue can reach. Our
	// own grenade at point blank - which is a way people have killed this tee - is
	// simulated blast and all, so it loses exactly where it should.
	return TakeOpportunity(Held, Dodge, REASON_ROCKET, g_Config.m_NullGodModeRocketAnswer != 0);
#else
	// Stepping off the edge (rocket dodge) is a Plus feature and is not compiled into this
	// build; the routine resets its state and does nothing.
	(void)Player;
	(void)Held;
	(void)Goal;
	(void)Idle;
	m_RocketIn = -1;
	return false;
#endif
}

bool CGodMode::TakeOpportunity(const CNetObj_PlayerInput &Held, const CNullGoal &Goal, EReason Reason,
	bool AllowWeapons)
{
	CCharacter *pChar = m_Sim.Char();
	if(pChar == nullptr || Goal.Expired())
		return false;

	const bool CanJump = pChar->IsGrounded() || !(pChar->GetJumped() & 2);
	m_Planner.Build(Collision(), pChar->m_Pos,
		pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength,
		pChar->Core()->m_HookState,
		CanJump,
		g_Config.m_NullGodModeHookAngles, m_HookCommit <= 0);

	// Answering back, for the one path that asks for it.
	//
	// The other opportunistic paths deliberately fire nothing: resisting a shove and
	// stepping out of a swing both have somewhere to go, and a shot is the most
	// invasive thing a plan can contain. Being inside somebody's blast is the case
	// where moving may not be available at all - they are as fast as the tee and
	// they chose the moment - so the repertoire that only contains ways of moving
	// contains only ways of losing slowly.
	//
	// Offered rather than chosen. A shot competes against every move that fires
	// nothing, on one scale, with the real physics behind it, and the guards below
	// still apply.
	int AnswerTarget = -1;
	if(AllowWeapons && Reason == REASON_ROCKET)
	{
		vec2 Target;
		AnswerTarget = m_Sim.NearestCommittedRocketThreat(&Target);
		if(CanAnswerRocket(Held, pChar->GetActiveWeapon(), AnswerTarget))
			AddWeaponMoves(pChar->m_Pos, pChar->GetActiveWeapon(), CanJump, &Target);
	}

	if(m_Planner.Empty())
		return false;

	CNetObj_PlayerInput Out;
	int FireWeapon = -1;
	int HookHold = 0;
	PhaseBegin();
	const bool Any = m_Planner.Search(&m_Sim, Held, Goal, EffPlanHorizon(),
		&Out, &FireWeapon, &HookHold);
	PhaseEnd(PHASE_SEARCH);

	// Only a top-tier answer is worth somebody's tick.
	//
	// The survival path takes the least bad option when every option is bad,
	// because the alternative there is dying. Here the alternative is the player
	// carrying on with their own keys, which is not a worse outcome - it is the
	// normal one. So anything short of "survives and ends somewhere it can carry on
	// from" stands aside.
	if(!Any || !m_Planner.WonSafe())
	{
		m_Planner.DropPlan();
		return false;
	}

	// And it may not shorten the window staying alive is judged over. This is the
	// guard the whole idea was missing.
	//
	// These paths run on ticks the survival side has looked at and handed back, and
	// the thing it handed back was a judgement about the PLAYER'S input. Sending
	// something else in its place quietly replaces the thing that was judged: the
	// substitute was only ever checked over the plan horizon, ten ticks, while the
	// watch runs to forty. A move can be immaculate over ten and worse than doing
	// nothing at twenty-five - and then the tee dies somewhere Never Die on its own
	// would have walked away from. Which is exactly the report: it gets confused
	// when these are switched on.
	//
	// Asked the honest way rather than assumed: play the tick that would really go
	// out, then carry the player's own keys on from there and see how far it gets.
	// If that is shorter than what they had, the tick was not an improvement and it
	// is not taken. One rollout, and only on the ticks something wanted to act.
	const bool FailOnFreeze = EffFailOnFreeze();
	m_Sim.Rewind();
	if(!m_Sim.Alive())
	{
		m_Planner.DropPlan();
		return false;
	}
	CNullPlanner::COutcome After;
	auto Follow = Held;
	const int PreviousAttack = m_Sim.Char()->GetAttackTick();
	if(FireWeapon >= 0)
	{
		// Mirror the exact one-shot packet and keep its counter through
		// the follow-up. Reverting the counter would synthesize presses.
		Out.m_WantedWeapon = FireWeapon + 1;
		Follow.m_WantedWeapon = Out.m_WantedWeapon;
		Follow.m_Fire = Out.m_Fire;
	}
	const bool Stepped = m_Sim.Step(&Out) && !m_Sim.Dead() &&
			     !(FailOnFreeze && m_Sim.Frozen());
	if(FireWeapon >= 0 && (!Stepped || m_Sim.Char()->GetActiveWeapon() != FireWeapon ||
		m_Sim.Char()->GetAttackTick() == PreviousAttack))
	{
		m_Planner.DropPlan();
		return false;
	}
	if(Stepped)
		CNullPlanner::Survives(&m_Sim, Follow, g_Config.m_NullGodModeHorizon - 1, FailOnFreeze, &After);
	const int Lasts = Stepped ? After.m_Ticks + 1 : 0;

	// Clean over the whole window, or not taken at all.
	//
	// This is the bar, and getting it wrong is what made these features cost lives.
	//
	// The old one was relative - "no shorter than what the player already had" -
	// which is a strong bar while the player is fine and no bar at all once they are
	// not. But the real damage was worse than that and lived one level up, in WHERE
	// these run. They run on two kinds of tick: ones the survival side called calm,
	// and ones it is deferring on. Deferring means something specific: it has played
	// the player's own input forward, asked the rescue search whether a way out
	// still exists from there, and decided to give the tick away on the strength of
	// that answer. The answer is about the PLAYER'S input. Substituting a different
	// one throws the proof away and keeps the decision that rested on it - so on
	// exactly the ticks god mode was carefully managing, something else was quietly
	// steering, and it had proved nothing about the ticks after.
	//
	// That is a whole class of deaths, and no amount of tuning reaches it, because
	// the fault is that a promise was made about one input and honoured with
	// another.
	//
	// The bar that removes it is absolute: an opportunistic tick may only be taken
	// when, having taken it, the player's own keys survive the ENTIRE watch window
	// from there. That is the definition of a tick god mode did not need - so taking
	// it cannot have cost a rescue, and the guarantee holds by construction rather
	// than by care.
	//
	// It also settles what these features are. Resisting a shove, keeping out of
	// somebody's reach, getting clear of a blast: all three are things to do with
	// spare time. When there is no spare time there is nothing to argue about, and
	// the tee belongs to the survival side, which is what it was always for.
	//
	// The price is that they do less in a tight spot. The answer to that is to see
	// the trouble EARLIER, while there is still slack to act inside - not to lower
	// the bar until acting is allowed.
	if(Lasts < m_Watch.m_Ticks || (FireWeapon >= 0 && Lasts < EffHorizon()))
	{
		m_Planner.DropPlan();
		return false;
	}

	// And the thing the deferral proved has to still be true of the tick actually
	// going out.
	//
	// This is where the deaths were, and the first attempt at fixing it was wrong in
	// an instructive way. The hole is that these paths run on ticks the survival side
	// is DEFERRING on, and deferring means something exact: god mode played the
	// player's own input forward and asked the rescue search whether a way out still
	// exists from there. It gave the tick away on the strength of that answer - an
	// answer about the player's input. Substituting a different one keeps the
	// decision and throws away the proof it rested on.
	//
	// The first fix demanded that the substituted tick leave the tee clean over the
	// whole window. That removed the hole and broke the feature, because in a tight
	// place the PLAYER'S OWN tick does not clear that bar either - on a map where
	// every key held long enough ends badly, nothing does. So the test was one the
	// baseline itself fails, which makes it not a comparison at all, and the answer
	// was always no in exactly the places people pick to attack: the narrow ones.
	//
	// What belongs here is the same question, not a harder one. Play the tick that
	// would really go out, then the player's keys after it, and ask the rescue search
	// whether it could still save the tee - the identical test, on the identical
	// window, that the deferral just passed with the player's input. If the answer is
	// yes, the promise god mode made still holds and it holds about the input that is
	// actually being sent. If it is no, the tick belongs to the player and the
	// survival side does what it was going to do.
	//
	// Only when there is something to prove. A tick after which the player is clean
	// for the whole window is a tick god mode was never going to want, so the search
	// is skipped and this costs nothing on quiet ticks.
	if(Lasts < g_Config.m_NullGodModeHorizon &&
		!RescuableAfter(Held, m_RescueGoal, FailOnFreeze, g_Config.m_NullGodModeGrace, &Out))
	{
		m_Planner.DropPlan();
		return false;
	}

	// Nothing here contradicts the player, so nothing here is worth a manoeuvre
	// commitment: the next tick can ask again against a world that has actually
	// moved, which is what fly mode does and why fly mode is smooth.
	m_Output = Out;
	m_HasOutput = true;
	m_Engaged = false;
	m_Doomed = false;
	m_PlanTick = 0;
	m_PlanLen = 0;
	m_Reason = Reason;

	// A thrown rope still owes its ticks, or it is released before it has pulled
	// and the tee falls straight back into what it was getting out of.
	//
	// Marked as this path's, because an outstanding debt stops the planner offering
	// a fresh throw at all - and a rope taken to hold some ground must not be the
	// reason a rescue cannot reach for one a few ticks later. The survival side
	// takes it back the moment it needs it.
	m_HookCommit = HookHold;
	m_HookOpportunistic = m_HookCommit > 0;
	if(m_HookCommit > 0)
	{
		m_HookAimX = m_Output.m_TargetX;
		m_HookAimY = m_Output.m_TargetY;
	}

	// Only the explicitly enabled rocket response may have passed a
	// weapon move. Commit it once after the complete watch has passed.
	if(FireWeapon >= 0)
	{
		m_AnswerTarget = AnswerTarget;
		m_PendingFireWeapon = FireWeapon;
		m_Firing = true;
	}
	return true;
}

void CGodMode::UpdateAnchor(vec2 Pos, bool OnBrink, bool Pushed)
{
	// Remember the ground while it is still good. When the moment comes, the spot
	// worth holding is the last one the player could have stood on - not wherever
	// they happen to have been flung to by then.
	//
	// On the brink it is deliberately left where it was. The anchor is meant to be
	// somewhere with room to spare, and re-taking it every tick while the tee edges
	// towards a line means it follows the tee in and ends up defending a spot one
	// step from freeze - which is how creeping forward a nudge at a time defeats it.
	//
	// And not while something is moving us: an anchor that follows a drag is not
	// resisting anything, because by the time the tee is far enough out for anybody
	// to object, the ground being defended has been dragged along with it and there
	// is nothing left to go back to.
	if(!OnBrink && !Pushed && !m_Resisting)
		m_Hold = Pos;
}

bool CGodMode::BuildVeto(const CNetObj_PlayerInput &Held, bool FailOnFreeze, bool AllowDoom)
{
	m_HasVeto = false;
	m_JumpFatal = false;
	m_HookFatal = false;
	m_FireFatal = false;
	for(bool &Fatal : m_aDirectionFatal)
		Fatal = false;

	const int Ticks = g_Config.m_NullGodModeVetoTicks;
	if(Ticks <= 0)
		return false;

	// Short on purpose. The question is not "where does walking this way lead",
	// which over any length of time is freeze on most of a DDRace map and would
	// have god mode confiscating keys all game. It is "does this key, pressed now,
	// put me across a line I am currently standing beside" - and that is a couple
	// of ticks or it is nothing.
	bool Any = false;
	for(int Direction = -1; Direction <= 1; Direction++)
	{
		// Watch used the same snapshot, keys and failure rules.
		if(m_Watching && Direction == Held.m_Direction && Ticks <= EffHorizon())
		{
			m_aDirectionFatal[Direction + 1] = m_Watch.m_Ticks < Ticks;
			Any = Any || m_aDirectionFatal[Direction + 1];
			continue;
		}
		CNetObj_PlayerInput Input = Held;
		Input.m_Direction = Direction;

		CNullPlanner::COutcome Outcome;
		m_Sim.Rewind();
		const bool Fatal = !CNullPlanner::Survives(&m_Sim, Input, Ticks, FailOnFreeze, &Outcome);
		m_aDirectionFatal[Direction + 1] = Fatal;
		Any = Any || Fatal;
	}

	// Walking knowingly into a dead end, which the short table above cannot see.
	//
	// That table is a couple of ticks on purpose: long enough to catch a tap over an edge, short
	// enough to let the player walk TOWARD freeze meaning to jump or hook across it. The gap it
	// leaves is the step that is not a tap over an edge but a walk into a spot with no way out -
	// alive for a few ticks, then no key at all (stand, turn back, jump or hook) survives. Going
	// there naturally is a death the player never chose, and this is the one place to refuse it.
	//
	// Kept honest and cheap by three conditions. Only where STANDING STILL is safe, so the refusal
	// always leaves the tee somewhere it lives - a veto, never a shove. Only where freeze is right
	// here to be that dead end (a nine-lookup gate, so open play well clear of freeze pays nothing).
	// And only where EVERY simple escape from a step that way dies - which is what tells a dead end
	// from a crossable approach, where a jump or a hook does get out, and what keeps this from ever
	// confiscating a key the player could have played out of. The probe runs a handful of short
	// rollouts and only on the rare tick the tee is a tile from freeze with standing still safe.
	if(AllowDoom && g_Config.m_NullGodModeVetoDoom && !m_aDirectionFatal[1])
	{
		m_Sim.Rewind();
		if(m_Sim.NearFreeze(48.0f))
		{
			CNullPlanner::COutcome DoomOutcome;
			constexpr int Lead = 2; // a step's worth, then ask what is left
			constexpr int DoomWindow = 10; // long enough to prove no escape, short enough not to mean "eventually freeze"
			for(int Direction = -1; Direction <= 1; Direction += 2) // only left/right; standing still is the safe baseline
			{
				const int Idx = Direction + 1;
				if(m_aDirectionFatal[Idx])
					continue; // the base table already refuses this way

				CNetObj_PlayerInput Walk = Held;
				Walk.m_Direction = Direction;

				// stand / turn back / jump / hook - the simple ways out of a step that way.
				const int aCand[4][3] = {{0, 0, 0}, {-Direction, 0, 0}, {0, 1, 0}, {0, 0, 1}};
				bool Reachable = false; // did the step itself survive the lead
				bool Recovers = false; // did any escape live out the window
				for(int c = 0; c < 4 && !Recovers; c++)
				{
					m_Sim.Rewind();
					bool LeadOk = true;
					for(int t = 0; t < Lead && LeadOk; t++)
						LeadOk = m_Sim.Step(&Walk) && !m_Sim.Dead() && !(FailOnFreeze && m_Sim.Frozen());
					if(!LeadOk)
					{
						Reachable = false; // the step dies inside the lead: the base window's edge, not our dead end
						break;
					}
					Reachable = true;
					CNetObj_PlayerInput Esc = Held;
					Esc.m_Direction = aCand[c][0];
					Esc.m_Jump = aCand[c][1];
					Esc.m_Hook = aCand[c][2];
					if(CNullPlanner::Survives(&m_Sim, Esc, DoomWindow, FailOnFreeze, &DoomOutcome))
						Recovers = true;
				}
				if(Reachable && !Recovers)
				{
					m_aDirectionFatal[Idx] = true;
					Any = true;
				}
			}
		}
	}

	// The table is only worth having while standing still is safe.
	//
	// That is the whole of what a veto can offer - the one substitute it is allowed
	// to make - so if it is not available there is nothing here to do and the
	// question belongs to the search instead. The earlier rule only required that
	// *some* direction was safe, which let this hand the player the opposite key
	// when standing still was not; refusing to walk into freeze and walking
	// backwards out of it are not the same imposition, and only the first one is a
	// veto.
	const bool Steerable = Any && !m_aDirectionFatal[1];

	// Emptied rather than left standing, so the lookup on the send path stays a
	// lookup. The jump can make the table worth consulting on its own, and a
	// direction table that is present but not usable would then be read as though
	// it were - which is the one line of reasoning this side of the design is not
	// allowed to contain.
	if(!Steerable)
	{
		for(bool &Fatal : m_aDirectionFatal)
			Fatal = false;
	}

	// The jump gets the same treatment, and needs it more than the directions do.
	//
	// Walking somewhere bad can be walked back out of. A jump cannot: it is spent
	// the instant it is pressed, it does not come back until the tee lands, and
	// what it buys is height - which at the foot of a ceiling of freeze is the
	// whole problem. Standing under one and pressing it should not be possible,
	// and until now nothing here looked at that key at all.
	//
	// Tested alongside the direction actually being held, because that is the
	// input that would really go out. Held down it still only jumps once: the
	// character reads it as an edge, so three ticks of it is one jump.
	// Over the long window, for the same reason the hook gets one.
	//
	// Three ticks is the question a direction wants asked. A jump answers none of
	// itself in three: it leaves the ground, and everything it costs happens at the
	// top and on the way down. A recording has a tee at sixteen units a tick,
	// seventeen ticks of margin, deferred - and the player jumps. Nine and a half
	// of shock, and the window is three. The veto had checked and seen a tee that
	// had barely left the floor.
	//
	// Nothing needs a fallback here: not jumping is always available.
	CNetObj_PlayerInput Jump = Held;
	Jump.m_Jump = 1;
	CNullPlanner::COutcome Outcome;
	m_Sim.Rewind();
	const int JumpTicks = std::max(Ticks, GameClient()->m_NullAuth.NeverdieMod().m_VetoHook);
	m_JumpFatal = !CNullPlanner::Survives(&m_Sim, Jump, JumpTicks, FailOnFreeze, &Outcome);

	// And the hook, but only as a press that has not happened yet.
	//
	// A hook already held is the cut's affair - it has its own schedule and knows
	// how much of the stretch is left - and having two mechanisms decide one key
	// gives neither of them the whole picture. What is left for here is the thing
	// the cut can never see: the press that lands after Think has finished
	// looking. Spamming right click beside freeze is exactly that, over and over,
	// and until now nothing examined it at all.
	if(Held.m_Hook == 0 && GameClient()->m_NullAuth.NeverdieMod().m_VetoHook > 0)
	{
		// Its own window, and far longer than a step gets.
		//
		// Three ticks is the right question to ask of a direction: does this key,
		// pressed now, carry me over a line I am standing beside. A hook does not
		// work on that timescale at all - it spends about five ticks flying before
		// it touches anything, and everything it does to the tee happens after
		// that. Asked over three, the answer is always that nothing has happened
		// yet, which is true and useless.
		//
		// A recording has this precisely: calm with twenty ticks of margin, the
		// player presses hook, and the window is seven. The veto had looked and
		// seen nothing, because at three ticks the rope was still in the air.
		const int Window = GameClient()->m_NullAuth.NeverdieMod().m_VetoHook;
		CNetObj_PlayerInput Hook = Held;
		Hook.m_Hook = 1;
		m_Sim.Rewind();
		m_HookFatal = !CNullPlanner::Survives(&m_Sim, Hook, Window, FailOnFreeze, &Outcome);

		// And then the question that decides whether refusing it is warranted: is
		// this a press god mode could still undo?
		//
		// Holding a hook down for twelve ticks is a fiction of exactly the kind this
		// file rejects everywhere else - nobody throws a rope and then stops playing.
		// Judged that way the veto refuses hooks that are perfectly playable, and
		// refusing a key the player meant to press is the one thing this feature is
		// not allowed to do while there is no death at the end of it.
		//
		// There is a death at the end of it only if letting go again does not help,
		// and that is not an opinion either. Play the press, then release it, and
		// ask the engine. If the tee comes through, the press is survivable by the
		// machinery that follows it - the cut has its own schedule and takes ropes
		// away for a living - so it is theirs to make. One extra rollout, and only
		// on the ticks the first answer came back bad.
		if(m_HookFatal && Window > 1)
		{
			// Where holding the rope the whole way died - releasing has to happen before it.
			// Outcome.m_Ticks is the count of ticks that survived, so the rope may be held for up
			// to that many and let go on the tick the death would otherwise have landed.
			const int DeathAt = std::clamp(Outcome.m_Ticks, 1, Window - 1);

			// The original test - and still the fallback - was a single tick of hook then release.
			// But the cut does not release after a fixed one tick; it lets go at the best moment it
			// can. Judging the press by one-tick-then-drop refuses hooks that are perfectly safe if
			// dropped later - a swing onto a one-tile ledge, held three ticks and released, reads as
			// fatal because held-forever ends in freeze. So probe the LATEST safe releases too, right
			// up against the death, plus the original: hold the rope R ticks, let go, coast the rest.
			// Any survivor means the cut can make this press safe, so it is the player's to make. A
			// couple of extra short rollouts, and only on a tick a hook was already going to be
			// refused - which is rare - so the send path and the common case pay nothing.
			int aReleaseAt[3] = {DeathAt, DeathAt - 1, 1};
			bool Undone = false;
			for(int i = 0; i < 3 && !Undone; i++)
			{
				const int R = aReleaseAt[i];
				if(R < 1 || R >= Window)
					continue; // out of range, or no room left to coast after letting go
				if(i > 0 && (R == aReleaseAt[0] || (i == 2 && R == aReleaseAt[1])))
					continue; // a duplicate of one already tried

				m_Sim.Rewind();
				bool Held_Ok = true;
				for(int t = 0; t < R && Held_Ok; t++)
					Held_Ok = m_Sim.Step(&Hook) && !m_Sim.Dead() && !(FailOnFreeze && m_Sim.Frozen());
				if(!Held_Ok)
					continue; // died while still holding before this release point

				CNetObj_PlayerInput Released = Held;
				Released.m_Hook = 0;
				Undone = CNullPlanner::Survives(&m_Sim, Released, Window - R, FailOnFreeze, &Outcome);
			}
			m_HookFatal = !Undone;
		}
	}

	// And the shot, which is the one key on the pad that can kill instantly.
	//
	// Everything else this file does rests on danger approaching: the watch window
	// counts down, the reaction point comes forward, and the last moment is waited
	// for because there is a moment to wait for. A grenade going off against
	// somebody standing on you is not that. The shell is born three quarters of a
	// radius ahead and travels about twenty units a tick, so a tee at arm's length
	// is hit on the very next one - it is fired, it lands, and the blast arrives as
	// a step with no approach in front of it. There is no tick on which the search
	// could have answered, because there is no tick between the two.
	//
	// A recording shows this and nothing else: nineteen ticks of margin, then two,
	// in one tick, with eleven and a half of shock. Thrown at a wall the same
	// grenade flies for twenty ticks and is handled perfectly, every time. What
	// changed was not the physics but the flight time, and the only place a
	// zero-flight danger can be answered is before it is created.
	//
	// So the press is examined the way the hook press is, over its own window, and
	// only ever refused - never redirected, never delayed into something else. The
	// player pressed fire; if the answer is that the blast does not kill them, the
	// shot is theirs and goes out untouched.
	// Previous movement/hook probes leave the simulation at their final tick.
	// Read weapon/reload/ammo from the snapshot, not from a probe that may have
	// already fired Held's grenade and thereby hidden the real pending shot.
	if(g_Config.m_NullGodModeVetoFire > 0)
		m_Sim.Rewind();
	if(g_Config.m_NullGodModeVetoFire > 0 && m_Sim.Char() != nullptr)
	{
		// Only the grenade, and only when it would really go off.
		//
		// A pistol bullet, a shotgun pellet and a laser cannot move the tee that
		// fired them, so there is nothing about them to refuse. And while the reload
		// timer is running no shot happens at all, so the rollout would be asking
		// what a key that does nothing does.
		CCharacter *pChar = m_Sim.Char();
		const bool Loaded = pChar->GetReloadTimer() == 0 && pChar->m_FreezeTime == 0 &&
				    pChar->GetWeaponAmmo(WEAPON_GRENADE) != 0;
		if(pChar->GetActiveWeapon() == WEAPON_GRENADE && Loaded)
		{
			// The player's own aim, untouched. Where the shell goes is the whole
			// question, and answering it about some other direction would be
			// answering about a shot nobody is taking.
			CNetObj_PlayerInput Shot = Held;
			Shot.m_Fire = Held.m_Fire + CNullPlanner::FIRE_STEP;

			// Held at the stepped value for the rest of the window, which is what
			// makes it one shot rather than one every time the weapon reloads.
			m_FireFatal = !CNullPlanner::Survives(&m_Sim, Shot, g_Config.m_NullGodModeVetoFire,
				FailOnFreeze, &Outcome);
		}
	}

	m_HasVeto = Steerable || m_JumpFatal || m_HookFatal || m_FireFatal;
	return Any || m_JumpFatal || m_HookFatal || m_FireFatal;
}

int CGodMode::DummyDrift(const CNetObj_PlayerInput &Held, bool FailOnFreeze)
{
	// How much life each way has, measured and not guessed: walk the held input each
	// direction against the real world and keep the ticks it lasts. Freeze ends a run
	// as surely as a kill tile does, so "more room" is room that will not ice the tee.
	const int Horizon = std::clamp(g_Config.m_NullGodModeHorizon, 12, 60);
	const auto Life = [&](int Direction) {
		CNetObj_PlayerInput Input = Held;
		Input.m_Direction = Direction;
		CNullPlanner::COutcome Outcome;
		m_Sim.Rewind();
		CNullPlanner::Survives(&m_Sim, Input, Horizon, FailOnFreeze, &Outcome);
		return Outcome.m_Ticks;
	};

	const int Stay = Life(0);
	// Comfortable where it is: the whole lookahead survives standing still, so there is
	// nothing to run from and it holds its ground.
	if(Stay >= Horizon)
	{
		m_Sim.Rewind();
		return 0;
	}

	const int Left = Life(-1);
	const int Right = Life(1);
	m_Sim.Rewind(); // leave the world where the rest of the tick expects to find it

	// Only leave for a side that is strictly better than staying, and take the better of
	// the two. Ties and worse keep it put, so it never trades a fine spot for a coin flip.
	if(Right > Stay && Right >= Left)
		return 1;
	if(Left > Stay && Left > Right)
		return -1;
	return 0;
}

bool CGodMode::TryLaserWake(const CNetObj_PlayerInput &Held, vec2 Pos, int ActiveWeapon)
{
#if NULL_BUILD_LASER_RESCUE
	if(!g_Config.m_NullGodModeWeapons || !g_Config.m_NullGodModeLaser)
		return false;
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE_SPEND))
		return false;
	// The laser has to be the weapon already in hand - "use the laser we're holding". A switch
	// is the auto-weapon's job, and its timing does not fit a shot that has to leave this tick.
	if(ActiveWeapon != WEAPON_LASER)
		return false;

	m_Sim.Rewind();
	CCharacter *pSelf = m_Sim.Char();
	if(pSelf == nullptr)
		return false;
	if(!pSelf->GetWeaponGot(WEAPON_LASER) || pSelf->GetWeaponAmmo(WEAPON_LASER) == 0)
		return false;
	if(pSelf->GetReloadTimer() != 0) // still on cooldown - the shot would not go out
		return false;

	const CCollision *pCol = Collision();
	if(pCol == nullptr)
		return false;

	const int Zone = pSelf->GetOverriddenTuneZone();
	const float Reach = GameClient()->GetTuning(Zone)->m_LaserReach;
	if(Reach <= 0.0f)
		return false;

	// Play every candidate shot out with the real physics and take the first that ends the
	// window alive and awake. The laser's bounce, its round-trip time and the unfreeze are all
	// the engine's - all this does is choose which wall to aim at.
	const int Window = EffPlanHorizon();
	const int Angles = 48;
	for(int i = 0; i < Angles; i++)
	{
		const float A = 2.0f * pi * (float)i / (float)Angles;
		const vec2 Dir = vec2(std::cos(A), std::sin(A));
		vec2 Hit;
		// Only fire at a real wall within reach; a shot into the open bounces off far away and
		// never comes home.
		if(pCol->IntersectLine(Pos, Pos + Dir * Reach, &Hit, nullptr) == 0)
			continue;
		if(distance(Pos, Hit) < 24.0f) // point blank: no room for a useful bounce
			continue;
		const int Tx = (int)(Hit.x - Pos.x);
		const int Ty = (int)(Hit.y - Pos.y);
		if(Tx == 0 && Ty == 0)
			continue;

		m_Sim.Rewind();
		CNetObj_PlayerInput In = Held;
		In.m_TargetX = Tx;
		In.m_TargetY = Ty;
		In.m_WantedWeapon = WEAPON_LASER + 1;
		In.m_Fire = Held.m_Fire + 1; // a single press, this tick
		if(!m_Sim.Step(&In) || m_Sim.Dead())
			continue;

		// After the shot, LET GO - a released tail, not the player's keys. The rescue is
		// "fire and release": keeping the held keys would drive the tee straight back into the
		// freeze the moment the laser woke it, which is both unrealistic (god mode holds a
		// release, it does not keep steering) and the thing that made a good shot score as a
		// failure. While frozen the input does nothing anyway; it only matters on the wake.
		CNetObj_PlayerInput Tail = {};
		Tail.m_TargetX = Tx;
		Tail.m_TargetY = Ty;
		Tail.m_WantedWeapon = WEAPON_LASER + 1;
		Tail.m_Fire = In.m_Fire; // hold the counter still - no second shot

		bool WasFrozen = m_Sim.Frozen();
		bool Died = false;
		for(int t = 1; t < Window; t++)
		{
			if(!m_Sim.Step(&Tail) || m_Sim.Dead())
			{
				Died = true;
				break;
			}
			if(m_Sim.Frozen())
				WasFrozen = true;
		}

		// A win: the tee DID get frozen (so the laser was the thing that was needed) and it
		// ends the window awake and alive (so the shot came back, woke it, and it did not
		// then drift into something worse).
		if(!Died && WasFrozen && !m_Sim.Frozen())
		{
			m_Sim.Rewind();
			m_Output = Held;
			m_Output.m_TargetX = Tx;
			m_Output.m_TargetY = Ty;
			m_Output.m_WantedWeapon = WEAPON_LASER + 1;
			m_PendingFireWeapon = WEAPON_LASER;
			m_Firing = true;
			m_LetGo = false;
			m_Planner.DropPlan(); // this is our shot, not a plan to replay
			m_PlanTick = 0;
			m_PlanLen = 0;
			return true;
		}
	}

	m_Sim.Rewind();
	return false;
#else
	(void)Held;
	(void)Pos;
	(void)ActiveWeapon;
	return false;
#endif
}

void CGodMode::AddWeaponMoves(vec2 Pos, int ActiveWeapon, bool CanJump, const vec2 *pHammerTarget, bool AllowSwitch)
{
#if NULL_BUILD_DODGING
	// Weapon prediction is what puts shots in the world and what lets a character
	// fire at all. Without it a grenade move is an elaborate way of pressing
	// nothing, so none are offered.
	if(!g_Config.m_NullGodModeWeapons || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DODGING))
		return;

	// Auto-weapon: whether a weapon that is NOT in hand may be planned with, by switching
	// to it first. Off, only the weapon already equipped is ever used - the one the
	// simulation and the server are guaranteed to agree about, which is why it was the
	// only one for so long. On, that agreement is re-earned per weapon below: a switch is
	// offered only to a weapon we actually own with ammo, and the engine plays out the
	// swap and its timing, so a swap the server would decline or that lands too late to
	// help simply never fires. Plus and Elite can switch under the weapon-defense permission.
	bool AutoWeapon = false;
#if NULL_BUILD_AUTOWEAPON
	AutoWeapon = AllowSwitch && g_Config.m_NullGodModeAutoWeapon &&
		     GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DODGING);
#else
	(void)AllowSwitch;
#endif

	// What the tee holds, and when a switch would land. The predicted world knows our own
	// inventory exactly - ammo and all - unlike an enemy's, whose off-hand weapons we
	// never see; that is the whole reason a switch can be trusted for us and not for them.
	// The reload timer is the tick a switch actually completes, which the planner needs to
	// press the shot on rather than into a weapon still swapping.
	CCharacter *pSelf = m_Sim.Char();
	const int ReloadTicks = pSelf != nullptr ? pSelf->GetReloadTimer() : 0;
	const auto Owns = [&](int Weapon) {
		return pSelf != nullptr && pSelf->GetWeaponGot(Weapon) && pSelf->GetWeaponAmmo(Weapon) != 0;
	};

	// Each weapon is offered when it is in hand, or - with auto-weapon on - when it is
	// owned and can be switched to. The in-hand test comes first and short-circuits, so
	// the ordinary path is untouched: a grenade already equipped plans exactly as before,
	// ammo and reload left for the rollout to answer.
	// A negative active weapon is the caller's way of saying firing is off this tick
	// (frozen, or a path that only steers), and it stands for both the in-hand shot and
	// any switch - a swap to fire a weapon is still firing.
	const bool CanFire = ActiveWeapon >= 0;
	const bool HaveGrenade = CanFire && (ActiveWeapon == WEAPON_GRENADE || (AutoWeapon && Owns(WEAPON_GRENADE)));
	const bool HaveHammer = CanFire && (ActiveWeapon == WEAPON_HAMMER || (AutoWeapon && Owns(WEAPON_HAMMER)));
	const bool Grenade = !NrxPvp() && g_Config.m_NullGodModeGrenade && HaveGrenade;
	const bool Hammer = !NrxPvp() && g_Config.m_NullGodModeHammer && HaveHammer && pHammerTarget != nullptr;

	if(!Grenade && !Hammer)
		return;

	m_Planner.BuildDefensive(Pos, Grenade, Hammer ? pHammerTarget : nullptr, CanJump, ActiveWeapon, ReloadTicks);
#else
	// Dodging shots (god-mode weapon prediction) is a Plus feature and is not compiled into
	// this build; the routine does nothing, so the planner is never handed a weapon move.
	(void)Pos;
	(void)ActiveWeapon;
	(void)CanJump;
	(void)pHammerTarget;
#endif
}

void CGodMode::Record(const CNetObj_PlayerInput &Player)
{
	if(m_TraceCount && m_aTrace[(m_TraceHead + TRACE_LENGTH - 1) % TRACE_LENGTH].m_Tick == m_LastThinkTick)
	{
		m_TraceHead = (m_TraceHead + TRACE_LENGTH - 1) % TRACE_LENGTH;
		--m_TraceCount;
	}
	CTrace &Trace = m_aTrace[m_TraceHead];
	Trace = CTrace();
	Trace.m_Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	Trace.m_Standby = m_Standby;
	Trace.m_HasOutput = m_HasOutput;
	Trace.m_LetGo = m_LetGo;
	Trace.m_Doomed = m_Doomed;
	Trace.m_Urgent = m_Urgent;
	Trace.m_Cut = m_Cut;
	Trace.m_Watch = m_Watch.m_Ticks;
	Trace.m_React = m_React;
	Trace.m_HookCommit = m_HookCommit;
	Trace.m_Holding = m_Holding;
	Trace.m_PlanTick = m_PlanTick;
	Trace.m_CutCommit = m_CutCommit;
	Trace.m_Moves = m_Engaged ? m_Planner.NumMoves() : 0;
	Trace.m_Weapon = m_TraceWeapon;
	Trace.m_CanFire = m_TraceCanFire;
	Trace.m_WeaponMoves = m_Engaged ? m_Planner.NumWeaponMoves() : 0;
	Trace.m_Fired = m_Firing;
	Trace.m_Corrected = m_CorrectionTick == Trace.m_Tick;
	Trace.m_Early = m_EarlyRescue;
	Trace.m_Shock = m_Shock;
	Trace.m_Adversaries = m_Adversaries;
	Trace.m_Adversarial = m_Sim.Adversarial();
	Trace.m_Hooked = m_Hooked;
	Trace.m_Reason = m_Reason;
	Trace.m_KnockWhy = m_KnockWhy;
	Trace.m_HammerIn = m_HammerIn;
	Trace.m_RocketIn = m_RocketIn;
	Trace.m_AvoidRocketIn = m_AvoidRocketIn;
	Trace.m_Speed = length(m_LastVel);
	Trace.m_Hold = m_Hold;
	Trace.m_PlayerDirection = Player.m_Direction;
	Trace.m_PlayerJump = Player.m_Jump != 0;
	Trace.m_PlayerHook = Player.m_Hook != 0;
	Trace.m_Veto = m_HasVeto ? ((m_HookFatal ? 1 : 0) | (m_JumpFatal ? 2 : 0) |
					   (m_aDirectionFatal[0] || m_aDirectionFatal[2] ? 4 : 0) |
					   (m_FireFatal ? 8 : 0)) :
				   0;
	if(m_HasOutput)
	{
		Trace.m_Direction = m_Output.m_Direction;
		Trace.m_Jump = m_Output.m_Jump != 0;
		Trace.m_Hook = m_Output.m_Hook != 0;
	}

	Trace.m_Us = m_ThinkUs;
	Trace.m_Steps = m_ThinkSteps;
	Trace.m_Copies = m_ThinkCopies;
	for(int Phase = 0; Phase < NUM_PHASES; Phase++)
		Trace.m_aPhase[Phase] = m_aPhaseSteps[Phase];
	Trace.m_Pred = Client()->GetPredictionTime();
	if(GameClient()->m_Snap.m_pLocalInfo != nullptr)
		Trace.m_Ping = GameClient()->m_Snap.m_pLocalInfo->m_Latency;

	const int ClientId = GameClient()->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	if(ClientId >= 0 && ClientId < MAX_CLIENTS)
		Trace.m_Pos = GameClient()->m_aClients[ClientId].m_RenderPos;

	m_TraceHead = (m_TraceHead + 1) % TRACE_LENGTH;
	if(m_TraceCount < TRACE_LENGTH)
		m_TraceCount++;
}

void CGodMode::DumpTrace(const char *pWhy)
{
	// The black box is part of Diagnostics, so it is not written without that feature.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DIAGNOSTICS))
		return;

	// To a file, not the console.
	//
	// A hundred lines is the right amount of detail to diagnose a death and far too
	// much to read off a console overlay or copy out of one by hand. Written where
	// the settings live, appended so several deaths can be compared, and announced
	// on the console in one line so it is obvious it happened.
	// The dummy keeps its own file so the two survival streams never interleave into one
	// unreadable log - the whole reason its trace was worth keeping separate rather than
	// dropping.
	const char *pFile = m_IsForDummy ? "null_trace_dummy.txt" : TRACE_FILE;
	IOHANDLE File = Storage()->OpenFile(pFile, IOFLAG_APPEND, IStorage::TYPE_SAVE);
	if(File == nullptr)
	{
		log_error("null/god", "could not open %s", pFile);
		return;
	}

	const auto Line = [&](const char *pText) {
		io_write(File, pText, str_length(pText));
		io_write_newline(File);
	};

	char aBuf[320];
	// Oldest first, so it reads forwards in time and the last line is the one that
	// went wrong. Everything on a line is what the decision was made from, not a
	// summary of it - the numbers that were compared, and the keys that came out.
	str_format(aBuf, sizeof(aBuf), "==== %s at tick %d, last %d ticks ====", pWhy, Client()->PredGameTick(g_Config.m_ClDummy), m_TraceCount);
	Line(aBuf);

	// The world this happened in, before the ticks that happened in it.
	//
	// Every one of these has, at some point, been the actual answer to "why is it
	// behaving like that": the wrong map, prediction disagreeing with the server,
	// a setting left somewhere from a test. Recording them costs three lines and
	// saves a round of guessing each time.
	const auto &WorldConfig = GameClient()->NullPredictionWorld(m_IsForDummy ? !g_Config.m_ClDummy : g_Config.m_ClDummy).m_WorldConfig;
	str_format(aBuf, sizeof(aBuf), "server %s  pred %dms  ping %dms  predict-tiles %d  predict-freeze %d",
		Client()->ConnectAddressString(), Client()->GetPredictionTime(),
		GameClient()->m_Snap.m_pLocalInfo != nullptr ? GameClient()->m_Snap.m_pLocalInfo->m_Latency : -1,
		WorldConfig.m_PredictTiles ? 1 : 0, WorldConfig.m_PredictFreeze);
	Line(aBuf);

	// Collected only while writing an existing diagnostic dump, never on every candidate.
	{
		auto &World = GameClient()->NullPredictionWorld(m_IsForDummy ? !g_Config.m_ClDummy : g_Config.m_ClDummy);
		int Counts[CGameWorld::NUM_ENTTYPES] = {};
		int FreezeProjectiles = 0, ExplosiveProjectiles = 0;
		for(int Type = 0; Type < CGameWorld::NUM_ENTTYPES; Type++)
			for(auto *pEntity = World.FindFirst(Type); pEntity; pEntity = pEntity->TypeNext())
			{
				Counts[Type]++;
				if(Type == CGameWorld::ENTTYPE_PROJECTILE)
				{
					const auto Data = static_cast<CProjectile *>(pEntity)->GetData();
					FreezeProjectiles += Data.m_Freeze != 0;
					ExplosiveProjectiles += Data.m_Explosive != 0;
				}
			}
		str_format(aBuf, sizeof(aBuf), "live-world: chars=%d projectiles=%d freeze-projectiles=%d explosive-projectiles=%d lasers=%d pickups=%d doors=%d draggers=%d plasma=%d switches=%d cosmetic-events=%d",
			Counts[CGameWorld::ENTTYPE_CHARACTER], Counts[CGameWorld::ENTTYPE_PROJECTILE], FreezeProjectiles, ExplosiveProjectiles,
			Counts[CGameWorld::ENTTYPE_LASER], Counts[CGameWorld::ENTTYPE_PICKUP], Counts[CGameWorld::ENTTYPE_DOOR], Counts[CGameWorld::ENTTYPE_DRAGGER], Counts[CGameWorld::ENTTYPE_PLASMA], (int)World.Switchers().size(), (int)World.m_PredictedEvents.size());
		Line(aBuf);
		const int Id = GameClient()->m_aLocalIds[m_IsForDummy ? (1-g_Config.m_ClDummy) : g_Config.m_ClDummy];
		if(const auto *pSelf = World.GetCharacterById(Id))
		{
			const int Zone = pSelf->GetOverriddenTuneZone();
			const auto *pTune = World.GetTuning(Zone);
			str_format(aBuf, sizeof(aBuf), "live-tuning: zone=%d gravity=%.3f hook-length=%.1f hook-speed=%.1f freeze-pred=%d tiles=%d ddrace=%d",
				Zone, (float)pTune->m_Gravity, (float)pTune->m_HookLength, (float)pTune->m_HookFireSpeed, World.m_WorldConfig.m_PredictFreeze, World.m_WorldConfig.m_PredictTiles, World.m_WorldConfig.m_IsDDRace);
			Line(aBuf);
		}
	}

	// What the whole window cost, so the shape is readable without adding up a
	// hundred lines by hand. The peak is the number that matters: Think() runs on
	// the main loop and the main loop sends input, so the worst tick in here is
	// the one that widened the prediction figure printed above it.
	{
		int PeakUs = 0, PeakSteps = 0, TotalUs = 0, TotalSteps = 0, TotalCopies = 0;
		int aPhase[NUM_PHASES] = {};
		for(int i = 0; i < m_TraceCount; i++)
		{
			const CTrace &T = m_aTrace[(m_TraceHead - m_TraceCount + TRACE_LENGTH + i) % TRACE_LENGTH];
			if(T.m_Us > PeakUs)
			{
				PeakUs = T.m_Us;
				PeakSteps = T.m_Steps;
			}
			TotalUs += T.m_Us;
			TotalSteps += T.m_Steps;
			TotalCopies += T.m_Copies;
			for(int Phase = 0; Phase < NUM_PHASES; Phase++)
				aPhase[Phase] += T.m_aPhase[Phase];
		}
		const int Div = std::max(1, m_TraceCount);
		str_format(aBuf, sizeof(aBuf),
			"cost: peak %d.%02dms (%d steps)  mean %d.%02dms  %d steps %d copies per tick  window w%d v%d c%d d%d s%d",
			PeakUs / 1000, (PeakUs % 1000) / 10, PeakSteps,
			(TotalUs / Div) / 1000, ((TotalUs / Div) % 1000) / 10,
			TotalSteps / Div, TotalCopies / Div,
			aPhase[PHASE_WATCH], aPhase[PHASE_VETO], aPhase[PHASE_CUT],
			aPhase[PHASE_DEFER], aPhase[PHASE_SEARCH]);
		Line(aBuf);
	}

	// Every null_godmode_* setting as it stood, generated from the same list the
	// settings themselves are generated from. Written this way rather than by
	// hand so that adding a setting cannot leave the record silently describing
	// the wrong build.
	{
		char aLine[320] = "";
		const auto Flush = [&]() {
			if(aLine[0] != 0)
				Line(aLine);
			aLine[0] = 0;
		};
		const auto Add = [&](const char *pName, int Value) {
			// str_startswith returns the rest of the name, which is what is wanted
			// here anyway - and it is nullptr rather than a pointer past the end
			// for the one setting that *is* the prefix, null_godmode itself.
			const char *pShort = str_startswith(pName, "null_godmode_");
			if(pShort == nullptr)
			{
				if(str_comp(pName, "null_godmode") != 0)
					return;
				pShort = "ON";
			}
			char aOne[64];
			str_format(aOne, sizeof(aOne), "%s %d  ", pShort, Value);
			if(str_length(aLine) + str_length(aOne) >= 110)
				Flush();
			str_append(aLine, aOne, sizeof(aLine));
		};
		Line("settings (null_godmode_*):");
#define MACRO_CONFIG_INT(Name, ScriptName, Def, Min, Max, Flags, Desc) Add(#ScriptName, g_Config.m_##Name);
#define MACRO_CONFIG_COL(Name, ScriptName, Def, Flags, Desc) Add(#ScriptName, (int)g_Config.m_##Name);
// Nothing, and not because it is awkward to print. This dump exists to explain a
// death, and every line of it is a number that was in the arithmetic. A string
// setting never is, so recording one would be padding a record whose only virtue
// is that everything in it mattered.
#define MACRO_CONFIG_STR(Name, ScriptName, Len, Def, Flags, Desc)
#include "null_variables.h"
#undef MACRO_CONFIG_INT
#undef MACRO_CONFIG_COL
#undef MACRO_CONFIG_STR
		Flush();
	}

	Line("tick    state         watch/react  you   plan  moves  spd   shock  veto  hook  foes  knock  weapon        ms     steps  cp   phase w/v/c/d/s        pred ping corr early input-tick keys");

	const int Start = (m_TraceHead - m_TraceCount + TRACE_LENGTH) % TRACE_LENGTH;
	for(int i = 0; i < m_TraceCount; i++)
	{
		const CTrace &Trace = m_aTrace[(Start + i) % TRACE_LENGTH];

		char aState[24] = "?";
		if(Trace.m_LetGo)
			str_format(aState, sizeof(aState), "cut%s%s%s",
				Trace.m_Cut & CUT_HOOK ? "+hook" : "",
				Trace.m_Cut & CUT_JUMP ? "+jump" : "",
				Trace.m_Cut & CUT_DIRECTION ? "+move" : "");
		else if(Trace.m_Holding)
			str_format(aState, sizeof(aState), "hold %d", Trace.m_PlanTick);
		else if(Trace.m_Doomed)
			str_copy(aState, "BUYING-TIME", sizeof(aState));
		else if(Trace.m_Reason == REASON_KNOCKBACK_IDLE)
			str_copy(aState, "hold ground", sizeof(aState));
		else if(Trace.m_Reason == REASON_KNOCKBACK_ACTIVE)
			str_copy(aState, "resisting", sizeof(aState));
		else if(Trace.m_Reason == REASON_HAMMER)
			str_format(aState, sizeof(aState), "dodge %d", Trace.m_HammerIn);
		else if(Trace.m_Reason == REASON_ROCKET)
			str_format(aState, sizeof(aState), "blast %d", Trace.m_RocketIn);
		else if(Trace.m_Reason == REASON_AVOID_ROCKET)
			str_format(aState, sizeof(aState), "rdodge %d", Trace.m_AvoidRocketIn);
		else if(Trace.m_HasOutput)
			str_copy(aState, "steering", sizeof(aState));
		else if(Trace.m_CutCommit > 0)
			str_copy(aState, "cut-held", sizeof(aState));
		else if(Trace.m_Standby == STANDBY_CALM)
			str_copy(aState, "calm", sizeof(aState));
		else if(Trace.m_Standby == STANDBY_DEFER_RESCUE)
			str_copy(aState, "defer", sizeof(aState));
		else
			str_copy(aState, "idle", sizeof(aState));

		char aKeys[8], aPlayer[8];
		str_format(aKeys, sizeof(aKeys), Trace.m_HasOutput ? "%s%s%s" : "...",
			Trace.m_Direction < 0 ? "a" : (Trace.m_Direction > 0 ? "d" : "-"),
			Trace.m_Jump ? "^" : ".",
			Trace.m_Hook ? "H" : ".");
		str_format(aPlayer, sizeof(aPlayer), "%s%s%s",
			Trace.m_PlayerDirection < 0 ? "a" : (Trace.m_PlayerDirection > 0 ? "d" : "-"),
			Trace.m_PlayerJump ? "^" : ".",
			Trace.m_PlayerHook ? "H" : ".");

		// hook, jump, move, fire. The last one is the only key here that can kill
		// with nothing in front of it, so a record of the ticks it was refused on is
		// the only way to tell a shot that was stopped from a shot that missed.
		char aVeto[8];
		str_format(aVeto, sizeof(aVeto), "%s%s%s%s",
			Trace.m_Veto & 1 ? "h" : "-",
			Trace.m_Veto & 2 ? "j" : "-",
			Trace.m_Veto & 4 ? "m" : "-",
			Trace.m_Veto & 8 ? "f" : "-");

		// hammer/gun/shotgun/grenade/laser, then whether it was loaded, how many
		// moves on offer used it, and a star when one of them won.
		static const char *s_apWeapons[] = {"ham", "gun", "sgn", "nade", "las"};
		const char *pWeapon = Trace.m_Weapon >= 0 && Trace.m_Weapon < (int)std::size(s_apWeapons) ?
					      s_apWeapons[Trace.m_Weapon] :
					      "?";
		char aWeapon[24];
		str_format(aWeapon, sizeof(aWeapon), "%s%s/%d%s", pWeapon,
			Trace.m_CanFire ? "" : "(cold)", Trace.m_WeaponMoves, Trace.m_Fired ? " PLAN" : "");

		// Who else the simulation was carrying, and whether one of them had hold of
		// us. "2!" is two other tees with a rope in us; "2" is two nearby and none
		// committed; "2*" is two being driven at us under the full envelope, which
		// is the setting that makes every candidate fatal and is worth seeing.
		char aKnock[12];
		{
			static const char *s_apWhy[] = {"-", "quiet", "home", "busy", "noans", "ACT"};
			str_copy(aKnock, s_apWhy[Trace.m_KnockWhy], sizeof(aKnock));
		}

		char aFoes[12];
		str_format(aFoes, sizeof(aFoes), "%d%s", Trace.m_Adversaries,
			Trace.m_Hooked ? "!" : (Trace.m_Adversaries > 0 && Trace.m_Adversarial == CNullSim::ADVERSARY_ALL ? "*" : ""));

		char aPhase[40];
		str_format(aPhase, sizeof(aPhase), "%d/%d/%d/%d/%d",
			Trace.m_aPhase[PHASE_WATCH], Trace.m_aPhase[PHASE_VETO], Trace.m_aPhase[PHASE_CUT],
			Trace.m_aPhase[PHASE_DEFER], Trace.m_aPhase[PHASE_SEARCH]);

		char aInput[4] = "...";
		if(Trace.m_InputTick >= 0)
		{
			aInput[0] = "a-d"[Trace.m_InputKeys & 3];
			aInput[1] = Trace.m_InputKeys & 4 ? '^' : '.';
			aInput[2] = Trace.m_InputKeys & 8 ? 'H' : '.';
		}
		str_format(aBuf, sizeof(aBuf), "%-7d %-13s %3d/%-8d %-5s %-5s %-6d %-5.1f %-6.1f %-5s %-5d %-5s %-6s %-13s %2d.%02d %6d %4d  %-18s %4d %4d %d %d %d %s",
			Trace.m_Tick, aState, Trace.m_Watch, Trace.m_React, aPlayer, aKeys,
			Trace.m_Moves, Trace.m_Speed, Trace.m_Shock, aVeto, Trace.m_HookCommit, aFoes, aKnock, aWeapon,
			Trace.m_Us / 1000, (Trace.m_Us % 1000) / 10, Trace.m_Steps, Trace.m_Copies,
			aPhase, Trace.m_Pred, Trace.m_Ping, (int)Trace.m_Corrected, (int)Trace.m_Early, Trace.m_InputTick, aInput);
		Line(aBuf);
	}
	Line("");
	io_close(File);

	log_info("null/god", "%s - wrote the last %d ticks to %s in your config folder",
		pWhy, m_TraceCount, TRACE_FILE);
}

void CGodMode::SyncAvoidMode()
{
	if(!m_IsForDummy)
	{
		// The new 4.0 styles follow the existing Elite grouping. Keep legacy God
		// available in lower builds; do not erase the selected style while logged out.
		if(GameClient()->m_NullAuth.LoggedIn() && !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4))
			g_Config.m_NullAvoidMode = CNullAvoidModes::GOD;
		m_AvoidModes.Sync();
		if(m_AvoidRevision != m_AvoidModes.Revision())
		{
			OnReset();
			m_AvoidRevision = m_AvoidModes.Revision();
		}
	}
}

void CGodMode::OnRender()
{
	if(NrxPvp())
	{
		if(!NrxDefenseEnabled() || Client()->State() != IClient::STATE_ONLINE || GameClient()->m_Snap.m_SpecInfo.m_Active)
		{
			if(m_LastThinkTick >= 0)
				OnReset();
			return;
		}
		const int Slot = g_Config.m_ClDummy;
		const int Local = GameClient()->m_aLocalIds[Slot];
		const int Tick = Client()->PredGameTick(Slot);
		if(m_LastThinkTick >= 0 && (Tick < m_LastThinkTick || Tick > m_LastThinkTick + 1 ||
			Slot != m_NrxDefenseSlot || Local != m_NrxDefenseClient))
			OnReset();
		if(Tick != m_LastThinkTick)
		{
			// In solo play Blatant already owns terrain safety. Avoid copying
			// and simulating the world again just to react to our own launch.
			auto &World = GameClient()->NullPredictionWorld(Slot);
			auto *pLocal = World.GetCharacterById(Local);
			const bool Alone = pLocal && World.FindFirst(CGameWorld::ENTTYPE_CHARACTER) == pLocal && !pLocal->TypeNext();
			if(!pLocal || (Alone && !(g_Config.m_NullGodModeWeapons && CNullSim::HasExternalWeapon(World, Local))))
			{
				if(m_LastThinkTick >= 0)
					OnReset();
				return;
			}
			m_NrxDefenseSlot = Slot;
			m_NrxDefenseClient = Local;
			m_LastThinkTick = Tick;
			// Only continue a defense if the final packet retained its movement.
			const auto &Sent = GameClient()->m_Controls.m_aLastData[g_Config.m_ClDummy];
			m_HasLast = m_HasOutput && Sent.m_Direction == m_Output.m_Direction &&
				Sent.m_Jump == m_Output.m_Jump && Sent.m_Hook == m_Output.m_Hook;
			if(m_HasLast)
				m_Last = Sent;
			Think(false);
		}
		if(m_Watching)
		{
			DrawHammerReach();
			DrawAvoidRocketReach();
		}
		return;
	}
	SyncAvoidMode();
	if(Client()->State() == IClient::STATE_DEMOPLAYBACK)
	{
		// Demo files contain game packets, not the locally calculated paths.
		// Keep the latest calculation automatically and present it at its recorded tick.
		if(!m_IsForDummy && g_Config.m_NullGodModeVisuals && !m_VisualScenePlayed && HasVisualScene() &&
			GameClient()->Map()->Crc() == m_SavedVisualMapCrc)
		{
			const auto *pInfo = DemoPlayer()->BaseInfo();
			if(!pInfo->m_LiveDemo && m_SavedVisualScene.m_Tick >= pInfo->m_FirstTick &&
				m_SavedVisualScene.m_Tick <= pInfo->m_LastTick && pInfo->m_CurrentTick >= m_SavedVisualScene.m_Tick)
				ConPlayVisualScene(nullptr, this);
		}
		if(m_VisualSceneActive && !m_vSceneFrames.empty())
		{
			const float Duration = 2.4f * 100.0f / g_Config.m_NullGodModeVisualSpeed;
			if(time_get_impl() / static_cast<double>(time_freq()) - m_vSceneFrames.front().m_Time >= Duration)
			{
				m_VisualSceneActive = false;
				m_vSceneFrames.clear();
				DemoPlayer()->Unpause();
			}
			else DrawVisuals();
		}
		return;
	}
	// Inert inside the TAS editor: the real tee is frozen in the sandbox, so there is nothing
	// for god mode to think about or draw.
	if(GameClient()->m_NullTas.Editing())
		return;

	// Once per game tick, not once per frame: the decision is per tick, and at
	// high frame rates repeating it would be pure waste.
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	const bool HandsOff = !m_IsForDummy && GameClient()->m_FlyMode.HandsOffActive();
	if(HandsOff != m_WasHandsOff || (HandsOff && m_HandsOffSlot != g_Config.m_ClDummy))
	{
		OnReset();
		m_WasHandsOff = HandsOff;
		m_HandsOffSlot = g_Config.m_ClDummy;
	}
	const bool Refresh = !m_IsForDummy && Tick == m_LastThinkTick && RefreshNeeded(Tick);
	if(Tick != m_LastThinkTick || Refresh)
	{
		m_LastThinkTick = Tick;

		// What the decision cost, measured on the spot.
		//
		// This is not a stopwatch for curiosity's sake. Think() runs on the main
		// loop, and the main loop is what sends input: a tick spent here is a tick
		// the packet leaves late, the server's timing reply calls it latency, and
		// the client answers by widening the prediction margin. So the number below
		// is not "how fast is the search", it is "how much prediction is this
		// costing", and they are the same number.
		//
		// The steps and copies alongside it are the durable half. Microseconds
		// describe this machine on this frame; a count of character ticks advanced
		// and worlds copied describes what the code asked for, and that is what a
		// change has to move.
		// time_get_impl and not time_get: the latter is sampled once per tick and
		// handed out cached, so both ends of the measurement return the same
		// number and every tick costs exactly nothing. Which is what it said.
		const int64_t StartUs = time_get_impl();
		const int64_t StartSteps = m_Sim.Steps();
		const int64_t StartCopies = m_Sim.Copies();
		for(int &Steps : m_aPhaseSteps)
			Steps = 0;

		if(!g_Config.m_NullGodModeVisuals) m_vVisualFrames.clear();
		m_Planner.CaptureVisuals(g_Config.m_NullGodModeVisuals && !m_IsForDummy);
		if(!m_IsForDummy && !GameClient()->m_FlyMode.HandsOffActive() && g_Config.m_NullAvoidMode == CNullAvoidModes::LEGIT)
		{
			m_LegitAvoid.Reset();
			m_HasOutput = false;
			m_HasVeto = false;
			m_Engaged = false;
			if(Armed() && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_NEVERDIE) && GameClient()->m_NullAuth.ModuleReady() && Client()->State() == IClient::STATE_ONLINE)
				m_LegitAvoid.Think(GameClient(), GameClient()->m_aLocalIds[g_Config.m_ClDummy], NullHeldInput(GameClient(), g_Config.m_ClDummy), g_Config.m_NullAvoidLegitHook != 0);
		}
		else Think(Refresh);
		PrepareAutonomousJump();
		if(m_VisualRevision != m_Planner.VisualRevision())
		{
			m_VisualRevision = m_Planner.VisualRevision();
			const float Now = LocalTime();
			// Throttle snapshots so a new tick cannot continually restart the animation.
			if(m_vVisualFrames.empty() || Now - m_vVisualFrames.back().m_Time >= 0.18f)
			{
				m_vVisualFrames.push_back({Now, std::make_shared<const CVisualPaths>(m_Planner.VisualPaths()), Client()->GameTick(g_Config.m_ClDummy)});
				if(!m_Planner.VisualPaths().empty())
				{
					m_SavedVisualScene = m_vVisualFrames.back();
					m_SavedVisualMapCrc = GameClient()->Map()->Crc();
				}
				if(m_vVisualFrames.size() > 8) m_vVisualFrames.erase(m_vVisualFrames.begin());
			}
		}

		const int64_t Freq = time_freq();
		m_ThinkUs = Freq > 0 ? (int)((time_get_impl() - StartUs) * 1000000 / Freq) : 0;
		m_ThinkSteps = (int)(m_Sim.Steps() - StartSteps);
		m_ThinkCopies = (int)(m_Sim.Copies() - StartCopies);

		// The worst tick of the last second rather than the current one. Trouble is
		// rare and expensive by construction - the search only runs when something
		// is wrong - so an instantaneous readout spends its life showing the calm
		// case and blinks through the one worth seeing.
		if(m_ThinkUs > m_PeakBucketUs)
		{
			m_PeakBucketUs = m_ThinkUs;
			m_PeakBucketSteps = m_ThinkSteps;
		}
		if(Tick - m_PeakBucketTick >= 50 || Tick < m_PeakBucketTick)
		{
			m_PeakUs = m_PeakBucketUs;
			m_PeakSteps = m_PeakBucketSteps;
			m_PeakBucketUs = 0;
			m_PeakBucketSteps = 0;
			m_PeakBucketTick = Tick;
		}

		// Recorded here rather than inside Think(), which has a dozen ways out and
		// would need the same two lines before every one of them.
		m_HasLast = m_HasOutput;
		if(m_HasOutput)
			m_Last = m_Output;

		// Each tee records to its own black box: the steered one to null_trace.txt, the
		// dummy to null_trace_dummy.txt (see DumpTrace). Kept apart so the two never
		// interleave, but both are kept - the dummy's deaths are exactly what the
		// fine-tuning reads.
		if(!NrxPvp() && g_Config.m_NullGodModeTrace && m_Watching)
		{
			Record(NullHeldInput(GameClient(), m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy));

			// A tick that took too long, caught the same way a death is.
			//
			// Freezing and dying are not the only failures worth a record. A tick
			// spent deciding is a tick the input packet leaves late, and the
			// stutter and the widened prediction margin are that, happening
			// whether or not anything went wrong afterwards. Without this the
			// record only ever contains the ticks that ended badly, which is
			// exactly the wrong sample for the question "why is it heavy".
			//
			// A game tick is twenty milliseconds. Spending a quarter of it here is
			// enough to be worth an explanation.
			constexpr int SLOW_US = 5000;
			if(m_ThinkUs >= SLOW_US && Tick > m_LastSlowDumpTick + 250 && m_TraceCount > 0)
			{
				m_LastSlowDumpTick = Tick;
				DumpTrace("slow tick");
			}
		}
	}

	// The overlays belong to the tee the player is watching. The dummy is protected
	// silently - a second marker floating on the other tee reads as clutter, not help.
	if(!Armed() || m_IsForDummy || !m_Watching || Client()->State() != IClient::STATE_ONLINE)
		return;

	const int ClientId = GameClient()->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return;

	DrawVisuals();
	DrawShots();
	// The hammer-reach ring belongs to the hammer dodge, which is Elite - so a Plus
	// session that cannot use the behaviour does not see its ring either.
	if(GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HAMMERRANGE))
	{
		DrawHammerReach();
	}
	if(GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4))
		DrawAvoidRocketReach();
	Draw(GameClient()->m_aClients[ClientId].m_RenderPos);
}

void CGodMode::Draw(vec2 Pos) const
{
	// The whole of this is the Diagnostics readout - the ring and the word over the tee -
	// so without that paid feature it draws nothing, however the config reads.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DIAGNOSTICS))
		return;

	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 12.0f);

	ColorRGBA Color(0.5f, 0.9f, 0.6f, 0.5f);

	// Standing aside has three different meanings and they used to share one word.
	//
	// "watching" covered nothing is wrong, the cheap answer still has time, and the
	// search says this is still recoverable. From outside all three look the same -
	// the tee carries on - so a god mode that never seems to do anything could be
	// working perfectly, waiting on a deferral that will expire, or waiting on one
	// that never will. Telling them apart is the difference between fixing it and
	// guessing at it.
	const char *pLabel = "watching";
	switch(m_Standby)
	{
	case STANDBY_CALM: pLabel = "calm"; break;
	case STANDBY_DEFER_RESCUE: pLabel = "defer rescue"; break;
	case STANDBY_ACTING: break;
	}

	char aCut[32] = "cut";
	if(m_LetGo)
	{
		// Which keys it took, because a cut that took one and a cut that took all
		// three are very different reports about how close this was.
		str_format(aCut, sizeof(aCut), "cut%s%s%s",
			m_Cut & CUT_HOOK ? " hook" : "",
			m_Cut & CUT_JUMP ? " jump" : "",
			m_Cut & CUT_DIRECTION ? " move" : "");
		Color = ColorRGBA(0.4f, 0.8f, 1.0f, 0.45f + 0.4f * Pulse);
		pLabel = aCut;
	}
	else if(m_Doomed)
	{
		Color = ColorRGBA(1.0f, 0.2f, 0.2f, 0.4f + 0.4f * Pulse);
		pLabel = "buying time";
	}
	else if(m_Holding)
	{
		// Told apart from steering on purpose. "Steering" is a fresh answer to a
		// fresh question; this is the same answer still being carried out, and a
		// readout that calls both the same cannot show whether the fix is working.
		Color = ColorRGBA(0.3f, 1.0f, 0.6f, 0.45f + 0.4f * Pulse);
		str_format(aCut, sizeof(aCut), "holding %d/%d", m_PlanTick, m_PlanLen);
		pLabel = aCut;
	}
	else if(m_Engaged)
	{
		Color = ColorRGBA(0.3f, 1.0f, 0.6f, 0.45f + 0.4f * Pulse);
		pLabel = "steering";
	}
	else if(Dodging())
	{
		Color = ColorRGBA(1.0f, 0.55f, 0.35f, 0.45f + 0.4f * Pulse);
		str_format(aCut, sizeof(aCut), "out of reach %d", m_HammerIn);
		pLabel = aCut;
	}
	else if(Knockback())
	{
		// Worth its own word. Nothing is dying here - something is moving the tee
		// and the tee is refusing - and a readout that called that "steering" would
		// hide the one state in which god mode acts without the usual reason.
		Color = ColorRGBA(1.0f, 0.85f, 0.3f, 0.45f + 0.4f * Pulse);
		pLabel = m_Reason == REASON_KNOCKBACK_IDLE ? "holding ground" : "resisting";
	}

	// The quiet watching state is not worth a ring on screen, it would sit there
	// the whole game. It still shows up in the readout below.
	if(g_Config.m_NullGodModeIndicator && (m_Engaged || m_LetGo || Knockback() || Dodging()))
	{
		Graphics()->TextureClear();
		Graphics()->QuadsBegin();
		Graphics()->SetColor(Color);

		constexpr int Segments = 32;
		const float Radius = 34.0f + 4.0f * Pulse;
		const float Thickness = 2.5f;
		for(int i = 0; i < Segments; i++)
		{
			const float Angle = 2.0f * pi * i / Segments;
			const float NextAngle = 2.0f * pi * (i + 1) / Segments;
			const vec2 Direction(std::cos(Angle), std::sin(Angle));
			const vec2 NextDirection(std::cos(NextAngle), std::sin(NextAngle));

			const IGraphics::CFreeformItem Item(
				Pos + Direction * (Radius + Thickness), Pos + NextDirection * (Radius + Thickness),
				Pos + Direction * Radius, Pos + NextDirection * Radius);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}

		// And the spot it is holding, but only while that spot is actually pulling.
		//
		// Inside the slack radius the anchor asks nothing of the tee, so drawing it
		// there shows a force that is not being applied and invites the reader to
		// blame it for whatever the tee is doing. Shown only past the slack, the
		// mark means one thing and means it reliably: this is what is pulling you,
		// and this is the direction it is pulling. No mark, no pull.
		if(m_Engaged && distance(m_Hold, Pos) > (float)g_Config.m_NullGodModeHoldSlack)
		{
			Graphics()->SetColor(Color.WithAlpha(0.35f));
			constexpr float Arm = 6.0f;
			constexpr float Thin = 1.0f;
			const IGraphics::CFreeformItem Horizontal(
				m_Hold + vec2(-Arm, -Thin), m_Hold + vec2(Arm, -Thin),
				m_Hold + vec2(-Arm, Thin), m_Hold + vec2(Arm, Thin));
			const IGraphics::CFreeformItem Vertical(
				m_Hold + vec2(-Thin, -Arm), m_Hold + vec2(Thin, -Arm),
				m_Hold + vec2(-Thin, Arm), m_Hold + vec2(Thin, Arm));
			Graphics()->QuadsDrawFreeform(&Horizontal, 1);
			Graphics()->QuadsDrawFreeform(&Vertical, 1);
		}

		Graphics()->QuadsEnd();
	}

	if(g_Config.m_NullGodModeDebug)
	{
		// What it saw, what it was measured against, and how much of the search it
		// needed. The threshold is shown rather than the configured one because it
		// moves with the speed and with whatever just hit us, and a readout of a
		// number that is not the one being used explains nothing.
		//
		// BLIND is the one worth reading first. It means the freeze god mode is
		// being asked to avoid does not exist as far as this client's simulation is
		// concerned, so everything downstream of it is meaningless - the window
		// will always read full and it will always look calm.
		//
		// The keys are shown as well, because "steering" on its own says a plan won
		// and nothing about what it does. A rescue that throws a hook and one that
		// presses nothing at all report identically, and telling those apart is most
		// of knowing whether the repertoire underneath is being reached or whether
		// the cheapest do-nothing move is winning every time.
		char aKeys[24] = "";
		if(m_HasOutput)
		{
			str_format(aKeys, sizeof(aKeys), " [%s%s%s]",
				m_Output.m_Direction < 0 ? "a" : (m_Output.m_Direction > 0 ? "d" : "-"),
				m_Output.m_Jump != 0 ? "^" : "",
				m_Output.m_Hook != 0 ? "H" : "");
		}
		else if(m_HookCommit > 0)
		{
			// The hook still being held on a tick god mode is otherwise standing
			// aside. Worth its own mark: a hook that outlives the plan that threw it
			// is the difference between one throw and an oscillation, so seeing the
			// count run down is seeing the fix work.
			str_format(aKeys, sizeof(aKeys), " [H%d]", m_HookCommit);
		}

		// What refusing to be shoved is doing, on every tick rather than only the
		// ones it acts on. Five ways to do nothing that look identical from here is
		// what made the last three rounds of this guesswork.
		char aKnock[48] = "";
		if(m_KnockWhy != KNOCKWHY_OFF)
		{
			static const char *s_apWhy[] = {"", "quiet", "home", "busy", "no answer", "RESIST"};
			str_format(aKnock, sizeof(aKnock), "  knock:%s %d/%d",
				s_apWhy[m_KnockWhy], (int)m_KnockOffset, (int)m_KnockOutward);
		}

		char aBuf[192];
		str_format(aBuf, sizeof(aBuf), "%s %d/%d %dm%s%s%s%s%s%s", pLabel,
			m_Watch.m_Ticks, m_React,
			m_Engaged ? m_Planner.NumMoves() : 0,
			aKeys,
			m_Firing ? " FIRE" : (m_Engaged && m_Planner.NumWeaponMoves() > 0 ? " armed" : ""),
			m_Planner.Chained() ? " deep" : (m_Urgent ? " !" : ""),
			m_HasVeto ? (m_HookFatal ? " veto:hook" : (m_JumpFatal ? " veto:jump" : " veto:move")) : "",
			m_Blind ? " BLIND" : "", aKnock);

		constexpr float FontSize = 14.0f;
		TextRender()->TextColor(Color.WithAlpha(1.0f));
		TextRender()->Text(Pos.x - TextRender()->TextWidth(FontSize, aBuf) / 2.0f, Pos.y - 60.0f, FontSize, aBuf, -1.0f);

		// What it cost, on its own line.
		//
		// The peak is the number to read. Think() only does real work when
		// something is wrong, so the current tick is almost always the calm one,
		// and the tick that widens the prediction margin is over before the eye
		// gets to it. The breakdown says which phase to go and look at; the copies
		// count says whether the answer is the physics or the copying.
		char aCost[128];
		str_format(aCost, sizeof(aCost), "%d.%02dms peak %d.%02dms  %d steps %d copies  w%d v%d c%d d%d s%d",
			m_ThinkUs / 1000, (m_ThinkUs % 1000) / 10,
			m_PeakUs / 1000, (m_PeakUs % 1000) / 10,
			m_ThinkSteps, m_ThinkCopies,
			m_aPhaseSteps[PHASE_WATCH], m_aPhaseSteps[PHASE_VETO],
			m_aPhaseSteps[PHASE_CUT], m_aPhaseSteps[PHASE_DEFER],
			m_aPhaseSteps[PHASE_SEARCH]);
		constexpr float CostSize = 10.0f;
		TextRender()->TextColor(ColorRGBA(0.75f, 0.75f, 0.8f, 0.9f));
		TextRender()->Text(Pos.x - TextRender()->TextWidth(CostSize, aCost) / 2.0f, Pos.y - 74.0f, CostSize, aCost, -1.0f);
		TextRender()->TextColor(TextRender()->DefaultTextColor());
	}
}


void CGodMode::DrawVisuals() const
{
	const auto &Frames = m_VisualSceneActive ? m_vSceneFrames : m_vVisualFrames;
	if((!g_Config.m_NullGodModeVisuals && !m_VisualSceneActive) || Frames.empty()) return;
	const double Now = m_VisualSceneActive ? time_get_impl() / static_cast<double>(time_freq()) : LocalTime();
	const float Duration = m_VisualSceneActive ? 2.4f * 100.0f / g_Config.m_NullGodModeVisualSpeed : g_Config.m_NullGodModeVisualDuration / 1000.0f;
	const float Travel = 0.8f * 100.0f / g_Config.m_NullGodModeVisualSpeed;
	const int Begin = std::max(0, (int)Frames.size() - g_Config.m_NullGodModeVisualHistory);
	const int Budget = std::max(1, g_Config.m_NullGodModeVisualCount / ((int)Frames.size() - Begin));
	Graphics()->TextureClear();
	Graphics()->LinesBegin();
	for(int Pass = 0; Pass < 2; Pass++)
		for(int Frame = Begin; Frame < (int)Frames.size(); Frame++)
		{
			const auto &Snapshot = Frames[Frame];
			const auto &Paths = *Snapshot.m_pPaths;
			const float Age = Now - Snapshot.m_Time;
			if(Age < 0.0f || Age > Duration) continue;
			const float Fade = std::clamp((Duration - Age) / std::min(0.5f, Duration), 0.0f, 1.0f);
			const int Stride = std::max(1, ((int)Paths.size() + Budget - 1) / Budget);
			for(int Index = 0; Index < (int)Paths.size(); Index++)
			{
				const auto &Path = Paths[Index];
				if(Path.m_Selected != (Pass == 1) || (!m_VisualSceneActive && g_Config.m_NullGodModeVisualsSelected && !Path.m_Selected) ||
					(!Path.m_Selected && Index % Stride != 0) || Path.m_vPoints.size() < 2) continue;
				const float Offset = Path.m_Selected ? 0.0f : (Index % 11) * 0.018f;
				const float Clock = std::max(0.0f, Age / Travel - Offset);
				const float SceneAge = Age * g_Config.m_NullGodModeVisualSpeed / 100.0f;
				const float Progress = m_VisualSceneActive ? std::clamp((SceneAge - (Path.m_Selected ? 1.35f : Offset)) / (Path.m_Selected ? 0.55f : 0.4f), 0.0f, 1.0f) : g_Config.m_NullGodModeVisualAnimation == 0 ? 1.0f :
					g_Config.m_NullGodModeVisualAnimation == 2 ? std::min(1.0f, std::fmod(Clock, 1.25f)) : std::min(1.0f, Clock);
				const float SceneFade = m_VisualSceneActive && !Path.m_Selected ? std::clamp((1.65f - SceneAge) / 0.3f, 0.0f, 1.0f) : 1.0f;
				const ColorRGBA Color = Path.m_Selected ? (Path.m_Safe ? (m_VisualSceneActive ? ColorRGBA(0.25f, 1.0f, 0.35f, 0.9f * Fade) : ColorRGBA(0.4f, 1.0f, 0.85f, 0.8f * Fade)) : ColorRGBA(1.0f, 0.75f, 0.35f, 0.65f * Fade)) :
					Path.m_Safe ? ColorRGBA(0.5f, 0.75f, 1.0f, 0.20f * Fade) : ColorRGBA(1.0f, 0.5f, 0.35f, 0.16f * Fade);
				Graphics()->SetColor(Color.WithAlpha(Color.a * SceneFade));
				const float Reach = Progress * (Path.m_vPoints.size() - 1);
				vec2 Head = Path.m_vPoints.front();
				for(size_t i = 1; i < Path.m_vPoints.size() && (float)(i - 1) < Reach; i++)
				{
					const vec2 A = Path.m_vPoints[i - 1], B = Path.m_vPoints[i];
					Head = mix(A, B, std::clamp(Reach - (float)(i - 1), 0.0f, 1.0f));
					if(distance(A, B) > 160.0f) continue;
					IGraphics::CLineItem Line(A.x, A.y, Head.x, Head.y);
					Graphics()->LinesDraw(&Line, 1);
				}
				if(Progress >= 1.0f && g_Config.m_NullGodModeVisualEnds && Path.m_End > 0)
				{
					Head = Path.m_vPoints.back();
					Graphics()->SetColor(Path.m_End == 1 ? ColorRGBA(1.0f, 0.3f, 0.3f, 0.7f * Fade * SceneFade) : ColorRGBA(1.0f, 0.75f, 0.3f, 0.6f * Fade * SceneFade));
					IGraphics::CLineItem Cross[] = {{Head.x - 3, Head.y - 3, Head.x + 3, Head.y + 3}, {Head.x - 3, Head.y + 3, Head.x + 3, Head.y - 3}};
					Graphics()->LinesDraw(Cross, 2);
				}
				else if(g_Config.m_NullGodModeVisualAnimation != 0 && Progress > 0.0f && Progress < 1.0f)
				{
					IGraphics::CLineItem Dot(Head.x - 1.5f, Head.y, Head.x + 1.5f, Head.y);
					Graphics()->LinesDraw(&Dot, 1);
				}
			}
		}
	Graphics()->LinesEnd();
}

void CGodMode::ConCaptureVisualScene(IConsole::IResult *, void *pUserData)
{
	auto *pThis = static_cast<CGodMode *>(pUserData);
	if(pThis->Client()->State() != IClient::STATE_ONLINE || pThis->m_vVisualFrames.empty())
	{
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "capture", "Enable rescue visuals and capture after a rescue calculation."); return;
	}
	pThis->m_SavedVisualScene = pThis->m_vVisualFrames.back();
	pThis->m_SavedVisualMapCrc = pThis->GameClient()->Map()->Crc();
	pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "capture", "Rescue calculation saved for a matching demo in this client session.");
}
void CGodMode::ConPlayVisualScene(IConsole::IResult *, void *pUserData)
{
	auto *pThis = static_cast<CGodMode *>(pUserData);
	if(pThis->Client()->State() != IClient::STATE_DEMOPLAYBACK || !pThis->HasVisualScene() ||
		pThis->GameClient()->Map()->Crc() != pThis->m_SavedVisualMapCrc)
	{
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "capture", "Open a demo of the captured run on the same map first."); return;
	}
	const auto *pInfo = pThis->DemoPlayer()->BaseInfo();
	const int Tick = pThis->m_SavedVisualScene.m_Tick;
	if(pInfo->m_LiveDemo || Tick < pInfo->m_FirstTick || Tick > pInfo->m_LastTick)
	{
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "capture", "Captured tick is unavailable in this demo; use the recording of the same run."); return;
	}
	const bool WasPaused = pInfo->m_Paused;
	pThis->DemoPlayer()->Pause();
	if(!pThis->DemoPlayer()->SetPos(Tick))
	{
		if(!WasPaused) pThis->DemoPlayer()->Unpause();
		return;
	}
	pThis->m_vSceneFrames = {pThis->m_SavedVisualScene};
	pThis->DemoPlayer()->Pause();
	pThis->m_vSceneFrames.front().m_Time = time_get_impl() / static_cast<double>(time_freq());
	pThis->m_VisualSceneWasPaused = WasPaused;
	pThis->m_VisualSceneActive = true;
	pThis->m_VisualScenePlayed = true;
}
void CGodMode::ConStopVisualScene(IConsole::IResult *, void *pUserData)
{
	auto *pThis = static_cast<CGodMode *>(pUserData);
	if(!pThis->m_VisualSceneActive) return;
	pThis->m_VisualSceneActive = false;
	pThis->m_vSceneFrames.clear();
	if(pThis->Client()->State() == IClient::STATE_DEMOPLAYBACK && !pThis->m_VisualSceneWasPaused) pThis->DemoPlayer()->Unpause();
}
