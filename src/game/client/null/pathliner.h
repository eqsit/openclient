#ifndef GAME_CLIENT_NULL_PATHLINER_H
#define GAME_CLIENT_NULL_PATHLINER_H

#include <base/color.h>
#include <base/vmath.h>

#include <game/client/component.h>

#include "sim.h"

#include <vector>

/**
 * Draws the path the local tee will travel along if the currently held input
 * does not change.
 *
 * The path is not an approximation. It is produced by running DDNet's own
 * prediction code forward on a detached copy of the predicted world, so tiles,
 * tune zones, freeze, hook, weapons and collisions with other tees all behave
 * exactly the way they will when the ticks actually happen.
 */
class CPathLiner : public CComponent
{
public:
	int Sizeof() const override { return sizeof(*this); }

	void OnReset() override;
	void OnRender() override;

private:
	/**
	 * One simulated tick of the path.
	 */
	class CSample
	{
	public:
		vec2 m_Pos;
		bool m_Frozen;
	};

	/**
	 * Something worth pointing out that happens along the path.
	 */
	enum class EMarkerType
	{
		FREEZE, // the tick the tee gets frozen
		DEATH, // the tick the tee hits a kill tile
		LANDING, // the tick the tee touches ground
		HOOK, // the tick the hook attaches
		END, // the end of the predicted path
	};
	class CMarker
	{
	public:
		vec2 m_Pos;
		vec2 m_Dir;
		EMarkerType m_Type;
	};

	CNullSim m_Sim;

	std::vector<CSample> m_vSamples;
	std::vector<CMarker> m_vMarkers;

	bool Simulate(int Dummy);

	void Render();
	void DrawRibbon(float WidthScale, float AlphaScale);
	void DrawFlow();
	void DrawMarkers();

	void DrawRing(vec2 Pos, float Radius, float Thickness, ColorRGBA Color);
	void DrawBar(vec2 Center, vec2 Dir, float Length, float Thickness, ColorRGBA Color);
	void DrawArrow(vec2 Tip, vec2 Dir, float Size, ColorRGBA Color);

	ColorRGBA ColorAt(size_t Index, float AlphaScale) const;
};

#endif
