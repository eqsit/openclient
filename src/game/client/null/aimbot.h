#ifndef GAME_CLIENT_NULL_AIMBOT_H
#define GAME_CLIENT_NULL_AIMBOT_H

#include <base/color.h>
#include <base/vmath.h>

#include <generated/protocol.h>

#include <game/client/component.h>

/**
 * Points the aim at somebody.
 *
 * It sits in the same place in the pipeline as everything else that writes the
 * aim, and it obeys the same order: survival first. God mode chooses a hook
 * direction with a rollout behind it, and an aimbot that overrules that is an
 * aimbot deciding where the tee gets rescued to.
 *
 * The other half of that order is downstream. Fake aim runs after this one and
 * lies about the angle on every tick the angle is free - and the ticks the angle
 * is NOT free are exactly the ticks this component exists for. So the two compose
 * without either knowing about the other: this points at the target on the tick
 * the shot or the rope goes out, and fake aim covers every tick in between. That
 * is not a coincidence, it is the same fact about the server read from two sides.
 *
 * Nothing here is drawn on the crosshair. controls.cpp gives the player's aim back
 * the moment the packet has been copied, so the pointer on screen is still theirs.
 */
class CNullAimbot : public CComponent
{
	friend struct CNullAimbotTestAccess;
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	// Drop slot-specific targets and timing while the physical key stays held.
	void ResetForSlot(int LastFire = 0, int LastHook = 0);
	void OnRender() override;
	bool DummyUnfreezeReady();
	bool ApplyDummyUnfreeze(CNetObj_PlayerInput *pInput);

	/** How the pick is made when more than one person is in range. */
	enum
	{
		/** Least angle away from where the player is already pointing. */
		PRIORITY_CROSSHAIR = 0,
		/** Nearest, in world units. */
		PRIORITY_DISTANCE,
	};

	/**
	 * Writes the aim, if there is a reason to.
	 *
	 * SurvivalWrote means god mode or fly mode steered this tick, and this stands
	 * down completely when it did. HookVeto blocks only hook assistance.
	 */
	void OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool HookVeto = false);

	/** The target it settled on last tick, or -1. Drawn, and nothing else. */
	int Target() const { return m_Target; }
	void ClearTarget() { m_Target = -1; }

	/**
	 * The "Aimbot hook" HOLD key sets this. While it is true the hook is forced on and
	 * aimed at a target, whatever the aimbot master switch and its hook toggle say - an
	 * on-demand aimed hook, like a right-click that always uses the hook's aim settings.
	 * Overlaid on the key, not in place of it (CNullBinds does not consume the press).
	 */
	void SetHookHeld(bool Held) { m_HookHeld = Held; }

	class CArc
	{
	public:
		vec2 m_Dir = vec2(1.0f, 0.0f);
		/** Flight time in ticks. */
		float m_Ticks = 0.0f;
	};
	static int Arcs(vec2 Origin, vec2 Target, float Curvature, float Speed, float TickSpeed, CArc *paOut);

