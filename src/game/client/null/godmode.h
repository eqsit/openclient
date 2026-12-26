// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_GODMODE_H
#define GAME_CLIENT_NULL_GODMODE_H

#include <base/vmath.h>

#include <engine/console.h>

#include <game/client/component.h>

#include "plan.h"
#include "sim.h"
#include "avoid_modes.h"
#include "legit_avoid.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

class CCharacter;
class CCharacterCore;

/**
 * Keeps the local tee alive by steering the input it sends.
 *
 * It works in two steps, and keeping them apart is the whole design.
 *
 * First, watch. What the player is holding is played forward against a copy of
 * the real world. That is not a guess about the future: the player is holding
 * those keys, so carrying them onward describes what actually happens if nobody
 * intervenes. It can therefore be carried a long way, and it is what gives
 * warning of a slow drag into freeze half a second before it lands. While that
 * survives, god mode does nothing at all and costs one rollout.
 *
 * Second, when it does not survive, take over and hold a spot. Every move the
 * tee can make - three directions, jump or not, no hook, the hook it has, or a
 * throw at each surface a ray actually reaches - is played out with the real
 * physics, and the one that best holds the ground the player was standing on
 * wins. Nothing is sampled. Nothing is weighted by a probability. The same
 * situation always produces the same answer.
 *
 * The spot is latched at the moment of taking over and does not move until the
 * player is safe again. That is what stops the shaking: a goal recomputed each
 * tick from the tee's current velocity is a goal being fed the controller's own
 * output, and it oscillates for the same reason any positive feedback loop does.
 *
 * Deviating from what the player is holding costs score, so among moves that all
 * work, the one closest to what they asked for wins, and control goes back the
 * moment their own input is survivable again.
 */
class CGodMode : public CComponent
{
	friend struct CNullGodModeTestAccess;
public:
	CNullAvoidModes m_AvoidModes;
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void OnRender() override;
	void OnConsoleInit() override;
	bool HasVisualScene() const { return m_SavedVisualScene.m_pPaths && !m_SavedVisualScene.m_pPaths->empty(); }

	/**
	 * Called from CControls::SnapInput() once the input for this tick is final,
	 * right before the client decides whether to send it.
	 */
	void OverrideInput(CNetObj_PlayerInput *pInput, int Dummy);
	// Called on a real weapon bind edge, even if it selects the same weapon.
	void ManualWeapon();
	bool FinalizeRescue(const CNetObj_PlayerInput &Input, int Slot);
	void FilterAutonomousJump(CNetObj_PlayerInput *pInput) const;

	/** Whether god mode is currently steering rather than watching. */
	bool NrxPvp() const;
	bool NrxDefenseEnabled() const;
	void ReleaseNrxHook();
	bool ProposeDefense(CNetObj_PlayerInput &Input, bool HookReserved);
	bool IsEngaged() const { return m_Engaged; }

	/**
	 * Whether god mode is actively driving the tee this tick - a plan it is executing, or a
	 * hook or a cut it is still committed to holding across the ticks it stands aside.
	 *
	 * The dummy has no keyboard to refresh its input, so its send buffer keeps whatever was
	 * put there last tick. While this is true that is exactly right: a rescue that throws a
	 * hook and leans into it presses the hook once and lets the held keys carry the lean, the
	 * way the steered tee's player would hold them - so the buffer must keep god mode's full
	 * output. While it is false god mode is only watching, and a walk key it pressed for a
	 * single dodge must not linger, so the caller rolls the buffer back to the player's held
	 * input. (See CGameClient::OnSnapInput for the dummy.)
	 */
	bool Intervening() const { return m_HasOutput || m_HookCommit > 0 || m_CutCommit > 0; }

	/**
	 * What it did on the current tick, in one lump, for the recording.
	 *
	 * Read-only and deliberately flat. Nothing here is a decision anybody else may
	 * take part in - the whole point of this class is that the survival decision has
	 * exactly one owner - so what leaves it is a description, after the fact, of what
	 * that owner did.
	 */
	class CReadout
	{
	public:
		bool m_Watching = false;
		bool m_Engaged = false;
		bool m_LetGo = false;
		bool m_Doomed = false;
		bool m_Blind = false;
		int m_Cut = 0;
		int m_Standby = 0;
		int m_Reason = 0;
		int m_React = 0;
		int m_WatchTicks = 0;
		bool m_WatchFatal = false;
		int m_HammerIn = -1;
		int m_RocketIn = -1;
		int m_AvoidRocketIn = -1;
		int m_Veto = 0;
	};

	// Movement alone is compatible with a boost simulated on that movement.
	bool ReservesInput() const
	{
		return Armed() && (m_RestoreWeapon >= 0 || m_Firing || m_PendingFireWeapon >= 0 ||
			m_HookCommit > 0 || (m_CutCommit > 0 && (m_CutKeys & CUT_HOOK)) ||
			(m_HasOutput && m_Output.m_Hook));
	}
	bool OwnsMovement() const { return Intervening() && Armed(); }
	bool VetoesDirection(int Direction) const
	{
		return m_HasVeto && !m_HasOutput && Armed() && m_aDirectionFatal[std::clamp(Direction, -1, 1) + 1];
	}
	bool VetoesHook() const { return m_HasVeto && !m_HasOutput && m_HookFatal && Armed(); }
	bool FinishMotion(int Step, const CNetObj_PlayerInput &Held, CNetObj_PlayerInput &Out);
	bool VetoesFire() const { return Armed() && m_HasVeto && !m_HasOutput && m_FireFatal; }
	int FinishSafetyTicks() const;
	CReadout Readout() const
	{
		CReadout Out;
		Out.m_Watching = m_Watching;
		Out.m_Engaged = m_Engaged;
		Out.m_LetGo = m_LetGo;
		Out.m_Doomed = m_Doomed;
		Out.m_Blind = m_Blind;
		Out.m_Cut = m_Cut;
		Out.m_Standby = (int)m_Standby;
		Out.m_Reason = (int)m_Reason;
		Out.m_React = m_React;
		Out.m_WatchTicks = m_Watch.m_Ticks;
		Out.m_WatchFatal = m_Watch.m_Fatal;
		Out.m_HammerIn = m_HammerIn;
		Out.m_RocketIn = m_RocketIn;
		Out.m_AvoidRocketIn = m_AvoidRocketIn;
		Out.m_Veto = (m_aDirectionFatal[0] ? 1 : 0) | (m_aDirectionFatal[1] ? 2 : 0) |
			     (m_aDirectionFatal[2] ? 4 : 0) | (m_JumpFatal ? 8 : 0) |
			     (m_HookFatal ? 16 : 0) | (m_FireFatal ? 32 : 0);
		return Out;
	}

private:
	// Whether this instance is switched on at all, and allowed to be.
	//
	// The one place the master toggle is read, so that the same class can protect the
	// tee the player is steering and the one they are not from a single body of code:
	// the main instance follows null_godmode, the dummy instance follows
	// null_godmode_dummy and additionally needs the dummy capability, since keeping a
	// second tee alive is sold on top of never-die. Every ClientId and input slot in
	// here is already chosen by m_IsForDummy, so this toggle is the only thing that had
	// to fork.
	bool Armed() const;

