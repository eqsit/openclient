// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_SIM_H
#define GAME_CLIENT_NULL_SIM_H

#include <base/vmath.h>

#include <generated/protocol.h>

#include <game/client/prediction/gameworld.h>

#include <array>
#include <memory>
#include <vector>

class CCharacter;
class CCollision;
class CGameClient;
class CProjectile;

// Lifetime is one active input. All searches join before the next stage,
// so a lane can reuse its clean collision journal, never another lane's writes.
class CNullInputSimulation
{
	std::unique_ptr<CGameWorld> m_pSeed;
	std::array<std::unique_ptr<CCollision>, 6> m_apMaps;
	const CGameWorld *m_pSource = nullptr;

public:
	CNullInputSimulation();
	~CNullInputSimulation();
	CGameWorld &Prepare(CGameWorld &Source);
	CCollision &Map(int Lane);
};

/**
 * The input the player is holding right now for the given connection.
 *
 * m_Direction is only folded into CControls::m_aInputData when the input is
 * actually sent, so it is rebuilt here from the live key state. Without that a
 * simulation would lag a tick behind the keys.
 */
CNetObj_PlayerInput NullHeldInput(CGameClient *pClient, int Dummy);

/**
 * Runs DDNet's own prediction forward on a private copy of the predicted world.
 *
 * This is not an approximation of the physics, it *is* the physics: the copy
 * contains the real entities and is advanced with the real CCharacter tick, so
 * tiles, tune zones, freeze, hook, weapons and collisions with other tees behave
 * exactly the way they will when the ticks actually happen.
 *
 * Three worlds are kept so a search can branch without re-copying from the
 * client every time:
 *
 *   Snapshot()   take a pristine copy of the live predicted world
 *   Rewind()     go back to that copy
 *   Step()       advance one tick
 *   Checkpoint() remember where we are now
 *   Restore()    go back to the checkpoint, to try a different continuation
 */
class CNullSim
{
	friend struct CNullSimTestAccess;
public:
	enum
	{
		// Supports chained plan search and up to 5 parallel beam branches in ExploreTravel.
		NUM_CHECKPOINTS = 5,
	};

	bool Snapshot(CGameClient *pClient, int ClientId);

	/**
	 * Makes weapons actually fire in the sandbox: forces weapon prediction on (the live world
	 * may have it off, which silently makes FireWeapon a no-op) and tops up endless ammo on the
	 * weapons the tee owns. With GiveAll it also hands over every weapon. Applied to the pristine
	 * snapshot so it survives every rewind. For the TAS editor only - god mode's sim is untouched.
	 */
	void EnableSandboxWeapons(bool GiveAll);
	// Validate a real rescue shot even with visual weapon prediction disabled.
	// Unlike TAS preparation, retain live velocity, ammo, weapons and input state.
	void EnableWeaponPrediction() { m_Base.m_WorldConfig.m_PredictWeapons = true; }
	// Caller owns this stable list for the sandbox lifetime; live Avoid snapshots are unaffected.
	void UseSandboxTuning(CTuningParams *pTunings);
	void SetSandboxStart(vec2 Position);
	// Places the working character (m_Work only — leaves m_Base untouched) at a candidate
	// launch-basin probe state and saves it into CheckpointSlot for fast parallel probing.
	bool PrepareProbeAt(vec2 Position, vec2 Velocity, bool GroundedSnap, int CheckpointSlot);
	// ML only: retain map mechanisms, discard other tees and transient combat entities.
	void IsolateSandbox();

	/**
	 * Seeds this simulation from another's pristine snapshot, so a parallel search can
	 * give each worker an independent copy of the same starting world.
	 *
	 * Copies the source's base world (detached, so ticking this copy can never write
	 * back into the source) together with everything a rollout reads while it scores -
	 * the client id, the collision, the adversary level and the hammer/rocket threat
	 * lists - so a worker reaches byte-for-byte the same verdicts the caller would. Run
	 * on the main thread, before the workers start, one worker at a time: it briefly
	 * touches the source's links while copying, which is safe in sequence and not in
	 * parallel.
	 */
	void SeedFrom(CNullSim &Src);

