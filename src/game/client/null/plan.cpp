// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "plan.h"

#include "flypath.h"
#include "parallel.h"
#include "sim.h"

#include <base/math.h>
#include <base/mem.h>

#include <engine/shared/config.h>

#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace {

// This is diagnostic accounting, not an input to search decisions. Publishing
// once per rollout avoids every physics step contending on one cache line.
class CLocalSimTicks
{
	std::atomic<int> &m_Total;
	int m_Count = 0;
public:
	explicit CLocalSimTicks(std::atomic<int> &Total) : m_Total(Total) {}
	CLocalSimTicks(const CLocalSimTicks &) = delete;
	CLocalSimTicks &operator=(const CLocalSimTicks &) = delete;
	~CLocalSimTicks() { if(m_Count) m_Total.fetch_add(m_Count, std::memory_order_relaxed); }
	void Tick() { ++m_Count; }
};

bool OnFreezeGround(CNullSim *pSim)
{
	if(!pSim->Char()->IsGrounded())
		return false;
	const int Index = pSim->Collision()->GetMapIndex(pSim->Char()->m_Pos);
	return pSim->Collision()->GetTileIndex(Index) == TILE_FREEZE ||
		pSim->Collision()->GetFrontTileIndex(Index) == TILE_FREEZE;
}

// Two hook directions landing this close together reach the same place.
constexpr float HOOK_TARGET_MERGE_DISTANCE = 24.0f;

// How far in front of the tee an aim point is placed. Only the direction is
// used by the server.
constexpr float AIM_DISTANCE = 100.0f;

// The five internal planner cost weights (terminal error, terminal speed, progress, lateral, and the
// error-ramp floor) are Layer 6 tuning: they now come from the server-delivered licence module, not
// this binary, so an offline / gate-patched client cannot read the real numbers. They live on the
// CNullGoal (m_TerminalErrorWeight, ...), set by god mode and fly mode from the module every plan; see
// ANTI_TAMPER_STATUS.md B.1. Only the constants that are NOT protected remain below.

// How close to the hold spot arrival damping starts to apply.
constexpr float ARRIVAL_RADIUS = 60.0f;

// What a jump costs. A ground jump is nearly free because landing gives it
// straight back; an air jump is a finite resource that does not return until
// the tee touches down, and spending one to gain a moment of height is how a
// controller ends up bouncing in place forever.
//
// Without this the search is right to keep jumping: over a short lookahead a
// jump pays off on the very next tick while a hook has to be released, thrown
// and flown before it does anything, so hooking never gets to show its worth.
// Bouncing also sits the tee lower than the point it is aiming at, because the
// average height of a bounce is below its peak.
constexpr float GROUND_JUMP_COST = 40.0f;
constexpr float AIR_JUMP_COST = 900.0f;

// How long a move is applied before the tee coasts. 0 means the whole lookahead.
//
// Three ticks is useless for a throw - one tick goes on the release, leaving two
// of flight, and the hook only reaches about two hundred units of its three
// hundred and eighty before the button comes back up. But it is exactly what a
// small sideways correction wants, and it is what threading a one tile gap is
// made of. So the short pulse stays and throws simply are not generated for it.
//
// A single tick is the smallest thing the tee can be asked to do, and without it
// the least the controller could commit to was three - which for something being
// re-planned every tick is not a correction but a lunge. Holding station is made
// of nudges, and this is the nudge. It is nearly free to offer: throws are not
// generated below MIN_THROW_PULSE, so the whole extra pulse is a dozen moves
// rather than the fifty a throwing pulse costs.
// The longest commitment on offer used to be 0, the whole lookahead, and the only
// pulses long enough to throw a hook at all were that and eight. So every hook a
// rescue threw was held for at least eight ticks, which does not hold a position -
// it flies the tee to whatever the hook caught. Holding station is a tug, not a
// journey.
//
// Replacing 0 with 5 costs nothing: the count is the same, the longest hold drops
// from the full lookahead to eight, and a hook can now be thrown and let go of
// again inside five - which for anything within a couple of hundred units is a
// touch on the rope rather than a ride up it. Nothing needs the whole lookahead
// anyway when the whole plan is rebuilt on the next tick.
// The 0 is back, and it means the whole lookahead - a plan that never hands
// back inside the window it is judged over.
//
// It was dropped when handing back was modelled as coasting, where a long hold
// bought nothing but a longer ride. Now that the end of a pulse honestly means
// the player's keys resume, every short pulse is judged partly on their input,
// and if theirs is what the trouble is made of then the short ones are all
// fatal. Committing fully has to be sayable, or the search is left choosing
// between ways of handing the tee back into the thing it was saving it from.
constexpr int aPULSES[] = {1, 3, 5, 8, 12, 0};

// Throws are generated against this one only, named rather than "the last in the
// list" so that adding a pulse cannot silently move them onto it. Eight ticks is
// long enough for a rope to fly and bite; the whole lookahead is a journey.
constexpr int THROW_PULSE = 8;

// How long a thrown hook is held before it is let go of, independently of how
// long the tee goes on steering. 0 means it is never let go of inside the
// lookahead.
//
// Three is a tap: the hook goes out, bites on whatever is close, pulls once, and
// the tee still has its hands free. Six is a pull. Never is what every throw used
// to be, and is kept for the times when hanging there is the whole point.
//
// Nothing longer is offered because nothing longer is wanted. Defending a
// position is a tap on the rope; a hook held for the length of a plan is a ride
// to wherever it landed, and the tee arrives somewhere it never chose with a
// speed somebody now has to deal with.
constexpr int aHOOK_RELEASES[] = {3, 6, 0};
constexpr int aTRAVEL_HOOK_RELEASES[] = {3, 4, 5, 6, 0};
constexpr int aFAST_HOOK_RELEASES[] = {3, 6, 9, 0};
constexpr int MIN_THROW_PULSE = 5;

// Where the lookahead stops, the tee is still moving, and the cost function
// stops looking. That edge is a real blind spot: a plan can score beautifully
// for every tick it is judged on and be a tick away from landing in freeze.
//
// The fix is not more lookahead - carrying one held input further out is a
// fiction, and pretending the tee stops playing is what makes long horizons
// refuse everything. What is not a fiction is the velocity the plan ends with.
// Momentum is already decided; where it points is a fact about the trajectory,
// not a guess about what will be pressed next.
//
// So it is priced, not forbidden. Momentum can be fought - that is what the hook
// is for - so heading somewhere bad is expensive rather than fatal, and the
// price falls off the further away it is.
constexpr float MOMENTUM_MIN_SPEED = 2.0f;
constexpr int MOMENTUM_TICKS = 14;
constexpr float MOMENTUM_MAX_REACH = 480.0f;
constexpr float MOMENTUM_HAZARD_PENALTY = 200000.0f;
constexpr float MOMENTUM_STEP = 16.0f;

// Below this, and with the tee standing on something, the coast check is not
// asked: a plan that finishes at rest on the ground ends where it already is.
//
// Being airborne overrides it however slow the tee is, and that is the whole
// difference between a settled plan and the top of a jump. At the apex the speed
// is nearly nothing and everything after it is a fall, so a speed gate alone
// looks at the one moment a jump seems harmless and misses what it costs. That
// is why "jump" kept coming out as the first answer to everything: the price of
// where it puts the tee was never being read.
constexpr float COAST_MIN_SPEED = 8.0f;

// What pressing a key the player is not pressing costs, against the 1 charged for
// contradicting one they are.
//
// These are not the same imposition and charging them alike is what makes a
// rescue timid at the exact moment it has the most freedom. Holding nothing is
// not an instruction to do nothing - it is the absence of an instruction, and
// there is nothing there to respect. Under the old flat price a tee with no keys
// down had every rescue charged the full rate for touching anything, so doing
// nothing won on price and the tee stood still and died with its hands empty.
//
// Not zero, because a rescue that grabs the controls for no reason is still worth
// avoiding - just cheap enough that a vacuum is not defended like a request.
constexpr float DEVIATION_ADDITION = 0.25f;

// And one key is not another. This is the whole ladder, and since deviation
// became the objective rather than a price, the order of these rungs IS the
// order in which a rescue reaches for things.
//
// Ranked by what a thing costs the tee rather than by how loud it is. Changing
// where somebody is walking - including stopping them - builds nothing and is
// undone by the next tick, so it is nearly the smallest thing on offer even
// though it contradicts them. A ground jump comes straight back on landing. A
// hook decides not where the tee avoids dying but where it ends up. An air jump
// is gone until the tee touches down, which makes it the one thing a rescue can
// spend that the next rescue cannot get back.
//
// Getting this backwards is not subtle. Charging a contradicted direction 1.0
// while an uninvited jump cost 0.5 made jumping cheaper than stopping, so in a
// corridor the answer to everything was the air jump and left and right went
// unused - which is exactly what came back as "it double jumps far too much"
// and "left and right do not protect me in tight places".
constexpr float DEVIATION_DIRECTION_CUT = 0.5f;
constexpr float DEVIATION_ADD_JUMP = 0.75f;
constexpr float DEVIATION_ADD_HOOK = 1.0f;
constexpr float DEVIATION_ADD_AIR_JUMP = 1.5f;

// Deep freeze cannot be cleared by an unfreeze tile - it needs somebody else to
// come and save you - so for a run it is terminal. It is still better than being
// dead, which is why it is a price and not a ban.
constexpr float DEEP_FREEZE_MULTIPLIER = 40.0f;

// What a tick spent merely NEAR freeze costs, as a fraction of a tick spent in it.
//
// A quarter, and the bound at each end is what picked it. High enough that between
// two ways back to the same spot the one with room wins outright; low enough that
// four ticks of walking past freeze can never outbid one tick of being frozen,
// which would invert the very thing the price exists to say.
constexpr float NEAR_FREEZE_FRACTION = 0.25f;

// How far a rescue may leave the tee from where it found it before the travel
// price applies. One tile, because a tile is the scale the player is playing at:
// under it nothing has really moved, and a term that bites inside it would be
// asking the tee to hold a position to the pixel.
constexpr float TRAVEL_SLACK = 32.0f;

// Where a two part step turns around.
//
// One point was all there was, halfway, and halfway is not where most corrections
// happen. A jab is a tick out and the rest of the window back; a brake is most of
// the window out and a tick against it at the end. Neither could be said, so
// anything shaped like one had to be answered with the rope - which is most of
// what "it reaches for the hook when a step would do" actually was.
//
// Three points rather than a sweep. The count is what the search costs, and these
// are the three that mean different things: the jab, the even split, and the
// brake. Duplicates are dropped, so a short pulse quietly offers fewer.
int FlipPoints(int Pulse, int (&aOut)[3])
{
	const int aCandidates[] = {1, Pulse / 2, Pulse - 1};
	int Count = 0;
	for(const int At : aCandidates)
	{
		if(At < 1 || At >= Pulse)
			continue;
		bool Duplicate = false;
		for(int i = 0; i < Count; i++)
			Duplicate = Duplicate || aOut[i] == At;
		if(!Duplicate)
			aOut[Count++] = At;
	}
	return Count;
}

// How many surfaces a grenade is offered at.
//
// Every one of them is a real surface a ray already reached, so they are all
// places a shell can actually hit; the cap is only there to keep the extra
// rollouts bounded. The nearest ones are the useful ones anyway - a blast is
// worth something because it is close, and the throw list is built outwards.
constexpr int MAX_GRENADE_AIMS = 8;

// How the two halves of a move's claim on the player are packed into one number
// so that a band of equal claims is a run of equal numbers. Both halves count
// quarter-keys and the largest either reaches is a couple of dozen, so the room
// is not close to being an argument.
constexpr int CLAIM_STRIDE = 4096;

} // namespace

void CNullPlanner::Build(const CCollision *pCollision, vec2 Pos, float HookLength, int HookState, bool CanJump, int NumAngles, bool AllowThrow, bool TravelTurn, bool PreciseHook, bool FastTravel)
{
	m_pCollision = pCollision;
	m_vMoves.clear();
	m_vHits.clear();
	m_NumWeaponMoves = 0;
	if(pCollision == nullptr)
		return;

	// Every direction a ray actually reaches something hookable. Asking the
	// collision is exact, and it keeps the list to the throws that can physically
	// connect instead of a fan of angles into empty space.
	//
	// Deduplicated by where the ray lands, not by the direction it was cast in.
	// Dozens of rays sweeping one flat wall all arrive at the same place and are
	// the same option; treating them as separate multiplies the work with no
	// extra reach.
	std::vector<vec2> vAims;
	NumAngles = std::max(4, NumAngles);
	for(int i = 0; i < NumAngles; i++)
	{
		const float Angle = 2.0f * pi * i / NumAngles;
		const vec2 Direction(std::cos(Angle), std::sin(Angle));

		vec2 Hit;
		if(pCollision->IntersectLineTeleHook(Pos, Pos + Direction * HookLength, &Hit, nullptr) == 0)
			continue;

		const bool Duplicate = std::any_of(m_vHits.begin(), m_vHits.end(),
			[&](vec2 Existing) { return distance(Existing, Hit) < HOOK_TARGET_MERGE_DISTANCE; });
		if(Duplicate)
			continue;

		m_vHits.push_back(Hit);
		vAims.push_back(Direction);
	}

	const bool Attached = HookState == HOOK_GRABBED || HookState == HOOK_FLYING;
	const bool ReleaseFirst = HookState != HOOK_IDLE;

	for(const int Pulse : aPULSES)
	{
		if(Pulse == 12 && !TravelTurn)
			continue;
		for(int Direction = -1; Direction <= 1; Direction++)
		{
			// A jump with nothing left to jump with is not a different move, it is
			// the same move costing twice the search.
			for(int Jump = 0; Jump <= (CanJump ? 1 : 0); Jump++)
			{
				CMove Move;
				Move.m_Pulse = Pulse;
				Move.m_Direction = Direction;
				Move.m_Jump = Jump;

				Move.m_HookMode = HOOK_NONE;
				m_vMoves.push_back(Move);

				if(Attached)
				{
					Move.m_HookMode = HOOK_KEEP;
					m_vMoves.push_back(Move);
				}

				// The same again, reversing partway through. A step out and a step
				// back is the smallest complete manoeuvre a tee has and it was not in
				// the repertoire at all, so anything needing one had to be answered
				// with a hook - which is most of why the rope got reached for so
				// often. Only where there is a second half to reverse into, and only
				// for a direction there is something to reverse.
				//
				// At more than one point, because where the turn happens is what the
				// manoeuvre is. Reversing after a tick is a jab away from something
				// and back; reversing at the end is a brake against speed the first
				// part built. Offered halfway only, both of those had to be spelled
				// with a rope instead.
				if(Direction != 0 && Pulse >= 2)
				{
					int aFlips[3];
					const int Flips = FlipPoints(Pulse, aFlips);
					for(int i = 0; i < Flips; i++)
					{
						Move.m_FlipAt = aFlips[i];
						Move.m_HookMode = HOOK_NONE;
						m_vMoves.push_back(Move);
						if(Attached)
						{
							Move.m_HookMode = HOOK_KEEP;
							m_vMoves.push_back(Move);
						}
					}
					Move.m_FlipAt = 0;
				}

				// Throws are generated once, against the longest pulse, and vary
				// by when the hook is let go of instead.
				//
				// Tying the hook to the pulse tied it to the steering: a short
				// pulse meant a short tug and no control afterwards, a long one
				// meant control and a hook held so long it stopped being a tug and
				// became a ride to wherever the hook landed. Neither is what
				// holding a position is made of, which is a pull and then a hand
				// still on the keys.
				//
				// Kept apart, a throw is a hook held for four ticks while the tee
				// goes on steering for the rest - and the search gets to choose
				// how long the pull lasts without also choosing to stop playing.
				if(Pulse != THROW_PULSE || !AllowThrow)
					continue;

				Move.m_HookMode = HOOK_THROW;
				Move.m_ReleaseFirst = ReleaseFirst;
				const int NumReleases = PreciseHook ? (int)std::size(aTRAVEL_HOOK_RELEASES) :
					(FastTravel ? (int)std::size(aFAST_HOOK_RELEASES) : (int)std::size(aHOOK_RELEASES));
				for(int ReleaseIndex = 0; ReleaseIndex < NumReleases; ++ReleaseIndex)
				{
					const int Release = PreciseHook ? aTRAVEL_HOOK_RELEASES[ReleaseIndex] :
						(FastTravel ? aFAST_HOOK_RELEASES[ReleaseIndex] : aHOOK_RELEASES[ReleaseIndex]);
					// In fast wide-map travel, a timed hook swing (3/6/9 ticks) keeps A/D
					// held through the full horizon (Pulse = 0) instead of dropping direction at tick 8.
					Move.m_Pulse = (FastTravel && Release > 0 && Direction != 0) ? 0 :
						(TravelTurn && Release == 0 ? 0 : Pulse);
					Move.m_HookRelease = Release;
					for(const vec2 &Aim : vAims)
					{
						Move.m_Aim = Aim;
						m_vMoves.push_back(Move);
					}
				}
			}
		}
	}
}

void CNullPlanner::BuildDefensive(vec2 Pos, bool Grenade, const vec2 *pHammerTarget, bool CanJump, int ActiveWeapon, int ReloadTicks)
{
	// A shot is fired on the first tick or not at all.
	//
	// There is no version of this where waiting is better. These moves exist for
	// the moments where a tick is the whole margin - being thrown, being hammered,
	// arriving somewhere at speed with nothing in reach - and a plan that fires on
	// tick four is a plan that has already let three of them go. Delaying it would
	// also multiply the move list by the number of delays for no reach the search
	// does not already have, since the next tick gets its own search anyway.
	//
	// Whether the shot actually happens is not decided here. The weapon has to be
	// switched to, the reload timer has to be clear and the shell has to fly and
	// hit something; all of that is the physics' answer, given while the move is
	// played out. A move whose shot never left the barrel simply scores as the
	// move without it.
	// A weapon that is not in hand is a switch, and the switch decides when the shot can
	// go out. The earliest a switched weapon can fire is the tick its reload runs to zero
	// - that is when the engine actually performs the swap - and the fire is one press
	// (FIRE_STEP counts as exactly one, whatever the button was doing), so a press spent
	// before the swap lands is a press wasted with no second edge behind it. So the press
	// waits for the reload to clear, for the full-auto grenade and the edge-fired hammer
	// alike. A tick's error either way costs nothing: god mode re-plans every tick, and
	// the next plan has the reload one lower and schedules it afresh. In hand there is no
	// switch and the shot goes out on tick zero exactly as before.
	const auto SwitchOf = [&](int Weapon) { return Weapon == ActiveWeapon ? -1 : Weapon; };
	// A switch does not take on the tick it is asked for. The engine reads the wanted
	// weapon out of m_Input, which OnPredictedInput sets AFTER OnDirectInput has already
	// run the switch for this tick - so the request is always acted on one tick late, and
	// a shot fired on tick zero leaves the weapon still in hand. So the press waits: a
	// tick at least, for the swap to register, and longer if the reload has not run out.
	// An in-hand weapon has no switch and fires on tick zero as before.
	const auto FireTickOf = [&](int Weapon) { return Weapon == ActiveWeapon ? 0 : std::max(1, ReloadTicks); };

	const auto AddFor = [&](int Weapon, vec2 Aim) {
		for(int Direction = -1; Direction <= 1; Direction++)
		{
			for(int Jump = 0; Jump <= (CanJump ? 1 : 0); Jump++)
			{
				CMove Move;
				// The whole lookahead: after the blast the tee is in the air with
				// somewhere to be, and cutting the input short there throws away the
				// steering that makes the shot worth taking.
				Move.m_Pulse = 0;
				Move.m_Direction = Direction;
				Move.m_Jump = Jump;
				Move.m_HookMode = HOOK_NONE;
				Move.m_Weapon = Weapon;
				Move.m_FireAim = Aim;
				Move.m_SwitchTo = SwitchOf(Weapon);
				Move.m_FireTick = FireTickOf(Weapon);
				m_vMoves.push_back(Move);
				m_NumWeaponMoves++;
			}
		}
	};

	if(Grenade)
	{
		// Straight down first. It is the one aim that does not depend on there
		// being anything nearby to bounce off, and it is the shot that buys height,
		// which is what the trouble usually needs.
		AddFor(WEAPON_GRENADE, vec2(0.0f, 1.0f));

		// Nearest surfaces first, which is what the cap was always meant to keep and
		// never did. m_vHits comes out of Build() in order of the angle each ray was
		// cast at, so taking the first eight took a contiguous arc of directions -
		// everything from one side of the tee - and threw away the rest whatever was
		// there. For a hook that hardly matters, since any surface in reach is an
		// anchor. For a blast it is the whole thing: the force falls off with
		// distance, so a shell that lands far away is a shot that does nothing, and
		// a near surface on the discarded side was exactly the one worth having.
		std::vector<std::pair<float, vec2>> vAims;
		vAims.reserve(m_vHits.size());
		for(const vec2 &Hit : m_vHits)
		{
			const vec2 Delta = Hit - Pos;
			const float Length = length(Delta);
			if(Length < 0.001f)
				continue;
			vAims.emplace_back(Length, Delta / Length);
		}
		std::sort(vAims.begin(), vAims.end(),
			[](const auto &Left, const auto &Right) { return Left.first < Right.first; });

		const int Aims = std::min((int)vAims.size(), MAX_GRENADE_AIMS);
		for(int i = 0; i < Aims; i++)
			AddFor(WEAPON_GRENADE, vAims[i].second);
	}

	// Hammering back.
	//
	// Someone standing on top of us is the case a hook cannot answer: there is no
	// room to throw one and no time to fly it. A hammer is instant and it moves
	// them, which is the whole problem solved. It also moves us, which is why it
	// is offered rather than applied - the rollout is what says whether the pair
	// of us ends up better or worse placed.
	if(pHammerTarget != nullptr)
	{
		const vec2 Delta = *pHammerTarget - Pos;
		const float Length = length(Delta);
		if(Length >= 0.001f)
			AddFor(WEAPON_HAMMER, Delta / Length);
	}
}

CNetObj_PlayerInput CNullPlanner::InputFor(const CMove &Move, const CNetObj_PlayerInput &Held, int Tick, bool HandBack) const
{
	CNetObj_PlayerInput Input = Held;
	// Jump is an edge, not a state: holding it down does not jump twice.
	Input.m_Jump = Tick == 0 ? Move.m_Jump : 0;

	if(Move.m_Weapon >= 0)
	{
		// A switch, when the weapon planned with is not the one in hand. Asked every
		// tick, not just the first, because the tick it lands on is decided by the
		// reload timer, not by us - and a request made on a tick the reload has not
		// freed is simply carried until it can. A switch to a weapon the character does
		// not believe it has is declined silently by the engine, which is exactly the
		// safety that lets a move be offered without first proving the tee owns it. When
		// the weapon is already in hand m_SwitchTo is -1 and nothing is asked, so an
		// in-hand shot plans identically to before.
		if(Move.m_SwitchTo >= 0)
			Input.m_WantedWeapon = Move.m_SwitchTo + 1;

		Input.m_TargetX = (int)(Move.m_FireAim.x * AIM_DISTANCE);
		Input.m_TargetY = (int)(Move.m_FireAim.y * AIM_DISTANCE);
		if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
			Input.m_TargetX = 1;

		// Stepped once, when the shot is due, and then left alone. The counter is read
		// as the difference between consecutive inputs, so holding the stepped value is
		// precisely what makes this one shot instead of one per tick. m_FireTick is when
		// to step it: zero for an in-hand shot or a full-auto grenade whose held fire
		// re-fires itself after the swap, later for a hammer whose one press has to land
		// on the tick the switch completes rather than be spent mid-swap.
		if(Tick >= Move.m_FireTick)
			Input.m_Fire = Held.m_Fire + CNullPlanner::FIRE_STEP;
	}

	// Past the end of the pulse, whatever really happens next.
	//
	// Modelling it as nothing was once the plan grading itself on a promise it did
	// not keep, and a recording showed exactly what that cost. Eight consecutive
	// ticks with god mode steering, sending the player's own d, while the window
	// counted 8, 7, 6, 5, 4, 3, 2, 1 and the tee walked into the freeze. Every one
	// of those ticks the search had found that "press right once, then stop"
	// survives - true, and it never stopped, because only the first tick was ever
	// sent and the next tick asked the same question and pressed right again.
	//
	// The promise is kept now. A move with a pulse is owed the whole window it was
	// judged over, tail included, and the tail is a release - which is the one
	// thing this controller can always carry out, and already does for a cut. So
	// "press right once, then stop" really does stop.
	//
	// Handing back to the player's keys instead is the other reading, and it is not
	// the pessimistic one so much as the one that assumes god mode will do the
	// thing it has just decided not to do. What it buys is that every short touch
	// is judged as though the tee were let go into the trouble a tick later, so all
	// of them fail and only the long commitments are left - and a long commitment
	// is precisely what carries the tee somewhere it never chose. Kept as a switch
	// because the failure it guards against is real; off because the guard is now
	// the commitment rather than the fiction.
	//
	// Fly mode has always coasted here, for a different reason: there the player is
	// steering a marker rather than the tee, so their keys were never a candidate.
	if(Move.m_Pulse > 0 && Tick >= Move.m_Pulse)
	{
		if(!HandBack)
		{
			Input.m_Direction = 0;
			Input.m_Hook = 0;
		}
		return Input;
	}

	// One way and then the other, which is what a correction actually looks like.
	Input.m_Direction = Move.m_FlipAt > 0 && Tick >= Move.m_FlipAt ? -Move.m_Direction : Move.m_Direction;

	switch(Move.m_HookMode)
	{
	case HOOK_NONE:
		Input.m_Hook = 0;
		break;
	case HOOK_KEEP:
		Input.m_Hook = 1;
		break;
	case HOOK_THROW:
		// A hook that is not idle has to be let go of for a tick before it can
		// fire again, and that release is the only way out of HOOK_RETRACTED.
		Input.m_Hook = Move.m_ReleaseFirst && Tick == 0 ? 0 : 1;
		// And let go of again on its own schedule, while the direction carries on.
		if(Move.m_HookRelease > 0 && Tick >= Move.m_HookRelease)
			Input.m_Hook = 0;
		Input.m_TargetX = (int)(Move.m_Aim.x * AIM_DISTANCE);
		Input.m_TargetY = (int)(Move.m_Aim.y * AIM_DISTANCE);
		if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
			Input.m_TargetX = 1;
		break;
	}
	return Input;
}

bool CNullPlanner::Takes(const CNetObj_PlayerInput &Player, const CNetObj_PlayerInput &Input)
{
	// A key they are holding that this one is not.
	if(Player.m_Direction != 0 && Input.m_Direction != Player.m_Direction)
		return true;
	if(Player.m_Jump != 0 && Input.m_Jump == 0)
		return true;
	if(Player.m_Hook != 0 && Input.m_Hook == 0)
		return true;

	// And their crosshair, but only while they are holding the hook. Loose, the aim
	// is where they happen to be looking; on the end of a rope it is the whole of
	// what they are doing, and a rescue that swings it has taken the fight.
	if(Player.m_Hook != 0 && (Input.m_TargetX != Player.m_TargetX || Input.m_TargetY != Player.m_TargetY))
		return true;

	return false;
}

float CNullPlanner::DeviationCost(const CNetObj_PlayerInput &Prefer, const CNetObj_PlayerInput &Input, float HookOwnership, float JumpAddition)
{
	float Cost = 0.0f;
	if(Input.m_Direction != Prefer.m_Direction)
		Cost += Prefer.m_Direction != 0 ? DEVIATION_DIRECTION_CUT : DEVIATION_ADDITION;
	if((Input.m_Hook != 0) != (Prefer.m_Hook != 0))
	{
		Cost += Prefer.m_Hook != 0 ? 1.0f : DEVIATION_ADD_HOOK;

		// Taking a hook away is not always the same size of imposition. Normally
		// it is one key like any other. When the player is holding it onto
		// somebody, it is the fight they are in the middle of, and throwing it at
		// a wall to save them costs them that fight. So it is charged for
		// separately - still a price, because being saved and losing the grip
		// beats not being saved.
		if(Prefer.m_Hook != 0 && Input.m_Hook == 0)
			Cost += HookOwnership;
	}
	// Priced by the caller, because whether this jump is the cheap one or the
	// irreplaceable one depends on whether there is ground under the tee, and that
	// is a fact about the rollout rather than about the two inputs.
	if(Input.m_Jump != 0 && Prefer.m_Jump == 0)
		Cost += JumpAddition;

	// Taking the aim away is worth mentioning but not much: it only moves the
	// crosshair, and it is unavoidable whenever the rescue is a hook.
	if(Input.m_TargetX != Prefer.m_TargetX || Input.m_TargetY != Prefer.m_TargetY)
		Cost += 0.25f;
	return Cost;
}

float CNullPlanner::HoldError(vec2 Pos, const CNullGoal &Goal)
{
	// A fence, not a spring. Inside the slack radius nothing is being asked of the
	// tee at all, so there is no gradient to chase back to the exact spot - which
	// is what made a heavier hold produce more travel rather than less.
	return std::max(0.0f, distance(Pos, Goal.m_Hold) - Goal.m_HoldSlack);
}

float CNullPlanner::HazardAhead(vec2 Pos, vec2 Velocity) const
{
	const float Speed = length(Velocity);
	if(Speed < MOMENTUM_MIN_SPEED || m_pCollision == nullptr)
		return 0.0f;

	const vec2 Direction = Velocity / Speed;
	const float Reach = std::min(Speed * MOMENTUM_TICKS, MOMENTUM_MAX_REACH);
	const int Steps = std::max(1, (int)(Reach / MOMENTUM_STEP));
	for(int i = 1; i <= Steps; i++)
	{
		const float Fraction = (float)i / (float)Steps;
		const vec2 At = Pos + Direction * (Reach * Fraction);

		// A wall is not a hazard, it is what stops the tee. Once the ray reaches
		// solid ground there is nothing further along it left to run into.
		if(m_pCollision->CheckPoint(At))
			return 0.0f;

		const int Index = m_pCollision->GetPureMapIndex(At);
		const int Tile = m_pCollision->GetTileIndex(Index);
		const int Front = m_pCollision->GetFrontTileIndex(Index);
		const bool Kills = Tile == TILE_DEATH || Front == TILE_DEATH;
		const bool Freezes = Tile == TILE_FREEZE || Front == TILE_FREEZE ||
				     Tile == TILE_DFREEZE || Front == TILE_DFREEZE;
		if(Kills || Freezes)
			return MOMENTUM_HAZARD_PENALTY * (1.0f - Fraction);
	}
	return 0.0f;
}

bool CNullPlanner::Survives(CNullSim *pSim, const CNetObj_PlayerInput &Input, int Ticks, bool FailOnFreeze, COutcome *pOutcome)
{
	*pOutcome = COutcome();
	for(int Tick = 0; Tick < Ticks; Tick++)
	{
		const bool Stepped = pSim->Step(&Input);
		const bool Gone = !Stepped || pSim->Dead() || (pSim->RejectTeleports() && pSim->InTeleport());
		if(Gone || (FailOnFreeze && pSim->Frozen()))
		{
			pOutcome->m_Ticks = Tick;
			pOutcome->m_Fatal = Gone;
			// The speed carried into the ending, which is what says whether this
			// was somewhere the tee was going or somewhere it was taken. Gone at
			// this point can mean the character no longer exists, so it is read
			// only while there is something to read it from; nothing survives
			// being dead slowly enough for it to matter.
			pOutcome->m_Speed = pSim->Alive() ? length(pSim->Char()->Core()->m_Vel) : 0.0f;
			return false;
		}
	}
	pOutcome->m_Ticks = Ticks;
	pOutcome->m_Speed = pSim->Alive() ? length(pSim->Char()->Core()->m_Vel) : 0.0f;
	return true;
}