	/** Freeze refused outright for any dummy - it cannot free itself; otherwise as configured. */
	bool EffFailOnFreeze() const;
	/** A firm price on freeze for a dummy, so a plan prefers dry ground. */
	float EffFreezeCost() const;
	/** Knockback resistance as configured (gated on the Holding-your-ground feature). */
	int EffKnockback() const;
	int EffKnockbackGrip() const;
	/** Hook counter-positioning: on only for an Elite account that asked for it. */
	int EffHookCounter() const;

	/**
	 * The reaction threshold and watch horizon as this build should use them.
	 *
	 * Free never-die cannot be tuned (that is a paid feature) and is deliberately weaker
	 * than the paid one: it steps in later and sees less far ahead, so it saves less
	 * reliably - a taste, not the real thing. An account that holds the tuning gets the
	 * configured value it can actually change. Read through here so the nerf lives in one
	 * place instead of being sprinkled through the watch.
	 */
	int EffReact() const;
	int EffHorizon() const;

	/**
	 * Whether the deeper, wider crowd search is on AND paid for.
	 *
	 * A tuning of how HARD the search looks, so it rides on the same tier the rest of
	 * the tuning does: without it the setting is inert whatever a config file says.
	 */
	bool Deep() const;

	/**
	 * How far a rescue is played out, and how many continuations a chained search
	 * explores - both lifted while Deep() is on, so a rescue can see a multi-move
	 * escape out of a crowd that the shallow default never looks far enough to find.
	 * Deepening only how hard it looks, never how early or freely it acts, so the
	 * decision can only get better or stay the same.
	 */
	int EffPlanHorizon() const;
	int EffChain() const;

	/**
	 * What a rescue pays to throw a hook - the free nerf, as a price rather than a ban.
	 *
	 * The rope is the most powerful thing a rescue has: it decides where the tee ends up,
	 * and most of the hard gores saves are a hook out of a pit nothing else reaches. So
	 * it is the paid half - but taking it away entirely left free flailing and dying, so
	 * on free it is priced high instead: the rescue walks out wherever walking works and
	 * reaches for the rope last, still throwing when a throw is the only thing that lives.
	 * A taste, weaker where an early confident hook mattered, not helpless. Paid gets the
	 * configured price.
	 */
	float EffHookCost() const;

	// The hammer-threat mode to feed the sim: none when hammer dodging is off, else
	// the chosen mode - but "only who holds you" is a higher tier, so an account
	// without it is forced to "anyone with a hammer" no matter what the config says.
	int HammerThreatMode() const;

	// The rocket-threat mode to feed the sim for "avoid rockets": none when it is off,
	// else the chosen mode - but "only who holds you" is a higher tier, so an account
	// without it is forced to "anyone with a rocket" no matter what the config says.
	int AvoidRocketThreatMode() const;

	// The keys a cut can take away, as a set rather than a ladder, so that the
	// smallest one that works can be the one that is used.
	enum
	{
		CUT_HOOK = 1,
		CUT_JUMP = 2,
		CUT_DIRECTION = 4,
	};


	/**
	 * Does the actual work, off the input send path.
	 *
	 * CClient::SendInput() timestamps an input before asking the game for it and
	 * transmits it afterwards, so time spent inside OverrideInput() makes the
	 * packet late while the recorded timestamp says otherwise. The server's timing
	 * reply reads the gap as latency and the client compensates by raising the
	 * prediction margin, which is how a few milliseconds of searching turned into
	 * several times the normal prediction.
	 */
	void Think(bool Refresh = false);
	// A snapshot can change an already predicted tick before its decision is sent.
	struct CForecast
	{
		int m_Tick = -1;
		int m_Snap = -1;
		int m_Id = -1;
		int m_Slot = -1;
		vec2 m_Pos{};
		vec2 m_Vel{};
		vec2 m_HookPos{};
		int m_HookState = 0;
		int m_Hooked = -1;
		int m_Jumped = 0;
		bool Changed(const CCharacterCore &Core) const;
	};
	CForecast m_Forecast;
	int m_CorrectionTick = -1000;
	int m_RescueJumpTick = -1;
	int m_RescueHookTick = -1;
	bool m_EarlyRescue = false;
	bool RefreshNeeded(int Tick);
	bool TrackForecast(int Tick, int Slot, int Id, bool Refresh);
	bool LiveAvoid() const;
	void PrepareAutonomousJump();
	static bool JumpCutSurvives(CNullSim &Sim, CNetObj_PlayerInput Input);
	bool m_aAutonomousJumpCut[3][2] = {};
	int m_AutonomousJumpTick = -1;
	bool m_AutonomousPlanSafe = false;
	int m_AutonomousJumpAimX = 0;
	int m_AutonomousJumpAimY = 0;
	void SyncAvoidMode();
	CNullLegitAvoid m_LegitAvoid;
	unsigned m_AvoidRevision = 0;

	/**
	 * How close trouble has to be before god mode steps in, for this tick.
	 *
	 * A tick is a fixed amount of time and not a fixed amount of room. Fifteen
	 * ticks of warning is a comfortable margin at walking pace and nothing at all
	 * on the end of somebody's hook, so the threshold is moved by the things that
	 * decide how much room a tick is worth: how fast the tee is going, how hard
	 * something just hit it, and whether somebody has hold of it. All three are
	 * read off the world - the velocity it has, the step in that velocity since the
	 * last tick, and whose rope is attached - so none of them is a guess about what
	 * is coming.
	 *
	 * The third had to be added because the first two cannot see a drag. A hook
	 * pulls steadily, so there is no step to notice, and the speed it builds only
	 * arrives after the drag has been going a while - which meant the situation
	 * with the least control in it moved the threshold by nothing at all.
	 */
	int ReactThreshold() const;

