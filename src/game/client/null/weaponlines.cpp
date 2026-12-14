#include "weaponlines.h"

#include <base/math.h>

#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/gamecore.h>

#include <cmath>

namespace {

// How far a straight shot is followed before giving up. Well past a screen; the
// wall almost always comes first, and when it does not the line simply leaves.
constexpr float RAY_REACH = 4000.0f;

// A hard stop on how many bounces are DRAWN, which is not the same number as how
// many the laser takes. The tuning allows a thousand and charges nothing for them,
// so a beam in a narrow shaft bounces until its reach runs out - and past a couple
// of dozen the line is no longer telling anybody anything it did not already say.
constexpr int LASER_DRAW_BOUNCES = 24;

// Where a segment A->B crosses the boundary of a circle (centre C, radius R), as the two
// ray parameters t along A + t*(B-A). Returns false when the line misses the circle. The
// roots come back tEnter <= tExit; either may lie outside [0,1], and the caller decides
// which of those count as a real crossing of the drawn segment.
bool SegmentCircle(vec2 A, vec2 B, vec2 C, float R, float *pTEnter, float *pTExit)
{
	const vec2 D = B - A;
	const float a = dot(D, D);
	if(a < 0.000001f)
		return false;
	const vec2 F = A - C;
	const float b = 2.0f * dot(F, D);
	const float c = dot(F, F) - R * R;
	float Disc = b * b - 4.0f * a * c;
	if(Disc < 0.0f)
		return false;
	Disc = std::sqrt(Disc);
	*pTEnter = (-b - Disc) / (2.0f * a);
	*pTExit = (-b + Disc) / (2.0f * a);
	return true;
}

} // namespace

bool CNullWeaponLines::Wanted(int Weapon)
{
	switch(Weapon)
	{
	case WEAPON_GUN: return g_Config.m_NullAimLineGun != 0;
	case WEAPON_SHOTGUN: return g_Config.m_NullAimLineShotgun != 0;
	case WEAPON_GRENADE: return g_Config.m_NullAimLineGrenade != 0;
	case WEAPON_LASER: return g_Config.m_NullAimLineLaser != 0;
	default: return false;
	}
}

ColorRGBA CNullWeaponLines::ColorOf(int Weapon)
{
	// Told apart by colour rather than by nothing, because with more than one tee on
	// screen a field of identical lines says only that shots exist.
	switch(Weapon)
	{
	case WEAPON_GUN: return ColorRGBA(0.85f, 0.85f, 0.95f, 1.0f);
	case WEAPON_SHOTGUN: return ColorRGBA(1.0f, 0.75f, 0.35f, 1.0f);
	case WEAPON_GRENADE: return ColorRGBA(0.45f, 1.0f, 0.65f, 1.0f);
	case WEAPON_LASER: return ColorRGBA(0.6f, 0.6f, 1.0f, 1.0f);
	default: return ColorRGBA(1.0f, 1.0f, 1.0f, 1.0f);
	}
}

void CNullWeaponLines::BuildRay(vec2 Pos, vec2 Direction, float Reach)
{
	m_vPoints.clear();
	m_vPoints.push_back(Pos);

	vec2 Hit;
	if(Collision()->IntersectLine(Pos, Pos + Direction * Reach, &Hit, nullptr) != 0)
		m_vPoints.push_back(Hit);
	else
		m_vPoints.push_back(Pos + Direction * Reach);
}