void CNullPlanner::Evaluate(CNullSim *pSim, const CMove &Move, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, CVerdict *pVerdict, float Ceiling, std::vector<vec2> *pVisual)
{
	CLocalSimTicks SimTicks(m_SimTicks);
	*pVerdict = CVerdict();

	// A ceiling of zero means there is not one. Following a route is the one case
	// where the total can go DOWN as a rollout proceeds - progress is subtracted -
	// so the whole argument for stopping early does not hold there.
	const bool Bounded = Ceiling > 0.0f && Goal.m_pPath == nullptr;

	// A rollout with nobody to play it is not a move that scores badly, it is not a
	// move. Every caller places the simulation first and every one of them has
	// already established that the tee is there, so this cannot happen - which is
	// exactly the sort of reasoning that is right until the day it is not, and the
	// cost of being wrong here is a null dereference on the main loop.
	if(!pSim->Alive())
	{
		pVerdict->m_DeathTick = 0;
		pVerdict->m_EndsSafe = false;
		return;
	}

	// Whether there is ground under the tee right now. Decides both what a jump
	// costs and, more importantly since deviation became the objective, which rung
	// of the ladder an uninvited jump sits on.
	if(pVisual) { pVisual->clear(); pVisual->reserve(24); pVisual->push_back(pSim->Char()->m_Pos); }
	const bool Grounded = pSim->Char()->IsGrounded();

	float Cost = 0.0f;
	if(Move.m_Jump)
	{
		float AirJump = Goal.m_AirJumpCost > 0.0f ? Goal.m_AirJumpCost : AIR_JUMP_COST;
		if(!Grounded && (Goal.m_KeepMoving || Goal.m_pPath != nullptr))
		{
			// Air-jump overwrites vy = -12.0 (never adds to vy). Firing it while already rising
			// rapidly wastes up to 4+ tiles of jump height and ~25 ticks of air time.
			// Safety tier (pBestSafe) still strictly beats cost, so emergency saves stay intact.
			const float StartVelY = pSim->Char()->Core()->m_Vel.y;
			if(StartVelY < -2.0f)
				AirJump += (-StartVelY - 2.0f) * 280.0f;
		}
		float GroundJump = Goal.m_GroundJumpCost > 0.0f ? Goal.m_GroundJumpCost : GROUND_JUMP_COST;
		// Only discount pure continuous forward bunny-hops (never stopping/braking jumps
		// with Direction == 0, FlipAt > 0, or short cut-off pulses).
		if(Grounded && g_Config.m_NullHandsOffFastParkour && Goal.m_KeepMoving && Goal.m_TravelStage < 0 &&
			Move.m_Pulse == 0 && Move.m_FlipAt == 0 && Move.m_Direction != 0 &&
			Move.m_Direction * Goal.m_Steering.m_Incoming.x > 0.0f &&
			dot(pSim->Char()->Core()->m_Vel, Goal.m_Steering.m_Incoming) > 10.2f)
		{
			GroundJump = std::min(GroundJump, 15.0f);
		}
		Cost += Grounded ? GroundJump : AirJump;
	}

	// Throwing a hook is charged for the same way jumping is. Holding on to one
	// that is already attached is not: that is the state the tee is in, not
	// something it is choosing to do.
	if(Move.m_HookMode == HOOK_THROW)
	{
		Cost += Goal.m_HookThrowCost;
		if(Move.m_Aim.y > -0.10f)
			Cost += Goal.m_LowerHookCost;
	}
	if(Move.m_Jump || Move.m_HookMode == HOOK_THROW)
		Cost += Goal.m_CoastActionCost;

	// And every tick the move is held for. A pulse of 0 means the whole lookahead,
	// which is the largest commitment on offer and is charged as such.
	//
	// For a throw it is the hook that is charged rather than the steering. Holding
	// a direction costs the tee nothing it cannot change its mind about next tick;
	// holding a hook moves it, and where it ends up is the thing the next tick has
	// to live with.
	const int Commitment = Move.m_HookMode == HOOK_THROW ?
				       (Move.m_HookRelease > 0 ? Move.m_HookRelease : Horizon) :
				       (Move.m_Pulse == 0 ? Horizon : Move.m_Pulse);
	Cost += (float)Commitment * Goal.m_CommitmentCost;

	const CNetObj_PlayerInput First = InputFor(Move, Held, 0);
	if(First.m_Direction * Held.m_Direction < 0)
		Cost += Goal.m_ReverseDirectionCost;
	if(Goal.m_pPrefer != nullptr)
	{
		// Carried out whole rather than folded into the total. Every unit of it is
		// a discrete thing done to the player - a key contradicted, a key pressed
		// uninvited, the crosshair moved - and quarters are the smallest of those,
		// so the float lands on an integer and comparing levels is exact.
		const float Deviation = DeviationCost(*Goal.m_pPrefer, First, Goal.m_HookOwnership,
			Grounded ? DEVIATION_ADD_JUMP : DEVIATION_ADD_AIR_JUMP);

		// The weight is now a switch on whether the player is respected at all,
		// rather than a rate at which their keys are traded against distance. There
		// is no meaningful rate: the two are not the same kind of quantity, and
		// every attempt to price one in the other has ended with the player losing.
		if(Goal.m_PreferWeight > 0.0f)
			pVerdict->m_Deviation = (int)(Deviation * 4.0f + 0.5f);
		Cost += Deviation * Goal.m_PreferWeight;
	}

	// And what changing its own mind costs. A tie-breaker and nothing more: two
	// plans that score within rounding of each other near a wall are usually
	// mirror images, and picking a fresh winner every tick is how a tee gets pulled
	// one way and then the other by a controller that is right both times.
	// Carried as a level of its own rather than folded into the total.
	//
	// Priced, it lost. Changing a direction against what was sent last tick is half
	// a unit, which at any sane weight is tens of points, and it was being weighed
	// against position terms that deal in thousands - so it never decided anything.
	// What that looks like from outside is a recording of eight consecutive ticks
	// sending a, a, nothing, d, d, a, a, d while the window counted down to zero:
	// every one of those the cheapest move by a hair, and the sequence they make is
	// no move at all.
	//
	// As a level it sits under the player's own keys and above everything else,
	// which is exactly its standing: it may never override what somebody asked
	// for, and it should settle every question that was otherwise a coin toss.
	if(Goal.m_pContinue != nullptr)
	{
		const float Change = DeviationCost(*Goal.m_pContinue, First, 0.0f, DEVIATION_ADD_JUMP);
		pVerdict->m_Continuity = (int)(Change * 4.0f + 0.5f);
		Cost += Change * Goal.m_ContinueWeight;
	}

	// And how long the rope has already been held, for the moves that go on holding
	// it. Every other price on a hook is charged inside one plan and forgotten at
	// the replan, which is how a hook meant as a tug becomes a permanent fixture at
	// a constant price - and what it converges on is hanging off a wall, because
	// that is the cheapest stable state there is. Throwing a fresh one is untouched
	// by this; only the twentieth tick of the same one is expensive.
	if(First.m_Hook != 0)
		Cost += (float)Goal.m_HookAge * Goal.m_HookAgeCost;

	// Freeze is not death, but it is a state with a forced future: while frozen
	// the input does nothing, so nothing can be done about anything until it
	// clears. Charging per tick spent in it gives the right shape - clipping a
	// freeze corner for three ticks is cheap and is often the only line through a
	// tight space, while sitting in it for fifty is as good as over.
	int FrozenTicks = 0;
	int FrozenSince = -1;
	bool DeepFrozen = false;

	// Ticks spent standing where somebody can reach us with a hammer. Counted the
	// same way frozen ticks are, because it is the same kind of thing: a place that
	// is bad to be in, priced per tick so that passing through it stays possible
	// when passing through it is the only way.
	int HammerTicks = 0;
	int NearFreezeTicks = 0;
	int RocketTicks = 0;
	int AvoidRocketTicks = 0;
	float InteractionRisk = 0;
	bool ReachedRouteEntry = !Goal.m_Steering.m_Rejoin;

	// Ticks spent with the tee's sideways motion killed by geometry. Counted over
	// the whole plan rather than sampled at the end, because being dragged into a
	// wall and coming to rest against one look identical from the last tick alone.
	int WallTicks = 0;

	for(int Tick = 0; Tick < Horizon; Tick++)
	{
		const CNetObj_PlayerInput Input = InputFor(Move, Held, Tick);
		SimTicks.Tick();
		const bool Stepped = pSim->Step(&Input);
		if(pVisual && pSim->Alive() && pVisual->size() < 24 &&
			(Tick % std::max(1, (Horizon + 21) / 22) == 0 || Tick == Horizon - 1 || pSim->Dead() || pSim->Frozen()))
			pVisual->push_back(pSim->Char()->m_Pos);
		if(!Stepped || pSim->Dead() || (pSim->RejectTeleports() && pSim->InTeleport()))
		{
			// Fatal, but the cost accumulated up to here is still worth returning:
			// when every move is fatal it is the only thing left to choose on.
			pVerdict->m_DeathTick = Tick;
			pVerdict->m_VisualEnd = 1;
			pVerdict->m_EndsSafe = false;
			pVerdict->m_Cost = Cost;
			return;
		}

		if(Goal.m_pInteractionRisk)
			InteractionRisk = std::max(InteractionRisk, Goal.m_pInteractionRisk->At(pSim->Char()->m_Pos));
		const bool Frozen = pSim->Frozen();
		FrozenSince = Frozen ? (FrozenSince < 0 ? Tick : FrozenSince) : -1;
		if(Frozen)
		{
			// Counted as an ending when the caller is asking whether anything
			// survives at all, and merely charged for when it is asking which plan
			// is best. The same rollout answers both, so which one it is has to be
			// said rather than assumed.
			const bool OnFreezeFloor = Goal.m_RejectGroundedFreeze && OnFreezeGround(pSim);
			if(Goal.m_MustEndSafe || OnFreezeFloor)
			{
				pVerdict->m_DeathTick = Goal.m_MustEndSafe ? Tick : FrozenSince;
				pVerdict->m_VisualEnd = 2;
				pVerdict->m_EndsSafe = false;
				pVerdict->m_Cost = Cost;
				return;
			}
			pVerdict->m_EndsSafe = false;
			FrozenTicks++;
			DeepFrozen = DeepFrozen || pSim->Char()->Core()->m_DeepFrozen;
		}

		if(Goal.m_HammerCost > 0.0f && pSim->InHammerReach())
			HammerTicks++;

		if(Goal.m_AvoidRocketCost > 0.0f && pSim->InAvoidRocketReach())
			AvoidRocketTicks++;

		if(Goal.m_RocketCost > 0.0f &&
			pSim->RocketExposed(Goal.m_RocketThrow, Goal.m_RocketSpread))
			RocketTicks++;

		// Room around freeze, for the goals that have the option of doing nothing.
		//
		// Charged separately from freeze itself and at a fraction of its price, so
		// it ranks rather than bans: given two ways back to the same spot the one
		// that keeps its distance wins, and given only a close one it is still there
		// when nothing else is. Zero for every goal that must be free to pass close,
		// which is every rescue.
		if(Goal.m_FreezeClearance > 0.0f && Goal.m_FreezeCost > 0.0f &&
			pSim->NearFreeze(Goal.m_FreezeClearance))
			NearFreezeTicks++;

		// m_Colliding is set by the engine on the tick a wall takes the tee's
		// horizontal speed away, so it says "moving into geometry and stopped by
		// it" rather than merely "near a wall" - standing still on flat ground
		// never sets it.
		if(pSim->Char()->Core()->m_Colliding != 0)
			WallTicks++;
		if(Goal.m_KeepMoving && Goal.m_Steering.m_HasGate && Tick % 4 == 3)
			Cost += 0.20f * Goal.m_Steering.GateCost(pSim->Char()->m_Pos, pSim->Char()->Core()->m_Vel);

		if(!ReachedRouteEntry && distance(pSim->Char()->m_Pos, Goal.m_Steering.m_Entry) <= 24.0f)
			ReachedRouteEntry = true;

		if(Goal.m_pPath != nullptr && Goal.m_TravelStage < 0)
			continue;

		const float Weight = mix(Goal.m_ErrorRampFloor, 1.0f, (float)(Tick + 1) / (float)Horizon);
		Cost += HoldError(pSim->Char()->m_Pos, Goal) * Weight * Goal.m_HoldWeight;

		// Already dearer than the best complete answer, and everything left to add
		// is positive. Nothing this move can do from here brings it back under, so
		// the rest of the rollout is arithmetic whose result is known.
		if(Bounded && Cost >= Ceiling)
		{
			pVerdict->m_Pruned = true;
			pVerdict->m_Cost = Cost;
			return;
		}
	}

	// Everything the plan is judged on is measured here, at the moment the plan
	// ends, before the simulation is carried any further.
	const vec2 EndPos = pSim->Char()->m_Pos;
	const vec2 EndVelocity = pSim->Char()->Core()->m_Vel;
	const bool EndGrounded = pSim->Char()->IsGrounded();
	if(Goal.m_KeepMoving)
	{
		Cost += Goal.m_Steering.MomentumCost(EndPos, EndVelocity);
		Cost += Goal.m_Steering.GateCost(EndPos, EndVelocity);
		// Preserve useful forward speed even when two plans end near the same
		// waypoint. Penalize standing or reversing only while still travelling.
		const vec2 Direction = Goal.m_Steering.m_HasGate && distance(EndPos, Goal.m_Steering.m_Gate) < 56.0f ?
			Goal.m_Steering.m_GateAxis : Goal.m_Steering.m_Incoming;
		if(distance(EndPos, Goal.m_Hold) > 24.0f)
			Cost += 22.0f * std::max(0.0f, Goal.m_MinForwardSpeed - dot(EndVelocity, Direction));
	}

	// Following a route, the objective is progress along it and nothing else.
	//
	// Distance to a waypoint used to be added on top of this, and the two do not
	// want the same thing: a nearby waypoint says "get here and stop" while
	// progress says "keep going", at weights close enough that which one wins
	// depends on the geometry of the moment. That fight is what the shuffling
	// back and forth was.
	if(Goal.m_pPath != nullptr && Goal.m_TravelStage < 0)
	{
		float Lateral = 0.0f;
		float Progress = Goal.m_KeepMoving ? Goal.m_pPath->FollowProgress(EndPos, &Lateral, m_pCollision) :
			Goal.m_pPath->Progress(EndPos, &Lateral);
		// Moving parallel to the route above its entrance is not forward travel.
		if(!ReachedRouteEntry)
			Progress = -distance(EndPos, Goal.m_Steering.m_Entry);
		Cost -= Progress * Goal.m_ProgressWeight;
		// Staying near the route is what keeps the speed usable rather than
		// flinging the tee off into whatever is next to it.
		Cost += Lateral * Goal.m_LateralWeight;
	}
	else
	{
		Cost += HoldError(EndPos, Goal) * Goal.m_TerminalErrorWeight * Goal.m_HoldWeight;

		// Fly mode's arrival damping, and only when the goal has not brought its
		// own price for speed. Both at once is the same thing charged twice, and
		// this one is indiscriminate about direction in a way the other is not.
		if(Goal.m_SpeedCost <= 0.0f && distance(EndPos, Goal.m_Hold) < ARRIVAL_RADIUS)
			Cost += length(EndVelocity) * Goal.m_TerminalSpeedWeight * Goal.m_HoldWeight;
	}

	// The side barrier. The anchor pulls; this refuses. A plan that ends on the wrong
	// side of the chosen line pays for how far onto it, so the counter is decisive no
	// matter how the puller manoeuvres or the swing arcs - it can pass the line, it just
	// may not stop there. Priced, not banned, so if the only survivable ending is on the
	// wrong side, surviving still wins.
	if(Goal.m_SideCost > 0.0f)
	{
		const float WrongBy = Goal.m_SideBelow ? (Goal.m_SideY - EndPos.y) : (EndPos.y - Goal.m_SideY);
		if(WrongBy > 0.0f)
			Cost += WrongBy * Goal.m_SideCost;
	}

	// How far this leaves the tee from where it was standing when the plan began.
	//
	// Not the same term as the hold above, and the difference is why this one is
	// safe to have. The anchor is a place the tee may not be, so it can be answered
	// by travelling to it; the origin is where the tee already is, so at zero it is
	// already satisfied and no amount of moving improves it. It only ever brakes.
	//
	// What it says is the spatial half of "damp the lethal effect and change
	// nothing else". In a tile-wide corridor with freeze on both sides, a rescue
	// that survives and leaves the tee three rooms away has answered this tick and
	// handed the next one a place nobody was playing in.
	if(Goal.m_TravelCost > 0.0f)
		Cost += std::max(0.0f, distance(EndPos, Goal.m_Origin) - TRAVEL_SLACK) * Goal.m_TravelCost;

	// A frozen airborne ending used to skip the coast entirely because EndsSafe
	// was already false. It could land on a re-freezing floor just beyond the
	// plan and still count as an alive fallback. Inspect only the existing coast
	// budget, and reject actual freeze-ground contact, not all airborne freeze.
	if(Goal.m_RejectGroundedFreeze && Goal.m_CoastTicks > 0 && pSim->Frozen())
	{
		CNetObj_PlayerInput Coast = InputFor(Move, Held, Horizon);
		Coast.m_Direction = 0;
		Coast.m_Jump = 0;
		Coast.m_Hook = 0;
		for(int Tick = 0; Tick < Goal.m_CoastTicks; ++Tick)
		{
			SimTicks.Tick();
			if(!pSim->Step(&Coast) || pSim->Dead() || (pSim->Frozen() && OnFreezeGround(pSim)))
			{
				// Once the coast proves this freeze ends on a re-freezing floor,
				// time was lost at first contact, not at the later landing. Otherwise
				// the doomed fallback could prefer an earlier freeze with a long fall.
				pVerdict->m_DeathTick = FrozenSince;
				pVerdict->m_EndsSafe = false;
				pVerdict->m_Cost = Cost;
				return;
			}
			if(!pSim->Frozen())
				break;
		}
	}

	// Where the speed was really going, asked of the engine rather than of a ray.
	//
	// Only when there is enough of it to take the tee somewhere it is not already,
	// and only forward from the state the plan actually ends in, so this is a
	// continuation of the same rollout rather than a second one.
	if(Goal.m_CoastTicks > 0 && pVerdict->m_EndsSafe &&
		(!EndGrounded || length(EndVelocity) >= COAST_MIN_SPEED))
	{
		// Check where momentum leads when releasing the controls.
		CNetObj_PlayerInput Coast = InputFor(Move, Held, Horizon);
		Coast.m_Direction = 0;
		Coast.m_Jump = 0;
		Coast.m_Hook = 0;

		const auto CoastIsSafe = [&]() {
			for(int Tick = 0; Tick < Goal.m_CoastTicks; Tick++)
			{
				SimTicks.Tick();
				if(!pSim->Step(&Coast) || pSim->Dead() || pSim->Frozen() || (pSim->RejectTeleports() && pSim->InTeleport()))
					return false;
			}
			return true;
		};

		pVerdict->m_EndsSafe = CoastIsSafe();
	}

	// Speed that is taking the tee away from the spot, and only that.
	//
	// Charging the whole of it was wrong in a way that took a while to show. Speed
	// is not the thing being avoided - leaving is. And the state with the least
	// speed in it is not standing on the ground, it is hanging motionless in the
	// air on a rope, because a tee on the ground that steps off a ledge is
	// immediately doing fifteen units a tick. So a flat price on speed does not
	// read as "do not run away", it reads as "do not fall", and what it buys is a
	// tee that levitates: it holds a hook, refuses to come down, and a ledge one
	// tile below is priced like an escape.
	//
	// Split radially it says what it meant. Moving away from the spot is fleeing
	// and is charged; moving towards it is returning and is free; falling, with the
	// anchor at the tee's own height or below it, is neither.
	if(Goal.m_SpeedCost > 0.0f)
	{
		const vec2 Away = EndPos - Goal.m_Hold;
		const float Offset = length(Away);
		if(Offset > 0.001f)
		{
			const float Outward = std::max(0.0f, dot(EndVelocity, Away / Offset));
			Cost += Outward * Goal.m_SpeedCost;
		}
	}

	Cost += FrozenTicks * Goal.m_FreezeCost * (DeepFrozen ? DEEP_FREEZE_MULTIPLIER : 1.0f);

	// A quarter of the price of being in it. High enough that between two answers
	// the one with room wins outright, low enough that four ticks of walking near
	// freeze never outbids one tick of being in it - which would invert the thing
	// the price is about.
	Cost += NearFreezeTicks * Goal.m_FreezeCost * NEAR_FREEZE_FRACTION;
	Cost += RocketTicks * Goal.m_RocketCost;
	Cost += HammerTicks * Goal.m_HammerCost;
	Cost += AvoidRocketTicks * Goal.m_AvoidRocketCost;
	Cost += WallTicks * Goal.m_WallCost;
	if(Goal.m_pInteractionRisk)
		Cost += 20000.0f * InteractionRisk;
	if(Goal.m_RetainHookTarget >= 0 && pSim->Char() && pSim->Char()->Core()->HookedPlayer() != Goal.m_RetainHookTarget)
		Cost += 2500.0f;

	// Whose hook we came to rest on.
	//
	// A wall stays where it is, pulls with a force that is entirely ours to
	// control, and cannot decide to let go. A tee does none of that: it moves, it
	// pulls back, and the momentum we just spent a plan arranging becomes
	// something the two of us share. So it is the anchor of last resort - priced,
	// not banned, because when a tee is the only thing within reach it is still an
	// anchor.
	if(pSim->IsHookedIntoOther())
		Cost += Goal.m_HookPlayerCost;

	// What the momentum at the end of the plan is carrying us into, and how fast.
	//
	// The two are charged separately on purpose. The first says heading somewhere
	// bad is bad. The second says arriving there quickly is worse - which is the
	// difference between running away from a freeze and stepping into it under
	// control. Running away is the wrong answer surprisingly often: the player is
	// frequently trying to be exactly there, and the thing that makes being there
	// survivable is arriving slowly enough to still have options on the tick
	// something happens.
	const float Hazard = Goal.m_UseMomentumHazard ? HazardAhead(EndPos, EndVelocity) : 0.0f;
	if(Hazard > 0.0f)
	{
		// How committed the momentum actually is. Below the reference speed there
		// is still room to act on the next tick, which is the whole reason pointing
		// at trouble is priced rather than forbidden.
		const float Scale = Goal.m_HazardSpeed > 0.0f
					    ? std::min(1.0f, length(EndVelocity) / Goal.m_HazardSpeed)
					    : 1.0f;

		// Ending the lookahead pointed at trouble is normally a price, because
		// momentum can be fought and the next plan gets to fight it. When the
		// question is whether any way out is left, it is not a price - it is the
		// way out not being one. A plan that finishes its eight ticks alive and
		// flying into freeze has not saved anybody; it has spent the ticks that
		// could have.
		//
		// Which is true of flying and false of drifting, and the difference is the
		// same speed the price is already scaled by. Applied flat it contradicted
		// the thing that scaling exists for: a tee easing towards a freeze tile at
		// two units a tick was reported as having no rescue left, on every tick,
		// for as long as it took to get there - so the one manoeuvre the player is
		// most likely to be making on purpose was also the one that guaranteed a
		// takeover. Full price and no way out arrive together, at the speed where
		// the next tick really is too late.
		//
		// It decides nothing while the coast is switched on, and that is the whole
		// point of having the coast. This is a straight line drawn through a world
		// with gravity in it: it does not know the tee arcs, does not know it lands,
		// stops dead at the first solid tile and calls everything behind that safe.
		// It is a guess, and the first rule here is that nothing guesses while the
		// engine is right there. On a map with freeze along every surface the guess
		// says "no way out" about very nearly every move, which is the same as
		// saying god mode should take the tee and never give it back.
		//
		// So the ray keeps the job a guess can honestly do - being a price, where
		// being wrong costs a ranking - and the rollout above keeps the job that
		// decides whether anybody is rescued at all. Only when the coast is turned
		// off does this answer that question, because then nothing else would.
		if(Scale >= 1.0f && Goal.m_CoastTicks <= 0)
			pVerdict->m_EndsSafe = false;

		Cost += Hazard * Scale * Scale;
	}

	// Ending somewhere there is no carrying on from is the answer being no, when no
	// was the question. Asked here rather than at each of the places that can set
	// it, so that the coast - which is the honest test and was the one exception -
	// counts for exactly as much as the rest.
	if(Goal.m_MustEndSafe && !pVerdict->m_EndsSafe)
	{
		pVerdict->m_DeathTick = Horizon;
		pVerdict->m_Cost = Cost;
		return;
	}

	pVerdict->m_Cost = Cost;
}

// Keep capacity for rendering and input prediction during deadline-bound NRX searches.
static int SearchWorkers(const CNullGoal &Goal, const CNullParallel &Parallel)
{
	return Goal.m_DeadlineNs ? std::min(6, Parallel.Count()) : Parallel.Count();
}

const CNullPlanner::CMove *CNullPlanner::Chain(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, int SeededWorkers)
{
	// The few worth continuing from. Only the ones that live through their own
	// window: a leg that dies inside it has no far side to look at.
	m_vChainSeeds.clear();
	m_vChainSeeds.reserve(m_vVerdicts.size());
	for(int i = 0; i < (int)m_vVerdicts.size(); i++)
	{
		if(m_vClaims[i] >= 0 && m_vVerdicts[i].m_DeathTick < 0)
			m_vChainSeeds.push_back(i);
	}
	if(m_vChainSeeds.empty())
		return nullptr;

	std::sort(m_vChainSeeds.begin(), m_vChainSeeds.end(),
		[this](int Left, int Right) { return m_vVerdicts[Left].m_Cost < m_vVerdicts[Right].m_Cost; });
	if((int)m_vChainSeeds.size() > Goal.m_ChainSeeds)
		m_vChainSeeds.resize(Goal.m_ChainSeeds);

	// The continuation is scored on where it leaves the tee and nothing else.
	//
	// Deviation belongs to the tick being sent, and the tick being sent is the
	// first leg's. Charging a continuation for keys the player will never see it
	// press would be choosing a future by how polite it is.
	CNullGoal Second = Goal;
	Second.m_pPrefer = nullptr;
	Second.m_pContinue = nullptr;
	Second.m_ChainSeeds = 0;

	// Every prefix admits the same short, non-firing continuations. Keep
	// their construction order so ties still go to the first occurrence.
	m_vChainNext.clear();
	for(int i = 0; i < (int)m_vMoves.size(); ++i)
	{
		const CMove &Next = m_vMoves[i];
		if(Next.m_HookMode == HOOK_THROW && Next.m_HookRelease != aHOOK_RELEASES[0])
			continue;
		if(Next.m_Weapon < 0)
			m_vChainNext.push_back(i);
	}
	const int Items = (int)m_vChainNext.size();
	m_vChainResults.resize(Items);

	// Each worker imports a detached checkpoint per surviving prefix. Give
	// it enough continuations to amortize that copy and the wakeup.
	constexpr int MOVES_PER_WORKER = 8;
	CNullParallel &Parallel = NullParallel();
	if(Items >= 2 * MOVES_PER_WORKER)
		Parallel.Init();
	const int Workers = std::clamp(Items / MOVES_PER_WORKER, 1, SearchWorkers(Goal, Parallel));
	for(int Worker = SeededWorkers; Worker < Workers; ++Worker)
		Parallel.WorkerSim(Worker - 1)->SeedFrom(*pSim);
	const auto EvalNext = [&](int Worker, int Index) {
		if(Goal.Expired())
		{
			// Never reuse a verdict from the preceding seed.
			m_vChainResults[Index].m_DeathTick = 0;
			return;
		}
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->Restore(0);
		Evaluate(pWork, m_vMoves[m_vChainNext[Index]], Held, Second, Horizon, &m_vChainResults[Index]);
	};

	CLocalSimTicks PrefixTicks(m_SimTicks);
	const CMove *pBest = nullptr;
	float BestCost = std::numeric_limits<float>::max();
	bool BestSafe = false;

	for(const int Seed : m_vChainSeeds)
	{
		if(Goal.Expired())
			break;
		const CMove &First = m_vMoves[Seed];

		pSim->Rewind();
		bool Alive = true;
		for(int Tick = 0; Tick < Horizon && Alive; Tick++)
		{
			const CNetObj_PlayerInput Input = InputFor(First, Held, Tick);
			PrefixTicks.Tick();
			Alive = pSim->Step(&Input) && !pSim->Dead();
		}
		if(!Alive)
			continue;

		pSim->Checkpoint(0);

		if(Workers > 1)
		{
			for(int Worker = 1; Worker < Workers; ++Worker)
				Parallel.WorkerSim(Worker - 1)->ImportCheckpoint(*pSim, 0);

			// Leave the caller's working world at the last serial rollout.
			// Earlier prefixes rewind before the next batch anyway.
			const bool Last = Seed == m_vChainSeeds.back();
			Parallel.Run(Items - (Last ? 1 : 0), Workers, EvalNext, Goal.m_DeadlineNs != 0);
			if(Last)
				EvalNext(0, Items - 1);
		}
		else
			for(int Index = 0; Index < Items; ++Index)
				EvalNext(0, Index);

		// Run has joined every worker. Reduce in serial order, never in
		// completion order or by worker-local minima.
		for(const CVerdict &Verdict : m_vChainResults)
		{
			if(Verdict.m_DeathTick >= 0)
				continue;

			// A safe ending beats an unsafe one outright; among equals, cost.
			if((Verdict.m_EndsSafe && !BestSafe) ||
				(Verdict.m_EndsSafe == BestSafe && Verdict.m_Cost < BestCost))
			{
				BestSafe = Verdict.m_EndsSafe;
				BestCost = Verdict.m_Cost;
				pBest = &First;
			}
		}
	}

	// Only worth taking when the deeper look actually found a way out. A first leg
	// whose best continuation is still unsafe is no better evidenced than the
	// shallow answer already sitting there.
	return BestSafe ? pBest : nullptr;
}

CNetObj_PlayerInput CNullPlanner::PlanInput(const CNetObj_PlayerInput &Held, int Tick)
{
	m_HandBack = m_PlanHandBack;
	return PreviewInput(Held, Tick);
}

CNetObj_PlayerInput CNullPlanner::PreviewInput(const CNetObj_PlayerInput &Held, int Tick) const
{
	if(!m_vTravelSequence.empty())
	{
		CNetObj_PlayerInput Input = Held;
		if(Tick >= m_PlanTicks)
		{
			Input.m_Direction = Input.m_Jump = Input.m_Hook = 0;
			return Input;
		}
		const auto &Saved = m_vTravelSequence[Tick];
		Input.m_Direction = Saved.m_Direction;
		Input.m_Jump = Saved.m_Jump;
		Input.m_Hook = Saved.m_Hook;
		Input.m_TargetX = Saved.m_TargetX;
		Input.m_TargetY = Saved.m_TargetY;
		return Input;
	}
	if(m_TravelSwitch >= 0 && Tick >= m_TravelSwitch)
		return InputFor(m_TravelNext, Held, Tick - m_TravelSwitch, m_PlanHandBack);
	return InputFor(m_Plan, Held, Tick, m_PlanHandBack);
}

bool CNullPlanner::ExtendTravel(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, float HookLength, CNetObj_PlayerInput *pOut, bool Explore, int PreviousAge)
{
	if(Goal.m_TravelStage >= 0)
	{
		m_pCollision = pSim->Collision();
		return ExploreTravel(pSim, Held, Goal, HookLength, pOut, PreviousAge, Explore);
	}
	if(!m_HasPlan || Horizon < 14)
		return false;
	(void)Explore;
	pSim->Rewind();
	CVerdict Baseline;
	Evaluate(pSim, m_Plan, Held, Goal, Horizon, &Baseline);
	float BestCost = Baseline.m_DeathTick < 0 && Baseline.m_EndsSafe ? Baseline.m_Cost : std::numeric_limits<float>::max();
	CMove BestFirst, BestNext;
	bool Found = false;
	struct CPrefix { CMove m_Move; int m_Ticks; };
	std::vector<CPrefix> Prefixes{{m_Plan, 4}};
	if(Goal.m_Steering.m_Narrow || Goal.m_Steering.m_HasGate)
		for(int Ticks : {1, 2, 3, 6, 8})
			Prefixes.push_back({m_Plan, Ticks});
	for(int Direction = -1; Direction <= 1; ++Direction)
	{
		CMove Move;
		Move.m_Direction = Direction;
		Prefixes.push_back({Move, 4});
	}
	Prefixes.push_back({CMove(), 8});
	Prefixes.push_back({CMove(), 12});
	Prefixes.push_back({CMove(), 16});
	int BestSwitch = 4;
	// Prefixes are independent worlds. Keep every safe continuation in build
	// order, then reduce on the caller so parallelism cannot change tie-breaking.
	struct CContinuation { CMove m_Move; float m_Cost; };
	std::vector<std::vector<CContinuation>> Continuations(Prefixes.size());
	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int Workers = std::min((int)Prefixes.size(), Parallel.Count());
	for(int Worker = 1; Worker < Workers; ++Worker)
		Parallel.WorkerSim(Worker - 1)->SeedFrom(*pSim);
	Parallel.Run((int)Prefixes.size(), Workers, [&](int Worker, int Index)
	{
		const CPrefix &Prefix = Prefixes[Index];
		const CMove &First = Prefix.m_Move;
		const int PrefixTicks = Prefix.m_Ticks;
		if(Horizon - PrefixTicks < 6)
			return;
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->Rewind();
		bool Safe = true;
		for(int Tick = 0; Tick < PrefixTicks; ++Tick)
		{
			const auto Input = InputFor(First, Held, Tick);
			m_SimTicks.fetch_add(1, std::memory_order_relaxed);
			Safe = pWork->Step(&Input) && !pWork->Dead() && !pWork->Frozen();
			if(!Safe)
				break;
		}
		if(!Safe)
			return;
		pWork->Checkpoint(0);
		CNullPlanner Tail;
		Tail.m_HandBack = false;
		auto *pChar = pWork->Char();
		const bool CanJump = (pChar->IsGrounded() || !(pChar->GetJumped() & 2)) && !(pChar->GetJumped() & 1);
		Tail.Build(m_pCollision, pChar->m_Pos, HookLength, pChar->Core()->m_HookState, CanJump, 12, true, true);
		for(const CMove &Next : Tail.m_vMoves)
		{
			if(Next.m_Pulse != 0 && Next.m_Pulse != 8)
				continue;
			if(Next.m_HookMode == HOOK_THROW && Next.m_HookRelease != 3 && Next.m_HookRelease != 4 && Next.m_HookRelease != 5 &&
				!(Next.m_Pulse == 0 && Next.m_HookRelease == 0))
				continue;
			pWork->Restore(0);
			CVerdict Verdict;
			Tail.Evaluate(pWork, Next, Held, Goal, Horizon - PrefixTicks, &Verdict);
			const float Cost = Verdict.m_Cost + (First.m_Jump ? Goal.m_AirJumpCost : 0.0f) +
				(First.m_HookMode == HOOK_THROW ? Goal.m_HookThrowCost : 0.0f);
			if(Verdict.m_DeathTick < 0 && Verdict.m_EndsSafe)
				Continuations[Index].push_back({Next, Cost});
		}
		m_SimTicks.fetch_add(Tail.SimTicks(), std::memory_order_relaxed);
	});
	for(int Index = 0; Index < (int)Prefixes.size(); ++Index)
		for(const CContinuation &Next : Continuations[Index])
		{
			if(Next.m_Cost + 24.0f < BestCost)
			{
				BestCost = Next.m_Cost;
				BestFirst = Prefixes[Index].m_Move;
				BestNext = Next.m_Move;
				BestSwitch = Prefixes[Index].m_Ticks;
				Found = true;
			}
		}
	if(Found)
	{
		m_Plan = BestFirst;
		m_TravelNext = BestNext;
		m_TravelSwitch = BestSwitch;
		m_PlanTicks = Horizon;
		m_PlanHandBack = false;
		m_ParkourPlan = false;
		m_WonSafe = true;
		*pOut = PlanInput(Held, 0);
	}
	pSim->Rewind();
	return Found;
}