	/**
	 * Throws away everything further than Radius from our character, permanently,
	 * from the snapshot onwards.
	 *
	 * A search rewinds the world once per rollout, and a rewind copies every
	 * entity, so on a busy map the copying costs more than the physics does.
	 * Anything far enough away cannot reach us within the lookahead, so dropping
	 * it changes nothing and buys a lot of rollouts. A radius of 0 leaves only
	 * our own tee and the map.
	 *
	 * Shots get their own, larger radius. The reasoning behind the general one is
	 * that distance is time - a tee that far away cannot arrive inside the
	 * lookahead - and a grenade breaks that: it covers the same ground several
	 * times faster. There are also only ever a handful of them, so the copy stays
	 * cheap. A weapon radius of 0 drops them like everything else.
	 *
	 * Other tees get a third, and the argument for it is the one already made for
	 * shots, only stronger. The general radius is a statement about time: nothing
	 * that far away can reach us inside the lookahead. A tee is not a static
	 * distance away - it walks, it gets dragged, it gets flung - and on top of
	 * wherever it gets to it carries a hook that reaches another three hundred and
	 * eighty units. Over forty ticks that adds up to well past the general radius,
	 * so a player who is about to take hold of us is dropped from the world right
	 * up until the tick they do it. From inside, that is a threat which does not
	 * exist and then is already on you.
	 *
	 * And whatever the radius says, a tee with its hook in us is never dropped.
	 * That is not a judgement about reach, it is a fact about the present: it is
	 * holding us right now, and a simulation of the next second that leaves it out
	 * is a simulation of a different game.
	 */
	void Prune(float Radius, float WeaponRadius, float PlayerRadius, int PreservePlayer = -1);

	void Rewind();

	/**
	 * Makes wherever the working world has got to the place Rewind() returns to.
	 *
	 * A search rewinds before every rollout, so all of them start from the same
	 * state - the snapshot. That is the right start for asking "what should I do
	 * now", and the wrong one for asking "what could I still do if I let this tick
	 * go by", which has to be answered from a tick further on. Rebasing moves the
	 * floor rather than teaching every rollout to skip a tick.
	 *
	 * The original snapshot is gone afterwards. Getting it back means taking
	 * another one from the client, which is a world copy - so this is for the
	 * question that is worth one.
	 */
	void Rebase();

	void Checkpoint(int Slot, bool RestartClock = false);
	void Restore(int Slot);
	// Preparation only: CopyWorld temporarily touches the source's copy links.
	void RestoreFrom(CNullSim &Source, int Slot);
	// Import a stored branch directly; Restore(Slot) activates it later.
	// Distribution happens serially before parallel evaluation, like RestoreFrom.
	void ImportCheckpoint(CNullSim &Source, int Slot);
	// Save/load a checkpoint slot to an external world buffer so ExploreTravel
	// advances incrementally from the previous depth instead of replaying from tick 0.
	void CopyCheckpointOut(int Slot, CGameWorld *pDst, int *pTicks);
	void LoadWorkingWorld(CGameWorld *pSrc, int Ticks);
	void Clear();

	/**
	 * Advances a single tick with the given input applied to our character.
	 * Returns false once our character no longer exists.
	 */
	bool Step(const CNetObj_PlayerInput *pInput);

	enum
	{
		/** Nobody is driven. Somebody's grip is released the moment the rollout starts. */
		ADVERSARY_NONE = 0,