	/**
	 * Adds the moves that fire something to whatever the planner already has.
	 *
	 * Only ever what the tee is really carrying, and only when firing is switched
	 * on at all. Nothing here decides that a shot is a good idea - that is settled
	 * by playing every one of them out alongside every move that fires nothing,
	 * and letting them compete on the same scale.
	 *
	 * AllowSwitch opens the auto-weapon door: with it set (and the feature on), a
	 * weapon that is not in hand may be planned with, switching to it first. It is set
	 * only on the survival path - the opportunistic holds do not fire at all, so a
	 * switch offered to them would be a plan whose shot never comes and whose movement
	 * was scored as though it did.
	 */
	void AddWeaponMoves(vec2 Pos, int ActiveWeapon, bool CanJump, const vec2 *pHammerTarget, bool AllowSwitch = false);

	/**
	 * Last resort when freeze is unavoidable: fire the laser in hand at a wall so it bounces
	 * back and unfreezes us.
	 *
	 * A different mechanic from every other rescue here. The rest AVOID freeze - they move the
	 * tee clear, or blast it clear. This accepts the freeze and cuts it short: the laser, after
	 * at least one bounce, can strike its own owner (the server's rule, see laser.cpp), and a
	 * strike unfreezes. So a shot aimed at the right wall returns a handful of ticks later and
	 * wakes the tee where it drifted to, instead of leaving it sat frozen for the full timer.
	 *
	 * Only reached once the ordinary search AND the grenade have both failed - "grenade first,
	 * laser last". Only with the laser already in hand and off cooldown. Candidate aim
	 * directions are cast at nearby walls and each is PLAYED OUT with the real physics; the one
	 * where the tee ends alive and awake wins, and if none does nothing is fired. On success it
	 * sets m_Output/m_PendingFireWeapon and returns true.
	 */
	bool TryLaserWake(const CNetObj_PlayerInput &Held, vec2 Pos, int ActiveWeapon);

	/**
	 * Works out which way the tee must not be allowed to walk from where it is.
	 *
	 * There is a gap between deciding and sending that only shows up when keys are
	 * being tapped rather than held. Think() reads the keyboard during rendering
	 * and CControls::SnapInput() reads it again when it builds the input, so an
	 * input can go out that was never the one god mode looked at. Hold a key and
	 * the two agree every time; tap it and they disagree constantly, which is
	 * exactly how somebody standing beside freeze can walk into it a nudge at a
	 * time while god mode reports everything fine.
	 *
	 * It cannot be closed by deciding later - work done on the send path is what
	 * inflates the prediction margin, which is why the decision lives here in the
	 * first place. So the answer is made independent of which way the key happened
	 * to be flickering: each of the three directions is played out for a few ticks,
	 * and the ones that end in freeze or a kill tile are marked. That is a fact
	 * about the ground the tee is standing on rather than a guess about what will
	 * be pressed, and sending it as a table means applying it later costs a lookup.
	 *
	 * Returns whether any direction at all was fatal.
	 */
	/**
	 * Brings the ground god mode will defend up to date.
	 *
	 * Its own function because it has to happen before anything can consume the
	 * tick. It used to sit after the opportunistic paths, each of which returns on
	 * success - so on every tick one of them acted the anchor went stale, and the
	 * rescue that eventually ran steered towards a spot the tee had long since left.
	 */
	void UpdateAnchor(vec2 Pos, bool OnBrink, bool Pushed);

	// AllowDoom: run the walk-into-a-dead-end probe (the expensive, NearFreeze-gated part). Only the
	// calm path wants it - on the engaged path the search is steering and OverrideInput ignores the
	// table whenever a plan produced output, so the probe's extra rollouts there are wasted work.
	bool BuildVeto(const CNetObj_PlayerInput &Held, bool FailOnFreeze, bool AllowDoom = true);

	/**
	 * Which way the dummy should let its held ground drift, or 0 to keep it.
	 *
	 * Only the dummy calls this, and only because it has no keys of its own. The anchor
	 * is moved by the direction the player holds (so a human walks their held spot along
	 * with them); the dummy holds nothing, so its anchor would latch on the first ground
	 * it took and sit there for good - which is the whole of "it grabs a spot and gets
	 * stuck". It is not defending a chosen station, it only has to stay alive, so it is
	 * allowed to relocate toward whichever side lasts longer against the real world.
	 * Standing still is the baseline and wins ties, so a comfortable spot is held and
	 * only a boxed-in one is left. It moves the preference, never forces a step: the
	 * search still owns survival and will refuse a drift that walks into anything.
	 */
	int DummyDrift(const CNetObj_PlayerInput &Held, bool FailOnFreeze);

	/**
	 * Gets above somebody who is walking a grenade at us, while we are in the air.
	 *
	 * Its own manoeuvre rather than part of the hammer dodge, and the split is the
	 * point rather than tidiness.
	 *
	 * A swing and a blast are both instant and both answered by not being where
	 * they land, which makes them look like one problem. They are not. The hammer
	 * dodge's default is "only somebody whose rope is in me", which is exactly right
	 * for a swing - the rope is how a swing is lined up - and simply false for a
	 * grenade, since nobody needs a rope to throw one. Read through that setting,
	 * the whole of this case was uncovered for anyone on the default.
	 *
	 * And the answers differ. Getting out of a swing means leaving a circle, in any
	 * direction. An explosion throws you along the line out from its centre, so
	 * where you are decides what it does rather than how much you take: beside it,
	 * you go sideways into the room; below it, into the floor; above it, upward,
	 * which is usually the one direction with nothing in it. Escaping a blast as if
	 * it were a circle sends the tee sideways, which is the worst hemisphere of the
	 * three.
	 *
	 * Only while airborne, because from a floor there is no getting above anybody
	 * and trying means jumping into it.
	 */
	bool DodgeRocket(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
		const CNullGoal &Goal, bool Idle);

	/**
	 * Whether letting the player have this tick still leaves something that saves
	 * them on the next one.
	 *
	 * A move is not its ending. Threading a gap is a hook thrown halfway through
	 * and something else after that, and carrying the keys currently held all the
	 * way to the end of the window describes none of it - it describes the player
	 * giving up partway and riding it into the wall. Stepping in because that
	 * ending looks bad takes the attempt away before it has been made.
	 *
	 * What is worth knowing is not whether the input ends badly. It is whether it
	 * is still recoverable, and that is not a matter of opinion or of a threshold
	 * somebody picked: play their ticks, then ask the same search that would rescue
	 * the tee whether it could still do so from there.
	 *
	 * Their ticks, plural, and that is the correction the recordings forced. Asked
	 * one tick ahead it answers yes until the last moment a rescue exists, and a
	 * rescue begun on that tick has no margin - only the first tick of a plan is
	 * ever sent, so a rescue is a sequence, and a sequence started with two ticks
	 * left has nowhere to absorb anything going wrong. Every death recorded so far
	 * ran the deferral down to two or three and then began steering into a wall it
	 * could no longer avoid. Existing is not the same as being reachable in time.
	 *
	 * Only advances the working world. Rewind still starts at the same snapshot.
	 */
	bool RescuableAfter(const CNetObj_PlayerInput &Held, const CNullGoal &Goal, bool FailOnFreeze,
		int Grace, const CNetObj_PlayerInput *pFirst = nullptr);

