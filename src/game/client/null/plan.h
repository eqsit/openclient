// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_PLAN_H
#define GAME_CLIENT_NULL_PLAN_H

#include "hands_off.h"

#include "flypath.h"

#include <base/time.h>
#include <base/vmath.h>

#include <generated/protocol.h>

#include <atomic>
#include <vector>

class CCollision;
class CFlyPath;
class CNullSim;

/**
 * What a plan is being judged against.
 *
 * Holding a point and staying alive turn out to be the same problem, which is
 * why this is shared. Fly mode holds the marker; god mode holds the ground the
 * player was standing on when things went wrong. Neither is guessing at
 * anything - both are steering towards a fixed point with the real physics.
 */
class CNullGoal
{
public:
	/** The point to hold. */
	vec2 m_Hold = vec2(0.0f, 0.0f);

	// Optional Hands-off motion preferences. Safety is still decided by the rollout.
	CFlySteering m_Steering;
	bool m_KeepMoving = false;
	float m_LowerHookCost = 0.0f;
	float m_CoastActionCost = 0.0f;
	float m_MinForwardSpeed = 4.0f;
	float m_ReverseDirectionCost = 0.0f;

	/**
	 * How much holding it is worth.
	 *
	 * Fly mode leaves this at 1: the marker is the entire job, and being off it
	 * is the only thing that can be wrong.
	 *
	 * God mode turns it right down, because there the point is not a destination -
	 * it is where the player happened to be standing when trouble arrived.
	 *
	 * Turning it up was tried, on the reasoning that a tee which barely cares
	 * where it ends up will happily be flung clear of a hazard and lose the ground
	 * it was fighting for. True, and the cure was worse: at a weight that makes the
	 * spot worth returning to, returning to it is what the rescue does, and the way
	 * to return to a spot is a hook and a long pull. The tee ends up hauled around
	 * the map in the name of not moving.
	 *
	 * Not being flung clear is a job for the things that decide what a rescue is
	 * made of - what a held hook costs, what a spent jump costs, how long anything
	 * may be committed to - not for turning the destination up until it drags.
	 * Staying alive is the constraint, doing what the player asked is the
	 * objective, and the spot is only the tie-breaker.
	 */
	float m_HoldWeight = 1.0f;

	/**
	 * Layer 6 - the five internal planner cost weights, delivered from the server (see
	 * ANTI_TAMPER_STATUS.md B.1). God mode and fly mode set these from the licence module every plan,
	 * so these member defaults are only a fallback - and they are DECOYS (Phase B, active), NOT the real
	 * tuning, so the real numbers are not in the binary for a cracker to read. A real entitled login
	 * delivers the true weights; a client without a module runs on these decoys and plans worse, with
	 * no branch to flip. Keep these equal to kNeverdieDefault in auth.cpp; the real values are server
	 * side only (config.ts / .env).
	 */
	float m_TerminalErrorWeight = 2.0f;
	float m_TerminalSpeedWeight = 2.0f;
	float m_ProgressWeight = 8.0f;
	float m_LateralWeight = 8.0f;
	float m_ErrorRampFloor = 0.6f;

	/**
	 * How far off the spot is free before any of that applies.
	 *
	 * A plain distance term is a spring, and a spring pulls from everywhere -
	 * including from a foot away, where there is nothing worth correcting. That is
	 * what turns holding a position into travelling to one, and the way a tee
	 * travels is a hook and a long drag. It is also why turning the weight up makes
	 * position-keeping worse rather than better: a stronger spring is a stronger
	 * pull back, not a stronger refusal to leave.
	 *
	 * With a slack radius it stops being a spring and becomes a fence. Inside it
	 * nothing is being asked of the tee, so small drift is free and there is no
	 * gradient to chase; outside it the weight bites, so being carried off is
	 * expensive. Holding ground and being dragged back to it are no longer the same
	 * term with different signs.
	 *
	 * Fly mode leaves it at zero: there the point really is to arrive.
	 */
	float m_HoldSlack = 0.0f;

	/**
	 * What a unit of speed left at the end of a plan costs, wherever it ends.
	 *
	 * Distinct from the arrival damping below, which is fly mode's and is gated on
	 * being near the destination - there, speed on the way to something far away is
	 * the entire point, and charging for it just makes the tee crawl.
	 *
	 * Holding station is the opposite case. There is nowhere to be going, so speed
	 * at the end of the lookahead is not progress, it is a problem handed to the
	 * next tick - and it is exactly what fleeing looks like from inside the cost
	 * function. It is also what absorbing a blast looks like when it works: the
	 * shell lands in the middle of the rollout either way, and the plan that ends
	 * slow is the plan that anchored against it rather than riding it.
	 *
	 * Only the part of it pointing away from the spot is charged, which matters
	 * more than it sounds. Speed is not what is being avoided, leaving is - and the
	 * state with the least speed in it is not standing on the ground but hanging
	 * motionless on a rope, since a tee that steps off a ledge is doing fifteen
	 * units a tick immediately. Priced flat, this does not say "do not run away",
	 * it says "do not fall", and what it buys is a tee that levitates rather than
	 * descend a single tile.
	 */
	float m_SpeedCost = 0.0f;

	/**
	 * Where the tee is standing as the plan begins, and what a unit of distance
	 * from it costs at the moment the plan ends.
	 *
	 * Distinct from the hold above, and the difference is what makes it safe. The
	 * anchor is a place, so it can be somewhere the tee is not - and a term that
	 * pulls towards a place the tee is not is a term that can be satisfied by
	 * travelling, which is the whole of the position-keeping paradox in this file.
	 * This one cannot: the origin is where the tee already is, so at zero distance
	 * it is already satisfied and there is no direction in which moving improves
	 * it. It is a brake and never a destination.
	 *
	 * What it is for is the one thing the hold cannot express. On a map where every
	 * surface is a tile wide and everything between them freezes, a rescue that
	 * works is not good enough - a rescue that works and puts the tee three rooms
	 * away has solved this tick and handed the next one a place nobody was playing
	 * in. "Damp the lethal effect and change nothing else" has a spatial half, and
	 * this is it.
	 *
	 * Only ever ranks moves that already survive and already take the same amount
	 * from the player, so it cannot make god mode step in more often, and it cannot
	 * outrank somebody's keys.
	 */
	vec2 m_Origin = vec2(0.0f, 0.0f);
	float m_TravelCost = 0.0f;

