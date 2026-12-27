#ifndef GAME_CLIENT_NULL_COMBAT_H
#define GAME_CLIENT_NULL_COMBAT_H

#include <array>
#include <functional>

class CNullInputSimulation;

#include <base/vmath.h>

#include <engine/client/enums.h>
#include <generated/protocol.h>

#include <game/client/component.h>

#include "sim.h"

// A value snapshot of the helpers that actually ran on this packet. No access
// to the live client, held keys or random state during a boost simulation.
struct CNullMotion
{
	int m_BaseDirection = 0;
	int m_Balance = -1;
	int m_Cling = -1;
	int m_ClingSide = -1;
	bool m_Stop = false;
	bool m_GroundOnly = false;
	int m_AnchorTicks = 0;
	int m_AnchorPuller = -1;
	int m_JukeTicks = 0;
	int m_JukePuller = -1;
	int m_JukeDirection = 0;
	int m_JukeFlipLeft = 0;
	uint32_t m_JukeRng = 0;

	bool Active() const { return m_Balance >= 0 || m_Cling >= 0 || m_Stop || m_JukeDirection || m_AnchorTicks; }
	void Advance(CGameWorld &World, CCharacter &Self, CNetObj_PlayerInput &Input);
};

/**
 * The combat conveniences that edit the input on its way out.
 *
 * Two features live here, and they share the one rule the whole client shares:
 * survival wins. God mode decided against the real physics with a rollout behind
 * it, so both of these are told whether it steered this tick and stand aside when
 * it did - exactly like the helpers in CNullMisc.
 *
 *  - Auto hammer: while a hammer is in hand, swing it at whoever walks into its
 *    reach. It may be gated behind a HOLD key (see CNullBinds): with a key bound it
 *    only acts while that key is down, and the key keeps its own function - the bind
 *    is laid over the top of it, not in place of it. With no key bound it is always
 *    on while the setting is.
 *
 *  - Anchor hook (Survival): when an enemy hooks you, throw your OWN hook at the nearest
 *    wall in the direction opposite the puller and hold it for a chosen number of ticks, then
 *    release - one anchor per grab. If they let go of their hook, you let go of yours. It braces
 *    you against the drag so they cannot reel you in the way they want. The old endless
 *    brace/release/re-grab cycle is available as the "rehook" sub-setting. It never suppresses
 *    god mode - it only acts on ticks survival did not steer - and does nothing when there is no
 *    wall to anchor to opposite them.
 *
 *  - Counter hammer: while a hammer is in hand, swing straight back at whoever HAMMERS
 *    you, the same tick. Unlike auto hammer (which swings at anyone in reach), this only
 *    answers an attacker, so it works as a pure riposte with auto hammer off. Same
 *    hold-key overlay and the same "survival wins" rule.
 *
 *  - Hook flicker: while a hook is GRABBED onto a person, drop it for a single tick and let
 *    it re-grab, at randomised intervals, so an enemy bot's "am I hooked" calculation keeps
 *    getting a confusing on/off/on signal and mistimes its answer. It only ever drops when a
 *    re-grab is actually possible - the target in reach, a clear line to them, no wall or other
 *    tee between - so the hook is never lost; on a wall hook it does nothing. Works for every
 *    hook (player, aimbot, survival) because it acts on the final input, and survival wins.
 *
 *  - Auto grenade (Elite): while a grenade is in hand, answer whoever HAMMERS you. A
 *    hammer hit is spotted as a hard knock from an enemy who is in hammer reach and has
 *    just swung; a configurable number of ticks LATER a shell is thrown dead on them, so
 *    the blast flings them off. The delay lets you time the answer. Same hold-key overlay
 *    as auto hammer, and the same rule the rest of the file shares: survival wins.
 *
 *  - Quick stop: the instant you let go of the movement keys, kill your horizontal
 *    momentum instead of sliding to a halt. Each tick it plays out the two moves the
 *    engine offers - coast on ground friction, or counter-strafe - and sends
 *    whichever leaves less speed, so the stop is as fast as the physics allow and no
 *    faster. An optional "ground only" holds it back while you are airborne.
 */