bool CNullPlanner::UpcomingHookAim(int FromTick, int Lookahead, vec2 *pOutAim, int *pTicksUntil) const
{
	if(!m_HasPlan || !pOutAim || Lookahead <= 0 || FromTick < 0)
		return false;
	if(!m_vTravelSequence.empty())
	{
		const int Limit = std::min((int)m_vTravelSequence.size(), FromTick + Lookahead + 1);
		for(int t = FromTick + 1; t < Limit; ++t)
		{
			const auto &Step = m_vTravelSequence[t];
			if(Step.m_Hook && (Step.m_TargetX != 0 || Step.m_TargetY != 0))
			{
				*pOutAim = vec2((float)Step.m_TargetX, (float)Step.m_TargetY);
				if(pTicksUntil)
					*pTicksUntil = t - FromTick;
				return true;
			}
		}
		return false;
	}
	if(m_TravelSwitch >= 0 && m_TravelNext.m_HookMode == HOOK_THROW &&
		m_TravelSwitch > FromTick && m_TravelSwitch <= FromTick + Lookahead)
	{
		*pOutAim = m_TravelNext.m_Aim * AIM_DISTANCE;
		if(pTicksUntil)
			*pTicksUntil = m_TravelSwitch - FromTick;
		return true;
	}
	return false;
}

bool CNullPlanner::ExploreTravel(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, float HookLength, CNetObj_PlayerInput *pOut, int PreviousAge, bool Wide)
{
	constexpr int Step = 2;
	const bool FastParkour = g_Config.m_NullHandsOffFastParkour != 0;
	struct CNode
	{
		std::vector<CNetObj_PlayerInput> m_Inputs;
		std::array<CNetObj_PlayerInput, Step> m_Tail;
		int m_TailLen = 2;
		int m_Parent = 0;
		float m_Cost = 0;
		float m_RiskPeak = 0;
		vec2 m_Pos = {}, m_Vel = {}, m_HookPos = {}, m_HookDir = {};
		int m_Stage = 0, m_Hook = 0, m_Jumped = 0, m_HookTick = 0, m_PrevDir = 0;
		int m_Rhythm = 0;
		bool m_Grounded = false;
	};
	const auto Playback = [&](const CNetObj_PlayerInput &Saved) {
		CNetObj_PlayerInput Input = Held;
		Input.m_Direction = Saved.m_Direction;
		Input.m_Jump = Saved.m_Jump;
		Input.m_Hook = Saved.m_Hook;
		Input.m_TargetX = Saved.m_TargetX;
		Input.m_TargetY = Saved.m_TargetY;
		return Input;
	};
	const bool HadPlan = m_HasPlan;
	auto Previous = std::move(m_vTravelSequence);
	m_vTravelSequence.clear();
	m_HandBack = false;
	m_WonSafe = false;
	m_HasPlan = false;
	m_ParkourPlan = false;
	const auto KeepPrevious = [&]() {
		pSim->Rewind();
		if(!HadPlan || PreviousAge < 0 || PreviousAge + 12 > (int)Previous.size())
			return false;
		m_vTravelSequence = std::move(Previous);
		m_PlanTicks = (int)m_vTravelSequence.size();
		m_PlanHandBack = false;
		m_HasPlan = true;
		if(!PlanSurvives(pSim, Held, PreviousAge, m_PlanTicks - PreviousAge, true))
		{
			m_vTravelSequence.clear();
			m_HasPlan = false;
			return false;
		}
		m_vTravelSequence.erase(m_vTravelSequence.begin(), m_vTravelSequence.begin() + PreviousAge);
		m_PlanTicks = (int)m_vTravelSequence.size();
		m_TravelSwitch = -1;
		m_WonSafe = true;
		*pOut = PlanInput(Held, 0);
		pSim->Rewind();
		return true;
	};
	pSim->Rewind();
	if(!Goal.m_pPath || !pSim->Alive())
		return false;
	// Map geometry is static during this rollout. Use 24 angles (15 deg) plus nearby solid
	// pillar corners so small hookable ledges beside NOHOOK/freeze walls (Image 4) are never missed.
	std::vector<vec2> Surfaces;
	std::vector<vec2> Origins{pSim->Char()->m_Pos};
	const auto &Points = Goal.m_pPath->Points();
	for(int i = std::max(0, Goal.m_TravelStage); i < (int)Points.size() && Origins.size() < 4; ++i)
		if(distance(Origins.back(), Points[i]) >= 80)
			Origins.push_back(Points[i]);
	for(vec2 Origin : Origins)
		for(int Angle = 0; Angle < 24; ++Angle)
		{
			const float Radians = 2.0f * pi * Angle / 24;
			vec2 Hit;
			if(m_pCollision->IntersectLineTeleHook(Origin, Origin + vec2(std::cos(Radians), std::sin(Radians)) * HookLength, &Hit, nullptr) == TILE_SOLID &&
				std::none_of(Surfaces.begin(), Surfaces.end(), [&](vec2 Other) { return distance(Hit, Other) < 8; }))
				Surfaces.push_back(Hit);
		}
	if(Wide)
	{
		const vec2 OwnPos = pSim->Char()->m_Pos;
		const int Bx = round_to_int(OwnPos.x) / 32;
		const int By = round_to_int(OwnPos.y) / 32;
		for(int Dy = -5; Dy <= 2; ++Dy)
			for(int Dx = -5; Dx <= 5; ++Dx)
			{
				const vec2 Center((Bx + Dx) * 32.0f + 16.0f, (By + Dy) * 32.0f + 16.0f);
				if(m_pCollision->GetCollisionAt(Center.x, Center.y) != TILE_SOLID)
					continue;
				const vec2 Delta = Center - OwnPos;
				const float Dist = length(Delta);
				if(Dist < 16.0f || Dist > HookLength)
					continue;
				vec2 Hit;
				if(m_pCollision->IntersectLineTeleHook(OwnPos, OwnPos + (Delta / Dist) * HookLength, &Hit, nullptr) == TILE_SOLID &&
					std::none_of(Surfaces.begin(), Surfaces.end(), [&](vec2 Other) { return distance(Hit, Other) < 8; }))
					Surfaces.push_back(Hit);
			}
	}
	const auto HazardTile = [](int Type) {
		return Type == TILE_FREEZE || Type == TILE_DFREEZE || Type == TILE_LFREEZE || Type == TILE_DEATH;
	};
	const auto IsDiagFreezeSeam = [&](vec2 A, vec2 B) -> bool {
		if(std::abs(B.x - A.x) <= 16.0f || std::abs(B.y - A.y) <= 16.0f)
			return false;
		const vec2 SideX(B.x, A.y);
		const vec2 SideY(A.x, B.y);
		if(m_pCollision->CheckPoint(SideX) || m_pCollision->CheckPoint(SideY))
			return false;
		const int Ix = m_pCollision->GetPureMapIndex(SideX);
		const int Iy = m_pCollision->GetPureMapIndex(SideY);
		return (CFlyPath::IsNormalFreezeTile(m_pCollision, Ix) || CFlyPath::IsDeepOrLiveFreezeTile(m_pCollision, Ix)) &&
			(CFlyPath::IsNormalFreezeTile(m_pCollision, Iy) || CFlyPath::IsDeepOrLiveFreezeTile(m_pCollision, Iy));
	};
	bool DiagAhead = false;
	vec2 DiagPullDir(0.0f, -1.0f);
	for(int s = std::max(0, Goal.m_TravelStage); s + 1 < (int)Points.size() && s <= Goal.m_TravelStage + 3; ++s)
	{
		if(IsDiagFreezeSeam(Points[s], Points[s + 1]))
		{
			DiagAhead = true;
			const vec2 D = Points[s + 1] - Points[s];
			DiagPullDir = normalize(vec2(D.x, -0.55f * std::abs(D.y)));
			break;
		}
	}
	if(DiagAhead && !Wide)
	{
		const vec2 OwnPos = pSim->Char()->m_Pos;
		const int Bx = round_to_int(OwnPos.x) / 32;
		const int By = round_to_int(OwnPos.y) / 32;
		for(int Dy = -6; Dy <= 6; ++Dy)
			for(int Dx = -6; Dx <= 6; ++Dx)
			{
				const vec2 Center((Bx + Dx) * 32.0f + 16.0f, (By + Dy) * 32.0f + 16.0f);
				if(m_pCollision->GetCollisionAt(Center.x, Center.y) != TILE_SOLID)
					continue;
				for(vec2 Origin : Origins)
				{
					const vec2 Delta = Center - Origin;
					const float Dist = length(Delta);
					if(Dist < 16.0f || Dist > HookLength)
						continue;
					vec2 Hit;
					if(m_pCollision->IntersectLineTeleHook(Origin, Origin + (Delta / Dist) * HookLength, &Hit, nullptr) == TILE_SOLID &&
						std::none_of(Surfaces.begin(), Surfaces.end(), [&](vec2 Other) { return distance(Hit, Other) < 8; }))
						Surfaces.push_back(Hit);
				}
			}
	}
	const auto HasAdjacentHazard = [&](vec2 At, vec2 Axis) {
		const vec2 Normal(-Axis.y, Axis.x);
		for(int Sign : {-1, 1})
		{
			const vec2 Sample = At + Normal * (float)(Sign * 32);
			const int Cell = m_pCollision->GetPureMapIndex(Sample);
			if(HazardTile(m_pCollision->GetTileIndex(Cell)) || HazardTile(m_pCollision->GetFrontTileIndex(Cell)))
				return true;
		}
		return false;
	};
	const auto ReferenceVelocity = [&](vec2 Pos, vec2 Velocity, int Stage, vec2 Target, bool Grounded, const CTuningParams *pTune) {
		const vec2 Delta = Target - Pos;
		const float Gap = length(Delta);
		const float Gravity = (float)pTune->m_Gravity;
		const float Cruise = std::max(4.0f, std::max((float)pTune->m_GroundControlSpeed, (float)pTune->m_AirControlSpeed));
		const vec2 Axis = Stage > 0 ? normalize(Points[Stage] - Points[Stage - 1]) : (Gap > 0.01f ? normalize(Delta) : vec2(0, 0));
		const float Brake = std::abs(Axis.y) > 0.9f ? (Axis.y < 0 ? std::max(0.05f, Gravity) : std::max(0.05f, (float)pTune->m_HookDragAccel - Gravity)) : (float)pTune->m_AirControlAccel;
		vec2 Desired = Gap > 0.01f ? normalize(Delta) * std::min(Cruise, std::sqrt(2 * Brake * Gap)) : vec2(0, 0);
		if(std::abs(Axis.x) > 0.9f && !Grounded && !m_pCollision->CheckPoint(Pos + vec2(0, 18)))
		{
			// A short unsupported traverse is a ballistic arc, not constant height.
			const float Flight = std::clamp(std::abs(Delta.x) / Cruise, 2.0f, 10.0f);
			Desired.y = Delta.y / Flight - 0.5f * Gravity * Flight;
		}
		if(Stage + 1 < (int)Points.size())
		{
			const vec2 Out = normalize(Points[Stage + 1] - Points[Stage]);
			if(dot(Axis, Out) < 0.97f)
			{
				const float Alignment = std::abs(dot(Pos - Points[Stage], vec2(-Out.y, Out.x)));
				const vec2 Ahead = Pos + Velocity * 2 + vec2(0, Gravity * 2);
				const bool DiagOut = IsDiagFreezeSeam(Points[Stage], Points[Stage + 1]);
				if(DiagOut && Out.y > 0.5f)
				{
					// Match horizontal speed to vertical fall speed across a 45-deg freeze checkerboard
					// seam (from vy=0 on a ledge, vx~2.6 clears the corner; vx=7 slams into the upper freeze).
					const float TargetVx = std::clamp(std::max(2.6f, std::max(0.0f, Velocity.y) + 1.2f), 2.4f, Cruise);
					Desired.x = std::copysign(TargetVx, Out.x);
					Desired.y = std::max(Desired.y, std::max(0.0f, Velocity.y) + Gravity * Step);
				}
				else if(Alignment < 48 && CFlyPath::SegmentSafe(m_pCollision, Ahead, Ahead + Out * 16, true, true))
					Desired += Out * (0.7f * Cruise - dot(Desired, Out)) * (1 - Alignment / 48);
			}
		}
		if(Stage > 0 && IsDiagFreezeSeam(Points[Stage - 1], Points[Stage]))
		{
			const vec2 DiagAxis = normalize(Points[Stage] - Points[Stage - 1]);
			if(DiagAxis.y > 0.5f)
			{
				const float TargetVx = std::clamp(std::max(2.6f, std::max(0.0f, Velocity.y) + 1.2f), 2.4f, Cruise);
				Desired.x = std::copysign(TargetVx, DiagAxis.x);
			}
		}
		// Entering a downward leg must not demand an instant cruising fall.
		// That discontinuous velocity error outweighed clearing a tiny ledge,
		// so standing still could beat every valid first sideways movement.
		if(Gravity > 0 && Velocity.y >= 0 && Delta.y > 0 && Desired.y > Velocity.y)
			Desired.y = std::min(Desired.y, Velocity.y + Gravity * Step);
		return Desired;
	};
	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int TravelWorkers = std::min(8, Parallel.Count());
	for(int Worker = 1; Worker < TravelWorkers; ++Worker)
		Parallel.WorkerSim(Worker - 1)->SeedFrom(*pSim);

	// Run beam search with BeamWidth = 3 for minimal CPU (~1 ms/tick); if FastParkour
	// is on and a tight section exhausts 3 branches, automatically retry with 5 branches
	// in conservative speed mode so tight passages stay strictly more reliable.
	// When threading a 1.4px diagonal freeze checkerboard seam, StepLen=1 gives exact
	// single-tick velocity control without touching normal Step=2 passages.
	const auto RunBeam = [&](int BeamWidth, bool AllowSpeedBoost, std::vector<CNode> &OutBeam, std::vector<CGameWorld> &OutPrevWorlds, std::vector<int> &OutPrevTicks, int StepLen = 2, int HorizonTicks = 36) -> bool {
		std::vector<CGameWorld> PrevWorlds(BeamWidth);
		std::vector<CGameWorld> CurWorlds(BeamWidth);
		std::vector<int> PrevTicks(BeamWidth, 0);
		std::vector<int> CurTicks(BeamWidth, 0);

		std::vector<CNode> Beam(1);
		Beam.front().m_Stage = Goal.m_TravelStage;
		Beam.front().m_PrevDir = Held.m_Direction;
		for(int Depth = 0; Depth < HorizonTicks / StepLen; ++Depth)
		{
			struct CContext
			{
				std::vector<std::array<CNetObj_PlayerInput, Step>> Moves;
				vec2 m_Pull = {};
				bool m_Grounded = false;
				int m_PrevDir = 0;
				float m_StartVelY = 0.0f;
			};
			std::vector<CContext> Contexts(Beam.size());
			struct CJob { int m_Parent, m_Move; };
			std::vector<CJob> Jobs;
			for(int Parent = 0; Parent < (int)Beam.size(); ++Parent)
			{
				bool Ready = true;
				if(Depth == 0)
					pSim->Rewind();
				else
				{
					pSim->LoadWorkingWorld(&PrevWorlds[Beam[Parent].m_Parent], PrevTicks[Beam[Parent].m_Parent]);
					for(int t = 0; t < StepLen; ++t)
					{
						const auto Input = Playback(Beam[Parent].m_Tail[t]);
						m_SimTicks.fetch_add(1, std::memory_order_relaxed);
						if(!pSim->Step(&Input) || pSim->Dead() || pSim->Frozen() || (pSim->RejectTeleports() && pSim->InTeleport()))
						{
							Ready = false;
							break;
						}
					}
				}
				if(!Ready || !pSim->Alive())
					continue;
				// Publish each parent once and save into CurWorlds for the next depth.
				pSim->Checkpoint(Parent);
				pSim->CopyCheckpointOut(Parent, &CurWorlds[Parent], &CurTicks[Parent]);
				for(int Worker = 1; Worker < TravelWorkers; ++Worker)
				{
					auto *pWorker = Parallel.WorkerSim(Worker - 1);
					pWorker->ImportCheckpoint(*pSim, Parent);
				}
				auto &Context = Contexts[Parent];
				auto *pChar = pSim->Char();
				int Stage = Beam[Parent].m_Stage;
				const vec2 Pos = pChar->m_Pos, Velocity = pChar->Core()->m_Vel;
				const vec2 Gate = Goal.m_pPath->StageTarget(m_pCollision, Pos, &Stage);
				const vec2 DesiredVelocity = ReferenceVelocity(Pos, Velocity, Stage, Gate, pChar->IsGrounded(), pChar->GetTuning(pChar->GetOverriddenTuneZone()));
				vec2 Force = DesiredVelocity - Velocity - vec2(0, (float)pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_Gravity);
				// Never generate a backwards brake hook when entering a clear straightaway at high speed;
				// only correct lateral/vertical drift and preserve incoming forward momentum.
				if(AllowSpeedBoost && Stage + 1 < (int)Points.size())
				{
					const vec2 OutAxis = normalize(Points[Stage + 1] - Points[Stage]);
					const vec2 InAxis = Stage > 0 ? normalize(Points[Stage] - Points[Stage - 1]) : OutAxis;
					if(OutAxis.y < 0.35f && dot(InAxis, OutAxis) > 0.90f && !HasAdjacentHazard(Pos, OutAxis) &&
						dot(Velocity, OutAxis) > dot(DesiredVelocity, OutAxis))
					{
						const float BackPull = dot(Force, OutAxis);
						if(BackPull < 0.0f)
							Force -= OutAxis * BackPull;
					}
				}
				Context.m_Pull = length(Force) > 0.01f ? normalize(Force) : vec2(0, -1);
				Context.m_Grounded = pChar->IsGrounded();
				Context.m_PrevDir = Beam[Parent].m_PrevDir;
				Context.m_StartVelY = Velocity.y;
				struct CAnchor { vec2 m_Aim, m_Hit; float m_Score; };
				std::vector<CAnchor> Anchors;
				for(vec2 Hit : Surfaces)
				{
					const float Reach = distance(Pos, Hit);
					if(Reach < 1 || Reach > HookLength + 16)
						continue;
					const vec2 Aim = normalize(Hit - Pos);
					Anchors.push_back({Aim, Hit, dot(Aim, Context.m_Pull) - 0.0005f * distance(Pos, Hit)});
				}
				std::stable_sort(Anchors.begin(), Anchors.end(), [](const CAnchor &A, const CAnchor &B) { return A.m_Score > B.m_Score; });
				std::vector<vec2> Aims;
				for(int i = 0; i < std::min((Wide || DiagAhead) ? 3 : 2, (int)Anchors.size()); ++i)
					Aims.push_back(Anchors[i].m_Aim);
				if(!Anchors.empty())
				{
					const auto Upper = std::min_element(Anchors.begin(), Anchors.end(), [](const CAnchor &A, const CAnchor &B) { return A.m_Aim.y < B.m_Aim.y; });
					if(std::none_of(Aims.begin(), Aims.end(), [&](vec2 Aim) { return distance(Aim, Upper->m_Aim) < 0.01f; }))
						Aims.push_back(Upper->m_Aim);
					if(DiagAhead)
					{
						// Forward-and-up hook anchor boosts horizontal speed past AirControlSpeed (5.0)
						// while braking downward fall so 45-deg freeze checkerboards are crossed cleanly!
						const auto DiagAnchor = std::max_element(Anchors.begin(), Anchors.end(), [&](const CAnchor &A, const CAnchor &B) {
							return dot(A.m_Aim, DiagPullDir) - 0.0005f * distance(Pos, A.m_Hit) <
								dot(B.m_Aim, DiagPullDir) - 0.0005f * distance(Pos, B.m_Hit);
						});
						if(dot(DiagAnchor->m_Aim, DiagPullDir) > 0.25f &&
							std::none_of(Aims.begin(), Aims.end(), [&](vec2 Aim) { return distance(Aim, DiagAnchor->m_Aim) < 0.01f; }))
							Aims.push_back(DiagAnchor->m_Aim);
					}
				}
				const auto Add = [&](const CMove &Move) {
					std::array<CNetObj_PlayerInput, Step> Inputs{};
					for(int Tick = 0; Tick < StepLen; ++Tick)
						Inputs[Tick] = InputFor(Move, Held, Tick);
					if(std::none_of(Context.Moves.begin(), Context.Moves.end(), [&](const auto &Other) { return mem_comp(Inputs.data(), Other.data(), sizeof(CNetObj_PlayerInput) * StepLen) == 0; }))
						Context.Moves.push_back(Inputs);
				};
				const bool CanJump = (Context.m_Grounded || !(pChar->GetJumped() & 2)) && !(pChar->GetJumped() & 1);
				const int HookState = pChar->Core()->m_HookState;
				for(int Direction = -1; Direction <= 1; ++Direction)
					for(int Jump = 0; Jump <= (CanJump ? 1 : 0); ++Jump)
					{
						CMove Move;
						Move.m_Direction = Direction;
						Move.m_Jump = Jump;
						Move.m_HookMode = HOOK_NONE;
						Add(Move);
						if(StepLen > 1)
						{
							Move.m_Pulse = 1;
							Add(Move);
							Move.m_Pulse = 0;
						}
						if(HookState == HOOK_GRABBED || HookState == HOOK_FLYING)
						{
							Move.m_HookMode = HOOK_KEEP;
							Add(Move);
							if(StepLen > 1)
							{
								Move.m_Pulse = 1;
								Add(Move);
								Move.m_Pulse = 0;
							}
						}
						Move.m_HookMode = HOOK_THROW;
						Move.m_ReleaseFirst = HookState != HOOK_IDLE;
						for(vec2 Aim : Aims)
						{
							Move.m_Aim = Aim;
							Add(Move);
						}
					}
				const int At = PreviousAge + Depth * StepLen;
				if(PreviousAge >= 0 && At + StepLen <= (int)Previous.size())
				{
					std::array<CNetObj_PlayerInput, Step> Inputs{};
					for(int Tick = 0; Tick < StepLen; ++Tick)
						Inputs[Tick] = Playback(Previous[At + Tick]);
					Context.Moves.push_back(Inputs);
				}
				for(int Move = 0; Move < (int)Context.Moves.size(); ++Move)
					Jobs.push_back({Parent, Move});
			}
			std::vector<CNode> Results(Jobs.size());
			std::vector<int> Valid(Jobs.size(), 0);
			const int Workers = std::min((int)Jobs.size(), TravelWorkers);
			Parallel.Run((int)Jobs.size(), std::max(1, Workers), [&](int Worker, int Index) {
				CLocalSimTicks SimTicks(m_SimTicks);
				const CJob Job = Jobs[Index];
				CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
				pWork->Restore(Job.m_Parent);
				const auto &Inputs = Contexts[Job.m_Parent].Moves[Job.m_Move];
				const int HookBefore = pWork->Char()->Core()->m_HookState;
				float RiskPeak = Beam[Job.m_Parent].m_RiskPeak;
				for(int t = 0; t < StepLen; ++t)
				{
					const auto &Input = Inputs[t];
					SimTicks.Tick();
					if(!pWork->Step(&Input) || pWork->Dead() || pWork->Frozen() || (pWork->RejectTeleports() && pWork->InTeleport()))
						return;
					if(Goal.m_pInteractionRisk)
						RiskPeak = std::max(RiskPeak, Goal.m_pInteractionRisk->At(pWork->Char()->m_Pos));
				}
				auto &Node = Results[Index];
				Node.m_Pos = pWork->Char()->m_Pos;
				const auto *pCore = pWork->Char()->Core();
				Node.m_Vel = pCore->m_Vel;
				Node.m_Hook = pCore->m_HookState;
				Node.m_HookPos = pCore->m_HookPos;
				Node.m_HookDir = pCore->m_HookDir;
				Node.m_HookTick = pCore->m_HookTick;
				Node.m_Jumped = pWork->Char()->GetJumped();
				Node.m_Grounded = pWork->Char()->IsGrounded();
				Node.m_PrevDir = Inputs[StepLen - 1].m_Direction;
				Node.m_Rhythm = Beam[Job.m_Parent].m_Rhythm +
					(Contexts[Job.m_Parent].m_PrevDir * Inputs[0].m_Direction < 0 ? 1 : 0) +
					(HookBefore == HOOK_IDLE && Inputs[0].m_Hook ? 1 : 0);
				Node.m_Stage = Beam[Job.m_Parent].m_Stage;
				const vec2 NextGate = Goal.m_pPath->StageTarget(m_pCollision, Node.m_Pos, &Node.m_Stage);
				const auto *pTune = pWork->Char()->GetTuning(pWork->Char()->GetOverriddenTuneZone());
				const vec2 NextVelocity = ReferenceVelocity(Node.m_Pos, Node.m_Vel, Node.m_Stage, NextGate, Node.m_Grounded, pTune);
				vec2 Error = Node.m_Vel - NextVelocity;
				// Never force hooks/jumps to chase an unreachable speed, but DO preserve
				// existing high forward momentum entering a clear, hazard-free straightaway.
				if(AllowSpeedBoost && Node.m_Stage + 1 < (int)Points.size())
				{
					const vec2 OutAxis = normalize(Points[Node.m_Stage + 1] - Points[Node.m_Stage]);
					const vec2 InAxis = Node.m_Stage > 0 ? normalize(Points[Node.m_Stage] - Points[Node.m_Stage - 1]) : OutAxis;
					if(OutAxis.y < 0.35f && dot(InAxis, OutAxis) > 0.95f && !HasAdjacentHazard(Node.m_Pos, OutAxis))
					{
						const float ExtraForward = dot(Error, OutAxis);
						if(ExtraForward > 0.0f)
							Error -= OutAxis * (ExtraForward * 0.85f);
					}
				}
				Node.m_Cost = -8.0f * Goal.m_pPath->StageProgress(Node.m_Pos, Node.m_Stage, NextGate) + 4.0f * dot(Error, Error);
				Node.m_RiskPeak = RiskPeak;
				if(Goal.m_pInteractionRisk)
					Node.m_Cost += 20000.0f * RiskPeak;
				if(Goal.m_RetainHookTarget >= 0 && pCore->HookedPlayer() != Goal.m_RetainHookTarget)
					Node.m_Cost += 2500.0f;
				const float Gravity = (float)pTune->m_Gravity;
				const float WalkBrake = Node.m_Grounded ? (float)pTune->m_GroundControlAccel : (float)pTune->m_AirControlAccel;
				const auto StopDistance = [&](vec2 Axis, float Speed) {
					if(Speed <= 0)
						return 0.0f;
					const float Natural = WalkBrake * std::abs(Axis.x) - Gravity * Axis.y;
					float Best = Natural > 0.01f ? Speed * Speed / (2 * Natural) : std::numeric_limits<float>::infinity();
					const auto HookBrake = [&](vec2 Direction) {
						vec2 Force = Direction * (float)pTune->m_HookDragAccel;
						Force.x *= 0.95f;
						if(Force.y > 0)
							Force.y *= 0.3f;
						return dot(Force, -Axis);
					};
					if(Node.m_Hook == HOOK_GRABBED && distance(Node.m_Pos, Node.m_HookPos) > 46)
					{
						const float Brake = Natural + HookBrake(normalize(Node.m_HookPos - Node.m_Pos));
						if(Brake > 0.01f)
							Best = std::min(Best, Speed * Speed / (2 * Brake));
					}
					for(vec2 Hit : Surfaces)
					{
						const float Reach = distance(Node.m_Pos, Hit);
						if(Reach < 1 || Reach > HookLength + 16)
							continue;
						const float Brake = Natural + HookBrake(normalize(Hit - Node.m_Pos));
						if(Brake <= 0.01f)
							continue;
						const float Flight = std::ceil(std::max(0.0f, Reach - 42.0f) / std::max(1.0f, (float)pTune->m_HookFireSpeed)) + (Node.m_Hook != HOOK_IDLE ? 1.0f : 0.0f);
						const float Away = std::max(0.1f, Speed * dot(normalize(Hit - Node.m_Pos), -Axis));
						const float Delay = std::max(Flight, std::ceil(std::max(0.0f, 46 - Reach) / Away));
						const float PeakTime = Natural > 0.01f ? std::min(Delay, Speed / Natural) : Delay;
						const float Travel = std::max(0.0f, Speed * PeakTime - 0.5f * Natural * PeakTime * PeakTime);
						const float After = std::max(0.0f, Speed - Natural * Delay);
						Best = std::min(Best, Travel + After * After / (2 * Brake));
					}
					return Best;
				};
				const auto PriceBrake = [&](vec2 Axis, float Room) {
					const float Speed = dot(Node.m_Vel, Axis);
					if(Speed <= 0)
						return;
					const float Stop = StopDistance(Axis, Speed);
					if(std::isfinite(Stop))
					{
						const float Excess = std::max(0.0f, Stop - std::max(0.0f, Room));
						Node.m_Cost += 16.0f * Excess * Excess;
					}
				};
				const vec2 Incoming = Node.m_Stage > 0 ? normalize(Points[Node.m_Stage] - Points[Node.m_Stage - 1]) : normalize(NextGate - Node.m_Pos);
				const bool DiagOut = Node.m_Stage + 1 < (int)Points.size() && IsDiagFreezeSeam(Points[Node.m_Stage], Points[Node.m_Stage + 1]);
				const vec2 DiagOutDir = DiagOut ? normalize(Points[Node.m_Stage + 1] - Points[Node.m_Stage]) : vec2(0.0f, 0.0f);
				if(!m_pCollision->CheckPoint(NextGate + Incoming * 18) && !(DiagOut && dot(Incoming, DiagOutDir) > 0.5f))
				{
					float Beyond = 32;
					if(std::abs(Incoming.x) > 0.9f || std::abs(Incoming.y) > 0.9f)
					{
						const int Cell = m_pCollision->GetPureMapIndex(NextGate + Incoming * 32);
						const auto Hazard = [](int Type) { return Type == TILE_FREEZE || Type == TILE_DFREEZE || Type == TILE_LFREEZE || Type == TILE_DEATH; };
						if(Hazard(m_pCollision->GetTileIndex(Cell)) || Hazard(m_pCollision->GetFrontTileIndex(Cell)))
						{
							const float Coord = std::abs(Incoming.x) > 0.9f ? NextGate.x : NextGate.y;
							const bool Positive = std::abs(Incoming.x) > 0.9f ? Incoming.x > 0 : Incoming.y > 0;
							const float Boundary = (std::floor(Coord / 32) + (Positive ? 1 : 0)) * 32;
							Beyond = std::max(0.0f, std::abs(Coord - Boundary) - 0.5f);
						}
					}
					const float Room = -dot(Node.m_Pos - NextGate, Incoming) + Beyond;
					const bool ClimbingIntoTurn = Incoming.y < -0.9f && Node.m_Stage + 1 < (int)Points.size() &&
						std::abs(normalize(Points[Node.m_Stage + 1] - Points[Node.m_Stage]).x) > 0.7f;
					if(!ClimbingIntoTurn || Room < 56.0f)
						PriceBrake(Incoming, Room);
				}
				if(std::abs(Incoming.x) > 0.9f || std::abs(Incoming.y) > 0.9f)
				{
					const vec2 Normal = std::abs(Incoming.x) > 0.9f ? vec2(0, 1) : vec2(1, 0);
					for(int Sign : {-1, 1})
					{
						if(DiagOut && dot(Normal * (float)Sign, DiagOutDir) > 0.5f)
							continue;
						for(int Tile = 1; Tile <= 2; ++Tile)
						{
							const vec2 Sample = Node.m_Pos + Normal * (float)(Sign * Tile * 32);
							if(m_pCollision->CheckPoint(Sample))
								break;
							const int Cell = m_pCollision->GetPureMapIndex(Sample);
							const auto Hazard = [](int Type) { return Type == TILE_FREEZE || Type == TILE_DFREEZE || Type == TILE_LFREEZE || Type == TILE_DEATH; };
							if(Hazard(m_pCollision->GetTileIndex(Cell)) || Hazard(m_pCollision->GetFrontTileIndex(Cell)))
							{
								const float Coord = Normal.x ? Node.m_Pos.x : Node.m_Pos.y;
								const float Boundary = (std::floor(Coord / 32) + Sign * Tile + (Sign < 0 ? 1 : 0)) * 32;
								PriceBrake(Normal * (float)Sign, std::abs(Boundary - Coord) - 0.5f);
								break;
							}
						}
					}
				}
				if(Inputs[0].m_Jump)
				{
					if(Contexts[Job.m_Parent].m_Grounded)
						Node.m_Cost += 0.5f;
					else
					{
						Node.m_Cost += 4.0f;
						const float StartVelY = Contexts[Job.m_Parent].m_StartVelY;
						if(StartVelY < -2.0f)
							Node.m_Cost += (-StartVelY - 2.0f) * 38.0f;
					}
				}
				// Penalize rapid in-place hook spam (throwing/re-throwing hooks every 2 ticks) so the
				// tee commits to clean upward swings instead of hovering with rapid taps (Image 4).
				Node.m_Cost += HookBefore == HOOK_IDLE && Inputs[0].m_Hook ? 3.5f : 0;
				Node.m_Cost += HookBefore != HOOK_IDLE && !Inputs[0].m_Hook && Inputs[StepLen - 1].m_Hook ? 6.0f : 0;
				if(Node.m_Hook == HOOK_FLYING)
					Node.m_Cost -= 3.0f * dot(Node.m_HookDir, Contexts[Job.m_Parent].m_Pull);
				Node.m_Parent = Job.m_Parent;
				Node.m_Tail = Inputs;
				Node.m_TailLen = StepLen;
				Valid[Index] = 1;
			});
			std::vector<CNode> Candidates;
			Candidates.reserve(Results.size());
			for(int i = 0; i < (int)Results.size(); ++i)
				if(Valid[i])
					Candidates.push_back(std::move(Results[i]));
			std::stable_sort(Candidates.begin(), Candidates.end(), [](const CNode &A, const CNode &B) { return A.m_Cost < B.m_Cost; });
			std::vector<CNode> NextBeam;
			NextBeam.reserve(BeamWidth);
			if(!Candidates.empty())
				NextBeam.push_back(std::move(Candidates.front()));
			const auto Mode = [](const CNode &Node) { return Node.m_Hook == HOOK_GRABBED ? 2 : Node.m_Hook == HOOK_FLYING ? 1 : 0; };
			for(int Pass = 0; Pass < 2 && (int)NextBeam.size() < BeamWidth; ++Pass)
			for(size_t Index = 1; Index < Candidates.size(); ++Index)
			{
				auto &Node = Candidates[Index];
				if(Pass == 0)
				{
					const int M = Mode(Node);
					const int MaxPerMode = (BeamWidth >= 5 && M == 0) ? 3 : 1;
					const int Have = (int)std::count_if(NextBeam.begin(), NextBeam.end(), [&](const CNode &Other) { return Mode(Other) == M; });
					if(Have >= MaxPerMode)
						continue;
				}
				if(std::any_of(NextBeam.begin(), NextBeam.end(), [&](const CNode &Other) {
					return Node.m_Stage == Other.m_Stage && distance(Node.m_Pos, Other.m_Pos) < 1 && distance(Node.m_Vel, Other.m_Vel) < 0.25f &&
						Node.m_Hook == Other.m_Hook && Node.m_HookTick == Other.m_HookTick && Node.m_Jumped == Other.m_Jumped &&
						Node.m_Grounded == Other.m_Grounded && distance(Node.m_HookPos, Other.m_HookPos) < 1 && distance(Node.m_HookDir, Other.m_HookDir) < 0.01f;
				}))
					continue;
				NextBeam.push_back(std::move(Node));
				if((int)NextBeam.size() == BeamWidth)
					break;
			}
			if(NextBeam.empty())
				return false;
			for(auto &Node : NextBeam)
			{
				Node.m_Inputs = Beam[Node.m_Parent].m_Inputs;
				Node.m_Inputs.insert(Node.m_Inputs.end(), Node.m_Tail.begin(), Node.m_Tail.begin() + Node.m_TailLen);
			}
			PrevWorlds.swap(CurWorlds);
			PrevTicks.swap(CurTicks);
			Beam = std::move(NextBeam);
		}
		OutBeam = std::move(Beam);
		OutPrevWorlds = std::move(PrevWorlds);
		OutPrevTicks = std::move(PrevTicks);
		return true;
	};

	int StartStageCheck = Goal.m_TravelStage;
	const vec2 StartPosCheck = pSim->Char()->m_Pos;
	const vec2 StartGateCheck = Goal.m_pPath->StageTarget(m_pCollision, StartPosCheck, &StartStageCheck);
	const float StartProgressCheck = Goal.m_pPath->StageProgress(StartPosCheck, StartStageCheck, StartGateCheck);

	std::vector<CNode> Beam;
	std::vector<CGameWorld> PrevWorlds;
	std::vector<int> PrevTicks;
	const int InitialWidth = (Wide || DiagAhead) ? 5 : 3;
	const bool InitialBoost = FastParkour && !Wide && !DiagAhead;
	bool SolvedBeam = RunBeam(InitialWidth, InitialBoost, Beam, PrevWorlds, PrevTicks);
	if(SolvedBeam && InitialWidth < 5 && !Beam.empty() && distance(StartPosCheck, Points.back()) > 48.0f)
	{
		int EndStage = Beam[0].m_Stage;
		const vec2 EndGate = Goal.m_pPath->StageTarget(m_pCollision, Beam[0].m_Pos, &EndStage);
		const float EndProgress = Goal.m_pPath->StageProgress(Beam[0].m_Pos, EndStage, EndGate);
		if(EndProgress <= StartProgressCheck + 2.0f)
		{
			std::vector<CNode> WideBeam;
			std::vector<CGameWorld> WidePrevWorlds;
			std::vector<int> WidePrevTicks;
			if(RunBeam(5, false, WideBeam, WidePrevWorlds, WidePrevTicks) && !WideBeam.empty() && WideBeam[0].m_Cost < Beam[0].m_Cost)
			{
				Beam = std::move(WideBeam);
				PrevWorlds = std::move(WidePrevWorlds);
				PrevTicks = std::move(WidePrevTicks);
			}
		}
	}
	if(!SolvedBeam && DiagAhead)
		SolvedBeam = RunBeam(5, false, Beam, PrevWorlds, PrevTicks, 1, 28);
	if(!SolvedBeam)
	{
		if(InitialWidth >= 5 || !RunBeam(5, false, Beam, PrevWorlds, PrevTicks))
			return KeepPrevious();
	}

	int BestIdx = 0;
	if(FastParkour && Beam.size() > 1)
	{
		// Keep the lowest-cost flowing branch; only break near-ties (within 4 cost)
		// by smoother rhythm (fewer hook throws / direction reversals).
		const float TopCost = Beam[0].m_Cost;
		int BestRhythm = Beam[0].m_Rhythm;
		for(int i = 1; i < (int)Beam.size(); ++i)
		{
			if(Beam[i].m_Cost <= TopCost + 4.0f && Beam[i].m_Rhythm < BestRhythm)
			{
				BestRhythm = Beam[i].m_Rhythm;
				BestIdx = i;
			}
		}
	}
	pSim->Rewind();
	m_vTravelSequence = std::move(Beam[BestIdx].m_Inputs);
	m_TravelSwitch = -1;
	m_UnfreezePlan = false;
	m_PlanTicks = (int)m_vTravelSequence.size();
	m_HasPlan = true;
	m_PlanHandBack = false;
	m_WonSafe = true;
	*pOut = PlanInput(Held, 0);
	return true;
}