void CNullWeaponLines::BuildLaser(vec2 Pos, vec2 Direction, float Reach, int Bounces)
{
	m_vPoints.clear();
	m_vPoints.push_back(Pos);

	// Bounced the way CLaser::DoBounce bounces, rather than by working out a normal.
	//
	// The old version guessed the wall it had hit by testing one unit either side of
	// the impact - and one unit is nowhere near a tile boundary, so most of the time
	// it found nothing solid and gave up, which is exactly the complaint that the
	// line "does not work on things that bounce". Where it did find something it
	// mirrored the direction by hand, which is right for a flat wall and wrong for
	// every corner.
	//
	// The engine does not guess. It puts a point at the impact, gives it the beam's
	// direction as a velocity, and asks the collision to move it one step with full
	// elasticity - so the reflection is whatever MovePoint says it is, corners
	// included. Doing anything else here is drawing a different weapon.
	vec2 From = Pos;
	vec2 Dir = Direction;
	float Energy = Reach;

	for(int Bounce = 0; Bounce <= Bounces && Energy > 0.0f; Bounce++)
	{
		const vec2 To = From + Dir * Energy;

		vec2 Hit = To;
		vec2 Before = To;
		if(Collision()->IntersectLineTeleWeapon(From, To, &Hit, &Before) == 0)
		{
			// Nothing in the way: it ends where its reach ends.
			m_vPoints.push_back(To);
			return;
		}

		m_vPoints.push_back(Hit);

		// Bounce from the last FREE point before the wall, not from the impact on it.
		// The engine reflects by dropping a point into empty space and letting MovePoint
		// walk it into the wall - CLaser::DoBounce passes the before-collision point for
		// exactly this. Starting on the wall instead, MovePoint has nothing to walk into:
		// it reflects nothing, the "bounce" leaves in the direction it came, the next
		// segment is zero length, and the guard below returns before a single bounce is
		// ever drawn. That one wrong point is why the line died at the first wall.
		vec2 TempPos = Before;
		vec2 TempDir = Dir * 4.0f;
		Collision()->MovePoint(&TempPos, &TempDir, 1.0f, nullptr);
		if(length(TempDir) < 0.001f)
			return;

		// The reach a bounce costs, which is the distance covered plus whatever the
		// tuning charges for the bounce itself. Both are read rather than assumed:
		// the default cost is zero, so a beam bounces until it has simply run out of
		// length, and a drawing that stopped after a fixed number of walls would be
		// wrong in the one situation anybody draws this for.
		const float Travelled = distance(From, TempPos);
		Energy -= Travelled + GameClient()->GetTuning(0)->m_LaserBounceCost;

		// The engine's own guard against a beam bouncing on the spot forever.
		if(Travelled < 0.001f)
			return;

		From = TempPos;
		Dir = normalize(TempDir);
	}
}

void CNullWeaponLines::BuildArc(vec2 Pos, vec2 Direction, int Weapon, int TuneZone, int Ticks)
{
	m_vPoints.clear();

	const CTuningParams *pTuning = GameClient()->GetTuning(TuneZone);
	float Curvature = 0.0f;
	float Speed = 0.0f;
	switch(Weapon)
	{
	case WEAPON_GRENADE:
		Curvature = pTuning->m_GrenadeCurvature;
		Speed = pTuning->m_GrenadeSpeed;
		break;
	case WEAPON_SHOTGUN:
		Curvature = pTuning->m_ShotgunCurvature;
		Speed = pTuning->m_ShotgunSpeed;
		break;
	case WEAPON_GUN:
		Curvature = pTuning->m_GunCurvature;
		Speed = pTuning->m_GunSpeed;
		break;
	default:
		return;
	}

	// The engine's own CalcPos, so the curve on screen is the curve the shell flies
	// rather than something that looks like it.
	// Sampled twice a tick rather than once.
	//
	// The curve is what it is, but the line drawn through it is only as true as the
	// points taken off it, and the wall it stops at is found by testing the segments
	// between them. At one sample a tick a fast shell moves far enough between two
	// of them that the corner it clips is missed and the drawn line carries on
	// through a wall the real one bounced off.
	m_vPoints.push_back(Pos);
	vec2 Previous = Pos;
	const int Steps = Ticks * 2;
	for(int Step = 1; Step <= Steps; Step++)
	{
		const float Time = Step / (2.0f * (float)Client()->GameTickSpeed());
		const vec2 Next = CalcPos(Pos, Direction, Curvature, Speed, Time);

		vec2 Hit;
		if(Collision()->IntersectLine(Previous, Next, &Hit, nullptr) != 0)
		{
			m_vPoints.push_back(Hit);
			return;
		}

		m_vPoints.push_back(Next);
		Previous = Next;
	}
}

