#include "pathliner.h"

#include <base/math.h>

#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <cmath>

namespace {

vec2 SafeNormalize(vec2 Value)
{
	const float Length = length(Value);
	return Length > 0.0001f ? Value / Length : vec2(0.0f, 0.0f);
}

vec2 Perpendicular(vec2 Value)
{
	return vec2(-Value.y, Value.x);
}

ColorRGBA MixColor(ColorRGBA From, ColorRGBA To, float Amount)
{
	return ColorRGBA(
		mix(From.r, To.r, Amount),
		mix(From.g, To.g, Amount),
		mix(From.b, To.b, Amount),
		mix(From.a, To.a, Amount));
}

// The path only needs to look like a path. Rings and arrow heads are drawn from
// a handful of quads instead of a texture so they inherit the configured colors
// and stay crisp at any zoom level.
constexpr int RING_SEGMENTS = 24;

} // namespace

void CPathLiner::Invalidate()
{
	for(auto &Path : m_aPaths)
		Path.m_Key.reset();
}

void CPathLiner::OnReset()
{
	Invalidate();
	for(auto &Path : m_aPaths)
	{
		Path.m_vSamples.clear();
		Path.m_vMarkers.clear();
	}
	m_Sim.Clear();
}

void CPathLiner::OnRender()
{
	CGameClient *pClient = GameClient();
	if(!g_Config.m_NullPathLiner ||
		(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK) ||
		pClient->m_NullTas.Editing() || !pClient->Predict() || pClient->m_Snap.m_SpecInfo.m_Active ||
		(pClient->m_Snap.m_pGameInfoObj && (pClient->m_Snap.m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_PAUSED)))
	{
		Invalidate();
		return;
	}

	RenderSlot(g_Config.m_ClDummy);
	if(g_Config.m_NullPathLinerDummy && Client()->DummyConnected())
		RenderSlot(!g_Config.m_ClDummy);
	else
		m_aPaths[!g_Config.m_ClDummy].m_Key.reset();
}

void CPathLiner::RenderSlot(int Dummy)
{
	auto &Path = m_aPaths[Dummy];
	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	auto &World = pClient->NullPredictionWorld(Dummy);
	if(ClientId < 0 || ClientId >= MAX_CLIENTS || !pClient->m_Snap.m_aCharacters[ClientId].m_Active ||
		!World.GetCharacterById(ClientId) || !World.Collision())
	{
		Path.m_Key.reset();
		return;
	}

	// Re-read held input even at the same tick. This includes Serial, Hands Off,
	// dummy control, hook, mouse aim and both weapon counters.
	const CNetObj_PlayerInput Input = NullHeldInput(pClient, Dummy);
	const CPathKey Key{
		&World, World.Collision(), World.GameTick(), Client()->GameTick(Dummy), Client()->PredGameTick(Dummy),
		World.Collision()->DoorVersion(), Collision()->DoorVersion(), g_Config.m_ClDummy,
		ClientId, pClient->m_aLocalIds[!Dummy], Client()->DummyConnected(),
		g_Config.m_NullPathLinerTicks, g_Config.m_NullPathLinerStopOnFreeze,
		{Input.m_Direction, Input.m_TargetX, Input.m_TargetY, Input.m_Jump, Input.m_Fire, Input.m_Hook,
			Input.m_PlayerFlags, Input.m_WantedWeapon, Input.m_NextWeapon, Input.m_PrevWeapon},
		// Global physics switches read directly by character, projectile and tile code.
		{g_Config.m_ClAntiPingPlayers, g_Config.m_KrxPredictionPlayers, g_Config.m_SvDraggerRange,
			g_Config.m_SvDeepfly, g_Config.m_SvFreezeDelay, g_Config.m_SvHit, g_Config.m_SvOldTeleportHook,
			g_Config.m_SvOldTeleportWeapons, g_Config.m_SvTeleportHoldHook, g_Config.m_SvTeleportLoseWeapons}};

	if(!Path.m_Key || *Path.m_Key != Key)
	{
		Path.m_Key.reset();
		if(!Simulate(Path, ClientId, Input))
			return;
		Path.m_Key = Key;
		Path.m_Style.reset();
		// Cache stationary paths too, without drawing a blob of overlapping quads.
		float TotalLength = 0.0f;
		for(size_t i = 1; i < Path.m_vSamples.size(); ++i)
			TotalLength += distance(Path.m_vSamples[i - 1].m_Pos, Path.m_vSamples[i].m_Pos);
		Path.m_Drawable = TotalLength >= 2.0f;
	}
	if(Path.m_Drawable)
		Render(Path);
}