bool CNullPlanner::PlanUnfreezeJump(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath::CUnfreezeJump &Jump, float HookLength, CNetObj_PlayerInput *pOut)
{
	if(!pSim || !pSim->Collision())
		return false;
	pSim->Rewind();
	if(!pSim->Alive())
		return false;

	const CCollision *pCollision = pSim->Collision();
	const bool WasRejectFreeze = pSim->RejectFreezeContact();
	pSim->RejectFreezeContact(false);

	const vec2 StartPos = pSim->Char()->m_Pos;
	const int HookState = pSim->Char()->Core()->m_HookState;
	const int DirToFreeze = Jump.m_FreezePos.x >= StartPos.x + 6.0f ? 1 : (Jump.m_FreezePos.x <= StartPos.x - 6.0f ? -1 : 0);
	const int DirToLand = Jump.m_UnfreezePos.x >= StartPos.x + 6.0f ? 1 : (Jump.m_UnfreezePos.x <= StartPos.x - 6.0f ? -1 : 0);
	const int PrimaryDir = DirToLand != 0 ? DirToLand : (DirToFreeze != 0 ? DirToFreeze : 1);
	const int ApproachDir = DirToFreeze != 0 ? DirToFreeze : PrimaryDir;

	// Barrier crossing axis (upward for ceiling holes, downward for deep drop shafts, sideways for walls).
	vec2 BarrierAxis = Jump.m_ExitPos - Jump.m_EntryPos;
	if(length(BarrierAxis) < 1.0f)
		BarrierAxis = Jump.m_UnfreezePos - Jump.m_EntryPos;
	if(length(BarrierAxis) > 0.001f)
		BarrierAxis = normalize(BarrierAxis);
	else
		BarrierAxis = vec2(1.0f, 0.0f);
	const bool CeilingJump = BarrierAxis.y < -0.45f;
	const bool DropJump = BarrierAxis.y > 0.45f;
	const bool NarrowChimney = CeilingJump &&
		pCollision->CheckPoint(Jump.m_FreezePos + vec2(-32.0f, 0.0f)) &&
		pCollision->CheckPoint(Jump.m_FreezePos + vec2(32.0f, 0.0f));
	const bool DownDiagonal = !CeilingJump && (DropJump || Jump.m_UnfreezePos.y > StartPos.y + 16.0f);

	// Compact high-signal hook anchor scan (max 5 unique anchors + world-space anchors for
	// live-aimed Phase-1 drop/swing-out launches so dropping 2-5 tiles never misses the corner!).
	std::vector<vec2> vHookAims;
	std::vector<vec2> vWorldAnchors;
	if(HookLength > 32.0f && (!DropJump || Jump.m_HasUnfreeze || DownDiagonal))
	{
		struct CScoredAim
		{
			float m_Score;
			vec2 m_Dir;
			vec2 m_Hit;
		};
		std::vector<CScoredAim> vScoredAims;
		std::vector<std::pair<float, vec2>> vScoredWorld;
		const auto TryRayFrom = [&](vec2 Origin, vec2 Dir, float Bonus = 0.0f, bool WorldOnly = false) {
			if(length(Dir) < 0.001f)
				return;
			Dir = normalize(Dir);
			vec2 Hit;
			if(pCollision->IntersectLineTeleHook(Origin, Origin + Dir * HookLength, &Hit, nullptr, nullptr) != TILE_SOLID)
				return;
			const float Reach = distance(Origin, Hit);
			if(Reach < 24.0f || Reach > HookLength)
				return;
			const vec2 ToExit = length(Jump.m_ExitPos - Origin) > 1.0f ? normalize(Jump.m_ExitPos - Origin) : Dir;
			const vec2 ToLand = length(Jump.m_UnfreezePos - Origin) > 1.0f ? normalize(Jump.m_UnfreezePos - Origin) : Dir;
			const float Align = std::max(dot(Dir, ToExit), dot(Dir, ToLand)) + (Dir.y < -0.15f ? 0.35f : 0.0f) + Bonus;
			if(!WorldOnly)
				vScoredAims.push_back({Align, Dir, Hit});
			vScoredWorld.emplace_back(Align + (Hit.y < StartPos.y ? 0.25f : 0.0f), Hit);
		};
		// Direct rays toward barrier/exit/landing and solid corners around the freeze opening.
		TryRayFrom(StartPos, Jump.m_FreezePos - StartPos, 0.2f);
		TryRayFrom(StartPos, Jump.m_ExitPos - StartPos, 0.35f);
		TryRayFrom(StartPos, Jump.m_UnfreezePos - StartPos, 0.25f);
		if(DownDiagonal)
		{
			// Also scan anchors visible after dropping 2 tiles below a ceiling lip (Image 3).
			const vec2 DropOrigin = StartPos + vec2(0.0f, 64.0f);
			if(!pCollision->CheckPoint(DropOrigin))
			{
				TryRayFrom(DropOrigin, Jump.m_UnfreezePos - DropOrigin, 0.45f);
				TryRayFrom(DropOrigin, Jump.m_ExitPos - DropOrigin, 0.40f);
				TryRayFrom(DropOrigin, vec2((float)PrimaryDir, -0.35f), 0.35f);
			}
		}
		if(!NarrowChimney && !DropJump)
		{
			// Scan world-space anchors that become high-angle or visible AFTER dropping/pulling back
			// 2-5 tiles from A*'s upper entry tile (solves high-entry lateral/diagonal swings!).
			const vec2 aVirtualOrigins[] = {
				StartPos + vec2(0.0f, 80.0f),
				StartPos + vec2(0.0f, 144.0f),
				StartPos + vec2(-(float)PrimaryDir * 64.0f, 64.0f),
			};
			for(vec2 VOrig : aVirtualOrigins)
			{
				if(!CFlyPath::SegmentSafe(pCollision, StartPos, VOrig, true, false, pSim->RejectTeleports()))
					continue;
				TryRayFrom(VOrig, Jump.m_ExitPos - VOrig, 0.55f, true);
				TryRayFrom(VOrig, Jump.m_UnfreezePos - VOrig, 0.50f, true);
				TryRayFrom(VOrig, vec2((float)PrimaryDir * 0.72f, -0.69f), 0.45f, true);
				TryRayFrom(VOrig, vec2((float)PrimaryDir * 0.42f, -0.91f), 0.42f, true);
				TryRayFrom(VOrig, vec2((float)PrimaryDir * 0.90f, -0.44f), 0.40f, true);
			}
		}
		if(CeilingJump)
		{
			// Diagonal ceiling hooks (5-35 deg) carry velocity cleanly through 2+ tile ceiling
			// openings AND grab solid side walls behind freeze skin for 3-5 tile thick ceiling slabs!
			const vec2 HoleOrigin = vec2(Jump.m_FreezePos.x, std::max(StartPos.y, Jump.m_EntryPos.y + 52.0f));
			const float SideBias = Jump.m_UnfreezePos.x < Jump.m_FreezePos.x ? -1.0f : 1.0f;
			if(NarrowChimney)
			{
				// Straight-up (for overhead TILE_UNFREEZE) + rightward-tilted rays (+0.025..+0.145)
				// exploiting DDNet's rightward integer-quantization extra step onto the right upper ledge!
				TryRayFrom(HoleOrigin, vec2(0.0f, -1.0f), 1.72f);
				TryRayFrom(HoleOrigin, vec2(0.025f, -0.9997f), 1.69f);
				TryRayFrom(HoleOrigin, vec2(0.045f, -0.9990f), 1.71f);
				TryRayFrom(HoleOrigin, vec2(0.065f, -0.9979f), 1.70f);
				TryRayFrom(HoleOrigin, vec2(0.090f, -0.9959f), 1.68f);
				TryRayFrom(HoleOrigin, vec2(0.115f, -0.9934f), 1.66f);
				TryRayFrom(HoleOrigin, vec2(0.145f, -0.9894f), 1.64f);
				TryRayFrom(StartPos, vec2(0.085f, -0.9964f), 1.65f);
			}
			TryRayFrom(StartPos, vec2(SideBias * 0.10f, -0.9950f), 1.32f);
			TryRayFrom(StartPos, vec2(SideBias * 0.18f, -0.9837f), 1.28f);
			TryRayFrom(StartPos, vec2(SideBias * 0.35f, -0.9367f), 1.24f);
			TryRayFrom(StartPos, vec2(SideBias * 0.55f, -0.8352f), 1.20f);
			TryRayFrom(StartPos, vec2(-SideBias * 0.45f, -0.8930f), 1.14f);
			TryRayFrom(HoleOrigin, vec2(SideBias * 0.16f, -0.9871f), 1.05f);
		}
		const int BaseFx = round_to_int(Jump.m_FreezePos.x) / 32;
		const int BaseFy = round_to_int(Jump.m_FreezePos.y) / 32;
		for(int Dy = -2; Dy <= 1; ++Dy)
		{
			for(int Dx = -2; Dx <= 2; ++Dx)
			{
				const vec2 CellCenter((BaseFx + Dx) * 32.0f + 16.0f, (BaseFy + Dy) * 32.0f + 16.0f);
				if(pCollision->GetCollisionAt(CellCenter.x, CellCenter.y) == TILE_SOLID)
					TryRayFrom(StartPos, CellCenter - StartPos, 0.1f);
			}
		}
		// Also probe solid blocks around the landing/unfreeze side (e.g. overhead block in Image 3).
		const int BaseUx = round_to_int(Jump.m_UnfreezePos.x) / 32;
		const int BaseUy = round_to_int(Jump.m_UnfreezePos.y) / 32;
		for(int Dy = -3; Dy <= 1; ++Dy)
		{
			for(int Dx = -2; Dx <= 2; ++Dx)
			{
				const vec2 CellCenter((BaseUx + Dx) * 32.0f + 16.0f, (BaseUy + Dy) * 32.0f + 16.0f);
				if(pCollision->GetCollisionAt(CellCenter.x, CellCenter.y) == TILE_SOLID)
					TryRayFrom(StartPos, CellCenter - StartPos, 0.25f);
			}
		}
		for(int k = 0; k < 12; ++k)
		{
			const float A = -pi + (2.0f * pi * (float)k) / 12.0f;
			TryRayFrom(StartPos, direction(A));
		}
		std::stable_sort(vScoredAims.begin(), vScoredAims.end(), [](const auto &A, const auto &B) { return A.m_Score > B.m_Score; });
		const size_t MaxAims = (DropJump && !DownDiagonal) ? 2 : (NarrowChimney ? 7 : 5);
		for(const auto &Entry : vScoredAims)
		{
			bool Dup = false;
			for(vec2 Prev : vHookAims)
			{
				const bool SameDir = CeilingJump ?
					(std::abs(Prev.x - Entry.m_Dir.x) < (NarrowChimney ? 0.008f : 0.04f) && std::abs(Prev.y - Entry.m_Dir.y) < 0.05f) :
					(dot(Prev, Entry.m_Dir) > 0.94f);
				if(SameDir)
				{
					Dup = true;
					break;
				}
			}
			if(!Dup)
			{
				vHookAims.push_back(Entry.m_Dir);
				if(vHookAims.size() >= MaxAims)
					break;
			}
		}
		std::stable_sort(vScoredWorld.begin(), vScoredWorld.end(), [](const auto &A, const auto &B) { return A.first > B.first; });
		for(const auto &Entry : vScoredWorld)
		{
			bool Dup = false;
			for(vec2 Prev : vWorldAnchors)
			{
				if(distance(Prev, Entry.second) < 28.0f)
				{
					Dup = true;
					break;
				}
			}
			if(!Dup)
			{
				vWorldAnchors.push_back(Entry.second);
				if(vWorldAnchors.size() >= 4)
					break;
			}
		}
	}

	struct CLaunchSpec
	{
		int m_Dir1 = 0;
		int m_Dir2 = 0;
		int m_TurnAt = -1;
		int m_Jump1 = -1;
		int m_Jump2 = -1;
		int m_HookMode = HOOK_NONE;
		vec2 m_HookAim = vec2(1.0f, 0.0f);
		int m_HookDelay = 0;
		int m_HookRelease = 0;
		int m_EdgeShift = 0;
		int m_KickMode = 0;
		bool m_AlignDrop = false; // actively steer/brake above shaft/unfreeze before dropping into freeze
		bool m_AlignChimney = false; // dead-center under 1-tile ceiling chimney before applying micro exit kick
		int m_PreAlign = 0; // 1 = auto-align under chimney/ceiling; 2 = back-step windup; 3 = energy-conversion drop/swing-out
		int m_PreTicks = 0;
		int m_PreDir = 0;
		vec2 m_HookAnchorWorld = {};
		bool m_UseWorldAnchor = false;
	};

	std::vector<CLaunchSpec> vSpecs;
	vSpecs.reserve(96);

	// 1. Compact, high-value momentum, jump, double-jump, and mid-air turn launches.
	for(int Dir1 : {ApproachDir, PrimaryDir})
	{
		if(Dir1 == PrimaryDir && ApproachDir == PrimaryDir && !vSpecs.empty())
			continue;
		for(int J1 : {-1, 0, 4})
		{
			vSpecs.push_back({Dir1, PrimaryDir, -1, J1, -1, HOOK_NONE, {}, 0, 0});
			if(J1 >= 0)
			{
				vSpecs.push_back({Dir1, PrimaryDir, -1, J1, J1 + 6, HOOK_NONE, {}, 0, 0});
				if(Dir1 != PrimaryDir)
					vSpecs.push_back({Dir1, PrimaryDir, J1 + 6, J1, J1 + 9, HOOK_NONE, {}, 0, 0});
			}
		}
	}
	vSpecs.push_back({0, PrimaryDir, 4, -1, -1, HOOK_NONE, {}, 0, 0});
	if(DownDiagonal)
	{
		// Two-stage drop-first-then-cut launches: drop clear of a ceiling lip/wall (8-16 ticks)
		// before accelerating or double-jumping sideways into a lower freeze/unfreeze gap (Images 1 & 3).
		for(int Delay : {8, 14})
		{
			vSpecs.push_back({0, PrimaryDir, Delay, -1, -1, HOOK_NONE, {}, 0, 0});
			vSpecs.push_back({0, PrimaryDir, Delay, Delay, -1, HOOK_NONE, {}, 0, 0});
			vSpecs.push_back({-PrimaryDir, PrimaryDir, Delay, Delay, -1, HOOK_NONE, {}, 0, 0});
		}
	}
	if(DropJump)
	{
		// Controlled drop aiming: active overhead centering (m_AlignDrop) + coasting/braking
		// lets the tee drop dead-center onto a narrow 1-tile floating TILE_UNFREEZE below!
		vSpecs.push_back({0, 0, -1, -1, -1, HOOK_NONE, {}, 0, 0, 0, 0, true});
		vSpecs.push_back({0, 0, -1, 0, -1, HOOK_NONE, {}, 0, 0, 0, 0, true});
		vSpecs.push_back({0, 0, -1, -1, -1, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({ApproachDir, 0, 3, -1, -1, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({ApproachDir, 0, 7, -1, -1, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({ApproachDir, -ApproachDir, 3, -1, -1, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({-ApproachDir, 0, 3, -1, -1, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({-ApproachDir, 0, 7, -1, -1, HOOK_NONE, {}, 0, 0});
	}
	if(CeilingJump)
	{
		vSpecs.push_back({ApproachDir, PrimaryDir, 6, 0, 6, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({ApproachDir, PrimaryDir, 10, 0, 12, HOOK_NONE, {}, 0, 0});
		vSpecs.push_back({-PrimaryDir, PrimaryDir, 8, 0, 10, HOOK_NONE, {}, 0, 0});
		if(NarrowChimney)
		{
			// Straight double-jump up a 1-tile chimney with micro-kick just before entering freeze.
			vSpecs.push_back({0, 0, -1, 0, 6, HOOK_NONE, {}, 0, 0, 0, 1, false, true});
			vSpecs.push_back({0, 0, -1, 0, 6, HOOK_NONE, {}, 0, 0, 0, 2, false, true});
			vSpecs.push_back({0, 0, -1, 0, 6, HOOK_NONE, {}, 0, 0, 0, 3, false, true});
		}
	}

	// 2. Active hook fling release.
	if(HookState == HOOK_GRABBED || HookState == HOOK_FLYING)
	{
		for(int Rel : {4, 10, 16})
		{
			vSpecs.push_back({PrimaryDir, PrimaryDir, -1, -1, -1, HOOK_KEEP, {}, 0, Rel});
			vSpecs.push_back({PrimaryDir, PrimaryDir, -1, Rel, -1, HOOK_KEEP, {}, 0, Rel});
		}
	}

	// 3. Compact hook-fling launches (immediate + built-in auto-align/windup so the tee commits
	// immediately on arrival instead of wandering around underneath/beside the gap!).
	const vec2 StartVel = pSim->Char()->Core()->m_Vel;
	const bool NeedChimneyAlign = NarrowChimney &&
		(std::abs(StartPos.x - Jump.m_FreezePos.x) > 2.5f || std::abs(StartVel.x) > 1.2f || StartPos.y < Jump.m_FreezePos.y + 44.0f);
	const bool NeedCeilingAlign = CeilingJump && !NarrowChimney &&
		(std::abs(StartPos.x - Jump.m_FreezePos.x) > 12.0f || std::abs(StartVel.x) > 3.0f || StartPos.y < Jump.m_EntryPos.y + 12.0f);
	const bool NeedSideWindup = !CeilingJump && !DropJump &&
		distance(StartPos, Jump.m_EntryPos) <= 140.0f && StartVel.x * (float)PrimaryDir < 4.5f;
	if(NeedSideWindup)
		vSpecs.push_back({PrimaryDir, PrimaryDir, -1, 0, 6, HOOK_NONE, {}, 0, 0, 0, 0, false, false, 2, 10});

	size_t AimIdx = 0;
	for(vec2 Aim : vHookAims)
	{
		if(CeilingJump)
		{
			// Diagonal wall/ceiling hooks for 2-5 tile ceiling freeze slabs:
			// Counter-strafing away from a side wall (-AimSign) cancels sideways pull into freeze walls
			// and channels hook pull straight upward (vy=-15) through thick freeze slabs onto TILE_UNFREEZE!
			const int AimSign = Aim.x >= 0.0f ? 1 : -1;
			if(NarrowChimney)
			{
				// Precision 1-tile solid-walled chimney climbs:
				// - Straight-up hook (|Aim.x| < 0.01) + 1-tick rightward micro-kick (KickMode=1..3)
				//   right before entering the hole works at ANY height (2..10 tiles below the hole!)
				//   with zero horizontal drift into the ceiling!
				// - Rightward-tilted hooks + EdgeShift=0/3/4 handle low-clearance rooms too.
				vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 28, 0, 0, false, false, 0, 0});
				if(std::abs(Aim.x) < 0.01f)
				{
					for(int Km : {1, 2, 3})
					{
						vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 36, 0, Km, false, false, 0, 0});
						if(NeedChimneyAlign)
						{
							vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 36, 0, Km, false, false, 1, 0});
							vSpecs.push_back({0, 0, -1, 0, -1, HOOK_THROW, Aim, 0, 36, 0, Km, false, false, 1, 0});
						}
					}
				}
				vSpecs.push_back({0, 0, -1, 0, -1, HOOK_THROW, Aim, 0, 28, 0, 0, false, false, 0, 0});
				vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 28, 3, 0, false, false, 0, 0});
				vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 2, 30, 3, 0, false, false, 0, 0});
				vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 28, 4, 0, false, false, 0, 0});
				vSpecs.push_back({0, 0, -1, 0, -1, HOOK_THROW, Aim, 2, 30, 3, 0, false, false, 0, 0});
				if(NeedChimneyAlign && AimIdx < 4)
				{
					vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 36, 0, 0, false, false, 1, 0});
					vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 36, 3, 0, false, false, 1, 0});
				}
				++AimIdx;
				continue;
			}
			if(std::abs(Aim.x) > 0.22f)
			{
				vSpecs.push_back({-AimSign, -AimSign, -1, 0, -1, HOOK_THROW, Aim, 0, 26, 0, 0});
				vSpecs.push_back({-AimSign, -AimSign, -1, -1, -1, HOOK_THROW, Aim, 0, 28, 0, 0});
				vSpecs.push_back({-AimSign, 0, 10, 0, -1, HOOK_THROW, Aim, 0, 26, 0, 0});
			}
			vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 26, 1, 0});
			vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 8, 34, 1, 0});
			vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 26, 0, 0});
			vSpecs.push_back({0, 0, -1, 0, -1, HOOK_THROW, Aim, 0, 24, 0, 0});
			vSpecs.push_back({PrimaryDir, PrimaryDir, -1, 0, -1, HOOK_THROW, Aim, 0, 20, 0, 0});
			if(NeedCeilingAlign && AimIdx < 3)
			{
				vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 26, 0, 0, false, false, 1, 0});
				vSpecs.push_back({0, 0, -1, 0, -1, HOOK_THROW, Aim, 0, 26, 0, 0, false, false, 1, 0});
			}
			if(std::abs(StartPos.x - Jump.m_FreezePos.x) > 10.0f)
				vSpecs.push_back({ApproachDir, PrimaryDir, 14, 5, 16, HOOK_THROW, Aim, 5, 18, 0, 0});
		}
		else if(DropJump)
		{
			// Brief wall hook pull + drop-alignment, plus delayed drop-then-swing hook (Images 1 & 3).
			vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 10, 0, 0, true});
			vSpecs.push_back({0, 0, -1, -1, -1, HOOK_THROW, Aim, 0, 16, 0, 0, true});
			vSpecs.push_back({0, PrimaryDir, 8, -1, -1, HOOK_THROW, Aim, 8, 22, 0, 0, false});
			vSpecs.push_back({0, PrimaryDir, 12, -1, -1, HOOK_THROW, Aim, 12, 26, 0, 0, false});
		}
		else
		{
			// Always try Jump1 = -1 (air-jump CONSERVED for post-wake survival!) FIRST before
			// spending air-jump at tick 0 or release (fixes dying after long jumps in Image 3).
			for(int Rel : {8, 15, 22})
			{
				vSpecs.push_back({PrimaryDir, PrimaryDir, -1, -1, -1, HOOK_THROW, Aim, 0, Rel});
				vSpecs.push_back({PrimaryDir, PrimaryDir, -1, 0, -1, HOOK_THROW, Aim, 0, Rel});
				vSpecs.push_back({PrimaryDir, PrimaryDir, -1, Rel, -1, HOOK_THROW, Aim, 0, Rel});
			}
			vSpecs.push_back({PrimaryDir, PrimaryDir, -1, -1, -1, HOOK_THROW, Aim, 4, 18});
			if(NeedSideWindup && AimIdx < 2)
			{
				vSpecs.push_back({PrimaryDir, PrimaryDir, -1, -1, -1, HOOK_THROW, Aim, 0, 15, 0, 0, false, false, 2, 10});
				vSpecs.push_back({PrimaryDir, PrimaryDir, -1, 0, -1, HOOK_THROW, Aim, 0, 15, 0, 0, false, false, 2, 10});
			}
			if(DownDiagonal)
				vSpecs.push_back({0, PrimaryDir, 8, -1, -1, HOOK_THROW, Aim, 8, 22});
		}
		++AimIdx;
	}

	// 4. Energy-conversion Phase-1 specs (free-drop / pull-back + live world-anchor whip):
	// Solves high/cramped A* entry tiles by releasing the hook to drop 1-5 tiles or back off
	// first, then dynamically aiming at AnchorWorld - CurPos so the hook curves gravity into
	// a high-speed pendulum slingshot across the freeze gap in one fluid motion!
	if(!NarrowChimney && !DropJump)
	{
		for(int PreT : {10, 18})
		{
			CLaunchSpec DropJumpSpec;
			DropJumpSpec.m_Dir1 = PrimaryDir;
			DropJumpSpec.m_Dir2 = PrimaryDir;
			DropJumpSpec.m_Jump1 = 0;
			DropJumpSpec.m_Jump2 = 7;
			DropJumpSpec.m_PreAlign = 3;
			DropJumpSpec.m_PreTicks = PreT;
			DropJumpSpec.m_PreDir = 0;
			vSpecs.push_back(DropJumpSpec);

			CLaunchSpec BackJumpSpec = DropJumpSpec;
			BackJumpSpec.m_PreDir = -PrimaryDir;
			vSpecs.push_back(BackJumpSpec);
		}
		const size_t WorldCount = std::min<size_t>(vWorldAnchors.size(), 3);
		for(size_t wi = 0; wi < WorldCount; ++wi)
		{
			const vec2 AnchorW = vWorldAnchors[wi];
			for(int PreT : {10, 18})
			{
				for(int Rel : {16, 22})
				{
					CLaunchSpec Spec;
					Spec.m_Dir1 = PrimaryDir;
					Spec.m_Dir2 = PrimaryDir;
					Spec.m_Jump1 = (Rel == 22) ? 22 : -1;
					Spec.m_HookMode = HOOK_THROW;
					Spec.m_HookRelease = Rel;
					Spec.m_PreAlign = 3;
					Spec.m_PreTicks = PreT;
					Spec.m_PreDir = 0;
					Spec.m_HookAnchorWorld = AnchorW;
					Spec.m_UseWorldAnchor = true;
					vSpecs.push_back(Spec);
				}
			}
			for(int PreT : {10, 18})
			{
				CLaunchSpec Spec;
				Spec.m_Dir1 = PrimaryDir;
				Spec.m_Dir2 = PrimaryDir;
				Spec.m_Jump1 = -1;
				Spec.m_HookMode = HOOK_THROW;
				Spec.m_HookRelease = 18;
				Spec.m_PreAlign = 3;
				Spec.m_PreTicks = PreT;
				Spec.m_PreDir = -PrimaryDir;
				Spec.m_HookAnchorWorld = AnchorW;
				Spec.m_UseWorldAnchor = true;
				vSpecs.push_back(Spec);
			}
		}
	}

	const float DropHeight = std::max(0.0f, Jump.m_UnfreezePos.y - StartPos.y);
	const int NeededDropTicks = (int)std::ceil(std::sqrt(DropHeight / 0.22f)) + 30;
	const int MaxLaunchTicks = DropJump ? std::clamp(NeededDropTicks, 76, 190) : (NarrowChimney ? 88 : (CeilingJump ? 68 : 48));
	constexpr int POST_WAKE_TICKS = 6;
	constexpr int MAX_PASSIVE_THAW_TICKS = 160;
	bool FoundBest = false;
	float BestScore = std::numeric_limits<float>::max();
	std::vector<CNetObj_PlayerInput> vBestSeq;
	std::vector<CNetObj_PlayerInput> vSeq;
	vSeq.reserve(MaxLaunchTicks + MAX_PASSIVE_THAW_TICKS);

	const int AfterDir = Jump.m_SafeAfter.x > Jump.m_UnfreezePos.x + 8.0f ? 1 : (Jump.m_SafeAfter.x < Jump.m_UnfreezePos.x - 8.0f ? -1 : 0);
	const auto PastBarrier = [&](vec2 At) {
		const float ExitProj = dot(Jump.m_ExitPos - Jump.m_FreezePos, BarrierAxis);
		const float CurProj = dot(At - Jump.m_FreezePos, BarrierAxis);
		return CurProj >= ExitProj - 8.0f || distance(At, Jump.m_UnfreezePos) <= 44.0f || distance(At, Jump.m_SafeAfter) <= 44.0f;
	};
	const bool IsSoloWorld = pSim->IsSolo();
	struct CSpecOutcome
	{
		bool m_Ok = false;
		float m_Score = std::numeric_limits<float>::max();
		std::vector<CNetObj_PlayerInput> m_Seq;
	};
	std::vector<CSpecOutcome> vOutcomes(vSpecs.size());

	// Run candidate rollouts in parallel on the shared worker pool (4x-6x faster wall-clock FPS!)
	// while keeping deterministic best-score selection across vOutcomes.
	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int Workers = std::max(1, std::min<int>((int)vSpecs.size(), std::min(8, Parallel.Count())));
	for(int w = 1; w < Workers; ++w)
		Parallel.WorkerSim(w - 1)->SeedFrom(*pSim);
	std::atomic<int> PassiveChecks{0};
	std::atomic<int> FoundInstant{0};

	Parallel.Run((int)vSpecs.size(), Workers, [&](int Worker, int SpecIdx) {
		CLocalSimTicks LocalTicks(m_SimTicks);
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->RejectFreezeContact(false);
		const CLaunchSpec &Spec = vSpecs[SpecIdx];
		pWork->Rewind();
		std::vector<CNetObj_PlayerInput> vSeq;
		vSeq.reserve(MaxLaunchTicks + 24);
		bool SawFreeze = pWork->Char()->m_FreezeTime > 0;
		bool HitUnfreezeTile = false;
		bool Cleared = false;
		bool UsedPassiveThaw = false;
		bool DidCeilingKick = false;
		int ChimneyKickTicks = 0;
		bool HasEndOverride = false;
		vec2 EndPosOverride = StartPos;
		vec2 WakeHitPos = StartPos;
		bool HasWakeHitPos = false;
		float RecoveryBonus = 0.0f;
		int WakeTick = -1;
		int PostTicks = 0;
		bool Failed = false;

		bool PreAligned = (Spec.m_PreAlign == 0);
		int AlignTick = 0;
		const int PreAlignCap = Spec.m_PreAlign == 1 ? 36 : ((Spec.m_PreAlign == 2 || Spec.m_PreAlign == 3) ? Spec.m_PreTicks : 0);
		const int MaxTotalTicks = MaxLaunchTicks + PreAlignCap;

		for(int t = 0; t < MaxTotalTicks + POST_WAKE_TICKS; ++t)
		{
			CNetObj_PlayerInput Input = Held;
			Input.m_WantedWeapon = 0;
			Input.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
			if(!Cleared)
			{
				CCharacter *pPre = pWork->Char();
				if(!PreAligned)
				{
					if(Spec.m_PreAlign == 1)
					{
						const float TargetX = Jump.m_FreezePos.x - (NarrowChimney && !Jump.m_HasUnfreeze && Spec.m_EdgeShift == 0 ? 1.5f : 0.0f);
						const float MinY = Jump.m_FreezePos.y + (NarrowChimney ? 44.0f : 36.0f);
						const float TolX = NarrowChimney ? (Spec.m_AlignChimney ? 6.0f : (Jump.m_HasUnfreeze ? 2.4f : 2.0f)) : 10.0f;
						const float TolVx = NarrowChimney ? (Spec.m_AlignChimney ? 2.6f : 1.15f) : 3.0f;
						if(std::abs(pPre->m_Pos.x - TargetX) <= TolX && std::abs(pPre->Core()->m_Vel.x) <= TolVx && pPre->m_Pos.y >= MinY)
						{
							PreAligned = true;
							AlignTick = t;
						}
						else if(t >= PreAlignCap - 2)
						{
							Failed = true;
							break;
						}
						else
						{
							const float Vx = pPre->Core()->m_Vel.x;
							const float StopX = pPre->m_Pos.x + (pPre->IsGrounded() ?
								Vx * 1.15f :
								(Vx * std::abs(Vx)) / 2.9f + Vx * 0.9f);
							const float ErrX = TargetX - StopX;
							Input.m_Direction = ErrX > 1.0f ? 1 : (ErrX < -1.0f ? -1 : 0);
							const bool WantAirSave = !pPre->IsGrounded() && !(pPre->GetJumped() & 2) &&
								pPre->Core()->m_Vel.y > 4.5f && pPre->m_Pos.y > Jump.m_FreezePos.y + 196.0f;
							Input.m_Jump = (WantAirSave && !(t == 0 && Held.m_Jump)) ? 1 : 0;
							Input.m_Hook = 0;
						}
					}
					else if(Spec.m_PreAlign == 2 || Spec.m_PreAlign == 3)
					{
						if(t >= Spec.m_PreTicks)
						{
							PreAligned = true;
							AlignTick = t;
						}
						else
						{
							Input.m_Direction = (Spec.m_PreAlign == 3) ? Spec.m_PreDir : -PrimaryDir;
							Input.m_Jump = 0;
							Input.m_Hook = 0;
						}
					}
				}
				if(PreAligned)
				{
					const int lt = t - AlignTick;
					const float KickYLimit = Spec.m_KickMode == 3 ? (Jump.m_FreezePos.y + 34.0f) :
						(Spec.m_KickMode == 2 ? (Jump.m_FreezePos.y + 24.0f) : (Jump.m_FreezePos.y + 16.0f));
					const int MaxKickTicks = 1;
					const bool WantCeilingKick = CeilingJump && Spec.m_KickMode > 0 && ChimneyKickTicks < MaxKickTicks && pPre->m_FreezeTime == 0 &&
						pPre->Core()->m_Vel.y < -7.0f &&
						pPre->m_Pos.y > Jump.m_FreezePos.y + 12.0f &&
						pPre->m_Pos.y + pPre->Core()->m_Vel.y <= KickYLimit;
					if(Spec.m_AlignDrop && pPre->m_FreezeTime == 0 && pPre->m_Pos.y < Jump.m_FreezePos.y - 12.0f)
					{
						const float TargetX = (pPre->m_Pos.y < Jump.m_FreezePos.y - 14.0f) ? Jump.m_FreezePos.x : Jump.m_UnfreezePos.x;
						const float PredX = pPre->m_Pos.x + pPre->Core()->m_Vel.x * 5.0f;
						const float Err = TargetX - PredX;
						Input.m_Direction = Err > 6.0f ? 1 : (Err < -6.0f ? -1 : 0);
					}
					else if(WantCeilingKick)
					{
						Input.m_Direction = (NarrowChimney && !Jump.m_HasUnfreeze) ? 1 : PrimaryDir;
						DidCeilingKick = true;
						++ChimneyKickTicks;
					}
					else if(Spec.m_AlignChimney && pPre->m_FreezeTime == 0 &&
						pPre->m_Pos.y > Jump.m_FreezePos.y + (NarrowChimney && !Jump.m_HasUnfreeze ? 62.0f : 34.0f))
					{
						// Hold the tee dead-on the 4px chimney channel while pulling up toward the hole,
						// releasing ~2 tiles below the lip so rightward hook pull glides cleanly onto the ledge!
						const float TargetX = Jump.m_FreezePos.x - (NarrowChimney && !Jump.m_HasUnfreeze ? 1.5f : 0.0f);
						const float PredX = pPre->m_Pos.x + pPre->Core()->m_Vel.x * 1.6f;
						const float Err = TargetX - PredX;
						Input.m_Direction = Err > 0.85f ? 1 : (Err < -0.85f ? -1 : 0);
					}
					else if(Spec.m_EdgeShift == 1)
						Input.m_Direction = (lt == 0) ? -PrimaryDir : (lt == 1 ? PrimaryDir : 0);
					else if(Spec.m_EdgeShift == 2)
						Input.m_Direction = (lt <= 1) ? -PrimaryDir : (lt <= 3 ? PrimaryDir : 0);
					else if(Spec.m_EdgeShift == 3)
						Input.m_Direction = (lt == 0) ? -1 : (lt == 2 ? 1 : 0);
					else if(Spec.m_EdgeShift == 4)
						Input.m_Direction = (lt == 0) ? -1 : (lt == 1 ? 1 : 0);
					else
						Input.m_Direction = (Spec.m_TurnAt >= 0 && lt >= Spec.m_TurnAt) ? Spec.m_Dir2 : Spec.m_Dir1;
					const bool WantJump = (lt == Spec.m_Jump1) || (lt == Spec.m_Jump2);
					Input.m_Jump = (WantJump && !(t == 0 && Held.m_Jump)) ? 1 : 0;
					if(t == 1 && AlignTick == 0 && Spec.m_Jump1 == 0 && Held.m_Jump)
						Input.m_Jump = 1;
					if(Spec.m_HookMode == HOOK_NONE)
						Input.m_Hook = 0;
					else if(Spec.m_HookMode == HOOK_KEEP)
						Input.m_Hook = (lt < Spec.m_HookRelease) ? 1 : 0;
					else
					{
						const bool ReleaseFirst = (AlignTick == 0 && HookState != HOOK_IDLE && lt == 0);
						vec2 AimDir = Spec.m_HookAim;
						bool WithinReach = true;
						if(Spec.m_UseWorldAnchor)
						{
							const vec2 Delta = Spec.m_HookAnchorWorld - pPre->m_Pos;
							const float Dist = length(Delta);
							AimDir = Dist > 0.001f ? (Delta / Dist) : vec2((float)PrimaryDir, -0.5f);
							const bool HoldingNow = pPre->Core()->m_HookState == HOOK_GRABBED || pPre->Core()->m_HookState == HOOK_FLYING;
							WithinReach = HoldingNow || (Dist > 24.0f && Dist <= HookLength + 12.0f);
						}
						Input.m_Hook = (!ReleaseFirst && WithinReach && lt >= Spec.m_HookDelay && lt < Spec.m_HookRelease) ? 1 : 0;
						Input.m_TargetX = round_to_int(AimDir.x * 500.0f);
						Input.m_TargetY = round_to_int(AimDir.y * 500.0f);
						if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
							Input.m_TargetX = 1;
					}
				}
			}
			else
			{
				Input.m_Direction = AfterDir;
				Input.m_Jump = 0;
				Input.m_Hook = 0;
			}

			LocalTicks.Tick();
			if(!pWork->Step(&Input) || pWork->Dead() || (pWork->RejectTeleports() && pWork->InTeleport()))
			{
				Failed = true;
				break;
			}
			vSeq.push_back(Input);

			CCharacter *pC = pWork->Char();
			if(pC->Core()->m_DeepFrozen || pC->Core()->m_LiveFrozen)
			{
				Failed = true;
				break;
			}
			const bool FrozenNow = pC->m_FreezeTime > 0;
			const int Cell = pCollision->GetPureMapIndex(pC->m_Pos);
			const bool InFreezeTile = CFlyPath::IsNormalFreezeTile(pCollision, Cell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell);
			const bool OnUnfreeze = CFlyPath::IsUnfreezeTile(pCollision, Cell);
			if(OnUnfreeze)
			{
				HitUnfreezeTile = true;
				if(!HasWakeHitPos)
				{
					WakeHitPos = pC->m_Pos;
					HasWakeHitPos = true;
				}
			}

			if(!Cleared)
			{
				if(!PreAligned)
				{
					if(FrozenNow || InFreezeTile)
					{
						Failed = true;
						break;
					}
					if(Spec.m_PreAlign == 3)
					{
						// Keep live-ping clearance during free-drop / swing-out Phase 1 (TILE_FREEZE
						// triggers at center m_Pos -> ±8px margin; TILE_DEATH at ±9.3px -> ±13px margin).
						bool TooCloseHazard = false;
						for(const vec2 Off : {vec2(-8.0f, -8.0f), vec2(8.0f, -8.0f), vec2(-8.0f, 8.0f), vec2(8.0f, 8.0f)})
						{
							const int MCell = pCollision->GetPureMapIndex(pC->m_Pos + Off);
							if(CFlyPath::IsNormalFreezeTile(pCollision, MCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, MCell))
							{
								TooCloseHazard = true;
								break;
							}
						}
						for(const vec2 Off : {vec2(-13.0f, -13.0f), vec2(13.0f, -13.0f), vec2(-13.0f, 13.0f), vec2(13.0f, 13.0f)})
						{
							const int MCell = pCollision->GetPureMapIndex(pC->m_Pos + Off);
							if(pCollision->GetTileIndex(MCell) == TILE_DEATH || pCollision->GetFrontTileIndex(MCell) == TILE_DEATH)
							{
								TooCloseHazard = true;
								break;
							}
						}
						if(TooCloseHazard)
						{
							Failed = true;
							break;
						}
					}
					continue;
				}
				const int LaunchElapsed = t - AlignTick;
				if(FrozenNow)
					SawFreeze = true;
				if(FrozenNow && InFreezeTile && pC->IsGrounded() && length(pC->Core()->m_Vel) < 1.2f)
				{
					Failed = true;
					break;
				}
				const bool ReachedFar = PastBarrier(pC->m_Pos);
				const bool CleanWake = !FrozenNow && !InFreezeTile && ReachedFar &&
					(SawFreeze || OnUnfreeze || distance(pC->m_Pos, Jump.m_UnfreezePos) < 36.0f || distance(pC->m_Pos, Jump.m_SafeAfter) < 36.0f);
				const int BelowCell = pCollision->GetPureMapIndex(pC->m_Pos + vec2(0.0f, 32.0f));
				const bool FallingBackIntoFreeze = !pC->IsGrounded() && pC->Core()->m_Vel.y >= 0.0f &&
					std::abs(pC->Core()->m_Vel.x) < 0.35f &&
					(CFlyPath::IsNormalFreezeTile(pCollision, BelowCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, BelowCell));
				if(CleanWake)
				{
					if(pC->IsGrounded())
					{
						Cleared = true;
						WakeTick = t;
					}
					else
					{
						// Mid-air wake: branch immediately from wake state and verify an active 18-tick
						// recovery that stays on the far side of the barrier (never hooking back up into
						// a freeze ceiling we just dropped through!).
						pWork->Checkpoint(0);
						const vec2 WakePos = pC->m_Pos;
						const bool PrevJumpHeld = !vSeq.empty() && vSeq.back().m_Jump != 0;
						std::vector<vec2> vWakeAims;
						if(HookLength > 32.0f)
						{
							std::vector<std::pair<float, vec2>> vScoredWake;
							const vec2 ToSafe = length(Jump.m_SafeAfter - WakePos) > 1.0f ? normalize(Jump.m_SafeAfter - WakePos) : vec2(0.0f, -1.0f);
							const auto TryWakeRay = [&](vec2 Dir, float Bonus = 0.0f) {
								if(length(Dir) < 0.001f)
									return;
								Dir = normalize(Dir);
								vec2 Hit;
								if(pCollision->IntersectLineTeleHook(WakePos, WakePos + Dir * HookLength, &Hit, nullptr, nullptr) != TILE_SOLID)
									return;
								const float Reach = distance(WakePos, Hit);
								if(Reach < 20.0f || Reach > HookLength)
									return;
								// On downward drops, avoid hooking straight back UP through the freeze ceiling we just crossed!
								const bool PullsBackIntoCeiling = DropJump && Dir.y < -0.35f &&
									!CFlyPath::SegmentSafe(pCollision, WakePos, WakePos + Dir * std::min(Reach, 96.0f), true, false, pWork->RejectTeleports());
								if(PullsBackIntoCeiling)
									return;
								const float UpBias = DropJump ? (std::abs(Dir.y) <= 0.45f ? 0.65f : 0.0f) : (Dir.y < -0.15f ? 1.0f : 0.0f);
								const float Score = UpBias + dot(Dir, ToSafe) * 0.85f - Reach / (HookLength * 2.0f) + Bonus;
								vScoredWake.emplace_back(Score, Dir);
							};
							TryWakeRay(Jump.m_SafeAfter - WakePos, 0.45f);
							TryWakeRay(Jump.m_SafeAfter + vec2(0.0f, 32.0f) - WakePos, 0.30f);
							for(int k = 0; k < 12; ++k)
							{
								const float A = -pi + (2.0f * pi * (float)k) / 12.0f;
								TryWakeRay(direction(A));
							}
							std::stable_sort(vScoredWake.begin(), vScoredWake.end(), [](const auto &A, const auto &B) { return A.first > B.first; });
							for(const auto &E : vScoredWake)
							{
								bool Dup = false;
								for(vec2 P : vWakeAims)
									if(dot(P, E.second) > 0.90f) { Dup = true; break; }
								if(!Dup)
								{
									vWakeAims.push_back(E.second);
									if(vWakeAims.size() >= 3)
										break;
								}
							}
						}

						struct CRecSpec
						{
							int m_Dir = 0;
							bool m_Jump = false;
							bool m_Hook = false;
							vec2 m_Aim = vec2(1.0f, 0.0f);
						};
						std::vector<CRecSpec> vRecSpecs;
						vRecSpecs.reserve(9);
						vRecSpecs.push_back({AfterDir, false, false, {}});
						vRecSpecs.push_back({AfterDir, true, false, {}});
						if(AfterDir != 0)
							vRecSpecs.push_back({-AfterDir, true, false, {}});
						for(vec2 Aim : vWakeAims)
						{
							vRecSpecs.push_back({AfterDir, true, true, Aim});
							vRecSpecs.push_back({AfterDir, false, true, Aim});
						}

						constexpr int RECOVERY_TICKS = 18;
						bool FoundRec = false;
						float BestRecScore = std::numeric_limits<float>::max();
						std::vector<CNetObj_PlayerInput> vBestRecSeq;
						std::vector<CNetObj_PlayerInput> vRecSeq;
						vRecSeq.reserve(RECOVERY_TICKS);

						for(const CRecSpec &Rec : vRecSpecs)
						{
							pWork->Restore(0);
							vRecSeq.clear();
							bool RecOk = true;
							int GroundedSafe = 0;
							for(int r = 0; r < RECOVERY_TICKS; ++r)
							{
								CNetObj_PlayerInput RIn = Held;
								RIn.m_WantedWeapon = 0;
								RIn.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
								RIn.m_Direction = Rec.m_Dir;
								const int JumpOnTick = PrevJumpHeld ? 1 : 0;
								RIn.m_Jump = (Rec.m_Jump && r == JumpOnTick) ? 1 : 0;
								if(Rec.m_Hook)
								{
									RIn.m_Hook = 1;
									RIn.m_TargetX = round_to_int(Rec.m_Aim.x * 500.0f);
									RIn.m_TargetY = round_to_int(Rec.m_Aim.y * 500.0f);
									if(RIn.m_TargetX == 0 && RIn.m_TargetY == 0)
										RIn.m_TargetX = 1;
								}
								else
								{
									RIn.m_Hook = 0;
								}
								LocalTicks.Tick();
								if(!pWork->Step(&RIn) || pWork->Dead() || (pWork->RejectTeleports() && pWork->InTeleport()))
								{
									RecOk = false;
									break;
								}
								vRecSeq.push_back(RIn);
								CCharacter *pW = pWork->Char();
								const int WCell = pCollision->GetPureMapIndex(pW->m_Pos);
								const bool WInFreeze = CFlyPath::IsNormalFreezeTile(pCollision, WCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, WCell);
								if(pW->m_FreezeTime > 0 || pW->Core()->m_DeepFrozen || pW->Core()->m_LiveFrozen || WInFreeze)
								{
									RecOk = false;
									break;
								}
								if(pW->IsGrounded())
								{
									if(++GroundedSafe >= 4)
										break;
								}
								else
								{
									GroundedSafe = 0;
								}
							}
							if(!RecOk || !pWork->Alive())
								continue;
							CCharacter *pW = pWork->Char();
							// Strict dead-end guard: after waking mid-air, never accept a state hanging
							// over a freeze pit with no freeze-free upward/horizontal hookable solid wall!
							const vec2 Projected = pW->m_Pos + pW->Core()->m_Vel * 8.0f + vec2(0.0f, 16.0f);
							bool HasHookSupport = false;
							if(HookLength > 32.0f)
							{
								const float SafeReach = HookLength * 0.88f;
								for(int k = 0; k < 12; ++k)
								{
									const float A = -pi + (2.0f * pi * (float)k) / 12.0f;
									const vec2 Dir = direction(A);
									if(Dir.y > 0.15f)
										continue;
									vec2 Hit;
									if(pCollision->IntersectLineTeleHook(pW->m_Pos, pW->m_Pos + Dir * SafeReach, &Hit, nullptr, nullptr) == TILE_SOLID &&
										distance(pW->m_Pos, Hit) >= 16.0f &&
										CFlyPath::SegmentSafe(pCollision, pW->m_Pos, pW->m_Pos + Dir * std::min(distance(pW->m_Pos, Hit), 64.0f), true, false, pWork->RejectTeleports()))
									{
										HasHookSupport = true;
										break;
									}
								}
							}
							const bool HookedSafely = pW->Core()->m_HookState == HOOK_GRABBED &&
								pW->Core()->m_HookPos.y <= pW->m_Pos.y + 48.0f;
							const bool HasAirJumpLeft = !(pW->GetJumped() & 2);
							const bool CaughtSafely = pW->IsGrounded() || HookedSafely ||
								((HasAirJumpLeft || pW->Core()->m_Vel.y <= 1.2f) && HasHookSupport &&
								 CFlyPath::SegmentSafe(pCollision, pW->m_Pos, Projected, true, true, pWork->RejectTeleports()));
							if(!CaughtSafely)
								continue;
							const float BacktrackPenalty = dot(pW->m_Pos - Jump.m_ExitPos, BarrierAxis) < -16.0f ? 260.0f : 0.0f;
							const float JumpConserveBonus = (pW->IsGrounded() || HasAirJumpLeft) ? -22.0f : 0.0f;
							const float RScore = BacktrackPenalty + JumpConserveBonus +
								(pW->IsGrounded() ? -45.0f : (HookedSafely ? -25.0f : 0.0f)) +
								std::max(0.0f, pW->Core()->m_Vel.y) * 4.0f +
								distance(pW->m_Pos, Jump.m_SafeAfter) * 0.35f +
								(Rec.m_Hook ? 6.0f : 0.0f);
							if(!FoundRec || RScore < BestRecScore)
							{
								FoundRec = true;
								BestRecScore = RScore;
								vBestRecSeq = vRecSeq;
								EndPosOverride = pW->m_Pos;
								HasEndOverride = true;
								RecoveryBonus = (pW->IsGrounded() ? -35.0f : (HookedSafely ? -15.0f : 0.0f)) + BacktrackPenalty;
							}
						}
						if(FoundRec)
						{
							vSeq.insert(vSeq.end(), vBestRecSeq.begin(), vBestRecSeq.end());
							Cleared = true;
							WakeTick = t;
							PostTicks = POST_WAKE_TICKS;
							break;
						}
						Failed = true;
						break;
					}
				}
				else if(FrozenNow && !InFreezeTile && ReachedFar && !FallingBackIntoFreeze &&
					pC->m_FreezeTime <= MAX_PASSIVE_THAW_TICKS - 6 &&
					(pC->IsGrounded() || LaunchElapsed >= MaxLaunchTicks - 1))
				{
					if(FoundInstant.load(std::memory_order_relaxed) != 0)
					{
						Failed = true;
						break;
					}
					const int MaxPassiveChecks = Jump.m_HasUnfreeze ? 24 : 48;
					if(PassiveChecks.fetch_add(1, std::memory_order_relaxed) >= MaxPassiveChecks)
					{
						Failed = true;
						break;
					}
					CNetObj_PlayerInput Coast = Input;
					Coast.m_Direction = 0;
					Coast.m_Jump = 0;
					Coast.m_Hook = 0;
					bool ThawOk = false;
					int ThawTicks = 0;
					int SafeAfterThaw = 0;
					int RestingSafeTicks = 0;
					for(int w = 0; w < MAX_PASSIVE_THAW_TICKS; ++w)
					{
						LocalTicks.Tick();
						if(!pWork->Step(&Coast) || pWork->Dead() || (pWork->RejectTeleports() && pWork->InTeleport()))
							break;
						vSeq.push_back(Coast);
						CCharacter *pW = pWork->Char();
						if(pW->Core()->m_DeepFrozen || pW->Core()->m_LiveFrozen)
							break;
						const int WCell = pCollision->GetPureMapIndex(pW->m_Pos);
						const bool WInFreeze = CFlyPath::IsNormalFreezeTile(pCollision, WCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, WCell);
						if(WInFreeze)
							break;
						++ThawTicks;
						if(pW->m_FreezeTime == 0)
						{
							if(++SafeAfterThaw >= POST_WAKE_TICKS)
							{
								ThawOk = PastBarrier(pW->m_Pos);
								break;
							}
						}
						else
						{
							SafeAfterThaw = 0;
							if(IsSoloWorld && pW->IsGrounded() && length(pW->Core()->m_Vel) < 0.15f && PastBarrier(pW->m_Pos))
							{
								if(++RestingSafeTicks >= 3)
								{
									const int Pad = std::min(pW->m_FreezeTime + POST_WAKE_TICKS, MAX_PASSIVE_THAW_TICKS - w);
									for(int p = 0; p < Pad; ++p)
										vSeq.push_back(Coast);
									ThawTicks += Pad;
									ThawOk = true;
									break;
								}
							}
							else
							{
								RestingSafeTicks = 0;
							}
						}
					}
					if(ThawOk)
					{
						Cleared = true;
						UsedPassiveThaw = true;
						WakeTick = t + ThawTicks;
						PostTicks = POST_WAKE_TICKS;
						break;
					}
					Failed = true;
					break;
				}
				else if(LaunchElapsed >= MaxLaunchTicks - 1)
				{
					Failed = true;
					break;
				}
			}
			else
			{
				if(FrozenNow || InFreezeTile)
				{
					Failed = true;
					break;
				}
				if(++PostTicks >= POST_WAKE_TICKS)
					break;
			}
		}

		if(Failed || !Cleared || PostTicks < POST_WAKE_TICKS || !pWork->Alive())
			return;

		if(!UsedPassiveThaw)
			FoundInstant.store(1, std::memory_order_relaxed);
		const vec2 EndPos = HasEndOverride ? EndPosOverride : pWork->Char()->m_Pos;
		const float PassivePenalty = UsedPassiveThaw ? (Jump.m_HasUnfreeze ? 650.0f : 220.0f) : 0.0f;
		const float UnfreezeBonus = HitUnfreezeTile ? -80.0f : 0.0f;
		const float ConserveJumpBonus = (pWork->Char()->IsGrounded() || !(pWork->Char()->GetJumped() & 2)) ? -20.0f : 0.0f;
		float DropCenterPenalty = 0.0f;
		if(DropJump && Jump.m_HasUnfreeze && HasWakeHitPos)
		{
			const float XOff = std::abs(WakeHitPos.x - Jump.m_UnfreezePos.x);
			DropCenterPenalty = XOff * 2.5f + (XOff > 12.0f ? 60.0f : 0.0f);
		}
		const float PreDropPenalty = (Spec.m_PreAlign == 3) ? ((float)Spec.m_PreTicks * 1.6f + (UsedPassiveThaw ? 400.0f : 0.0f)) : 0.0f;
		vOutcomes[SpecIdx].m_Ok = true;
		vOutcomes[SpecIdx].m_Score = PassivePenalty + UnfreezeBonus + ConserveJumpBonus + RecoveryBonus + DropCenterPenalty + PreDropPenalty +
			(float)WakeTick * 1.2f +
			distance(EndPos, Jump.m_UnfreezePos) * 0.45f +
			distance(EndPos, Jump.m_SafeAfter) * 0.35f +
			(Spec.m_HookMode == HOOK_THROW ? 3.0f : 0.0f);
		vOutcomes[SpecIdx].m_Seq = std::move(vSeq);
	});

	for(auto &Outcome : vOutcomes)
	{
		if(Outcome.m_Ok && (!FoundBest || Outcome.m_Score < BestScore))
		{
			FoundBest = true;
			BestScore = Outcome.m_Score;
			vBestSeq = std::move(Outcome.m_Seq);
		}
	}

	pSim->RejectFreezeContact(WasRejectFreeze);
	pSim->Rewind();
	if(!FoundBest || vBestSeq.empty())
		return false;

	m_vTravelSequence = std::move(vBestSeq);
	m_TravelSwitch = -1;
	m_PlanTicks = (int)m_vTravelSequence.size();
	m_HasPlan = true;
	m_UnfreezePlan = true;
	m_ParkourPlan = false;
	m_PlanHandBack = false;
	m_WonSafe = true;
	*pOut = PlanInput(Held, 0);
	return true;
}