void CNullWeaponLines::TrimStart(vec2 Origin, float Radius)
{
	if(m_vPoints.size() < 2)
		return;
	// Already starting outside the tee: nothing painted across the body, leave it.
	if(distance(m_vPoints[0], Origin) >= Radius)
		return;
	// Only the FIRST segment is touched, and only the start point is moved - never a point
	// removed. Losing a later point is how bounces stopped being drawn; nudging the start
	// out to the tee's edge cannot do that. If the whole first segment sits inside the body
	// (fired point-blank into a wall) it is left as-is: a couple of pixels over the tee is
	// better than a missing bounce.
	float TEnter, TExit;
	if(SegmentCircle(m_vPoints[0], m_vPoints[1], Origin, Radius, &TEnter, &TExit) && TExit > 0.0f && TExit <= 1.0f)
		m_vPoints[0] = m_vPoints[0] + (m_vPoints[1] - m_vPoints[0]) * TExit;
}

void CNullWeaponLines::ClipToCharacters(int ShooterId, float Radius)
{
	if(m_vPoints.size() < 2)
		return;
	CGameClient *pClient = GameClient();

	bool Found = false;
	size_t BestSeg = 0;
	float BestAlong = 1e30f;
	vec2 BestHit(0.0f, 0.0f);

	float Along = 0.0f;
	for(size_t i = 0; i + 1 < m_vPoints.size(); i++)
	{
		const vec2 A = m_vPoints[i];
		const vec2 B = m_vPoints[i + 1];
		const float SegLen = distance(A, B);
		for(int c = 0; c < MAX_CLIENTS; c++)
		{
			if(!pClient->m_Snap.m_aCharacters[c].m_Active)
				continue;
			// The shooter is hit at its full body, same as everyone else - a beam that bounces
			// off a wall and comes back really does stop on the tee that fired it, which is
			// exactly what the line has to show. The only thing to keep out is the outgoing
			// shot leaving the muzzle: that lives entirely on the first segment, so the shooter
			// is simply ignored there. A tight core instead let the return graze past in the
			// drawing while the real beam stopped on the body - the line and the shot
			// disagreeing, which is the whole complaint.
			if(c == ShooterId && i == 0)
				continue;
			const float HitRadius = Radius;
			const vec2 Center = pClient->m_aClients[c].m_RenderPos;

			// A bounce off a surface right under the tee sends the beam straight back up and
			// its return segment BEGINS inside the shooter's body - there is no clean entry
			// crossing for the test below to find, so without this the line runs on through
			// the body while the real beam stops on it. Past the first segment, a start
			// already inside the shooter is a self-hit at that segment's start. (Other tees
			// need no equivalent: a segment that reaches them was entered on the segment
			// before, which the ordinary test already caught.)
			if(c == ShooterId && i >= 1 && distance(A, Center) < HitRadius)
			{
				if(Along < BestAlong)
				{
					BestAlong = Along;
					BestSeg = i;
					BestHit = A;
					Found = true;
				}
				continue;
			}

			float TEnter, TExit;
			if(!SegmentCircle(A, B, Center, HitRadius, &TEnter, &TExit))
				continue;
			// A genuine entry only: the path crossing INTO the circle within this segment.
			// On the way out (the shot leaving whoever fired it) there is no entry, so the
			// start never counts; a beam that comes back in later does.
			if(TEnter <= 0.001f || TEnter > 1.0f)
				continue;
			const float AlongHit = Along + TEnter * SegLen;
			if(AlongHit < BestAlong)
			{
				BestAlong = AlongHit;
				BestSeg = i;
				BestHit = A + (B - A) * TEnter;
				Found = true;
			}
		}
		// All later segments start at or beyond this segment's end.
		if(Found)
			break;
		Along += SegLen;
	}

	if(Found)
	{
		m_vPoints.erase(m_vPoints.begin() + BestSeg + 1, m_vPoints.end());
		m_vPoints.push_back(BestHit);
	}
}

