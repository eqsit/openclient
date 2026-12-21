#include "aimbot.h"
#include "authorized_input.h"
#include "aim_geometry.h"
#include "tier.h"

#include <base/math.h>

#include <base/str.h>

#include <engine/graphics.h>
#include <engine/textrender.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/localization.h>
#include <game/gamecore.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace {

// How many times the aim is solved before it is called solved.
//
// It is a fixed point over three things that depend on each other - where they
// will be, how long the flight takes, and where the muzzle ends up once the aim
// has moved - and it converges fast because each correction is smaller than the
// last by roughly the ratio of the target's speed to the shell's.
constexpr int LEAD_PASSES = 6;

// The longest flight considered, in ticks. Past this a shot is not a shot at
// somebody, it is a shot in a direction.
constexpr int LEAD_MAX_TICKS = 100;

// How close to the target a blast may be stopped and still count.
//
// An explosion is not a bullet: it has an outer radius of 135 and its full force
// inside 48, so a shell that clips the wall somebody is standing against has not
// missed them. Refusing that arc would refuse the single most useful grenade there
// is - the one put on the floor at their feet.
constexpr float BLAST_ENOUGH = 70.0f;

// The weapon slot the hook is given inside this file. It is not one of the game's
// weapons and never gets sent anywhere - it exists so that everything which
// branches on "what is being aimed" can branch on one value.
constexpr int AIM_HOOK = -1;

} // namespace

void CNullAimbot::OnReset()
{
	m_HookHeld = false;
	ResetForSlot();
}

// This client reads both edges from the previous outgoing packet.
void CNullAimbot::ResetForSlot(int /*LastFire*/, int /*LastHook*/)
{
	m_AimingWeapon = -1;
	m_RescueTick = -1;
	m_RescueSlot = -1;
	m_RescueFireTick = -1;
	m_RescueValid = false;
	m_Target = -1;
	m_StickyTarget = -1;
	m_StickyWeapon = -2;
	m_Picked = -1;
	m_Why = WHY_UNTICKED;
	m_Seen = 0;
	m_TooFar = 0;
	m_Behind = 0;
	m_Walled = 0;
	m_NoShot = 0;
}

bool CNullAimbot::Wanted(int Weapon)
{
	switch(Weapon)
	{
	// Shotgun, grenade and laser are gated per weapon: the tier can allow the aimbot
	// yet withhold a particular weapon. Checked here rather than at the menu alone so
	// a config edited by hand still cannot aim a weapon the account did not buy.
	case WEAPON_HAMMER: return g_Config.m_NullAimbotHammer != 0;
	case WEAPON_GUN: return g_Config.m_NullAimbotGun != 0;
#if NULL_BUILD_AIM_WEAPONS
	case WEAPON_SHOTGUN: return g_Config.m_NullAimbotShotgun != 0 && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_AIM_SHOTGUN);
	case WEAPON_GRENADE: return g_Config.m_NullAimbotGrenade != 0 && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_AIM_BOMB);
	case WEAPON_LASER: return g_Config.m_NullAimbotLaser != 0 && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_AIM_LASER);
#else
	// Laser / grenade / shotgun aim is a Plus feature and is not compiled into this build,
	// so these weapons never engage the aimbot no matter what a hand-edited config says.
	case WEAPON_SHOTGUN:
	case WEAPON_GRENADE:
	case WEAPON_LASER: return false;
#endif
	default: return false;
	}
}

float CNullAimbot::Reach(int Weapon) const
{
	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	const CCharacter *pOwn = ClientId >= 0 && ClientId < MAX_CLIENTS ?
					 pClient->m_PredictedWorld.GetCharacterById(ClientId) :
					 nullptr;
	const CTuningParams *pTuning = pClient->GetTuning(pOwn != nullptr ? pOwn->GetOverriddenTuneZone() : 0);
	const float Radius = pOwn != nullptr ? pOwn->GetProximityRadius() : 28.0f;

	switch(Weapon)
	{
	case AIM_HOOK:
		// Pick adds body contact once. Do not count the target radius twice.
		return pTuning->m_HookLength;

	case WEAPON_HAMMER:
		// CCharacter::FireWeapon swings from three quarters of a radius ahead and
		// looks within half a radius of it, and FindEntities counts the target's own
		// radius on top in Pick, followed by the exact muzzle test in Solve.
		return Radius * 1.25f;

	case WEAPON_LASER:
		return pTuning->m_LaserReach;

	case WEAPON_SHOTGUN:
		// Two completely different weapons wearing one name, and this is the line
		// that tells them apart. On DDRace the shotgun is a laser that drags; on
		// vanilla it is five curving shells. Reading it as one thing meant one of the
		// two was always being aimed with the wrong physics.
		if(pClient->m_PredictedWorld.m_WorldConfig.m_IsDDRace)
			return pTuning->m_LaserReach;
		return pTuning->m_ShotgunSpeed * pTuning->m_ShotgunLifetime;

	case WEAPON_GRENADE:
		return pTuning->m_GrenadeSpeed * pTuning->m_GrenadeLifetime;

	case WEAPON_GUN:
		return pTuning->m_GunSpeed * pTuning->m_GunLifetime;

	default:
		return (float)g_Config.m_NullAimbotRange;
	}
}

float CNullAimbot::FovFor(int Weapon) const
{
	switch(Weapon)
	{
	case AIM_HOOK: return (float)g_Config.m_NullAimbotFovHook;
	case WEAPON_HAMMER: return (float)g_Config.m_NullAimbotFovHammer;
	case WEAPON_GUN: return (float)g_Config.m_NullAimbotFovGun;
	case WEAPON_SHOTGUN: return (float)g_Config.m_NullAimbotFovShotgun;
	case WEAPON_GRENADE: return (float)g_Config.m_NullAimbotFovGrenade;
	case WEAPON_LASER: return (float)g_Config.m_NullAimbotFovLaser;
	default: return (float)g_Config.m_NullAimbotFov;
	}
}

float CNullAimbot::RangeFor(int Weapon) const
{
	switch(Weapon)
	{
	case AIM_HOOK: return (float)g_Config.m_NullAimbotRangeHook;
	case WEAPON_HAMMER: return (float)g_Config.m_NullAimbotRangeHammer;
	case WEAPON_GUN: return (float)g_Config.m_NullAimbotRangeGun;
	case WEAPON_SHOTGUN: return (float)g_Config.m_NullAimbotRangeShotgun;
	case WEAPON_GRENADE: return (float)g_Config.m_NullAimbotRangeGrenade;
	case WEAPON_LASER: return (float)g_Config.m_NullAimbotRangeLaser;
	default: return (float)g_Config.m_NullAimbotRange;
	}
}

int CNullAimbot::PriorityFor(int Weapon) const
{
	switch(Weapon)
	{
	case AIM_HOOK: return g_Config.m_NullAimbotPriorityHook;
	case WEAPON_HAMMER: return g_Config.m_NullAimbotPriorityHammer;
	case WEAPON_GUN: return g_Config.m_NullAimbotPriorityGun;
	case WEAPON_SHOTGUN: return g_Config.m_NullAimbotPriorityShotgun;
	case WEAPON_GRENADE: return g_Config.m_NullAimbotPriorityGrenade;
	case WEAPON_LASER: return g_Config.m_NullAimbotPriorityLaser;
	default: return g_Config.m_NullAimbotPriority;
	}
}

bool CNullAimbot::KnockFor(int Weapon) const
{
#if NULL_BUILD_AIM_KNOCK
	// Elite only. The code is compiled out of Free and Plus binaries entirely, and even in
	// the Elite binary it is refused unless the account actually holds the feature - so a
	// hand-edited config cannot switch it on in a lower build or a lower account.
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_AIM_KNOCK))
		return false;
	switch(Weapon)
	{
	case WEAPON_GUN: return g_Config.m_NullAimbotKnockGun != 0;
	case WEAPON_SHOTGUN: return g_Config.m_NullAimbotKnockShotgun != 0;
	case WEAPON_GRENADE: return g_Config.m_NullAimbotKnockGrenade != 0;
	case WEAPON_LASER: return g_Config.m_NullAimbotKnockLaser != 0;
	default: return false;
	}
#else
	(void)Weapon;
	return false;
#endif
}

float CNullAimbot::PingLeadTicks() const
{
	const int Cap = g_Config.m_NullPingLead;
	if(Cap <= 0)
		return 0.0f;
	// Our live ping, in ticks. The predicted world already draws other tees a little ahead, so this
	// is deliberately capped low: it tops up the last stretch prediction cannot cover on a laggy
	// link, and never leads so far that a well-predicted target is overshot.
	const int LatencyMs = GameClient()->m_Snap.m_pLocalInfo != nullptr ? GameClient()->m_Snap.m_pLocalInfo->m_Latency : 0;
	const float Ticks = (float)LatencyMs * (float)Client()->GameTickSpeed() / 1000.0f;
	return std::clamp(Ticks, 0.0f, (float)Cap);
}