bool CNullPlanner::PlanSurvivesUnfreeze(CNullSim *pSim, const CNetObj_PlayerInput &Held, int From, int Ticks)
{
	if(!m_HasPlan || !m_UnfreezePlan || m_vTravelSequence.empty())
		return false;
	const int Remaining = (int)m_vTravelSequence.size() - From;
	if(Remaining <= 0)
		return false;
	const bool IsSoloWorld = pSim->IsSolo();
	const int Steps = std::min(Remaining, std::max(Ticks, std::min(Remaining, 54)));
	const bool WasRejectFreeze = pSim->RejectFreezeContact();
	pSim->RejectFreezeContact(false);
	pSim->Rewind();
	bool Ok = true;
	bool SettledOnSafeFloor = false;
	int RestingSafeTicks = 0;
	const CCollision *pCollision = pSim->Collision();
	for(int Tick = 0; Tick < Steps; ++Tick)
	{
		const CNetObj_PlayerInput Input = PlanInput(Held, From + Tick);
		m_SimTicks.fetch_add(1, std::memory_order_relaxed);
		if(!pSim->Step(&Input) || pSim->Dead() || (pSim->RejectTeleports() && pSim->InTeleport()))
		{
			Ok = false;
			break;
		}
		CCharacter *pC = pSim->Char();
		if(pC->Core()->m_DeepFrozen || pC->Core()->m_LiveFrozen)
		{
			Ok = false;
			break;
		}
		if(IsSoloWorld && pC->m_FreezeTime > 0 && pC->IsGrounded() && length(pC->Core()->m_Vel) < 0.15f && pCollision)
		{
			const int Cell = pCollision->GetPureMapIndex(pC->m_Pos);
			if(!CFlyPath::IsNormalFreezeTile(pCollision, Cell) && !CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell))
			{
				if(++RestingSafeTicks >= 3)
				{
					SettledOnSafeFloor = true;
					break;
				}
			}
			else
				RestingSafeTicks = 0;
		}
		else
			RestingSafeTicks = 0;
	}
	if(Ok && (!pSim->Alive() || (!SettledOnSafeFloor && Steps >= Remaining && pSim->Char()->m_FreezeTime > 0)))
		Ok = false;
	pSim->RejectFreezeContact(WasRejectFreeze);
	return Ok;
}