		/**
		 * Only the ones who have already committed - a hook attached to us, or one
		 * in flight.
		 *
		 * This is the honest line, and it is the one this file already drew for
		 * weapons before drawing it wrong for hooks. A shot in the air is a fact and
		 * is dodged; "he might shoot" is not added, because an opponent who might
		 * shoot at any moment makes every future fatal and a controller that
		 * believes it accepts nothing.
		 *
		 * Hook and hammer got the opposite treatment - every tee in range was driven
		 * at us in every rollout, which is the same fallacy with a different weapon.
		 * The cost is exact and was reported from the seat: with somebody near, the
		 * protective moves that work when alone stop working. They stop working
		 * because the attacker gets us in ALL of them, so nothing survives, the
		 * search falls through to its bottom tier - which is allowed to ignore the
		 * player's keys - and answers a quiet moment with a cut rope or a grenade.
		 *
		 * A grip already on us is a different thing entirely. It is not a guess
		 * about intent, it is happening; and it has to be driven, because a
		 * character whose hook key is not held lets go on the rollout's first tick,
		 * which would simulate a drag that politely stops.
		 */
		ADVERSARY_COMMITTED = 1,

		/** Everyone in range, driven at us. The envelope, and what it costs. */
		ADVERSARY_ALL = 2,
	};

	/**
	 * How much of what other tees could do is assumed.
	 *
	 * What another player will do is not knowable, and no amount of computation
	 * will make it so. What they *can* do is exactly knowable - hook range, drag
	 * strength and collision force are fixed numbers in the tuning - so the
	 * temptation is to assume the worst inside that envelope and check every plan
	 * against it. The temptation is wrong, and the reason is written in this file
	 * already: an opponent assumed to be attacking is an opponent attacking in
	 * every candidate, which makes every candidate fatal. Nothing then survives,
	 * and a search with no survivors is a search with nothing to choose between.
	 */
	void SetAdversarial(int Level) { m_Adversarial = Level; }
	void SetAdversaryReleaseOnHammer(bool Enabled) { m_AdversaryReleaseOnHammer = Enabled; }
	void RejectFreezeContact(bool Enabled) { m_RejectFreezeContact = Enabled; }
	bool HasOthers();

	/**
	 * Whether any other tee survives the prune, i.e. whether the simulation can
	 * model an attacker at all.
	 */
	bool HasOthersPruned();

	/** How many of them, for the recording. */
	int NumOthersPruned();

	/** How much of them is being assumed, for the recording. */
	int Adversarial() const { return m_Adversarial; }

	// Who counts as able to hammer us.
	enum
	{
		/** Nobody. */
		HAMMER_NONE = -1,
		/** Only somebody whose hook is in us. */
		HAMMER_HOLDING = 0,
		/** Anybody near enough, with a hammer in hand. */
		HAMMER_ANYONE = 1,
	};

	/**
	 * Works out who could hammer us, once, from the world as it stands.
	 *
	 * Who is a threat is a fact about now - whose rope is in us, what is in whose
	 * hand - and it does not change inside a lookahead. Where they are does, and is
	 * read from the rollout every tick. Keeping the two apart is what makes this
	 * affordable: the list is almost always empty or one long, so a per-tick check
	 * is a couple of array lookups rather than a sweep over every client.
	 */
	void SetHammerThreats(int Mode);

	/**
	 * Tell the threat scans which clients are idle.
	 *
	 * A tee that has held still for seconds throws and swings at nobody, so the two scans
	 * below leave it out - except one whose rope is already in us, which is a live hold
	 * whatever its idle timer says and stays counted. Filled once a tick by god mode from
	 * CNullAfk; a client not marked here is treated exactly as before, so with nothing set
	 * this changes nothing.
	 */
	void SetAfk(int ClientId, bool Afk)
	{
		if(ClientId >= 0 && ClientId < MAX_CLIENTS)
			m_aAfk[ClientId] = Afk;
	}
	void ClearAfk()
	{
		for(bool &Afk : m_aAfk)
			Afk = false;
	}

	int NumHammerThreats() const { return m_NumHammerThreats; }
	int HammerThreat(int Index) const { return m_aHammerThreats[Index]; }

