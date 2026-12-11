#ifndef GAME_CLIENT_NULL_WEAPONLINES_H
#define GAME_CLIENT_NULL_WEAPONLINES_H

#include <base/color.h>
#include <base/vmath.h>

#include <game/client/component.h>

#include <vector>

/**
 * Where a shot would go, drawn before anybody takes it.
 *
 * The companion of the shell tracing god mode already does. That one follows
 * projectiles that exist; this one answers the question asked a moment earlier -
 * if this weapon fired right now, along this aim, where does it end up.
 *
 * Both are the same commitment and it is the one this client keeps everywhere: the
 * engine's own numbers, not an approximation of them. A grenade arc here uses the
 * tuning's curvature and speed through the same CalcPos the projectile itself is
 * moved by, and stops at the wall the collision says it stops at. Drawing a
 * straight line where the game draws a parabola is worse than drawing nothing,
 * because it is confidently wrong at exactly the range that matters.
 */
class CNullWeaponLines : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }
	void OnRender() override;

	/**
	 * Draws one weapon trajectory from a position and aim, the same way the aim lines do -
	 * arc for the falling weapons, bounce for a beam - stopping at walls. For the TAS editor,
	 * which reuses this for the held weapon's aim line and for each shot in flight. ShooterId
	 * -1 skips clipping against live tees (the sandbox has none). Wraps its own QuadsBegin/End.
	 */
	void DrawTrajectory(vec2 Pos, vec2 Direction, int Weapon, int TuneZone, float Radius, int ShooterId, float Alpha);

	/** The colour a weapon's line gets, so the editor can match its shot paths to the aim lines. */
	static ColorRGBA ColorOf(int Weapon);

private:
	/** One tee's line: where it starts, the points along it, and whose it is. */
	std::vector<vec2> m_vPoints;

	/**
	 * Builds the flight of a thrown weapon into m_vPoints.
	 *
	 * Stepped rather than solved, because the thing that ends it is geometry: the
	 * arc is analytic but the wall it meets is not, and the engine finds that wall
	 * by walking the line one tick at a time and asking the collision. Doing the
	 * same thing is not slower in any way that matters here - it is a handful of
	 * segments per tee - and it is the only way the answer matches.
	 */
	void BuildArc(vec2 Pos, vec2 Direction, int Weapon, int TuneZone, int Ticks);

	/** Builds a straight shot, which is every weapon that does not fall. */
	void BuildRay(vec2 Pos, vec2 Direction, float Reach);

	/** Builds a laser, bounce by bounce, the way the laser itself does. */
	void BuildLaser(vec2 Pos, vec2 Direction, float Reach, int Bounces);

	/**
	 * Trims the front of the line back to the firing tee's edge. A shot leaves the body
	 * that fires it, so the first stretch of the path is inside that body; drawn, it is
	 * just a line painted across the tee. Walks to where the path first leaves a circle of
	 * Radius around Origin and starts the drawn line there.
	 */
	void TrimStart(vec2 Origin, float Radius);

	/**
	 * Cuts the line at the first tee the shot would actually run into. Every OTHER tee
	 * counts at the full body radius; the SHOOTER counts only at a tight core, because a
	 * bounce that merely passes near its own shooter is a shot that keeps going, while one
	 * that comes back THROUGH it is a shot that stops. That distinction is the whole reason
	 * the bounce was drawing wrong both ways: clipped when it grazed, not clipped when it
	 * returned. Nearest hit along the PATH wins, not nearest in space.
	 */
	void ClipToCharacters(int ShooterId, float Radius);

	/** Cuts the line where it first comes back into a circle around Origin, skipping the outgoing
	 *  segment - so a beam that bounces off a wall and returns stops on the tee that fired it,
	 *  even when that tee is not a snapshot client (the TAS sandbox). */
	void ClipToPoint(vec2 Origin, float Radius);

	void Draw(const ColorRGBA &Near, const ColorRGBA &Far, float Width) const;

	/** Whether this weapon is switched on for drawing. */
	static bool Wanted(int Weapon);
};

#endif