bool CNullPlanner::PlanParkourJump(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath::CParkourJump &Jump, float HookLength, CNetObj_PlayerInput *pOut)
{
	pSim->Rewind();
	if(!pSim->Alive() || !pSim->Collision())
		return false;

	const CCollision *pCollision = pSim->Collision();
	CCharacter *pStartChar = pSim->Char();
	const vec2 StartPos = pStartChar->m_Pos;
	const vec2 StartVel = pStartChar->Core()->m_Vel;
	const bool StartGrounded = pStartChar->IsGrounded();
	const int Dir = Jump.m_Dir >= 0 ? 1 : -1;
	const float DistToWall = (Jump.m_WallCorner.x - StartPos.x) * (float)Dir;
	const float DistToLip = (Jump.m_TakeoffLip.x - StartPos.x) * (float)Dir;

	const auto SetRelativeAim = [](CNetObj_PlayerInput &Input, vec2 Delta) {
		const float Len = length(Delta);
		if(Len > 0.001f)
		{
			const vec2 Scaled = (Delta / Len) * AIM_DISTANCE;
			Input.m_TargetX = round_to_int(Scaled.x);
			Input.m_TargetY = round_to_int(Scaled.y);
		}
		if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
			Input.m_TargetX = 1;
	};

	struct CParkourSpec
	{
		int m_Mode = 0; // 0 = run+apexDJ, 1 = floor-hook slingshot+apexDJ, 2 = wall-top hook-whip
		int m_BackTicks = 0;
		int m_JumpMode = -2; // -2 = exact lip jump, -1 = airborne (no ground jump), >=0 = sprint ticks before jump
		int m_InitialJump = 0;
		int m_HookTiming = 0; // slingshot: 0 = pre-lip ground boost, 1 = post-jump aerial boost
		int m_PostJumpDelay = 2;
		int m_HookHold = 10;
		int m_SwingDir = 1;
		float m_DjVel = 0.0f; // >=500 means conserve DJ
		vec2 m_AnchorPos = {};
	};

	std::vector<CParkourSpec> vSpecs;
	vSpecs.reserve(64);

	// 1. Precision running jump + exact lip timing + apex-timed double-jump (no hook needed).
	{
		std::vector<int> vBacks{0};
		if(StartGrounded && (Jump.m_HasGap || DistToWall < 112.0f || StartVel.x * (float)Dir < 6.5f))
		{
			vBacks.push_back(8);
			vBacks.push_back(14);
		}
		for(int Back : vBacks)
		{
			if(!StartGrounded)
			{
				for(float DjVel : {-1.5f, 0.0f, 1.5f, 999.0f})
				{
					CParkourSpec Spec;
					Spec.m_Mode = 0;
					Spec.m_BackTicks = 0;
					Spec.m_JumpMode = -1;
					Spec.m_DjVel = DjVel;
					vSpecs.push_back(Spec);
				}
				break;
			}
			if(Jump.m_HasGap)
			{
				for(float DjVel : {-1.5f, 0.0f, 1.5f, 999.0f})
				{
					CParkourSpec Spec;
					Spec.m_Mode = 0;
					Spec.m_BackTicks = Back;
					Spec.m_JumpMode = -2;
					Spec.m_DjVel = DjVel;
					vSpecs.push_back(Spec);
				}
			}
			else
			{
				for(int JDelay : {0, 5, 10})
				{
					if(Back > 0 && JDelay == 10)
						continue;
					for(float DjVel : {-1.5f, 0.0f, 999.0f})
					{
						CParkourSpec Spec;
						Spec.m_Mode = 0;
						Spec.m_BackTicks = Back;
						Spec.m_JumpMode = JDelay;
						Spec.m_DjVel = DjVel;
						vSpecs.push_back(Spec);
					}
				}
			}
		}
	}

	// 2. Floor/ledge hook-boost slingshot for wide unsupported gaps and high NOHOOK walls.
	if(HookLength > 64.0f && (Jump.m_HasGap || !Jump.m_WallHookable))
	{
		const vec2 RefPos = Jump.m_HasGap ? Jump.m_TakeoffLip : StartPos;
		const int RefTx = round_to_int(RefPos.x) / 32;
		const int RefTy = round_to_int(RefPos.y) / 32;
		const int MapW = pCollision->GetWidth();
		const int MapH = pCollision->GetHeight();
		vec2 BestFarFloor = {};
		float BestFarScore = -1e9f;
		vec2 BestMidFloor = {};
		float BestMidScore = -1e9f;
		vec2 BestHighSolid = {};
		float BestHighScore = -1e9f;
		const vec2 ProbeStart = RefPos + vec2((float)Dir * 12.0f, -8.0f);
		const vec2 ProbeMidAir = RefPos + vec2((float)Dir * 160.0f, -96.0f);
		for(int Dx = 3; Dx <= 15; ++Dx)
		{
			const int Tx = RefTx + Dir * Dx;
			if(Tx < 0 || Tx >= MapW)
				continue;
			for(int Dy = -5; Dy <= 9; ++Dy)
			{
				const int Ty = RefTy + Dy;
				if(Ty < 1 || Ty >= MapH)
					continue;
				const vec2 Center(Tx * 32.0f + 16.0f, Ty * 32.0f + 16.0f);
				if(pCollision->GetCollisionAt(Center.x, Center.y) != TILE_SOLID)
					continue;
				const bool TopExposed = !pCollision->CheckPoint(vec2(Center.x, (Ty - 1) * 32.0f + 16.0f));
				const bool FrontExposed = (Tx - Dir >= 0 && Tx - Dir < MapW) &&
					!pCollision->CheckPoint(vec2((Tx - Dir) * 32.0f + 16.0f, Center.y));
				if(!TopExposed && !FrontExposed)
					continue;
				const vec2 AimPt(Center.x - (float)Dir * 10.0f, TopExposed ? (Ty * 32.0f + 4.0f) : Center.y);
				const float DistGround = distance(ProbeStart, AimPt);
				const float DistAir = distance(ProbeMidAir, AimPt);
				if(DistGround > HookLength + 12.0f && DistAir > HookLength)
					continue;
				const vec2 CheckOrigin = DistGround <= HookLength + 12.0f ? ProbeStart : ProbeMidAir;
				vec2 Hit;
				if(pCollision->IntersectLineTeleHook(CheckOrigin, AimPt, &Hit, nullptr) != TILE_SOLID)
					continue;
				const float Forward = (Hit.x - RefPos.x) * (float)Dir;
				if(Forward < 72.0f)
					continue;
				if(Hit.y >= RefPos.y - 8.0f)
				{
					const float FarScore = Forward - (Hit.y - RefPos.y) * 0.35f;
					if(FarScore > BestFarScore)
					{
						BestFarScore = FarScore;
						BestFarFloor = Hit;
					}
					if(DistGround <= HookLength && Forward <= 355.0f)
					{
						const float MidScore = Forward - (Hit.y - RefPos.y) * 0.35f;
						if(MidScore > BestMidScore)
						{
							BestMidScore = MidScore;
							BestMidFloor = Hit;
						}
					}
				}
				else
				{
					const float HighScore = (RefPos.y - Hit.y) * 1.4f + Forward * 0.4f;
					if(HighScore > BestHighScore)
					{
						BestHighScore = HighScore;
						BestHighSolid = Hit;
					}
				}
			}
		}
		std::vector<vec2> vAnchors;
		if(BestFarScore > -1e8f)
			vAnchors.push_back(BestFarFloor);
		if(BestMidScore > -1e8f && (vAnchors.empty() || distance(BestMidFloor, vAnchors[0]) > 48.0f))
			vAnchors.push_back(BestMidFloor);
		if(BestHighScore > -1e8f && std::none_of(vAnchors.begin(), vAnchors.end(), [&](vec2 A) { return distance(A, BestHighSolid) < 48.0f; }))
			vAnchors.push_back(BestHighSolid);

		for(const vec2 &Anchor : vAnchors)
		{
			const int BackRun = (StartGrounded && DistToLip < 56.0f && StartVel.x * (float)Dir < 6.0f) ? 8 : 0;
			// Continuous floor-hook slingshot: throw as soon as LOS clears the takeoff lip,
			// jump cleanly at the lip WITHOUT dropping the hook, ride it across the gap (Hold=28)
			// or release early (Hold=8), then fire apex DJ!
			for(int Hold : {8, 28})
			{
				for(float DjVel : {-1.5f, 0.5f})
				{
					CParkourSpec Spec;
					Spec.m_Mode = 1;
					Spec.m_BackTicks = BackRun;
					Spec.m_JumpMode = StartGrounded ? -2 : -1;
					Spec.m_HookTiming = 0;
					Spec.m_HookHold = Hold;
					Spec.m_DjVel = DjVel;
					Spec.m_AnchorPos = Anchor;
					vSpecs.push_back(Spec);
				}
			}
			// Post-jump aerial floor-hook slingshot: ride the hook at vx~14-15 all the way
			// until passing over the anchor (Hold=26) or release mid-flight (Hold=10), then apex DJ!
			for(int Delay : {1, 7, 13})
			{
				for(int Hold : {10, 26})
				{
					CParkourSpec Spec;
					Spec.m_Mode = 1;
					Spec.m_BackTicks = BackRun;
					Spec.m_JumpMode = StartGrounded ? -2 : -1;
					Spec.m_HookTiming = 1;
					Spec.m_PostJumpDelay = Delay;
					Spec.m_HookHold = Hold;
					Spec.m_DjVel = -1.5f;
					Spec.m_AnchorPos = Anchor;
					vSpecs.push_back(Spec);
				}
			}
		}
	}

	// 3. Top-corner hook-whip & wall-hug back-off vault for freestanding hookable walls.
	if(HookLength > 64.0f && Jump.m_WallHookable)
	{
		const vec2 CornerTop = Jump.m_WallCorner + vec2((float)Dir * 5.0f, 6.0f);
		const vec2 CornerLow = Jump.m_WallCorner + vec2((float)Dir * 5.0f, 22.0f);
		const float CornerDist = distance(StartPos, CornerTop);
		const bool TooClose = DistToWall < 68.0f || CornerDist < 64.0f || Jump.m_UrgentCorner;
		std::vector<int> vBacks{0};
		if(TooClose)
		{
			vBacks.push_back(5);
			vBacks.push_back(10);
			vBacks.push_back(15);
		}
		for(int Back : vBacks)
		{
			for(int CornerIdx = 0; CornerIdx < 2; ++CornerIdx)
			{
				if(Back > 0 && CornerIdx == 1)
					continue;
				const vec2 Anchor = CornerIdx == 0 ? CornerTop : CornerLow;
				for(int SwingDir : {Dir, -Dir})
				{
					if(CornerIdx == 1 && SwingDir == -Dir)
						continue;
					for(int Hold : {8, 14, 20})
					{
						if(Back >= 15 && Hold == 20)
							continue;
						CParkourSpec Spec;
						Spec.m_Mode = 2;
						Spec.m_BackTicks = Back;
						Spec.m_InitialJump = (Back == 0 && StartGrounded && DistToWall > 72.0f) ? 1 : (Back > 0 && !StartGrounded ? 0 : (Back == 5 ? 1 : 0));
						Spec.m_HookHold = Hold;
						Spec.m_SwingDir = SwingDir;
						Spec.m_DjVel = -0.5f;
						Spec.m_AnchorPos = Anchor;
						vSpecs.push_back(Spec);
					}
				}
			}
		}
	}

	if(vSpecs.empty())
		return false;

	struct CParkourOutcome
	{
		bool m_Ok = false;
		float m_Score = 1e9f;
		std::vector<CNetObj_PlayerInput> m_Seq;
	};
	std::vector<CParkourOutcome> vOutcomes(vSpecs.size());

	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int Workers = std::min((int)vSpecs.size(), Parallel.Count());
	for(int Worker = 1; Worker < Workers; ++Worker)
		Parallel.WorkerSim(Worker - 1)->SeedFrom(*pSim);

	const int MaxTicks = Jump.m_HasGap ? 114 : 84;
	const int PostSafeTicks = 6;

	Parallel.Run((int)vSpecs.size(), std::max(1, Workers), [&](int Worker, int SpecIdx) {
		CLocalSimTicks SimTicks(m_SimTicks);
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->Rewind();
		const CParkourSpec &Spec = vSpecs[SpecIdx];

		std::vector<CNetObj_PlayerInput> vSeq;
		vSeq.reserve(MaxTicks);

		int BackLeft = Spec.m_BackTicks;
		int SprintTicks = 0;
		bool DidGroundJump = (Spec.m_JumpMode == -1);
		bool DidAirJump = false;
		int AirTicksAfterJump = 0;
		bool HookThrown = false;
		bool HookFinished = false;
		int HookTicks = 0;
		bool UsedHook = false;
		bool Cleared = false;
		int ClearTick = MaxTicks;
		int PostTicks = 0;
		bool Failed = false;

		for(int t = 0; t < MaxTicks; ++t)
		{
			if(!pWork->Alive())
			{
				Failed = true;
				break;
			}
			CCharacter *pChar = pWork->Char();
			const auto *pCore = pChar->Core();
			const vec2 CurPos = pChar->m_Pos;
			const vec2 CurVel = pCore->m_Vel;
			const bool Grounded = pChar->IsGrounded();
			const bool CanJumpNow = !(pChar->GetJumped() & 1);
			const bool HasAirJump = !(pChar->GetJumped() & 2);

			CNetObj_PlayerInput Input = Held;
			Input.m_Direction = 0;
			Input.m_Jump = 0;
			Input.m_Hook = 0;
			Input.m_Fire = 0;
			Input.m_WantedWeapon = 0;
			SetRelativeAim(Input, vec2((float)Dir * 160.0f, -48.0f));

			if(Cleared)
			{
				// Post-clear verification: steer cleanly onto/across the landing surface without falling back.
				const bool OnTopGrounded = Grounded && CurPos.y <= Jump.m_LandPos.y + 8.0f;
				Input.m_Direction = (OnTopGrounded && (CurPos.x - Jump.m_LandPos.x) * (float)Dir > 20.0f) ? 0 : Dir;
			}
			else if(Spec.m_Mode == 0)
			{
				// Precision running jump + lip jump + apex-timed DJ.
				if(BackLeft > 0)
				{
					const bool BackCliff = Grounded && !pCollision->CheckPoint(CurPos + vec2((float)(-Dir) * 18.0f, 18.0f));
					if(BackCliff || pCore->m_Colliding != 0)
						BackLeft = 0;
					else
					{
						Input.m_Direction = -Dir;
						--BackLeft;
					}
				}
				if(BackLeft == 0)
				{
					Input.m_Direction = Dir;
					if(!DidGroundJump && Grounded && CanJumpNow)
					{
						bool WantJump = false;
						if(Spec.m_JumpMode == -2)
						{
							// Jump on the exact last grounded tick before the trailing foot leaves the lip!
							const float NextTrailing = CurPos.x + CurVel.x - (float)Dir * 13.0f;
							const bool AtLastGroundedTick = (NextTrailing - Jump.m_TakeoffLip.x) * (float)Dir >= 0.0f;
							const bool AtVeryEdge = (CurPos.x - Jump.m_TakeoffLip.x) * (float)Dir >= 11.0f;
							WantJump = AtLastGroundedTick || AtVeryEdge || pCore->m_Colliding != 0;
						}
						else if(SprintTicks >= Spec.m_JumpMode)
						{
							WantJump = true;
						}
						if(WantJump)
						{
							Input.m_Jump = 1;
							DidGroundJump = true;
						}
						++SprintTicks;
					}
					else if(!Grounded && !DidAirJump && HasAirJump && CanJumpNow && Spec.m_DjVel < 500.0f)
					{
						if(CurVel.y >= Spec.m_DjVel && CurPos.y > Jump.m_LandPos.y - 6.0f)
						{
							Input.m_Jump = 1;
							DidAirJump = true;
						}
					}
				}
			}
			else if(Spec.m_Mode == 1)
			{
				// Floor/ledge hook-boost slingshot + exact lip jump + apex-timed DJ.
				if(BackLeft > 0)
				{
					const bool BackCliff = Grounded && !pCollision->CheckPoint(CurPos + vec2((float)(-Dir) * 18.0f, 18.0f));
					if(BackCliff || pCore->m_Colliding != 0)
						BackLeft = 0;
					else
					{
						Input.m_Direction = -Dir;
						--BackLeft;
					}
				}
				if(BackLeft == 0)
				{
					Input.m_Direction = Dir;
					if(!DidGroundJump && Grounded && CanJumpNow)
					{
						const float NextTrailing = CurPos.x + CurVel.x - (float)Dir * 13.0f;
						const bool AtLastGroundedTick = (NextTrailing - Jump.m_TakeoffLip.x) * (float)Dir >= 0.0f;
						const bool AtVeryEdge = (CurPos.x - Jump.m_TakeoffLip.x) * (float)Dir >= 11.0f;
						if(AtLastGroundedTick || AtVeryEdge || pCore->m_Colliding != 0)
						{
							Input.m_Jump = 1;
							DidGroundJump = true;
						}
					}
					else if(DidGroundJump && !Grounded)
					{
						++AirTicksAfterJump;
					}

					const bool WantHookWindow = (Spec.m_HookTiming == 0) ?
						true :
						(DidGroundJump && AirTicksAfterJump >= Spec.m_PostJumpDelay);
					if(!HookFinished && WantHookWindow)
					{
						const float AnchorDist = distance(CurPos, Spec.m_AnchorPos);
						if(!HookThrown)
						{
							// Allow throwing slightly before HookLength since forward motion closes ~30-45px during hook flight.
							if(AnchorDist > 48.0f && AnchorDist <= HookLength + 20.0f)
							{
								vec2 CheckHit;
								const vec2 RayEnd = CurPos + normalize(Spec.m_AnchorPos - CurPos) * (AnchorDist + 16.0f);
								const bool ClearLos = pCollision->IntersectLineTeleHook(CurPos, RayEnd, &CheckHit, nullptr) == TILE_SOLID &&
									distance(CheckHit, Spec.m_AnchorPos) < 28.0f;
								if(ClearLos)
								{
									if(pCore->m_HookState != HOOK_IDLE)
									{
										Input.m_Hook = 0;
									}
									else
									{
										Input.m_Hook = 1;
										SetRelativeAim(Input, Spec.m_AnchorPos - CurPos);
										HookThrown = true;
										UsedHook = true;
										HookTicks = 0;
									}
								}
							}
						}
						else
						{
							const bool PastAnchor = (Spec.m_AnchorPos.x - CurPos.x) * (float)Dir < 46.0f;
							const bool DroppedHook = HookTicks >= 4 && pCore->m_HookState != HOOK_FLYING && pCore->m_HookState != HOOK_GRABBED;
							if(HookTicks >= Spec.m_HookHold || PastAnchor || DroppedHook)
							{
								HookFinished = true;
								Input.m_Hook = 0;
							}
							else
							{
								Input.m_Hook = 1;
								SetRelativeAim(Input, Spec.m_AnchorPos - CurPos);
								++HookTicks;
							}
						}
					}
					else if(HookThrown && !HookFinished)
					{
						HookFinished = true;
						Input.m_Hook = 0;
					}

					if(!Grounded && !DidAirJump && HasAirJump && CanJumpNow &&
						(HookFinished || !HookThrown) && CurVel.y >= Spec.m_DjVel && CurPos.y > Jump.m_LandPos.y - 6.0f)
					{
						Input.m_Jump = 1;
						DidAirJump = true;
					}
				}
			}
			else
			{
				// Top-corner hook-whip & wall-hug back-off vault.
				if(BackLeft > 0)
				{
					const bool BackCliff = Grounded && !pCollision->CheckPoint(CurPos + vec2((float)(-Dir) * 18.0f, 18.0f));
					if(BackCliff || pCore->m_Colliding != 0)
					{
						BackLeft = 0;
					}
					else
					{
						Input.m_Direction = -Dir;
						Input.m_Hook = 0;
						if(t == 0 && Spec.m_InitialJump && Grounded && CanJumpNow)
							Input.m_Jump = 1;
						--BackLeft;
					}
				}
				if(BackLeft == 0)
				{
					if(!HookFinished)
					{
						const float AnchorDist = distance(CurPos, Spec.m_AnchorPos);
						if(!HookThrown)
						{
							Input.m_Direction = AnchorDist < 52.0f ? -Dir : Dir;
							if(Spec.m_InitialJump && Grounded && CanJumpNow && !DidGroundJump)
							{
								Input.m_Jump = 1;
								DidGroundJump = true;
							}
							if(AnchorDist > 48.0f && AnchorDist <= HookLength - 10.0f)
							{
								if(pCore->m_HookState != HOOK_IDLE)
								{
									Input.m_Hook = 0;
								}
								else
								{
									Input.m_Hook = 1;
									SetRelativeAim(Input, Spec.m_AnchorPos - CurPos);
									HookThrown = true;
									UsedHook = true;
									HookTicks = 0;
								}
							}
						}
						else
						{
							const bool ClearedTop = CurPos.y <= Jump.m_WallCorner.y - 10.0f && CurVel.y < -1.0f;
							const bool DroppedHook = HookTicks >= 3 && pCore->m_HookState != HOOK_FLYING && pCore->m_HookState != HOOK_GRABBED;
							if(HookTicks >= Spec.m_HookHold || ClearedTop || DroppedHook)
							{
								HookFinished = true;
								Input.m_Hook = 0;
								Input.m_Direction = Dir;
							}
							else
							{
								Input.m_Hook = 1;
								Input.m_Direction = Spec.m_SwingDir;
								SetRelativeAim(Input, Spec.m_AnchorPos - CurPos);
								++HookTicks;
							}
						}
					}
					else
					{
						Input.m_Direction = Dir;
						if(!Grounded && !DidAirJump && HasAirJump && CanJumpNow &&
							CurVel.y >= Spec.m_DjVel && CurPos.y > Jump.m_LandPos.y + 2.0f)
						{
							Input.m_Jump = 1;
							DidAirJump = true;
						}
					}
				}
			}

			vSeq.push_back(Input);
			SimTicks.Tick();
			if(!pWork->Step(&Input) || pWork->Dead() || pWork->Frozen() || (pWork->RejectTeleports() && pWork->InTeleport()))
			{
				Failed = true;
				break;
			}

			CCharacter *pAfter = pWork->Char();
			const vec2 PosAfter = pAfter->m_Pos;
			const vec2 VelAfter = pAfter->Core()->m_Vel;
			if(!Cleared)
			{
				const float PastEdge = (PosAfter.x - Jump.m_WallCorner.x) * (float)Dir;
				if(PosAfter.y <= Jump.m_LandPos.y + 6.0f && PastEdge >= 10.0f && VelAfter.x * (float)Dir >= -0.5f)
				{
					Cleared = true;
					ClearTick = t + 1;
					PostTicks = 0;
				}
				else if(PosAfter.y > std::max(StartPos.y, Jump.m_WallCorner.y) + 220.0f &&
					VelAfter.y > 4.0f && (pAfter->GetJumped() & 2))
				{
					Failed = true;
					break;
				}
			}
			else
			{
				if((PosAfter.x - Jump.m_WallCorner.x) * (float)Dir < 4.0f)
				{
					Failed = true;
					break;
				}
				if(++PostTicks >= PostSafeTicks)
					break;
			}
		}

		if(Failed || !Cleared || PostTicks < PostSafeTicks || !pWork->Alive())
			return;

		CCharacter *pEnd = pWork->Char();
		const float ConserveDjBonus = (pEnd->IsGrounded() || !(pEnd->GetJumped() & 2)) ? -28.0f : 0.0f;
		const float NoHookBonus = !UsedHook ? -16.0f : 0.0f;
		const float GroundedEndBonus = (pEnd->IsGrounded() && pEnd->m_Pos.y <= Jump.m_LandPos.y + 8.0f) ? -14.0f : 0.0f;
		vOutcomes[SpecIdx].m_Ok = true;
		vOutcomes[SpecIdx].m_Score = (float)ClearTick * 2.5f + ConserveDjBonus + NoHookBonus + GroundedEndBonus +
			distance(pEnd->m_Pos, Jump.m_LandPos) * 0.20f;
		vOutcomes[SpecIdx].m_Seq = std::move(vSeq);
	});

	bool FoundBest = false;
	float BestScore = 1e9f;
	std::vector<CNetObj_PlayerInput> vBestSeq;
	for(auto &Outcome : vOutcomes)
	{
		if(Outcome.m_Ok && (!FoundBest || Outcome.m_Score < BestScore))
		{
			FoundBest = true;
			BestScore = Outcome.m_Score;
			vBestSeq = std::move(Outcome.m_Seq);
		}
	}

	pSim->Rewind();
	if(!FoundBest || vBestSeq.empty())
		return false;

	m_vTravelSequence = std::move(vBestSeq);
	m_TravelSwitch = -1;
	m_PlanTicks = (int)m_vTravelSequence.size();
	m_HasPlan = true;
	m_UnfreezePlan = false;
	m_ParkourPlan = true;
	m_PlanHandBack = false;
	m_WonSafe = true;
	*pOut = PlanInput(Held, 0);
	return true;
}

namespace {

struct CBasinSample
{
	vec2 m_Pos = {};
	vec2 m_FirstVisible = {};
	int m_BfsDist = 0;
	bool m_Grounded = false;
};

bool HasFreezeOrDeathNear(const CCollision *pCollision, vec2 Pos, float HalfExtent)
{
	const vec2 aPts[5] = {
		Pos,
		Pos + vec2(-HalfExtent, -HalfExtent),
		Pos + vec2(HalfExtent, -HalfExtent),
		Pos + vec2(-HalfExtent, HalfExtent),
		Pos + vec2(HalfExtent, HalfExtent),
	};
	for(vec2 P : aPts)
	{
		const int Cell = pCollision->GetPureMapIndex(P);
		const int Tile = pCollision->GetTileIndex(Cell);
		const int Front = pCollision->GetFrontTileIndex(Cell);
		if(Tile == TILE_DEATH || Front == TILE_DEATH ||
			CFlyPath::IsNormalFreezeTile(pCollision, Cell) ||
			CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell))
			return true;
	}
	return false;
}

bool HasDeathOrDeepNear(const CCollision *pCollision, vec2 Pos, float HalfExtent)
{
	const vec2 aPts[5] = {
		Pos,
		Pos + vec2(-HalfExtent, -HalfExtent),
		Pos + vec2(HalfExtent, -HalfExtent),
		Pos + vec2(-HalfExtent, HalfExtent),
		Pos + vec2(HalfExtent, HalfExtent),
	};
	for(vec2 P : aPts)
	{
		const int Cell = pCollision->GetPureMapIndex(P);
		const int Tile = pCollision->GetTileIndex(Cell);
		const int Front = pCollision->GetFrontTileIndex(Cell);
		if(Tile == TILE_DEATH || Front == TILE_DEATH || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell))
			return true;
	}
	return false;
}

bool HasRecoveryAnchor(const CCollision *pCollision, vec2 Pos, float HookLength)
{
	// Solid ground within 3 tiles directly below (freeze-free drop).
	for(float Dy = 18.0f; Dy <= 96.0f; Dy += 16.0f)
	{
		const vec2 Below = Pos + vec2(0.0f, Dy);
		if(pCollision->CheckPoint(Below))
			return !HasFreezeOrDeathNear(pCollision, Pos + vec2(0.0f, std::max(0.0f, Dy - 16.0f)), 14.0f);
		const int Cell = pCollision->GetPureMapIndex(Below);
		if(pCollision->GetTileIndex(Cell) == TILE_DEATH || pCollision->GetFrontTileIndex(Cell) == TILE_DEATH ||
			CFlyPath::IsNormalFreezeTile(pCollision, Cell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell))
			break;
	}
	if(HookLength <= 48.0f)
		return false;
	const float Reach = std::min(HookLength * 0.80f, 320.0f);
	static constexpr vec2 aDirs[7] = {
		vec2(0.0f, -1.0f),
		vec2(-0.5f, -0.866f),
		vec2(0.5f, -0.866f),
		vec2(-0.866f, -0.5f),
		vec2(0.866f, -0.5f),
		vec2(-1.0f, 0.0f),
		vec2(1.0f, 0.0f),
	};
	for(vec2 D : aDirs)
	{
		vec2 Hit;
		if(pCollision->IntersectLineTeleHook(Pos, Pos + D * Reach, &Hit, nullptr, nullptr) == TILE_SOLID &&
			distance(Pos, Hit) >= 24.0f)
			return true;
	}
	return false;
}

bool IsEndStateViable(const CCollision *pCollision, CCharacter *pEnd, float HookLength, bool AvoidTele)
{
	if(!pCollision || !pEnd)
		return false;
	const vec2 Pos = pEnd->m_Pos;
	const vec2 Vel = pEnd->Core()->m_Vel;
	if(HasDeathOrDeepNear(pCollision, Pos, 13.0f) || HasFreezeOrDeathNear(pCollision, Pos, 6.0f))
		return false;
	if(pEnd->IsGrounded())
	{
		if(length(Vel) > 10.5f)
			return false;
		const vec2 SlideEnd = Pos + vec2(Vel.x * 5.0f, 0.0f);
		return CFlyPath::SegmentSafe(pCollision, Pos, SlideEnd, true, false, AvoidTele);
	}
	if(pEnd->Core()->m_HookState == HOOK_GRABBED)
		return !HasFreezeOrDeathNear(pCollision, Pos, 8.0f);

	// Trace the real 10-tick ballistic parabola: landing cleanly on a solid floor is safe
	// even with downward velocity, hitting freeze/death along the arc is strictly rejected,
	// and remaining airborne requires controlled vy <= 6.5 plus a reachable recovery anchor.
	vec2 SimPos = Pos;
	vec2 SimVel = Vel;
	for(int k = 0; k < 10; ++k)
	{
		SimVel.y += 0.5f;
		SimVel.x *= 0.95f;
		const vec2 NextPos = SimPos + SimVel;
		const int Cell = pCollision->GetPureMapIndex(NextPos);
		const int Tile = pCollision->GetTileIndex(Cell);
		const int Front = pCollision->GetFrontTileIndex(Cell);
		if(Tile == TILE_DEATH || Front == TILE_DEATH ||
			CFlyPath::IsNormalFreezeTile(pCollision, Cell) ||
			CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell) ||
			HasDeathOrDeepNear(pCollision, NextPos, 11.0f))
			return false;
		if(AvoidTele && CFlyPath::IsTeleportIn(pCollision, Cell))
			return false;
		if(pCollision->CheckPoint(NextPos + vec2(0.0f, 15.0f)) && SimVel.y >= 0.0f)
		{
			// Clean landing onto solid ground — verify horizontal slide isn't directly into freeze.
			const vec2 LandSlide = NextPos + vec2(SimVel.x * 4.0f, 0.0f);
			return !HasFreezeOrDeathNear(pCollision, NextPos, 6.0f) &&
				CFlyPath::SegmentSafe(pCollision, NextPos, LandSlide, true, false, AvoidTele);
		}
		if(pCollision->CheckPoint(NextPos))
			break;
		SimPos = NextPos;
	}
	if(Vel.y > 6.5f)
		return false;
	return HasRecoveryAnchor(pCollision, Pos, HookLength);
}

void CollectLocalSafePocket(const CCollision *pCollision, vec2 StartPos, float HookLength, bool AvoidTele, const CFlyPath::CSwitchState *pSwitchState, int MaxSamples, std::vector<CBasinSample> *pvOut)
{
	pvOut->clear();
	if(!pCollision || MaxSamples <= 0)
		return;
	const int MapW = pCollision->GetWidth();
	const int MapH = pCollision->GetHeight();
	if(MapW <= 0 || MapH <= 0)
		return;
	const int Sx = std::clamp(round_to_int(StartPos.x) / 32, 0, MapW - 1);
	const int Sy = std::clamp(round_to_int(StartPos.y) / 32, 0, MapH - 1);

	constexpr int R = 9;
	constexpr int GRID_W = R * 2 + 1;
	constexpr int GRID_N = GRID_W * GRID_W;
	int aDist[GRID_N];
	int aParent[GRID_N];
	vec2 aPos[GRID_N];
	bool aGrounded[GRID_N];
	for(int i = 0; i < GRID_N; ++i)
	{
		aDist[i] = -1;
		aParent[i] = -1;
		aGrounded[i] = false;
	}

	const auto CellInfo = [&](int Tx, int Ty, bool *pOutGrounded) -> vec2 {
		const bool Ground = Ty + 1 < MapH && pCollision->CheckPoint(vec2(Tx * 32.0f + 16.0f, (Ty + 1) * 32.0f + 16.0f));
		*pOutGrounded = Ground;
		return vec2(Tx * 32.0f + 16.0f, Ground ? ((Ty + 1) * 32.0f - 15.0f) : (Ty * 32.0f + 16.0f));
	};

	const int StartLocal = R * GRID_W + R;
	aDist[StartLocal] = 0;
	aPos[StartLocal] = StartPos;
	aGrounded[StartLocal] = Sy + 1 < MapH && pCollision->CheckPoint(vec2(StartPos.x, (Sy + 1) * 32.0f + 16.0f));

	int aQueue[GRID_N];
	int QHead = 0, QTail = 0;
	aQueue[QTail++] = StartLocal;
	int Visited = 1;

	static constexpr int aDx[8] = {0, -1, 1, 0, -1, 1, -1, 1};
	static constexpr int aDy[8] = {1, 0, 0, -1, 1, 1, -1, -1};

	while(QHead < QTail && Visited < 160)
	{
		const int Cur = aQueue[QHead++];
		const int CurD = aDist[Cur];
		if(CurD >= R)
			continue;
		const int Lx = Cur % GRID_W;
		const int Ly = Cur / GRID_W;
		const int Tx = Sx + (Lx - R);
		const int Ty = Sy + (Ly - R);
		for(int dir = 0; dir < 8; ++dir)
		{
			const int NLx = Lx + aDx[dir];
			const int NLy = Ly + aDy[dir];
			if(NLx < 0 || NLx >= GRID_W || NLy < 0 || NLy >= GRID_W)
				continue;
			const int NLocal = NLy * GRID_W + NLx;
			if(aDist[NLocal] >= 0)
				continue;
			const int NTx = Tx + aDx[dir];
			const int NTy = Ty + aDy[dir];
			if(NTx < 1 || NTx >= MapW - 1 || NTy < 1 || NTy >= MapH - 1)
				continue;
			// Launch basins must lie on the physically reachable approach side (dropping down,
			// backing out, or stepping up <= 2 tiles onto a nearby ledge — never floating 6 tiles
			// straight up empty air onto the far side of an obstacle we are trying to climb!).
			if(NTy < Sy - 2)
				continue;
			bool Grounded = false;
			const vec2 NPos = CellInfo(NTx, NTy, &Grounded);
			if(NTy < Ty && !aGrounded[Cur] && !Grounded)
				continue;
			if(pCollision->CheckPoint(NPos))
				continue;
			if(!CFlyPath::SegmentSafe(pCollision, aPos[Cur], NPos, true, true, AvoidTele, pSwitchState))
				continue;
			aDist[NLocal] = CurD + 1;
			aParent[NLocal] = Cur;
			aPos[NLocal] = NPos;
			aGrounded[NLocal] = Grounded;
			aQueue[QTail++] = NLocal;
			if(++Visited >= 160)
				break;
		}
	}

	struct CCand
	{
		int m_Local;
		int m_Sector;
		float m_Priority;
	};
	std::vector<CCand> vCands;
	vCands.reserve(Visited);
	for(int i = 0; i < GRID_N; ++i)
	{
		if(aDist[i] <= 0)
			continue;
		const float DistPx = distance(StartPos, aPos[i]);
		if(DistPx < 40.0f)
			continue;
		// Never stage inside a death/deep-freeze margin or floating directly over a freeze/death
		// pit where arriving with downward speed kills the tee!
		if(HasDeathOrDeepNear(pCollision, aPos[i], 20.0f))
			continue;
		if(!aGrounded[i])
		{
			if(HasFreezeOrDeathNear(pCollision, aPos[i] + vec2(0.0f, 32.0f), 14.0f) ||
				HasFreezeOrDeathNear(pCollision, aPos[i] + vec2(0.0f, 56.0f), 14.0f))
				continue;
			if(!HasRecoveryAnchor(pCollision, aPos[i], HookLength))
				continue;
		}
		const vec2 Delta = aPos[i] - StartPos;
		const float Ang = std::atan2(Delta.y, Delta.x);
		const int Sector = std::clamp((int)std::floor((Ang + pi) / (pi * 0.25f)), 0, 7);
		// Value grounded floors (full jump+runup), lower vertical strata (gravity/angle gain),
		// and wide freeze clearance (center of shaft/room, away from freeze walls).
		const float LowerBonus = Delta.y > 40.0f ? 22.0f : 0.0f;
		const float GroundBonus = aGrounded[i] ? 32.0f : 0.0f;
		const float ClearBonus = !HasFreezeOrDeathNear(pCollision, aPos[i], 24.0f) ? 20.0f : -18.0f;
		const float DistTerm = -std::abs(DistPx - 120.0f) * 0.15f;
		vCands.push_back({i, Sector, GroundBonus + LowerBonus + ClearBonus + DistTerm});
	}
	if(vCands.empty())
		return;

	std::stable_sort(vCands.begin(), vCands.end(), [](const CCand &A, const CCand &B) { return A.m_Priority > B.m_Priority; });

	const auto AddSample = [&](int LocalIdx) {
		// Walk BFS parent chain backwards from LocalIdx to find the furthest point directly
		// visible (SegmentSafe) from StartPos so the tee navigates cleanly around overhang corners.
		int Chain[GRID_W * 2];
		int ChainLen = 0;
		for(int Walk = LocalIdx; Walk >= 0 && ChainLen < GRID_W * 2; Walk = aParent[Walk])
			Chain[ChainLen++] = Walk;
		vec2 FirstVis = aPos[LocalIdx];
		for(int ci = 0; ci < ChainLen; ++ci)
		{
			const int Node = Chain[ci];
			if(Node == StartLocal)
				break;
			if(CFlyPath::SegmentSafe(pCollision, StartPos, aPos[Node], true, true, AvoidTele, pSwitchState))
			{
				FirstVis = aPos[Node];
				break;
			}
		}
		pvOut->push_back({aPos[LocalIdx], FirstVis, aDist[LocalIdx], aGrounded[LocalIdx]});
	};

	const auto TooCloseToChosen = [&](vec2 P, float MinGap) {
		for(const CBasinSample &S : *pvOut)
			if(distance(S.m_Pos, P) < MinGap)
				return true;
		return false;
	};

	// Pass 1: pick the best representative in each reachable angular sector (all 8 directions).
	bool aSectorPicked[8] = {};
	for(const CCand &C : vCands)
	{
		if(aSectorPicked[C.m_Sector] || TooCloseToChosen(aPos[C.m_Local], 42.0f))
			continue;
		aSectorPicked[C.m_Sector] = true;
		AddSample(C.m_Local);
		if((int)pvOut->size() >= MaxSamples)
			return;
	}
	// Pass 2: fill remaining slots with spatially diverse secondary strata (deeper drops, farther floors).
	for(const CCand &C : vCands)
	{
		if(TooCloseToChosen(aPos[C.m_Local], 46.0f))
			continue;
		AddSample(C.m_Local);
		if((int)pvOut->size() >= MaxSamples)
			return;
	}
}

