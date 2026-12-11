#ifndef GAME_CLIENT_NULL_AFK_H
#define GAME_CLIENT_NULL_AFK_H

#include <engine/shared/protocol.h> // MAX_CLIENTS

#include <game/client/component.h>

/**
 * Who has stopped playing, so the expensive per-player thinking can leave them out.
 *
 * On a busy server most of the room is standing in spawn or idling at a checkpoint, and
 * every one of those tees otherwise costs god mode and the serial killer a forward walk
 * and a threat estimate on every tick. A tee that has not asked to do anything for a few
 * seconds is not about to hook, hammer or blast anybody, so this watches the tee's own
 * INPUT from the snapshot - whether it is steering, aiming or firing - and calls somebody
 * AFK once they have made no such input long enough. Hooking is not counted: a tee that
 * only grabs a wall and swings is idle for our purposes, and comes back the instant it
 * steers, aims or fires. The heavy loops ask IsAfk() and skip them.
 *
 * Input, not position, and on purpose: an idle tee that is being dragged by someone else,
 * or shoved around inside a pile of idle tees, changes position every tick while asking for
 * nothing, so judging by position would call the whole idle crowd active and skip nobody -
 * the opposite of the point. A tee flung across the map with its keys untouched is still
 * idle here.
 *
 * Deliberately one-directional and cheap, and safe by construction: the instant a tee
 * steers, aims, hooks or fires it is live again, whoever is skipped here is still a solid
 * tee in the physics and still watched as a flying shell if they ever throw one, and god
 * mode goes on reading every tile and every projectile regardless. Being wrong costs a
 * little work, never a life.
 */
class CNullAfk : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;
	void OnRender() override;

	/** True once a tee has made no steering, aim or fire input for AFK_TICKS in a row. */
	bool IsAfk(int ClientId) const;

private:
	// Three seconds at 50 ticks. Long enough that nobody who is actually fighting is ever
	// caught by it, short enough to clear the spawn crowd out of the hot loops quickly.
	static constexpr int AFK_TICKS = 150;

	int m_LastTick = -1;
	int m_aAngle[MAX_CLIENTS] = {};
	int m_aAttackTick[MAX_CLIENTS] = {};
	int m_aStillTicks[MAX_CLIENTS] = {};
	bool m_aTracked[MAX_CLIENTS] = {};
};

#endif // GAME_CLIENT_NULL_AFK_H