	/**
	 * What a rollout plays once a move's pulse has run out.
	 *
	 * There is no reading of this that is simply true, and both of the available
	 * lies cost something. Playing the player's keys says god mode hands the tee
	 * back into whatever it was saving it from, which makes every short touch look
	 * fatal and leaves only the long commitments - and a long commitment is exactly
	 * the thing that carries the tee somewhere it never chose. Playing nothing says
	 * the tee coasts, which it does not either.
	 *
	 * What settles it is which of the two the controller can actually keep. God
	 * mode cannot promise to steer, and it will not hand back into an input it has
	 * this instant judged fatal - but it can always keep holding a release, and it
	 * does: that is what the cut commitment is, and now what the plan commitment is
	 * as well. The tail is honoured rather than assumed, so scoring it as a release
	 * is a description of what happens rather than a hope.
	 *
	 * Fly mode leaves it false for a different reason: there the player steers a
	 * marker rather than the tee, so their keys were never a candidate for the tail.
	 */
	bool m_HandBack = false;

	/**
	 * Whether a move may only add to what the player is holding, never take away.
	 *
	 * For the engagements that are not about dying. Resisting a pull is worth
	 * doing while somebody is in the middle of a fight, and it is worth nothing at
	 * all if the price is their grip on the person they are fighting: a rescue that
	 * saves your position and loses you the duel has not helped. So when the reason
	 * for steering is displacement rather than death, the controller is allowed to
	 * press keys nobody is pressing and forbidden to release one that is.
	 *
	 * A hard filter rather than a price, because a price is a thing that can be
	 * outbid, and the whole point is that this one cannot be. Costs nothing to
	 * apply: it is a property of a move's first tick, which the ordering pass
	 * already works out for every move before anything is simulated.
	 *
	 * Never set for the engagements that ARE about dying. Staying alive was never
	 * in the same competition.
	 */
	bool m_AdditiveOnly = false;

	/** Follow this route instead, scoring progress along it. */
	const CFlyPath *m_pPath = nullptr;
	int m_TravelStage = -1;
	const null_hands_off::CRiskField *m_pInteractionRisk = nullptr;
	int m_RetainHookTarget = -1;

	/**
	 * What the player is actually holding.
	 *
	 * Moves that resemble it are preferred, so the controller takes over as
	 * little as it can get away with. Fly mode leaves this null: there, the
	 * player is steering a marker, not a character, so there is nothing of
	 * theirs to preserve.
	 */
	const CNetObj_PlayerInput *m_pPrefer = nullptr;
	float m_PreferWeight = 0.0f;

	/**
	 * What the controller itself sent last tick, and what changing its mind costs.
	 *
	 * Rebuilding the plan from scratch every tick is what keeps a stale decision
	 * from outliving the world it was made in, and it is worth keeping. What it
	 * does not settle is what to do when two plans score within a hair of each
	 * other, and near a wall or on the end of a rope that happens constantly -
	 * mirror-image hooks, a step left and a step right. Scored fresh each tick, the
	 * winner alternates on rounding, and the tee is dragged one way and then the
	 * other by a controller that is technically correct twice a tick.
	 *
	 * Priced far below what contradicting the player costs, so it can only ever
	 * break a tie. Carrying on with what is already in progress is not a preference
	 * about where to go; it is the observation that a plan half executed is worth
	 * more than the same plan started again.
	 */
	const CNetObj_PlayerInput *m_pContinue = nullptr;
	float m_ContinueWeight = 0.0f;

	/** Whether freeze is worth avoiding, and how much a tick of it costs. */
	float m_FreezeCost = 0.0f;

	/**
	 * How much room to leave around freeze, in world units, and 0 for none.
	 *
	 * Being in freeze and being about to be in freeze are different facts, and for
	 * most of what this file does only the first one is worth pricing. A rescue has
	 * to be allowed to pass close to things: on a tight map the line through is
	 * often a tile wide, and a controller that will not go near freeze on a map made
	 * of freeze is a controller that refuses to save anybody.
	 *
	 * It is worth pricing for the jobs that are optional. Holding your ground
	 * against a shove has an alternative - not doing it - so the standard it should
	 * be held to is not "did this end in freeze" but "did this go anywhere near
	 * freeze", and the difference is what a whole class of deaths lived in. Dragged
	 * along a wall towards a corner, the path back to where the tee was thrown from
	 * clips the corner: it survives the ten ticks it is judged over, and the tee
	 * arrives in the freeze a few ticks later or arrives beside whoever was waiting
	 * there.
	 *
	 * Charged per tick like the freeze cost itself and at a fraction of it, so it
	 * ranks rather than bans: given two ways back, the one that keeps its distance
	 * wins, and given only a close one it is still available when nothing else is.
	 */
	float m_FreezeClearance = 0.0f;

	/**
	 * What a tick spent inside somebody's hammer reach costs.
	 *
	 * The thing that actually ends fights: held on a rope, walked into, hammered
	 * into the ceiling. It cannot be answered by reacting, because a hammer is
	 * instant - by the time the velocity step is measurable the tee is already on
	 * its way - so the only place to answer it is before, by not being there.
	 *
	 * A region rather than an event, and that distinction is the whole design. The
	 * event - "he swings" - is an assumption about intent, and this file has paid
	 * for that one twice: an opponent assumed to be attacking is attacking in every
	 * candidate, so nothing survives and the search has nothing to choose between.
	 * The region is a fact about geometry: he is there, his reach is that, standing
	 * in it is worse than standing out of it. Nothing about it needs him to decide
	 * anything.
	 *
	 * Priced exactly the way freeze is, and for the reason freeze is priced rather
	 * than banned: clipping the edge of it is sometimes the only line through, and a
	 * ban would have the tee refuse to be rescued rather than pass near somebody.
	 */
	float m_HammerCost = 0.0f;

	/**
	 * What a tick spent where somebody's grenade would land costs.
	 *
	 * Its own price rather than the hammer's, because the two regions are different
	 * shapes and that is the point of having both. A swing is a circle - bad
	 * wherever in it you stand, so the answer is out, in any direction. A blast
	 * throws you along the line out from its centre, so the part of the region
	 * directly above them is free and everything else in it is not. Priced the same
	 * way for the same reason: a price rather than a ban, because passing through is
	 * sometimes the only line there is.
	 */
	float m_RocketCost = 0.0f;