bool CPathLiner::Simulate(CPath &Path, int ClientId, const CNetObj_PlayerInput &Input)
{
	Path.m_vSamples.clear();
	Path.m_vMarkers.clear();
	if(!m_Sim.Snapshot(GameClient(), ClientId))
		return false;

	CCharacter *pChar = m_Sim.Char();
	bool WasFrozen = pChar->m_FreezeTime > 0 || pChar->Core()->m_DeepFrozen;
	bool WasGrounded = pChar->IsGrounded();
	bool WasHooked = pChar->Core()->m_HookState == HOOK_GRABBED;

	Path.m_vSamples.push_back({pChar->m_Pos, WasFrozen});

	for(int Tick = 1; Tick <= g_Config.m_NullPathLinerTicks; Tick++)
	{
		if(!m_Sim.Step(&Input))
			break;
		pChar = m_Sim.Char();

		const vec2 Pos = pChar->m_Pos;
		const vec2 Dir = SafeNormalize(Pos - Path.m_vSamples.back().m_Pos);
		const bool Frozen = pChar->m_FreezeTime > 0 || pChar->Core()->m_DeepFrozen;
		const bool Grounded = pChar->IsGrounded();
		const bool Hooked = pChar->Core()->m_HookState == HOOK_GRABBED;

		Path.m_vSamples.push_back({Pos, Frozen});

		// Every marker is recorded unconditionally and filtered when drawing, so
		// toggling a marker in the menu takes effect immediately.
		if(Frozen && !WasFrozen)
			Path.m_vMarkers.push_back({Pos, Dir, EMarkerType::FREEZE});
		if(Grounded && !WasGrounded)
			Path.m_vMarkers.push_back({Pos, Dir, EMarkerType::LANDING});
		if(Hooked && !WasHooked)
			Path.m_vMarkers.push_back({pChar->Core()->m_HookPos, Dir, EMarkerType::HOOK});

		if(m_Sim.Dead())
		{
			Path.m_vMarkers.push_back({Pos, Dir, EMarkerType::DEATH});
			return true;
		}

		// Once the tee is frozen and has come to rest, every remaining tick
		// lands on the same spot. Stop instead of piling up samples.
		if(g_Config.m_NullPathLinerStopOnFreeze && Frozen && length(pChar->Core()->m_Vel) < 0.15f)
			break;

		WasFrozen = Frozen;
		WasGrounded = Grounded;
		WasHooked = Hooked;
	}

	if(Path.m_vSamples.size() < 2)
		return false;

	const vec2 EndDir = SafeNormalize(Path.m_vSamples.back().m_Pos - Path.m_vSamples[Path.m_vSamples.size() - 2].m_Pos);
	Path.m_vMarkers.push_back({Path.m_vSamples.back().m_Pos, EndDir, EMarkerType::END});
	return true;
}

ColorRGBA CPathLiner::ColorAt(const CSample &Sample, float AlphaScale)
{
	ColorRGBA Color = Sample.m_Color;
	Color.a *= AlphaScale;
	return Color;
}