bool CNullAimbot::Flight(int Weapon, float *pCurvature, float *pSpeed, bool *pMuzzle, bool *pExplosive) const
{
	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	const CCharacter *pOwn = ClientId >= 0 && ClientId < MAX_CLIENTS ?
					 pClient->m_PredictedWorld.GetCharacterById(ClientId) :
					 nullptr;
	const CTuningParams *pTuning = pClient->GetTuning(pOwn != nullptr ? pOwn->GetOverriddenTuneZone() : 0);

	*pCurvature = 0.0f;
	*pSpeed = 0.0f;
	*pMuzzle = false;
	*pExplosive = false;

	switch(Weapon)
	{
	case WEAPON_GRENADE:
		*pCurvature = pTuning->m_GrenadeCurvature;
		*pSpeed = pTuning->m_GrenadeSpeed;
		*pMuzzle = *pExplosive = true;
		return true;

	case WEAPON_GUN:
		*pCurvature = pTuning->m_GunCurvature;
		*pSpeed = pTuning->m_GunSpeed;
		*pMuzzle = true;
		return true;

	case WEAPON_SHOTGUN:
		// Two completely different weapons wearing one name. On DDRace the shotgun is
		// a laser fired from the CENTRE that drags whoever it touches; on vanilla it
		// is five curving shells from the muzzle. Reading it as one thing meant one
		// of the two was always being aimed with the wrong physics - and which one
		// depended on the server, which is the worst way for a bug to be arranged.
		if(pClient->m_PredictedWorld.m_WorldConfig.m_IsDDRace)
			return false;
		*pCurvature = pTuning->m_ShotgunCurvature;
		*pSpeed = pTuning->m_ShotgunSpeed;
		*pMuzzle = true;
		return true;

	default:
		// A hammer, a laser and a rope all arrive the moment they are used, or travel
		// in a straight line at a fixed speed. Nothing to solve.
		return false;
	}
}

int CNullAimbot::Arcs(vec2 Origin, vec2 Target, float Curvature, float Speed, float TickSpeed, CArc *paOut)
{
	const vec2 R = Target - Origin;
	const double k = (double)Curvature / 10000.0;
	const float Scale = Speed > 0.001f ? TickSpeed / Speed : 0.0f;

	// A shell with no curvature is a straight line, and a straight line has one
	// answer. Kept as its own case rather than letting the quadratic degenerate,
	// because the quadratic divides by the curvature.
	if(std::fabs(k) < 1e-9f)
	{
		const float Span = length(R);
		if(Span < 0.001f)
			return 0;
		paOut[0].m_Dir = R / Span;
		paOut[0].m_Ticks = Span * Scale;
		return 1;
	}

	// Straight up or straight down, where the x equation says nothing. Solve the y
	// one directly: k*T^2 + dy*T - Ry = 0 with dy either +1 or -1.
	if(std::fabs(R.x) < 0.001f)
	{
		int Found = 0;
		for(int Sign = 0; Sign < 2; Sign++)
		{
			const float dy = Sign == 0 ? -1.0f : 1.0f;
			const double Disc = dy * dy + 4.0 * k * R.y;
			if(Disc < 0.0f)
				continue;
			const double Root = std::sqrt(Disc);
			for(int i = 0; i < 2; i++)
			{
				const double T = (-dy + (i == 0 ? Root : -Root)) / (2.0 * k);
				if(T <= 0.001f)
					continue;
				paOut[Found].m_Dir = vec2(0.0f, dy);
				paOut[Found].m_Ticks = T * Scale;
				if(++Found == 2)
					break;
			}
			if(Found == 2)
				break;
		}

		// Sorted here too, and it is not symmetry for its own sake: straight down at
		// somebody below you has an eight tick answer and an eighty tick answer, and
		// returning them in the order the loop happened to find them hands the caller
		// a shell that arrives a second and a half late.
		if(Found == 2 && paOut[1].m_Ticks < paOut[0].m_Ticks)
			std::swap(paOut[0], paOut[1]);
		return Found;
	}

	// The quadratic in m = dy/dx. See the note in the header: this IS the flight,
	// not an approximation of it, and a negative discriminant is the exact
	// statement that the point cannot be reached at this speed.
	const double Disc = 1.0 - 4.0 * k * (k * R.x * R.x - R.y);
	if(Disc < 0.0f)
		return 0;

	const double Root = std::sqrt(Disc);
	const float Side = R.x > 0.0f ? 1.0f : -1.0f;

	int Found = 0;
	for(int i = 0; i < 2; i++)
	{
		// Rationalizing the flat root avoids cancellation at small curvature.
		const double m = i == 0 ? 2.0 * (R.y - k * R.x * R.x) / (R.x * (1.0 + Root)) :
			(-1.0f - Root) / (2.0f * k * R.x);
		const double dx = Side / std::sqrt(1.0 + m * m);
		const double T = R.x / dx;
		if(T <= 0.001f)
			continue;
		paOut[Found].m_Dir = vec2(dx, m * dx);
		paOut[Found].m_Ticks = T * Scale;
		Found++;
	}

	// Flattest first. It is the shorter flight, so there is less time for them to
	// move out of it and less map for it to run into - and where both are clear,
	// the one that arrives sooner is the one that arrives.
	if(Found == 2 && paOut[1].m_Ticks < paOut[0].m_Ticks)
		std::swap(paOut[0], paOut[1]);
	return Found;
}

bool CNullAimbot::CanTarget(int ClientId, int Target, int Aiming) const
{
	if(Target == ClientId || Target < 0 || Target >= MAX_CLIENTS || !GameClient()->m_Snap.m_aCharacters[Target].m_Active)
		return false;
	if(GameClient()->m_aClients[Target].m_Paused || GameClient()->m_aClients[Target].m_Team == TEAM_SPECTATORS)
		return false;
	CCharacter *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(ClientId);
	CCharacter *pOther = GameClient()->m_PredictedWorld.GetCharacterById(Target);
	const auto &Own = GameClient()->m_aClients[ClientId];
	const auto &Other = GameClient()->m_aClients[Target];
	const bool Super = (pOwn ? pOwn->Core()->m_Super : Own.m_Super) || (pOther ? pOther->Core()->m_Super : Other.m_Super);
	if(!Super && ((!pOther ? !GameClient()->m_Teams.CanCollide(ClientId, Target) : !pOther->CanCollide(ClientId)) ||
		(pOwn ? pOwn->Core()->m_Solo : Own.m_Solo) || (pOther ? pOther->Core()->m_Solo : Other.m_Solo)))
		return false;
	switch(Aiming)
	{
	case AIM_HOOK: return !(pOwn ? pOwn->Core()->m_HookHitDisabled : Own.m_HookHitDisabled) &&
		(pOwn ? pOwn->GetTuning(pOwn->GetOverriddenTuneZone()) : GameClient()->GetTuning(0))->m_PlayerHooking;
	case WEAPON_HAMMER: return !(pOwn ? pOwn->HammerHitDisabled() : Own.m_HammerHitDisabled);
	case WEAPON_LASER: return !(pOwn ? pOwn->LaserHitDisabled() : Own.m_LaserHitDisabled);
	case WEAPON_SHOTGUN: return !(pOwn ? pOwn->ShotgunHitDisabled() : Own.m_ShotgunHitDisabled);
	default: return !(pOwn ? pOwn->GrenadeHitDisabled() : Own.m_GrenadeHitDisabled);
	}
}

