// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_AUTOPSY_H
#define GAME_CLIENT_NULL_AUTOPSY_H

#include <base/vmath.h>

#include <engine/console.h>
#include <engine/shared/protocol.h>

#include <generated/protocol.h>

#include <game/client/component.h>

/**
 * Writes down what a fight looked like at the moment it ended, for reading later.
 *
 * God mode already keeps a black box, and this is not it. That one records a
 * SURVIVAL decision - thresholds, cuts, deferrals, what the search found - and it
 * answers "why did the machine that keeps me alive let this happen". This one
 * records a FIGHT, and it answers a completely different question: what were the
 * two tees doing, where was everything, and what actually killed somebody.
 *
 * They are kept apart because merging them would ruin both. A hundred ticks of
 * survival thresholds is exactly the wrong amount of detail for reading a duel -
 * the useful part of a duel is half a second either side of one event, and the
 * useful part is not thresholds, it is geometry. And the survival record has to
 * stay cheap enough to run always; this one is off by default and only worth
 * turning on while the killer is being worked on.
 *
 * ---------------------------------------------------------------------------
 *
 * The format is chosen for one reader in particular, and it is worth being blunt
 * about the reason: the thing that reads this is a language model, and the failure
 * mode of a language model reading a log is not that it cannot see the numbers,
 * it is that it invents the ones that are missing and it misreads the ones whose
 * meaning was left implicit. So every choice below is aimed at that:
 *
 * - Conventions are stated in every report, not once in a manual. y grows
 *   DOWNWARD in this engine, which is the single most reliable way to have a
 *   whole analysis come out upside down.
 * - Units are on the field, not in the reader's head.
 * - Absent is written as a word. A blank column is an invitation to fill it in.
 * - The picture and the numbers are both given. The map makes the situation
 *   readable at a glance; the coordinate table underneath it is what stops the
 *   reader counting characters and getting it wrong.
 * - Findings are separated from evidence, and the evidence is what was measured.
 *   A verdict with its reasoning attached can be argued with; a verdict on its
 *   own can only be believed or not.
 */
class CNullAutopsy : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void OnRender() override;
	void OnConsoleInit() override;

	/**
	 * The finished input, taken on its way out.
	 *
	 * A copy and nothing else, for the reason every other component on this path
	 * says so: CClient::SendInput timestamps an input before asking the game for it
	 * and transmits it afterwards, so work done here makes the packet late while the
	 * recorded timestamp claims otherwise, and the server reads the difference as
	 * latency.
	 *
	 * It has to be taken here rather than read back later because the bottom of
	 * SnapInput restores the PLAYER'S keys into those fields once the packet has
	 * been built. Read afterwards, every recording of a bot fight would show an idle
	 * keyboard - which is the same bug that once made god mode watch nothing at all.
	 */
	void Sent(const CNetObj_PlayerInput &Input, int Dummy, bool SurvivalWrote, bool SurvivalFired);

