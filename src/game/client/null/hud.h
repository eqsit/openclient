#ifndef GAME_CLIENT_NULL_HUD_H
#define GAME_CLIENT_NULL_HUD_H

#include <game/client/component.h>

/**
 * A small status panel, drawn over the game, that says which Null features are running.
 *
 * The client takes over the tee in several different ways and it is easy to lose track of
 * which of them are on - so this lists them in a corner: Never die, the serial killer,
 * the aimbot, fly mode, the fake aim, each shown active or, when asked, dimmed while off.
 * It is meant to sit out of the way and stay there: a corner of the screen chosen in the
 * menu, a size chosen there too, and nothing that moves or flashes. Purely a readout - it
 * reads config and draws, and touches no input and no tee.
 */
class CNullHud : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnRender() override;
	void OnNewSnapshot() override;
	void OnReset() override { m_ModDetected = false; }
	bool ModDetected() const;
	bool SuspendAvoid() const;

private:
	bool m_ModDetected = false;
};

#endif // GAME_CLIENT_NULL_HUD_H