	/**
	 * The goal a rescue would be judged against, kept so the opportunistic paths can
	 * ask the survival side's own question rather than their own.
	 *
	 * Theirs is deliberately stricter - freeze refused, only additive mid-fight, a
	 * price on somebody's blast - and asking "could a rescue still save me" with that
	 * in hand would answer about a rescue nobody would ever perform.
	 */
	CNullGoal m_RescueGoal;

	/**
	 * Whether simply letting go is still enough to live.
	 *
	 * A hook thrown somewhere has a stretch over which it is safe, and the end of
	 * that stretch is not a matter of judgement: it is the last tick from which
	 * releasing it, and doing nothing else at all, still ends well. Cut it there
	 * and nothing further is needed - the tee is no longer going anywhere fatal,
	 * which is the entire point. Cut it later and a rescue has to be invented to
	 * undo what the extra ticks did.
	 *
	 * This is checked before any search, and it deserves a far longer look than a
	 * plan does. The reason plans cannot be judged over long windows is that they
	 * are fictions - one input held while the tee pretends to stop playing. This
	 * is not a fiction. Releasing and coasting is a complete and literal account
	 * of what happens next, for as long as the release is kept up, and god mode is
	 * the one keeping it up.
	 *
	 * It answers what, never when. Deciding when to fire from whether a cut would
	 * still work next tick made the cut the gate on everything below it: releasing
	 * the keys is a move the search already owns, so a cut stops being enough
	 * strictly before every rescue does, and its schedule therefore always came
	 * first. The search underneath was unreachable in practice and god mode was a
	 * thing that let go of keys. The moment is the last-moment test's to pick; this
	 * only says what the smallest sufficient release is once it has been picked.
	 */
	int FindMinimalCut(const CNetObj_PlayerInput &Held, bool FailOnFreeze);

	/**
	 * How far a cut has to work for, once it has already been decided that
	 * something must be done.
	 *
	 * Held to the watch window, the cut was the one answer measured against a
	 * standard nothing else had to meet. A rescue is judged over the plan horizon
	 * and coasted past its own ending; a cut was asked to carry the tee through
	 * four times that. So in exactly the places a release is the right answer -
	 * tight ones, where doing nothing for the better part of a second ends badly
	 * whatever you do - no cut could ever be found, and the search underneath
	 * answered with a manoeuvre instead. That is the whole of "the cuts are not
	 * perfect, or something is stopping them": they were perfect and they were
	 * being marked against a harder paper.
	 *
	 * The long look still belongs to the hook's own schedule, which is a different
	 * question - not "is releasing enough" but "has the moment to release arrived" -
	 * and answering that needs to see the far end of the stretch.
	 */
	int CutWindow() const;

	/** Whether letting go of exactly these keys, and doing nothing else, survives. */
	bool CutSurvives(const CNetObj_PlayerInput &Held, int Cut, bool FailOnFreeze, bool StepFirst, bool Strict, int Ticks);

	/** The player's input with the cut keys taken out of it. */
	static CNetObj_PlayerInput ApplyCut(const CNetObj_PlayerInput &Held, int Cut);
	void ApplyPendingCut(const CNetObj_PlayerInput &Player, CNetObj_PlayerInput *pHeld);
	bool CanDelayMinimalHookCut(const CNetObj_PlayerInput &Held, int Cut, bool FailOnFreeze, bool Pushed);

	CNullSim m_Sim;
	CNullPlanner m_Planner;

	/**
	 * Where a tick's work went.
	 *
	 * Counted in character ticks advanced rather than in time, because time
	 * measures the machine and this has to measure the code. A phase is bracketed
	 * at the one place it is called from, never inside a function that another
	 * phase also calls, so the numbers add up to the total instead of overlapping.
	 */
	enum
	{
		PHASE_WATCH = 0,
		PHASE_VETO,
		PHASE_CUT,
		PHASE_DEFER,
		PHASE_SEARCH,
		NUM_PHASES,
	};
	int m_aPhaseSteps[NUM_PHASES] = {};
	int64_t m_PhaseMark = 0;
	void PhaseBegin() { m_PhaseMark = m_Sim.Steps(); }
	void PhaseEnd(int Phase) { m_aPhaseSteps[Phase] += (int)(m_Sim.Steps() - m_PhaseMark); }

	// The cost of the last decision, and the worst of the last second. See the
	// note at the call to Think() for why microseconds here are prediction there.
	int m_ThinkUs = 0;
	int m_ThinkSteps = 0;
	int m_ThinkCopies = 0;
	int m_PeakUs = 0;
	int m_PeakSteps = 0;
	int m_PeakBucketUs = 0;
	int m_PeakBucketSteps = 0;
	int m_PeakBucketTick = 0;

	CNetObj_PlayerInput m_Output;
	bool m_HasOutput = false;
	int m_LastThinkTick = -1;
	int m_NrxDefenseSlot = -1;
	int m_NrxDefenseClient = -1;
	bool m_NrxShotThreat = false;
	CNetObj_PlayerInput m_NrxShotInput{};
	bool m_WasHandsOff = false;
	int m_HandsOffSlot = -1;

	// What was sent on the previous tick, and whether there was one. Used only to
	// break ties in favour of carrying on, so that two plans scoring within
	// rounding of each other cannot swap places every tick.
	CNetObj_PlayerInput m_Last;
	bool m_HasLast = false;

	/**
	 * The weapon the plan wants fired on the input that has not gone out yet, or
	 * -1.
	 *
	 * Firing cannot be carried in m_Output. m_Fire is a running counter owned by
	 * the client, and the server reads changes to it, so a value written here
	 * would be undone by the next input the client builds and read as a second
	 * shot. The decision travels as "step the counter once", and it is consumed by
	 * the input that actually carries it out.
	 */
	int m_PendingFireWeapon = -1;
	int m_AnswerTarget = -1;
	bool CanAnswerRocket(const CNetObj_PlayerInput &Input, int Weapon, int Target);