bool BuildEscapeCorridor(const CFlyPath &Path, const CCollision *pCollision, vec2 StartPos, std::vector<vec2> *pvTargets, vec2 *pTargetPos, int *pExitDir, int *pFarDir)
{
	pvTargets->clear();
	const auto &vPts = Path.Points();
	if(!pCollision || vPts.size() < 4)
		return false;

	const int N = (int)vPts.size();
	int StartIdx = 0;
	float BestStartDist = 1e9f;
	for(int i = 0; i < N; ++i)
	{
		const float D = distance(StartPos, vPts[i]);
		if(D < BestStartDist)
		{
			BestStartDist = D;
			StartIdx = i;
		}
	}

	float CumArc = 0.0f;
	const int MaxIdx = std::min(N - 1, StartIdx + 16);
	for(int k = StartIdx + 1; k <= MaxIdx; ++k)
	{
		CumArc += distance(vPts[k - 1], vPts[k]);
		if(k >= StartIdx + 3 && CumArc >= 72.0f && distance(StartPos, vPts[k]) <= 400.0f)
			pvTargets->push_back(vPts[k]);
	}
	if(pvTargets->empty() && MaxIdx > StartIdx + 1 && CumArc >= 44.0f)
		pvTargets->push_back(vPts[MaxIdx]);
	if(pvTargets->empty())
		return false;

	const vec2 NearPt = pvTargets->front();
	const vec2 MidPt = (*pvTargets)[std::min<size_t>(pvTargets->size() - 1, 2)];
	const vec2 FarPt = pvTargets->back();
	*pTargetPos = MidPt;
	const float ExitDx = NearPt.x - StartPos.x;
	const float FarDx = FarPt.x - StartPos.x;
	*pExitDir = ExitDx > 10.0f ? 1 : (ExitDx < -10.0f ? -1 : 0);
	*pFarDir = FarDx > 10.0f ? 1 : (FarDx < -10.0f ? -1 : (*pExitDir != 0 ? *pExitDir : 1));
	if(*pExitDir == 0)
		*pExitDir = *pFarDir;
	return true;
}

void ScanEscapeAnchors(const CCollision *pCollision, vec2 StartPos, vec2 TargetPos, int ExitDir, int FarDir, float HookLength, bool AvoidTele, int MaxAnchors, std::vector<vec2> *pvAnchors)
{
	pvAnchors->clear();
	if(!pCollision || HookLength <= 48.0f || MaxAnchors <= 0)
		return;

	std::vector<std::pair<float, vec2>> vScored;
	const auto TryRay = [&](vec2 Origin, vec2 Dir, float Bonus) {
		if(length(Dir) < 0.001f)
			return;
		Dir = normalize(Dir);
		vec2 Hit;
		if(pCollision->IntersectLineTeleHook(Origin, Origin + Dir * HookLength, &Hit, nullptr, nullptr) != TILE_SOLID)
			return;
		const float Reach = distance(Origin, Hit);
		if(Reach < 28.0f || Reach > HookLength)
			return;
		const vec2 ToTarget = length(TargetPos - Origin) > 1.0f ? normalize(TargetPos - Origin) : Dir;
		const float UpBonus = Hit.y < Origin.y - 24.0f ? 1.05f : (Hit.y < Origin.y ? 0.45f : -0.15f);
		const float Align = dot(Dir, ToTarget) * 0.45f + UpBonus + Bonus - Reach / (HookLength * 2.5f);
		vScored.emplace_back(Align, Hit);
	};

	std::vector<vec2> vOrigins;
	vOrigins.push_back(StartPos);
	const vec2 aVirtuals[] = {
		StartPos + vec2(0.0f, 88.0f),
		StartPos + vec2(0.0f, 152.0f),
		StartPos + vec2(-(float)FarDir * 72.0f, 0.0f),
		StartPos + vec2((float)ExitDir * 72.0f, 48.0f),
	};
	for(vec2 V : aVirtuals)
	{
		if(CFlyPath::SegmentSafe(pCollision, StartPos, V, true, false, AvoidTele))
			vOrigins.push_back(V);
	}

	const int MapW = pCollision->GetWidth();
	const int MapH = pCollision->GetHeight();
	const int BaseSx = round_to_int(StartPos.x) / 32;
	const int BaseSy = round_to_int(StartPos.y) / 32;
	const int BaseTx = round_to_int(TargetPos.x) / 32;
	const int BaseTy = round_to_int(TargetPos.y) / 32;

	for(size_t oi = 0; oi < vOrigins.size(); ++oi)
	{
		const vec2 Orig = vOrigins[oi];
		const float OrigBonus = oi == 0 ? 0.25f : 0.15f;
		TryRay(Orig, TargetPos - Orig, OrigBonus + 0.35f);
		TryRay(Orig, TargetPos + vec2(0.0f, -64.0f) - Orig, OrigBonus + 0.45f);
		TryRay(Orig, vec2(0.0f, -1.0f), OrigBonus + 0.20f);
		TryRay(Orig, vec2((float)FarDir * 0.6f, -0.8f), OrigBonus + 0.35f);
		TryRay(Orig, vec2(-(float)FarDir * 0.45f, -0.89f), OrigBonus + 0.25f);
		for(int k = 0; k < 12; ++k)
		{
			const float A = -pi + (2.0f * pi * (float)k) / 12.0f;
			TryRay(Orig, direction(A), OrigBonus);
		}
		if(oi < 2)
		{
			for(int Dy = -5; Dy <= 2; ++Dy)
			{
				for(int Dx = -5; Dx <= 5; ++Dx)
				{
					const int Cx = BaseSx + Dx;
					const int Cy = BaseSy + Dy;
					if(Cx >= 0 && Cx < MapW && Cy >= 0 && Cy < MapH)
					{
						const vec2 CenterP(Cx * 32.0f + 16.0f, Cy * 32.0f + 16.0f);
						if(pCollision->GetCollisionAt(CenterP.x, CenterP.y) == TILE_SOLID)
						{
							const bool TopOpen = Cy > 0 && !pCollision->CheckPoint(vec2(CenterP.x, (Cy - 1) * 32.0f + 16.0f));
							const vec2 AimP = TopOpen ? vec2(CenterP.x, Cy * 32.0f + 5.0f) : CenterP;
							TryRay(Orig, AimP - Orig, OrigBonus + (TopOpen ? 0.55f : 0.20f));
						}
					}
					const int Ux = BaseTx + Dx;
					const int Uy = BaseTy + Dy;
					if(Ux >= 0 && Ux < MapW && Uy >= 0 && Uy < MapH)
					{
						const vec2 CenterP(Ux * 32.0f + 16.0f, Uy * 32.0f + 16.0f);
						if(pCollision->GetCollisionAt(CenterP.x, CenterP.y) == TILE_SOLID)
						{
							const bool TopOpen = Uy > 0 && !pCollision->CheckPoint(vec2(CenterP.x, (Uy - 1) * 32.0f + 16.0f));
							const vec2 AimP = TopOpen ? vec2(CenterP.x, Uy * 32.0f + 5.0f) : CenterP;
							TryRay(Orig, AimP - Orig, OrigBonus + (TopOpen ? 0.50f : 0.30f));
						}
					}
				}
			}
		}
	}

	std::stable_sort(vScored.begin(), vScored.end(), [](const auto &A, const auto &B) { return A.first > B.first; });
	for(const auto &Entry : vScored)
	{
		bool Dup = false;
		for(vec2 Prev : *pvAnchors)
		{
			if(distance(Prev, Entry.second) < 28.0f)
			{
				Dup = true;
				break;
			}
		}
		if(!Dup)
		{
			pvAnchors->push_back(Entry.second);
			if((int)pvAnchors->size() >= MaxAnchors)
				break;
		}
	}
}

void SetDynamicAim(CNetObj_PlayerInput &Input, vec2 Delta)
{
	const float Len = length(Delta);
	if(Len > 0.001f)
	{
		const vec2 Scaled = (Delta / Len) * 500.0f;
		Input.m_TargetX = round_to_int(Scaled.x);
		Input.m_TargetY = round_to_int(Scaled.y);
	}
	if(Input.m_TargetX == 0 && Input.m_TargetY == 0)
		Input.m_TargetX = 1;
}

} // namespace

bool CNullPlanner::FindUnfreezeLaunchBasin(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath::CUnfreezeJump &Jump, float HookLength, const CFlyPath::CSwitchState *pSwitchState, vec2 *pOutSpot, vec2 *pOutApproach)
{
	pSim->Rewind();
	if(!pSim->Alive() || !pSim->Collision())
		return false;

	const CCollision *pCollision = pSim->Collision();
	const vec2 StartPos = pSim->Char()->m_Pos;
	const bool AvoidTele = pSim->RejectTeleports();

	std::vector<CBasinSample> vSamples;
	CollectLocalSafePocket(pCollision, StartPos, HookLength, AvoidTele, pSwitchState, 16, &vSamples);
	if(vSamples.empty())
		return false;

	vec2 BarrierAxis = Jump.m_ExitPos - Jump.m_EntryPos;
	if(length(BarrierAxis) < 1.0f)
		BarrierAxis = Jump.m_UnfreezePos - Jump.m_EntryPos;
	BarrierAxis = length(BarrierAxis) > 0.001f ? normalize(BarrierAxis) : vec2(1.0f, 0.0f);
	const bool CeilingJump = BarrierAxis.y < -0.45f;
	const bool DropJump = BarrierAxis.y > 0.45f;
	const int AfterDir = Jump.m_SafeAfter.x > Jump.m_UnfreezePos.x + 8.0f ? 1 : (Jump.m_SafeAfter.x < Jump.m_UnfreezePos.x - 8.0f ? -1 : 0);

	const auto PastBarrier = [&](vec2 At) {
		const float ExitProj = dot(Jump.m_ExitPos - Jump.m_FreezePos, BarrierAxis);
		const float CurProj = dot(At - Jump.m_FreezePos, BarrierAxis);
		return CurProj >= ExitProj - 8.0f || distance(At, Jump.m_UnfreezePos) <= 44.0f || distance(At, Jump.m_SafeAfter) <= 44.0f;
	};

	const bool WasRejectFreeze = pSim->RejectFreezeContact();
	struct CBasinVerdict
	{
		bool m_Ok = false;
		float m_Score = 1e9f;
	};
	std::vector<CBasinVerdict> vVerdicts(vSamples.size());

	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int Workers = std::max(1, std::min<int>((int)vSamples.size(), std::min(8, Parallel.Count())));
	for(int w = 1; w < Workers; ++w)
		Parallel.WorkerSim(w - 1)->SeedFrom(*pSim);

	Parallel.Run((int)vSamples.size(), Workers, [&](int Worker, int Idx) {
		CLocalSimTicks LocalTicks(m_SimTicks);
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->RejectFreezeContact(false);
		const CBasinSample &Sample = vSamples[Idx];
		if(distance(Sample.m_Pos, Jump.m_EntryPos) > 296.0f && distance(Sample.m_Pos, Jump.m_FreezePos) > 296.0f)
			return;
		const vec2 ProbeVel = Sample.m_Grounded ? vec2(0.0f, 0.0f) : vec2(0.0f, 2.0f);
		if(!pWork->PrepareProbeAt(Sample.m_Pos, ProbeVel, Sample.m_Grounded, 4))
			return;

		const int PrimaryDir = Jump.m_UnfreezePos.x >= Sample.m_Pos.x + 6.0f ? 1 :
			(Jump.m_UnfreezePos.x <= Sample.m_Pos.x - 6.0f ? -1 :
				(Jump.m_FreezePos.x >= Sample.m_Pos.x ? 1 : -1));

		std::vector<vec2> vAnchors;
		if(HookLength > 32.0f)
			ScanEscapeAnchors(pCollision, Sample.m_Pos, Jump.m_UnfreezePos, PrimaryDir, PrimaryDir, HookLength, AvoidTele, 3, &vAnchors);

		struct CProbeSpec
		{
			int m_Dir;
			int m_Jump1;
			int m_Jump2;
			bool m_UseHook;
			vec2 m_Anchor;
			int m_HookRelease;
			int m_PreDrop;
		};
		std::vector<CProbeSpec> vProbes;
		vProbes.reserve(16);
		if(Sample.m_Grounded)
		{
			vProbes.push_back({PrimaryDir, 0, 7, false, {}, 0, 0});
			vProbes.push_back({PrimaryDir, 5, 12, false, {}, 0, 0});
		}
		else
		{
			vProbes.push_back({PrimaryDir, 0, -1, false, {}, 0, 0});
		}
		for(size_t ai = 0; ai < vAnchors.size(); ++ai)
		{
			const vec2 Anchor = vAnchors[ai];
			const int PullDir = CeilingJump ? (Anchor.x > Sample.m_Pos.x + 12.0f ? -1 : (Anchor.x < Sample.m_Pos.x - 12.0f ? 1 : 0)) : PrimaryDir;
			vProbes.push_back({PullDir, -1, -1, true, Anchor, 16, 0});
			vProbes.push_back({PullDir, -1, -1, true, Anchor, 24, 0});
			vProbes.push_back({PullDir, 0, -1, true, Anchor, 18, 0});
			vProbes.push_back({PullDir, 18, -1, true, Anchor, 18, 0});
			if(ai == 0 && !Sample.m_Grounded && !DropJump)
				vProbes.push_back({PullDir, -1, -1, true, Anchor, 18, 8});
		}

		const int MaxTicks = DropJump ? 88 : (CeilingJump ? 64 : 52);
		constexpr int POST_SAFE = 6;
		for(const CProbeSpec &Spec : vProbes)
		{
			pWork->Restore(4);
			bool SawFreeze = false;
			bool HitUnfreeze = false;
			bool Cleared = false;
			bool Failed = false;
			int WakeTick = -1;
			int PostTicks = 0;

			for(int t = 0; t < MaxTicks + Spec.m_PreDrop + POST_SAFE; ++t)
			{
				CNetObj_PlayerInput Input = Held;
				Input.m_WantedWeapon = 0;
				Input.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
				if(!Cleared)
				{
					if(t < Spec.m_PreDrop)
					{
						Input.m_Direction = 0;
						Input.m_Jump = 0;
						Input.m_Hook = 0;
					}
					else
					{
						const int lt = t - Spec.m_PreDrop;
						CCharacter *pPre = pWork->Char();
						Input.m_Direction = Spec.m_Dir;
						Input.m_Jump = (lt == Spec.m_Jump1 || lt == Spec.m_Jump2) ? 1 : 0;
						if(Spec.m_UseHook && lt < Spec.m_HookRelease)
						{
							const vec2 Delta = Spec.m_Anchor - pPre->m_Pos;
							const float Dist = length(Delta);
							const bool Holding = pPre->Core()->m_HookState == HOOK_GRABBED || pPre->Core()->m_HookState == HOOK_FLYING;
							Input.m_Hook = (Holding || (Dist > 24.0f && Dist <= HookLength + 12.0f)) ? 1 : 0;
							SetDynamicAim(Input, Delta);
						}
						else
							Input.m_Hook = 0;
					}
				}
				else
				{
					Input.m_Direction = AfterDir;
					Input.m_Jump = 0;
					Input.m_Hook = 0;
				}

				LocalTicks.Tick();
				if(!pWork->Step(&Input) || pWork->Dead() || (AvoidTele && pWork->InTeleport()))
				{
					Failed = true;
					break;
				}
				CCharacter *pC = pWork->Char();
				if(pC->Core()->m_DeepFrozen || pC->Core()->m_LiveFrozen)
				{
					Failed = true;
					break;
				}
				const int Cell = pCollision->GetPureMapIndex(pC->m_Pos);
				const bool FrozenNow = pC->m_FreezeTime > 0;
				const bool InFreeze = CFlyPath::IsNormalFreezeTile(pCollision, Cell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell);
				const bool OnUnfreeze = CFlyPath::IsUnfreezeTile(pCollision, Cell);
				if(OnUnfreeze)
					HitUnfreeze = true;

				if(!Cleared)
				{
					if(t < Spec.m_PreDrop && (FrozenNow || InFreeze))
					{
						Failed = true;
						break;
					}
					if(FrozenNow)
						SawFreeze = true;
					if(FrozenNow && InFreeze && pC->IsGrounded() && length(pC->Core()->m_Vel) < 1.2f)
					{
						Failed = true;
						break;
					}
					const bool CleanWake = !FrozenNow && !InFreeze && PastBarrier(pC->m_Pos) &&
						(SawFreeze || OnUnfreeze || distance(pC->m_Pos, Jump.m_UnfreezePos) < 40.0f || distance(pC->m_Pos, Jump.m_SafeAfter) < 40.0f);
					if(CleanWake)
					{
						if(pC->IsGrounded())
						{
							Cleared = true;
							WakeTick = t;
						}
						else
						{
							// Quick 10-tick mid-air recovery verification (coast, air-jump, or safe upward hook).
							pWork->Checkpoint(0);
							const vec2 WakePos = pC->m_Pos;
							bool RecOk = false;
							for(int rm = 0; rm < 3 && !RecOk; ++rm)
							{
								pWork->Restore(0);
								bool StepOk = true;
								vec2 HookDir = normalize(Jump.m_SafeAfter - WakePos);
								if(rm == 2)
								{
									vec2 Hit;
									if(HookLength <= 32.0f || pCollision->IntersectLineTeleHook(WakePos, WakePos + vec2(0.0f, -HookLength), &Hit, nullptr, nullptr) != TILE_SOLID)
										continue;
									HookDir = vec2(0.0f, -1.0f);
								}
								for(int rt = 0; rt < 10; ++rt)
								{
									CNetObj_PlayerInput RIn = Held;
									RIn.m_WantedWeapon = 0;
									RIn.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
									RIn.m_Direction = AfterDir;
									RIn.m_Jump = (rm == 1 && rt == 0) ? 1 : 0;
									RIn.m_Hook = (rm == 2) ? 1 : 0;
									if(rm == 2)
										SetDynamicAim(RIn, HookDir);
									LocalTicks.Tick();
									if(!pWork->Step(&RIn) || pWork->Dead() || (AvoidTele && pWork->InTeleport()))
									{
										StepOk = false;
										break;
									}
									CCharacter *pR = pWork->Char();
									const int RCell = pCollision->GetPureMapIndex(pR->m_Pos);
									if(pR->m_FreezeTime > 0 || pR->Core()->m_DeepFrozen || pR->Core()->m_LiveFrozen ||
										CFlyPath::IsNormalFreezeTile(pCollision, RCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, RCell))
									{
										StepOk = false;
										break;
									}
								}
								if(StepOk && PastBarrier(pWork->Char()->m_Pos))
									RecOk = true;
							}
							if(RecOk)
							{
								Cleared = true;
								WakeTick = t;
								PostTicks = POST_SAFE;
								break;
							}
							pWork->Restore(0);
						}
					}
					else if(t >= MaxTicks + Spec.m_PreDrop - 1)
					{
						Failed = true;
						break;
					}
				}
				else
				{
					if(FrozenNow || InFreeze)
					{
						Failed = true;
						break;
					}
					if(++PostTicks >= POST_SAFE)
						break;
				}
			}

			if(!Failed && Cleared && PostTicks >= POST_SAFE && pWork->Alive())
			{
				const float UnfreezeBonus = HitUnfreeze ? -60.0f : 0.0f;
				const float GroundBonus = Sample.m_Grounded ? -16.0f : 0.0f;
				const float DjBonus = (pWork->Char()->IsGrounded() || !(pWork->Char()->GetJumped() & 2)) ? -18.0f : 0.0f;
				const float Score = (float)Sample.m_BfsDist * 22.0f + (float)WakeTick * 1.4f +
					distance(StartPos, Sample.m_Pos) * 0.25f + UnfreezeBonus + GroundBonus + DjBonus;
				if(!vVerdicts[Idx].m_Ok || Score < vVerdicts[Idx].m_Score)
				{
					vVerdicts[Idx].m_Ok = true;
					vVerdicts[Idx].m_Score = Score;
				}
				if(HitUnfreeze && !Spec.m_PreDrop)
					break;
			}
		}
	});

	pSim->RejectFreezeContact(WasRejectFreeze);
	pSim->Rewind();

	int BestIdx = -1;
	float BestScore = 1e9f;
	for(size_t i = 0; i < vVerdicts.size(); ++i)
	{
		if(vVerdicts[i].m_Ok && vVerdicts[i].m_Score < BestScore)
		{
			BestScore = vVerdicts[i].m_Score;
			BestIdx = (int)i;
		}
	}
	if(BestIdx < 0)
		return false;
	if(pOutSpot)
		*pOutSpot = vSamples[BestIdx].m_Pos;
	if(pOutApproach)
		*pOutApproach = vSamples[BestIdx].m_FirstVisible;
	return true;
}

bool CNullPlanner::PlanMomentumEscape(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath &Path, float HookLength, CNetObj_PlayerInput *pOut)
{
	pSim->Rewind();
	if(!pSim->Alive() || !pSim->Collision())
		return false;

	const CCollision *pCollision = pSim->Collision();
	const vec2 StartPos = pSim->Char()->m_Pos;
	const bool AvoidTele = pSim->RejectTeleports();

	std::vector<vec2> vTargets;
	vec2 TargetPos = {};
	int ExitDir = 1, FarDir = 1;
	if(!BuildEscapeCorridor(Path, pCollision, StartPos, &vTargets, &TargetPos, &ExitDir, &FarDir))
		return false;

	std::vector<vec2> vAnchors;
	ScanEscapeAnchors(pCollision, StartPos, TargetPos, ExitDir, FarDir, HookLength, AvoidTele, 5, &vAnchors);

	struct CEscapeSpec
	{
		int m_Mode = 0; // 0 = phase-1 drop/pull-back + dynamic hook-whip + apex DJ, 1 = back-off + run-jump + apex DJ, 2 = pendulum counter-swing
		int m_PreTicks = 0;
		int m_PreDir = 0;
		int m_SteerDir = 1;
		int m_HookHold = 16;
		int m_JumpDelay = -1; // Mode 1 ground jump delay
		bool m_UseApexDj = true;
		vec2 m_Anchor = {};
	};

	std::vector<CEscapeSpec> vSpecs;
	vSpecs.reserve(64);

	// 1. Free-drop / back-off Phase 1 + dynamic world-anchor hook-whip + optional apex DJ.
	for(size_t ai = 0; ai < vAnchors.size(); ++ai)
	{
		const vec2 Anchor = vAnchors[ai];
		for(int Hold : {7, 13, 22})
		{
			vSpecs.push_back({0, 0, 0, FarDir, Hold, -1, true, Anchor});
			if(ai < 2 && Hold >= 13)
				vSpecs.push_back({0, 0, 0, FarDir, Hold, -1, false, Anchor});
		}
		if(ai < 4)
		{
			for(int PreT : {6, 12, 20})
			{
				vSpecs.push_back({0, PreT, 0, FarDir, 8, -1, true, Anchor});
				vSpecs.push_back({0, PreT, 0, FarDir, 15, -1, true, Anchor});
				if(PreT != 6)
					vSpecs.push_back({0, PreT, 0, FarDir, 24, -1, true, Anchor});
			}
		}
		if(ai < 2)
		{
			vSpecs.push_back({0, 28, 0, FarDir, 10, -1, true, Anchor});
			vSpecs.push_back({0, 28, 0, FarDir, 22, -1, true, Anchor});
		}
		if(ai < 3)
		{
			const int PullDir = (ExitDir != FarDir) ? ExitDir : -FarDir;
			for(int PreT : {8, 16})
			{
				vSpecs.push_back({0, PreT, PullDir, FarDir, 10, -1, true, Anchor});
				vSpecs.push_back({0, PreT, PullDir, FarDir, 18, -1, true, Anchor});
				if(PullDir != FarDir)
					vSpecs.push_back({0, PreT, FarDir, FarDir, 10, -1, true, Anchor});
			}
		}
	}

	// 2. Pendulum counter-swing on top overhead anchors.
	for(size_t ai = 0; ai < std::min<size_t>(vAnchors.size(), 2); ++ai)
	{
		if(vAnchors[ai].y < StartPos.y - 16.0f)
		{
			vSpecs.push_back({2, 10, -FarDir, FarDir, 18, -1, true, vAnchors[ai]});
			vSpecs.push_back({2, 10, -FarDir, FarDir, 26, -1, true, vAnchors[ai]});
		}
	}

	// 3. No-hook back-off + running jump + apex DJ (solves overhangs & NOHOOK walls).
	const int BackDir = (ExitDir != FarDir) ? ExitDir : -FarDir;
	for(int PreT : {0, 8, 16, 24})
	{
		vSpecs.push_back({1, PreT, BackDir, FarDir, 0, 0, true, {}});
		vSpecs.push_back({1, PreT, BackDir, FarDir, 0, 6, true, {}});
	}
	if(ExitDir != FarDir)
	{
		// C-shaped overhang exit: sprint out along ExitDir, rise cleanly past the lip
		// (Mode 1 with JumpDelay = -2 = vertical rise before cutting back onto roof), then apex-DJ onto FarDir.
		vSpecs.push_back({1, 14, ExitDir, FarDir, 0, -2, true, {}});
		vSpecs.push_back({1, 22, ExitDir, FarDir, 0, -2, true, {}});
	}

	if(vSpecs.empty())
		return false;

	const auto HitTargetCorridor = [&](vec2 At, int *pOutBestIdx) -> bool {
		for(int j = (int)vTargets.size() - 1; j >= 0; --j)
		{
			const float D = distance(At, vTargets[j]);
			if(D <= 40.0f && CFlyPath::SegmentSafe(pCollision, At, vTargets[j], true, false, AvoidTele))
			{
				*pOutBestIdx = j;
				return true;
			}
		}
		return false;
	};

	const bool WasRejectFreeze = pSim->RejectFreezeContact();
	struct CEscapeOutcome
	{
		bool m_Ok = false;
		float m_Score = 1e9f;
		std::vector<CNetObj_PlayerInput> m_Seq;
	};
	std::vector<CEscapeOutcome> vOutcomes(vSpecs.size());

	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int Workers = std::max(1, std::min<int>((int)vSpecs.size(), std::min(8, Parallel.Count())));
	for(int w = 1; w < Workers; ++w)
		Parallel.WorkerSim(w - 1)->SeedFrom(*pSim);

	// Full 18-tick post-arrival survival + hard end-state viability gate prevents
	// committing suicidal ballistic launches that look alive for 8 ticks then die!
	constexpr int POST_SAFE_TICKS = 18;
	Parallel.Run((int)vSpecs.size(), Workers, [&](int Worker, int SpecIdx) {
		CLocalSimTicks LocalTicks(m_SimTicks);
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->RejectFreezeContact(true);
		pWork->Rewind();

		const CEscapeSpec &Spec = vSpecs[SpecIdx];
		const int MaxActiveTicks = 54;
		const int TotalCap = Spec.m_PreTicks + MaxActiveTicks;
		std::vector<CNetObj_PlayerInput> vSeq;
		vSeq.reserve(TotalCap + POST_SAFE_TICKS);

		bool HookThrown = false;
		bool HookDone = false;
		int HookTicks = 0;
		bool UsedHook = false;
		bool DidAirJump = false;
		bool DidGroundJump = false;
		bool Cleared = false;
		int BestHitIdx = -1;
		int FreezeNearTicks = 0;
		float BestSpecScore = 1e9f;
		std::vector<CNetObj_PlayerInput> vBestSpecSeq;
		bool Failed = false;

		for(int t = 0; t < TotalCap; ++t)
		{
			CCharacter *pPre = pWork->Char();
			const CCharacterCore *pCore = pPre->Core();
			const vec2 CurPos = pPre->m_Pos;
			const vec2 CurVel = pCore->m_Vel;
			const bool Grounded = pPre->IsGrounded();
			const bool HasAirJump = !(pPre->GetJumped() & 2);
			const bool PrevJump = (t == 0) ? (Held.m_Jump != 0) : (!vSeq.empty() && vSeq.back().m_Jump != 0);
			const bool CanJumpNow = !PrevJump && !(pPre->GetJumped() & 1);

			CNetObj_PlayerInput Input = Held;
			Input.m_WantedWeapon = 0;
			Input.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
			Input.m_Direction = 0;
			Input.m_Jump = 0;
			Input.m_Hook = 0;

			if(Spec.m_Mode == 0)
			{
				if(t < Spec.m_PreTicks)
				{
					Input.m_Direction = Spec.m_PreDir;
				}
				else
				{
					const int lt = t - Spec.m_PreTicks;
					Input.m_Direction = Spec.m_SteerDir;
					if(!HookDone)
					{
						const vec2 Delta = Spec.m_Anchor - CurPos;
						const float Dist = length(Delta);
						if(!HookThrown)
						{
							if(pCore->m_HookState != HOOK_IDLE)
							{
								Input.m_Hook = 0;
							}
							else if(Dist > 28.0f && Dist <= HookLength + 12.0f)
							{
								Input.m_Hook = 1;
								SetDynamicAim(Input, Delta);
								HookThrown = true;
								UsedHook = true;
								HookTicks = 0;
							}
						}
						else
						{
							const bool Dropped = HookTicks >= 4 && pCore->m_HookState != HOOK_FLYING && pCore->m_HookState != HOOK_GRABBED;
							if(HookTicks >= Spec.m_HookHold || Dropped)
							{
								HookDone = true;
								Input.m_Hook = 0;
							}
							else
							{
								Input.m_Hook = 1;
								SetDynamicAim(Input, Delta);
								++HookTicks;
							}
						}
					}
					if(Spec.m_UseApexDj && !Grounded && !DidAirJump && HasAirJump && CanJumpNow &&
						(HookDone || !HookThrown) && CurVel.y >= -1.0f && CurPos.y > TargetPos.y - 12.0f)
					{
						Input.m_Jump = 1;
						DidAirJump = true;
					}
					else if(lt == 0 && Grounded && CanJumpNow && !HookThrown)
					{
						Input.m_Jump = 1;
					}
				}
			}
			else if(Spec.m_Mode == 1)
			{
				if(t < Spec.m_PreTicks)
				{
					Input.m_Direction = Spec.m_PreDir;
				}
				else
				{
					const int lt = t - Spec.m_PreTicks;
					const bool VerticalRise = Spec.m_JumpDelay == -2;
					const int ReqDelay = VerticalRise ? 0 : Spec.m_JumpDelay;
					// VerticalRise holds neutral/outward for 10 ticks while rising clear of an overhang lip,
					// then cuts cleanly back toward FarDir at the apex!
					Input.m_Direction = (VerticalRise && lt < 10) ? 0 : Spec.m_SteerDir;
					if(Grounded && !DidGroundJump && CanJumpNow && lt >= ReqDelay)
					{
						Input.m_Jump = 1;
						DidGroundJump = true;
					}
					else if(Spec.m_UseApexDj && !Grounded && !DidAirJump && HasAirJump && CanJumpNow && CurVel.y >= -1.0f)
					{
						Input.m_Jump = 1;
						DidAirJump = true;
					}
				}
			}
			else
			{
				// Mode 2: pendulum counter-swing (hook overhead anchor + steer back then whip forward + release).
				const vec2 Delta = Spec.m_Anchor - CurPos;
				const float Dist = length(Delta);
				Input.m_Direction = (t < Spec.m_PreTicks) ? Spec.m_PreDir : Spec.m_SteerDir;
				if(!HookDone)
				{
					if(!HookThrown)
					{
						if(pCore->m_HookState == HOOK_IDLE && Dist > 28.0f && Dist <= HookLength + 12.0f)
						{
							Input.m_Hook = 1;
							SetDynamicAim(Input, Delta);
							HookThrown = true;
							UsedHook = true;
							HookTicks = 0;
						}
					}
					else
					{
						const bool Dropped = HookTicks >= 4 && pCore->m_HookState != HOOK_FLYING && pCore->m_HookState != HOOK_GRABBED;
						if(HookTicks >= Spec.m_HookHold || Dropped)
						{
							HookDone = true;
							Input.m_Hook = 0;
						}
						else
						{
							Input.m_Hook = 1;
							SetDynamicAim(Input, Delta);
							++HookTicks;
						}
					}
				}
				if(Spec.m_UseApexDj && HookDone && !Grounded && !DidAirJump && HasAirJump && CanJumpNow && CurVel.y >= -1.0f)
				{
					Input.m_Jump = 1;
					DidAirJump = true;
				}
			}

			LocalTicks.Tick();
			if(!pWork->Step(&Input) || pWork->Dead() || pWork->Frozen() || (AvoidTele && pWork->InTeleport()))
			{
				Failed = true;
				break;
			}
			const vec2 PosAfter = pWork->Char()->m_Pos;
			const vec2 VelAfter = pWork->Char()->Core()->m_Vel;
			const int CellAfter = pCollision->GetPureMapIndex(PosAfter);
			if(CFlyPath::IsNormalFreezeTile(pCollision, CellAfter) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, CellAfter) ||
				HasDeathOrDeepNear(pCollision, PosAfter, 13.0f))
			{
				Failed = true;
				break;
			}
			// Reject high-speed razor-edge freeze grazing (TILE_FREEZE triggers at m_Pos -> ±8px true ping margin).
			if(length(VelAfter) > 9.5f && HasFreezeOrDeathNear(pCollision, PosAfter, 8.0f))
			{
				Failed = true;
				break;
			}
			if(HasFreezeOrDeathNear(pCollision, PosAfter, 16.0f))
				++FreezeNearTicks;
			vSeq.push_back(Input);

			int HitIdx = -1;
			if(t >= Spec.m_PreTicks + 3 && HitTargetCorridor(PosAfter, &HitIdx) && HitIdx > BestHitIdx)
			{
				// Verify a full 18-tick safe continuation + hard end-state viability proof
				// (grounded / hooked / recoverable) so we NEVER slingshot into a freeze pit!
				pWork->Checkpoint(0);
				const vec2 NextGoal = vTargets[std::min<int>((int)vTargets.size() - 1, HitIdx + 1)];
				const int NextDir = NextGoal.x > PosAfter.x + 8.0f ? 1 : (NextGoal.x < PosAfter.x - 8.0f ? -1 : FarDir);
				const bool LastJumpHeld = !vSeq.empty() && vSeq.back().m_Jump != 0;
				bool SafeTail = false;
				std::vector<CNetObj_PlayerInput> vTail;
				vTail.reserve(POST_SAFE_TICKS);

				// Recovery modes: 0=coast+steer, 1=brake(dir=0), 2=air-jump+steer, 3=air-jump+brake, 4=hook forward-up, 5=hook straight-up
				for(int rm = 0; rm < 6 && !SafeTail; ++rm)
				{
					pWork->Restore(0);
					vTail.clear();
					vec2 SaveAnchor = {};
					if(rm >= 4)
					{
						if(HookLength <= 32.0f)
							continue;
						const vec2 ProbeDir = rm == 4 ? normalize(vec2((float)NextDir * 0.5f, -0.86f)) : vec2(0.0f, -1.0f);
						if(pCollision->IntersectLineTeleHook(PosAfter, PosAfter + ProbeDir * HookLength, &SaveAnchor, nullptr, nullptr) != TILE_SOLID)
							continue;
					}
					bool TailOk = true;
					for(int rt = 0; rt < POST_SAFE_TICKS; ++rt)
					{
						CNetObj_PlayerInput TIn = Held;
						TIn.m_WantedWeapon = 0;
						TIn.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
						TIn.m_Direction = (rm == 1 || rm == 3) ? 0 : NextDir;
						TIn.m_Jump = ((rm == 2 || rm == 3) && rt == 0 && !LastJumpHeld) ? 1 : 0;
						if(rm >= 4)
						{
							const bool ReleaseFirst = (rt == 0 && pWork->Char()->Core()->m_HookState != HOOK_IDLE);
							TIn.m_Hook = ReleaseFirst ? 0 : 1;
							SetDynamicAim(TIn, SaveAnchor - pWork->Char()->m_Pos);
						}
						else
							TIn.m_Hook = 0;

						LocalTicks.Tick();
						if(!pWork->Step(&TIn) || pWork->Dead() || pWork->Frozen() || (AvoidTele && pWork->InTeleport()))
						{
							TailOk = false;
							break;
						}
						const vec2 TPos = pWork->Char()->m_Pos;
						const int TCell = pCollision->GetPureMapIndex(TPos);
						if(CFlyPath::IsNormalFreezeTile(pCollision, TCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, TCell) ||
							HasDeathOrDeepNear(pCollision, TPos, 13.0f))
						{
							TailOk = false;
							break;
						}
						vTail.push_back(TIn);
					}
					if(TailOk && IsEndStateViable(pCollision, pWork->Char(), HookLength, AvoidTele))
						SafeTail = true;
				}
				if(SafeTail)
				{
					CCharacter *pEnd = pWork->Char();
					const float DjBonus = (pEnd->IsGrounded() || !(pEnd->GetJumped() & 2)) ? -26.0f : 0.0f;
					const float HookPenalty = UsedHook ? 6.0f : 0.0f;
					const float GroundBonus = pEnd->IsGrounded() ? -28.0f : 0.0f;
					const float ClearPenalty = (float)FreezeNearTicks * 28.0f;
					const float CandScore = -(float)HitIdx * 42.0f + (float)(t + 1) * 1.4f + ClearPenalty +
						distance(pEnd->m_Pos, vTargets[HitIdx]) * 0.25f + DjBonus + HookPenalty + GroundBonus;
					if(!Cleared || CandScore < BestSpecScore)
					{
						Cleared = true;
						BestHitIdx = HitIdx;
						BestSpecScore = CandScore;
						vBestSpecSeq = vSeq;
						vBestSpecSeq.insert(vBestSpecSeq.end(), vTail.begin(), vTail.end());
					}
				}
				pWork->Restore(0);
				if(Cleared && BestHitIdx >= (int)vTargets.size() - 2)
					break;
			}
		}

		if(!Cleared || vBestSpecSeq.empty())
			return;

		vOutcomes[SpecIdx].m_Ok = true;
		vOutcomes[SpecIdx].m_Score = BestSpecScore;
		vOutcomes[SpecIdx].m_Seq = std::move(vBestSpecSeq);
	});

	pSim->RejectFreezeContact(WasRejectFreeze);
	pSim->Rewind();

	bool FoundBest = false;
	float BestScore = 1e9f;
	std::vector<CNetObj_PlayerInput> vBestSeq;
	for(auto &O : vOutcomes)
	{
		if(O.m_Ok && (!FoundBest || O.m_Score < BestScore))
		{
			FoundBest = true;
			BestScore = O.m_Score;
			vBestSeq = std::move(O.m_Seq);
		}
	}
	if(!FoundBest || vBestSeq.empty())
		return false;

	m_vTravelSequence = std::move(vBestSeq);
	m_TravelSwitch = -1;
	m_PlanTicks = (int)m_vTravelSequence.size();
	m_HasPlan = true;
	m_UnfreezePlan = false;
	m_ParkourPlan = true;
	m_PlanHandBack = false;
	m_WonSafe = true;
	*pOut = PlanInput(Held, 0);
	return true;
}

