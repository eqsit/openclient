// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_THREAT_H
#define GAME_CLIENT_NULL_THREAT_H

#include <base/vmath.h>

#include <engine/shared/protocol.h>

class CCollision;
class CGameClient;

/**
 * Answers one question, for anywhere on the map: how suddenly could somebody kill
 * us if we stood there.
 *
 * It exists because of a gap that only opens once a component starts CHOOSING
 * where to stand. God mode is a good answer to "is the input I am sending about to
 * kill me" and it is the only safety this client has - but it is a reaction, and a
 * reaction needs ticks. Its whole design says so out loud: it watches the held
 * input forward and steps in when trouble comes inside a threshold of about
 * fifteen ticks, because acting on the far end of the window would mean fighting
 * the player constantly.
 *
 * Fifteen ticks is a lot of room against a tile, which does not move. It is no
 * room at all against a person, who picks the moment. Somebody at arm's length
 * fires and the shell lands on the next tick; somebody a rope's length away drags
 * and the freeze is two tiles along that rope. Between the decision and the
 * consequence there is no tick to think in, so there is nothing for a reaction to
 * do - and standing there was a CHOICE that could simply have been made
 * differently.
 *
 * So this is not a second safety net and must never become one. It is a way of
 * comparing places, consulted before going anywhere, and everything it says is
 * relative: the worst spot around somebody still loses to the second worst. That
 * is deliberate and it is the whole guard against the failure this kind of
 * lookahead usually has - a bot that decides everywhere is dangerous and stops
 * playing. Pressing somebody is meant to be dangerous. Being killed in one move
 * without having seen it coming is a different thing.
 *
 * The model is one shape used three times, and the shape is the honest part:
 *
 *   a direction they can push us, and how much room there is before that
 *   direction ends in freeze, and how long we have before they can do it.
 *
 * A hammer throws us out and up from where they stand. A blast throws us away
 * from where it lands. A rope drags us towards them. All three are one impulse
 * with a direction, and all three are harmless in open ground and lethal beside
 * the wrong tile - which is why the tile is measured ALONG the push rather than
 * as a circle around us. An undirected "is there freeze near me" fires on every
 * DDRace map ever made; god mode already learned that lesson for the blast and it
 * is the same lesson here.
 */
class CNullThreat
{
public:
	/**
	 * Reads who is around and what they are carrying, once a tick.
	 *
	 * Who counts is a fact about now and does not change while the candidates are
	 * being compared, so it is settled once instead of per spot. Where they are is
	 * also read once: nothing here plays the world forward, because the thing being
	 * compared is a set of places we could be on roughly the same tick.
	 *
	 * `Engaged` is the one we are fighting, or -1. It is not a bigger weight, it is
	 * a different assumption: what a stranger will do is unknowable and assuming
	 * they charge makes every future fatal, but somebody we are in a fight with
	 * closing the distance is not a guess about intent - it is the fight.
	 *
	 * `Window` is how much warning is worth having and comes straight from the one
	 * number god mode reacts on: anything it can see that far out, it handles, and
	 * pricing it here as well would be paying twice for the same danger. `Throw` is
	 * how far one of their impulses is taken to be able to move us.
	 */
	void Survey(CGameClient *pClient, const CCollision *pCollision, int SelfId, int Engaged,
		float Range, int Window, float Throw, bool AccountLatency = false, int UncertaintyTicks = 0);

	/** How many could reach us at all, for the readout. */
	int Count() const { return m_Num; }

	/** Number of active non-frozen threats within Range of Where (1vN awareness). */
	int NearbyCount(vec2 Where, float Range) const;

	/**
	 * Crossfire / pinch danger (0 to 1) at Where: high when 2+ active threats sit
	 * on opposing sides within Range so stepping there invites simultaneous attacks.
	 */
	float PinchExposure(vec2 Where, float Range = 440.0f) const;