	/**
	 * The weapon to switch back to after an auto-weapon rescue, or -1 for none.
	 *
	 * When a rescue fires a weapon the player was not holding, the weapon the player HAD
	 * is remembered here; once the danger is past, the wanted-weapon field is nudged back
	 * to it so the tee ends up holding what its player was holding, not the rescue's pick.
	 * Only the wanted-weapon field is touched, so it never interferes with the movement or
	 * fire the rest of OverrideInput decides. Cleared when the swap lands or the player
	 * chooses a weapon themselves.
	 */
	int m_RestoreWeapon = -1;
	int m_AutoWanted = 0;
	int m_RestoreTick = -1;

	// Whether the plan that won actually fires, for the readout only. The pending
	// weapon is cleared the instant the shot goes out, so showing that instead
	// would show nothing - which is exactly how "armed" came to be displayed for
	// having merely considered a weapon.
	bool m_Firing = false;

	// Whether this tick's intervention was nothing more than letting go, for the
	// readout. Worth distinguishing: a release and a manoeuvre look the same from
	// outside and mean very different things about how close the trouble was.
	bool m_LetGo = false;
	// Which keys the cut took, for the readout. Seeing that it took only the jump
	// when it could have taken everything is most of knowing whether it is working.
	int m_Cut = 0;

	// The velocity last tick, and the size of the step from it to this one.
	// Something acting on the tee - a hammer, a blast, a hook catching - is one
	// large step in a single tick, and it is the difference between being flung
	// and drifting.
	vec2 m_LastVel = vec2(0.0f, 0.0f);
	int m_LastVelTick = -1;
	float m_Shock = 0.0f;

	/**
	 * Why god mode is steering, when it is.
	 *
	 * Two different jobs, and the difference decides what it is allowed to do.
	 * Saving a life may take anything, because staying alive was never in the same
	 * competition as anybody's keys. Refusing to be shoved may take nothing: a tee
	 * that keeps its footing and loses the grip on the person it was fighting has
	 * not been helped, and that is the whole complaint about a bot in a duel.
	 */
	enum EReason
	{
		REASON_NONE = 0,
		REASON_SURVIVAL,
		/** Standing still, hands off, and something is moving us anyway. */
		REASON_KNOCKBACK_IDLE,
		/** Playing, and something other than us is moving us. */
		REASON_KNOCKBACK_ACTIVE,
		/** Standing where somebody can reach us with a hammer. */
		REASON_HAMMER,
		/** Airborne with somebody walking a grenade at us, getting above them. */
		REASON_ROCKET,
		/** Standing inside the reach of somebody holding a rocket. */
		REASON_AVOID_ROCKET,
	};
	EReason m_Reason = REASON_NONE;

	/** Whether the last engagement was one of the knockback ones, for the readout. */
	bool Knockback() const { return m_Reason == REASON_KNOCKBACK_IDLE || m_Reason == REASON_KNOCKBACK_ACTIVE; }
	bool Dodging() const { return m_Reason == REASON_HAMMER || m_Reason == REASON_ROCKET || m_Reason == REASON_AVOID_ROCKET; }

	/**
	 * Whether one of the shells in the air is ours, this tick or the last one.
	 *
	 * Our own blast is not a knockback. It is the plan working - the one manoeuvre
	 * that was deliberate - and anti-knockback that cannot tell the difference
	 * spends its time undoing it. Not a guess and not a timer: the projectile
	 * carries its owner, and the tick after it stops existing is the tick its blast
	 * lands.
	 */
	bool m_OwnShell = false;
	int m_OwnShellTick = -1000;

	/**
	 * The last tick something moved us that we did not ask for.
	 *
	 * A rope is continuous and a blow is not. A hammer is one large step in
	 * velocity and then it is over - by the next tick the shock is back in the
	 * noise - so a trigger that reads the shove itself is true for exactly one
	 * tick, and one tick of resisting is indistinguishable from none. What lasts is
	 * not the shove, it is the tee being off its ground, and that is what has to be
	 * answered until it is no longer true.
	 */
	int m_ShoveTick = -1000;

	/**
	 * Whether the last step in our velocity was ours, and whether it gained speed.
	 *
	 * A large step is not the same thing as being shoved, and treating it as one is
	 * what made this fire on a plain jump. Two things separate them and both are
	 * measurements:
	 *
	 * A jump is an impulse of thirteen units in one tick against a threshold of six,
	 * so the jump key alone reads as an assault. Our own rope and our own shell are
	 * the same story. m_Jumped changes on the tick a jump is performed, so it says
	 * one happened whoever asked for it.
	 *
	 * And landing, hitting a wall, or walking into somebody are steps just as large
	 * that take speed AWAY. Being stopped is not being moved, and anti-knockback is
	 * about being moved.
	 */
	bool m_OurDoing = false;
	bool m_SpeedUp = false;
	int m_LastJumped = 0;
	int m_LastJumpedTick = -1000;

	/** Whether that shove is still being answered. Freezes the anchor while it is. */
	bool m_Resisting = false;

	/**
	 * What refusing to be shoved did this tick, and when it did nothing, which gate
	 * stopped it.
	 *
	 * Written down rather than reasoned about, because reasoning about it has now
	 * been wrong three times in a row. There are five separate ways for this to do
	 * nothing and from the seat all five look identical - the tee gets hit and stays
	 * hit - so a report that only says "it did not work" cannot distinguish a
	 * trigger that never armed from a search that found no answer, and those need
	 * opposite fixes.
	 */
	enum EKnockWhy
	{
		KNOCKWHY_OFF = 0, // switched off, or the mode does not cover this
		KNOCKWHY_QUIET, // nothing measurably moved us
		KNOCKWHY_HOME, // on our ground, with nothing carrying us off it
		KNOCKWHY_BUSY, // the survival path had the tick
		KNOCKWHY_NOPLAN, // nothing on offer both survives and ends somewhere safe
		KNOCKWHY_ACTING, // it steered
	};
	EKnockWhy m_KnockWhy = KNOCKWHY_OFF;

	/** How far off our ground we are and how fast we are still leaving, for the readout. */
	float m_KnockOffset = 0.0f;
	float m_KnockOutward = 0.0f;

	// Whether somebody's hook is attached to us, and how many other tees the
	// simulation is actually carrying.
	//
	// The first is what moves the reaction point while being dragged - a drag has
	// no velocity step to notice, so nothing else in here can see it. The second is
	// for the recording: three rounds of "it does nothing when a player grabs me"
	// could not be settled from the outside because nothing written down said
	// whether a player was in the simulation at all.
	bool m_Hooked = false;
	// Where the puller is, captured the same tick m_Hooked is - before any rollout moves
	// the working world - so the hook counter reads the present, not a lookahead. Only
	// meaningful while m_Hooked.
	vec2 m_HookerPos = vec2(0.0f, 0.0f);
	// Which side of the puller we chose to hold, and whose rope decided it. Latched at the
	// start of a hold from where they first grabbed us (above -> we live below them, and
	// vice versa) and kept for the whole hold, even if they later swing to the other side.
	// A new grab, or a different puller, decides afresh. m_HookerId is -1 when free.
	bool m_HookCounterLatched = false;
	bool m_HookCounterBelow = false;
	int m_HookerId = -1;
	int m_Adversaries = 0;