bool CNullPlanner::FindTravelLaunchBasin(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CFlyPath &Path, float HookLength, const CFlyPath::CSwitchState *pSwitchState, vec2 *pOutSpot, vec2 *pOutApproach)
{
	pSim->Rewind();
	if(!pSim->Alive() || !pSim->Collision())
		return false;

	const CCollision *pCollision = pSim->Collision();
	const vec2 StartPos = pSim->Char()->m_Pos;
	const bool AvoidTele = pSim->RejectTeleports();

	std::vector<vec2> vTargets;
	vec2 TargetPos = {};
	int ExitDir = 1, FarDir = 1;
	if(!BuildEscapeCorridor(Path, pCollision, StartPos, &vTargets, &TargetPos, &ExitDir, &FarDir))
		return false;

	std::vector<CBasinSample> vSamples;
	CollectLocalSafePocket(pCollision, StartPos, HookLength, AvoidTele, pSwitchState, 16, &vSamples);
	if(vSamples.empty())
		return false;

	const auto HitTargetCorridor = [&](vec2 At, int *pOutIdx) -> bool {
		for(int j = (int)vTargets.size() - 1; j >= 0; --j)
		{
			if(distance(At, vTargets[j]) <= 44.0f && CFlyPath::SegmentSafe(pCollision, At, vTargets[j], true, false, AvoidTele))
			{
				*pOutIdx = j;
				return true;
			}
		}
		return false;
	};

	const bool WasRejectFreeze = pSim->RejectFreezeContact();
	struct CTravelVerdict
	{
		bool m_Ok = false;
		float m_Score = 1e9f;
	};
	std::vector<CTravelVerdict> vVerdicts(vSamples.size());

	CNullParallel &Parallel = NullParallel();
	Parallel.Init();
	const int Workers = std::max(1, std::min<int>((int)vSamples.size(), std::min(8, Parallel.Count())));
	for(int w = 1; w < Workers; ++w)
		Parallel.WorkerSim(w - 1)->SeedFrom(*pSim);

	Parallel.Run((int)vSamples.size(), Workers, [&](int Worker, int Idx) {
		CLocalSimTicks LocalTicks(m_SimTicks);
		CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
		pWork->RejectFreezeContact(true);
		const CBasinSample &Sample = vSamples[Idx];
		int AlreadyIdx = -1;
		if(HitTargetCorridor(Sample.m_Pos, &AlreadyIdx) && AlreadyIdx >= 2)
			return;
		const vec2 ProbeVel = Sample.m_Grounded ? vec2(0.0f, 0.0f) : vec2(0.0f, 2.0f);
		if(!pWork->PrepareProbeAt(Sample.m_Pos, ProbeVel, Sample.m_Grounded, 4))
			return;

		const vec2 FarTarget = vTargets.back();
		const int ProbeDir = FarTarget.x >= Sample.m_Pos.x + 8.0f ? 1 : (FarTarget.x <= Sample.m_Pos.x - 8.0f ? -1 : FarDir);
		std::vector<vec2> vAnchors;
		ScanEscapeAnchors(pCollision, Sample.m_Pos, FarTarget, ProbeDir, ProbeDir, HookLength, AvoidTele, 3, &vAnchors);

		struct CProbe
		{
			bool m_UseHook;
			vec2 m_Anchor;
			int m_Hold;
			int m_JumpDelay; // -2 = vertical rise clear of overhang lip before cutting forward
		};
		std::vector<CProbe> vProbes;
		vProbes.reserve(12);
		if(Sample.m_Grounded)
		{
			vProbes.push_back({false, {}, 0, 0});
			vProbes.push_back({false, {}, 0, 6});
			vProbes.push_back({false, {}, 0, -2});
		}
		for(const vec2 &A : vAnchors)
		{
			vProbes.push_back({true, A, 10, -1});
			vProbes.push_back({true, A, 22, -1});
		}

		for(const CProbe &Probe : vProbes)
		{
			pWork->Restore(4);
			bool HookThrown = false;
			bool HookDone = false;
			int HookTicks = 0;
			bool DidGround = false;
			bool DidAir = false;
			int BestHitIdx = -1;
			int BestClearTick = -1;

			for(int t = 0; t < 48; ++t)
			{
				CCharacter *pPre = pWork->Char();
				const CCharacterCore *pCore = pPre->Core();
				const bool Grounded = pPre->IsGrounded();
				const bool HasAir = !(pPre->GetJumped() & 2);
				const bool CanJump = !(pPre->GetJumped() & 1);
				const bool VerticalRise = !Probe.m_UseHook && Probe.m_JumpDelay == -2;
				CNetObj_PlayerInput Input = Held;
				Input.m_WantedWeapon = 0;
				Input.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
				Input.m_Direction = (VerticalRise && t < 10) ? 0 : ProbeDir;
				Input.m_Jump = 0;
				Input.m_Hook = 0;

				if(Probe.m_UseHook)
				{
					if(!HookDone)
					{
						const vec2 Delta = Probe.m_Anchor - pPre->m_Pos;
						const float Dist = length(Delta);
						if(!HookThrown && Dist > 28.0f && Dist <= HookLength + 12.0f)
						{
							Input.m_Hook = 1;
							SetDynamicAim(Input, Delta);
							HookThrown = true;
							HookTicks = 0;
						}
						else if(HookThrown)
						{
							const bool Dropped = HookTicks >= 4 && pCore->m_HookState != HOOK_FLYING && pCore->m_HookState != HOOK_GRABBED;
							if(HookTicks >= Probe.m_Hold || Dropped)
								HookDone = true;
							else
							{
								Input.m_Hook = 1;
								SetDynamicAim(Input, Delta);
								++HookTicks;
							}
						}
					}
					if(HookDone && !Grounded && !DidAir && HasAir && CanJump && pCore->m_Vel.y >= -1.0f)
					{
						Input.m_Jump = 1;
						DidAir = true;
					}
				}
				else
				{
					const int ReqDelay = VerticalRise ? 0 : Probe.m_JumpDelay;
					if(Grounded && !DidGround && CanJump && t >= ReqDelay)
					{
						Input.m_Jump = 1;
						DidGround = true;
					}
					else if(!Grounded && !DidAir && HasAir && CanJump && pCore->m_Vel.y >= -1.0f)
					{
						Input.m_Jump = 1;
						DidAir = true;
					}
				}

				LocalTicks.Tick();
				if(!pWork->Step(&Input) || pWork->Dead() || pWork->Frozen() || (AvoidTele && pWork->InTeleport()))
					break;
				const int Cell = pCollision->GetPureMapIndex(pWork->Char()->m_Pos);
				if(CFlyPath::IsNormalFreezeTile(pCollision, Cell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, Cell))
					break;
				int HitIdx = -1;
				if(t >= 4 && HitTargetCorridor(pWork->Char()->m_Pos, &HitIdx) && HitIdx > BestHitIdx)
				{
					// Verify 12 safe ticks after arrival + end-state viability proof.
					pWork->Checkpoint(0);
					bool PostOk = false;
					for(int pm = 0; pm < 3 && !PostOk; ++pm)
					{
						pWork->Restore(0);
						bool Ok = true;
						for(int pt = 0; pt < 12; ++pt)
						{
							CNetObj_PlayerInput PIn = Held;
							PIn.m_WantedWeapon = 0;
							PIn.m_Fire = (Held.m_Fire + (Held.m_Fire & 1)) & INPUT_STATE_MASK;
							PIn.m_Direction = (pm == 2) ? 0 : ProbeDir;
							PIn.m_Jump = (pm == 1 && pt == 0) ? 1 : 0;
							PIn.m_Hook = 0;
							LocalTicks.Tick();
							if(!pWork->Step(&PIn) || pWork->Dead() || pWork->Frozen() || (AvoidTele && pWork->InTeleport()))
							{
								Ok = false;
								break;
							}
							const vec2 PPos = pWork->Char()->m_Pos;
							const int PCell = pCollision->GetPureMapIndex(PPos);
							if(CFlyPath::IsNormalFreezeTile(pCollision, PCell) || CFlyPath::IsDeepOrLiveFreezeTile(pCollision, PCell) ||
								HasDeathOrDeepNear(pCollision, PPos, 13.0f))
							{
								Ok = false;
								break;
							}
						}
						if(Ok && IsEndStateViable(pCollision, pWork->Char(), HookLength, AvoidTele))
							PostOk = true;
					}
					pWork->Restore(0);
					if(PostOk)
					{
						BestHitIdx = HitIdx;
						BestClearTick = t + 1;
						if(BestHitIdx >= (int)vTargets.size() - 2)
							break;
					}
				}
			}

			if(BestClearTick > 0)
			{
				const float Score = (float)Sample.m_BfsDist * 16.0f + (float)BestClearTick * 1.4f - (float)BestHitIdx * 48.0f +
					distance(StartPos, Sample.m_Pos) * 0.15f - (Sample.m_Grounded ? 16.0f : 0.0f);
				if(!vVerdicts[Idx].m_Ok || Score < vVerdicts[Idx].m_Score)
				{
					vVerdicts[Idx].m_Ok = true;
					vVerdicts[Idx].m_Score = Score;
				}
				if(BestHitIdx >= (int)vTargets.size() - 2)
					break;
			}
		}
	});

	pSim->RejectFreezeContact(WasRejectFreeze);
	pSim->Rewind();

	int BestIdx = -1;
	float BestScore = 1e9f;
	for(size_t i = 0; i < vVerdicts.size(); ++i)
	{
		if(vVerdicts[i].m_Ok && vVerdicts[i].m_Score < BestScore)
		{
			BestScore = vVerdicts[i].m_Score;
			BestIdx = (int)i;
		}
	}
	if(BestIdx < 0)
		return false;
	if(pOutSpot)
		*pOutSpot = vSamples[BestIdx].m_Pos;
	if(pOutApproach)
		*pOutApproach = vSamples[BestIdx].m_FirstVisible;
	return true;
}

bool CNullPlanner::PlanSurvives(CNullSim *pSim, const CNetObj_PlayerInput &Held, int From, int Ticks, bool FailOnFreeze)
{
	if(!m_HasPlan)
		return false;

	m_HandBack = m_PlanHandBack;

	// Held is this tick's, not the one the plan was made under. Past its own
	// schedule the move hands the keys back, and handing them back to the keys
	// somebody was pressing several ticks ago is a fiction of exactly the kind
	// this whole function exists to remove.
	pSim->Rewind();
	for(int Tick = 0; Tick < Ticks; Tick++)
	{
		const CNetObj_PlayerInput Input = PlanInput(Held, From + Tick);
		m_SimTicks.fetch_add(1, std::memory_order_relaxed);
		if(!pSim->Step(&Input) || pSim->Dead() || (pSim->RejectTeleports() && pSim->InTeleport()))
			return false;
		if(FailOnFreeze && pSim->Frozen())
			return false;
	}
	return true;
}

bool CNullPlanner::AnySurvivor(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon)
{
	if(m_vMoves.empty())
		return false;

	// A chained look can turn a no into a yes, and only the full search knows how
	// to do it. Nothing that asks this currently asks for one, but the equivalence
	// is the whole point of the function, so it holds unconditionally or not at
	// all.
	if(Goal.m_ChainSeeds > 0 || Goal.m_AdditiveOnly)
	{
		CNetObj_PlayerInput Unused;
		int UnusedWeapon = -1;
		int UnusedHookHold = 0;
		return Search(pSim, Held, Goal, Horizon, &Unused, &UnusedWeapon, &UnusedHookHold);
	}

	return ProbeSurvivors(pSim, Held, Goal, Horizon, -1);
}

bool CNullPlanner::ProbeSurvivors(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, int Checkpoint)
{
	const auto Reset = [&]() {
		if(Checkpoint >= 0)
			pSim->Restore(Checkpoint);
		else
			pSim->Rewind();
	};

	// Everything Search() settles before it evaluates anything, settled here too.
	//
	// m_HandBack is not bookkeeping: it decides what a rollout plays once a pulse
	// has run out, so a probe that skipped it would inherit the last search's
	// answer and quietly play different futures. m_Chained is only read by the
	// readout, which is reason enough - a diagnostic that reports the previous
	// search's depth on this tick's decision is worse than none.
	m_HandBack = Goal.m_HandBack;
	m_Chained = false;

	// The one that answered last time, asked first.
	//
	// This runs on every tick trouble is anywhere near and wants nothing but a yes
	// or a no, so it stops at the first survivor - which makes where it looks the
	// whole of what it costs. A world one tick older mostly has the same answer,
	// so the cheapest guess there is is the move that worked a tick ago, and when
	// it is right the probe is one rollout rather than dozens. When it is wrong it
	// has cost one rollout and the answer is the same either way.
	const int Remembered = m_LastSurvivor >= 0 && m_LastSurvivor < (int)m_vMoves.size() ? m_LastSurvivor : -1;
	if(Remembered >= 0 && !Goal.Expired())
	{
		CVerdict Verdict;
		Reset();
		Evaluate(pSim, m_vMoves[Remembered], Held, Goal, Horizon, &Verdict);
		if(Verdict.m_DeathTick < 0)
			return true;
	}

	for(int Index = 0; Index < (int)m_vMoves.size(); Index++)
	{
		if(Goal.Expired())
			return false;
		if(Index == Remembered)
			continue;

		CVerdict Verdict;
		Reset();
		Evaluate(pSim, m_vMoves[Index], Held, Goal, Horizon, &Verdict);

		// The same test Search() ranks its second tier on, and the same one it
		// reports through. Freeze is already folded in where it belongs: with
		// m_MustEndSafe set, Evaluate() ends the rollout at the first frozen tick
		// and this reads as death, so there is nothing extra to check here and no
		// second opinion to get wrong.
		if(Verdict.m_DeathTick < 0)
		{
			m_LastSurvivor = Index;
			return true;
		}
	}

	// Nothing survived, so there is nothing worth remembering - and leaving a
	// stale guess in place would spend a rollout on it every tick from here.
	m_LastSurvivor = -1;
	return false;
}

bool CNullPlanner::Search(CNullSim *pSim, const CNetObj_PlayerInput &Held, const CNullGoal &Goal, int Horizon, CNetObj_PlayerInput *pOut, int *pFireWeapon, int *pHookHold)
{
	m_TravelSwitch = -1;
	m_UnfreezePlan = false;
	m_ParkourPlan = false;
	m_vTravelSequence.clear();
	*pFireWeapon = -1;
	*pHookHold = 0;
	m_Chained = false;
	m_WonSafe = false;
	m_HasPlan = false;
	if(m_vMoves.empty() || Goal.Expired())
		return false;

	// Three questions asked in order, rather than one sum with three things in it.
	//
	// The order is the one this file has always stated: staying alive is the
	// constraint, doing what the player asked is the objective, and the spot is
	// only the tie-breaker. Added together with weights that is not an order - any
	// term can outbid any other given a big enough difference, and the position
	// terms deal in thousands while a contradicted key is worth two hundred. So the
	// objective lost every time anything was at stake, which is every single report
	// of god mode getting in the way.
	//
	// Asked in order it means what it says. Among the moves that live and end
	// somewhere they can carry on living from, the one that takes least from the
	// player wins outright, however much better placed some other move would leave
	// the tee. Only between moves that take the same amount does the rest of the
	// cost function get a say. That is what "damp the lethal effect and change
	// nothing else" is, expressed as a comparison.
	const auto Better = [](const CVerdict &Left, const CVerdict &Right) {
		if(Left.m_Deviation != Right.m_Deviation)
			return Left.m_Deviation < Right.m_Deviation;
		// Then carrying on with what was already being done. Under the player's
		// keys, because it may never override what somebody asked for; over
		// everything else, because everything else is where the coin tosses were
		// being decided by a hair of position error.
		if(Left.m_Continuity != Right.m_Continuity)
			return Left.m_Continuity < Right.m_Continuity;
		return Left.m_Cost < Right.m_Cost;
	};

	CVerdict BestSafe, BestAlive, BestDead;
	const CMove *pBestSafe = nullptr;
	const CMove *pBestAlive = nullptr;
	const CMove *pBestDead = nullptr;

	// What a plan's silence means, for the whole of this search.
	m_HandBack = Goal.m_HandBack;

	// What each move claims from the player, worked out before anything is played.
	//
	// It is the top of the ranking and it wins outright, so knowing it in advance
	// is knowing which moves could possibly be the answer. It costs nothing to
	// know: deviation and continuity are read off a move's first tick, and the
	// only thing about the world either of them needs is whether there is ground
	// under the tee, which every first leg is rewound to the same state for.
	pSim->Rewind();
	const bool Grounded = pSim->Alive() && pSim->Char()->IsGrounded();

	m_vClaims.resize(m_vMoves.size());
	m_vOrder.clear();
	m_vOrder.reserve(m_vMoves.size());
	for(int Index = 0; Index < (int)m_vMoves.size(); Index++)
	{
		const CNetObj_PlayerInput First = InputFor(m_vMoves[Index], Held, 0);
		int Deviation = 0;
		if(Goal.m_pPrefer != nullptr && Goal.m_PreferWeight > 0.0f)
		{
			Deviation = (int)(DeviationCost(*Goal.m_pPrefer, First, Goal.m_HookOwnership,
					     Grounded ? DEVIATION_ADD_JUMP : DEVIATION_ADD_AIR_JUMP) *
						  4.0f +
					  0.5f);
		}
		int Continuity = 0;
		if(Goal.m_pContinue != nullptr)
			Continuity = (int)(DeviationCost(*Goal.m_pContinue, First, 0.0f, DEVIATION_ADD_JUMP) * 4.0f + 0.5f);

		// One number, so a band is a run of equal ones. Both halves are counts of
		// quarter-keys and neither gets near the room reserved for it.
		m_vClaims[Index] = Deviation * CLAIM_STRIDE + std::min(Continuity, CLAIM_STRIDE - 1);

		// And, when the reason for steering is not death, moves that would take
		// something away are simply not on the list.
		//
		// A price would be wrong here however large, because a price is a thing that
		// can be outbid and the point is that this one cannot be: resisting a pull is
		// worth doing during a fight and worth nothing at all if it costs the grip on
		// the person being fought. Free to apply - the first tick is already in hand,
		// and it is the tick that goes out.
		if(Goal.m_AdditiveOnly && Goal.m_pPrefer != nullptr && Takes(*Goal.m_pPrefer, First))
		{
			// A move outside the search must never reappear as a cheap survivor
			// in fallback or as the first leg of a chain.
			m_vClaims[Index] = -1;
			continue;
		}

		m_vOrder.push_back(Index);
	}

	// Stable, because within a band the original order is what breaks ties, and it
	// broke them that way before any of this existed.
	const auto ByClaim = [this](int Left, int Right) { return m_vClaims[Left] < m_vClaims[Right]; };
	if(!std::is_sorted(m_vOrder.begin(), m_vOrder.end(), ByClaim))
		std::stable_sort(m_vOrder.begin(), m_vOrder.end(), ByClaim);

	// Evaluate initializes each verdict. Only read an eligible move after
	// evaluating its band. Keep path capacities across searches.
	m_vVerdicts.resize(m_vMoves.size());
	if(m_CaptureVisuals)
	{
		m_vVisualSamples.resize(m_vMoves.size());
		for(auto &vPath : m_vVisualSamples)
			vPath.clear();
	}

	// Claims are ordered before simulation. Once a complete equal-claim band has
	// a safe winner, every later band is strictly worse in deviation/continuity,
	// regardless of position cost. Finish the winning band for exact tie-breaking;
	// when none is safe, still evaluate everything for the fallback and Chain.
	bool Complete = true;
	constexpr int PARALLEL_MIN_MOVES = 12;
	constexpr int MOVES_PER_WORKER = 4;
	CNullParallel &Parallel = NullParallel();
	int SeededWorkers = 1;
	const int Items = (int)m_vOrder.size();
	for(int Begin = 0; Begin < Items;)
	{
		if(Goal.Expired())
			return false;
		int End = Begin + 1;
		while(End < Items && m_vClaims[m_vOrder[End]] == m_vClaims[m_vOrder[Begin]])
			++End;
		const int BandItems = End - Begin;
		if(BandItems >= PARALLEL_MIN_MOVES)
			Parallel.Init();
		const int Workers = BandItems >= PARALLEL_MIN_MOVES ?
			std::clamp(BandItems / MOVES_PER_WORKER, 1, SearchWorkers(Goal, Parallel)) : 1;
		// Seed each participating worker only once for the entire search.
		for(int Worker = SeededWorkers; Worker < Workers; Worker++)
			Parallel.WorkerSim(Worker - 1)->SeedFrom(*pSim);
		SeededWorkers = std::max(SeededWorkers, Workers);
		const auto EvalOne = [&](int Worker, int Offset) {
			CNullSim *pWork = Worker == 0 ? pSim : Parallel.WorkerSim(Worker - 1);
			const int Index = m_vOrder[Begin + Offset];
			if(Goal.Expired())
			{
				// Each worker owns this index until Parallel.Run joins.
				m_vClaims[Index] = -1;
				return;
			}
			pWork->Rewind();
			Evaluate(pWork, m_vMoves[Index], Held, Goal, Horizon, &m_vVerdicts[Index], 0.0f, m_CaptureVisuals ? &m_vVisualSamples[Index] : nullptr);
		};
		if(Workers > 1)
			Parallel.Run(BandItems, Workers, EvalOne, Goal.m_DeadlineNs != 0);
		else
			for(int Offset = 0; Offset < BandItems; Offset++)
				EvalOne(0, Offset);
		for(int Pos = Begin; Pos < End; Pos++)
		{
			const int Index = m_vOrder[Pos];
			if(m_vClaims[Index] < 0)
				continue;
			const CVerdict &Verdict = m_vVerdicts[Index];
			if(Verdict.m_DeathTick < 0 && Verdict.m_EndsSafe &&
				(pBestSafe == nullptr || Better(Verdict, BestSafe)))
			{
				BestSafe = Verdict;
				pBestSafe = &m_vMoves[Index];
			}
		}
		if(pBestSafe != nullptr)
		{
			Complete = End == Items;
			break;
		}
		// An incomplete band can supply a fully checked safe move only.
		// Avoid reading old verdicts or chaining a partial search.
		if(Goal.Expired())
			return false;
		Begin = End;
	}

	// The tiers under it, in the order the moves were built rather than the order
	// they were played, so that ties fall the way they always did.
	//
	// Only reached with the first tier empty, which is to say with every move
	// played out - so nothing here is deciding on a partial list.
	if(pBestSafe == nullptr)
	{
		for(int Index = 0; Index < (int)m_vMoves.size(); Index++)
		{
			if(m_vClaims[Index] < 0)
				continue;
			const CVerdict &Verdict = m_vVerdicts[Index];
			if(Verdict.m_DeathTick < 0)
			{
				// The second tier is ranked on cost alone, and the difference
				// matters more than it looks.
				//
				// Reaching it means nothing on offer ends anywhere the tee can carry
				// on from - flying at a wall with freeze behind it, every option a
				// bad one. Ranked by deviation, the winner of that is whichever move
				// touches the player least, and the move that touches them least is
				// the one that does nothing: so at the exact moment every option is
				// bad, god mode picked the player's own input and rode it in.
				// Respecting somebody's keys is a thing to do while a safe answer
				// exists. When none does, the job is to be as little wrong as
				// possible, and that is what the cost function measures.
				if(pBestAlive == nullptr || Verdict.m_Cost < BestAlive.m_Cost)
				{
					BestAlive = Verdict;
					pBestAlive = &m_vMoves[Index];
				}
				continue;
			}

			// And, separately, the best of a bad lot.
			//
			// When every move on offer ends in death, selecting nothing at all hands
			// the tee straight back to the player at the one moment it was least able
			// to help - refusing to answer is not caution, it is the worst available
			// answer dressed up as none.
			//
			// There is also a real reason not to believe a verdict of death here. The
			// simulated world has been pruned, so whatever was dropped from it is not
			// there to change the outcome, and the plan itself is only ever one held
			// input. Surviving longer is more ticks for the next plan, run against a
			// fresh copy of the world, to find what this one could not see.
			//
			// Deviation has no say here. Dying politely is not a virtue.
			if(pBestDead == nullptr || Verdict.m_DeathTick > BestDead.m_DeathTick ||
				(Verdict.m_DeathTick == BestDead.m_DeathTick && Verdict.m_Cost < BestDead.m_Cost))
			{
				BestDead = Verdict;
				pBestDead = &m_vMoves[Index];
			}
		}
	}

	// Nothing ends anywhere the tee can carry on from. Look one move further.
	//
	// Every answer here is one input held and then let go of, and that is not what
	// a rescue is. A rescue is a pair of things: a step out and then a hook, a tug
	// and then a step back. Judged one at a time, the half that only makes sense
	// because of what follows it looks like a move that achieves nothing, and the
	// search picks whatever looks best on its own - which in a tight spot is often
	// the option with no future at all.
	//
	// So when the shallow answer is that there is no good answer, the question is
	// asked again from the far side of each of the best few. The infrastructure has
	// been sitting in the simulation all along - two checkpoint slots, documented
	// as one per level of a chained search - and nothing had ever used it.
	//
	// Only from here. While something already ends safe there is nothing a deeper
	// look can add, so it is not paid for; this is the case where the tee is
	// otherwise choosing how to lose.
	if(pBestSafe == nullptr && Complete && Goal.m_ChainSeeds > 0 && !m_vVerdicts.empty() && !Goal.Expired())
	{
		const CMove *pChained = Chain(pSim, Held, Goal, Horizon, SeededWorkers);
		if(pChained != nullptr)
		{
			pBestSafe = pChained;
			m_Chained = true;
		}
	}

	const CMove *pBest = pBestSafe != nullptr ? pBestSafe : (pBestAlive != nullptr ? pBestAlive : pBestDead);
	if(m_CaptureVisuals)
	{
		m_vVisualPaths.clear();
		// Sample evaluated paths, not the full move list: the latter mostly contains
		// unevaluated moves after band pruning, and used to omit almost every alternative.
		std::vector<int> Evaluated;
		int SelectedIndex = -1;
		for(int Index = 0; Index < (int)m_vMoves.size(); Index++)
			if(m_vVisualSamples[Index].size() > 1)
			{
				Evaluated.push_back(Index);
				if(pBest == &m_vMoves[Index]) SelectedIndex = Index;
			}
		const int Count = std::min(256, (int)Evaluated.size());
		bool SelectedAdded = false;
		const auto Add = [&](int Index) {
			const bool Selected = Index == SelectedIndex;
			m_vVisualPaths.push_back({m_vVisualSamples[Index], m_vVerdicts[Index].m_DeathTick < 0 && m_vVerdicts[Index].m_EndsSafe, Selected, m_vVerdicts[Index].m_VisualEnd});
			SelectedAdded = SelectedAdded || Selected;
		};
		for(int i = 0; i < Count; i++) Add(Evaluated[i * (int)Evaluated.size() / Count]);
		if(SelectedIndex >= 0 && !SelectedAdded) Add(SelectedIndex);
		++m_VisualRevision;
	}
	const bool Survived = pBestSafe != nullptr || pBestAlive != nullptr;
	m_WonSafe = pBestSafe != nullptr;
	if(pBest == nullptr)
		return false;

	*pOut = InputFor(*pBest, Held, 0);
	*pFireWeapon = pBest->m_Weapon;

	// Kept, so that the rest of it can actually happen. Only a move with a
	// schedule owes anything: one key held until the plan ends plays the same
	// input on every tick of it, and there is nothing to commit to in that.
	m_Plan = *pBest;
	m_HasPlan = true;
	// The whole window it was judged over, not just the part with a key down.
	//
	// Owing only the pulse meant the quiet half of a move was never played. A one
	// tick jab is owed one tick, so "press right once and then stop" got its press
	// sent and its stop dropped, and the next tick - asked from a place where
	// jabbing still looked right - jabbed again. The scored move was a tap and the
	// sent move was a key held down, which is the gap three recorded deaths sit in.
	//
	// Nothing is owed by a move with no schedule: a pulse of 0 plays the same input
	// on every tick of the lookahead, so there is no later part to get wrong, and
	// the next tick's plan is as good as this one's remainder.
	m_PlanTicks = (pBest->m_Pulse > 0 || pBest->m_HookRelease > 0) ? Horizon : 0;
	m_PlanHandBack = m_HandBack;

	// How much of this plan's hook is still owed after the first tick.
	//
	// A throw is held until its release schedule says otherwise; a hook already
	// attached and kept is held for as long as the move steers. Either way the
	// figure is the plan's own, not a guess - it is the same number the rollout was
	// scored with, which is the only reason the score meant anything.
	switch(pBest->m_HookMode)
	{
	case HOOK_THROW:
		*pHookHold = pBest->m_HookRelease > 0 ? pBest->m_HookRelease : Horizon;
		break;
	case HOOK_KEEP:
		*pHookHold = pBest->m_Pulse > 0 ? pBest->m_Pulse : Horizon;
		break;
	default:
		break;
	}
	return Survived;
}