class CNullCombat : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void ResetForSlot();
	void ManualWeapon(int Tick);
	void OnNewSnapshot() override;
	bool IsBoostReturn(int Slot, int Wanted) const { return Wanted > 0 && m_aBoost[Slot].m_BoostReturn == Wanted - 1; }
	bool BoostReturnPending(int Slot) const { return m_aBoost[Slot].m_BoostReturn >= 0; }
	bool ApplyGrenadeBoost(CNetObj_PlayerInput &Input, const CNetObj_PlayerInput &Held, int Slot, bool Save, CNullInputSimulation *pSimulation = nullptr,
		const std::function<bool(const CNetObj_PlayerInput &)> &ValidateSave = {}, int ReleaseAfter = 0);

	/**
	 * Applies the combat helpers to the input that is about to be sent.
	 *
	 * Apply movement before the boost search, then arbitrate reflex actions on the final packet.
	 */
	void OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool PlayerHook, bool ManualFire);
	void PrepareNrx(CNetObj_PlayerInput &Input, bool Reserved, bool Releasing, bool ManualFire);
	void ClearNrxMotion() { m_Motion = {}; }
	void BeginInputPacket() { m_AnchorProposalSlot = -1; }
	void ConfirmAnchorThrow(const CNetObj_PlayerInput &Input, int Dummy);
	void ApplyActions(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool FireReserved, bool AimReserved);

	/** The Auto hammer HOLD key sets this; auto hammer only acts while it is true (or no key is bound). */
	void SetHammerHeld(bool Held) { m_HammerHeld = Held; }
	/** The Auto grenade HOLD key sets this; auto grenade only acts while it is true (or no key is bound). */
	void SetGrenadeHeld(bool Held) { m_GrenadeHeld = Held; }
	/** The Balance bot HOLD key sets this; while true, a/d is driven to line our X up with the nearest player. */
	void SetBalanceHeld(bool Held) { m_BalanceHeld = Held; }