	// Whether god mode got as far as looking at the situation this tick. Separate
	// from being engaged, so the readout can tell "watching, nothing wrong" apart
	// from "not running at all" - which from the outside look identical.
	bool m_Watching = false;

	/**
	 * Why nothing was done this tick.
	 *
	 * There are three ways for god mode to stand aside and from outside they are
	 * indistinguishable - the tee just keeps going. They mean completely different
	 * things, though: nothing is wrong, versus something is wrong and the cheap
	 * answer still has time, versus something is wrong and the search says it is
	 * still recoverable. Diagnosing a quiet god mode without knowing which of the
	 * three it is means guessing, and a wrong guess here costs a run to find out.
	 */
	enum EStandby
	{
		STANDBY_ACTING = 0,
		STANDBY_CALM, // the held input survives past the threshold
		STANDBY_DEFER_RESCUE, // the search can still save us a tick from now
	};
	EStandby m_Standby = STANDBY_CALM;

	/**
	 * Whether the world can predict the thing god mode is mostly looking for.
	 *
	 * Freeze is invisible to a simulation whose world config has it switched off,
	 * and on a server that does not support DDRace tile prediction it is invisible
	 * whatever the client asks for. Either way every rollout survives, god mode
	 * reports calm forever, and it looks precisely like a broken feature.
	 */
	bool m_Blind = false;

	/**
	 * The last few seconds of decisions, kept so a death can be read afterwards.
	 *
	 * The readout above answers "what is it doing" and cannot answer "what did it
	 * do". A death takes one tick and the ticks that explain it are the twenty
	 * before, at fifty a second, in a fight - nobody has ever caught that by eye,
	 * and every attempt to guess at it from a description has cost a round of
	 * changes aimed at the wrong mechanism.
	 *
	 * So the decision is recorded rather than described. When the tee freezes or
	 * dies the buffer goes to the console, and what comes out is the exact sequence
	 * of thresholds, choices and keys that led there. It costs one small struct per
	 * tick and nothing at all when nothing goes wrong.
	 */
	enum
	{
		TRACE_LENGTH = 100,
	};

	class CTrace
	{
	public:
		int m_Tick = 0;
		EStandby m_Standby = STANDBY_ACTING;
		bool m_HasOutput = false;
		bool m_LetGo = false;
		bool m_Doomed = false;
		bool m_Urgent = false;
		bool m_Frozen = false;
		bool m_Holding = false;
		int m_PlanTick = 0;
		int m_Cut = 0;
		int m_Watch = 0;
		int m_React = 0;
		int m_Direction = 0;
		bool m_Jump = false;
		bool m_Hook = false;
		// And what the player was holding, which the keys above only show on the
		// ticks god mode sent something. On every other tick theirs is what went
		// out, so without it the record has a hole exactly where the question
		// "what were they doing" is being asked.
		int m_PlayerDirection = 0;
		bool m_PlayerJump = false;
		bool m_PlayerHook = false;
		int m_Veto = 0;
		int m_HookCommit = 0;
		int m_CutCommit = 0;
		int m_Moves = 0;
		// What the tee was carrying, whether it could have fired it, how many of
		// the moves on offer used it, and whether one of them won. Without these
		// the record cannot answer the simplest question there is about a death
		// with a weapon in hand - was it ever on the table.
		int m_Weapon = -1;
		bool m_CanFire = false;
		int m_WeaponMoves = 0;
		bool m_Fired = false;
		bool m_Corrected = false;
		bool m_Early = false;
		int m_InputTick = -1;
		int m_InputKeys = 0;
		float m_Speed = 0.0f;
		float m_Shock = 0.0f;
		// Who else was in the simulation, and whether one of them had hold of us.
		// Without these a recording cannot answer the first question anybody asks
		// about a death involving another player: was that player being accounted
		// for at all, or had the prune already thrown them away.
		int m_Adversaries = 0;
		int m_Adversarial = 0;
		EReason m_Reason = REASON_NONE;
		EKnockWhy m_KnockWhy = KNOCKWHY_OFF;
		int m_HammerIn = -1;
		int m_RocketIn = -1;
		int m_AvoidRocketIn = -1;
		bool m_Hooked = false;
		vec2 m_Pos = vec2(0.0f, 0.0f);
		vec2 m_Hold = vec2(0.0f, 0.0f);
		// What the tick cost. Here rather than only on screen because these are
		// the numbers that move the prediction margin, and a number that can only
		// be read live is a number that changes fifty times a second while you
		// look at it.
		int m_Us = 0;
		int m_Steps = 0;
		int m_Copies = 0;
		int m_aPhase[NUM_PHASES] = {};
		// The client's own prediction figure at the same moment, so the cost and
		// the thing it is suspected of causing sit on one line and the claim can
		// be checked instead of argued about.
		int m_Pred = 0;
		int m_Ping = 0;
	};

	CTrace m_aTrace[TRACE_LENGTH];
	int m_TraceHead = 0;
	int m_TraceCount = 0;

	// What the tee was last tick, so the moment it stops being that can be caught.
	// Carried from Think to Record, which runs after it and has no character to
	// ask any more.
	int m_TraceWeapon = -1;
	bool m_TraceCanFire = false;

	bool m_WasFrozen = false;
	bool m_WasAlive = false;
	int m_LastDumpTick = -1000;
	int m_LastSlowDumpTick = -1000;

	// How much of the manoeuvre that won is still to be played, and where in it
	// the tee is. See CNullPlanner::PlanTicks().
	int m_PlanTick = 0;
	int m_PlanLen = 0;
	bool m_Holding = false;

	/**
	 * Steers to keep the ground the player is standing on, when something else is
	 * taking it away and nothing is dying.
	 *
	 * The survival path answers "am I about to die"; this answers "am I being
	 * moved", and they are not the same question. Somebody hooking a tee off a
	 * ledge and hammering it across the room never trips the first one until the
	 * very end - the tee is alive the whole way - so from the seat it looks like
	 * god mode watching somebody take you apart.
	 *
	 * Both halves of the trigger are measurements: their rope is in us, or our
	 * velocity took a step no key can produce. Neither is an opinion about what
	 * anybody meant.
	 *
	 * It is allowed to fail. If nothing survives and ends somewhere the tee can
	 * carry on from, it stands aside and the tick is the player's - because unlike
	 * the survival path it is not choosing between bad answers, it is deciding
	 * whether an answer is worth taking somebody's tick for at all.
	 *
	 * Returns whether it produced an output.
	 */
	bool ResistKnockback(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
		const CNullGoal &Goal, bool Idle);

