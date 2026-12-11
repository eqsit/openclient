#ifndef GAME_CLIENT_NULL_STYLE_H
#define GAME_CLIENT_NULL_STYLE_H

#include <base/color.h>
#include <base/vmath.h>

#include <game/client/component.h>
#include <game/client/ui_rect.h>

/**
 * What the client looks like, in one place.
 *
 * Before this existed the look was a set of coincidences: three files had each
 * worked out their own idea of the accent colour, the corner radius, how a
 * heading is marked and how a travelling highlight is drawn, and they agreed
 * only because they had been written in the same afternoon. That is not a style,
 * it is a resemblance, and the first thing anybody added would have broken it.
 *
 * So the pieces live here and everything else asks for them. There are six, and
 * that is the whole language:
 *
 *   Accent    one colour, taken from the path palette rather than named, so the
 *             client has a single accent and changing it changes everything
 *   Surface   the ground a group of controls sits on
 *   Mark      the pill beside a heading that says where a group starts
 *   Rule      a hairline with a highlight travelling along it
 *   Progress  a bar that fills in the accent
 *   Wordmark  the name, with its channels not quite converging
 *
 * None of them own any state, none of them read a config except the palette, and
 * none of them do input. They are how things are drawn; where things go is the
 * caller's business.
 */
/**
 * What this client calls itself, apart from what it is built on.
 *
 * Its own number rather than the base's, because they answer different questions.
 * The DDNet version says which protocol and which features; this says which build
 * of the work in src/game/client/null somebody is looking at, and that is the one
 * a bug report needs.
 */
#if defined(NULL_RELEASE_FREE) && NULL_RELEASE_FREE
#define NULL_VERSION "4.2-free"
#else
#define NULL_VERSION "4.2"
#endif

class CNullStyle : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }

	// The shapes everything is built from. Named rather than repeated, because a
	// radius written out at nine call sites is a radius that will be eight at one
	// of them.
	static constexpr float ROUNDING = 8.0f;
	static constexpr float MARGIN = 10.0f;
	static constexpr float MARK_WIDTH = 3.0f;

	/**
	 * The accent, at a position along its own gradient.
	 *
	 * Read from the PathLiner colours, so the accent is never a separate decision
	 * anybody has to keep making: pick the colours you want your path drawn in and
	 * the whole client follows them.
	 */
	ColorRGBA Accent(float At = 0.4f) const;

	/** The ground a group of controls sits on. */
	void Surface(const CUIRect &Where, float Alpha, int Corners = 15 /* CORNER_ALL */, float Rounding = ROUNDING) const;

	/**
	 * The pill that says where a group starts, sized and placed against a heading.
	 *
	 * Beside the title and not along the edge of the panel. Run down the side it
	 * is a straight bar against a box that is rounded at every corner, and the two
	 * never agree about where the edge is - which is the difference between a mark
	 * that looks intended and one that looks like a mistake.
	 */
	void Mark(const CUIRect &Heading, float Alpha) const;

	/**
	 * A hairline with a highlight travelling along it.
	 *
	 * Tapered at both ends so it reads as a line rather than the top of a box, and
	 * moving, because this is the one piece of the language that says the client is
	 * running rather than painted.
	 */
	void Rule(const CUIRect &Where, float Speed = 0.22f, float Alpha = 1.0f) const;

	/**
	 * A bar filling in the accent, with the leading edge brightest.
	 *
	 * The stock one is two grey rectangles. This one says which way the work is
	 * going, which is the only thing a progress bar is for.
	 */
	void Progress(const CUIRect &Where, float Fraction) const;

	/**
	 * The name, centred in the given space.
	 *
	 * Two copies pulled apart by a hair and left in their own channels, so the
	 * edges read as a signal that is not quite converging. Glitching adds a band
	 * of it cut out and slid sideways, on its own schedule and over before it can
	 * be looked at directly - which is the only way that stays a texture instead
	 * of becoming a mannerism.
	 */
	void Wordmark(const CUIRect &Where, float Size, bool Glitch, float Alpha = 1.0f) const;

	/**
	 * A switch, for a feature that is either on or not.
	 *
	 * A checkbox buried inside a group is the wrong shape for the one setting the
	 * group is about: to turn a feature on you should not first have to open the
	 * drawer of things that describe how it behaves. So the switch sits on the
	 * heading, and it is drawn as a switch rather than a tick - a tick says "this
	 * option is selected", a switch says "this is running", and those are
	 * different sentences.
	 *
	 * Anim slides the knob and is the caller's to keep, since there is one per
	 * switch and it has to survive between frames.
	 */
	void Switch(const CUIRect &Where, bool On, float Anim) const;

	/**
	 * The vertical guide that puts one group inside another.
	 *
	 * The same thing an indented block is in source: the line says these belong to
	 * the thing above them, so the heading does not have to say it and the reader
	 * does not have to work it out. Drawn over the gap below as well, so a run of
	 * them is one line rather than a column of dashes.
	 */
	void Guide(const CUIRect &Where, float Alpha) const;

	/** Where a rule belongs under a wordmark of the given size. */
	static CUIRect Underline(const CUIRect &Where, float Size);

	/**
	 * The frame every full screen message shares: a panel, the name, a rule.
	 *
	 * Returns the space left inside it for whatever the message actually is. The
	 * caller decides what goes in; what it looks like from the outside is settled
	 * here, so a loading screen and a connection attempt cannot end up looking
	 * like they came from different programs.
	 */
};

#endif