	/**
	 * What a tick spent inside the reach of anyone holding a rocket costs.
	 *
	 * The rocket twin of m_HammerCost, priced the same way for the same reason: a
	 * circle around each holder, bad wherever in it you stand, answered by not being
	 * there. It is the "avoid rockets" feature, keyed on a grenade in hand instead of
	 * a hammer, and it does not model where a shell would land - that is m_RocketCost
	 * above, a different region and a different feature.
	 */
	float m_AvoidRocketCost = 0.0f;

	/**
	 * What "too close to freeze" and "too close to them" mean for that price.
	 *
	 * Carried on the goal rather than read from the config inside the rollout, for
	 * the reason everything else here is: a rollout that reads settings is a rollout
	 * whose answer depends on when it ran.
	 */
	float m_RocketThrow = 0.0f;
	float m_RocketSpread = 0.0f;

	/**
	 * A side of a horizontal line the plan must end on, priced like a hazard when it
	 * ends on the wrong one. The hook counter uses it: m_SideY is the puller's height and
	 * m_SideBelow says which side is ours (below it, or above it). The point anchor above
	 * only PULLS towards the spot, so a swing that overshoots or a puller that manoeuvres
	 * can still leave the tee on the wrong side; this REFUSES it, so wherever the plan
	 * ends it is the side we chose, whatever the puller did. Zero (off) costs nothing.
	 */
	float m_SideCost = 0.0f;
	float m_SideY = 0.0f;
	bool m_SideBelow = false;

	/**
	 * Whether a plan has to end somewhere it can carry on living from, rather than
	 * merely reach the end of the lookahead alive.
	 *
	 * Off for choosing between rescues, and that is deliberate: freeze is priced
	 * so clipping a corner of it stays available when it is the only line through,
	 * and momentum towards trouble is priced because momentum can be fought.
	 *
	 * On for asking whether a rescue exists at all, which is a different question
	 * and needs a stricter answer on two counts.
	 *
	 * Freeze, because a plan that walks into the freeze it was meant to avoid
	 * would come back a survivor, and the answer would be yes every tick right up
	 * until the tee is frozen - which is exactly when it can no longer act.
	 *
	 * And the ending momentum, because surviving eight ticks is not the same as
	 * being able to stop. A tee being dragged upward into freeze by a hook it is
	 * holding passes the eight ticks easily, every tick, while the speed it would
	 * have to shed keeps growing - so the last moment is reported as still to come
	 * long after it has gone. What is already computed and was being ignored here
	 * is where that speed is pointed.
	 */
	bool m_MustEndSafe = false;
	// Reject landing frozen on solid ground without banning airborne freeze
	// transitions or requiring every rescue to end with a safe neutral coast.
	bool m_RejectGroundedFreeze = false;

	/**
	 * How many of the best moves are played out and asked what could follow them,
	 * when nothing on offer ends anywhere the tee can carry on from.
	 *
	 * Every answer the search gives is one input held and then released, and that
	 * is not what a rescue is. A rescue is a pair of things - a step out and then a
	 * hook, a tug and then a step back - and judged one at a time, the half that
	 * only makes sense because of what follows it looks like a move that achieves
	 * nothing. In a tight spot the option that looks best alone is frequently the
	 * one with no future at all.
	 *
	 * Paid for only in the case that needs it. While something already ends safe a
	 * deeper look can add nothing, so it does not run. 0 turns it off.
	 */
	int m_ChainSeeds = 0;
	// Shared across the NRX probe, search and chained continuations. Zero is unlimited.
	int64_t m_DeadlineNs = 0;
	bool Expired() const { return m_DeadlineNs && time_get_nanoseconds().count() >= m_DeadlineNs; }

	/**
	 * How many ticks past the end of a plan the tee is coasted, to see where the
	 * speed it finishes with was really taking it.
	 *
	 * HazardAhead answers the same question with a straight line and gives up at
	 * the first wall, on the reasoning that a wall is what stops the tee. It stops
	 * the tee's straight line. It does not stop the tee: arriving fast, the tee
	 * slides along it, comes off the end of it and lands in whatever is underneath.
	 * So a fast run at a wall reports every move on offer as ending safely, the
	 * tier that exists to catch exactly that says nothing, and the least intrusive
	 * move - which is to leave the player alone - wins on its way into the freeze
	 * behind the wall.
	 *
	 * The engine can answer it exactly instead of approximately, which is what the
	 * whole design is for, and the cost is only paid where the question is real: a
	 * plan ending slowly is not going anywhere surprising, so it is not asked.
	 *
	 * Feeds the ends-safe tier rather than rejecting anything. The tee is not going
	 * to coast - the next tick gets its own plan - so this is evidence about where
	 * a move leaves things, not a verdict on it.
	 */
	int m_CoastTicks = 0;
	bool m_UseMomentumHazard = true;

	/**
	 * Extra deviation charged for letting go of a hook the player is holding onto
	 * a tee.
	 *
	 * Dropping the hook is normally worth one unit of deviation like any other
	 * key. It is not, when the player is in the middle of holding somebody with
	 * it: that hook is the fight they are having, and throwing it at a wall to
	 * save them costs them the duel. Still only a price - being saved and losing
	 * the grip beats not being saved.
	 */
	float m_HookOwnership = 0.0f;

	/**
	 * What spending the air jump costs, or 0 to use the built-in price.
	 *
	 * It has to be settable because it is not independent of the rest of the
	 * scoring. The built-in figure was chosen against a tee that barely cared
	 * where it ended up; turn up how hard it holds its ground and every distance
	 * in the cost function grows with it, while a fixed jump price quietly becomes
	 * loose change. The symptom is a controller that cuts a perfectly good hook,
	 * spends the one jump it cannot get back, and then has to solve the problem it
	 * just made.
	 */
	float m_AirJumpCost = 0.0f;

	/**
	 * What a jump off the ground costs, or 0 to use the built-in price.
	 *
	 * The built-in price is small, on purpose: a ground jump is cheap and usually wanted.
	 * But the idle knockback return switches the player-deviation penalty off (it is
	 * returning to a spot the player asked nothing about), and with that gone the only
	 * thing left discouraging a hop is this price - so a heavy return anchor makes a little
	 * hop cheaper than walking back, and a tee that was hooked straight and let go bounces
	 * on the spot instead of stepping home. Set high there so the return is a walk.
	 */
	float m_GroundJumpCost = 0.0f;