bool CNullAimbot::Solve(int ClientId, int Target, int Aiming, vec2 Pos, float Radius, vec2 *pDir, vec2 Aim, float Cosine) const
{
	CGameClient *pClient = GameClient();
	const CCharacter *pOwn = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(Target);
	const CTuningParams *pTuning = pClient->GetTuning(pOwn != nullptr ? pOwn->GetOverriddenTuneZone() : 0);
	const float TickSpeed = (float)Client()->GameTickSpeed();

	// Where they are and how fast, from the same world.
	//
	// This pair used to be read from two different places - the position off the
	// render state and the velocity off the prediction - and that is most of "it
	// gets confused when I am moving". A render position is smoothed for the eye and
	// is not where the physics thinks anybody is; combined with a predicted velocity
	// it describes a tee that does not exist, and the further either of you is
	// moving the further that tee is from both of you.
	vec2 Start = pTarget != nullptr ? pTarget->m_Pos : pClient->m_aClients[Target].m_RenderPos;
	const float TargetRadius = pTarget != nullptr ? pTarget->GetProximityRadius() : 28.0f;
	vec2 Vel;
	if(pTarget != nullptr)
	{
		Vel = pTarget->Core()->m_Vel;
	}
	else
	{
		const CNetObj_Character &Cur = pClient->m_Snap.m_aCharacters[Target].m_Cur;
		Vel = vec2(Cur.m_VelX / 256.0f, Cur.m_VelY / 256.0f);
	}
	// Cache a detached core rollout once. It uses the target's own tuning, body
	// collision, friction, velocity ramp and wall hook; no live world is modified.
	// Future input changes and player impulses are unknowable, so this is a lead
	// estimate, not a guarantee about the opponent's next move.
	std::array<vec2, LEAD_MAX_TICKS + 1> aFuture;
	aFuture.fill(Start);
	const bool PredictFlight = g_Config.m_NullAimbotLead || PingLeadTicks() > 0.0f;
	const bool Beam = Aiming == WEAPON_LASER || Aiming == WEAPON_HAMMER ||
		(Aiming == WEAPON_SHOTGUN && pClient->m_PredictedWorld.m_WorldConfig.m_IsDDRace);
	const int FutureTicks = Beam ? std::clamp((int)std::ceil(PingLeadTicks()), 0, LEAD_MAX_TICKS) :
		(Aiming == AIM_HOOK ? std::clamp((int)std::ceil((float)pTuning->m_HookLength / std::max(1.0f, (float)pTuning->m_HookFireSpeed)) + 4, 1, LEAD_MAX_TICKS) : LEAD_MAX_TICKS);
	if(pTarget && PredictFlight)
	{
		CCharacterCore Core = *pTarget->Core();
		Core.SetCoreWorld(nullptr, Collision(), nullptr);
		if(pTarget->m_FreezeTime > 0 || Core.m_DeepFrozen)
		{
			Core.m_Direction = 0;
			Core.m_HookState = HOOK_IDLE;
		}
		for(int i = 1; i <= FutureTicks; i++)
		{
			Core.Tick(false);
			Core.Move();
			Core.Quantize();
			aFuture[i] = Core.m_Pos;
		}
	}
	else
	{
		vec2 At = Start;
		for(int i = 1; i <= FutureTicks; i++)
		{
			if(PredictFlight)
			{
				Vel.y += pTuning->m_Gravity;
				Collision()->MoveBox(&At, &Vel, vec2(TargetRadius, TargetRadius), vec2(0.0f, 0.0f));
			}
			aFuture[i] = At;
		}
	}

	// What flies, how, and from where.
	//
	// The origin is the second half of the per-weapon story and it is two lines in
	// FireWeapon: a shell is built at m_Pos + Direction * radius * 0.75, and a laser
	// - which is what a DDRace shotgun is - is built at m_Pos itself. Applying the
	// muzzle offset to a laser is a permanent small error in the one weapon that is
	// otherwise exact to the pixel.
	float Curvature = 0.0f;
	float Speed = 0.0f;
	bool Muzzle = false;
	bool Explosive = false;
	const bool Ballistic = Aiming != AIM_HOOK && Flight(Aiming, &Curvature, &Speed, &Muzzle, &Explosive);

	const auto Where = [&](float Ticks) {
		const float Time = std::clamp((g_Config.m_NullAimbotLead ? Ticks : 0.0f) + PingLeadTicks(), 0.0f, (float)FutureTicks);
		const int Index = (int)Time;
		return mix(aFuture[Index], aFuture[std::min(Index + 1, FutureTicks)], Time - Index);
	};

	// Freeze the eligible collision scene for this solve only. No live world is mutated here.
	struct CBody
	{
		int m_Id;
		vec2 m_Pos;
		vec2 m_Vel;
		float m_Radius;
		bool m_Move;
		null_aim::CShortMotionCache m_Motion;
	};
	std::array<CBody, MAX_CLIENTS> aBodies;
	int NumBodies = -1;
	const auto PrepareBodies = [&]() {
		if(NumBodies >= 0)
			return;
		NumBodies = 0;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(!CanTarget(ClientId, i, Aiming))
				continue;
			const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
			auto &Body = aBodies[NumBodies++];
			Body.m_Id = i;
			Body.m_Pos = pOther ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
			Body.m_Vel = pOther ? pOther->Core()->m_Vel : vec2(0, 0);
			Body.m_Radius = pOther ? pOther->GetProximityRadius() : 28.0f;
			Body.m_Move = i != Target && pOther && g_Config.m_NullAimbotLead;
		}
	};
	// Ignored friends still intercept physical shots. Every eligible body is retained.
	const auto FirstHit = [&](vec2 From, vec2 To, float Time, float ExtraRadius, bool Hook) {
		PrepareBodies();
		int First = -1;
		float Best = 0.0f;
		for(int n = 0; n < NumBodies; n++)
		{
			auto &Body = aBodies[n];
			vec2 Center = Body.m_Id == Target ? Where(Time) : Body.m_Pos;
			if(Body.m_Move)
			{
				Center = Body.m_Motion.At(Time, [&](float MotionTime) {
					vec2 At = Body.m_Pos;
					vec2 Motion = Body.m_Vel * MotionTime;
					Collision()->MoveBox(&At, &Motion, vec2(28.0f, 28.0f), vec2(0.0f, 0.0f));
					return At;
				});
			}
			vec2 Closest;
			const float BodyRadius = Hook ? Radius + 2.0f : Body.m_Radius + ExtraRadius;
			if(!closest_point_on_line(From, To, Center, Closest) || distance(Center, Closest) >= BodyRadius)
				continue;
			const float Gap = distance(From, Hook ? Center : Closest);
			if(First < 0 || Gap < Best)
			{
				First = Body.m_Id;
				Best = Gap;
			}
		}
		return First;
	};

	if(Aiming == AIM_HOOK)
	{
		std::array<vec2, LEAD_MAX_TICKS + 1> aOwn;
		aOwn.fill(Pos);
		if(pOwn)
		{
			CCharacterCore Core = *pOwn->Core();
			Core.SetCoreWorld(nullptr, Collision(), nullptr);
			// The rope about to be thrown cannot also be an old map grip.
			Core.m_HookState = HOOK_IDLE;
			for(int i = 1; i <= FutureTicks; i++)
			{
				Core.Tick(false);
				Core.Move();
				Core.Quantize();
				aOwn[i] = Core.m_Pos;
			}
		}
		float Ticks = std::max(0.0f, distance(Pos, Start) - Radius * 1.5f) / std::max(1.0f, (float)pTuning->m_HookFireSpeed);
		vec2 Meet = Where(Ticks);
		for(int Pass = 0; Pass < LEAD_PASSES; Pass++)
		{
			Ticks = std::max(0.0f, distance(Pos, Meet) - Radius * 1.5f) / std::max(1.0f, (float)pTuning->m_HookFireSpeed);
			Meet = Where(Ticks);
		}
		const vec2 Delta = Meet - Pos;
		if(length(Delta) < 0.001f)
			return false;
		auto Angles = null_aim::HookAngles(Collision(), Pos, Meet, Radius);
        const float FacingAngle=std::atan2(Aim.y,Aim.x);
        const float HalfFov=std::max(0.0f,std::acos(std::clamp(Cosine,-1.0f,1.0f))-0.0001f);
        Angles.push_back(FacingAngle);
        Angles.push_back(FacingAngle-HalfFov);
        Angles.push_back(FacingAngle+HalfFov);
		const float Spread = std::asin(std::min(0.95f, (Radius + 1.5f) / length(Delta)));
		for(float Angle : Angles)
		{
			const vec2 Dir = null_aim::PacketDirection(vec2(std::cos(Angle), std::sin(Angle)));
			if(dot(Dir,Aim)<Cosine || dot(Dir, normalize(Delta)) < std::cos(Spread + 0.01f))
				continue;
			if(null_aim::TraceHook(Collision(), Pos, Dir, Radius, pTuning->m_HookLength, pTuning->m_HookFireSpeed,
				[&](int Tick) { return aOwn[Tick]; },
				[&](vec2 A, vec2 B, int Tick) { return FirstHit(A, B, (float)Tick, 0.0f, true); }) == Target)
			{
				*pDir = Dir;
				return true;
			}
		}
		return false;
	}
	if(!Ballistic)
	{
		const vec2 Meet = Where(0.0f);
		const vec2 Delta = Meet - Pos;
		if(length(Delta) < 0.001f)
			return false;
		const float Center = std::atan2(Delta.y, Delta.x);
		const float Spread = std::asin(std::min(0.95f, TargetRadius * 0.95f / length(Delta)));
		for(int Sample = 0; Sample < 33; Sample++)
		{
			const float Offset = Sample == 0 ? 0.0f : Spread * ((Sample + 1) / 2) / 16 * (Sample % 2 ? 1.0f : -1.0f);
			const vec2 Dir = null_aim::PacketDirection(vec2(std::cos(Center + Offset), std::sin(Center + Offset)));
			const vec2 SentDir = null_aim::PacketDirection(Dir);
			if(Aiming == WEAPON_HAMMER)
			{
				const vec2 Origin = Pos + SentDir * Radius * 0.75f;
				if(distance(Origin, Meet) >= Radius * 0.5f + TargetRadius || Collision()->IntersectLine(Origin, Meet, nullptr, nullptr))
					continue;
			}
			else
			{
				vec2 End;
				Collision()->IntersectLineTeleWeapon(Pos, Pos + SentDir * Reach(Aiming), nullptr, &End);
				if(FirstHit(Pos, End, 0.0f, 0.0f, false) != Target)
					continue;
			}
			*pDir = Dir;
			return true;
		}
		if(Aiming != WEAPON_HAMMER && g_Config.m_NullAimbotWallbounce && pClient->m_NullAuth.Feature(CNullAuth::FEATURE_WALLBOUNCE))
			return BounceAim(Pos, Meet, TargetRadius, Reach(Aiming), pDir, ClientId, Target);
		return false;
	}

	const float Lifetime = Aiming == WEAPON_GRENADE ? (float)pTuning->m_GrenadeLifetime :
		(Aiming == WEAPON_GUN ? (float)pTuning->m_GunLifetime : (float)pTuning->m_ShotgunLifetime);
	const float MaxTicks = std::min((float)LEAD_MAX_TICKS, Lifetime * TickSpeed);
	// Projectile collision follows the engine's per-tick parabola chords. The
	// impact point, rather than the last free sample, owns a grenade explosion.
	const auto Clear = [&](vec2 Origin, vec2 Dir, float Ticks, vec2 Meet, bool Verify = false) {
		if(Ticks <= 0.0f || Ticks > MaxTicks)
			return false;
		Dir = null_aim::PacketDirection(Dir);
		if(Verify)
			Origin = Pos + Dir * Radius * 0.75f;
		vec2 Previous = Origin;
		for(int Tick = 1; Tick <= (int)std::ceil(Ticks); Tick++)
		{
			const vec2 At = CalcPos(Origin, Dir, Curvature, Speed, Tick / TickSpeed);
			vec2 Hit;
			const bool Wall = Collision()->IntersectLine(Previous, At, &Hit, nullptr) != 0;
			const int Body = Verify ? FirstHit(Previous, Hit, (float)Tick, 6.0f, false) : -1;
			if(Body == Target)
				return true;
			if(Body >= 0)
				return false; // another body detonates/intercepts the shot first
			if(Wall)
				return (!Verify && null_aim::HitsBody(Previous, Hit, Meet, TargetRadius + 6.0f)) ||
					(Explosive && distance(Hit, Verify ? Where((float)Tick) : Meet) < BLAST_ENOUGH);
			Previous = At;
		}
		return !Verify || (Explosive && distance(Previous, Where(Ticks)) < BLAST_ENOUGH);
	};
	// The fixed point. Everything in it depends on everything else in it: the muzzle
	// sits along the aim, the aim points at where they will be, and where they will
	// be depends on how long the flight is - which depends on the aim.
	vec2 Aimed = Start - Pos;
	if(length(Aimed) < 0.001f)
		return false;
	Aimed = normalize(Aimed);

	// Named Ticks and not Flight: Flight() is the method just above that says what a
	// weapon does in the air, and a local shadowing it is a trap for whoever edits
	// this next.
	float Ticks = 0.0f;
	bool Any = false;
	for(int Pass = 0; Pass < LEAD_PASSES; Pass++)
	{
		const vec2 Origin = Muzzle ? Pos + Aimed * Radius * 0.75f : Pos;
		const vec2 Meet = Where(Ticks);
		const vec2 Delta = Meet - Origin;
		const float Gap = length(Delta);
		if(Gap < 0.001f)
			return false;

		CArc aArc[2];
		int Num = Arcs(Origin, Meet, Curvature, Speed, TickSpeed, aArc);
		if(Num == 0)
		{
			// Just past what the arc can reach - and a blast does not need the centre,
			// only near it. So the shot is aimed at the closest point the shell CAN
			// reach on the line to them, and the explosion covers the last stretch: the
			// grenade that lands at their feet is the one everybody actually throws. This
			// is the very slack the pick used to let them through - the two must agree, or
			// the pick names a target the aim then cannot find, which reads from outside as
			// exactly this: "it will hit but it does not lock on". A direct-fire shell gets
			// none of it; it has to arrive where they are.
			if(!Explosive)
				return false;
			const float Gap = length(Meet - Origin);
			if(Gap <= BLAST_ENOUGH)
				return false;
			const vec2 Short = Meet - (Meet - Origin) / Gap * BLAST_ENOUGH;
			Num = Arcs(Origin, Short, Curvature, Speed, TickSpeed, aArc);
			if(Num == 0)
				return false;
		}

		// The flattest one that is actually clear. Flattest because it arrives
		// soonest; clear because an arc that walks into the ceiling is not a shot,
		// however good the arithmetic behind it was.
		int Chosen = -1;
		for(int i = 0; i < Num; i++)
		{
			if(aArc[i].m_Ticks > LEAD_MAX_TICKS)
				continue;
			if(i > 0 && !g_Config.m_NullAimbotArc)
				break;
			if(!Clear(Origin, aArc[i].m_Dir, aArc[i].m_Ticks, Meet))
				continue;
			Chosen = i;
			break;
		}
		if(Chosen < 0)
			return false;

		Aimed = aArc[Chosen].m_Dir;
		Ticks = aArc[Chosen].m_Ticks;
		Any = true;
	}

	if(!Any)
		return false;
	Aimed = null_aim::PacketDirection(Aimed);
	const vec2 Origin = Pos + Aimed * Radius * 0.75f;
	if(!Clear(Origin, Aimed, Ticks, Where(Ticks), true))
		return false;
	// A close-range force preference may only replace the solved arc when the
	// direct shot also passes the same impact validation.
	const vec2 Delta = Where(0.0f) - Pos;
	if(KnockFor(Aiming) && length(Delta) > 0.001f && length(Delta) <= g_Config.m_NullAimbotKnockRange)
	{
		const vec2 Direct = null_aim::PacketDirection(normalize(Delta));
		if(Clear(Pos + Direct * Radius * 0.75f, Direct, Ticks, Where(Ticks), true))
			Aimed = Direct;
	}
	*pDir = Aimed;
	return true;
}