	/**
	 * Steers out of somebody's hammer reach, when nothing is dying.
	 *
	 * Pricing the reach was necessary and not sufficient, and the gap is the same
	 * one refusing to be shoved had: a price is only ever read while a search is
	 * running, and the search only runs when the survival path has decided to take
	 * the tee. Standing next to somebody with a hammer is not fatal, so the watch
	 * says calm, nothing is searched, and the price is never consulted at all. What
	 * the price does on its own is nudge a rescue that was happening anyway; what it
	 * cannot do is start one.
	 *
	 * So the region needs its own reason to act, exactly as displacement does, and
	 * on the same terms: it only ever uses ticks the survival path has handed back,
	 * it only accepts an answer that survives and ends somewhere safe, and mid-fight
	 * it may only add to the player's input and never take from it. A tee that
	 * stays out of hammer range and loses the duel has not been helped either.
	 */
	bool DodgeHammer(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
		const CNullGoal &Goal, bool Idle);

	/**
	 * Steers out of the reach of anyone holding a rocket, when nothing is dying.
	 *
	 * The rocket twin of DodgeHammer and the same manoeuvre in every respect - it
	 * only ever uses ticks the survival path handed back, only accepts an answer that
	 * survives and ends safe, and mid-fight may only add to the player's input. The
	 * one difference is which list it reads: a rocket in hand instead of a hammer.
	 */
	bool DodgeAvoidRocket(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Held,
		const CNullGoal &Goal, bool Idle);

	/** The shared tail of both: run the search, accept only a top-tier answer. */
	bool TakeOpportunity(const CNetObj_PlayerInput &Held, const CNullGoal &Goal, EReason Reason,
		bool AllowWeapons = false);

	/**
	 * Plays the shells in the air forward and remembers where they go.
	 *
	 * The same rollout everything else here is made of, so what is drawn is what
	 * the physics does - bounces, gravity and all - rather than a line along the
	 * direction of travel. Only run while there is something in the air, so it
	 * costs nothing on a normal tick.
	 */
	void TraceShots(const CNetObj_PlayerInput &Held);
	void DrawShots() const;

	/**
	 * Draws the reach of everybody who could hammer us, faintly.
	 *
	 * Minimal on purpose. It is not a decoration and not a threat display - it is
	 * the one line that makes the scoring legible, because a tee refusing to go
	 * somewhere for no visible reason is indistinguishable from a tee behaving
	 * badly. With the circle drawn, "it will not walk in there" reads as the feature
	 * working.
	 */
	void DrawHammerReach() const;

	/** The rocket twin of DrawHammerReach: the faint ring at each rocket holder's
	 * reach, so refusing to walk in there reads as the feature working. */
	void DrawAvoidRocketReach() const;

	// Who can reach us and how far, kept from the decision so the drawing does not
	// have to work any of it out again.
	int m_aHammerThreats[MAX_CLIENTS] = {};

	/** Each one's own reach, because a hammer and a blast are answered at
	 * different distances and one ring drawn at the larger of them is a picture
	 * that is wrong about the thing it exists to show. */
	float m_aHammerReach[MAX_CLIENTS] = {};
	int m_NumHammerThreats = 0;
	int m_NumRocketThreats = 0;

	/**
	 * Whether a blast here could actually hurt: somebody with a grenade is close,
	 * and there is freeze or a kill tile near enough for a shove to reach one.
	 *
	 * Settled once a tick and read everywhere, because it is one question. An
	 * explosion is a shove; what makes it lethal is what it shoves you into.
	 */
	bool m_RocketDanger = false;
	float m_HammerReach = 0.0f;

	/**
	 * How many ticks of the input going out until it walks into somebody's swing,
	 * or -1 for not inside the look.
	 *
	 * The counterpart of the watch window, and it exists for the same reason that
	 * one does. Freeze is not answered by noticing you are frozen; it is answered
	 * because the held input is played forward and stops AT the tile, so the margin
	 * counts down while the tee is still walking. Asking only whether the tee is
	 * standing in a hammer reach is the equivalent of asking whether it is already
	 * frozen - true, and one tick too late for a weapon that lands instantly.
	 */
	int m_HammerIn = -1;

	/** Ticks until the input going out walks us into somebody's blast, or -1. */
	int m_RocketIn = -1;

	// The "avoid rockets" twins of the hammer members above: who is holding a rocket
	// and how far each reaches, kept from the decision so the ring can be drawn
	// without working any of it out again.
	int m_aAvoidRocketThreats[MAX_CLIENTS] = {};
	float m_aAvoidRocketReach[MAX_CLIENTS] = {};
	int m_NumAvoidRocketThreats = 0;
	float m_AvoidRocketReach = 0.0f;

	/** Ticks until the input going out walks us into a rocket holder's reach, or -1. */
	int m_AvoidRocketIn = -1;

	/** One shell's flight, and where it went off. */
	class CShotPath
	{
	public:
		int m_Id = -1;
		bool m_Ours = false;
		bool m_Burst = false;
		int m_Weapon = -1;
		std::vector<vec2> m_vPoints;
	};
	std::vector<CShotPath> m_vShotPaths;

	/** Appends this tick's decision to the ring. */
	void Record(const CNetObj_PlayerInput &Player);

	/** Writes the ring to the console, oldest first. */
	void DumpTrace(const char *pWhy);

	/**
	 * Throws the black box away, on request.
	 *
	 * It is appended to rather than overwritten so that several deaths can be
	 * compared, which is the right default and also means it only ever grows - and
	 * what makes it worth reading is that the deaths in it are the ones being
	 * argued about right now. A file with three weeks of unrelated freezes in front
	 * of them is a file nobody opens. Emptying it before a run is how a recording
	 * gets to be about that run.
	 *
	 * Also clears the ring in memory, because leaving it would write the ticks
	 * either side of the deletion into the fresh file and the first record would be
	 * half old.
	 */
	static void ConDeleteBlackBox(IConsole::IResult *pResult, void *pUserData);

	// Whether god mode is currently engaged with a problem, and the spot it is
	// holding while it is.
	bool m_Engaged = false;
	vec2 m_Hold = vec2(0.0f, 0.0f);