	/**
	 * What each tick a move stays held down costs, before anything it achieves is
	 * counted.
	 *
	 * The whole plan is rebuilt from scratch every tick, so holding an input for
	 * eight of them is not a stronger plan than holding it for one - it is the
	 * same plan with seven more ticks taken on trust. Priced at nothing, the long
	 * commitment wins ties, and the tee answers a problem that needed a nudge by
	 * throwing itself somewhere. Whatever that fixes, it arrives at the next tick
	 * carrying a speed and a direction it did not have to have, which is the next
	 * problem.
	 *
	 * The smallest thing that survives to the next decision is the right answer,
	 * because the next decision is coming anyway.
	 */
	float m_CommitmentCost = 0.0f;

	/**
	 * What throwing a hook costs, before anything it achieves is counted.
	 *
	 * A jump has been priced since the beginning, and for good reasons - an air
	 * jump especially is a resource that does not come back. A hook throw was
	 * priced at nothing, so between two plans that both work, the one that grabs
	 * something always looked at least as good as the one that simply walked out
	 * of the way. That is why the hook gets reached for so readily, and it is not
	 * because hooking was better.
	 */
	float m_HookThrowCost = 0.0f;

	/**
	 * How many ticks the controller has already been holding a hook of its own,
	 * and what each of those is worth against carrying on holding it.
	 *
	 * A hook is meant to be a tug, not a journey - that is why a throw carries a
	 * release schedule and why commitment is priced. None of that survives a
	 * replan. Every tick the question is asked fresh, "keep hooking for three more
	 * ticks" is charged for three ticks, and the answer is the same three ticks
	 * later; nothing anywhere adds up how long the rope has actually been held. So
	 * a hook can be kept indefinitely at a constant price.
	 *
	 * What that converges on is a wall. Hanging off a surface is the cheapest
	 * stable state the cost function knows: nothing is moving, so the settle price
	 * is nil, the anchor is close, and no hazard is ahead. The controller finds it
	 * and stays, which from outside is a tee that pins itself to walls and cannot
	 * be walked away from.
	 *
	 * Charged against continuing, not against throwing, so a fresh tug is as cheap
	 * as it ever was and only the twentieth tick of the same one is expensive.
	 */
	int m_HookAge = 0;
	float m_HookAgeCost = 0.0f;

	/**
	 * What a tick spent with the tee's sideways motion stopped by a wall costs.
	 *
	 * Being pressed into geometry is not dangerous, which is exactly the problem:
	 * nothing in here disliked it, and a plan that ends jammed in a corner scored
	 * like one that ends free. It is a bad place all the same. Everything a tee can
	 * do next is movement, and a corner is where the fewest of those are available,
	 * so arriving in one spends options that the tick after this may need.
	 */
	float m_WallCost = 0.0f;

	/**
	 * What ending up with our own hook stuck in another tee is worth avoiding.
	 *
	 * A wall does not move, does not pull back and does not hand our momentum to
	 * somebody else. A tee does all three, so it is the anchor of last resort
	 * rather than one option among the rest.
	 */
	float m_HookPlayerCost = 0.0f;

	/**
	 * The speed at which heading into freeze or a kill tile costs full price.
	 *
	 * Left at zero, that price is flat: pointing at trouble costs the same whether
	 * the tee is drifting or flying. That is not true of the situation. A tee
	 * moving at one unit a tick towards a freeze tile has a dozen ticks in which
	 * to do something about it; the same tee at thirty has none. So the price is
	 * scaled by speed against this reference, and squared, because the room to act
	 * runs out faster than the speed goes up.
	 *
	 * It is what lets the tee slow down into a bad place instead of running from
	 * it - which matters, because the player is often trying to be exactly there.
	 */
	float m_HazardSpeed = 0.0f;

};

/**
 * Picks the best next input by playing out every move the tee can make.
 *
 * The set of things a tee can do in one moment is small and finite - three
 * directions, jump or not, and either no hook, the hook it already has, or a
 * throw at one of the surfaces a ray actually reaches - so every one of them is
 * played out with the real physics and the one that turns out best is the one
 * that gets sent. Nothing is sampled, nothing is weighted by a probability, and
 * the same situation always produces the same answer.
 */
class CNullPlanner
{
	friend struct CNullPlannerTestAccess;
public:
	// Presentation-only samples from rollouts already evaluated by Search.
	struct CVisualPath { std::vector<vec2> m_vPoints; bool m_Safe = false; bool m_Selected = false; int m_End = 0; };
	void CaptureVisuals(bool Enabled) { m_CaptureVisuals = Enabled; if(!Enabled) { m_vVisualPaths.clear(); m_vVisualSamples.clear(); } }
	const std::vector<CVisualPath> &VisualPaths() const { return m_vVisualPaths; }
	int VisualRevision() const { return m_VisualRevision; }

	/**
	 * How playing an input forward turned out.
	 *
	 * Whether it ended is not enough to decide what to do about it. Walking into
	 * freeze and being flung into it are the same event and completely different
	 * problems: one is where the player was going, the other is being taken
	 * somewhere. What separates them is how fast the tee was moving when it
	 * arrived, and that is measured, not judged.
	 */
	class COutcome
	{
	public:
		/** Ticks the input lasted before it ended, or the full lookahead. */
		int m_Ticks = 0;
		/** Whether what ended it was death rather than freeze. */
		bool m_Fatal = false;
		/** How fast the tee was moving at that moment. */
		float m_Speed = 0.0f;
	};

	/**
	 * One press and one release, which is exactly one shot.
	 *
	 * m_Fire is a counter, and what the server reads is the difference between
	 * consecutive inputs, counting odd steps as presses. Stepping by one leaves
	 * the button held down - and the grenade is full auto, so that is not one shot
	 * but one every time the weapon reloads.
	 */
	static constexpr int FIRE_STEP = 2;

