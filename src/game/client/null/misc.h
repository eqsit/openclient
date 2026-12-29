#ifndef GAME_CLIENT_NULL_MISC_H
#define GAME_CLIENT_NULL_MISC_H

#include <generated/protocol.h>

#include <game/client/component.h>

/**
 * The small helpers that edit the input on its way out.
 *
 * Gathered rather than scattered because they share one problem, and it is the
 * problem this whole client keeps running into: several things want to write the
 * same five fields, and the order they write them in decides what happens.
 * CControls::SnapInput is where that order lives; everything here runs at one
 * named place in it, after god mode and before the packet is taken.
 *
 * The rule none of these may break: god mode wins. Whatever it decided, it decided
 * against the real physics with a rollout behind it, and none of the conveniences
 * here has anything of the sort. So each one is told whether survival wrote this
 * tick and stands down if it did.
 */
class CNullMisc : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void ResetHook();
	void OnRender() override;

	/**
	 * Applies the small stuff to the input that is about to be sent.
	 *
	 * SurvivalWrote says god mode or fly mode steered this tick. SurvivalFired says
	 * one of them stepped the fire counter. Both are read from the input rather
	 * than asked of the component, so they describe what really happened to these
	 * bytes rather than what somebody meant to do to them.
	 */
	void OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool SurvivalFired);

private:
	/**
	 * Whether we were holding somebody a tick ago.
	 *
	 * Auto rehook is defined by a transition - the grip was there and now it is not
	 * - so the previous state is the whole of what it needs. Read from the
	 * character rather than from the key, because a hook can be lost without the
	 * player letting go of anything: they escape, or the rope times out at sixty
	 * ticks.
	 */
	int m_LastHooked = -1;

	/**
	 * Ticks of the release a rehook owes before it may press again.
	 *
	 * A hook that is not idle has to be let go of for a tick before it can fire
	 * again - that release is the only way out of HOOK_RETRACTED - so re-pressing
	 * on the very next tick does nothing at all, and doing it every tick is a key
	 * held down that never throws. It is a two step move and has to be written as
	 * one.
	 */
	int m_RehookReleaseTick = -1;
	int m_RehookLastTick = -1;

	/**
	 * How many more ticks the rope is pointed at them while it goes back out.
	 *
	 * The aim only matters on the tick the hook actually leaves, and it has to keep
	 * mattering while it flies, because the target is moving: a rope thrown at where
	 * somebody was a fifth of a second ago catches nothing. Ends the moment the grip
	 * is back, they are gone, or the player lets go.
	 */
	int m_RehookTicks = 0;
	int m_RehookTarget = -1;

	/** The tick a kill was sent on, so one freeze produces one kill. */
	int m_LastKillTick = -1000;
};

#endif