void CNullWeaponLines::ClipToPoint(vec2 Origin, float Radius)
{
	// Skip the outgoing segment (0->1): the shot leaves the body that fired it. From segment 1
	// on, the first time the line comes back into the body, stop it there.
	for(size_t s = 1; s + 1 < m_vPoints.size(); s++)
	{
		const vec2 A = m_vPoints[s];
		const vec2 B = m_vPoints[s + 1];
		if(distance(A, Origin) < Radius)
		{
			m_vPoints.erase(m_vPoints.begin() + s + 1, m_vPoints.end());
			return;
		}
		float TEnter, TExit;
		if(SegmentCircle(A, B, Origin, Radius, &TEnter, &TExit) && TEnter > 0.0f && TEnter <= 1.0f)
		{
			const vec2 Hit = A + (B - A) * TEnter;
			m_vPoints.erase(m_vPoints.begin() + s + 1, m_vPoints.end());
			m_vPoints.push_back(Hit);
			return;
		}
	}
}

void CNullWeaponLines::Draw(const ColorRGBA &Near, const ColorRGBA &Far, float Width) const
{
	if(m_vPoints.size() < 2)
		return;

	const auto Fade = [](const ColorRGBA &From, const ColorRGBA &To, float T) {
		return ColorRGBA(mix(From.r, To.r, T), mix(From.g, To.g, T),
			mix(From.b, To.b, T), mix(From.a, To.a, T));
	};

	const size_t Num = m_vPoints.size();
	for(size_t i = 0; i + 1 < Num; i++)
	{
		const vec2 Current = m_vPoints[i];
		const vec2 Next = m_vPoints[i + 1];
		const vec2 Delta = Next - Current;
		if(length(Delta) < 0.001f)
			continue;

		const float A = (float)i / (float)(Num - 1);
		const float B = (float)(i + 1) / (float)(Num - 1);
		const vec2 Normal = normalize(vec2(-Delta.y, Delta.x));

		const ColorRGBA ColorA = Fade(Near, Far, A);
		const ColorRGBA ColorB = Fade(Near, Far, B);
		Graphics()->SetColor4(ColorA, ColorB, ColorA, ColorB);
		const IGraphics::CFreeformItem Item(
			Current + Normal * Width, Next + Normal * Width,
			Current - Normal * Width, Next - Normal * Width);
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}
}

void CNullWeaponLines::DrawTrajectory(vec2 Pos, vec2 Direction, int Weapon, int TuneZone, float Radius, int ShooterId, float Alpha)
{
	if(length(Direction) < 0.001f)
		return;
	Direction = normalize(Direction);
	CGameClient *pClient = GameClient();
	const bool Beam = Weapon == WEAPON_LASER ||
			  (Weapon == WEAPON_SHOTGUN && pClient->m_PredictedWorld.m_WorldConfig.m_IsDDRace);
	const vec2 Muzzle = Pos + Direction * Radius * 0.75f;

	if(Beam)
		BuildLaser(Pos, Direction, pClient->GetTuning(TuneZone)->m_LaserReach, LASER_DRAW_BOUNCES);
	else if(Weapon == WEAPON_GRENADE || Weapon == WEAPON_SHOTGUN || Weapon == WEAPON_GUN)
		BuildArc(Muzzle, Direction, Weapon, TuneZone, g_Config.m_NullAimLineTicks);
	else
		return; // hammer/ninja: nothing to draw

	TrimStart(Pos, Radius);
	if(ShooterId >= 0)
		ClipToCharacters(ShooterId, Radius);
	else
		ClipToPoint(Pos, Radius); // TAS sandbox: stop the beam when it bounces back into our tee

	ColorRGBA Near = ColorOf(Weapon);
	Near.a = Alpha;
	ColorRGBA Far = Near;
	Far.a = Alpha * 0.15f;
	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Draw(Near, Far, 1.0f);
	Graphics()->QuadsEnd();
}