	/**
	 * Works out what can be done from here.
	 *
	 * HookState and CanJump come from the character, so a throw is only offered
	 * when it can physically fire and a jump only when there is one left.
	 *
	 * AllowThrow is false while a throw already made is still owed ticks. A hook
	 * is a commitment, not a key: offering a fresh one every tick lets the search
	 * release and re-throw at sixty hertz, which is the machine-gun hooking that
	 * costs the tee control of itself. While one is outstanding the choices are to
	 * honour it or to cut it, and cutting has its own path.
	 */
	void Build(const CCollision *pCollision, vec2 Pos, float HookLength, int HookState, bool CanJump, int NumAngles, bool AllowThrow, bool TravelTurn = false, bool PreciseHook = false, bool FastTravel = false);

	/**
	 * Adds the moves that involve firing something, on top of whatever Build()
	 * already produced.
	 *
	 * Kept apart from Build() because it is not always worth having. These moves
	 * cost the same as any other to evaluate, and the situations they are the
	 * answer to - being thrown, being hammered at point blank, arriving at freeze
	 * with nothing left to grab - are recognisable before the search runs. So they
	 * are added when the moment calls for them rather than every tick.
	 *
	 * Nothing here asserts that a shot will work. A grenade move is an input
	 * sequence like any other; whether the tee actually has the weapon, whether
	 * the switch lands in time, where the shell flies, what it bounces off and how
	 * hard the blast throws us are all decided by playing it out. If the shot does
	 * nothing, the move simply scores like the one that did nothing.
	 *
	 * pHammerTarget is the tee to swing at, or null for no hammer. Grenade moves
	 * are generated when Grenade is true, aimed at the surfaces Build() already
	 * found plus straight down.
	 *
	 * ActiveWeapon and ReloadTicks are what turn a weapon that is not in hand into a
	 * move: any offered weapon that is not the active one is planned as a switch, and
	 * ReloadTicks (the character's current reload timer) is when that switch is due -
	 * which is when an edge weapon's fire has to be pressed. Pass the real values even
	 * when nothing is being switched to; a grenade already in hand plans identically
	 * to before.
	 */
	void BuildDefensive(vec2 Pos, bool Grenade, const vec2 *pHammerTarget, bool CanJump, int ActiveWeapon, int ReloadTicks);

	bool Empty() const { return m_vMoves.empty(); }
	int NumMoves() const { return (int)m_vMoves.size(); }
	/** How many of the moves on offer involve firing a weapon. */
	int NumWeaponMoves() const { return m_NumWeaponMoves; }
	/** Whether the last search had to look a move deeper to find an answer. */
	bool Chained() const { return m_Chained; }

	/**
	 * Whether the move the last search returned came from the top tier - alive and
	 * ending somewhere it can carry on from.
	 *
	 * Search() returns true for the second tier as well, because when nothing ends
	 * safe the least bad answer is still wanted rather than none. That is right
	 * when the alternative is dying. It is wrong when the reason for steering was
	 * only that something is pushing us: there, an answer that merely survives its
	 * own window is not worth taking the tee for, and standing aside is the correct
	 * outcome. So the caller has to be able to tell the two apart.
	 */
	bool WonSafe() const { return m_WonSafe; }

	/**
	 * Plays every move out and writes the first tick of the best one to *pOut.
	 *
	 * Returns true when something survived. When nothing did, *pOut still holds
	 * the least bad of them - the one that dies latest, most cheaply - because
	 * returning no answer at all hands the tee back to the player at the exact
	 * moment it was least able to help itself.
	 *
	 * pFireWeapon receives the weapon the winning move fires on this tick, or -1
	 * when it fires nothing. Firing cannot be expressed by the returned input on
	 * its own: m_Fire is a counter the client owns and keeps incrementing, so a
	 * value invented here would be undone next tick and read as a second shot.
	 * Whoever sends the input has to step the real counter, so it is told what to
	 * step it for.
	 *
	 * pHookHold receives how many ticks the winning move meant to keep its hook
	 * held down, or 0 when it holds none. Only the first tick of a plan is ever
	 * sent, and for most of what a move is made of that is fine - the next tick
	 * gets its own plan and a direction can simply be pressed again. A hook cannot.
	 * Sending the first tick of "hook for six ticks" and then nothing is not a
	 * shorter version of that plan, it is a different one: the hook is released
	 * before it has pulled, and the tee is left with the cost of having thrown it
	 * and none of the benefit. Whoever is applying the plan therefore has to be
	 * told how much of it is still owed.
	 */
	bool Search(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, CNetObj_PlayerInput *pOut, int *pFireWeapon, int *pHookHold);

	/**
	 * Whether anything at all survives - the same answer Search() returns, without
	 * working out what the answer is.
	 *
	 * Search() returns true when any move lives out the horizon, and that is a
	 * property of the set, not of the winner: it stops being false at the first
	 * survivor and nothing later can make it false again. So a caller that only
	 * wants the boolean can stop there, while a caller that wants the move has to
	 * see them all. One question is a search and the other is a test, and running
	 * the search to answer the test is most of what a tick near trouble costs -
	 * the deferral probe asks it every single tick, before the search proper has
	 * even been considered.
	 *
	 * Identical, not approximate. The one thing that could make it differ is the
	 * chained look, which can find a survivor after the shallow pass found none,
	 * so a goal that asks for one is handed straight to Search() rather than
	 * guessed at.
	 *
	 * The predicate is survival and nothing more, which is exactly what Search()
	 * uses: whether a plan also *ends* somewhere safe decides which move wins, not
	 * whether one exists. A previous attempt at this asked for the stricter thing
	 * and shipped it as a saving, which quietly moved the point at which god mode
	 * stops trusting the player - the cost of a test that is cheaper than the
	 * search but no longer the same question.
	 */
	bool AnySurvivor(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon);
	// A flat, unrestricted survival probe. Checkpoint -1 starts at the snapshot.
	bool ProbeSurvivors(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, int Checkpoint);

