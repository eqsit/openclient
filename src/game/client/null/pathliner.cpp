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

void CPathLiner::OnReset()
{
	m_vSamples.clear();
	m_vMarkers.clear();
	m_Sim.Clear();
}

void CPathLiner::OnRender()
{
	if(!g_Config.m_NullPathLiner)
		return;
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;
	// Reads the live tee, frozen while the TAS editor is open - hide it there.
	if(GameClient()->m_NullTas.Editing())
		return;

	CGameClient *pClient = GameClient();

	// The path is built on top of the predicted world, so without prediction
	// there is nothing to project forward.
	if(!pClient->Predict())
		return;
	// While spectating somebody else our own input does not move anything.
	if(pClient->m_Snap.m_SpecInfo.m_Active)
		return;
	if(pClient->m_Snap.m_pGameInfoObj && (pClient->m_Snap.m_pGameInfoObj->m_GameStateFlags & GAMESTATEFLAG_PAUSED))
		return;

	if(Simulate(g_Config.m_ClDummy))
		Render();

	if(g_Config.m_NullPathLinerDummy && Client()->DummyConnected() && Simulate(!g_Config.m_ClDummy))
		Render();
}

bool CPathLiner::Simulate(int Dummy)
{
	m_vSamples.clear();
	m_vMarkers.clear();

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	if(!pClient->m_Snap.m_aCharacters[ClientId].m_Active)
		return false;
	if(!m_Sim.Snapshot(pClient, ClientId))
		return false;

	CCharacter *pChar = m_Sim.Char();

	// Everybody else keeps doing whatever they were doing. Their characters stay
	// in the world so collisions and hooks against them still resolve, only our
	// own input is the thing being projected forward.
	const CNetObj_PlayerInput Input = NullHeldInput(pClient, Dummy);

	bool WasFrozen = pChar->m_FreezeTime > 0 || pChar->Core()->m_DeepFrozen;
	bool WasGrounded = pChar->IsGrounded();
	bool WasHooked = pChar->Core()->m_HookState == HOOK_GRABBED;

	m_vSamples.push_back({pChar->m_Pos, WasFrozen});

	for(int Tick = 1; Tick <= g_Config.m_NullPathLinerTicks; Tick++)
	{
		if(!m_Sim.Step(&Input))
			break;
		pChar = m_Sim.Char();

		const vec2 Pos = pChar->m_Pos;
		const vec2 Dir = SafeNormalize(Pos - m_vSamples.back().m_Pos);
		const bool Frozen = pChar->m_FreezeTime > 0 || pChar->Core()->m_DeepFrozen;
		const bool Grounded = pChar->IsGrounded();
		const bool Hooked = pChar->Core()->m_HookState == HOOK_GRABBED;

		m_vSamples.push_back({Pos, Frozen});

		// Every marker is recorded unconditionally and filtered when drawing, so
		// toggling a marker in the menu takes effect immediately.
		if(Frozen && !WasFrozen)
			m_vMarkers.push_back({Pos, Dir, EMarkerType::FREEZE});
		if(Grounded && !WasGrounded)
			m_vMarkers.push_back({Pos, Dir, EMarkerType::LANDING});
		if(Hooked && !WasHooked)
			m_vMarkers.push_back({pChar->Core()->m_HookPos, Dir, EMarkerType::HOOK});

		if(m_Sim.Dead())
		{
			m_vMarkers.push_back({Pos, Dir, EMarkerType::DEATH});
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

	if(m_vSamples.size() < 2)
		return false;

	const vec2 EndDir = SafeNormalize(m_vSamples.back().m_Pos - m_vSamples[m_vSamples.size() - 2].m_Pos);
	m_vMarkers.push_back({m_vSamples.back().m_Pos, EndDir, EMarkerType::END});
	return true;
}

ColorRGBA CPathLiner::ColorAt(size_t Index, float AlphaScale) const
{
	const float Progress = m_vSamples.size() > 1 ? (float)Index / (float)(m_vSamples.size() - 1) : 0.0f;

	ColorRGBA Color = MixColor(
		color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullPathLinerColorNear)),
		color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullPathLinerColorFar)),
		Progress);
	if(m_vSamples[Index].m_Frozen)
		Color = color_cast<ColorRGBA>(ColorHSLA(g_Config.m_NullPathLinerColorFreeze));

	// Fading towards the far end is not decoration: the further ahead the
	// simulation runs, the more likely the input has changed by then.
	const float Fade = g_Config.m_NullPathLinerTaper ? mix(1.0f, 0.25f, Progress) : 1.0f;
	Color.a = (g_Config.m_NullPathLinerOpacity / 100.0f) * Fade * AlphaScale;
	return Color;
}