void CPathLiner::Render(CPath &Path)
{
	// Style changes can reuse the physics. Width, flow and marker pulses
	// are read at draw time and still update every frame.
	const CRibbonStyle Style{g_Config.m_NullPathLinerColorNear, g_Config.m_NullPathLinerColorFar,
		g_Config.m_NullPathLinerColorFreeze, g_Config.m_NullPathLinerOpacity, g_Config.m_NullPathLinerTaper};
	if(!Path.m_Style || *Path.m_Style != Style)
	{
		PrepareRibbon(Path, Style);
		Path.m_Style = Style;
	}
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	if(g_Config.m_NullPathLinerGlow)
		DrawRibbon(Path, 2.2f, 0.12f);
	DrawRibbon(Path, 1.0f, 1.0f);

	if(g_Config.m_NullPathLinerFlow)
	{
		Graphics()->BlendAdditive();
		DrawFlow(Path);
		Graphics()->BlendNormal();
	}

	DrawMarkers(Path);

	Graphics()->QuadsEnd();
}

// Both ribbons and the flow layer use the same samples in this frame.
void CPathLiner::PrepareRibbon(CPath &Path, const CRibbonStyle &Style)
{
	const size_t Num = Path.m_vSamples.size();
	const auto Near = color_cast<ColorRGBA>(ColorHSLA(Style.m_Near));
	const auto Far = color_cast<ColorRGBA>(ColorHSLA(Style.m_Far));
	const auto Frozen = color_cast<ColorRGBA>(ColorHSLA(Style.m_Frozen));
	vec2 DirOut(0.0f, 0.0f);
	for(size_t i = 0; i < Num; ++i)
	{
		auto &Sample = Path.m_vSamples[i];
		const float Progress = (float)i / (float)(Num - 1);
		Sample.m_Color = Sample.m_Frozen ? Frozen : MixColor(Near, Far, Progress);
		const float Fade = Style.m_Taper ? mix(1.0f, 0.25f, Progress) : 1.0f;
		Sample.m_Color.a = (Style.m_Opacity / 100.0f) * Fade;
		Sample.m_Taper = Style.m_Taper ? mix(1.0f, 0.45f, Progress) : 1.0f;

		const vec2 DirIn = DirOut;
		DirOut = i + 1 < Num ? SafeNormalize(Path.m_vSamples[i + 1].m_Pos - Sample.m_Pos) : vec2(0.0f, 0.0f);
		const vec2 Reference = DirOut != vec2(0.0f, 0.0f) ? DirOut : DirIn;
		vec2 Tangent = SafeNormalize(DirIn + DirOut);
		if(Tangent == vec2(0.0f, 0.0f))
			Tangent = Reference;
		Sample.m_Normal = Perpendicular(Tangent);
		const float Projection = dot(Sample.m_Normal, Perpendicular(Reference));
		Sample.m_Mitre = std::clamp(Projection > 0.0001f ? 1.0f / Projection : 1.0f, 1.0f, 2.0f);
	}
}

void CPathLiner::DrawRibbon(const CPath &Path, float WidthScale, float AlphaScale)
{
	const size_t Num = Path.m_vSamples.size();
	const float HalfWidth = g_Config.m_NullPathLinerWidth * 0.5f * WidthScale;
	const auto OffsetAt = [&](size_t Index) {
		const auto &Sample = Path.m_vSamples[Index];
		return Sample.m_Normal * (HalfWidth * Sample.m_Mitre * Sample.m_Taper);
	};

	ColorRGBA Color = ColorAt(Path.m_vSamples[0], AlphaScale);
	vec2 Offset = OffsetAt(0);
	for(size_t i = 0; i + 1 < Num; i++)
	{
		const vec2 NextOffset = OffsetAt(i + 1);
		const vec2 Current = Path.m_vSamples[i].m_Pos;
		const vec2 Next = Path.m_vSamples[i + 1].m_Pos;

		const ColorRGBA NextColor = ColorAt(Path.m_vSamples[i + 1], AlphaScale);
		Graphics()->SetColor4(Color, NextColor, Color, NextColor);

		const IGraphics::CFreeformItem Item(
			Current + Offset, Next + NextOffset,
			Current - Offset, Next - NextOffset);
		Graphics()->QuadsDrawFreeform(&Item, 1);

		Color = NextColor;
		Offset = NextOffset;
	}
}