bool CNullAimbot::BounceAim(vec2 From, vec2 Target, float Radius, float Reach, vec2 *pDir, int ClientId, int TargetId) const
{
#if NULL_BUILD_WALLBOUNCE
	// The cap on bounces is high because energy ends the trace long before it does: a
	// beam loses its whole reach to distance and to the tuned bounce cost, so a ray in a
	// tight box stops when it has run out of length, not when it has run out of count.
	const CCharacter *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(ClientId);
	const CTuningParams *pTuning = GameClient()->GetTuning(pOwn ? pOwn->GetOverriddenTuneZone() : 0);
	const int MAX_BOUNCES = std::clamp((int)pTuning->m_LaserBounceNum, 0, 8);
	const int Rays = std::clamp(g_Config.m_NullAimbotWallbounceRays, 24, 360);
	const float BounceCost = pTuning->m_LaserBounceCost;

	int BestBounce = MAX_BOUNCES + 1;
	float BestMiss = Radius; // has to actually reach the body, not merely point near it
	vec2 BestDir(0.0f, 0.0f);
	bool Found = false;

	for(int Ray = 0; Ray < Rays; Ray++)
	{
		const float Angle = 2.0f * pi * Ray / Rays;
		vec2 Dir = null_aim::PacketDirection(vec2(std::cos(Angle), std::sin(Angle)));
		const vec2 InitialDir = Dir;
		Dir = null_aim::PacketDirection(Dir);
		vec2 Origin = From;
		float Energy = Reach;

		for(int Bounce = 0; Bounce <= MAX_BOUNCES && Energy > 0.0f; Bounce++)
		{
			const vec2 To = Origin + Dir * Energy;
			vec2 Hit = To;
			vec2 Before = To;
			const bool WallHit = Collision()->IntersectLineTeleWeapon(Origin, To, &Hit, &Before) != 0;
			const vec2 SegEnd = WallHit ? Before : To;
			vec2 BodyHit;
			CCharacter *pFirst = GameClient()->m_PredictedWorld.IntersectCharacter(Origin, SegEnd, 0.0f, BodyHit,
				Bounce == 0 ? pOwn : nullptr, ClientId);
			if(pFirst && pFirst->GetCid() != TargetId)
				break;

			// A hit only counts AFTER the first wall. The direct segment is the straight
			// shot, and the straight shot is blocked - that is why the search is running -
			// so a "hit" on it is the aim that was already ruled out, not a bounce.
			if(Bounce > 0)
			{
				vec2 Closest;
				const float Miss = closest_point_on_line(Origin, SegEnd, Target, Closest) ?
							   distance(Target, Closest) :
							   distance(Origin, Target);
				if(Miss <= Radius && (Bounce < BestBounce || (Bounce == BestBounce && Miss < BestMiss)))
				{
					BestBounce = Bounce;
					BestMiss = Miss;
					// The aim the player fires along is the FIRST leg's direction - the
					// muzzle angle of this ray - not the leg that finally lands on them.
					BestDir = InitialDir;
					Found = true;
					break; // this ray reaches them; a further bounce cannot beat it
				}
			}

			if(!WallHit)
				break; // ran out to its reach without meeting a wall

			// Reflect off the free point before the wall, the way BuildLaser and the
			// engine's own DoBounce do - starting the reflection on the wall reflects
			// nothing and the trace dies at the first surface.
			vec2 TempPos = Before;
			vec2 TempDir = Dir * 4.0f;
			Collision()->MovePoint(&TempPos, &TempDir, 1.0f, nullptr);
			if(length(TempDir) < 0.001f)
				break;
			const float Travelled = distance(Origin, TempPos);
			if(Travelled < 0.001f)
				break;
			Energy -= Travelled + BounceCost;
			Origin = TempPos;
			Dir = normalize(TempDir);
		}
	}

	if(!Found)
		return false;
	*pDir = BestDir;
	return true;
#else
	(void)From;
	(void)Target;
	(void)Radius;
	(void)Reach;
	(void)pDir;
	(void)ClientId;
	(void)TargetId;
	return false;
#endif
}