private:
	enum
	{
		/**
		 * How many ticks are kept, and it is short on purpose.
		 *
		 * Sixty-four ticks also retain entry into a trap and the first rescue.
		 * Thirty-two could contain only a doomed fall after a grenade bought time,
		 * hiding the last position where a different route was still possible.
		 * Sampling remains one fixed-size frame per tick; only retained history
		 * and the report written after an event grow.
		 */
		WINDOW = 64,

		/** How many other tees are followed. Beyond this it is not a duel. */
		FOES = 4,

		/** How many shells in the air are followed. */
		SHOTS = 6,

		/** The picture, in tiles. Odd both ways so there is a centre to stand on. */
		MAP_W = 45,
		MAP_H = 23,
	};

	/** One other tee, as they stood on one tick. */
	class CFoeFrame
	{
	public:
		int m_Id = -1;
		vec2 m_Pos = vec2(0.0f, 0.0f);
		vec2 m_Vel = vec2(0.0f, 0.0f);
		int m_Weapon = -1;
		int m_Freeze = 0;
		bool m_Deep = false;
		int m_HookState = 0;
		int m_Hooked = -1;
		vec2 m_HookPos = vec2(0.0f, 0.0f);
		float m_Gap = 0.0f;
	};

	/** One shell in the air, as it stood on one tick. */
	class CShotFrame
	{
	public:
		int m_Id = -1;
		vec2 m_Pos = vec2(0.0f, 0.0f);
		int m_Owner = -1;
		int m_Weapon = -1;
	};

	/** Everything worth knowing about one tick. */
	class CFrame
	{
	public:
		int m_Tick = 0;
		bool m_Alive = false;

		vec2 m_Pos = vec2(0.0f, 0.0f);
		vec2 m_Vel = vec2(0.0f, 0.0f);
		bool m_Grounded = false;
		int m_Freeze = 0;
		bool m_Deep = false;
		int m_Weapon = -1;
		int m_Reload = 0;
		int m_HookState = 0;
		int m_Hooked = -1;
		vec2 m_HookPos = vec2(0.0f, 0.0f);

		/** What actually went to the server on this tick, if anything did. */
		CNetObj_PlayerInput m_Sent = {};
		bool m_HasSent = false;
		bool m_SurvivalWrote = false;
		bool m_SurvivalFired = false;
		int m_FireDelta = 0;

		/** What the killer decided, and what the survival machine did about it. */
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
		bool m_HandsOff = false;
		bool m_HandsOffRoute = false;
		bool m_HandsOffSafe = false;
		vec2 m_HandsOffWaypoint = {};
		CNetObj_PlayerInput m_HandsOffInput = {};

		bool m_GodWatching = false;
		bool m_GodEngaged = false;
		bool m_GodLetGo = false;
		bool m_GodDoomed = false;
		int m_GodStandby = 0;
		int m_GodReason = 0;
		int m_GodReact = 0;
		int m_GodWatchTicks = 0;
		int m_GodVeto = 0;
		int m_Jumped = -1;
		int m_HammerIn = -1;
		int m_RocketIn = -1;

		int m_NumFoes = 0;
		CFoeFrame m_aFoes[FOES];
		int m_NumShots = 0;
		CShotFrame m_aShots[SHOTS];
	};

	CFrame m_aRing[WINDOW];
	int m_Head = 0;
	int m_Count = 0;
	int m_SampleTick = -1;

	/** The finished input, parked by Sent() for the next sample to pick up. */
	CNetObj_PlayerInput m_Latest = {};
	bool m_HasLatest = false;
	bool m_LatestSurvivalWrote = false;
	bool m_LatestSurvivalFired = false;
	bool m_LatestHandsOff = false;
	bool m_LatestHandsOffRoute = false;
	bool m_LatestHandsOffSafe = false;
	vec2 m_LatestHandsOffWaypoint = {};
	CNetObj_PlayerInput m_LatestHandsOffInput = {};
	int m_LastFireCounter = 0;

	/** What the tee was last tick, so the moment it stops being that can be caught. */
	bool m_WasAlive = false;
	bool m_WasFrozen = false;
	int m_aWasFrozenFoe[MAX_CLIENTS] = {};
	bool m_aWasAliveFoe[MAX_CLIENTS] = {};
	int m_LastReportTick = -1000;
	int m_Reports = 0;

	/** Why a report was written. */
	enum EEvent
	{
		EVENT_FROZE = 0,
		EVENT_DEEP,
		EVENT_DIED,
		EVENT_KILL,
	};

	/** What the evidence says did it. */
	enum ECause
	{
		CAUSE_UNKNOWN = 0,
		CAUSE_GRENADE,
		CAUSE_HAMMER,
		CAUSE_HOOK,
		CAUSE_CROWDED,
		CAUSE_SELF,
	};

	// Which local tee this autopsy watches, and where it writes. The steered instance
	// records the tee you drive off m_GodMode/m_NullSerial into null_autopsy.txt; the
	// m_IsForDummy instance records the other tee off m_GodModeDummy/m_NullSerialDummy
	// into null_autopsy_dummy.txt, so the dummy's deaths get the same measured cause and
	// map rather than only the raw trace.
	int Slot() const;
	const char *ReportFile() const;
	int SerialTarget() const;

	void Sample();
	void Write(EEvent Event, int Subject, int Opponent);

	/** The frame N ticks before the end, or nullptr. Index 0 is the last one. */
	const CFrame *Back(int Ago) const;

	/**
	 * Works out what killed somebody, from what was measured rather than from what
	 * it looked like.
	 *
	 * Ordered by how little room each answer leaves for the others. A shell that
	 * went off next to somebody explains a step in their velocity completely; a
	 * swing explains one only if somebody was close enough to swing; a rope explains
	 * a drift with no step in it at all. Falling in on your own explains everything
	 * left over, and saying so plainly is worth more than a confident guess.
	 */
	ECause Diagnose(int Subject, int *pBy) const;

	/** Draws the tiles and the tees into a block of characters. */
	void Picture(vec2 Centre, int Subject, int Opponent, char *pOut, int Size) const;

	static void ConClear(IConsole::IResult *pResult, void *pUserData);
	static void ConNow(IConsole::IResult *pResult, void *pUserData);
};

#endif