void CNullWeaponLines::OnRender()
{
	if(!g_Config.m_NullAimLines)
		return;
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;
	// These read the live tee, which is frozen while the TAS editor is open - a stray line.
	if(GameClient()->m_NullTas.Editing())
		return;

	CGameClient *pClient = GameClient();
	const int LocalId = pClient->m_Snap.m_LocalClientId;

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();

	const float Alpha = g_Config.m_NullAimLineAlpha / 100.0f;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		if(g_Config.m_NullAimLineSelfOnly && i != LocalId)
			continue;

		const CNetObj_Character &Cur = pClient->m_Snap.m_aCharacters[i].m_Cur;
		const int Weapon = Cur.m_Weapon;
		if(!Wanted(Weapon))
			continue;

		// The rendered position, so the line starts on the tee that is on screen
		// rather than a few pixels away from it.
		const vec2 Pos = pClient->m_aClients[i].m_RenderPos;
		const float Angle = i == LocalId ?
					    std::atan2(pClient->m_Controls.m_aMousePos[g_Config.m_ClDummy].y,
						    pClient->m_Controls.m_aMousePos[g_Config.m_ClDummy].x) :
					    Cur.m_Angle / 256.0f;
		const vec2 Direction(std::cos(Angle), std::sin(Angle));

		int TuneZone = 0;
		float Radius = 28.0f;
		if(const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(i))
		{
			TuneZone = pChar->GetOverriddenTuneZone();
			Radius = pChar->GetProximityRadius();
		}

		// Where the shot actually leaves from, which is not where the tee is, and is
		// not the same place for every weapon.
		//
		// CCharacter::FireWeapon builds a PROJECTILE at
		//
		//     m_Pos + Direction * m_ProximityRadius * 0.75
		//
		// - about twenty-one units out along the aim - and a curve started at the
		// centre instead is the right curve drawn in the wrong place. But it builds a
		// LASER at m_Pos itself, two lines further down, so applying the same offset
		// to a beam draws it permanently twenty-one units ahead of where it is.
		const vec2 Muzzle = Pos + Direction * Radius * 0.75f;

		// And the shotgun is two completely different weapons wearing one name. On
		// DDRace it is a laser fired from the centre that drags whoever it touches;
		// on vanilla it is five curving shells from the muzzle. Drawn as one thing,
		// one of the two was always a parabola for a beam or a beam for a parabola -
		// and which one depended on the server, which is why "it does not work on
		// the ones that bounce" looked like a drawing bug rather than a physics one.
		const bool Beam = Weapon == WEAPON_LASER ||
				  (Weapon == WEAPON_SHOTGUN && pClient->m_PredictedWorld.m_WorldConfig.m_IsDDRace);

		if(Beam)
		{
			BuildLaser(Pos, Direction, pClient->GetTuning(TuneZone)->m_LaserReach, LASER_DRAW_BOUNCES);
		}
		else if(Weapon == WEAPON_GRENADE || Weapon == WEAPON_SHOTGUN || Weapon == WEAPON_GUN)
		{
			// These fall. A pistol bullet has curvature in the tuning like everything
			// else, and drawing it straight is the same mistake as drawing a grenade
			// straight, only smaller and therefore easier to miss.
			BuildArc(Muzzle, Direction, Weapon, TuneZone, g_Config.m_NullAimLineTicks);
		}
		else
		{
			BuildRay(Muzzle, Direction, RAY_REACH);
		}

		// Two cleanups before it is drawn. First, start the line at the tee's edge instead
		// of its centre, so it is not painted across the body that fired it.
		TrimStart(Pos, Radius);

		// Then stop it at the first tee it would actually hit - along the bounces too, which
		// is the whole point of doing it here rather than on the straight shot. This is the
		// pass that used to eat a beam's bounce segments; it no longer does, because it now
		// tells a bounce from a hit: the shooter's own body only stops a shot that goes
		// THROUGH it (a tight core), grazing past on a bounce does not, and only a genuine
		// entry into a body counts, never the shot leaving the one that fired it.
		ClipToCharacters(i, Radius);

		ColorRGBA Near = ColorOf(Weapon);
		Near.a = Alpha;
		ColorRGBA Far = Near;
		Far.a = Alpha * 0.15f;
		Draw(Near, Far, 1.0f);
	}

	Graphics()->QuadsEnd();
}
