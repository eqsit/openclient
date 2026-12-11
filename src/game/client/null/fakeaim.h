#ifndef GAME_CLIENT_NULL_FAKEAIM_H
#define GAME_CLIENT_NULL_FAKEAIM_H

#include <base/vmath.h>

#include <generated/protocol.h>

#include <game/client/component.h>

/**
 * Sends a different aim than the one being used.
 *
 * The whole feature rests on one fact about this game, and it is worth stating
 * before anything else: the server uses the aim for exactly two things - where a
 * hook is thrown and where a shot goes. Everything else it does with the angle is
 * cosmetic. It turns the tee on other people's screens and nothing more.
 *
 * So on any tick where no hook is being pressed and nothing is being fired, the
 * aim can be anything at all and the game is unchanged. On any tick where one of
 * those IS happening, changing it changes where the rope goes - on the server and
 * in this client's own prediction alike, because prediction replays what was sent.
 *
 * That is the entire safety rule and it is a check rather than a judgement:
 *
 *     if the outgoing input has a hook down, or its fire counter moved,
 *     this does nothing.
 *
 * Which is also why one of the modes is called Robot Aim. That mode is the rule
 * written as a behaviour: show the aim only in the moments it is real.
 *
 * The crosshair is untouched. controls.cpp gives the player's aim back the instant
 * the packet has been copied, so what is on screen is where they are pointing and
 * what left the machine is not. "Show what others see" is the other half of that,
 * and it draws nothing: the local tee is simply rendered from the aim that was
 * sent instead of from the mouse, so its eyes and its weapon point where everybody
 * else has them pointing. A lie you cannot see is a lie you cannot aim around.
 */
class CNullFakeAim : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnReset() override;

	// What the sent angle does.
	enum
	{
		/** Follow the real mouse, whatever anything else wanted. */
		MODE_MOUSE = 0,
		/** Only point somewhere real while a hook or a shot is going out. */
		MODE_ROBOT,
		/** Turn steadily. */
		MODE_SPIN,
		/** Turn far too fast to be a hand. */
		MODE_RANDOM,
		/** Face the opposite way. */
		MODE_REVERSE,
		/** Always at the nearest player. */
		MODE_TROLL,
		NUM_MODES,
	};

	/**
	 * Replaces the aim on its way out, and says whether the packet is worth sending
	 * for that reason alone.
	 *
	 * The second half matters more than it looks. SnapInput decides to send when a
	 * key changed, and the aim is not one of the things it looks at - so a spinning
	 * angle would go out at the 25Hz floor and arrive as a stutter rather than a
	 * spin. Saying so here is what "send always" is.
	 */
	bool OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalFired);

	/**
	 * The direction other people are seeing, if there is one worth showing.
	 *
	 * This is how "show what others see" is done, and the way it is NOT done matters:
	 * there is no extra marker and no line on the map. Your own tee is simply drawn
	 * with the aim that left the machine, so its eyes, its hand and the weapon in it
	 * point where everybody else has them pointing. You are looking at yourself the
	 * way the room is looking at you.
	 *
	 * The crosshair is untouched by this and stays on the mouse, because that is the
	 * thing being aimed with. Turning it off gives back the normal behaviour, where
	 * the local tee is drawn from the mouse rather than from the snapshot.
	 */
	bool Shown(vec2 *pDirection) const;

private:
	friend struct CNullFakeAimTestAccess;
	static bool NeedsRealAim(const CNetObj_PlayerInput &Input, int PreviousFire, const class CCharacter *pChar, bool SurvivalFired, int PreviousHook = 1);
	/** Where the last sent aim pointed, and whether it was a lie. */
	vec2 m_Shown = vec2(1.0f, 0.0f);
	bool m_Lying = false;

	/** The angle the turning modes are at, advanced per tick rather than per frame. */
	float m_Angle = 0.0f;
	int m_LastTick = -1;

	/**
	 * The fire counter as it went out last tick.
	 *
	 * Kept because a step of it is the only way to see one press. The field itself
	 * is a running total, so "did somebody shoot" is a difference and not a value,
	 * and a difference needs the other end of it.
	 */
	int m_LastFire = 0;
	int m_LastHook = 0;

	/**
	 * The last aim that was actually used for something.
	 *
	 * What robot aim points at between its moments, and it is deliberately taken
	 * from the input rather than from the mouse: what was used is what went out,
	 * which on a rescue hook is god mode's direction and not the player's.
	 */
	vec2 m_Honest = vec2(1.0f, 0.0f);

	vec2 Aim(const CNetObj_PlayerInput *pInput, int Dummy);
};

#endif