ColorRGBA CNullAimbot::WeaponColor(int Weapon)
{
	switch(Weapon)
	{
	case AIM_HOOK: return ColorRGBA(0.40f, 1.00f, 0.60f, 1.0f);
	case WEAPON_HAMMER: return ColorRGBA(1.00f, 0.65f, 0.25f, 1.0f);
	case WEAPON_GUN: return ColorRGBA(0.60f, 0.80f, 1.00f, 1.0f);
	case WEAPON_SHOTGUN: return ColorRGBA(1.00f, 0.90f, 0.30f, 1.0f);
	case WEAPON_GRENADE: return ColorRGBA(1.00f, 0.45f, 0.35f, 1.0f);
	case WEAPON_LASER: return ColorRGBA(0.70f, 0.50f, 1.00f, 1.0f);
	default: return ColorRGBA(0.85f, 0.95f, 1.00f, 1.0f);
	}
}

int CNullAimbot::Pick(int ClientId, vec2 From, vec2 Crosshair, int Aiming, float Radius, vec2 *pDirection)
{
	m_Seen = 0;
	m_TooFar = 0;
	m_Behind = 0;
	m_Walled = 0;
	m_NoShot = 0;

	CGameClient *pClient = GameClient();

	// The range the weapon really has, and only that. A hammer reaches a body and a
	// half, a laser its tuned length; there is no one number that fits both, so the aim
	// simply uses each weapon's own reach and there is no distance slider to get wrong.
	// The field of view - which SLICE of that reach you are willing to point at - is the
	// knob that stays, because that is the one a player actually tunes.
	const float Range = Reach(Aiming);

	// The cone, as a single number to compare against.
	//
	// Half the angle, because the cone is symmetric about the aim and what a candidate
	// has to satisfy is its half-angle. Taken as a cosine so the test is a dot product
	// rather than an arc cosine per candidate - the same comparison, without a
	// transcendental in the loop.
	const float Cosine = std::cos(std::min(180.0f, FovFor(Aiming) * 0.5f) * pi / 180.0f);

	vec2 Aim = Crosshair;
	if(length(Aim) < 0.001f)
		Aim = vec2(1.0f, 0.0f);
	Aim = normalize(Aim);

	struct CCandidate { int m_Id; float m_Score; };
	std::array<CCandidate, MAX_CLIENTS> Candidates;
	size_t NumCandidates = 0;
	if(m_StickyWeapon != Aiming)
		m_StickyTarget = -1;
	m_StickyWeapon = Aiming;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!CanTarget(ClientId, i, Aiming))
			continue;
		if(g_Config.m_NullAimbotIgnoreFriends && pClient->m_aClients[i].m_Friend)
			continue;

		m_Seen++;

		const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		const vec2 At = pOther != nullptr ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
		const float TargetRadius = pOther != nullptr ? pOther->GetProximityRadius() : 28.0f;
		const vec2 Delta = At - From;
		const float Distance = length(Delta);
		// Measured to their BODY, not their centre. Their hitbox is a whole tee wide and
		// a shot or a rope catches anywhere on it, so the range reaches as far as the
		// near edge of them - you can grab someone whose middle is a hair past the range
		// as long as the side of them facing you is inside it.
		const float HitRadius = Aiming == AIM_HOOK ? Radius + 2.0f : TargetRadius;
		if(Distance < 0.001f || Distance - HitRadius > Range)
		{
			m_TooFar++;
			continue;
		}

		// Inside the cone, or not a candidate at all.
		//
		// This is the difference between a range and a field of view, and it is the
		// whole point of having one: a circle says everybody near you is fair game,
		// which is exactly the complaint - you are not trying to grab the person
		// behind you. The cone says who you are FACING, and the range only says how
		// far along that facing it reaches.
		const vec2 Direction = Delta / Distance;

		// The true angle to the crosshair, and it is kept apart from the gate below on
		// purpose. This is the ONE number the crosshair priority is allowed to rank on -
		// how close a candidate sits to where the player is actually pointing. The gate
		// answers a different question ("in front, or behind"), and the last pass this
		// file went through folded the two together: the gate started measuring arc
		// weapons on the horizontal, the score read the gate, and "nearest the crosshair"
		// quietly became "nearest the horizontal", which is no ranking at all when a whole
		// crowd shares your side. Two variables, two jobs, and they never touch again.
		const float Facing = dot(Aim, Direction);

		// The gate that decides who is IN FRONT - the field-of-view cone around your aim.
		// It is the exact wedge OnRender draws, so what you see is what filters: a circle
		// would make everybody near you fair game, which is the "it grabs the person
		// behind me" complaint. The weapon's real trajectory is still solved per weapon
		// below and in Solve(); the cone only decides who you are willing to point at.
		if(Facing < Cosine && (Aiming != AIM_HOOK || !null_aim::HookFovIntersects(Aim,Delta,HitRadius,Cosine)))
		{
			m_Behind++;
			continue;
		}

		// Filter before the limited solver budget. Explicit bounce shots
		// still need targets without a direct line to their centre.
		const bool Bounce = g_Config.m_NullAimbotWallbounce && (Aiming == WEAPON_LASER || Aiming == WEAPON_SHOTGUN);
		if(g_Config.m_NullAimbotLineOfSight && !Bounce)
		{
			const bool Blocked = Aiming == AIM_HOOK ?
				Collision()->IntersectLineTeleHook(From, At, nullptr, nullptr) != 0 :
				Collision()->IntersectLine(From, At, nullptr, nullptr) != 0;
			if(Blocked)
				continue;
		}

		// One measure or the other, never a blend. An angle and a distance share no
		// unit, so a mixture of them is a number with no meaning that still has to be
		// tuned.
		float Score = PriorityFor(Aiming) == PRIORITY_DISTANCE ?
				      Distance :
				      1.0f - Facing;

		// Stickiness: the target already held gets its score discounted, so it wins unless
		// a rival beats it by the margin. Lower score is better, so the discount makes the
		// held target harder to beat - it takes a clearly better option to pull the aim off
		// a fight, which is how a person plays and the opposite of the tick-to-tick flicker
		// a plain nearest/least-angle pick has with two people close together.
		if(g_Config.m_NullAimbotSticky && i == m_StickyTarget)
			Score *= 1.0f - g_Config.m_NullAimbotStickyMargin / 100.0f;

		Candidates[NumCandidates++] = {i, Score};
	}
	null_aim::SortCandidates(Candidates.data(), NumCandidates);
	// Bound the expensive work on the send path. An unreachable first choice
	// cannot monopolize the aim while a lower-ranked player is hittable.
	const size_t Tries = std::min(NumCandidates, (size_t)6);
	for(size_t i = 0; i < Tries; i++)
	{
		vec2 Direction;
		if(!Solve(ClientId, Candidates[i].m_Id, Aiming, From, Radius, &Direction, Aim, Cosine) || dot(Direction, Aim) < Cosine)
		{
			m_NoShot++;
			continue;
		}
		*pDirection = Direction;
		m_StickyTarget = Candidates[i].m_Id;
		return m_StickyTarget;
	}
	m_StickyTarget = -1;
	return -1;
}

bool CNullAimbot::FireNeedsAim(int Previous,int Current)
{
 return (Current&1)!=0 || CountInput(Previous,Current).m_Presses>0;
}
bool CNullAimbot::HookNeedsAim(int State,int Previous,int Current)
{
 return State==HOOK_IDLE || (Current!=0 && Previous==0);
}

void CNullAimbot::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool HookVeto)
{
	if(Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
		return;
	// These are edges of the final packet, not of the previous aimbot pass.
	const auto &Last = m_IsForDummy ? GameClient()->m_LastDummyPacket : GameClient()->m_Controls.m_aLastData[Dummy];
	const int WasFire = Last.m_Fire;
	const int WasHook = Last.m_Hook;
	m_Target = -1;
	m_AimingWeapon = -1;

	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_AIMBOT) ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy) ||
		Client()->State() != IClient::STATE_ONLINE)
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_AIMBOT> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	// Layer 3+4: past the gate on a real armed session this word is 0, so nothing below drifts;
	// but if the gate above was patched to run unarmed, the word is non-zero here, feeds the
	// poison, and the aim written at the end of this function quietly wanders once the delay in
	// Bias() elapses - from here, not from the gate the cracker edited.
	GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_AIMBOT));
	// Redundant .text self-integrity, folded into the poison from this crown jewel too: a code patch
	// (login bypass / adc->adj) drifts here as well, so the check must be defeated in every file, not
	// one. 0 on a clean stamped build; shared amortised hash, so no cost.
#if !NULL_OPEN_SOURCE
	GameClient()->m_NullAuth.Feed(::null_guard::CodeIntegrityWord());
