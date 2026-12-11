#ifndef GAME_CLIENT_NULL_SERIAL_H
#define GAME_CLIENT_NULL_SERIAL_H

#include <base/vmath.h>

#include <engine/console.h>

#include <generated/protocol.h>
#include <memory>

#include <game/client/component.h>

#include "flypath.h"
#include "plan.h"
#include "sim.h"
#include "threat.h"

/**
 * Picks somebody and does not stop until they are dead.
 *
 * Routes choose safe passages, and a bounded terrain rollout chooses movement
 * through obstacles. God mode still watches the resulting input exactly as it
 * watches a player's, with the same veto table and last-moment rescue authority.
 * Navigation cannot weaken those protections or change the survival controller.
 *
 * What it does with the weapons is a fact about the game rather than a preference.
 * The reload timer is one timer shared by every weapon, and the delays are not
 * alike - a hammer is 125ms and a grenade is 500ms. So a hammer does not merely
 * hit: it RESETS THE CLOCK CHEAPLY. Hammer, switch, grenade fires six ticks later
 * instead of twenty-five. Two grenades in a row cost fifty ticks; a hammer between
 * them costs twelve and lands an extra hit on the way through. At point blank that
 * is not a small optimisation, it is roughly double the damage, and it is why the
 * order below alternates rather than picking a favourite.
 */
class CNullSerial : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void ResetForSlot(int Fire);
	void OnRender() override;
	void OnMapLoad() override;
	void OnConsoleInit() override;

	/**
	 * Copies what this mode decided into the input on its way out.
	 *
	 * A copy and nothing else, deliberately. Everything that costs anything - the
	 * route search above all - happens in Think(), off the send path, for the same
	 * reason god mode's search does: CClient::SendInput timestamps an input before
	 * asking the game for it and transmits it afterwards, so work done here makes
	 * the packet late while the recorded timestamp says otherwise. The server reads
	 * the gap as latency and the client answers by widening the prediction margin.
	 * An A* on this line is self-inflicted ping.
	 */
	void Apply(CNetObj_PlayerInput *pInput, int Dummy);

	/** Whether it is driving right now, for the input pipeline to consult. */
	bool Driving() const { return m_Driving; }

	/**
	 * What it decided, for god mode to watch.
	 *
	 * This exists because of a bug that made the whole safety story false. The
	 * claim was that the bot is protected because what it writes becomes the held
	 * input - but the held input is rebuilt from m_aInputData, and the bottom of
	 * SnapInput restores the PLAYER'S keys into those fields once the packet has
	 * been taken. So god mode was watching an idle keyboard while the tee was being
	 * driven somewhere by something else, found nothing wrong with pressing nothing,
	 * and stood aside all the way into the freeze.
	 *
	 * Kept separately, it cannot be overwritten by anybody putting anything back.
	 */
	const CNetObj_PlayerInput &Wanted() const { return m_Wanted; }

	/** Who it is after, or -1. Drawn, and read by nothing else. */
	int Target() const { return m_Target; }

	/**
	 * Everything this mode decided on the current tick, in one lump.
	 *
	 * For the recording, and only for the recording. A dozen separate accessors
	 * would be the same thing spread over a dozen lines and would invite somebody to
	 * make a decision out of one of them - which is the mistake this class spent
	 * three passes removing from the input pipeline. One struct, copied, read by
	 * something whose entire job is to write it down afterwards.
	 */
	class CReadout
	{
	public:
		bool m_Driving = false;
		int m_Target = -1;
		bool m_HasGoal = false;
		bool m_Carry = false;
		vec2 m_Goal = vec2(0.0f, 0.0f);
		bool m_HasApproach = false;
		vec2 m_Approach = vec2(0.0f, 0.0f);
		float m_Exposure = 0.0f;
		int m_Prefer = -1;
		int m_Fly = 0;
		bool m_HasRoute = false;
	};

	CReadout Readout() const
	{
		CReadout Out;
		Out.m_Driving = m_Driving;
		Out.m_Target = m_Target;
		Out.m_HasGoal = m_HasGoal;
		Out.m_Carry = m_GoalCarry;
		Out.m_Goal = m_Goal;
		Out.m_HasApproach = m_HasApproach;
		Out.m_Approach = m_Approach;
		Out.m_Exposure = m_Exposure;
		Out.m_Prefer = m_Prefer;
		Out.m_Fly = m_Fly;
		Out.m_HasRoute = m_HasRoute;
		return Out;
	}

