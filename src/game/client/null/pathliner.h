#ifndef GAME_CLIENT_NULL_PATHLINER_H
#define GAME_CLIENT_NULL_PATHLINER_H

#include <base/color.h>
#include <base/vmath.h>

#include <engine/client/enums.h>

#include <game/client/component.h>

#include "sim.h"

#include <array>
#include <optional>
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
	void OnNewSnapshot() override { Invalidate(); }
	void OnMapLoad() override { Invalidate(); }
	// Called on every rebuild, including corrections within the same tick.
	void Invalidate();

private:
	/**
	 * One simulated tick of the path.
	 */
	class CSample
	{
	public:
		vec2 m_Pos;
		bool m_Frozen;
		vec2 m_Normal{};
		float m_Mitre = 1.0f;
		float m_Taper = 1.0f;
		ColorRGBA m_Color{};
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

	struct CPathKey
	{
		const CGameWorld *m_pWorld;
		const CCollision *m_pCollision;
		int m_WorldTick;
		int m_SnapTick;
		int m_PredTick;
		int m_DoorVersion;
		int m_LiveDoorVersion;
		int m_ActiveSlot;
		int m_ClientId;
		int m_OtherId;
		bool m_DummyConnected;
		int m_Ticks;
		int m_StopOnFreeze;
		std::array<int, 10> m_aInput;
		std::array<int, 10> m_aPhysics;

		bool operator==(const CPathKey &) const = default;
	};

	struct CRibbonStyle
	{
		unsigned m_Near;
		unsigned m_Far;
		unsigned m_Frozen;
		int m_Opacity;
		int m_Taper;

		bool operator==(const CRibbonStyle &) const = default;
	};

	struct CPath
	{
		std::optional<CPathKey> m_Key;
		std::optional<CRibbonStyle> m_Style;
		std::vector<CSample> m_vSamples;
		std::vector<CMarker> m_vMarkers;
		bool m_Drawable = false;
	};

	CNullSim m_Sim;
	std::array<CPath, NUM_DUMMIES> m_aPaths;

	void RenderSlot(int Dummy);
	bool Simulate(CPath &Path, int ClientId, const CNetObj_PlayerInput &Input);
	void Render(CPath &Path);
	void PrepareRibbon(CPath &Path, const CRibbonStyle &Style);
	void DrawRibbon(const CPath &Path, float WidthScale, float AlphaScale);
	void DrawFlow(const CPath &Path);
	void DrawMarkers(const CPath &Path);

	void DrawRing(vec2 Pos, float Radius, float Thickness, ColorRGBA Color);
	void DrawBar(vec2 Center, vec2 Dir, float Length, float Thickness, ColorRGBA Color);
	void DrawArrow(vec2 Tip, vec2 Dir, float Size, ColorRGBA Color);

	static ColorRGBA ColorAt(const CSample &Sample, float AlphaScale);
};

#endif