	/**
	 * How far a hammer actually reaches, centre to centre, taken from the engine.
	 *
	 * CCharacter::FireWeapon swings from a point three quarters of a radius ahead
	 * and looks for anything within half a radius of it, and CGameWorld::FindEntities
	 * counts the target's own radius on top. So it is 1.25 of the attacker's radius
	 * plus ours - about sixty-three units - and not a number anybody picked.
	 */
	float HammerReach() const { return m_HammerReach; }

	/** The reach of one particular threat, for drawing it where it really is. */
	float ThreatReach(int Index) const { return m_aThreatReach[Index]; }

	// Who counts as able to blow us up at arm's length, for "avoid rockets".
	enum
	{
		/** Nobody. */
		AVOIDROCKET_NONE = -1,
		/** Only somebody whose hook is in us, and holding a rocket. */
		AVOIDROCKET_HOLDING = 0,
		/** Anybody near enough with a rocket in hand. */
		AVOIDROCKET_ANYONE = 1,
	};

	/**
	 * The rocket twin of SetHammerThreats: works out who is holding a rocket right
	 * now, so their contact circle can be avoided the same way a hammer swing is.
	 *
	 * Same shape as the hammer scan and affordable for the same reason - who is a
	 * threat is a fact about now (a grenade in hand, whose rope is in us) settled
	 * once, and only where they are is read per tick. Unlike a hammer, a grenade
	 * needs no rope to be aimed, so a rocket in hand is required of every threat and
	 * mode 0 merely narrows that to whoever also has their hook in us. This does not
	 * model where a shell would land; that is SetRocketThreats, a different list and
	 * a different manoeuvre.
	 */
	void SetAvoidRocketThreats(int Mode);

	int NumAvoidRocketThreats() const { return m_NumAvoidRocketThreats; }
	int AvoidRocketThreat(int Index) const { return m_aAvoidRocketThreats[Index]; }

	/** The largest rocket-holder reach on the field, for the readout. */
	float AvoidRocketReach() const { return m_AvoidRocketReach; }

	/** One rocket holder's own reach, for drawing it where it really is. */
	float AvoidRocketThreatReach(int Index) const { return m_aAvoidRocketReach[Index]; }

	/**
	 * Whether our tee is standing inside one of those rocket-holder reaches, right
	 * now in the rollout. A place and not an event, exactly like InHammerReach.
	 */
	bool InAvoidRocketReach();

	/**
	 * Who is close enough to blow us up, which is a different list from the one
	 * above and had to become one.
	 *
	 * A blast and a swing look like the same problem - both instant, both answered
	 * by not being there - and reading them through one setting was wrong in two
	 * separate ways. First, that setting's default is "only somebody whose rope is
	 * in me", which is exactly right for a hammer because the rope is how a swing
	 * gets lined up, and simply false for a grenade: nobody needs a rope to throw
	 * one. Second, the answers differ. Getting out of a swing means getting out of
	 * a circle; getting out of a blast means getting ABOVE it, because an explosion
	 * throws you along the line from its centre and only one direction of that is
	 * somewhere you would want to go.
	 *
	 * So this list exists on its own, needs no hook, and is used by a manoeuvre of
	 * its own.
	 */
	void SetRocketThreats(float Range, float Near, int Lookahead);

	int NumRocketThreats() const { return m_NumRocketThreats; }

	/** How far away they are still close enough to be worth watching. */
	float RocketReach() const { return m_RocketReach; }

	/**
	 * Whether the tee is standing in the one situation a blast actually kills in:
	 * close to freeze, with somebody who can shove it close by.
	 *
	 * A pair, and neither half alone. A blast in the open is a shove and costs a few
	 * tiles of position; freeze on its own is ground this tee stands beside all game.
	 * It is the conjunction that is lethal, and it is worth answering because exactly
	 * one of the two halves is ours to remove - so the answer is to step away from
	 * the edge rather than to flee a person.
	 *
	 * Nothing here models the shot. There is no point: somebody at arm's length fires
	 * and the shell arrives on the next tick, so the only place this can be answered
	 * is before, and before is about geometry rather than about intent.
	 */
	bool RocketExposed(float Throw, float SpreadDegrees);