void CPathLiner::Render()
{
	if(m_vSamples.size() < 2)
		return;

	// A tee standing still produces a pile of samples on one spot, which would
	// render as a shapeless blob. Nothing useful to show.
	float TotalLength = 0.0f;
	for(size_t i = 1; i < m_vSamples.size(); i++)
		TotalLength += distance(m_vSamples[i - 1].m_Pos, m_vSamples[i].m_Pos);
	if(TotalLength < 2.0f)
		return;

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	if(g_Config.m_NullPathLinerGlow)
		DrawRibbon(2.2f, 0.12f);
	DrawRibbon(1.0f, 1.0f);

	if(g_Config.m_NullPathLinerFlow)
	{
		Graphics()->BlendAdditive();
		DrawFlow();
		Graphics()->BlendNormal();
	}

	DrawMarkers();

	Graphics()->QuadsEnd();
}

void CPathLiner::DrawRibbon(float WidthScale, float AlphaScale)
{
	const size_t Num = m_vSamples.size();
	const float HalfWidth = g_Config.m_NullPathLinerWidth * 0.5f * WidthScale;

	// Outward offset at a point, mitred so the ribbon keeps its width through
	// corners instead of pinching. The mitre is clamped because a tee bouncing
	// straight back would otherwise produce an infinite spike.
	const auto OffsetAt = [&](size_t Index) -> vec2 {
		const vec2 DirIn = Index > 0 ? SafeNormalize(m_vSamples[Index].m_Pos - m_vSamples[Index - 1].m_Pos) : vec2(0.0f, 0.0f);
		const vec2 DirOut = Index + 1 < Num ? SafeNormalize(m_vSamples[Index + 1].m_Pos - m_vSamples[Index].m_Pos) : vec2(0.0f, 0.0f);

		vec2 Tangent = SafeNormalize(DirIn + DirOut);
		if(Tangent == vec2(0.0f, 0.0f))
			Tangent = DirOut != vec2(0.0f, 0.0f) ? DirOut : DirIn;
		if(Tangent == vec2(0.0f, 0.0f))
			return vec2(0.0f, 0.0f);

		const vec2 Normal = Perpendicular(Tangent);
		const vec2 Reference = DirOut != vec2(0.0f, 0.0f) ? DirOut : DirIn;
		const float Projection = dot(Normal, Perpendicular(Reference));
		const float Mitre = std::clamp(Projection > 0.0001f ? 1.0f / Projection : 1.0f, 1.0f, 2.0f);

		// The taper is applied to the geometry as well, so the path visibly
		// narrows as its confidence drops.
		const float Progress = Num > 1 ? (float)Index / (float)(Num - 1) : 0.0f;
		const float Taper = g_Config.m_NullPathLinerTaper ? mix(1.0f, 0.45f, Progress) : 1.0f;
		return Normal * (HalfWidth * Mitre * Taper);
	};

	vec2 Offset = OffsetAt(0);
	for(size_t i = 0; i + 1 < Num; i++)
	{
		const vec2 NextOffset = OffsetAt(i + 1);
		const vec2 Current = m_vSamples[i].m_Pos;
		const vec2 Next = m_vSamples[i + 1].m_Pos;

		const ColorRGBA Color = ColorAt(i, AlphaScale);
		const ColorRGBA NextColor = ColorAt(i + 1, AlphaScale);
		Graphics()->SetColor4(Color, NextColor, Color, NextColor);

		const IGraphics::CFreeformItem Item(
			Current + Offset, Next + NextOffset,
			Current - Offset, Next - NextOffset);
		Graphics()->QuadsDrawFreeform(&Item, 1);

		Offset = NextOffset;
	}
}

void CPathLiner::DrawFlow()
{
	const size_t Num = m_vSamples.size();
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
		const vec2 Current = m_vSamples[i].m_Pos;
		const vec2 Next = m_vSamples[i + 1].m_Pos;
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

		ColorRGBA Color = ColorAt(i, Pulse * 0.8f);
		ColorRGBA NextColor = ColorAt(i + 1, NextPulse * 0.8f);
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

void CPathLiner::DrawMarkers()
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

	for(const CMarker &Marker : m_vMarkers)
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