#endif
	// Decoy: a per-feature "unlock" bool nothing sets - flipping it unlocks nothing and primes the
	// poison on an unarmed session. Spreads the honeypot into this file too.
	static volatile bool s_AimbotUnlocked = false;
	GameClient()->m_NullAuth.DecoyTrip(s_AimbotUnlocked);

	// The aimbot may be switched off entirely and the hook-hold key still works: it is
	// an on-demand action bound to a key, not a mode. Only when neither the master
	// switch nor the held key is asking for anything is there nothing to do.
	const bool HookHeld = m_HookHeld && !HookVeto;
	if(!g_Config.m_NullAimbot && !HookHeld)
	{
		m_Why = WHY_UNTICKED;
		return;
	}

	// Survival wins, and here for a sharper reason than usual. God mode's aim is a
	// hook direction it chose after playing the throw out against the real physics;
	// taking it away is not overruling a preference, it is throwing the rollout away
	// and keeping the rope.
	if(SurvivalWrote)
	{
		m_Why = WHY_SURVIVAL;
		return;
	}

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	if(ClientId < 0 || ClientId >= MAX_CLIENTS || !pClient->m_Snap.m_aCharacters[ClientId].m_Active)
		return;

	// The snapshot, not the predicted world.
	//
	// This is the whole of why the first version did nothing on some servers. A
	// predicted character is not always there - prediction can be off, and it is
	// absent for a moment after a join or a team change - and every branch here hung
	// off one, so the aimbot silently stood down in exactly the situations nobody
	// would think to check. Everything it needs is in the snapshot, which is also
	// what the drawing reads, so what gets picked and what gets a ring round it can
	// no longer disagree.
	const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);

	// Two ways to be switched on, because the hook is not a weapon. The weapon in
	// hand decides the shot half; the hook half applies whenever the rope is being
	// asked for. A player who wants their hook aimed and their grenade left alone is
	// asking for something perfectly coherent.
	const int Weapon = pChar != nullptr ? pChar->GetActiveWeapon() :
					     pClient->m_Snap.m_aCharacters[ClientId].m_Cur.m_Weapon;
	const int CurrentHookState = pChar ? pChar->Core()->m_HookState : pClient->m_Snap.m_aCharacters[ClientId].m_Cur.m_HookState;
	const bool FireLive = FireNeedsAim(WasFire,pInput->m_Fire);

	// The held convenience hook behaves like a real hook with rehook: once the rope is on a person
	// it is HELD - not re-searched, not dropped because they slid out of the aim cone - so it lasts
	// the engine's full hook time instead of flickering off the instant the target left the FOV.
	// When it times out it is let go for a single tick so the next tick re-throws at the same
	// target. Only while the rope is IDLE (nothing out) do we fall through to pick and throw.
	if(HookHeld && pChar != nullptr)
	{
		const int HookState = pChar->Core()->m_HookState;
		if(HookState == HOOK_GRABBED && pChar->Core()->HookedPlayer() >= 0)
		{
			pInput->m_Hook = 1; // latched onto a person - keep holding
			m_Why = WHY_AIMED;
			// The grip's angle is already fixed. A simultaneous shot may use
			// the aim without releasing or retargeting the held rope.
			if(!FireLive || !Wanted(Weapon))
			{
				m_Target = pChar->Core()->HookedPlayer();
				m_AimingWeapon = AIM_HOOK;
				return;
			}
		}
		if(HookState == HOOK_FLYING)
		{
			pInput->m_Hook = 1; // in the air toward the target - let it reach
			return;
		}
		if(HookState != HOOK_IDLE && !(HookState == HOOK_GRABBED && pChar->Core()->HookedPlayer() >= 0))
		{
			pInput->m_Hook = 0; // retracted/timed out - release one tick so the next re-hooks
			return;
		}
	}

	// The convenience hook is NOT thrown yet. Forcing the rope here, before a target is picked,
	// was the whole "it hooks walls / it drags me into death" bug: if nobody hookable was there
	// the rope still went out along whatever aim was left, caught a wall, and hauled the tee into
	// it - and because it was written every tick it fought the survival guard the moment it let a
	// tick through. So the rope is thrown only at the very end, and only once a reachable PERSON
	// has been confirmed (see the hook line-of-sight filter in Pick, which is now always on).
	const bool HookLive = pInput->m_Hook != 0; // the player's own rope this tick
	// Aim the hook when the hold key asks for it, or when the toggle is on and the player is
	// already throwing the rope themselves.
	const bool NeedsHookAim = !HookVeto && HookNeedsAim(CurrentHookState,WasHook,pInput->m_Hook);
	const bool ForHook = NeedsHookAim && (HookHeld || (HookLive && g_Config.m_NullAimbotHook));

	// A reason to write, and a reason not to, and the second is not the absence of
	// the first.
	//
	// The strip is a promise about what gets aimed, and on a tick where the aim is
	// being USED by something switched off, writing it at all breaks that promise -
	// even when something else switched on was the reason for writing. Throwing a
	// rope with the grenade ticked and the hook not would otherwise send the rope at
	// whoever the grenade had picked, which is the one outcome the switch exists to
	// prevent.
	const bool Reason = ForHook || (FireLive && Wanted(Weapon));
	// A reason to veto exists only when what is being USED is switched off.
	// The FireLive check must not cancel the hook aim: when the hook is the reason
	// we are here, a fire counter change on the same tick is irrelevant - it is the
	// rope going out that needs pointing, not the shell.
	const bool Veto = (NeedsHookAim && HookLive && !g_Config.m_NullAimbotHook && !HookHeld) || (!ForHook && FireLive && !Wanted(Weapon));
	if(!Reason || Veto)
	{
		m_Why = Veto ? WHY_VETO : WHY_UNTICKED;
		return;
	}

	// Where the physics thinks we are, not where the screen shows us.
	//
	// The render position is smoothed for the eye and is not the point a shell
	// leaves from - and the faster the tee is moving, the further apart the two get.
	// Solving a flight from it is solving for a shot fired by somebody standing
	// somewhere else, which is the whole of "it gets confused when I move".
	const vec2 From = pChar != nullptr ? pChar->m_Pos : pClient->m_aClients[ClientId].m_RenderPos;
	const vec2 Crosshair = pClient->m_Controls.m_aMousePos[Dummy];
	const float Radius = pChar != nullptr ? pChar->GetProximityRadius() : 28.0f;
	const int Aiming = ForHook ? AIM_HOOK : Weapon;

	vec2 Direction;
	const int Target = Pick(ClientId, From, Crosshair, Aiming, Radius, &Direction);
	m_Picked = Target;
	if(Target < 0)
	{
		m_Why = WHY_NOBODY;
		return;
	}
	m_Target = Target;
	m_AimingWeapon = Aiming;
	m_Why = WHY_AIMED;

	// Keep exactly the packet-scale angle already checked by the solver. A short
	// crosshair must not round a valid diagonal hook into its neighbouring wall.
	const float Reach = null_aim::INPUT_SCALE;
	// Bias() is exactly 0 on a paid, armed session (aim dead on); on a patched-unarmed run it is
	// the delayed, wandering drift seeded at the top of this function, so the shot pulls off the
	// target by a hair that comes and goes - a "the aimbot is a bit off?" no crack note explains.
	const float Ab = GameClient()->m_NullAuth.Bias();
	pInput->m_TargetX = round_to_int(Direction.x * Reach + Ab * Reach);
	pInput->m_TargetY = round_to_int(Direction.y * Reach - Ab * Reach);

	// Only now, with a reachable person picked, line-of-sight clear and the aim on them, does the
	// convenience rope go out. A wall target never reaches this line (Pick's always-on hook LOS
	// filter drops anyone the rope cannot physically touch), so the held hook only ever grabs
	// people - and since this sits after the survival guard, it never fights neverdie.
	if(HookHeld && Aiming == AIM_HOOK)
		pInput->m_Hook = 1;
}