	/**
	 * How exposed a spot is to being killed by somebody's very next move, 0 to 1.
	 *
	 * One means somebody can act this tick and there is no room between the push
	 * and the freeze. Zero means either nobody can reach it in time or nothing they
	 * could do to us there ends anywhere that hurts.
	 *
	 * Second and third attackers count half. That is not a fudge: two people who
	 * can each half kill you are worse than one, and worse than either, but they
	 * are not twice as bad - only one impulse at a time is what actually moves you,
	 * and the rest is that there is nowhere to go afterwards.
	 */
	float Exposure(vec2 Where) const;

	/** Whether a tile ends things: freeze of either kind, or a kill tile. */
	static bool Deadly(const CCollision *pCollision, vec2 At);

	/**
	 * How far from a point a push can travel before it runs into something that
	 * ends the trip, along one direction.
	 *
	 * A wall counts as safety rather than danger and that is not a subtlety: a
	 * shove puts you AGAINST a wall, not through it, so whatever is behind one is
	 * not on the far side of anything.
	 */
	float Room(vec2 From, vec2 Dir, float Max) const;

private:
	enum
	{
		/**
		 * The furthest ahead anybody is followed, in ticks.
		 *
		 * A cap on the window rather than a choice about it. Past the point where god
		 * mode reacts on its own there is nothing here to add, and the window is what
		 * decides the size of the walk below - so it has to have a size.
		 */
		LOOKAHEAD = 24,
	};

	/** One person, as they stand right now, and where their own momentum takes them. */
	class CFoe
	{
	public:
		int m_Id = -1;
		int m_Window = 0;
		float m_Throw = 0;
		vec2 m_Pos = vec2(0.0f, 0.0f);
		vec2 m_Vel = vec2(0.0f, 0.0f);
		float m_Reach = 0.0f;
		bool m_Hammer = false;
		bool m_Grenade = false;
		bool m_Shotgun = false;
		bool m_Holding = false;
		bool m_Engaged = false;
		bool m_HookBusy = false;
		bool m_LowPing = false;

		/**
		 * Where they will be on each of the next few ticks if nothing changes.
		 *
		 * Walked once per person per tick rather than once per candidate spot, and
		 * that is not tidiness, it is the difference between this being affordable
		 * and not. Where somebody drifts to is a fact about them; it does not depend
		 * on which corner we are thinking of standing in - but it costs a line trace
		 * per tick to work out, and there are three dozen corners.
		 */
		vec2 m_aWalk[LOOKAHEAD];
		int m_Walked = 0;
	};

	CFoe m_aFoes[MAX_CLIENTS];
	int m_Num = 0;

	const CCollision *m_pCollision = nullptr;
	float m_Range = 0.0f;
	int m_Window = 15;
	float m_Throw = 170.0f;
	float m_HookLength = 380.0f;
	float m_Gravity = 0.5f;
	float m_SelfRadius = 28.0f;

	/**
	 * How many ticks before they could be within Reach of a spot, or -1.
	 *
	 * Their motion is walked forward rather than extrapolated in a line, for the
	 * reasons this client has already written down twice: a tee jumping at you
	 * travels an arc, and a wall is the one thing that makes an approach not an
	 * approach. What a player controls is carried on, what they do not is
	 * simulated.
	 *
	 * And then, only for somebody we are actually fighting, the walk they have not
	 * started yet is allowed for at walking pace. For anybody else it is not, and
	 * the asymmetry is the point.
	 */
	int Closes(const CFoe &Foe, vec2 Where, float Reach, int Window, vec2 *pAt) const;

	float Hammer(const CFoe &Foe, vec2 Where, int Window, float Throw) const;
	float Rocket(const CFoe &Foe, vec2 Where, int Window, float Throw) const;
	float Hook(const CFoe &Foe, vec2 Where, int Window, float Throw) const;
	float Shotgun(const CFoe &Foe, vec2 Where, int Window, float Throw) const;
	float m_LaserReach = 800.0f;
	bool m_IsDDRace = false;
};

#endif