private:
	friend class CFlyMode;
	static bool ShouldRescue(class CCharacter *pMain, class CCollision *pCollision);
	static bool RescueLaserAim(class CGameWorld &World, class CCollision *pCollision, int Owner, int Target, vec2 *pDir, bool ValidateOnly = false);
	static bool WriteRescueInput(const class CCharacter *pOwn, CNetObj_PlayerInput *pInput, vec2 Dir, int Tick, int *pFireTick);
	void PrepareDummyUnfreeze();
	int m_RescueTick = -1;
	int m_RescueSlot = -1;
	int m_RescueFireTick = -1;
	bool m_RescueValid = false;
	vec2 m_RescueDir = vec2(0, 0);
	vec2 m_RescueFrom = vec2(0, 0);
	vec2 m_RescueTo = vec2(0, 0);
	int m_Target = -1;
	/** Which weapon (AIM_HOOK or a WEAPON_*) the aim settled on the target with, so the
	 * ring drawn around them can take that weapon's own colour. -1 when not aiming. */
	int m_AimingWeapon = -1;
	bool m_HookHeld = false;

	/** The colour a weapon's overlay is drawn in - one place, so the FOV wedge and the
	 * target ring never disagree about what a weapon looks like. */
	static ColorRGBA WeaponColor(int Weapon);

	/**
	 * The target the last pick settled on, kept across ticks so the pick can stay on it.
	 * Not the same as m_Target, which is cleared every tick before a new pick runs; this
	 * is what stickiness reads to hold a fight instead of flicking between two people who
	 * are a hair apart. -1 when there was no target to hold.
	 */
	int m_StickyTarget = -1;
	int m_StickyWeapon = -2;

	/**
	 * Why nothing happened, when nothing happened.
	 *
	 * A feature that silently does nothing is a feature nobody can fix, and this one
	 * has five separate reasons to stand down - four of them correct. Told apart and
	 * written on the screen, "the aimbot does not work" becomes one word, and the
	 * word says which of the five it was.
	 */
	enum
	{
		WHY_AIMED = 0,
		/** God mode steered this tick, so the aim is already spoken for. */
		WHY_SURVIVAL,
		/** Neither the hook nor the weapon in hand is ticked in the strip. */
		WHY_UNTICKED,
		/** Something switched off is using the aim on this tick. */
		WHY_VETO,
		/** Nobody survived the filters. */
		WHY_NOBODY,
		/**
		 * Somebody survived the filters and was picked, but the full solve could not
		 * find an angle that reaches them - a lead that walks them out of range, every
		 * arc into a wall, or a flight too long to count. Kept apart from NOBODY because
		 * they want opposite fixes: NOBODY is nobody there, this is somebody the cheap
		 * gate let through and the real solve then could not hit. When the two disagree
		 * for any reason other than both standing down, it shows up here.
		 */
		WHY_UNSOLVED,
	};
	int m_Why = WHY_UNTICKED;

	/** Who the pick settled on before the solve ran, so an unsolved pick can name them. -1 for none. */
	int m_Picked = -1;

	/** What the filters threw away last time, so "nobody" can say which nobody. */
	int m_Seen = 0;
	int m_TooFar = 0;
	int m_Behind = 0;
	int m_Walled = 0;

	/**
	 * How many were thrown away because there was no shot, as opposed to no line.
	 *
	 * Kept apart from the wall count, because they mean opposite things and want
	 * opposite fixes. Behind a wall is a reason to move; out of the weapon's range
	 * is a reason to close, or to change weapon, or to leave them alone - and a
	 * readout that calls both of them "walled" cannot tell anybody which.
	 */
	int m_NoShot = 0;

 static bool FireNeedsAim(int Previous,int Current);
 static bool HookNeedsAim(int State,int Previous,int Current);

	/** Whether this weapon - or the hook - is switched on in the strip AND the account
	 * is entitled to it (shotgun/grenade/laser are gated per tier). */
	bool Wanted(int Weapon);

	/** Rank eligible bodies inside the FOV, then solve at most six candidates.
	 * Returns the first physically hittable target and its already validated angle.
	 * Stickiness is per weapon and is committed only after a successful solve. */
	int Pick(int ClientId, vec2 From, vec2 Crosshair, int Aiming, float Radius, vec2 *pDirection);
	bool CanTarget(int ClientId, int Target, int Aiming) const;

	/**
	 * How far this weapon actually reaches, in world units.
	 *
	 * Read off the engine rather than out of a setting, because it is a fact about
	 * the weapon and not a preference: a hammer reaches 1.25 of its own radius plus
	 * yours, a rope reaches its tuned length, a laser reaches its tuned reach, and a
	 * shell reaches as far as its speed carries it before its lifetime runs out.
	 *
	 * This is what "one range for everything" was quietly getting wrong in both
	 * directions at once. Three hundred and eighty units is most of a map away for a
	 * hammer and barely half the reach of a laser, so the same number was both
	 * absurdly generous and needlessly short depending on what was in hand.
	 */
	float Reach(int Weapon) const;

	/**
	 * The field of view and the range for a weapon, each read from that weapon's own
	 * setting. Aiming is AIM_HOOK for the rope, otherwise a WEAPON_*. What was one number
	 * shared by everything is now one per weapon, because a hook and a grenade are aimed
	 * and thrown nothing alike.
	 */
	float FovFor(int Weapon) const;
	float RangeFor(int Weapon) const;
	/** The target-priority for a weapon (PRIORITY_CROSSHAIR / PRIORITY_DISTANCE). */
	int PriorityFor(int Weapon) const;
	/** Whether this weapon is set to aim for maximum knockback. Explosive/pushing only. */
	bool KnockFor(int Weapon) const;

	/**
	 * Ping compensation, in ticks (0 when off). null_ping_lead is a CAP; the actual lead is your
	 * live ping in ticks, clamped to it - so a low-ping player leads a hair and a high-ping one
	 * leads more, but never past a sane ceiling. Added to a target's position everywhere the aim
	 * is solved, so a shot or a hook goes where they will be when the input reaches the server,
	 * not where the already-predicted world draws them now. Off by default; experimental.
	 */
	float PingLeadTicks() const;

	/**
	 * Where a shell has to be pointed to arrive at a point, solved rather than
	 * searched.
	 *
	 * This is the correction that matters most in this pass, and the bug it fixes is
	 * the one that reads as "it cannot hit people who are standing still".
	 *
	 * The old version aimed straight at where the target would be and then measured
	 * how long a shell took to get near that line. That is a lead, and a lead is only
	 * half the problem: a grenade FALLS. Against somebody standing still there is
	 * nothing to lead at all, so the loop converged on the first tick to a flat aim -
	 * and a flat aim at three hundred units puts the shell two tiles under them,
	 * every single time, with a great deal of arithmetic behind it.
	 *
	 * The engine's own flight is a parabola and parabolas are solved, not searched.
	 * CalcPos is
	 *
	 *     x = dx * T,   y = dy * T + k * T^2,   k = curvature / 10000
	 *
	 * with T = time * speed and (dx, dy) a unit vector. Substituting T = Rx/dx and
	 * 1/dx^2 = 1 + m^2 for m = dy/dx turns it into one quadratic in m:
	 *
	 *     k*Rx^2 * m^2  +  Rx * m  +  (k*Rx^2 - Ry)  =  0
	 *
	 * Its two roots are the two arcs everybody knows from throwing things: the flat
	 * one and the lob. A negative discriminant is not a failure to converge, it is
	 * the exact statement that the point is out of range - which is a far better
	 * answer than a hundred ticks of walking a curve to find out it never got close.
	 *
	 * Returns how many arcs were found, writing them in order of flight time.
	 * (Declared public above so Hands-off combat can reuse the exact same solver.)
	 */

	/**
	 * What this weapon does in the air, in one place.
	 *
	 * Written once because two callers need it and they must not disagree: the
	 * filter that decides whether somebody can be hit, and the aim that hits them.
	 * A switch statement copied into both is a switch statement that will one day
	 * say different things in each - and the symptom of that is a bot that points
	 * at people it has already worked out it cannot reach.
	 *
	 * Returns false for anything that arrives the moment it is used.
	 */
	bool Flight(int Weapon, float *pCurvature, float *pSpeed, bool *pMuzzle, bool *pExplosive) const;

	/**
	 * Everything between "that person" and "this angle", in one place.
	 *
	 * One function rather than two because the filter and the aim have to agree. A
	 * pick that accepts somebody a shell cannot reach, followed by an aim that cannot
	 * reach them, is a bot that points at a person it will never hit - and from
	 * outside that is indistinguishable from a bot that is aiming badly.
	 *
	 * It does three things the old split did not:
	 *
	 * - The muzzle moves with the answer. FireWeapon builds a shell at
	 *   m_Pos + Direction * radius * 0.75, so the point it is thrown FROM depends on
	 *   where it is thrown TO. Solving from the centre, or from a muzzle placed along
	 *   an aim that is about to change, solves for a shot nobody takes. So the origin
	 *   is recomputed each pass along with everything else.
	 * - A laser and a DDRace shotgun leave the CENTRE, not the muzzle. Two lines in
	 *   FireWeapon, and applying the offset to them was a small permanent error in
	 *   the one weapon that is otherwise exact.
	 * - The flight is checked against the map along the curve it really takes, not
	 *   along the straight line to the target. That is what lets a grenade be lobbed
	 *   over a wall, and it is why the arc that is picked is the shortest one that is
	 *   actually clear rather than simply the shortest one.
	 *
	 * Returns false when there is no shot at all: out of range, or every arc walks
	 * into the map.
	 */
	bool Solve(int ClientId, int Target, int Aiming, vec2 Pos, float Radius, vec2 *pDir, vec2 Aim, float Cosine) const;

	/**
	 * An aim that reaches somebody behind a wall by bouncing a laser off it.
	 *
	 * Only for the beams - a laser, and a DDRace shotgun, which is a laser. The
	 * straight shot to the target is blocked (that is the whole reason to be here), so
	 * the aim is swept the whole way round and each candidate laser is traced bounce by
	 * bounce exactly the way the beam itself bounces - reflected off the free point
	 * before each wall, the engine's own MovePoint deciding the angle. The first ray
	 * whose path passes within a body of the target is a shot, and the one that gets
	 * there in the fewest bounces wins, because a shorter trick is a surer one.
	 *
	 * Searched rather than solved because the walls are not analytic: a closed form for
	 * "which angle bounces to here" exists for one flat mirror and for nothing a real
	 * map is made of. The sweep is a once-per-tick cost paid for the one target that is
	 * held, not per candidate, so it sits where the arc solve already does.
	 *
	 * Elite: the body is compiled out below that tier and this returns false, so a Free
	 * or Plus binary cannot bounce however its config reads. Returns false when no
	 * bounce lands.
	 */
	bool BounceAim(vec2 From, vec2 Target, float Radius, float Reach, vec2 *pDir, int ClientId, int TargetId) const;
};

#endif