bool CNullAimbot::RescueLaserAim(CGameWorld &World, CCollision *pCollision, int Owner, int Target, vec2 *pDir, bool ValidateOnly)
{
#if NULL_BUILD_DUMMY
	CCharacter *pOwn = World.GetCharacterById(Owner);
	const CCharacter *pTarget = World.GetCharacterById(Target);
	if(!pOwn || !pTarget || pOwn->LaserHitDisabled() || !pOwn->CanCollide(Target))
		return false;
	const int Zone = World.m_WorldConfig.m_UseTuneZones ? pCollision->IsTune(pCollision->GetMapIndex(pOwn->m_Pos)) : 0;
	const auto *pTune = World.GetTuning(Zone);
	const int MaxBounces = std::clamp((int)pTune->m_LaserBounceNum, 0, 8);
	auto Hits = [&](vec2 Dir) {
		vec2 Origin = pOwn->m_Pos;
		float Energy = pTune->m_LaserReach;
		for(int Bounce = 0; Bounce <= MaxBounces && Energy >= 0; Bounce++)
		{
			vec2 Hit, Before;
			const vec2 To = Origin + Dir * Energy;
			const int Wall = pCollision->IntersectLineTeleWeapon(Origin, To, &Hit, &Before);
			vec2 At;
			const bool IgnoreSelf = Bounce == 0 || g_Config.m_SvOldLaser || !World.m_WorldConfig.m_IsDDRace;
			CCharacter *pFirst = World.IntersectCharacter(Origin, Wall ? Before : To, 0, At, IgnoreSelf ? pOwn : nullptr, Owner);
			if(pFirst)
				return pFirst->GetCid() == Target ? Bounce : -1;
			if(!Wall || Wall == TILE_TELEINWEAPON || Wall == -1)
				return -1; // Unknown teleport/special collision is not an assumed hit.
			vec2 Reflected = Dir * 4.0f;
			vec2 Next = Before;
			pCollision->MovePoint(&Next, &Reflected, 1.0f, nullptr);
			const float Travel = distance(Origin, Next);
			if(Travel < 0.001f || length(Reflected) < 0.001f)
				return -1;
			Energy -= Travel + (float)pTune->m_LaserBounceCost;
			Origin = Next;
			Dir = normalize(Reflected);
		}
		return -1;
	};
	if(ValidateOnly)
		return Hits(null_aim::PacketDirection(*pDir)) >= 0;
	const vec2 Delta = pTarget->m_Pos - pOwn->m_Pos;
	if(length(Delta) < 0.001f)
		return false;
	const float Center = std::atan2(Delta.y, Delta.x);
	const float Spread = std::asin(std::min(0.95f, pTarget->GetProximityRadius() * 0.9f / length(Delta)));
	for(int Sample = 0; Sample < 33; Sample++)
	{
		const float Offset = Sample == 0 ? 0 : Spread * ((Sample + 1) / 2) / 16 * (Sample % 2 ? 1 : -1);
		const vec2 Dir = null_aim::PacketDirection(vec2(std::cos(Center + Offset), std::sin(Center + Offset)));
		if(Hits(Dir) == 0)
		{
			*pDir = Dir;
			return true;
		}
	}
	int Best = MaxBounces + 1;
	bool Found = false;
	for(int Ray = 0; Ray < 360 && MaxBounces > 0; Ray++)
	{
		const float Angle = 2 * pi * Ray / 360;
		const vec2 Dir = null_aim::PacketDirection(vec2(std::cos(Angle), std::sin(Angle)));
		const int Bounce = Hits(Dir);
		if(Bounce >= 0 && Bounce < Best)
		{
			*pDir = Dir;
			Best = Bounce;
			Found = true;
			if(Best == 1)
				break;
		}
	}
	return Found;
#else
	return false;
#endif
}

bool CNullAimbot::ShouldRescue(CCharacter *pMain, CCollision *pCollision)
{
	if(!pMain || pMain->m_FreezeTime <= 0 || pMain->Core()->m_DeepFrozen || pMain->Core()->m_LiveFrozen)
		return false;
	const int Index = pCollision->GetMapIndex(pMain->m_Pos);
	const bool InFreeze = pCollision->GetTileIndex(Index) == TILE_FREEZE || pCollision->GetFrontTileIndex(Index) == TILE_FREEZE;
	return !InFreeze || pMain->IsGrounded();
}

bool CNullAimbot::DummyUnfreezeReady()
{
	PrepareDummyUnfreeze();
	if(!g_Config.m_NullDummyLaserUnfreeze || !m_RescueValid || m_RescueSlot != !g_Config.m_ClDummy ||
		Client()->State() != IClient::STATE_ONLINE || GameClient()->m_Snap.m_SpecInfo.m_Active ||
		!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DUMMY) || GameClient()->m_NullTas.Replaying() || GameClient()->m_NullTas.Editing())
		return false;
	const int Age = Client()->PredGameTick(g_Config.m_ClDummy) - m_RescueTick;
	const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(GameClient()->m_aLocalIds[m_RescueSlot]);
	auto *pMain = GameClient()->m_PredictedWorld.GetCharacterById(GameClient()->m_aLocalIds[g_Config.m_ClDummy]);
	return Age >= 0 && Age <= 1 && pOwn && ShouldRescue(pMain, Collision()) && pOwn->m_FreezeTime == 0 &&
		!pOwn->Core()->m_DeepFrozen && !pOwn->Core()->m_LiveFrozen && pOwn->Core()->m_aWeapons[WEAPON_LASER].m_Got &&
		pOwn->Core()->m_aWeapons[WEAPON_LASER].m_Ammo != 0 && distance(pOwn->m_Pos, m_RescueFrom) <= 8 && distance(pMain->m_Pos, m_RescueTo) <= 8;
}

void CNullAimbot::PrepareDummyUnfreeze()
{
	if(m_IsForDummy)
		return;
	if(!g_Config.m_NullDummyLaserUnfreeze || Client()->State() != IClient::STATE_ONLINE ||
		!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DUMMY) || GameClient()->m_Snap.m_SpecInfo.m_Active ||
		GameClient()->m_NullTas.Editing() || GameClient()->m_NullTas.Replaying())
	{
		m_RescueValid = false;
		m_RescueTick = -1;
		return;
	}
	const int Slot = !g_Config.m_ClDummy;
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);

	if(Slot != m_RescueSlot)
		m_RescueFireTick = -1;
	const bool SameTick = Slot == m_RescueSlot && Tick == m_RescueTick;
	m_RescueSlot = Slot;
	m_RescueTick = Tick;
	const bool Cached = m_RescueValid;
	m_RescueValid = false;
	const int Owner = GameClient()->m_aLocalIds[Slot], Target = GameClient()->m_aLocalIds[g_Config.m_ClDummy];
	const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(Owner);
	auto *pMain = GameClient()->m_PredictedWorld.GetCharacterById(Target);
	if(!pOwn || !ShouldRescue(pMain, Collision()) || pOwn->m_FreezeTime > 0 ||
		pOwn->Core()->m_DeepFrozen || pOwn->Core()->m_LiveFrozen ||
		!pOwn->Core()->m_aWeapons[WEAPON_LASER].m_Got || pOwn->Core()->m_aWeapons[WEAPON_LASER].m_Ammo == 0)
		return;
	if(Cached && SameTick && pOwn->m_Pos == m_RescueFrom && pMain->m_Pos == m_RescueTo)
	{
		m_RescueValid = true;
		return;
	}
	m_RescueFrom = pOwn->m_Pos;
	m_RescueTo = pMain->m_Pos;
	m_RescueValid = RescueLaserAim(GameClient()->m_PredictedWorld, Collision(), Owner, Target, &m_RescueDir);
}

bool CNullAimbot::ApplyDummyUnfreeze(CNetObj_PlayerInput *pInput)
{
	if(!DummyUnfreezeReady())
		return false;
	CNullAuthorizedInput<CNullAuth::FEATURE_DUMMY> AuthorizedRescue(GameClient()->m_NullAuth, pInput);
	const auto *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(GameClient()->m_aLocalIds[m_RescueSlot]);
	const bool Wrote = WriteRescueInput(pOwn, pInput, m_RescueDir, m_RescueTick, &m_RescueFireTick);
	return Wrote & AuthorizedRescue.Permitted();
}

bool CNullAimbot::WriteRescueInput(const CCharacter *pOwn, CNetObj_PlayerInput *pInput, vec2 Dir, int Tick, int *pFireTick)
{
	if(pInput->m_Hook && pOwn->Core()->m_HookState != HOOK_GRABBED)
		return false; // A new/flying hook still needs its own aim.
	pInput->m_WantedWeapon = WEAPON_LASER + 1;
	pInput->m_TargetX = round_to_int(Dir.x * null_aim::INPUT_SCALE);
	pInput->m_TargetY = round_to_int(Dir.y * null_aim::INPUT_SCALE);
	if(pOwn->Core()->m_ActiveWeapon == WEAPON_LASER && pOwn->GetReloadTimer() == 0 && *pFireTick != Tick)
	{
		pInput->m_Fire = ((pInput->m_Fire + 3) & ~1) & INPUT_STATE_MASK;
		*pFireTick = Tick;
	}
	return true;
}