	/**
	 * How many ticks of the move that just won are still owed.
	 *
	 * A move is not one input, it is a short schedule - press right for three
	 * ticks, then left for three, then give the keys back - and only its first
	 * tick has ever been sent. The next tick asks the whole question again from a
	 * slightly different place, a different schedule wins, and its first tick goes
	 * out too. So the sequence the tee actually plays is every plan's opening move
	 * and no plan's ending, which is not any of the things that were scored.
	 *
	 * The hook has always been exempt, and for exactly this reason: a throw
	 * released before it has pulled is worse than no throw. The direction never
	 * was, and a step out that never steps back is worse than standing still in
	 * precisely the same way.
	 *
	 * It covers the quiet part as well, which is the correction that made the
	 * smallest moves usable. A one tick jab was owed one tick, so the "and then
	 * stop" it was scored on was never played - the next tick asked again from a
	 * place where jabbing still looked right, and jabbed again. What was sent was a
	 * key held down; what was scored was a tap. So the schedule that is owed is the
	 * whole window the move was judged over, tail included, and the tail is a
	 * release - the one thing this controller can always carry out.
	 *
	 * Zero for a move with no schedule to speak of. Holding one key until the plan
	 * ends is the same thing on every tick of it, so there is nothing to owe.
	 */
	bool HasPlan() const { return m_HasPlan; }
	int PlanTicks() const { return m_HasPlan ? m_PlanTicks : 0; }
	bool PlanPulseFinished(int Tick) const
	{
		if(TravelSequence())
			return Tick >= m_PlanTicks;
		return m_HasPlan && m_Plan.m_Pulse > 0 && Tick >= m_Plan.m_Pulse;
	}
	bool TravelSequence() const { return m_TravelSwitch >= 0 || !m_vTravelSequence.empty(); }
	bool UnfreezePlan() const { return m_UnfreezePlan && m_HasPlan && !m_vTravelSequence.empty(); }
	bool ParkourPlan() const { return m_ParkourPlan && m_HasPlan && !m_vTravelSequence.empty(); }
	int ContinuationLimit() const { return (m_UnfreezePlan || m_ParkourPlan) ? m_PlanTicks : !m_vTravelSequence.empty() ? 5 : m_TravelSwitch >= 0 ? m_TravelSwitch + 6 : 6; }
	// Peek ahead in a committed travel plan for the next hook throw so Hands-off
	// can smoothly pre-aim before firing instead of snapping on a single tick.
	bool UpcomingHookAim(int FromTick, int Lookahead, vec2 *pOutAim, int *pTicksUntil) const;

	/** What the move that won plays on the given tick of itself. */
	CNetObj_PlayerInput PlanInput(const CNetObj_PlayerInput &Held, int Tick);
	CNetObj_PlayerInput PreviewInput(const CNetObj_PlayerInput &Held, int Tick) const;
	bool ExtendTravel(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, float HookLength, CNetObj_PlayerInput *pOut, bool Explore = false, int PreviousAge = -1);
	/**
	 * Physics-verified unfreeze jump solver: evaluates running/jumping/double-jump
	 * and hook-fling launches across a freeze barrier and only commits a sequence
	 * that provably reaches TILE_UNFREEZE (waking up unfrozen) and remains safe afterwards.
	 */
	bool PlanUnfreezeJump(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath::CUnfreezeJump &Jump, float HookLength, CNetObj_PlayerInput *pOut);
	/** Revalidates an active unfreeze-jump sequence against the live simulation world. */
	bool PlanSurvivesUnfreeze(CNullSim *pSim, const CNetObj_PlayerInput &Held, int From, int Ticks);
	/**
	 * Parallel 2D backward-reachability probe: explores the locally reachable freeze-free
	 * pocket around the tee via bounded BFS and tests real physics launches from diverse
	 * 2D candidates (below, back-below, back, lower floors, around lips) on worker threads,
	 * returning the closest physics-proven launch basin spot instead of hardcoded offsets.
	 */
	bool FindUnfreezeLaunchBasin(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath::CUnfreezeJump &Jump, float HookLength, const CFlyPath::CSwitchState *pSwitchState, vec2 *pOutSpot, vec2 *pOutApproach);
	/**
	 * Parallel multi-phase parkour jump & wall-vault solver: evaluates precision
	 * running jumps with apex-timed double-jump, floor-hook slingshots across wide gaps,
	 * and top-corner hook-whips (with optional wall-hug back-off) in exact DDNet physics.
	 */
	bool PlanParkourJump(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath::CParkourJump &Jump, float HookLength, CNetObj_PlayerInput *pOut);
	/**
	 * Decoupled phase-space escape solver for non-minimum-phase travel stalls:
	 * ignores A*'s intermediate polyline during Phase 1 (allowing free-drops, pull-backs,
	 * and pendulum windups that temporarily decrease A* progress) and aims dynamically at
	 * world-space anchors to cross safely into the future route manifold.
	 */
	bool PlanMomentumEscape(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath &Path, float HookLength, CNetObj_PlayerInput *pOut);
	/**
	 * Parallel 2D physics launch-basin discovery for general non-freeze travel stalls
	 * when the required launch state lies further than a single Phase-1 drop/pull-back.
	 */
	bool FindTravelLaunchBasin(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath &Path, float HookLength, const CFlyPath::CSwitchState *pSwitchState, vec2 *pOutSpot, vec2 *pOutApproach);

	/**
	 * Whether carrying on with it from here still works.
	 *
	 * Asked every tick it is being carried on with, against the world as it now
	 * is, so this is a commitment to a manoeuvre and not to a decision: the moment
	 * the rest of it stops being an answer it is dropped and the search runs
	 * again. Judged over the lookahead the plan won under, because a plan held to
	 * a standard it was never measured against is one that gets abandoned on its
	 * second tick every time.
	 */
	bool PlanSurvives(CNullSim *pSim, const CNetObj_PlayerInput &Held, int From, int Ticks, bool FailOnFreeze);

	/** Forgets it, for when something else has taken over. */
	void DropPlan() { m_HasPlan = false; m_UnfreezePlan = false; m_ParkourPlan = false; m_vTravelSequence.clear(); }

	/**
	 * Whether holding this input survives the next Ticks ticks.
	 *
	 * Separate from the search on purpose. Asking "does what the player is
	 * holding kill them" is not the same kind of question as "what should I do
	 * instead", and they do not want the same lookahead. The player really is
	 * holding that input, so carrying it forward is a description of what
	 * happens if nobody intervenes rather than a fiction, and it can be carried
	 * a long way. A plan is a fiction after a handful of ticks, and judging one
	 * over a long lookahead is what makes a controller reject everything.
	 */
	static bool Survives(CNullSim *pSim, const CNetObj_PlayerInput &Input, int Ticks, bool FailOnFreeze, COutcome *pOutcome);

	int SimTicks() const { return m_SimTicks.load(std::memory_order_relaxed); }
	void ResetSimTicks() { m_SimTicks.store(0, std::memory_order_relaxed); }

private:
	enum
	{
		HOOK_NONE = 0, // let go
		HOOK_KEEP, // hold on to whatever the hook is already doing
		HOOK_THROW, // throw at m_Aim, releasing first if the hook is not idle
	};