	/**
	 * Whether the spot above means anything yet.
	 *
	 * It is only ever written on the ticks god mode stands aside, so until one of
	 * those has happened it is the origin - the top-left corner of the map - and on
	 * the next map it is wherever the tee was standing on the last one. Neither is
	 * a place. Take over on the first tick, which is exactly what happens when the
	 * mode is switched on while already in trouble or when a round starts somewhere
	 * awkward, and the search is handed a goal thousands of units away and asked to
	 * weigh every move against reaching it. Everything else in the cost function
	 * disappears next to that, so the tee flings itself at the corner of the world.
	 *
	 * Harmless while the anchor was worth a twelfth of fly mode's marker, which is
	 * probably why it survived this long. It is not harmless now.
	 */
	bool m_HasHold = false;

	/**
	 * A hook a rescue threw, and how many ticks of it are still owed.
	 *
	 * Only the first tick of a plan is ever sent, and for nearly everything a move
	 * is made of that costs nothing: the next tick gets its own plan and a
	 * direction can simply be pressed again. A hook is not like that. Sending the
	 * first tick of "hook for six ticks" and then standing aside is not a shorter
	 * version of that plan - the hook is released before it has pulled, so the tee
	 * pays for having thrown it and collects none of the benefit.
	 *
	 * What that produced was a limit cycle, and a vicious one. Trouble comes close,
	 * god mode takes one tick and throws a hook; the throw moves the tee far enough
	 * that the next tick is deferred; deferring sends the player's keys, which do
	 * not include a hook, so it lets go; the tee falls back and trouble is close
	 * again. Up, down, up, down, with the tee gaining speed it never chose each
	 * time round, until there is nothing left to save. Every individual decision in
	 * that loop is correct and the loop kills you.
	 *
	 * So the hook outlives the tick that threw it. While ticks are owed it is added
	 * to what the player is holding *before* anything is judged, which is the whole
	 * point: the watch, the cut and the last-moment test all have to be asked about
	 * the input that will really go out, or they are answering about a tee that
	 * does not exist.
	 */
	/**
	 * A release that outlives the tick it was decided on, and the keys it takes.
	 *
	 * Cutting is one tick of work against a key the player is still holding down,
	 * so on the next tick their key is back and nothing has changed except that a
	 * tick was spent. The recordings show what that becomes: cut, defer, cut, cut,
	 * defer - the rope let go of and pressed again on alternate ticks, which is
	 * worse than either choice made consistently.
	 *
	 * Symmetric with the hook debt below it. A throw is owed the ticks it needs to
	 * pull; a release is owed the ticks it needs to matter.
	 */
	int m_CutCommit = 0;
	int m_CutKeys = 0;

	/**
	 * Whether the outstanding hook debt was taken by one of the paths that are not
	 * about staying alive.
	 *
	 * A debt stops the planner offering a fresh throw for as long as it lasts,
	 * which is right when the debt is a rescue's own - it is what stops the search
	 * releasing and re-throwing at sixty hertz. It is wrong when the rope was taken
	 * to hold some ground and a rescue now needs one: staying alive was never in
	 * the same competition. So the survival side takes it back on the tick it
	 * engages.
	 */
	bool m_HookOpportunistic = false;

	int m_HookCommit = 0;
	int m_HookAimX = 0;
	int m_HookAimY = 0;
	// Whether the aim still has to travel with the debt. A hook in flight is still
	// being pointed; one that has bitten is not, and holding the crosshair there
	// afterwards takes the player's aim away for nothing - which is most of what
	// "it miscalculates when I am the one playing" feels like from outside.
	bool m_HookAimNeeded = false;

	// Consecutive ticks god mode has been holding a hook of its own, as opposed to
	// one the player is holding. Every other price on a hook is charged inside a
	// single plan and forgotten at the replan, so without this a rope can be kept
	// forever at a constant price - and what that converges on is hanging off a
	// wall, which is the cheapest stable state the cost function knows.
	int m_HookAge = 0;

	// How the player's own input turned out, and the threshold it was judged
	// against. Kept for the readout as well as the decision.
	CNullPlanner::COutcome m_Watch;
	int m_React = 0;
	int m_HandsOffPingMargin = 0;
	bool m_Doomed = false;

	// Which of the three directions the player could send this tick walks the tee
	// into freeze or a kill tile, indexed by direction + 1, and whether the table
	// is worth consulting at all. Only ever used while god mode is otherwise
	// standing aside: once it is steering, the plan owns the input outright.
	bool m_aDirectionFatal[3] = {};
	// And whether jumping is. Kept apart from the directions because it is not one
	// of them - it combines with whichever is being held, and refusing it never
	// needs a fallback, since not jumping is always something the tee can do.
	bool m_JumpFatal = false;
	// And whether starting a hook is. The gap between deciding and sending is at
	// its widest for a key being tapped rather than held, and the hook is the one
	// most often tapped - a right click into freeze is over before Think has looked
	// at it once. Only a new press is refused; a hook already held is the cut's
	// business, and two mechanisms deciding one key is worse than either.
	bool m_HookFatal = false;

	/**
	 * Whether firing right now would kill us with our own blast.
	 *
	 * Its own entry rather than folded into the others because it is the only key
	 * on the pad that can kill with no approach in front of it. A shell fired at a
	 * tee standing on you is hit on the next tick, so the danger is created and
	 * delivered between two ticks and every mechanism here that waits has nothing
	 * to wait for.
	 */
	bool m_FireFatal = false;

	bool m_HasVeto = false;

	// Whether the situation is one where firing something is worth searching. It
	// is decided from what is true right now - a shot in the air, somebody's hook
	// in us, a large step in velocity, or trouble already inside half the
	// threshold - and never from what anyone might do next.
	bool m_Urgent = false;

	int m_VisualRevision = 0;
	using CVisualPaths = std::vector<CNullPlanner::CVisualPath>;
	struct CVisualFrame
	{
		double m_Time = 0;
		std::shared_ptr<const CVisualPaths> m_pPaths;
		int m_Tick = -1;
	};
	std::vector<CVisualFrame> m_vVisualFrames;
	CVisualFrame m_SavedVisualScene{};
	unsigned m_SavedVisualMapCrc = 0;
	std::vector<CVisualFrame> m_vSceneFrames;
	bool m_VisualSceneActive = false;
	bool m_VisualSceneWasPaused = false;
	bool m_VisualScenePlayed = false;
	static void ConCaptureVisualScene(IConsole::IResult *pResult, void *pUserData);
	static void ConPlayVisualScene(IConsole::IResult *pResult, void *pUserData);
	static void ConStopVisualScene(IConsole::IResult *pResult, void *pUserData);
	void DrawVisuals() const;
	void Draw(vec2 Pos) const;
};

#endif