void CPathLiner::DrawFlow(const CPath &Path)
{
	const size_t Num = Path.m_vSamples.size();
	const float HalfWidth = g_Config.m_NullPathLinerWidth * 0.5f;
	const float Speed = (float)g_Config.m_NullPathLinerFlowSpeed;
	const float Wavelength = 260.0f;
	const float Time = LocalTime();

	// Brightness of the travelling crest at a point, keyed off distance along
	// the path so the pulses move at a constant speed regardless of how fast
	// the tee is going.
	float Travelled = 0.0f;
	const auto PulseAt = [&](float Distance) -> float {
		const float Phase = (Distance - Time * Speed) / Wavelength;
		const float Wave = std::sin(Phase * 2.0f * pi);
		return std::pow(std::max(0.0f, Wave), 6.0f);
	};

	for(size_t i = 0; i + 1 < Num; i++)
	{
		const vec2 Current = Path.m_vSamples[i].m_Pos;
		const vec2 Next = Path.m_vSamples[i + 1].m_Pos;
		const vec2 Segment = Next - Current;
		const float SegmentLength = length(Segment);
		if(SegmentLength < 0.0001f)
			continue;

		const float Pulse = PulseAt(Travelled);
		const float NextPulse = PulseAt(Travelled + SegmentLength);
		Travelled += SegmentLength;
		if(Pulse < 0.01f && NextPulse < 0.01f)
			continue;

		const vec2 Offset = Perpendicular(Segment / SegmentLength) * HalfWidth;

		ColorRGBA Color = ColorAt(Path.m_vSamples[i], Pulse * 0.8f);
		ColorRGBA NextColor = ColorAt(Path.m_vSamples[i + 1], NextPulse * 0.8f);
		// Push the crest towards white so it reads as light rather than as a
		// second, differently coloured line.
		Color = MixColor(Color, ColorRGBA(1.0f, 1.0f, 1.0f, Color.a), 0.5f);
		NextColor = MixColor(NextColor, ColorRGBA(1.0f, 1.0f, 1.0f, NextColor.a), 0.5f);
		Graphics()->SetColor4(Color, NextColor, Color, NextColor);

		const IGraphics::CFreeformItem Item(
			Current + Offset, Next + Offset,
			Current - Offset, Next - Offset);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}
}