	/**
	 * How many ticks until somebody with a grenade closes to arm's length, walked
	 * forward from where they are and how fast they are going, or -1.
	 *
	 * The half a rollout cannot supply. Playing the world forward carries other tees
	 * on their own momentum, which is honest, but somebody running at you is being
	 * driven rather than coasting - friction stops them inside a few ticks in the
	 * rollout while in the real game they keep coming. So the lookahead watches an
	 * attacker slow down and stop, and the margin never counts down.
	 *
	 * Integrated rather than extrapolated in a line, and the split in how is the
	 * honest part: what a player CONTROLS is assumed to continue and what they do not
	 * is simulated. Horizontal speed is a choice, so it is carried unchanged; gravity
	 * is not, so it is applied; and it stops at the first wall, because a wall is the
	 * one thing that makes an approach not an approach.
	 */
	int TicksToRocketContact(int Max);

	/** Where the closest of them is, for a hammer to be aimed at. */
	int NearestCommittedRocketThreat(vec2 *pAt);

	/**
	 * Whether our tee is standing inside one of those reaches, right now in the
	 * rollout.
	 *
	 * Deliberately a place and not an event. Modelling the swing itself would be
	 * assuming the attack, and this file has now paid for that mistake twice: an
	 * opponent assumed to be attacking is one attacking in every candidate, so
	 * nothing survives and the search has nothing left to choose between. A region
	 * that is expensive to stand in is the same information without the failure -
	 * it is exactly how freeze is handled, and for exactly the same reason.
	 */
	bool InHammerReach();

	/**
	 * Whether there is freeze within this distance of the tee, right now in the
	 * rollout.
	 *
	 * Being in freeze and being about to be in freeze are different facts, and only
	 * the jobs with an alternative are held to the second one. A rescue has to be
	 * allowed close: on a map made of freeze, refusing to go near it is refusing to
	 * save anybody. Holding your ground against a shove has the option of simply not
	 * being done, so it can be asked for room.
	 */
	bool NearFreeze(float Clearance) const;

	/** Whether another tee currently has its hook attached to us. */
	bool IsHookedByOther();

	/**
	 * Where the tee hooking us is, if any. The same scan as IsHookedByOther, but it also
	 * hands back the puller's position (and, optionally, their client id) so a counter can
	 * place itself relative to them and tell one hold from the next. Reads the working
	 * world, so it is the hooker as things stand.
	 */
	bool HookerPos(vec2 *pOut, int *pId = nullptr);

	/**
	 * Whether our own hook is currently stuck in another tee.
	 *
	 * Asked of the state a plan ends in. Hooking a player is not the same kind of
	 * anchor as hooking a wall - it moves, it pulls back, and it hands whoever is
	 * on the other end our momentum - so it is priced rather than chosen freely.
	 */
	bool IsHookedIntoOther() const;

	/**
	 * Position of the nearest other tee, if there is one within Radius.
	 *
	 * Used to aim a hammer. Whether the swing connects is decided by the physics
	 * when the move is played out, not here; this only says where to point.
	 */
	bool NearestOther(float Radius, vec2 *pPos);

	/**
	 * A shot in the air, as it stands in the working world.
	 *
	 * The id is the entity's, so the same shell can be followed from one tick of a
	 * rollout to the next and its flight drawn as one line rather than a cloud of
	 * unrelated dots.
	 */
	class CShot
	{
	public:
		int m_Id = -1;
		vec2 m_Pos = vec2(0.0f, 0.0f);
		/** The way it is travelling right now, for pointing the sprite and its trail. */
		vec2 m_Vel = vec2(0.0f, 0.0f);
		bool m_Ours = false;
		/** Which weapon threw it, so a drawing can be told which ones to show. */
		int m_Weapon = -1;
		/** The shell's REMAINING flight, sampled off its own parabola and stopped at the first
		 *  wall - the true path it will fly, not a fresh arc re-launched from here. Filled only
		 *  when Shots() is asked for it. */
		std::vector<vec2> m_vPath;
	};