void CNullAimbot::OnRender()
{
	// The FOV wedge and the "what it thinks" word are two different overlays with two
	// different switches: the wedge is the aimbot's own draw-FOV, the word is a diagnostics
	// readout and rides the Diagnostics "seeing what it thinks" toggle. Either can be on
	// without the other, so OnRender runs whenever the aimbot does and each gates itself.
	if(!g_Config.m_NullAimbot)
		return;
	// The FOV wedge belongs to the live tee; inside the TAS editor it would just spin around
	// the sandbox with nothing to aim at.
	if(GameClient()->m_NullTas.Editing())
		return;
	if(Client()->State() != IClient::STATE_ONLINE)
		return;
	if(GameClient()->m_Snap.m_SpecInfo.m_Active)
		return;
	// Only the tee you are actually controlling and looking at draws its overlay. The
	// dummy's aimbot runs on the tee you are NOT in - so without this its wedge is painted
	// onto that other tee and follows it around the map, which reads as an overlay stuck to
	// somebody else. The dummy still aims; it just does not draw a HUD for a view you are
	// not in.
	if(m_IsForDummy)
		return;

	const int ClientId = GameClient()->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	if(ClientId < 0 || ClientId >= MAX_CLIENTS || !GameClient()->m_Snap.m_aCharacters[ClientId].m_Active)
		return;

	const vec2 At = GameClient()->m_aClients[ClientId].m_RenderPos;

	const CCharacter *pOwn = GameClient()->m_PredictedWorld.GetCharacterById(ClientId);

	vec2 Aim = GameClient()->m_Controls.m_aMousePos[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	if(length(Aim) < 0.001f)
		Aim = vec2(1.0f, 0.0f);
	const float Facing = std::atan2(Aim.y, Aim.x);

	// ---- one FOV wedge per weapon whose draw is on ----
	//
	// Drawn per weapon and each in its own colour, so the hook's cone can be kept up at
	// all times with everything else hidden, and two cones at once stay told apart. Each
	// arm starts at our own radius rather than the centre, so nothing is ever painted over
	// the tee. One alpha knob governs how solid they all are.
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	constexpr float THICKNESS = 0.7f;
	const float Inner = pOwn != nullptr ? pOwn->GetProximityRadius() : 28.0f;

	// What is in hand right now, so mode 2 (only-while-held) can gate on it. The hook is
	// "held" while its rope is actually out, not merely selected.
	const int ActiveWeapon = pOwn != nullptr ? pOwn->GetActiveWeapon() : -2;
	const int HookState = pOwn != nullptr ? pOwn->Core()->m_HookState : HOOK_IDLE;
	const bool HookOut = HookState == HOOK_GRABBED || HookState == HOOK_FLYING;

	struct SDraw
	{
		int m_Weapon;
		int m_Mode; // 0 off, 1 always, 2 only while held
		int m_Alpha; // 0-100
		ColorRGBA m_Color;
	};
	const SDraw aDraws[] = {
		{AIM_HOOK, g_Config.m_NullAimbotDrawHook, g_Config.m_NullAimbotAlphaHook, ColorRGBA(0.40f, 1.00f, 0.60f, 1.0f)},
		{WEAPON_HAMMER, g_Config.m_NullAimbotDrawHammer, g_Config.m_NullAimbotAlphaHammer, ColorRGBA(1.00f, 0.65f, 0.25f, 1.0f)},
		{WEAPON_GUN, g_Config.m_NullAimbotDrawGun, g_Config.m_NullAimbotAlphaGun, ColorRGBA(0.60f, 0.80f, 1.00f, 1.0f)},
		{WEAPON_SHOTGUN, g_Config.m_NullAimbotDrawShotgun, g_Config.m_NullAimbotAlphaShotgun, ColorRGBA(1.00f, 0.90f, 0.30f, 1.0f)},
		{WEAPON_GRENADE, g_Config.m_NullAimbotDrawGrenade, g_Config.m_NullAimbotAlphaGrenade, ColorRGBA(1.00f, 0.45f, 0.35f, 1.0f)},
		{WEAPON_LASER, g_Config.m_NullAimbotDrawLaser, g_Config.m_NullAimbotAlphaLaser, ColorRGBA(0.70f, 0.50f, 1.00f, 1.0f)},
	};
	for(const SDraw &Draw : aDraws)
	{
		if(Draw.m_Mode == 0)
			continue;
		const bool Held = Draw.m_Weapon == AIM_HOOK ? HookOut : (Draw.m_Weapon == ActiveWeapon);
		if(Draw.m_Mode == 2 && !Held)
			continue;
		const float Range = Reach(Draw.m_Weapon);
		const float Half = std::min(180.0f, FovFor(Draw.m_Weapon) * 0.5f) * pi / 180.0f;
		// A 360 FOV draws a full ring: both arms would fall on one spoke behind you, so
		// they are skipped and only the ring is drawn. Below that it is a wedge as before.
		const bool FullCircle = Half >= pi * 0.999f;
		Graphics()->SetColor(ColorRGBA(Draw.m_Color.r, Draw.m_Color.g, Draw.m_Color.b, Draw.m_Alpha / 100.0f));

		// The two arms, out to the range from our own edge rather than our centre.
		const auto Arm = [&](float Angle) {
			const vec2 Direction(std::cos(Angle), std::sin(Angle));
			const vec2 Normal(-Direction.y, Direction.x);
			const vec2 Root = At + Direction * Inner;
			const vec2 Tip = At + Direction * Range;
			const IGraphics::CFreeformItem Item(
				Root + Normal * THICKNESS, Tip + Normal * THICKNESS,
				Root - Normal * THICKNESS, Tip - Normal * THICKNESS);
			Graphics()->QuadsDrawFreeform(&Item, 1);
		};
		if(!FullCircle)
		{
			Arm(Facing - Half);
			Arm(Facing + Half);
		}

		// The arc closing them, a segment per few degrees so it reads as a curve.
		const int Segments = std::max(2, (int)(Half * 2.0f * 180.0f / pi / 4.0f));
		for(int Segment = 0; Segment < Segments; Segment++)
		{
			const float A = Facing - Half + 2.0f * Half * Segment / Segments;
			const float B = Facing - Half + 2.0f * Half * (Segment + 1) / Segments;
			const vec2 U(std::cos(A), std::sin(A));
			const vec2 V(std::cos(B), std::sin(B));
			const IGraphics::CFreeformItem Item(
				At + U * (Range - THICKNESS), At + V * (Range - THICKNESS),
				At + U * (Range + THICKNESS), At + V * (Range + THICKNESS));
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	// And a mark on whoever was picked, so a choice between two people is visible rather
	// than inferred - shown whenever a target is held, not tied to any one wedge.
	if(m_Target >= 0 && m_Target < MAX_CLIENTS && GameClient()->m_Snap.m_aCharacters[m_Target].m_Active)
	{
		const vec2 On = GameClient()->m_aClients[m_Target].m_RenderPos;
		const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 6.0f);
		// In the aiming weapon's own colour, so a glance at the ring says which weapon has
		// the lock - the same palette the FOV wedges use.
		const ColorRGBA Mark = WeaponColor(m_AimingWeapon);
		Graphics()->SetColor(ColorRGBA(Mark.r, Mark.g, Mark.b, 0.32f + 0.15f * Pulse));
		constexpr float MARK = 34.0f;
		constexpr int MARK_SEGMENTS = 24;
		for(int Segment = 0; Segment < MARK_SEGMENTS; Segment++)
		{
			const float A = 2.0f * pi * Segment / MARK_SEGMENTS;
			const float B = 2.0f * pi * (Segment + 1) / MARK_SEGMENTS;
			const vec2 U(std::cos(A), std::sin(A));
			const vec2 V(std::cos(B), std::sin(B));
			const IGraphics::CFreeformItem Item(
				On + U * (MARK - 1.0f), On + V * (MARK - 1.0f),
				On + U * (MARK + 1.0f), On + V * (MARK + 1.0f));
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	Graphics()->QuadsEnd();

	// ---- the "what it thinks" word above the head: a diagnostics readout ----
	//
	// The same argument as the black box, at a smaller scale: something that quietly
	// declines has no way of being told apart from something broken, and every round of
	// "the aimbot does not work" has been spent finding out which of five paths was taken.
	// It says so now - but only when the Diagnostics "seeing what it thinks" toggle is on,
	// so it is opt-in like every other readout rather than riding on whether the FOV is
	// drawn. When it is aiming it says nothing, because then the ring already says it.
	if(!g_Config.m_NullGodModeDebug || m_Why == WHY_AIMED ||
		!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DIAGNOSTICS))
		return;

	char aBuf[96];
	switch(m_Why)
	{
	case WHY_SURVIVAL:
		str_copy(aBuf, Localize("aimbot: god mode has the aim"), sizeof(aBuf));
		break;
	case WHY_UNTICKED:
		str_copy(aBuf, Localize("aimbot: this weapon is not ticked"), sizeof(aBuf));
		break;
	case WHY_VETO:
		str_copy(aBuf, Localize("aimbot: the aim is in use by something unticked"), sizeof(aBuf));
		break;
	case WHY_UNSOLVED:
		// Picked, then unhittable. This is the one that used to hide inside "nobody" with
		// every counter reading zero - the cheap gate let somebody through and the full
		// solve could not find an angle to them. It names who, so a shot that "should have
		// connected" can be told from thin air.
		str_format(aBuf, sizeof(aBuf), Localize("aimbot: picked #%d but no angle reaches them"), m_Picked);
		break;
	default:
		// "No shot" kept apart from "walled", because they mean opposite things and
		// want opposite answers. Behind a wall is a reason to move; out of what the
		// weapon can actually throw is a reason to close, or to change weapon - and
		// one word covering both cannot tell anybody which of the two it was. Seen leads,
		// because a zero there means nobody was on the snapshot at all - a different
		// world from everybody being filtered out.
		str_format(aBuf, sizeof(aBuf), Localize("aimbot: nobody  (%d seen, %d far, %d behind, %d walled, %d no shot)"),
			m_Seen, m_TooFar, m_Behind, m_Walled, m_NoShot);
		break;
	}

	constexpr float FONT_SIZE = 11.0f;
	TextRender()->TextColor(ColorRGBA(0.55f, 0.8f, 1.0f, 0.75f));
	TextRender()->Text(At.x - TextRender()->TextWidth(FONT_SIZE, aBuf) / 2.0f, At.y - 92.0f,
		FONT_SIZE, aBuf, -1.0f);
	TextRender()->TextColor(TextRender()->DefaultTextColor());
}