	class CMove
	{
	public:
		int m_Direction = 0;

		// The tick the direction reverses on, or 0 for never.
		//
		// Without it the whole vocabulary of walking is "hold this way for a
		// while", and that is not how anybody plays. Steering out of a fall,
		// killing sideways speed before a wall, threading a gap - all of them are
		// one way and then the other, and none of them could be expressed here at
		// all. A hook could be described in this repertoire and a two-part step
		// could not, so the search reached for the rope every time the answer was
		// a pair of taps, and there was no way to tell from outside that it was
		// not choosing but the only thing on the list.
		int m_FlipAt = 0;

		int m_Jump = 0;
		int m_HookMode = HOOK_NONE;
		vec2 m_Aim = vec2(1.0f, 0.0f);
		bool m_ReleaseFirst = false;

		// Ticks to apply the move for before going neutral, or 0 for the whole
		// lookahead.
		//
		// Without this the repertoire is only ever "hold this down", and holding
		// a hook down pulls the tee all the way in to the surface it caught, so
		// where it comes to rest is decided by where the hook landed rather than
		// by where it was aiming for. Hovering on a spot is done by pulsing the
		// hook on and off, and that has to be expressible before it can be
		// chosen.
		int m_Pulse = 0;

		// Ticks to hold a thrown hook for before letting go of it, or 0 to keep it
		// for the whole lookahead. Deliberately separate from m_Pulse: how long to
		// pull and how long to go on steering are different questions, and tying
		// them together left only two kinds of throw - a tug with no hands on the
		// keys afterwards, or a ride all the way to whatever the hook caught.
		int m_HookRelease = 0;

		// The weapon to fire, or -1 for none, and where to point it.
		//
		// Firing is expressed as part of the move rather than bolted on
		// afterwards, so a shot competes against every other option on the same
		// scale and wins only when it is genuinely better. m_Weapon is also what
		// tells the rollout it cannot use the cheap single-entity step: a shot
		// creates a projectile, and that is an entity.
		int m_Weapon = -1;
		vec2 m_FireAim = vec2(1.0f, 0.0f);

		// The weapon to switch to before firing, or -1 to fire whatever is already in
		// hand. This is the whole of the auto-weapon move: with it set, the input asks
		// the character to change weapon, and the engine plays out the switch on the
		// first tick the reload allows - so a swap the reload will not clear in time
		// simply never fires, and the move scores as the move without a shot. The switch
		// is requested every tick of the move, not just the first, because the tick it
		// is asked on may be one the reload has not freed yet.
		int m_SwitchTo = -1;

		// The tick within the move to press fire on. Zero for the ordinary case - the
		// shot goes out on the first tick or not at all. A switch to an EDGE weapon (the
		// hammer) needs it later: an edge weapon fires only on the tick the fire counter
		// changes, and a press spent while the weapon is still swapping is a press wasted,
		// so it is held back until the switch is due. A full-auto weapon (the grenade)
		// ignores this - a held fire re-fires itself the moment the swap lands - so its
		// switch move leaves this at zero.
		int m_FireTick = 0;
	};

	const CCollision *m_pCollision = nullptr;
	std::vector<CMove> m_vMoves;
	std::vector<vec2> m_vHits;
	// Diagnostic count of simulated ticks. Atomic because a parallel search increments
	// it from several worker threads at once (relaxed — it is only a counter, never a
	// decision), and read back single-threaded for the black box.
	std::atomic<int> m_SimTicks{0};
	int m_NumWeaponMoves = 0;

	/**
	 * How a move turned out, split the way the decision is actually made.
	 *
	 * Not one number, and that is the point. This file has always said what the
	 * order is - "staying alive is the constraint, doing what the player asked is
	 * the objective, and the spot is only the tie-breaker" - and then added all
	 * three together with weights, which is not an order at all. A weighted sum
	 * lets any term outbid any other given a big enough difference, and the
	 * position terms deal in thousands while a contradicted key is worth two
	 * hundred. So the objective was never the objective: whenever anything was at
	 * stake the player's keys were simply gone, which is every report of god mode
	 * getting in the way.
	 *
	 * Kept apart, they can be applied in the order the sentence gives them.
	 */
	class CVerdict
	{
	public:
		/** The tick it died on, or -1 if it lasted the whole lookahead. */
		int m_DeathTick = -1;

		/**
		 * Keys taken from the player, in quarters of a key.
		 *
		 * Quantised on purpose. It is a count of discrete things - this key
		 * contradicted, that one pressed uninvited - so comparing it as a level
		 * rather than a float is what stops a hair of position error deciding
		 * whether somebody keeps hold of their own controls.
		 */
		int m_Deviation = 0;

		/**
		 * How far this differs from what the controller itself sent last tick, in
		 * the same quarters.
		 *
		 * Its own level rather than part of the total, because priced it always
		 * lost: half a unit at any sane weight is tens of points, weighed against
		 * position terms dealing in thousands. Ranked, it settles the questions
		 * that were otherwise decided by a hair - which is what stops eight ticks
		 * of a, a, nothing, d, d, a, a, d, each of them the cheapest by a rounding
		 * error and the sequence they make no move at all.
		 */
		int m_Continuity = 0;

		/**
		 * Whether the move ends somewhere it can carry on living from, rather than
		 * merely reaching the end of the lookahead alive.
		 *
		 * A tier rather than a rejection. Minimal interference is only worth having
		 * while the tee is still going to be alive on the tick after the one being
		 * judged, so respecting the player's input cannot be allowed to select a
		 * move that finishes frozen or flying into freeze. But when nothing at all
		 * qualifies, the least bad of the rest is still wanted.
		 */
		bool m_EndsSafe = true;

		/** Everything else, summed: position, settle, hooks, jumps, hazard. */
		float m_Cost = 0.0f;

		/**
		 * Whether the rollout was abandoned partway because it had already cost
		 * more than the best complete answer.
		 *
		 * Not a verdict, an absence of one. A pruned move is never chosen and never
		 * compared, which is sound because everything the cost function adds is
		 * positive: once a partial total is past the winner's final total there is
		 * no ending that brings it back under.
		 */
		bool m_Pruned = false;
		int m_VisualEnd = 0; // presentation only: 1 death, 2 freeze
	};