	/**
	 * Every shell in the working world, for following one through a rollout. SubTick (0..1)
	 * samples the flight partway between the previous tick and this one, so a slow-motion
	 * drawing can interpolate the shots the same way it interpolates the tee; 1.0 is this
	 * tick exactly, which is what the rollout scoring wants.
	 */
	void Shots(std::vector<CShot> *pvOut, float SubTick = 1.0f, bool WithPath = false);

	/** Every laser beam alive in the working world, for drawing the editor's own shots. */
	void Lasers(std::vector<class CLaserData> *pvOut);

	/** Every pickup (map weapon/heart/armour) in the working world, so the editor can show them. */
	void Pickups(std::vector<CNetObj_Pickup> *pvOut);

	/**
	 * Whether one of the shells in the air is ours.
	 *
	 * Being thrown by our own grenade is not being knocked back, it is the plan
	 * working. Anti-knockback has to be able to tell those apart or it spends its
	 * time undoing the one manoeuvre that was deliberate, and the difference is not
	 * a guess: the projectile carries its owner.
	 */
	bool HasOwnProjectile();

	/**
	 * Whether any shot is in the air near us.
	 *
	 * A fact about the snapshot, not a forecast: these entities exist right now.
	 * It is used to decide that the situation deserves the wider search, never to
	 * decide what the shot will do - that is what simulating it is for.
	 */
	bool HasWeaponEntities();
	static bool HasExternalWeapon(CGameWorld &World, int Local);
	bool HasExternalWeapon() { return HasExternalWeapon(m_Base, m_ClientId); }
	bool HasProjectile(CProjectile *pShot);

	/**
	 * True when the world holds nothing but our own tee.
	 *
	 * Only says there is nobody to model as an attacker. It used to mean more:
	 * every rollout in a world like this was advanced with the fire counter
	 * forced to zero, on the grounds that a projectile is an entity and a world
	 * of one entity can be copied for almost nothing. The cheap copy that was
	 * supposed to pay for that was never written, so the whole arrangement
	 * bought nothing and cost the truth - and it cost it in the one situation
	 * where the truth matters most.
	 *
	 * A tee alone on the map is the normal case, so the normal case was a
	 * simulation in which the player's own grenade never went off. Hold fire
	 * with a grenade and the rocket that is about to throw you upward simply
	 * did not exist in the future god mode was looking at: it saw a fall into
	 * the freeze below, and hauled you away from a place you were never going
	 * to be. The engine is right here; there is no reason to ask it a question
	 * about a world that is not the one being played.
	 */
	bool IsSolo();

	/**
	 * Whether our character is standing somewhere that kills it. Uses the same
	 * rule the server does: the tile the center sits in, in either the game or
	 * the front layer, plus falling out of the game layer.
	 */
	bool Dead() const;

	/**
	 * Whether our character is frozen in any way. Freeze is not death, but for a
	 * DDRace run it ends things just the same, so god mode can be told to treat
	 * it as something worth avoiding.
	 */
	bool Frozen() const;
	/** Whether our character touched a teleport-in tile on this tick (including swept path). */
	bool InTeleport() const;
	bool RejectFreezeContact() const { return m_RejectFreezeContact; }
	void RejectTeleports(bool Enabled) { m_RejectTeleports = Enabled; }
	bool RejectTeleports() const { return m_RejectTeleports; }

	/**
	 * What the work actually cost, in the only two currencies this thing spends:
	 * character ticks advanced, and whole-world copies made.
	 *
	 * Both run from process start and are never reset, so a caller reads them
	 * either side of the part it wants to know about and subtracts. Counting
	 * rather than timing is deliberate - a clock measures the machine as much as
	 * the code, and these two numbers are the ones a change to the search has to
	 * move. Timing says something got slower; these say what got asked for more.
	 */
	int64_t Steps() const { return m_Steps; }
	int64_t Copies() const { return m_Copies; }

