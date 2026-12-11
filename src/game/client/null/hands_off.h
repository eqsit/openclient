// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_HANDS_OFF_H
#define GAME_CLIENT_NULL_HANDS_OFF_H
#include <base/vmath.h>
#include <algorithm>
#include <cmath>

namespace null_hands_off {
inline bool ManualTakeover(bool Enabled, bool Pressed, bool MovementKey, bool UiBlocked)
{
	return Enabled && Pressed && MovementKey && !UiBlocked;
}
inline bool ManualTakeoverResumeReady(int Mode, bool AnyKeyHeld, float ReleasedSeconds, float DelaySeconds)
{
	if(AnyKeyHeld)
		return false;
	if(Mode == 1)
		return true;
	if(Mode == 2)
		return ReleasedSeconds >= std::max(0.0f, DelaySeconds);
	return false;
}
inline bool CanSelectTarget(int ClientId, int LocalId, int OtherLocalId, bool AllowDummy)
{
	if(ClientId < 0 || ClientId == LocalId)
		return false;
	if(!AllowDummy && ClientId == OtherLocalId)
		return false;
	return true;
}
inline bool Inside(vec2 Point, vec2 A, vec2 B)
{
	return Point.x >= std::min(A.x, B.x) && Point.x <= std::max(A.x, B.x) &&
		Point.y >= std::min(A.y, B.y) && Point.y <= std::max(A.y, B.y);
}
inline void Mark(bool &Enemy, bool &Friend, bool Remove)
{
	if(!Remove) { Enemy = true; Friend = false; }
	else if(Enemy) Enemy = false;
	else Friend = !Friend;
}
// Scoreboard RTT is an estimate, not the remote player's exact action delay.
inline int ReactionTicks(int Own, int Other, int TickSpeed)
{
	Own = std::clamp(Own, 0, 300);
	Other = std::clamp(Other, 0, 300);
	return std::clamp((int)std::ceil((std::max(0, Own - Other) + Own * 0.5f) * TickSpeed / 1000.0f), 0, 16);
}
// True combat blind window against a remote opponent: our round-trip observation+command
// delay plus ping asymmetry, with extra margin when a low-ping opponent (<=25ms) can act
// near-instantly on the server before our snapshot updates.
inline bool IsLowPingThreat(int Own, int Other)
{
	Own = std::clamp(Own, 0, 300);
	Other = std::clamp(Other, 0, 300);
	return Other <= 25 && Own >= Other + 20;
}
inline int BlindWindowTicks(int Own, int Other, int TickSpeed)
{
	Own = std::clamp(Own, 0, 300);
	Other = std::clamp(Other, 0, 300);
	const float Gap = (float)std::max(0, Own - Other);
	const float LowPingBonus = (Other <= 25 && Own >= Other + 20) ? 25.0f : 0.0f;
	const float BlindMs = (float)Own + Gap * 0.6f + LowPingBonus;
	return std::clamp((int)std::ceil(BlindMs * TickSpeed / 1000.0f), 0, 16);
}
inline float CameraPanGain(float SpeedPxPerSec)
{
	// Slow drags (<260 px/s) stay 1:1 for precise clicking; faster drags accelerate smoothly up to 6.5x.
	const float Extra = std::max(0.0f, (SpeedPxPerSec - 260.0f) / 380.0f);
	return std::clamp(1.0f + Extra * 0.90f + Extra * Extra * 0.16f, 1.0f, 6.5f);
}
inline bool AllowAutoRescue(bool RescueEnabled, bool UserTravelOverride)
{
	return RescueEnabled && !UserTravelOverride;
}
inline vec2 AdvanceView(vec2 Offset, vec2 Cursor, vec2 Size, float Dt, bool Return)
{
	Dt = std::clamp(Dt, 0.0f, 0.05f);
	if(Return)
		return Offset * std::exp(-6.0f * Dt);
	const auto Edge = [](float V) { return V < 0.08f ? (V - 0.08f) / 0.065f : V > 0.92f ? (V - 0.92f) / 0.065f : 0.0f; };
	return Offset + vec2(Edge(Cursor.x) * Size.x, Edge(Cursor.y) * Size.y) * (Dt * 0.7f);
}
inline vec2 AdvanceCamera(vec2 World, vec2 Follow, vec2 Cursor, vec2 Size, float Dt, bool Return)
{
	return Return ? Follow + (World - Follow) * std::exp(-6.0f * std::clamp(Dt, 0.0f, 0.05f)) :
		AdvanceView(World, Cursor, Size, Dt, false);
}
inline bool TransportNeeded(bool Previous, float Gap, float HookReach, bool ClearFight)
{
	return !ClearFight || Gap > (Previous ? std::max(140.0f, HookReach * 0.48f) : std::max(180.0f, HookReach * 0.65f));
}
template<typename RISK, typename LEGAL>
bool SaferPoint(vec2 Pos, float CurrentRisk, RISK Risk, LEGAL Legal, vec2 *pTarget)
{
	bool Found = false;
	float Best = 1e30f;
	for(float Radius : {48.0f, 96.0f, 160.0f, 224.0f})
		for(int Angle = 0; Angle < 16; ++Angle)
		{
			const float Radians = 6.28318530718f * Angle / 16;
			const vec2 Spot = Pos + vec2(std::cos(Radians), std::sin(Radians)) * Radius;
			const float Exposure = Risk(Spot);
			const float Cost = Exposure * 2000 + Radius * 0.4f;
			if(Exposure > CurrentRisk - 0.1f || Cost >= Best || !Legal(Spot))
				continue;
			Best = Cost;
			*pTarget = Spot;
			Found = true;
		}
	return Found;
}

// Fast attack, slow recovery: instability must be noticed before a scoreboard refresh.
struct CLatencyGuard
{
	double m_LastTime = -1, m_LastSnapshot = 0;
	int m_LastTick = -1;
	float m_Rtt = 0, m_BaseRtt = 0, m_BasePrediction = 0, m_Buffer = 0, m_Period = 0.04f;
	bool m_Unreliable = false;
	void Update(double Now, int Rtt, int Prediction, int SnapshotTick)
	{
		const float Measured = (float)std::clamp(Rtt, 0, 1000);
		const float Predicted = (float)std::clamp(Prediction, 0, 1000);
		if(m_LastTime < 0 || Now < m_LastTime || SnapshotTick < m_LastTick)
		{
			m_LastTime = m_LastSnapshot = Now;
			m_LastTick = SnapshotTick;
			m_Rtt = m_BaseRtt = Measured;
			m_BasePrediction = Predicted;
			m_Buffer = 0;
			m_Unreliable = false;
			return;
		}
		const float Dt = (float)std::clamp(Now - m_LastTime, 0.0, 0.25);
		m_LastTime = Now;
		if(SnapshotTick != m_LastTick)
		{
			const float Interval = (float)std::clamp(Now - m_LastSnapshot, 0.01, 0.1);
			m_Period += (Interval - m_Period) * 0.04f;
			m_LastSnapshot = Now;
			m_LastTick = SnapshotTick;
		}
		const float Silence = (float)(Now - m_LastSnapshot);
		const float Gap = std::max(0.0f, Silence - std::max(0.1f, m_Period * 2.5f)) * 1000;
		const float Spike = std::max(0.0f, Measured - m_BaseRtt) + std::max(0.0f, Predicted - m_BasePrediction);
		const float Target = std::clamp(std::max({Spike, Gap, std::max(0.0f, Measured - 300) * 0.5f}), 0.0f, 200.0f);
		m_Buffer = std::max(Target, m_Buffer * std::exp(-Dt / 1.3f));
		m_BaseRtt += (Measured - m_BaseRtt) * (1 - std::exp(-Dt / 6.0f));
		m_BasePrediction += (Predicted - m_BasePrediction) * (1 - std::exp(-Dt / 6.0f));
		m_Rtt = Measured;
		m_Unreliable = Silence > std::max(0.25f, m_Period * 6) || Measured > (m_Unreliable ? 350 : 450);
	}
	int ExtraTicks(int TickSpeed) const { return m_Buffer < 5 ? 0 : std::clamp((int)std::ceil(m_Buffer * TickSpeed / 1000.0f), 0, 10); }
};

struct CRiskField
{
	static constexpr int WIDTH = 17;
	static constexpr int COUNT = WIDTH * WIDTH;
	static constexpr float CELL = 32.0f;
	static constexpr int MAX_AGE = 40;
	vec2 m_Origin = {};
	float m_aRisk[COUNT] = {};
	int m_aStamp[COUNT] = {};
	bool m_aKnown[COUNT] = {}, m_aOpen[COUNT] = {}, m_aHazard[COUNT] = {};
	int m_Tick = 0;
	bool m_Active = false;
	vec2 Position(int I) const { return m_Origin + vec2(I % WIDTH, I / WIDTH) * CELL; }
	void Invalidate()
	{
		for(int I = 0; I < COUNT; ++I) { m_aKnown[I] = false; m_aRisk[I] = 0; }
	}
	void ClearDynamic()
	{
		for(int I = 0; I < COUNT; ++I) m_aRisk[I] = m_aHazard[I] ? 1.0f : 0.0f;
	}
	void Recenter(vec2 Origin)
	{
		if(Origin == m_Origin) return;
		const auto Previous = *this;
		const int Dx = (int)std::round((Origin.x - m_Origin.x) / CELL);
		const int Dy = (int)std::round((Origin.y - m_Origin.y) / CELL);
		m_Origin = Origin;
		Invalidate();
		for(int Y = 0; Y < WIDTH; ++Y)
			for(int X = 0; X < WIDTH; ++X)
			{
				const int OldX = X + Dx, OldY = Y + Dy;
				if(OldX < 0 || OldX >= WIDTH || OldY < 0 || OldY >= WIDTH) continue;
				const int I = Y * WIDTH + X, Old = OldY * WIDTH + OldX;
				m_aRisk[I] = Previous.m_aRisk[Old]; m_aStamp[I] = Previous.m_aStamp[Old];
				m_aKnown[I] = Previous.m_aKnown[Old]; m_aOpen[I] = Previous.m_aOpen[Old]; m_aHazard[I] = Previous.m_aHazard[Old];
			}
	}
	void Set(int I, float Risk, bool Open, bool Hazard, int Tick)
	{
		m_aRisk[I] = std::clamp(Risk, 0.0f, 1.0f); m_aKnown[I] = true;
		m_aOpen[I] = Open; m_aHazard[I] = Hazard; m_aStamp[I] = Tick;
	}
	float Freshness(int I) const
	{
		const int Age = m_Tick - m_aStamp[I];
		return m_Active && m_aKnown[I] && Age >= 0 && Age <= MAX_AGE ? std::min(1.0f, (MAX_AGE + 1 - Age) / 11.0f) : 0;
	}
	float At(vec2 Pos) const
	{
		const int X = (int)std::floor((Pos.x - m_Origin.x) / CELL + 0.5f);
		const int Y = (int)std::floor((Pos.y - m_Origin.y) / CELL + 0.5f);
		const int I = Y * WIDTH + X;
		return X >= 0 && X < WIDTH && Y >= 0 && Y < WIDTH && Freshness(I) > 0 && m_aOpen[I] ? m_aRisk[I] : 0.0f;
	}
	struct CDisplaySample { float m_Risk = 0, m_Coverage = 0; };
	template<typename VISIBLE>
	CDisplaySample Display(vec2 Pos, VISIBLE Visible) const
	{
		CDisplaySample Out;
		const vec2 Grid = (Pos - m_Origin) / CELL;
		const int X = (int)std::floor(Grid.x), Y = (int)std::floor(Grid.y);
		float Weight = 0, Possible = 0;
		for(int Dy = 0; Dy < 2; ++Dy)
			for(int Dx = 0; Dx < 2; ++Dx)
			{
				const int Nx = X + Dx, Ny = Y + Dy;
				if(Nx < 0 || Ny < 0 || Nx >= WIDTH || Ny >= WIDTH) continue;
				const int I = Ny * WIDTH + Nx;
				const float W = (Dx ? Grid.x - X : 1 - (Grid.x - X)) * (Dy ? Grid.y - Y : 1 - (Grid.y - Y));
				if(W <= 0 || !Visible(Position(I))) continue;
				Possible += W;
				if(Freshness(I) <= 0 || !m_aOpen[I] || m_aHazard[I]) continue;
				Weight += W;
				Out.m_Risk += (m_aHazard[I] ? 0 : m_aRisk[I]) * W;
				Out.m_Coverage += W * Freshness(I);
			}
		if(Weight > 0) Out.m_Risk /= Weight;
		if(Possible > 0) Out.m_Coverage /= Possible;
		return Out;
	}
};
}
#endif
