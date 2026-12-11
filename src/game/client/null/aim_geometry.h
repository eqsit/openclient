#ifndef GAME_CLIENT_NULL_AIM_GEOMETRY_H
#define GAME_CLIENT_NULL_AIM_GEOMETRY_H

#include <base/math.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace null_aim {

// Solve and trace the angle the server will receive, including integer rounding.
constexpr float INPUT_SCALE = 10000.0f;
inline vec2 PacketDirection(vec2 Direction)
{
	if(length(Direction) < 0.0001f)
		return vec2(1.0f, 0.0f);
	return normalize(vec2(round_to_int(Direction.x * INPUT_SCALE), round_to_int(Direction.y * INPUT_SCALE)));
}

// Local to one solve: never reuse predictions across packets, snapshots or tuning changes.
class CShortMotionCache
{
	std::array<vec2, 5> m_aPositions;
	unsigned m_Valid = 0;
public:
	template<typename TCompute>
	vec2 At(float Time, TCompute Compute)
	{
		const float MotionTime = std::min(Time, 4.0f);
		if(MotionTime >= 0.0f && MotionTime <= 4.0f && MotionTime == std::floor(MotionTime))
		{
			const int Tick = (int)MotionTime;
			if(!(m_Valid & (1u << Tick)))
			{
				m_aPositions[Tick] = Compute(MotionTime);
				m_Valid |= 1u << Tick;
			}
			return m_aPositions[Tick];
		}
		return Compute(MotionTime); // Fractional flight times retain exact original maths.
	}
};

template<typename TCandidate>
void SortCandidates(TCandidate *pCandidates, size_t Count)
{
	if(Count < 2)
		return;
	// Input is collected in client-ID order; this preserves stable-sort ties without heap storage.
	std::sort(pCandidates, pCandidates + Count, [](const TCandidate &A, const TCandidate &B) {
		return A.m_Score < B.m_Score || (A.m_Score == B.m_Score && A.m_Id < B.m_Id);
	});
}

// Integer packet aim must stay nonzero even with a very short crosshair.
inline ivec2 RoundAim(vec2 Target)
{
	if(!std::isfinite(Target.x) || !std::isfinite(Target.y))
		return ivec2(1, 0);
	ivec2 Result(round_to_int(Target.x), round_to_int(Target.y));
	if(Result.x == 0 && Result.y == 0)
	{
		if(std::abs(Target.x) >= std::abs(Target.y))
			Result.x = Target.x < 0 ? -1 : 1;
		else
			Result.y = Target.y < 0 ? -1 : 1;
	}
	return Result;
}

// A nearby body may cross the FOV even when its centre is outside it.
inline bool HookFovIntersects(vec2 Aim, vec2 Delta, float Radius, float Cosine)
{
 const float Distance=length(Delta);
 if(Distance<0.001f)return false;
 const float Angle=std::acos(std::clamp(dot(Aim,Delta/Distance),-1.0f,1.0f));
 return Angle<=std::acos(std::clamp(Cosine,-1.0f,1.0f))+std::asin(std::min(1.0f,Radius/Distance));
}

inline bool HitsBody(vec2 From, vec2 To, vec2 Center, float Radius)
{
	vec2 Closest;
	return closest_point_on_line(From, To, Center, Closest) && distance(Center, Closest) < Radius;
}

inline std::vector<float> HookAngles(const CCollision *pCollision, vec2 Pos, vec2 Meet, float Radius)
{
	const vec2 Delta = Meet - Pos;
	if(length(Delta) < 0.001f)
		return {};
	const float Center = std::atan2(Delta.y, Delta.x);
	const float Spread = std::asin(std::min(0.95f, (Radius + 1.5f) / length(Delta)));
	std::vector<float> Angles;
	Angles.reserve(128);
	Angles.push_back(Center);
	// Fine rays around the centre and wall corners supplement the body sweep:
	// a narrow diagonal opening can be far smaller than a body's angular width.
	for(float Offset : {0.000025f, 0.0001f, 0.0004f, 0.0015f, 0.005f, 0.015f})
	{
		Angles.push_back(Center + Offset);
		Angles.push_back(Center - Offset);
	}
	for(int i = 1; i <= 24; i++)
	{
		Angles.push_back(Center + Spread * i / 24);
		Angles.push_back(Center - Spread * i / 24);
	}
	vec2 Hit;
	int TeleNr = 0;
	if(pCollision->IntersectLineTeleHook(Pos + normalize(Delta) * Radius * 1.5f, Meet, &Hit, nullptr, &TeleNr))
	{
		const int X = round_to_int(Hit.x) / 32;
		const int Y = round_to_int(Hit.y) / 32;
		for(int x = 0; x < 2; x++)
			for(int y = 0; y < 2; y++)
			{
				const vec2 Corner = vec2((X + x) * 32.0f - 0.5f, (Y + y) * 32.0f - 0.5f) - Pos;
				const float Angle = std::atan2(Corner.y, Corner.x);
				for(float Offset : {0.0f, -0.0001f, 0.0001f, -0.0005f, 0.0005f})
					Angles.push_back(Angle + Offset);
			}
	}
	return Angles;
}

// Hook launch offset, per-tick segments, range clamp and hook-specific tiles
// mirror CCharacterCore::Tick. HitTest returns the first player caught, or -1.
// Teleport exits can be random; an unobserved exit is not claimed as a hit.
template<typename TOwnPosition, typename THitTest>
int TraceHook(const CCollision *pCollision, vec2 From, vec2 Direction, float PhysicalSize,
	float HookLength, float FireSpeed, TOwnPosition OwnPosition, THitTest HitTest)
{
	if(HookLength <= 0.0f || FireSpeed <= 0.0f)
		return -1;
	Direction = PacketDirection(Direction);
	vec2 Hook = From + Direction * PhysicalSize * 1.5f;
	const int Steps = std::clamp((int)std::ceil(HookLength / FireSpeed) + 4, 1, 100);
	for(int Tick = 0; Tick < Steps; Tick++)
	{
		const vec2 Base = OwnPosition(Tick);
		vec2 Next = Hook + Direction * FireSpeed;
		const bool Retract = distance(Base, Next) > HookLength;
		if(Retract)
			Next = Base + normalize(Next - Base) * HookLength;
		int TeleNr = 0;
		const int Tile = pCollision->IntersectLineTeleHook(Hook, Next, &Next, nullptr, &TeleNr);
		const int Player = HitTest(Hook, Next, Tick);
		if(Player >= 0)
			return Player;
		if(Tile != 0 || Retract)
			break;
		Hook = Next;
	}
	return -1;
}

} // namespace null_aim

#endif