private:
	friend struct CNullCombatTestAccess;
	CNullMotion m_Motion;
	struct CBoostPause
	{
		int m_Local = -1;
		int m_Tick = -1;
		int m_CrowdUntil = -1;
		int m_HammerUntil = -1;
		int m_HookUntil = -1;
		bool m_Crowded = false;
		bool m_Hooked = false;
	};
	void UpdateBoostPause();
	bool BoostHammerHit(vec2 Hit) const;
	struct CBoostSlot
	{
		CBoostPause m_BoostPause;
		int m_BoostSearchTick = -1;
		int m_TimingDue = -1;
		int m_TimingSide = 0;
		int m_MovementTick = -1;
		int m_MovementClient = -1;
		int m_MovementKeys = 0;
		int m_SteadyTicks = 0;
		int m_TimingClient = -1;
		int m_TimingLast = -1;
		int m_TimingWeapon = -1;
		float m_TimingAngle = 0;
		int m_ReturnFrom = -1;
		int m_BoostReturn = -1;
		int m_BoostTick = -1;
		int m_BoostClientId = -1;
		unsigned m_ReturnMap = 0;
	};
	std::array<CBoostSlot, NUM_DUMMIES> m_aBoost{};
	void YieldAnchor(CNetObj_PlayerInput *pInput, int Tick, int Hooker, bool AnchorLive);
	bool m_AnchorUserOverride = false;
	int m_AnchorReleaseTick = -1;
	bool m_HammerHeld = false;
	bool m_GrenadeHeld = false;
	bool m_BalanceHeld = false;

	// Auto grenade's hammer-hit detector: last tick's velocity to spot a knock, and a countdown
	// that runs down after a hit before the shell is thrown at the tee that landed it.
	bool m_HasLastVel = false;
	int m_GrenTick = -1000;
	vec2 m_LastVel = vec2(0.0f, 0.0f);
	int m_GrenCountdown = -1; // ticks until the answering shell; -1 = nothing owed
	int m_GrenTarget = -1; // the hammerer to throw at

	// Hook flicker state: a per-tick countdown of hold ticks before the next single-tick drop, and a
	// small PRNG so each hold gap is different within the chosen mode.
	int m_FlickerTick = -1000; // last pred tick the countdown was stepped
	int m_FlickerHold = -1; // ticks left holding before the next drop; -1 = not armed
	uint32_t m_FlickerRng = 0x1234567u;

	// Anchor hook state: last pred tick stepped, ticks left in the current anchor before a release,
	// and the puller we last braced against (so a fresh hook re-arms the cycle).
	int m_AnchorTick = -1000;
	int m_AnchorHold = -1;
	int m_AnchorLast = -1;
	// The tick our one anchor was thrown for the current grab (-1 = not yet). Once it has flown and
	// left again without holding, the default mode stops - it does not re-throw every tick, which is
	// what looked like an endless spam of hooks even with rehook off.
	int m_AnchorThrownTick = -1;
	int m_AnchorProposalSlot = -1;
	int m_AnchorProposalX = 0;
	int m_AnchorProposalY = 0;

	// Juke state: last pred tick stepped, ticks left in the after-release window (0 = none), the
	// current left/right sign and how long until it flips, and whether an enemy had us hooked last
	// tick so the release edge can be caught. The flip timing borrows m_FlickerRng above.
	int m_JukeTick = -1000;
	int m_JukeLeft = 0;
	int m_JukeFlip = 1;
	int m_JukeFlipLeft = 0;
	bool m_WasHooked = false;

	// Hook cling state: who our hook is currently on (for a per-grab latch) and which side of them we
	// committed to at the start of this grab (0 up, 1 down, 2 left, 3 right; -1 none). Latched so the
	// side does not flip-flop while the grab lasts, re-chosen on the next grab.
	int m_ClingLast = -1;
	int m_ClingSide = -1;

	/**
	 * Balance bot: while its key is held, drive left/right to close the horizontal gap to the
	 * nearest player fast, so you sit directly above/below them. Runs on its own, ahead of the
	 * tier gate the other helpers share, and stands aside for survival - never fighting a rescue.
	 */
	void ApplyBalance(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote);

	/**
	 * Anchor hook (Survival): when an enemy has us on their rope, throw our own hook at the nearest
	 * wall opposite them and hold, to brace against the drag. Runs ahead of the FEATURE_MISC gate
	 * with its own survival entitlement, and never over a tick god mode steered.
	 * The player's hook cancels this grab's anchor and takes over after one release tick.
	 */
	void ApplyAnchorHook(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool PlayerHook);
	/** Whether Anchor hook is switched on. */
	bool AnchorHookActive() const;

	/** Whether Auto hammer is asking to swing this tick, once the hold key is taken into account. */
	bool HammerActive() const;
	/** Whether Auto grenade is switched on this tick, once the hold key is taken into account. */
	bool GrenadeActive() const;
	/** Whether Counter hammer is switched on this tick, once the hold key is taken into account. */
	bool CounterHammerActive() const;

	/**
	 * Hook flicker: while a hook is grabbed onto a person and a re-grab is feasible (in reach, clear
	 * line, nothing between), drop the hook for a single tick at randomised intervals so it re-throws
	 * and re-grabs, scrambling an enemy bot's hook calculation. Never on a wall hook, never mid-flight,
	 * never over survival. Acts on the final input, so it covers every hook source.
	 */
	void ApplyHookFlicker(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote);
	/** Whether Hook flicker is switched on. */
	bool HookFlickerActive() const;
	/** A randomised hold length (in ticks) for the current delay mode. */
	int RandFlickerHold();

	/**
	 * Juke: after an enemy hook (and/or while one is on us), twitch left/right in the air at
	 * arrhythmic intervals - a moonwalk - so a bot reading our motion to lead a hook or grenade
	 * mislays where we will be. Combat-tab (FEATURE_MISC), never over a rescue, air only. The
	 * while-hooked trigger yields to Hook counter, which owns movement while an enemy holds us.
	 */
	void ApplyJuke(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote);

	/**
	 * Hook cling: while our own hook is grabbed onto a person, drive left/right to glue us to a
	 * chosen side of them - the offensive mirror of Hook counter, which does the same when we are the
	 * one hooked. The side is picked once per grab from where we threw the hook, among the sides the
	 * user enabled (top/bottom by default). Never over a rescue (SurvivalWrote); it only ever writes
	 * m_Direction, so it costs a lookup and a few vector ops on the ticks a hook is actually on a tee.
	 */
	void ApplyHookCling(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote);

	// Check the actual response packet and any collateral hits in the blast.
	bool AutoGrenadeSelfSafe(int Dummy, const CNetObj_PlayerInput &Shot);

	// The isolated world used by AutoGrenadeSelfSafe. A member so its scratch buffers are reused
	// across shots rather than reallocated; it is snapshotted fresh on every call.
	CNullSim m_GrenadeSim;
};

#endif