	/**
	 * Plays the best few moves out and asks what could be done from the far side.
	 *
	 * Returns the first leg whose best continuation ends somewhere the tee can
	 * carry on from, or null when a second move does not rescue what one could not.
	 */
	const CMove *Chain(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, int SeededWorkers);
	bool ExploreTravel(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, float HookLength, CNetObj_PlayerInput *pOut, int PreviousAge, bool Wide = false);

	// How each move turned out, kept so the deeper look can choose which ones are
	// worth continuing from without evaluating everything a second time.
	std::vector<CVerdict> m_vVerdicts;
	// Chain reuses these buffers without overwriting the first leg's verdicts.
	std::vector<int> m_vChainSeeds;
	std::vector<int> m_vChainNext;
	std::vector<CVerdict> m_vChainResults;
	bool m_CaptureVisuals = false;
	int m_VisualRevision = 0;
	std::vector<std::vector<vec2>> m_vVisualSamples;
	std::vector<CVisualPath> m_vVisualPaths;
	bool m_Chained = false;
	bool m_WonSafe = false;

	/**
	 * The moves in the order the ranking asks for them, and what each one claims.
	 *
	 * How much a move takes from the player is settled by its first tick, and the
	 * first tick is known without simulating anything. Since that claim is the top
	 * of the ranking - it wins outright, not on points - the moves can be visited
	 * cheapest-claim-first, and once a band of equal claims has produced something
	 * that survives and ends somewhere the tee can carry on from, nothing in any
	 * later band can beat it. There is then no reason to play any of them out.
	 *
	 * The recordings are what made this worth doing rather than an idea. Every
	 * expensive tick in them spends exactly moves x horizon character ticks - the
	 * whole list, every time, to the end - because with nothing dying inside the
	 * lookahead the loop had no reason to stop early. Twenty-one thousand of them
	 * in one tick, twenty-six milliseconds, on a main loop that also has to send
	 * the input.
	 *
	 * The answer is unchanged, and that is the point: same moves, same rollouts,
	 * same comparisons, just stopped at the first place where the rest provably
	 * cannot matter. The band is left whole so ties inside it resolve exactly as
	 * they did, and a stable sort keeps the original order inside each band.
	 */
	std::vector<int> m_vOrder;
	std::vector<int> m_vClaims;

	/**
	 * The move that last answered "is anything left", tried first next time.
	 *
	 * That probe runs on every tick trouble is anywhere near and only wants a
	 * yes or no, so it stops at the first survivor - which makes the order it
	 * looks in the whole of its cost. A world a tick older mostly has the same
	 * answer, so the cheapest guess available is the one that worked last time,
	 * and when it is right the probe costs one rollout instead of dozens.
	 *
	 * Only ever a guess about where to look. A wrong one costs a single rollout
	 * and the answer is identical either way.
	 */
	int m_LastSurvivor = -1;

	// Whether the end of a pulse means the player's keys resume, rather than the
	// tee coasting. True whenever there is a player's input being respected at
	// all, which is god mode and not fly mode.
	bool m_HandBack = false;

	// The move that won, kept so the rest of it can actually happen.
	CMove m_Plan;
	CMove m_TravelNext;
	std::vector<CNetObj_PlayerInput> m_vTravelSequence;
	int m_TravelSwitch = -1;
	bool m_HasPlan = false;
	bool m_UnfreezePlan = false;
	bool m_ParkourPlan = false;
	int m_PlanTicks = 0;
	// Kept with it, because InputFor reads m_HandBack and replaying a plan is the
	// one path that reaches InputFor without a search having just set it. Leaving
	// it to whatever the last search happened to leave behind is the same class of
	// bug as the one the plan itself is fixing.
	bool m_PlanHandBack = false;

	CNetObj_PlayerInput InputFor(const CMove &Move, const CNetObj_PlayerInput &Held, int Tick, bool HandBack) const;
	CNetObj_PlayerInput InputFor(const CMove &Move, const CNetObj_PlayerInput &Held, int Tick) const
	{
		return InputFor(Move, Held, Tick, m_HandBack);
	}

	/**
	 * Plays a move out from wherever the simulation currently stands.
	 *
	 * The caller places it - Rewind for a first leg, Restore for a continuation -
	 * because that is the only difference between asking "what should I do now"
	 * and "what could I do after that", and it is worth being the caller's choice
	 * rather than a second copy of this function.
	 */
	/**
	 * Ceiling is the cost of the best complete answer so far, or infinity.
	 *
	 * Every term this adds is positive - there is no progress bonus outside fly
	 * mode's route following - so a running total that has already passed the
	 * winner's final total can never come back under it. Stopping there is not an
	 * approximation, it is declining to finish arithmetic whose answer is already
	 * known to lose.
	 *
	 * It earns its keep in the places the band search cannot help. Those are the
	 * ones that ignore the player's keys on purpose - refusing to be shoved, and
	 * staying out of a hammer's reach - where every move therefore claims the same
	 * and lands in one band, so the early exit has nothing to exit from. They are
	 * also the paths that run on ticks nothing was wrong on, which is where a full
	 * search is felt as a stutter rather than absorbed as the price of a rescue.
	 */
	void Evaluate(CNullSim *pSim, const CMove &Move, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, CVerdict *pVerdict, float Ceiling = 0.0f, std::vector<vec2> *pVisual = nullptr);

	/**
	 * What the momentum a plan ends with is carrying the tee into.
	 *
	 * The lookahead has to stop somewhere, and the tick after it stops is
	 * invisible to everything else. This closes that blind spot without
	 * inventing a future: it reads only the velocity the plan actually ends
	 * with, which is already decided, and asks what is along that line.
	 */
	/** How far off the held spot a position counts as, after the slack radius. */
	static float HoldError(vec2 Pos, const CNullGoal &Goal);

	float HazardAhead(vec2 Pos, vec2 Velocity) const;

	/**
	 * Whether this input takes something away from the player rather than adding
	 * to it. See CNullGoal::m_AdditiveOnly.
	 */
	static bool Takes(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Input);

	/** How far a move is from what the player asked for. */
	static float DeviationCost(const CNetObj_PlayerInput &Prefer, const CNetObj_PlayerInput &Input, float HookOwnership, float JumpAddition);
};

#endif