void CPathLiner::DrawMarkers(const CPath &Path)
{
	// Markers keep a readable size of their own instead of scaling all the way
	// down with the line: a hairline path should still get a legible freeze ring.
	const float Width = std::max((float)g_Config.m_NullPathLinerWidth, 5.0f);
	const float Alpha = g_Config.m_NullPathLinerOpacity / 100.0f;
	// One shared heartbeat so every marker pulses together.
	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 4.0f);

	const ColorRGBA FreezeColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullPathLinerColorFreeze));
	const ColorRGBA DeathColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullPathLinerColorDeath));
	const ColorRGBA EndColor = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullPathLinerColorFar));

	for(const CMarker &Marker : Path.m_vMarkers)
	{
		switch(Marker.m_Type)
		{
		case EMarkerType::FREEZE:
		{
			if(!g_Config.m_NullPathLinerFreezeMarker)
				break;
			// A pulsing ring plus a six-pointed star: unmistakably "you freeze
			// here", and readable even when the path itself is thin.
			const float Radius = Width * (1.6f + 0.25f * Pulse);
			DrawRing(Marker.m_Pos, Radius, Width * 0.35f, FreezeColor.WithAlpha(Alpha));
			for(int i = 0; i < 3; i++)
			{
				const float Angle = pi * i / 3.0f;
				DrawBar(Marker.m_Pos, vec2(std::cos(Angle), std::sin(Angle)),
					Width * 1.6f, Width * 0.25f, FreezeColor.WithAlpha(Alpha * 0.9f));
			}
			break;
		}
		case EMarkerType::DEATH:
		{
			if(!g_Config.m_NullPathLinerDeathMarker)
				break;
			// Two rings and a cross, pulsing harder than the freeze marker.
			const float Radius = Width * (1.8f + 0.4f * Pulse);
			DrawRing(Marker.m_Pos, Radius, Width * 0.4f, DeathColor.WithAlpha(Alpha));
			DrawRing(Marker.m_Pos, Radius * 1.7f, Width * 0.18f, DeathColor.WithAlpha(Alpha * 0.4f * (1.0f - Pulse)));
			for(int i = 0; i < 2; i++)
			{
				const float Angle = pi * 0.25f + pi * 0.5f * i;
				DrawBar(Marker.m_Pos, vec2(std::cos(Angle), std::sin(Angle)),
					Width * 2.2f, Width * 0.35f, DeathColor.WithAlpha(Alpha));
			}
			break;
		}
		case EMarkerType::LANDING:
		{
			if(!g_Config.m_NullPathLinerLandingMarker)
				break;
			DrawBar(Marker.m_Pos + vec2(0.0f, Width * 1.2f), vec2(1.0f, 0.0f),
				Width * 2.0f, Width * 0.3f, EndColor.WithAlpha(Alpha * 0.7f));
			break;
		}
		case EMarkerType::HOOK:
		{
			if(!g_Config.m_NullPathLinerHookMarker)
				break;
			DrawRing(Marker.m_Pos, Width * 1.1f, Width * 0.3f, EndColor.WithAlpha(Alpha * 0.8f));
			break;
		}
		case EMarkerType::END:
		{
			if(!g_Config.m_NullPathLinerEndMarker)
				break;
			const float Taper = g_Config.m_NullPathLinerTaper ? 0.35f : 1.0f;
			if(Marker.m_Dir != vec2(0.0f, 0.0f))
				DrawArrow(Marker.m_Pos, Marker.m_Dir, Width * 2.0f, EndColor.WithAlpha(Alpha * Taper));
			DrawRing(Marker.m_Pos, Width * (1.0f + 0.5f * Pulse), Width * 0.2f,
				EndColor.WithAlpha(Alpha * Taper * (1.0f - Pulse)));
			break;
		}
		}
	}
}

void CPathLiner::DrawRing(vec2 Pos, float Radius, float Thickness, ColorRGBA Color)
{
	Graphics()->SetColor(Color);
	const float Inner = std::max(0.0f, Radius - Thickness * 0.5f);
	const float Outer = Radius + Thickness * 0.5f;
	for(int i = 0; i < RING_SEGMENTS; i++)
	{
		const float Angle = 2.0f * pi * i / RING_SEGMENTS;
		const float NextAngle = 2.0f * pi * (i + 1) / RING_SEGMENTS;
		const vec2 Dir(std::cos(Angle), std::sin(Angle));
		const vec2 NextDir(std::cos(NextAngle), std::sin(NextAngle));

		const IGraphics::CFreeformItem Item(
			Pos + Dir * Outer, Pos + NextDir * Outer,
			Pos + Dir * Inner, Pos + NextDir * Inner);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}
}

void CPathLiner::DrawBar(vec2 Center, vec2 Dir, float Length, float Thickness, ColorRGBA Color)
{
	Graphics()->SetColor(Color);
	const vec2 Offset = Perpendicular(Dir) * (Thickness * 0.5f);
	const vec2 Start = Center - Dir * (Length * 0.5f);
	const vec2 End = Center + Dir * (Length * 0.5f);

	const IGraphics::CFreeformItem Item(
		Start + Offset, End + Offset,
		Start - Offset, End - Offset);
	Graphics()->QuadsDrawFreeform(&Item, 1);
}

void CPathLiner::DrawArrow(vec2 Tip, vec2 Dir, float Size, ColorRGBA Color)
{
	Graphics()->SetColor(Color);
	const vec2 Base = Tip - Dir * Size;
	const vec2 Offset = Perpendicular(Dir) * (Size * 0.5f);

	// A degenerate top edge turns the quad into a triangle.
	const IGraphics::CFreeformItem Item(Tip, Tip, Base + Offset, Base - Offset);
	Graphics()->QuadsDrawFreeform(&Item, 1);
}