	CCharacter *Char() const { return m_pChar; }
	bool Alive() const { return m_pChar != nullptr; }
	int TicksSimulated() const { return m_TicksSimulated; }
	/** The working world's current tick, for timing things (e.g. weapon recoil) exactly. */
	int GameTick() const { return m_Work.GameTick(); }

	/** Ticks until the tee unfreezes (0 when not frozen; stays high while it stands on freeze). */
	int FreezeTicksLeft() const;
	const CCollision *Collision() const { return m_pCollision; }

private:
	// Detached collision for laser bounces in speculative branches.
	std::shared_ptr<CCollision> m_pBranchMap;
	CGameWorld m_Base; // pristine copy, never ticked
	CGameWorld m_aCheckpoints[NUM_CHECKPOINTS]; // branch points of the current search
	CGameWorld m_Work; // the one being ticked

	CCharacter *m_pChar = nullptr;
	const CCollision *m_pCollision = nullptr;
	int m_ClientId = -1;
	// The weapons the tee really owned when the world was snapshotted, so the editor's "give all
	// weapons" can be UNDONE - reverting to these and letting the re-sim re-add any picked up along
	// the run - instead of leaving the whole arsenal on for good.
	bool m_aOrigWeaponGot[NUM_WEAPONS] = {};
	int m_Adversarial = ADVERSARY_NONE;
	bool m_AdversaryReleaseOnHammer = false;
	bool m_RejectFreezeContact = false;
	bool m_RejectTeleports = false;
	int m_TicksSimulated = 0;
	int64_t m_Steps = 0;
	int64_t m_Copies = 0;
	int m_aCheckpointTicks[NUM_CHECKPOINTS] = {};
	bool m_aHasCheckpoint[NUM_CHECKPOINTS] = {};

	// Who is idle, so the threat scans can leave them out (see SetAfk). Not carried in
	// CopyState: the scans only ever run on the base sim, never on a rollout copy.
	bool m_aAfk[MAX_CLIENTS] = {};

	int m_aHammerThreats[MAX_CLIENTS] = {};

	/**
	 * How far each of them reaches, rather than one number for all of them.
	 *
	 * It was one number while there was one kind of threat. A hammer reaches about
	 * sixty-three units and a grenade going off at somebody's feet delivers its full
	 * force out to about sixty-nine, and those are close enough that a single
	 * maximum would have been nearly right - which is the worst kind of nearly. The
	 * two distances come from different parts of the engine and there is no reason
	 * for them to stay close, so each threat now carries the reach its own weapon
	 * has.
	 */
	float m_aThreatReach[MAX_CLIENTS] = {};
	int m_NumHammerThreats = 0;
	float m_HammerReach = 0.0f;

	int m_aRocketThreats[MAX_CLIENTS] = {};

	/**
	 * Whether each of them is close enough, or coming fast enough, to count.
	 *
	 * Being on the map with a grenade is not a threat; being on you with one is, and
	 * so is being on the way. Keeping the two apart is what lets the watched range be
	 * wide enough to see somebody dive from across a room without making every
	 * grenade carrier in that room expensive to stand near.
	 */
	bool m_aRocketCommitted[MAX_CLIENTS] = {};
	int m_NumRocketThreats = 0;
	float m_RocketReach = 0.0f;

	// The "avoid rockets" list: everybody holding a rocket whose contact circle is
	// worth staying out of, and each one's own reach. A separate list from the two
	// above because it answers a separate question - not "whose swing" and not "whose
	// blast", but "who has a rocket in hand right here".
	int m_aAvoidRocketThreats[MAX_CLIENTS] = {};
	float m_aAvoidRocketReach[MAX_CLIENTS] = {};
	int m_NumAvoidRocketThreats = 0;
	float m_AvoidRocketReach = 0.0f;

	void Bind();
	void DriveAttackers();
};

#endif