private:
	friend struct CNullSerialTestAccess;
	static bool PreferTravel(int SafeTicks, float Score, int BestTicks, float BestScore);
	// Which local tee this instance drives, and whether it is switched on for it.
	//
	// The same one-engine-two-instances split god mode uses: the steered tee's killer
	// follows null_serial_killer, and a second instance with m_IsForDummy set drives the
	// tee you are not steering off null_serial_killer_dummy (and the Elite dummy cap).
	// Every "which tee am I" read below goes through Slot(), so there is one killer, run
	// twice - improve it once and both improve. Serial itself stays Elite (FEATURE_SERIAL
	// is still required on top).
	int Slot() const;
	bool Armed() const;

	/**
	 * How a victim is chosen. The steered tee reads the first four off null_serial_pick;
	 * the dummy reads its own null_serial_pick_dummy, which offers the list modes and
	 * "same as the main killer" but not the crosshair (it has none).
	 */
	enum EPick
	{
		PICK_CROSSHAIR = 0, // nearest the player's crosshair (main only)
		PICK_NEAREST, // nearest the hunting tee
		PICK_WARLIST, // nearest player on the warlist "war" category
		PICK_ATTACKLIST, // nearest player on the warlist "attack" category
		PICK_SAME_AS_MAIN, // whoever the main serial killer is on (dummy only)
	};

	// Resolves this instance's configured pick into an EPick, mapping the dummy's own
	// menu order onto the shared enum.
	int PickMode() const;

	int m_Target = -1;

	/**
	 * Whether the target was chosen deliberately.
	 *
	 * A locked target is kept until it is unlocked or leaves, even when somebody
	 * else wanders closer. Unlocked, the nearest is taken every tick - which is the
	 * right default and the wrong thing to do while a fight is in progress, since
	 * switching victim halfway through is how neither of them dies.
	 */
	bool m_Locked = false;
	bool m_Driving = false;
	bool m_TransportFight = false;
	bool m_NetworkHolding = false;

	/** Routing around what is in the way, borrowed whole from fly mode. */
	CFlyPath m_Path;
	std::shared_ptr<CFlyPathJob> m_pPathJob;
	int m_PathTick = -1000;
	vec2 m_PathGoal = vec2(0.0f, 0.0f);

	/**
	 * Whether the last search actually found a way there.
	 *
	 * It was not being asked, and that one missing bool is the whole of the
	 * thrashing. On failure CFlyPath empties itself, and an empty route makes
	 * FurthestVisible hand back the goal - so the seek below went on steering at a
	 * point behind a wall, pressing into it and holding jump for as long as the
	 * victim stayed there. From outside that is a bot having a fit; from inside it
	 * is a controller doing exactly what it was told with an answer that meant "no".
	 *
	 * A route can be missing for perfectly ordinary reasons - the spot chosen next
	 * to somebody is inside freeze, or the only way up is a climb A* prices as
	 * impossible - so this is a state to behave differently in, not an error.
	 */
	bool m_HasRoute = false;

	// Bounded obstacle controller, kept off Apply()/the packet send path.
	CNullSim m_TravelSim;
	CNullPlanner m_TravelPlanner;
	int m_TravelStage = 0;
	bool m_TravelPrecision = false;
	CNetObj_PlayerInput m_TravelInput = {};
	int m_TravelTick = -1000;
	int m_TravelHookState = -1;
	int m_TravelTarget = -1;
	vec2 m_TravelWaypoint = vec2(0.0f, 0.0f);

	/**
	 * What the enemies could do to us, and where it is consulted.
	 *
	 * The safety story of this file is still exactly what it was: this component
	 * does not protect itself, god mode does. What this adds is not protection, it
	 * is a preference between places - and the difference matters, because the two
	 * fail in opposite ways and only one of them can be fixed here.
	 *
	 * God mode reacts, and a reaction needs ticks. Against a tile it has them: a
	 * tile does not move, so the watch counts down while the tee is still walking.
	 * Against a person it often has none - they pick the moment, and at close range
	 * the moment and the consequence are the same tick. Making the survival machine
	 * paranoid enough to cover that would ruin it for everything else, which is why
	 * the answer is not there. The answer is to not have been standing there.
	 *
	 * So: every spot this mode is thinking of standing on gets asked how suddenly
	 * somebody could kill us on it, and the answer is a weight among the other
	 * weights rather than a veto. It is a comparison, always - the worst spot around
	 * somebody still loses to the second worst, and that is what keeps a lookahead
	 * from turning into cowardice.
	 */
	CNullThreat m_Threat;

	/** What the spot it settled on is exposed to, for the drawing. */
	float m_Exposure = 0.0f;

	/**
	 * The thing the victim is being carried towards, kept between ticks.
	 *
	 * This used to be recomputed from scratch every tick as "the nearest hazard to
	 * them", and that is a fine way to find one and a terrible way to keep one. A
	 * victim being dragged moves, and the moment a different patch of freeze becomes
	 * marginally nearer, the objective flips - and everything downstream of it flips
	 * with it: which side to stand on, which weapon that side argues for, and
	 * whether a shot is allowed to go out at all.
	 *
	 * That is the whole of "the combos are sometimes there and sometimes not". They
	 * are not a sequence anybody wrote down and they should not be; they appear when
	 * several ticks in a row agree about where somebody is being taken, and they
	 * stop appearing the moment that agreement is re-derived fifty times a second
	 * from a tie-break.
	 *
	 * So the objective is chosen once and kept while it is still there and still
	 * near them, and it is only given up for something clearly better rather than
	 * for something nearer by a pixel.
	 */
	vec2 m_Goal = vec2(0.0f, 0.0f);
	bool m_HasGoal = false;

	/**
	 * Ticks left of a deliberate release, so that letting go means something.
	 *
	 * A rope dropped for a single tick is a rope that was never dropped: the key is
	 * back on the next one and it catches them again before they have moved a body
	 * length. So a release is owed ticks the same way a throw is - the symmetry god
	 * mode already found for its own cuts.
	 *
	 * Two things set it, and both are about the same physical fact: the drag pulls
	 * them towards the tee at six times what it costs to hold on, so while the
	 * objective is behind the tee the rope is help, and the instant they are already
	 * travelling into it the rope is the only thing in the way.
	 */
	int m_Fly = 0;

	/**
	 * The victim's velocity, averaged rather than sampled.
	 *
	 * Two things read it - where the rope is thrown, and where the route is asked to
	 * go - and both of them are ruined by the same property of the raw number: a tee
	 * landing, bouncing or being dragged changes velocity sign between two ticks. The
	 * rope then aims along a direction that lasted one tick and misses; the route is
	 * handed a goal that moved and recomputes, and a recompute that fails empties the
	 * route entirely.
	 *
	 * It is an average and is never treated as a prediction. What it says is what they
	 * have been doing, not what they did in the last fiftieth of a second.
	 */
	vec2 m_TheirVel = vec2(0.0f, 0.0f);

	/**
	 * Which half of the fight the objective was chosen for.
	 *
	 * The objective belongs to a phase and the two phases want opposite things -
	 * see Objective(). Keeping one across the change is the commitment working
	 * against the thing it exists to protect: carrying a frozen tee back towards
	 * the puddle that froze them is a perfectly stable, perfectly useless plan.
	 */
	bool m_GoalCarry = false;

	/**
	 * The fire counter as it last went out, and which weapon the next shot is for.
	 *
	 * The second one is the alternation. After a hammer the shared reload timer is
	 * only six ticks, so the cheapest way to land a grenade is to hammer first -
	 * which means the choice of weapon is not a function of the distance alone, it
	 * has a memory.
	 */
	int m_LastFire = 0;
	int m_Want = -1;

	/** What Think() decided, sent by Apply() and watched by god mode. */
	int m_PlannedFireBase = 0;
	CNetObj_PlayerInput m_Wanted = {};

	/**
	 * How long the victim has been frozen AND standing in the freeze, in ticks.
	 *
	 * Both halves, because they are different situations and only one of them is
	 * over. Somebody frozen who bounced back out onto safe ground is still very much
	 * a fight - they thaw in a second and carry on. Somebody sitting in the freeze
	 * has already lost, and every tick spent on them from there is spent on nobody.
	 */
	int m_Buried = 0;
	int m_BuriedTick = -1;

	/**
	 * Which side of the victim to stand on, when there is a reason to prefer one.
	 *
	 * The reason is a fact about the hammer that is easy to miss: FireWeapon does
	 * not use the aim at all when it swings. The force is normalize(target - self)
	 * plus a bias upward, so WHERE YOU ARE STANDING IS THE AIM. A blast is the same
	 * shape - it pushes out from where it lands - so both weapons throw people
	 * directly away from the attacker.
	 *
	 * Which means the difference between hitting somebody and killing them is
	 * approach side, and nothing else.
	 */
	vec2 m_Approach = vec2(0.0f, 0.0f);
	bool m_HasApproach = false;

	/**
	 * Which weapon the chosen side argues for, or -1 for no opinion.
	 *
	 * A side and a weapon are one decision rather than two. Above somebody with
	 * freeze under them, the grenade is the only thing that pushes down and the
	 * hammer would undo the position by throwing them back up past you; beside
	 * somebody with freeze to one side, the hammer is exactly right. Choosing the
	 * side without choosing the weapon leaves the second half to a distance test
	 * that knows nothing about why the tee went there.
	 */
	int m_Prefer = -1;

	/**
	 * Where the victim is meant to end up, as a direction, and whether there is one.
	 *
	 * This is the objective, and naming it as such is the whole of this pass. Hitting
	 * somebody is not the goal - it is one of three ways of moving them, and not the
	 * best one. The hook drags continuously and gamecore gives the hooked player six
	 * times the force it gives the one holding the rope, so the strongest thing in
	 * the repertoire is "be where you want them to go and hold on".
	 *
	 * Once the objective is written down, two things that used to be separate become
	 * the same question. Which side to stand on is: which side hauls them that way.
	 * And whether to swing at all is: does this impulse move them that way - because
	 * a hammer pushes them AWAY from the attacker, so hitting somebody while dragging
	 * them undoes the drag with the tee's own hand.
	 */
	vec2 m_Push = vec2(0.0f, 0.0f);
	bool m_HasPush = false;

	/** Once a tick rather than once a frame, like every decision in this client. */
	int m_ThinkTick = -1;
	bool m_WasHandsOff = false;
	int m_HandsOffSlot = -1;

	void Think();
	// Chooses a victim by the given mode. The category modes filter to warlist members;
	// PICK_SAME_AS_MAIN is resolved in Think(), not here.
	int Pick(int ClientId, vec2 From, vec2 Crosshair, int Mode) const;

	/**
	 * The nearest thing near the victim worth throwing them into.
	 *
	 * Freeze and kill tiles both, scanned over the tile grid around them. Returns
	 * false when there is nothing within reach, which is the honest answer on open
	 * ground and means the approach has no side to prefer.
	 */
	bool Hazard(vec2 Near, float Radius, vec2 *pAt) const;

	/**
	 * Whether somebody put in this tile stays in it.
	 *
	 * A kill tile always. Freeze only when there is something solid under it within
	 * a few tiles of falling: freeze with open air below is somewhere a tee drops
	 * through and thaws out of, and freeze with a floor below is somewhere it lands,
	 * stops, and is re-frozen by the tile it is lying on for as long as it lies
	 * there. The first is an inconvenience and the second is the end of somebody.
	 */
	bool Holds(vec2 At) const;

	/**
	 * The best thing near somebody to put them into.
	 *
	 * Two tiers and never a blend, because "how far" and "how sure" do not share a
	 * unit: a patch of freeze beats a stray tile of it, and among equals the nearer
	 * one wins. And nothing behind a wall, because nothing anybody does to a tee on
	 * this side of a wall moves them through it.
	 *
	 * `MustHold` is the whole difference between the two halves of a fight and is
	 * decided by the caller, not here.
	 */
	bool Grave(vec2 Near, float Radius, bool MustHold, vec2 *pAt) const;

	/**
	 * Picks which side of the victim to fight from, and which weapon that side
	 * argues for.
	 *
	 * There are two facts under this and both come out of FireWeapon rather than out
	 * of taste.
	 *
	 * The first is that a hammer does not read the crosshair at all. The impulse it
	 * applies is normalize(Dir + (0, -1.1)) where Dir points from the attacker to the
	 * target - so where you stand IS the aim.
	 *
	 * The second follows from that vector and is sharper than it looks: the upward
	 * bias is larger than the unit direction, so the sum can never point downward
	 * from any standing position at all. Solve it and the quadratic has no positive
	 * root for a downward push. A HAMMER CANNOT THROW ANYBODY DOWN. Which means the
	 * old idea - stand opposite the freeze and swing - is right only for freeze that
	 * is beside or above them, and is simply impossible for freeze below. There the
	 * tool is the grenade, whose blast pushes out from where it lands, so the answer
	 * is to get ABOVE them and put it on their head.
	 *
	 * And the side has to be survivable for us, not merely effective on them. The
	 * candidates are scored on both, which is what stops the bot gluing itself under
	 * somebody with a floor of freeze beneath it in order to land a hit it could have
	 * landed from on top.
	 */
	bool ChooseStand(vec2 Pos, vec2 At, float StandOff, bool Dragging, bool Frozen, vec2 *pStand, int *pPrefer);

	/**
	 * The thing the victim is being taken to, chosen once and then kept.
	 *
	 * Wraps Grave() with the two things it does not decide for itself: which half
	 * of the fight this is, and a memory.
	 *
	 * The half decides everything. WHILE THEY ARE PLAYING every tile of freeze is
	 * the objective, because freezing them is what has to happen first and nothing
	 * else matters until it does. ONCE THEY ARE FROZEN it inverts: more freeze does
	 * nothing to somebody already in it, and the freeze they are in is one they thaw
	 * out of in a second, so the only objective left is somewhere they STAY.
	 *
	 * And the memory, for the reason in m_Goal: without one the objective is
	 * re-derived every tick from a nearest test, and a nearest test between two
	 * similar candidates is a coin.
	 */
	bool Objective(vec2 At, bool Frozen, vec2 *pAt);

	/**
	 * A direction with something at the end of it worth throwing a rope at.
	 *
	 * The old transport throw aimed at the route and hoped. A rope aimed into open
	 * air is not a miss that costs nothing - it is the next several ticks, because a
	 * hook that is not idle cannot be thrown again until it has been let go of and
	 * come back. So a bot that throws at empty space is a bot with no rope, exactly
	 * when it is trying to get somewhere.
	 *
	 * Asking the collision is exact and it is what the survival planner has always
	 * done: cast a ray, and only offer the ones that reach something. On top of that
	 * two conditions that are about this job rather than about hooking in general -
	 * the pull must not drag the tee through freeze on the way, and it must be worth
	 * something, which for a rope means upward or onward and never downward, since
	 * gravity does downward for free.
	 */
	bool Anchor(vec2 Pos, vec2 Toward, float HookLength, vec2 *pAim) const;
	void Navigate(int ClientId, int Tick, vec2 Waypoint, vec2 At, bool PreviousJump, CNetObj_PlayerInput *pInput);
	bool TravelShotSafe(int ClientId, const CNetObj_PlayerInput &Input);

	static void ConLock(IConsole::IResult *pResult, void *pUserData);
};

#endif
