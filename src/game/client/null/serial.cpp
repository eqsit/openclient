#include "serial.h"
#include "authorized_input.h"
#include "hands_off_combat.h"
#include "tier.h"

#include <base/math.h>
#include <base/str.h>

#include <engine/graphics.h>
#include <engine/shared/client_profile.h>
#include <engine/engine.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/gamecore.h>

#include <cmath>
#include <limits>

// Serial Killer is an Elite-only feature. In Free/Plus builds everything below is compiled
// OUT (NULL_BUILD_SERIAL is false) - the whole brain, the route search, the targeting - so
// there is nothing in a lower binary to reverse-engineer back on. The class itself still
// exists (see the #else stubs at the bottom) so its menu card, binds and readouts render,
// locked, as an upsell. This is the reference for how every tier-gated feature is guarded.
#if NULL_BUILD_SERIAL

namespace {

// The reload timer is one timer shared by every weapon, and the fire delays are
// not alike: a hammer is 125ms and a grenade is 500ms. So a hammer is not only a
// hit, it is the cheapest possible way to make the NEXT shot available - six ticks
// instead of twenty-five.
constexpr int HAMMER_RELOAD_TICKS = 7;

// And what the grenade costs of the same timer: half a second, four times the
// hammer. Worth naming because it is the number that decides whether a shot taken
// now is a shot stolen from the exchange that is about to happen.
constexpr int GRENADE_RELOAD_TICKS = 25;

// Where a hammer stops being an option. FireWeapon swings from three quarters of a
// radius ahead and looks within half a radius of it, and FindEntities counts the
// target's radius on top - about sixty-three units, and not a number anybody
// picked. A little under it, so a swing is only asked for when it will land.
constexpr float HAMMER_REACH = 60.0f;

// How much higher the route has to be before jumping is worth spending, so a tee
// does not bounce its way across flat ground.
constexpr float CLIMB = 20.0f;

// How long a deliberate release lasts, in ticks.
//
// Letting go for one tick is not letting go: the key is back on the next one and
// the rope catches them again before they have travelled a body length. Long
// enough for a throw to become a flight, short enough that the hold resumes while
// they are still worth holding.
constexpr int FLY_TICKS = 8;

// A visible point is not necessarily a passage wide enough for a tee.
bool TravelClear(const CCollision *pCollision, vec2 From, vec2 To)
{
	constexpr float HALF = 14.0f;
	const vec2 aOffsets[] = {vec2(0, 0), vec2(-HALF, -HALF), vec2(HALF, -HALF),
		vec2(-HALF, HALF), vec2(HALF, HALF)};
	for(const vec2 Offset : aOffsets)
		if(!CFlyPath::SegmentSafe(pCollision, From + Offset, To + Offset, true))
			return false;
	return true;
}

} // namespace

void CNullSerial::OnReset()
{
	m_Target = -1;
	m_Locked = false;
	m_Driving = false;
	m_TransportFight = false;
	m_NetworkHolding = false;
	m_PathTick = -1000;
	m_LastFire = 0;
	m_Want = -1;
	m_Buried = 0;
	m_BuriedTick = -1;
	m_HasApproach = false;
	m_Prefer = -1;
	m_ThinkTick = -1;
	m_HasRoute = false;
	m_HasGoal = false;
	m_Fly = 0;
	m_Exposure = 0.0f;
	m_Path.Clear();
	m_pPathJob.reset();
	m_TravelTick = -1000;
	m_TravelHookState = -1;
	m_TravelTarget = -1;
	m_TravelSim.Clear();
	m_TravelPlanner.DropPlan();
	m_TravelStage = 0;
	m_TravelPrecision = false;
}

void CNullSerial::ResetForSlot(int Fire)
{
	OnReset();
	m_Wanted = {};
	m_Wanted.m_Fire = Fire;
}

void CNullSerial::OnMapLoad()
{
	OnReset();
	m_Path.Reset();
}

int CNullSerial::Slot() const
{
	return m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy;
}

bool CNullSerial::Armed() const
{
	if(m_IsForDummy)
		return g_Config.m_NullSerialKillerDummy != 0 &&
		       GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DUMMY);
	if(GameClient()->m_FlyMode.HandsOffActive())
		return GameClient()->m_FlyMode.HandsOffAttack() >= 0;
	return g_Config.m_NullSerialKiller != 0;
}

void CNullSerial::ConLock(IConsole::IResult *pResult, void *pUserData)
{
	CNullSerial *pThis = (CNullSerial *)pUserData;
	(void)pResult;

	// A toggle rather than two commands. Locked, it stays on whoever it has; let go,
	// it takes the nearest again every tick. Which of the two is wanted changes
	// several times a round and never wants two binds.
	if(pThis->m_Locked)
	{
		pThis->m_Locked = false;
		pThis->GameClient()->m_Chat.Echo("serial: target released");
		return;
	}

	CGameClient *pClient = pThis->GameClient();
	const int ClientId = pClient->m_aLocalIds[pThis->Slot()];
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return;

	const vec2 From = pClient->m_aClients[ClientId].m_RenderPos;
	const vec2 Crosshair = pClient->m_Controls.m_aMousePos[pThis->Slot()];
	const int Found = pThis->Pick(ClientId, From, Crosshair, PICK_CROSSHAIR);
	if(Found < 0)
	{
		pClient->m_Chat.Echo("serial: nobody there");
		return;
	}

	pThis->m_Target = Found;
	pThis->m_Locked = true;

	char aBuf[128];
	str_format(aBuf, sizeof(aBuf), "serial: locked on %s", pClient->m_aClients[Found].m_aName);
	pClient->m_Chat.Echo(aBuf);
}

void CNullSerial::OnConsoleInit()
{
	// The lock command is the steered tee's - it aims by the player's crosshair, which
	// the dummy has none of. One registration only; two would assert.
	if(m_IsForDummy)
		return;
	Console()->Register("null_serial_lock", "", CFGFLAG_CLIENT, ConLock, this,
		"Lock serial killer onto whoever is nearest the crosshair, or let the current one go");
	const auto LockNrx = [](IConsole::IResult *pResult, void *pUser) {
		auto *pThis = static_cast<CNullSerial *>(pUser);
		if(OpenKrx::NrxProfileActive() && OpenKrx::NullSerialActive(1 - g_Config.m_ClDummy))
			ConLock(pResult, &pThis->GameClient()->m_NullSerialDummy);
	};
	Console()->Register("nrx_serial_lock", "", CFGFLAG_CLIENT, LockNrx, this, "Lock or release the NRX dummy Serial target");
	Console()->Register("nlrx_serial_lock", "", CFGFLAG_CLIENT, LockNrx, this, "Legacy alias for nrx_serial_lock");
}

int CNullSerial::PickMode() const
{
	if(!m_IsForDummy)
		return g_Config.m_NullSerialPick; // 0..3 already Crosshair/Nearest/War/Attack

	// The dummy's menu offers a different set in a different order (it has no crosshair),
	// so map its own config onto the shared enum.
	switch(g_Config.m_NullSerialPickDummy)
	{
	case 0: return PICK_NEAREST;
	case 1: return PICK_WARLIST;
	case 2: return PICK_ATTACKLIST;
	default: return PICK_SAME_AS_MAIN;
	}
}

int CNullSerial::Pick(int ClientId, vec2 From, vec2 Crosshair, int Mode) const
{
	CGameClient *pClient = GameClient();
	const float Range = (float)g_Config.m_NullSerialRange;

	vec2 Aim = Crosshair;
	if(length(Aim) < 0.001f)
		Aim = vec2(1.0f, 0.0f);
	Aim = normalize(Aim);

	// The war and attack modes only consider players on that list. Resolve the category
	// once; -1 means "everyone", which the two positional modes want.
	int Category = -1;
	if(Mode == PICK_WARLIST)
		Category = pClient->NullWarlist().WarIndex();
	else if(Mode == PICK_ATTACKLIST)
		Category = pClient->NullWarlist().AttackIndex();

	int Best = -1;
	float BestScore = 0.0f;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		// Your other tee is left alone by default - your dummy is not somebody to murder
		// and neither is your main. Opt in and it becomes fair game, which is the only
		// way to see the killer work when nobody else is on the server.
		if(!g_Config.m_NullSerialOwn &&
			(i == pClient->m_aLocalIds[0] || i == pClient->m_aLocalIds[1]))
			continue;
		if(g_Config.m_NullSerialIgnoreFriends && pClient->m_aClients[i].m_Friend)
			continue;
		// A list mode hunts only names on that list; everyone else is invisible to it.
		if(Category >= 0 && !pClient->NullWarlist().IsMember(Category, pClient->m_aClients[i].m_aName))
			continue;

		const vec2 At = pClient->m_aClients[i].m_RenderPos;
		const vec2 Delta = At - From;
		const float Distance = length(Delta);
		if(Distance < 0.001f || Distance > Range)
			continue;

		// Either measure, never a blend of the two: an angle and a distance share no
		// unit, so a mixture of them is a number with no meaning that still has to be
		// tuned. Only the crosshair mode scores by angle; nearest, war and attack all
		// take whoever is closest among the players they are allowed to see.
		const float Score = Mode == PICK_CROSSHAIR ?
					    1.0f - dot(Aim, Delta / Distance) :
					    Distance;
		if(Best < 0 || Score < BestScore)
		{
			Best = i;
			BestScore = Score;
		}
	}
	return Best;
}

bool CNullSerial::Hazard(vec2 Near, float Radius, vec2 *pAt) const
{
	if(Radius <= 0.0f)
		return false;

	// Scanned over the tile grid rather than sampled on rings: at this radius a
	// ring of points can pass between two tiles and miss a whole wall of freeze.
	// Once a tick, off the send path, so a couple of hundred array lookups is
	// nothing worth being clever about.
	constexpr float TILE = 32.0f;
	bool Found = false;
	float Best = 0.0f;
	for(float y = -Radius; y <= Radius; y += TILE)
	{
		for(float x = -Radius; x <= Radius; x += TILE)
		{
			const vec2 At = Near + vec2(x, y);
			const int Index = Collision()->GetPureMapIndex(At);
			const int Tile = Collision()->GetTileIndex(Index);
			const int Front = Collision()->GetFrontTileIndex(Index);
			const bool Bad = Tile == TILE_FREEZE || Front == TILE_FREEZE ||
					 Tile == TILE_DFREEZE || Front == TILE_DFREEZE ||
					 Tile == TILE_DEATH || Front == TILE_DEATH;
			if(!Bad)
				continue;

			const float Distance = distance(At, Near);
			if(!Found || Distance < Best)
			{
				Found = true;
				Best = Distance;
				*pAt = At;
			}
		}
	}
	return Found;
}

bool CNullSerial::Holds(vec2 At) const
{
	// A kill tile needs no argument: there is no getting out of one.
	{
		const int Index = Collision()->GetPureMapIndex(At);
		if(Collision()->GetTileIndex(Index) == TILE_DEATH ||
			Collision()->GetFrontTileIndex(Index) == TILE_DEATH)
			return true;
	}

	// Freeze with a floor under it, which is a different thing from freeze.
	//
	// A tee dropped into freeze with open air below falls through it, thaws a
	// second later and carries on. A tee dropped into freeze with something solid
	// below lands, stops, and is re-frozen by the tile it is lying on for as long as
	// it is lying there. The first is an inconvenience; the second is the end of
	// somebody, and it does not resolve on its own.
	//
	// Which is exactly the test this file already uses to decide a victim is
	// finished - frozen, in the freeze, resting on something. It was being used to
	// recognise the outcome and never to aim at it.
	constexpr float TILE = 32.0f;
	constexpr int DEPTH = 4;
	vec2 Down = At;
	for(int Step = 0; Step < DEPTH; Step++)
	{
		Down.y += TILE;
		if(Collision()->CheckPoint(Down))
			return true;
		if(!CNullThreat::Deadly(Collision(), Down))
			return false;
	}
	return false;
}

bool CNullSerial::Grave(vec2 Near, float Radius, bool MustHold, vec2 *pAt) const
{
	if(Radius <= 0.0f)
		return false;

	// Scanned over the tile grid rather than sampled on rings: at this radius a ring
	// of points can pass between two tiles and miss a whole wall of freeze. Once a
	// tick, off the send path.
	//
	// Two things were added to what used to be a plain nearest test, and neither of
	// them is "the deepest hole on the map". What is wanted is the freeze it is
	// SUREST of putting them in, which is a statement about this push landing rather
	// than about how bad the tile is.
	constexpr float TILE = 32.0f;
	bool Found = false;
	bool BestSolid = false;
	float Best = 0.0f;
	for(float y = -Radius; y <= Radius; y += TILE)
	{
		for(float x = -Radius; x <= Radius; x += TILE)
		{
			const vec2 At = Near + vec2(x, y);
			if(!CNullThreat::Deadly(Collision(), At))
				continue;

			const float Distance = distance(At, Near);
			if(Distance > Radius)
				continue;

			// Nothing further away than a patch already found can win on either
			// tier, and the carrying radius is twenty tiles across. Asked before the
			// floor test and the neighbour count rather than after them, because on a
			// map made largely of freeze those two are the whole cost of this scan.
			if(Found && BestSolid && Distance >= Best)
				continue;

			// The one restriction, and it belongs to exactly one half of the fight -
			// see Objective(). While somebody is still playing, every tile of freeze
			// on the map is worth aiming at, because getting them into any of it is
			// the thing that has to happen first and none of the rest matters until
			// it does.
			if(MustHold && !Holds(At))
				continue;

			// Whether it is a patch or a stray tile. A single tile of freeze in the
			// middle of a floor is something a shove clips the corner of and misses;
			// a wall of it is something a shove cannot miss. Same distance, very
			// different odds - so it is a tier rather than a weight, because "how
			// far" and "how sure" do not share a unit and a blend of them is a number
			// with nothing behind it.
			int Around = 0;
			for(int Side = 0; Side < 4; Side++)
			{
				const vec2 Next = At + vec2(Side == 0 ? TILE : Side == 1 ? -TILE : 0.0f,
							  Side == 2 ? TILE : Side == 3 ? -TILE : 0.0f);
				if(CNullThreat::Deadly(Collision(), Next) || Collision()->CheckPoint(Next))
					Around++;
			}
			const bool Solid = Around >= 2;

			if(Found && !Solid && BestSolid)
				continue;
			if(Found && Solid == BestSolid && Distance >= Best)
				continue;

			// And only now the expensive question, because it is only worth asking
			// about somewhere that would win. A grave on the far side of a wall is
			// not a destination: nothing anybody does to a tee on this side of it
			// moves them through it, and aiming every side, every weapon and every
			// shot at it is a fight spent pushing somebody into masonry.
			if(Collision()->IntersectLine(Near, At, nullptr, nullptr) != 0)
				continue;

			Found = true;
			BestSolid = Solid;
			Best = Distance;
			*pAt = At;
		}
	}

	return Found;
}

bool CNullSerial::Objective(vec2 At, bool Frozen, vec2 *pAt)
{
	// The two halves of killing somebody, and they want opposite things.
	//
	// WHILE THEY ARE PLAYING, every tile of freeze is the objective. Freezing them
	// is the thing that has to happen first and nothing else matters until it does,
	// so the tile to aim at is simply the one this push is surest of landing them
	// in - near, and a patch rather than a speck. Refusing freeze here for not being
	// deep enough would be turning down the only step that is actually available.
	//
	// ONCE THEY ARE FROZEN it inverts. More freeze does nothing to somebody already
	// in it, and the freeze they are in is one they thaw out of in a second - so
	// from here there is exactly one objective worth having, and it is somewhere
	// they STAY. That is what "they never wake up again" means as a thing to aim at.
	//
	// And the reach differs for the same reason. Somebody still fighting has to be
	// moved against their own keys by impulses that carry a couple of tiles, so
	// anywhere far is a fantasy. Somebody frozen is cargo: no keys, no rope, no
	// resistance, and the hook hauls them at six times what it costs to hold it.
	// Carrying them twenty tiles to a hole is not optimism, it is a longer errand.
	const float Radius = Frozen ? (float)g_Config.m_NullSerialCarry :
					     (float)g_Config.m_NullSerialShoveRange;

	vec2 Fresh;
	bool Any = Grave(At, Radius, Frozen, &Fresh);

	// Carrying with nowhere to carry them to. Rather than stand still, take the
	// nearest freeze there is: holding somebody inside freeze keeps them frozen,
	// which is not a kill but is the difference between a fight that is over and one
	// that starts again in a second.
	if(!Any && Frozen)
		Any = Grave(At, Radius, false, &Fresh);

	// The objective belongs to a phase, so a change of phase drops it outright.
	// Carrying somebody towards the puddle that froze them is the commitment working
	// against the thing it exists to protect.
	if(m_HasGoal && m_GoalCarry != Frozen)
		m_HasGoal = false;

	// Otherwise the one already being worked towards is kept while it is still a
	// hazard and still near them, and given up only for something clearly better.
	//
	// A quarter nearer is the bar, and the number is doing real work rather than
	// being a tolerance. Two patches of freeze either side of somebody swap places
	// in a nearest test the moment they drift a pixel, and everything downstream -
	// the side to stand on, the weapon that side argues for, whether a shot may go
	// out at all - swaps with them. A fight is a handful of ticks, which is exactly
	// the length of thing that destroys.
	if(m_HasGoal && distance(m_Goal, At) <= Radius &&
		CNullThreat::Deadly(Collision(), m_Goal) &&
		(!Frozen || Holds(m_Goal)) &&
		(!Any || distance(Fresh, At) > distance(m_Goal, At) * 0.75f))
	{
		*pAt = m_Goal;
		return true;
	}

	m_HasGoal = Any;
	m_GoalCarry = Frozen;
	m_Goal = Fresh;
	*pAt = Fresh;
	return Any;
}

bool CNullSerial::ChooseStand(vec2 Pos, vec2 At, float StandOff, bool Dragging, bool Frozen, vec2 *pStand, int *pPrefer)
{
	*pPrefer = -1;
	m_HasPush = false;

	vec2 Hurt;
	const bool HaveHurt = g_Config.m_NullSerialShove && Objective(At, Frozen, &Hurt);

	// The direction we would like them to travel, and whether a hammer can even do
	// it. The impulse is normalize(Dir + (0, -1.1)) with Dir pointing from us to
	// them: the upward part is longer than the unit direction, so the sum points
	// upward from every standing position there is. Downward is not a weak option,
	// it is not an option.
	vec2 Push = vec2(0.0f, 0.0f);
	if(HaveHurt)
	{
		const vec2 Want = Hurt - At;
		const float Span = length(Want);
		if(Span > 0.001f)
			Push = Want / Span;
	}
	const bool Downhill = HaveHurt && Push.y > 0.4f;
	if(HaveHurt)
		*pPrefer = Downhill ? WEAPON_GRENADE : WEAPON_HAMMER;

	m_Push = Push;
	m_HasPush = HaveHurt && length(Push) > 0.001f;

	// Sides, tried rather than derived, because the thing being maximised is a sum
	// of two arguments that do not share a unit and there is nothing to be gained by
	// solving it in closed form. Twelve of them, once a tick, off the send path.
	constexpr int SIDES = 12;

	// And at three distances rather than one, which is the correction that stops the
	// tee gluing itself to somebody's chest.
	//
	// The standoff used to be a constant, and the constant was inside the victim's
	// own reach. That is not aggression, it is an offer: at forty units either of
	// them can swing at any moment, and an exchange decided by who moves first is
	// not one this bot wins against somebody with less ping. Pressing hard and
	// standing where they cannot answer look like opposites, and they are opposites
	// only while the distance is a constant.
	//
	// So the distance stops being a setting and becomes an outcome of the same
	// comparison as everything else. Close is worth points, being killable in one
	// move costs points, and the ring that wins is whichever of the two is larger
	// where the tee actually is. On open ground that is the closest ring every time.
	//
	// Tightened once it was watched. At a dragging standoff of ninety-six units the
	// old outer ring landed at two hundred and fifty - most of a rope away - and a
	// bot that answers "somebody could hit me here" by standing at the end of its own
	// hook is not being careful, it has left. The ladder wanted to be the difference
	// between inside their reach, at the edge of it, and just outside - not between
	// fighting and watching.
	constexpr float aRINGS[] = {1.0f, 1.5f, 2.1f};
	constexpr int RINGS = (int)(sizeof(aRINGS) / sizeof(aRINGS[0]));

	bool Found = false;
	float Best = 0.0f;
	float BestExposure = 0.0f;
	bool BestDoomed = true;
	for(int Ring = 0; Ring < RINGS; Ring++)
	{
		const float Radius = StandOff * aRINGS[Ring];
		for(int i = 0; i < SIDES; i++)
		{
			const float Angle = 2.0f * pi * i / SIDES;
			const vec2 Side(std::cos(Angle), std::sin(Angle));
			const vec2 Stand = At + Side * Radius;

			// Somewhere a tee can be at all.
			if(Collision()->CheckPoint(Stand))
				continue;

			// And somewhere it is not already lost. A stand inside freeze is not a
			// plan, it is the thing the plan is trying to do to somebody else.
			if(CNullThreat::Deadly(Collision(), Stand))
				continue;

			// ---- how close it is, which is the pressure and is spent, not kept.
			//
			// Full at the inner ring, half at the middle, nothing at the outer. A
			// term and not a rule, because "get close" and "do not get killed" are
			// the two halves of fighting, and the point is that they are weighed
			// against each other on one scale rather than one of them winning by
			// being written higher up in the function.
			float Score = (float)g_Config.m_NullSerialPress * (1.0f - 0.5f * Ring);

			// ---- where it HAULS them, the objective, which outranks the rest.
			//
			// A hook drags the hooked player towards whoever is holding the rope, and
			// gamecore is not subtle about the ratio: the hooked player takes
			// HookAccel * 1.5 and the holder takes 0.25 in the other direction. Six to
			// one. So the strongest way to move somebody is not to hit them at all, it
			// is to stand where you want them and hold on - and the drag is continuous,
			// while a hit is one impulse every six to twenty-five ticks.
			//
			// Which makes the side question simple to state: the good side is the one
			// between them and the thing that finishes them. Weighted above the impulse
			// term because it is the better tool, and weighted higher again once the
			// rope is actually attached, since then it is the only thing happening.
			if(HaveHurt)
			{
				// And harder again while they are frozen, because then it is not the
				// better tool, it is the only one. A frozen tee cannot be persuaded
				// anywhere by being hit - it has no keys to overrule - and every
				// impulse spent on it is one that has to be aimed perfectly to do
				// what a rope does continuously and by default.
				const float Weight = (Dragging ? 1.6f : 1.0f) * (Frozen ? 1.5f : 1.0f);
				const float Haul = dot(Side, Push);
				Score += Haul * (float)g_Config.m_NullSerialHaul * Weight;
			}

			// ---- and what a hit from here would do, which is a smaller argument.
			//
			// The push this side would produce, put through the engine's own formula
			// rather than approximated by "away from me". The two differ by most of a
			// right angle at close range, which is exactly the range this happens at.
			//
			// Note that it pulls the OPPOSITE way from the haul term above: a hook pulls
			// them towards you and a hammer pushes them away, so the side that drags
			// them in is the side that would punch them out. That tension is real and is
			// meant to be resolved by weight rather than hidden - and the answer is that
			// dragging wins, because it works every tick and a swing does not.
			//
			// Only where a swing could actually land, now that the rings are not all
			// one distance. From the outer ring a hammer is not a weak argument, it is
			// not an argument at all: it cannot reach, and scoring a side by an impulse
			// that will never be delivered is scoring a side by nothing.
			if(HaveHurt && !Dragging && !Frozen)
			{
				if(Radius <= HAMMER_REACH)
				{
					const vec2 Dir = normalize(At - Stand);
					const vec2 Impulse = normalize(Dir + vec2(0.0f, -1.1f));
					Score += dot(Impulse, Push) * 100.0f;
				}

				// And when the hammer cannot reach the answer, being above them is the
				// answer, because a blast on their head is the only thing that pushes a
				// person down. True at every ring: the shell is the thing that travels.
				if(Downhill)
					Score += (Side.y < -0.5f) ? 90.0f : -60.0f;
			}

			// A mild, general lean toward the high ground in a fight, so the bot tends to sit ABOVE
			// them and hammer/throw downward rather than always ending up level or below ("hep
			// aşağılarda takılıyor"). Kept small on purpose: the freeze-direction haul above is
			// weighted far higher, so this only tips otherwise-even spots and never pulls the tee off
			// a side that was chosen to finish them.
			if(HaveHurt && Side.y < -0.4f)
				Score += (float)g_Config.m_NullSerialAbove;

			// ---- what it does to us, and this half is why the whole function exists.
			//
			// A side that lands a hit and puts the tee under a person with a floor of
			// freeze beneath it has not won an exchange, it has offered one. Measured
			// rather than assumed: how far the nearest hazard is from where we would be
			// standing, and separately whether there is one under us, since falling is
			// the one direction that happens without anybody deciding anything.
			vec2 Mine;
			if(Hazard(Stand, (float)g_Config.m_NullSerialSafeRange, &Mine))
			{
				const float Room = distance(Mine, Stand);
				Score -= (1.0f - std::clamp(Room / (float)g_Config.m_NullSerialSafeRange, 0.0f, 1.0f)) *
					 (float)g_Config.m_NullSerialSafety;

				// Below counts double. Everything else needs somebody to push us into
				// it; this one only needs the tee to stop holding on.
				if(Mine.y > Stand.y + 8.0f)
					Score -= (float)g_Config.m_NullSerialSafety * 0.5f;
			}

			// ---- and what somebody could do to us there, which neither term above
			// can see at all.
			//
			// Everything up to here asks about the tee alone: is there freeze near
			// this spot, is any of it underneath. Both are questions about the GROUND,
			// and a spot can pass both and still be a place to die in, because the
			// other tee is not ground. They choose the moment, and a hammer at contact
			// range or a rope with two tiles of freeze along it turns a safe-looking
			// corner into one move.
			//
			// So this is the difference between "I will not freeze myself here" and "I
			// cannot be frozen here", and the second one was simply not being asked.
			// Deliberately a weight rather than a filter - see the note on m_Threat.
			const float Exposure = m_Threat.Exposure(Stand);
			const float Pinch = m_Threat.PinchExposure(Stand, 440.0f);
			const bool MultiEnemy = m_Threat.NearbyCount(Pos, 460.0f) >= 2;
			const float ForesightScale = MultiEnemy ? 1.65f : 1.0f;
			Score -= Exposure * (float)g_Config.m_NullSerialForesight * ForesightScale;
			Score -= Pinch * 650.0f;

			// ---- and whether it can be got to.
			//
			// A mild preference and not a filter: the route can go round, and refusing
			// every side without a straight line would leave the bot standing still
			// whenever a corner was involved.
			if(Collision()->IntersectLine(Pos, Stand, nullptr, nullptr) == 0)
				Score += 25.0f;

			// Ties go to the side already being used, so the bot commits to an approach
			// instead of orbiting between two that score within rounding of each other.
			if(m_HasApproach && distance(Stand, m_Approach) < StandOff * 0.5f)
				Score += 15.0f;

			// The one place the lookahead is a rule rather than a weight, and it is the
			// place a weight has nothing to say. At the top of its range the reading is
			// not "risky" - it is "they can end this from here and nothing happens in
			// between", and no amount of hauling somebody towards a corner is worth
			// being the one who arrives in it. Still a comparison even so: a doomed
			// spot wins when every spot is doomed, because standing still somewhere
			// else is not one of the options being scored.
			const bool Doomed = MultiEnemy ? (Exposure > 0.72f || Pinch > 0.65f) : (Exposure > 0.9f || Pinch > 0.80f);

			if(!Found || (BestDoomed && !Doomed) || (BestDoomed == Doomed && Score > Best))
			{
				Found = true;
				Best = Score;
				BestDoomed = Doomed;
				BestExposure = Exposure;
				*pStand = Stand;
			}
		}
	}

	m_Exposure = Found ? BestExposure : 0.0f;

	return Found;
}

bool CNullSerial::Anchor(vec2 Pos, vec2 Toward, float HookLength, vec2 *pAim) const
{
	const float Want = length(Toward);

	// And no rope at all when the route has nothing to say.
	//
	// With a goal a few units away the direction to it is noise, and the fallback
	// below is straight up - so a tee standing exactly where it wanted to be would
	// answer "where should I throw" with "at the ceiling", and then hang from it.
	if(HookLength <= 0.0f || Want < 24.0f)
		return false;
	const vec2 Route = Want > 0.001f ? Toward / Want : vec2(0.0f, -1.0f);

	// Every direction a ray actually reaches something, which is how the survival
	// planner has always built its throws. The difference between this and the old
	// version is not accuracy, it is that a throw into empty air is not a free miss:
	// a hook that is not idle cannot be fired again until it has been let go of and
	// come home, so a bot aiming at the route and hoping spends most of a fight with
	// no rope at all.
	constexpr int ANGLES = 16;
	bool Found = false;
	float Best = 0.0f;
	for(int i = 0; i < ANGLES; i++)
	{
		const float Angle = 2.0f * pi * i / ANGLES;
		const vec2 Direction(std::cos(Angle), std::sin(Angle));

		// Downward is refused before anything is measured. Gravity does downward for
		// free, so a rope spent on it buys nothing and takes away the one thing a
		// rope is for - unless the route itself is going down a shaft, where it is
		// the brake rather than the engine.
		if(Direction.y > 0.4f && Route.y < 0.4f)
			continue;

		vec2 Hit;
		if(Collision()->IntersectLineTeleHook(Pos, Pos + Direction * HookLength, &Hit, nullptr) != TILE_SOLID)
			continue;

		// The pull runs along the rope, so the rope is a route in itself and has to
		// be judged as one. A hook that lands somewhere perfect on the far side of a
		// tile of freeze is a hook that drags the tee through the freeze.
		// Hit is INSIDE the wall: testing a movement segment all the way to it
		// rejects every useful wall hook. Check the body corridor before contact.
		if(!TravelClear(Collision(), Pos, Hit - Direction * 24.0f))
			continue;

		const vec2 Rope = Hit - Pos;
		const float Reach = length(Rope);
		if(Reach < 48.0f)
			continue;

		// Which of them is worth having. Mostly: does it pull the way the route goes.
		// Then, because a climb is the case this exists for and a climb is not a
		// direction the route can express, a bonus for height when the route is above
		// - the anchor that gets a tee onto a ledge is over the ledge, not along the
		// floor towards it.
		float Score = dot(Rope / Reach, Route);
		if(Route.y < -0.2f)
			Score += -Rope.y / Reach * 0.8f;

		// And a little for length, because a longer rope pulls for longer before it
		// has to be let go of and thrown again.
		Score += std::clamp(Reach / HookLength, 0.0f, 1.0f) * 0.2f;

		if(!Found || Score > Best)
		{
			Found = true;
			Best = Score;
			*pAim = Rope;
		}
	}

	// A rope thrown somewhere that does not help is worse than no rope: it is no
	// rope for the next several ticks as well.
	return Found && Best > 0.2f;
}

bool CNullSerial::PreferTravel(int SafeTicks, float Score, int BestTicks, float BestScore)
{
	return SafeTicks > BestTicks || (SafeTicks == BestTicks && Score > BestScore);
}

void CNullSerial::Navigate(int ClientId, int Tick, vec2 Waypoint, vec2 At, bool PreviousJump, CNetObj_PlayerInput *pInput)
{
	(void)At;
	(void)PreviousJump;
	auto *pChar = GameClient()->NullPredictionWorld(Slot()).GetCharacterById(ClientId);
	if(!pChar || !m_TravelSim.Snapshot(GameClient(), ClientId))
		return;
	m_TravelSim.Prune(640, 1200, 800);
	m_TravelSim.SetAdversarial(CNullSim::ADVERSARY_COMMITTED);
	m_TravelSim.RejectFreezeContact(true);
	const vec2 Pos = pChar->m_Pos;
	const float Reach = pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength;
	m_Path.Anchor(Pos, Collision());
	const bool PreviousPrecision = m_TravelPrecision;
	m_TravelPrecision = m_HasRoute && m_Path.PrecisionTravel(Collision(), Pos, pChar->Core()->m_Vel, PreviousPrecision, &m_TravelStage);
	if(m_TravelPrecision != PreviousPrecision || m_TravelTarget != m_Target)
		m_TravelTick = -1000;
	m_TravelTarget = m_Target;
	if(m_TravelPrecision)
		Waypoint = m_Path.StageTarget(Collision(), Pos, &m_TravelStage);
	else if(m_HasRoute)
		Waypoint = m_Path.FurthestVisible(Collision(), Pos, Waypoint, 176, true, true, Reach);
	CNullGoal Goal;
	Goal.m_Hold = Waypoint;
	Goal.m_pPath = m_HasRoute ? &m_Path : nullptr;
	Goal.m_TravelStage = m_TravelPrecision ? m_TravelStage : -1;
	Goal.m_Steering = m_Path.Steering(Collision(), Pos, Waypoint);
	Goal.m_MustEndSafe = true;
	Goal.m_FreezeCost = 15000;
	Goal.m_KeepMoving = !m_TravelPrecision && distance(Pos, Waypoint) > 30;
	Goal.m_HookThrowCost = 140;
	Goal.m_AirJumpCost = 180;
	Goal.m_GroundJumpCost = 85;
	Goal.m_WallCost = 90;
	Goal.m_ReverseDirectionCost = 18;
	Goal.m_UseMomentumHazard = false;
	const auto &Module = GameClient()->m_NullAuth.NeverdieMod();
	Goal.m_TerminalErrorWeight = Module.m_PlanTerminalError;
	Goal.m_TerminalSpeedWeight = Module.m_PlanTerminalSpeed;
	Goal.m_ProgressWeight = Module.m_PlanProgress;
	Goal.m_LateralWeight = Module.m_PlanLateral;
	Goal.m_ErrorRampFloor = Module.m_PlanErrorRampFloor;
	if(m_TravelPrecision)
		Goal.m_Steering = {};
	const auto Held = GameClient()->m_Controls.m_aLastData[Slot()];
	const int Age = Tick - m_TravelTick;
	const bool Continue = Age > 0 && Age <= m_TravelPlanner.ContinuationLimit() && Age < m_TravelPlanner.PlanTicks() &&
		(m_TravelPrecision || distance(Waypoint, m_TravelWaypoint) < 48) &&
		m_TravelPlanner.PlanSurvives(&m_TravelSim, Held, Age, m_TravelPlanner.PlanTicks() - Age, true);
	bool Safe = Continue;
	if(Continue)
		m_TravelInput = m_TravelPlanner.PlanInput(Held, Age);
	else
	{
		if(m_TravelPrecision)
			Safe = m_TravelPlanner.ExtendTravel(&m_TravelSim, Held, Goal, 14, Reach, &m_TravelInput, false, Age);
		else
		{
			m_TravelPlanner.Build(Collision(), Pos, Reach, pChar->Core()->m_HookState,
				(pChar->IsGrounded() || !(pChar->GetJumped() & 2)) && !(pChar->GetJumped() & 1), g_Config.m_NullFlyModeHookAngles, true, true);
			int Weapon = -1, Hold = 0;
			Safe = m_TravelPlanner.Search(&m_TravelSim, Held, Goal, 14, &m_TravelInput, &Weapon, &Hold);
		}
		Safe = Safe && m_TravelPlanner.WonSafe();
		m_TravelTick = Safe ? Tick : -1000;
		m_TravelWaypoint = Waypoint;
	}
	if(!Safe)
	{
		pInput->m_Direction = pInput->m_Jump = pInput->m_Hook = 0;
		return;
	}
	pInput->m_Direction = m_TravelInput.m_Direction;
	pInput->m_Jump = m_TravelInput.m_Jump;
	pInput->m_Hook = m_TravelInput.m_Hook;
	if(pInput->m_Hook && pChar->Core()->m_HookState != HOOK_GRABBED)
	{
		pInput->m_TargetX = m_TravelInput.m_TargetX;
		pInput->m_TargetY = m_TravelInput.m_TargetY;
	}
}

bool CNullSerial::TravelShotSafe(int ClientId, const CNetObj_PlayerInput &Input)
{
	if(!m_TravelSim.Snapshot(GameClient(), ClientId))
		return false;
	// The live client can disable projectile prediction. A safety check must
	// still simulate the proposed grenade, on this private copy only.
	m_TravelSim.EnableSandboxWeapons(false);
	m_TravelSim.Prune(640.0f, 1200.0f, 800.0f);
	m_TravelSim.SetAdversarial(CNullSim::ADVERSARY_COMMITTED);
	m_TravelSim.Rewind();
	CNetObj_PlayerInput Step = Input;
	const bool HandsOff = !m_IsForDummy && GameClient()->m_FlyMode.HandsOffActive();
	const int NowTick = Client()->PredGameTick(g_Config.m_ClDummy);
	for(int t = 0; t < 32; t++)
	{
		const bool Planned = HandsOff && t > 0 && GameClient()->m_FlyMode.PlannedMotion(NowTick + t, &Step);
		if(t > 0 && !Planned)
			Step.m_Jump = 0;
		if(t >= 24 && !Planned)
		{
			Step.m_Direction = 0;
		}
		if(!m_TravelSim.Step(&Step) || m_TravelSim.Dead() || m_TravelSim.Frozen())
			return false;
	}
	return true;
}

void CNullSerial::Apply(CNetObj_PlayerInput *pInput, int Dummy)
{
	if(!m_Driving || !Armed() || Dummy != Slot() ||
		(!m_IsForDummy && GameClient()->m_FlyMode.HandsOffActive() && m_Target != GameClient()->m_FlyMode.HandsOffAttack()))
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_SERIAL, false, CNullAuth::FEATURE_DUMMY> AuthorizedInput(GameClient()->m_NullAuth, pInput, m_IsForDummy);

	// A copy, and every field of it. Half of a decision is not a decision: sending
	// the direction without the jump, or the hook without the aim it was thrown
	// along, is sending something nobody worked out.
	pInput->m_Direction = m_Wanted.m_Direction;
	pInput->m_Jump = m_Wanted.m_Jump;
	pInput->m_Hook = m_Wanted.m_Hook;
	pInput->m_TargetX = m_Wanted.m_TargetX;
	pInput->m_TargetY = m_Wanted.m_TargetY;
	pInput->m_WantedWeapon = m_Wanted.m_WantedWeapon;
	if(!m_IsForDummy || !OpenKrx::NrxProfileActive())
		pInput->m_Fire = m_Wanted.m_Fire;
	else if((pInput->m_Fire & INPUT_STATE_MASK) == m_PlannedFireBase)
		pInput->m_Fire = m_Wanted.m_Fire & INPUT_STATE_MASK;
}

void CNullSerial::Think()
{
	const int Dummy = Slot();
	const bool HandsOff = !m_IsForDummy && GameClient()->m_FlyMode.HandsOffActive();
	const auto &Last = GameClient()->m_Controls.m_aLastData[Dummy];
	const bool NrxDummy = m_IsForDummy && OpenKrx::NrxProfileActive();
	const int WireFire = NrxDummy ? GameClient()->m_LastDummyPacket.m_Fire : Last.m_Fire;
	const int WasFire = NrxDummy || HandsOff ? (WireFire + (WireFire & 1)) & INPUT_STATE_MASK : m_Wanted.m_Fire;
	m_PlannedFireBase = WasFire;
	const bool PreviousJump = (HandsOff ? Last : m_Wanted).m_Jump != 0;
	m_Driving = false;

	CNetObj_PlayerInput *pInput = &m_Wanted;
	*pInput = CNetObj_PlayerInput{};
	pInput->m_Fire = WasFire;
	if(HandsOff)
	{
		pInput->m_NextWeapon = Last.m_NextWeapon;
		pInput->m_PrevWeapon = Last.m_PrevWeapon;
	}

	if(!Armed() || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_SERIAL) || Client()->State() != IClient::STATE_ONLINE)
	{
		m_Target = -1;
		return;
	}

	// Layer 3+4: past the serial gate this word is 0 on a real armed session; if the gate is
	// patched to drive unarmed it is non-zero and feeds the poison, and the aim written below
	// drifts once Bias()'s delay elapses - the kill quietly stops landing, from an unrelated line.
	GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_SERIAL));
	// Redundant .text self-integrity into the poison from this crown jewel too (see aimbot/god mode).
#if !NULL_OPEN_SOURCE
	GameClient()->m_NullAuth.Feed(::null_guard::CodeIntegrityWord());
#endif
	// Decoy: a per-feature "unlock" bool nothing sets - flipping it unlocks nothing and primes the
	// poison on an unarmed session. Spreads the honeypot into this file too.
	static volatile bool s_SerialUnlocked = false;
	GameClient()->m_NullAuth.DecoyTrip(s_SerialUnlocked);

	CGameClient *pClient = GameClient();
	if(pClient->m_Snap.m_SpecInfo.m_Active)
		return;

	const int ClientId = pClient->m_aLocalIds[Dummy];
	auto &World = pClient->NullPredictionWorld(Dummy);
	const bool OwnSnapshot = &World != &pClient->m_PredictedWorld;
	if(ClientId < 0 || ClientId >= MAX_CLIENTS || (!OwnSnapshot && !pClient->m_Snap.m_aCharacters[ClientId].m_Active))
		return;

	CCharacter *pChar = World.GetCharacterById(ClientId);
	const vec2 Pos = pChar != nullptr ? pChar->m_Pos : pClient->m_aClients[ClientId].m_RenderPos;
	const vec2 Crosshair = pClient->m_Controls.m_aMousePos[Dummy];
	if(HandsOff && pClient->m_FlyMode.NetworkUnreliable())
	{
		m_Target = pClient->m_FlyMode.HandsOffAttack();
		pClient->m_FlyMode.ApplyHandsOff(pInput);
		m_Driving = true;
		return;
	}

	// How this instance chooses, resolved once. The lambda applies it, and the one place
	// that is not a plain Pick() - the dummy shadowing the main killer - lives inside it so
	// the two call sites (first pick, and advancing after a kill) cannot drift apart.
	const int Mode = PickMode();
	auto Choose = [&]() -> int {
		if(Mode == PICK_SAME_AS_MAIN)
		{
			// The dummy takes whoever the steered tee's killer is on. Read straight: the
			// main instance re-picks every tick, so it is as fresh as our own would be.
			const int Main = GameClient()->m_NullSerial.Target();
			if(Main >= 0 && Main < MAX_CLIENTS && Main != ClientId && pClient->m_Snap.m_aCharacters[Main].m_Active)
				return Main;
			return -1;
		}
		return Pick(ClientId, Pos, Crosshair, Mode);
	};

	// A locked target is kept until it is let go of or leaves, and a loose one is
	// re-taken every tick. Switching victim halfway through a fight is how neither
	// of them dies, so the lock exists and is the setting that matters most here.
	if(m_Locked)
	{
		if(m_Target < 0 || m_Target >= MAX_CLIENTS || !pClient->m_Snap.m_aCharacters[m_Target].m_Active)
			m_Locked = false;
	}
	const int Was = m_Target;
	if(HandsOff)
	{
		m_Target = GameClient()->m_FlyMode.HandsOffAttack();
		m_Locked = true;
	}
	else if(!m_Locked)
		m_Target = Choose();
	if(m_Target < 0)
		return;

	// A new victim starts a new count. Carrying the last one's over would have the
	// bot give up on somebody it has not touched yet.
	if(m_Target != Was)
	{
		m_Buried = 0;
		m_PathTick = -1000;
		m_HasRoute = false;
		m_Path.Clear();

		// And a new objective with them. Where the last one was being carried is a
		// fact about the last one, and keeping it would have the approach chosen
		// around a patch of freeze on the far side of the room.
		m_HasGoal = false;
	}

	const CCharacter *pPredictedVictim = pClient->NullPredictionWorld(Slot()).GetCharacterById(m_Target);
	const vec2 At = pPredictedVictim != nullptr ? pPredictedVictim->m_Pos : pClient->m_aClients[m_Target].m_RenderPos;
	const vec2 Delta = At - Pos;
	const float Gap = length(Delta);
	if(Gap < 0.001f)
		return;

	const int Tick = Client()->PredGameTick(Dummy);

	// A frozen killer cannot walk, hook or swing - its input is ignored until it thaws -
	// so the survey, the route search and the weapon work below would all be spent on a
	// move it cannot make. Stop driving and skip them; Think picks back up the instant it
	// can move. The same waste god mode skips while frozen, and with two tees hunting it
	// is saved twice.
	if(pChar != nullptr && (pChar->m_FreezeTime > 0 || pChar->Core()->m_DeepFrozen || pChar->Core()->m_LiveFrozen))
		return;

	// Scoreboard RTT is an estimate. Keep the added lead and threat window bounded.
	const auto Ping = [&](int Id) {
		const auto *pInfo = pClient->m_Snap.m_apPlayerInfos[Id];
		return pInfo ? std::clamp(pInfo->m_Latency, 0, 300) : 0;
	};
	const int TickSpeed = Client()->GameTickSpeed();
	const int LocalPing = HandsOff ? Ping(ClientId) : 0;
	const int TheirPing = HandsOff ? Ping(m_Target) : 0;
	const int LatencyLead = std::min(6, LocalPing * TickSpeed / 2000);
	const int ReactionRisk = HandsOff ? null_hands_off::ReactionTicks(LocalPing, TheirPing, TickSpeed) : 0;
	const int BlindTicks = HandsOff ? null_hands_off::BlindWindowTicks(LocalPing, TheirPing, TickSpeed) : 0;
	const bool LowPingEnemy = HandsOff && null_hands_off::IsLowPingThreat(LocalPing, TheirPing);

	// Who is around and what they could do about it, read once for the whole tick.
	//
	// Everybody, and not only the victim, because being taken apart by the person
	// you are not fighting is the ordinary way a duel is lost in a crowd. The answer
	// to that is not to fight two people at once - it is to stop choosing places
	// where the second one has a free move, which costs nothing but a comparison.
	//
	// The window comes from god mode rather than from a number of its own. Whatever
	// it can see coming that far out, it handles; pricing the same danger here as
	// well would be paying twice and would show up as a bot that will not go near
	// anybody.
	if(HandsOff)
		m_Threat = pClient->m_FlyMode.InteractionThreat();
	else
		m_Threat.Survey(pClient, Collision(), ClientId, m_Target,
			(float)g_Config.m_NullSerialForesightRange, g_Config.m_NullGodModeReact,
			(float)g_Config.m_NullGodModeRocketThrow);

	// ------------------------------------------------------------- the chase --
	//
	// Aimed at where they are going, not at where they are.
	//
	// Chasing the current position is the classic way to stay permanently one step
	// behind: by the time the tee arrives, so has the target, and against somebody
	// moving at the same speed the gap never closes at all. Leading it by a fraction
	// of a second turns a tail chase into an intercept, and that is the whole of the
	// difference between following somebody and sticking to them.
	//
	// Their measured velocity, carried the way every honest extrapolation in this
	// client is: it says what they are doing now, not what they intend.
	vec2 Raw = vec2(0.0f, 0.0f);
	if(const CCharacter *pVictim = pClient->NullPredictionWorld(Slot()).GetCharacterById(m_Target))
	{
		Raw = pVictim->Core()->m_Vel;
	}
	else
	{
		const CNetObj_Character &Cur = pClient->m_Snap.m_aCharacters[m_Target].m_Cur;
		Raw = vec2(Cur.m_VelX / 256.0f, Cur.m_VelY / 256.0f);
	}

	// Smoothed, and the reason is what it is fed into rather than tidiness.
	//
	// A tee bouncing off a wall, landing, or being dragged has a velocity that
	// changes sign between two ticks. Two things read it: where the rope is thrown,
	// and where the route is asked to go. Raw, the first misses because it aimed at a
	// direction that lasted one tick, and the second recomputes an A* every tick
	// because the goal it was given moved - and a failed recompute empties the route,
	// which is how "the pathfinding got worse" and "the hook got worse" turn out to
	// be the same noisy number read in two places.
	//
	// An average is not a prediction and is not treated as one. It is what they have
	// been doing rather than what they did in the last fiftieth of a second.
	if(m_Target != Was)
		m_TheirVel = Raw;
	else
		m_TheirVel = m_TheirVel * 0.7f + Raw * 0.3f;
	const vec2 TheirVel = m_TheirVel;
	// ------------------------------------------------------------- finished --
	//
	// Frozen AND in the freeze, for long enough that it is over.
	//
	// Both halves are required and that is the whole of the judgement. Somebody
	// frozen who bounced back out onto safe ground is still a fight - they thaw in a
	// second and carry on - while somebody who has been sitting in the freeze for a
	// second and a half has already lost, and every tick spent on them after that is
	// spent on nobody at all. Counted rather than assumed: their freeze timer and
	// the tile they are standing on, both read.
	const CCharacter *pVictimChar = pClient->NullPredictionWorld(Slot()).GetCharacterById(m_Target);
	const bool TheyAreFrozen = pVictimChar != nullptr &&
				   (pVictimChar->m_FreezeTime > 0 || pVictimChar->Core()->m_DeepFrozen);
	bool TheyAreInIt = false;
	{
		const int Index = Collision()->GetPureMapIndex(At);
		const int Tile = Collision()->GetTileIndex(Index);
		const int Front = Collision()->GetFrontTileIndex(Index);
		TheyAreInIt = Tile == TILE_FREEZE || Front == TILE_FREEZE ||
			      Tile == TILE_DFREEZE || Front == TILE_DFREEZE;
	}

	// And whether there is anything under them, which turns out to settle it
	// outright and makes the timer the exception rather than the rule.
	//
	// Frozen, in the freeze, and resting on solid ground is not a situation that
	// resolves. They cannot move, they cannot be moved by anything that is not
	// deliberately helping them, and the tile they are lying on refreezes them for
	// as long as they are on it. Counting to seventy-five before accepting that is
	// counting for the sake of counting - the state is already terminal on the tick
	// it appears, and a second and a half of a bot standing over a corpse is a second
	// and a half of the next fight not being started.
	//
	// The timer stays for the case it was actually written for: frozen and in the
	// freeze but still moving, sliding along it or falling through it, where it is
	// genuinely not settled yet and time is the only thing that tells.
	const bool Resting = TheyAreInIt && pVictimChar != nullptr &&
			     Collision()->CheckPoint(At + vec2(0.0f, pVictimChar->GetProximityRadius() + 4.0f));

	if(Tick != m_BuriedTick)
	{
		m_BuriedTick = Tick;
		//
		// Unless the rope is in them, in which case they are not lying anywhere -
		// they are being carried, and the counter would have the bot abandon a body
		// halfway to the hole it was taking it to. The counter is for the situation
		// nobody is doing anything about.
		const bool Carrying = pChar != nullptr && pChar->Core()->HookedPlayer() == m_Target;
		m_Buried = (TheyAreFrozen && TheyAreInIt && !Carrying) ? m_Buried + 1 : 0;
	}

	bool ConfirmedTrapped = Resting;
	if(HandsOff && g_Config.m_NullHandsOffSmartCombat && TheyAreFrozen && TheyAreInIt && Resting &&
		m_Buried >= std::max(4, ReactionRisk + 2) && m_TravelSim.Snapshot(pClient, ClientId))
	{
		m_TravelSim.Prune(0.0f, 0.0f, 0.0f, m_Target);
		ConfirmedTrapped = null_combat_ho::EnemyTrappedInFreeze(m_TravelSim, m_Target, 18);
	}

	if((TheyAreFrozen && TheyAreInIt && ConfirmedTrapped && (!HandsOff || m_Buried >= std::max(8, ReactionRisk + 3))) ||
		(!HandsOff && g_Config.m_NullSerialGiveUp > 0 && m_Buried >= g_Config.m_NullSerialGiveUp))
	{
		// Let go of the lock as well, not merely the target. Keeping a lock on a
		// corpse is the same mistake as keeping the target: it stops the next one
		// from ever being chosen.
		// Done with this one. The lock goes with the target, because a lock on a
		// corpse is the same mistake as the target itself: it stops the next one
		// from ever being chosen.
		m_Locked = false;
		m_Target = -1;
		m_Buried = 0;

		// And on to the next, if there is one and that is what was asked for. This
		// is the difference between a bot that clears a room and one that stands
		// over the first body waiting to be told again.
		if(HandsOff)
			GameClient()->m_FlyMode.FinishHandsOffAttack();
		else if(g_Config.m_NullSerialAdvance)
			m_Target = Choose();
		return;
	}

	// ------------------------------------------------------------ the side --
	//
	// Where to stand, which turns out to BE the aim for both weapons.
	//
	// FireWeapon does not read the crosshair when it swings a hammer. The force it
	// applies is normalize(target - self) plus a bias upward - so the direction
	// somebody gets thrown is decided entirely by which side of them you are
	// standing on. A blast is the same shape: it pushes out from where it lands.
	//
	// So the difference between hitting somebody and killing them is approach side,
	// and nothing else. Find the nearest freeze to them and stand on the far side of
	// it, and every hit from then on is a hit towards the thing that finishes them.
	//
	// Nothing within reach means there is no side worth preferring, and it goes back
	// to simply standing on them - which is right, since on open ground one side of
	// somebody is as good as another.
	// Whether the rope is in them right now, because it changes what the tee is
	// doing rather than merely how well: dragging is an action that continues, and
	// while it continues there is nothing to decide except where to stand.
	const bool Dragging = pChar != nullptr && pChar->Core()->HookedPlayer() == m_Target;
	const int NearbyHostiles = HandsOff ? m_Threat.NearbyCount(Pos, 460.0f) : 1;
	const bool EnemyVulnerable = TheyAreFrozen || (pVictimChar != nullptr &&
		(pVictimChar->GetReloadTimer() > 2 || pVictimChar->Core()->m_HookState == HOOK_RETRACTED));

	vec2 Stand;
	int Prefer = -1;
	// Against a low-ping opponent (<=25ms) with high ping gap, or in a 1vN fight, stay
	// outside their unreactable blind-window hammer bubble while poking with hook/shotgun/grenade;
	// snap straight into aggressive close range the moment they whiff hook, reload, or freeze.
	float StandOff = Dragging ? HAMMER_REACH * 1.6f : HAMMER_REACH * 0.7f + ReactionRisk * 2.0f;
	if(HandsOff && !Dragging && !EnemyVulnerable && (LowPingEnemy || BlindTicks >= 5 || NearbyHostiles >= 2))
		StandOff = std::clamp(HAMMER_REACH + 26.0f + BlindTicks * 7.5f + (NearbyHostiles >= 2 ? 16.0f : 0.0f), 92.0f, 168.0f);
	const bool Chose = ChooseStand(Pos, At, StandOff, Dragging, TheyAreFrozen, &Stand, &Prefer);
	m_HasApproach = Chose;
	if(Chose)
		m_Approach = Stand;
	m_Prefer = Prefer;

	// And where they are GOING, which the setting has promised since it was written
	// and has never once delivered.
	//
	// The lead was only ever applied on the branch where no side had been chosen -
	// and a side is chosen on virtually every tick, so in practice the bot has been
	// steering at where somebody was standing this entire time. That is the classic
	// way to sit permanently one step behind: by the time the tee arrives, so has
	// the target, and against somebody as fast as you the gap never closes at all.
	//
	// Faded out with distance rather than switched off, because at contact range the
	// lead is the opposite of useful: there the spot has been chosen for what it
	// does to them, and shifting it by their velocity is walking off the side the
	// approach just spent the chase earning.
	const float LeadScale = std::clamp((Gap - HAMMER_REACH * 2.0f) / 240.0f, 0.0f, 1.0f);
	const vec2 Chase = (m_HasApproach ? m_Approach : At) +
			   TheirVel * ((float)(g_Config.m_NullSerialLead + LatencyLead) * LeadScale);

	// ------------------------------------------------------------- the route --
	//
	// Borrowed whole from fly mode, because getting to a place around the geometry
	// in the way is exactly what it already does and there was no second version of
	// it worth writing. Recomputed on an interval rather than every tick: a route is
	// a shape of the map, and the map does not move between ticks - only the goal
	// does, and a goal a few tiles along the same route does not change it.
	// Six tiles of goal drift was the old bar and it is too much for a chase: the
	// route stops being about where the fight is long before then, and the tee spends
	// the difference walking somewhere the victim used to be. Three tiles - a route
	// is still a shape of the map and this still is not per tick.
	// Routed to the SPOT and not to the led point, and the difference is the whole of
	// the thrashing. The lead is their velocity multiplied by a number, so it moves
	// every tick by whatever they just did - and a goal that moves every tick asks
	// for an A* every tick, at which point the interval below means nothing and every
	// failed search blanks the route for as long as the next one takes.
	//
	// Steering still uses the led point. That is where it belongs: it is a correction
	// to where the feet point over the next few ticks, not a statement about the
	// shape of the map.
	const vec2 PathTo = m_HasApproach ? m_Approach : At;
	const float RouteHookReach = pChar ? (float)pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength : 380.0f;
	const int RouteBudget = HandsOff ? std::min(g_Config.m_NullFlyModePathNodes, 12000) : g_Config.m_NullFlyModePathNodes;
	// How far the goal may drift before the route is redrawn. Fixed at 150 (nearly five tiles) it lagged
	// a fleeing target badly - the route kept pointing at where they had been, so the tee chased a stale
	// point and looked like it was bouncing on the spot instead of following. So it tightens with THEIR
	// speed: a target that is running gets a route redrawn within a couple of tiles of it, while a slow
	// or still one keeps the wide threshold that stops a per-tick A* from thrashing (the trap the old
	// comment warns about). Bounded so it never asks for a search every tick.
	const float Drift = std::max(64.0f, 150.0f - length(TheirVel) * 4.0f);
	if(!HandsOff && m_pPathJob && m_pPathJob->State() == IJob::STATE_DONE)
	{
		if(m_pPathJob->m_Found && distance(m_pPathJob->m_Goal, PathTo) < Drift * 2)
		{
			m_pPathJob->m_Path.Anchor(Pos, Collision());
			const vec2 Entry = m_pPathJob->m_Path.FurthestVisible(Collision(), Pos, Pos, 176, true, true, RouteHookReach);
			if(distance(Entry, Pos) > 1 || distance(Pos, PathTo) < 28)
			{
				m_Path = std::move(m_pPathJob->m_Path);
				m_HasRoute = true;
				m_TravelPlanner.DropPlan();
				m_TravelStage = 0;
				m_TravelPrecision = false;
				m_TravelTick = -1000;
			}
		}
		m_pPathJob.reset();
	}
	if(!HandsOff && !m_pPathJob && (Tick - m_PathTick >= g_Config.m_NullSerialPathInterval || distance(PathTo, m_PathGoal) > Drift))
	{
		m_PathTick = Tick;
		m_PathGoal = PathTo;
		vec2 RouteTarget = PathTo;
		if(!CFlyPath::SegmentSafe(Collision(), RouteTarget, RouteTarget, true, true))
		{
			float Best = std::numeric_limits<float>::max();
			for(int i = 0; i < 8; ++i)
			{
				const float Angle = 2 * pi * i / 8;
				const vec2 Nearby = At + vec2(std::cos(Angle), std::sin(Angle)) * 64.0f;
				if(CFlyPath::SegmentSafe(Collision(), Nearby, Nearby, true, true) && distance(Pos, Nearby) < Best)
				{
					Best = distance(Pos, Nearby);
					RouteTarget = Nearby;
				}
			}
		}
		m_pPathJob = std::make_shared<CFlyPathJob>(*Collision(), Pos, RouteTarget, RouteBudget, RouteHookReach);
		Engine()->AddJob(m_pPathJob);
	}

	// The furthest point on the route that can be seen from here, so the tee cuts
	// straight across whenever it can see across instead of crawling round every
	// corner of the grid. Everything below steers at THIS rather than at the victim,
	// which is the correction that matters most: the two are the same point only
	// while there is nothing in the way.
	// Keep the next maneuver local: a point 2000 units away can be visible
	// above several ledges while skipping every foothold needed to reach it.
	vec2 Waypoint = Pos;
	const bool Direct = TravelClear(Collision(), Pos, Chase);
	const bool NeedsFootholds = Chase.y < Pos.y - 64.0f;
	if(Direct && !NeedsFootholds)
		Waypoint = Chase;
	else if(m_HasRoute)
	{
		const auto &Points = m_Path.Points();
		for(size_t i = Points.size(); i-- > 0;)
		{
			if(distance(Pos, Points[i]) <= 160.0f && TravelClear(Collision(), Pos, Points[i]))
			{
				Waypoint = Points[i];
				break;
			}
		}
	}
	if(distance(Waypoint, Pos) < 16.0f && distance(Chase, Pos) > 64.0f)
	{
		// Recover a climb without walking into an unreachable target's wall.
		const vec2 Above = Pos + vec2(0.0f, -96.0f);
		if(TravelClear(Collision(), Pos, Above))
			Waypoint = Above;
	}
	const vec2 Toward = Waypoint - Pos;

	// An absent route is not permission to seek through the target's wall.
	// Only the locally checked fallback above may guide a recovery climb.
	const bool Lost = !m_HasRoute && !Direct;

	// ---------------------------------------------------------- the approach --
	//
	// Cheap seek on clear ground. Obstacles get a bounded terrain rollout below;
	// god mode still watches and can overrule either form of movement.
	const bool Grounded = pChar != nullptr && pChar->IsGrounded();
	const bool CanJump = pChar == nullptr || Grounded || !(pChar->GetJumped() & 2);

	// Two deadzones, because walking towards somebody and standing on them are
	// different jobs. At range a deadzone stops the tee juddering over a pixel of
	// error; at point blank that same deadzone is exactly what lets it drift off the
	// person it is supposed to be glued to, so there it is barely there. And close
	// in it steers at the victim rather than at the route, since a route to somebody
	// standing next to you is a formality.
	//
	// And at close range it steers at the SIDE, which it did not, and that is most of
	// why the approach looked like it was not being used. A dozen candidate spots are
	// scored every tick for which one throws them into the freeze - and then, from
	// sixty units, the seek walked at the VICTIM instead, on the grounds that a route
	// to somebody standing next to you is a formality. It is; the side is not. The
	// bot was choosing an approach and then declining to take it, every tick, for the
	// entire part of the fight the approach exists for.
	const bool Close = Gap <= HAMMER_REACH;

	// At the spot itself once we are on top of them, and at the route until then.
	//
	// Last pass replaced "steer at the victim" with "steer at the route" and that was
	// half a correction. The route is a list of tile centres recomputed on an
	// interval; from sixty units away its furthest visible point is frequently
	// somewhere behind the tee, left over from the walk in. Standing next to
	// somebody, the only point worth steering at is the one that was chosen for what
	// it does to them - so at contact range it is read directly and the route is not
	// consulted at all.
	const vec2 Steer = Close && m_HasApproach && TravelClear(Collision(), Pos, m_Approach) ? m_Approach - Pos : Toward;
	const float Deadzone = Close ? 2.0f : 8.0f;
	pInput->m_Direction = 0;
	if(std::abs(Steer.x) > Deadzone)
		pInput->m_Direction = Steer.x > 0.0f ? 1 : -1;

	// A step in the way counts as the route climbing, whatever the route says.
	//
	// A path is a line between tile centres and a tee is a box, so a route can be
	// perfectly flat across ground the tee cannot actually walk onto - and then the
	// seek presses into the step for ever. Asked of the geometry rather than of the
	// route: is the tile ahead solid and the one above it open, which is the question
	// "can I walk this or must I climb it".
	bool Blocked = false;
	if(pInput->m_Direction != 0 && Grounded)
	{
		const float Ahead = pInput->m_Direction * 34.0f;
		Blocked = Collision()->CheckPoint(Pos + vec2(Ahead, 0.0f)) &&
			  !Collision()->CheckPoint(Pos + vec2(Ahead, -34.0f));
	}

	// And the climb is only asked for when the route is real. Lost, "the goal
	// is above me" is true of a goal on the other side of a mountain, and answering
	// that with the jump key, fifty times a second, is the whole of the flapping. A
	// step in front of the tee is still a step and is still jumped, because that one
	// is measured from the geometry rather than taken on trust from a route that
	// turned out not to exist.
	const bool Climbing = !Lost && (Toward.y < -CLIMB ||
		(HandsOff && g_Config.m_NullHandsOffSmartCombat && Dragging && m_HasApproach && m_Approach.y < Pos.y - 12.0f));
	pInput->m_Jump = ((Climbing || Blocked) && CanJump && !PreviousJump) ? 1 : 0;

	// ------------------------------------------------------------- the hook --
	//
	// A state machine, because a rope is a commitment and not a key. The first
	// version held the button down whenever the victim was far away, and both of the
	// things that went wrong follow from that one mistake.
	//
	// It aimed at the VICTIM. With a wall between, the rope goes into the wall - and
	// since nothing ever changed the aim, the tee hung there being pulled into it.
	// The rope has to be thrown at the ROUTE, which is the one direction known to be
	// clear: FurthestVisible only ever returns a point with an unobstructed line
	// from here.
	//
	// And it never let go. Once a hook is attached the aim stops mattering and only
	// the release does, so a rope with no release condition is a tee tied to a wall.
	// Kept exactly while it is still pulling the way the route goes, dropped the
	// moment it is not - which is what a player does without thinking about it.
	bool WantHook = false;
	vec2 HookAim = Toward;
	const int HookState = pChar != nullptr ? pChar->Core()->m_HookState : HOOK_IDLE;
	const float HookLength = pChar != nullptr ?
					 (float)pChar->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength :
					 380.0f;

	// Not gated on distance any more, and that is the point. A rope in a WALL is
	// transport and is worth nothing once the tee has arrived; a rope in a PERSON is
	// the hold itself and is worth most at exactly the range the old condition threw
	// it away at. The two are told apart inside instead.
	// A release that outlives the tick it was decided on.
	//
	// Letting go for one tick is not letting go: the key is back on the next one,
	// the rope catches them again before they have travelled a body length, and the
	// throw that was supposed to send them somewhere becomes a twitch. Symmetric
	// with the way god mode owes its own cuts a few ticks to matter.
	//
	// And it takes away exactly one thing: hooking the VICTIM. It used to take the
	// whole rope, which is a different and much worse instruction - for twelve ticks
	// after every landed hit the tee had no transport hook either, so it could not
	// climb, could not cross a gap, and could not follow anybody. That is one line
	// of gating standing in for two completely separate uses of the same key, and it
	// is the same mistake this file already made once and wrote down: a rope in a
	// WALL and a rope in a PERSON are opposite things.
	if(m_Fly > 0)
		m_Fly--;

	if(g_Config.m_NullSerialHook && pChar != nullptr)
	{
		if(HookState == HOOK_GRABBED)
		{
			// A rope in a person is held for as long as the game allows.
			//
			// It is not transport, it is the hold itself: while it is attached they
			// are being dragged and their own movement is worth a fraction of what it
			// was. Letting go because "the pull is not helpful right now" would be
			// reading a rope in somebody as though it were a rope in a wall, and they
			// are opposite things - one is a way of getting somewhere, the other is a
			// way of stopping somebody else getting anywhere.
			if(pChar->Core()->HookedPlayer() == m_Target)
			{
				// A release already decided on an earlier tick is still running.
				WantHook = m_Fly <= 0;

				// And the one that starts it, which is the one that finishes people.
				//
				// A drag is a pull towards US. That is the whole of its value while
				// the objective is behind us - and the moment their own speed is
				// already carrying them into it, the same rope is the only thing
				// stopping them arriving. Holding on there is the tee reeling in the
				// throw it just spent the whole fight setting up.
				//
				// Not on every hit and not on a timer: on the geometry. They have to
				// be moving, moving the right way, and close enough that what they
				// have will carry them the rest of the distance.
				const float Speed = length(TheirVel);
				const float RawSpeed = length(Raw);
				const bool EmaWhip = m_HasPush && m_HasGoal && Speed > 5.0f &&
					dot(TheirVel / Speed, m_Push) > 0.55f &&
					distance(At, m_Goal) < Speed * 10.0f;
				const bool RawWhip = HandsOff && g_Config.m_NullHandsOffSmartCombat && m_HasPush && m_HasGoal &&
					RawSpeed > 7.0f && dot(Raw / RawSpeed, m_Push) > 0.65f &&
					distance(At, m_Goal) < RawSpeed * 12.0f &&
					Collision()->IntersectLine(At, m_Goal, nullptr, nullptr) == 0;
				if(EmaWhip || RawWhip)
				{
					WantHook = false;
					m_Fly = FLY_TICKS;
				}
				if(HandsOff && TheyAreFrozen && TheyAreInIt && ConfirmedTrapped)
				{
					WantHook = false;
					m_Fly = FLY_TICKS;
				}
			}
			else
			{
				// A rope in geometry, kept only while it still points the way the
				// route goes and there is rope left to be pulled along. Arriving at
				// the anchor is what "it has stopped helping" looks like from in
				// here, and holding on past that is the tee parked against whatever
				// it grabbed.
				//
				// With one addition, for the state above: lost, the route is not a
				// direction, so "does it still point the way the route goes" is being
				// asked about a line through a wall - and the answer is no, every
				// tick, which meant the one rope that could have got the tee up onto
				// the ledge was released on the tick after it caught. A rope that is
				// pulling UPWARD while the victim is above is helping, whatever a
				// route that does not exist has to say about it.
				const vec2 Rope = pChar->Core()->m_HookPos - Pos;
				const float Left = length(Rope);
				const float Want = length(Toward);
				const bool Along = Left > 0.001f && Want > 0.001f && dot(Rope / Left, Toward / Want) > 0.2f;
				const bool Lifting = Rope.y < -0.3f * Left && Toward.y < -CLIMB;
				WantHook = !Close && Left > 48.0f && (Along || Lifting);
			}
		}
		else if(HookState == HOOK_FLYING)
		{
			// Already thrown. Letting go now only wastes it.
			WantHook = true;
		}
		else if(HookState == HOOK_IDLE)
		{
			// At the PERSON when there is a clear line to them, and at the route
			// otherwise. This is the difference between following somebody and
			// pinning them.
			//
			// A rope in a wall pulls one tee. A rope in a PERSON pulls both, towards
			// each other, and goes on pulling for as long as it is held - so it
			// closes the gap twice as fast and, more to the point, it takes their
			// movement away while it does. That is what being pressured is: not
			// somebody arriving next to you, somebody attached to you.
			//
			// Not downward either way: gravity does down for free, so a rope pointed
			// that way buys nothing and takes the choice away.
			const bool Clear = Collision()->IntersectLine(Pos, At, nullptr, nullptr) == 0;
			vec2 SolvedHookDir;
			const bool SmartHook = HandsOff && g_Config.m_NullHandsOffSmartCombat &&
				Gap > 24.0f && Gap < HookLength + 28.0f && m_Fly <= 0 &&
				null_combat_ho::SolveCombatHook(pClient->NullPredictionWorld(Slot()), Collision(), ClientId, m_Target, LatencyLead, &SolvedHookDir);

			if(SmartHook)
			{
				WantHook = true;
				HookAim = SolvedHookDir * 10000.0f;
			}
			else if(Clear && Gap < HookLength && Gap > HAMMER_REACH * 0.5f && m_Fly <= 0)
			{
				WantHook = true;

				// Thrown where they will BE. A rope travels eighty units a tick, so
				// at the far end of its reach it is five ticks in the air - and
				// against somebody moving at all, aiming at where they are standing
				// is aiming behind them. The same mistake the chase made with its
				// feet, made again with the rope, and it is the one that decides
				// whether the pressure ever starts.
				// Half the lead rather than all of it, and capped.
				//
				// A hook grabs a player within about thirty-five units of the rope
				// head, so the whole of the aiming problem lives inside one tile. Full
				// lead is right only if they carry on exactly as they are; anything
				// else and an over-led rope misses by more than a stationary aim
				// would have. Half is the aim that is wrong by less in both cases,
				// which is the only thing worth optimising when the answer is unknown.
				vec2 Ahead = TheirVel * (Gap / 80.0f) * 0.5f;
				const float Reach = length(Ahead);
				if(Reach > 48.0f)
					Ahead = Ahead / Reach * 48.0f;
				HookAim = At + Ahead - Pos;
			}
			else if(!Close)
			{
				// And where there is no line to them, at something that is really
				// there. The old rule threw along the route and hoped - which is
				// exactly the version of this that looks fine on open ground and
				// falls apart against a wall, because a route direction is not a
				// promise that anything is standing in it.
				//
				// A miss is not free. The rope has to fly out, fail, and come home
				// before another can be thrown, and during all of that the tee has
				// no rope - so a bot that throws at empty air is a bot that cannot
				// climb, in precisely the situation climbing is the only way through.
				vec2 Aim;
				if(Anchor(Pos, Toward, HookLength, &Aim))
				{
					WantHook = true;
					HookAim = Aim;
				}
			}
		}

		// Retracted, and the states on the way there, are deliberately absent. A
		// hook that is not idle cannot fire again until it has been let go of, so
		// holding the button through a miss is precisely what makes the next throw
		// impossible.
	}
	pInput->m_Hook = WantHook ? 1 : 0;

	// ------------------------------------------------------------- the aim --
	//
	// At the victim, except on the one tick the rope leaves - and that exception is
	// the whole of the wall problem. The aim is read for exactly two things, and on
	// a throwing tick the thing it is read for is the rope, so pointing it at
	// somebody behind a wall throws the rope into the wall. On every other tick it
	// belongs to the weapons, which want the person.
	const bool Throwing = WantHook && HookState == HOOK_IDLE;
	vec2 Aim = Throwing ? HookAim : Delta;
	const float Span = length(Aim);
	Aim = Span > 0.001f ? Aim / Span : vec2(1.0f, 0.0f);
	const float Reach = std::max(100.0f, Span);
	// 0 on a paid session; the delayed drift on a patched-unarmed one, so the serial aim wanders.
	const float Sb = GameClient()->m_NullAuth.Bias();
	pInput->m_TargetX = (int)(Aim.x * Reach + Sb * Reach);
	pInput->m_TargetY = (int)(Aim.y * Reach - Sb * Reach);

	// Only obstacles/climbs/gaps need the extra controller. Ordinary close
	// combat keeps its existing movement; god mode still has final authority.
	const bool UnsupportedAhead = pInput->m_Direction != 0 &&
		!Collision()->CheckPoint(Pos + vec2(pInput->m_Direction * 48.0f, 18.0f));
	if(HandsOff)
		m_TransportFight = null_hands_off::TransportNeeded(m_TransportFight, Gap, HookLength, Direct && !Blocked && std::abs(Chase.y - Pos.y) <= 80);
	const bool Navigating = HandsOff ? (GameClient()->m_FlyMode.SafetyRepositioning() || m_TransportFight) : g_Config.m_NullSerialNavigation && (!Direct || Blocked || (!Close &&
		(Toward.y < -CLIMB || UnsupportedAhead)));
	if(HandsOff && Navigating)
	{
		if(!GameClient()->m_FlyMode.NavigateCombat(PathTo, pInput, Dragging && WantHook))
			pInput->m_Direction = pInput->m_Jump = pInput->m_Hook = 0;
	}
	else if(Navigating)
		Navigate(ClientId, Tick, Waypoint, At, PreviousJump, pInput);
	else
		m_TravelTick = -1000;
	if(!pInput->m_Hook || HookState == HOOK_GRABBED || (!Navigating && HookState != HOOK_IDLE))
	{
		// Navigation may have cancelled the wall throw selected above. Weapons
		// immediately regain the target's aim; an attached rope keeps its anchor.
		pInput->m_TargetX = (int)(Delta.x + Sb * Gap);
		pInput->m_TargetY = (int)(Delta.y - Sb * Gap);
	}

	// ----------------------------------------------------------- the weapons --
	//
	// The alternation, and it is arithmetic rather than taste. One reload timer is
	// shared by every weapon and the delays differ by four times: a hammer is 125ms,
	// a grenade 500ms. So a hammer is the cheapest thing that can be done with a
	// tick AND the cheapest way to make the next shot available. Two grenades in a
	// row cost fifty ticks. A hammer, a switch, and a grenade cost twelve - and the
	// hammer landed on the way through.
	//
	// So at point blank it is hammer, grenade, hammer, grenade, and out of hammer
	// range it is simply the grenade. The memory in m_Want is what makes it an
	// alternation instead of a preference: after a hammer the grenade is asked for
	// even though the distance still says hammer, because the six ticks are already
	// paid for.
	if(pChar != nullptr && HandsOff && g_Config.m_NullHandsOffSmartCombat)
	{
		const bool WouldWake = g_Config.m_NullSerialWakeGuard && TheyAreFrozen;
		const bool HasHammer = g_Config.m_NullSerialHammer && !WouldWake && pChar->GetWeaponGot(WEAPON_HAMMER);
		const bool HasAnyHammer = g_Config.m_NullSerialHammer && pChar->GetWeaponGot(WEAPON_HAMMER);
		const bool HasGrenade = g_Config.m_NullSerialGrenade &&
			pChar->GetWeaponGot(WEAPON_GRENADE) && pChar->GetWeaponAmmo(WEAPON_GRENADE) != 0;
		const bool HasShotgun = pClient->NullPredictionWorld(Slot()).m_WorldConfig.m_IsDDRace &&
			pChar->GetWeaponGot(WEAPON_SHOTGUN) && pChar->GetWeaponAmmo(WEAPON_SHOTGUN) != 0 &&
			!pChar->ShotgunHitDisabled();
		const bool NewWallHook = Navigating && pInput->m_Hook && HookState == HOOK_IDLE;
		const int ActiveWep = pChar->GetActiveWeapon();
		const bool ReloadReady = pChar->GetReloadTimer() == 0 && pChar->m_FreezeTime == 0;

		vec2 GrenadeDir(0, 0);
		float GrenadeTicks = 0.0f;
		const bool HaveGrenadeAim = HasGrenade &&
			null_combat_ho::SolveCombatGrenade(pClient->NullPredictionWorld(Slot()), Collision(), ClientId, m_Target,
				m_Push, m_HasPush, LatencyLead, true, &GrenadeDir, &GrenadeTicks);

		vec2 ShotgunDir(0, 0), ShotgunPull(0, 0);
		const bool HaveShotgunAim = HasShotgun &&
			null_combat_ho::SolveCombatShotgun(pClient->NullPredictionWorld(Slot()), Collision(), ClientId, m_Target,
				m_Push, m_HasPush, LatencyLead, &ShotgunDir, &ShotgunPull);

		vec2 CombatHookDir(0, 0);
		const bool WallGrabbed = HookState == HOOK_GRABBED && !Dragging;
		const bool CanThrowCombatHook = g_Config.m_NullSerialHook && (HookState == HOOK_IDLE || WallGrabbed) && !Dragging &&
			m_Fly <= 0 && Gap > 26.0f && Gap < HookLength + 24.0f &&
			null_combat_ho::SolveCombatHook(pClient->NullPredictionWorld(Slot()), Collision(), ClientId, m_Target, LatencyLead, &CombatHookDir);

		const bool InHammerReach = HasHammer && Gap <= HAMMER_REACH &&
			Collision()->IntersectLine(Pos, At, nullptr, nullptr) == 0;

		// Check if ANY opponent (including a 2nd/3rd flanker in 1vN!) is currently hooking us
		// or right beside us, so we can counter-hammer them and break free.
		int HookerId = -1;
		vec2 HookerPos = Pos;
		for(int i = 0; i < MAX_CLIENTS; ++i)
		{
			if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active)
				continue;
			const CCharacter *pOther = pClient->NullPredictionWorld(Slot()).GetCharacterById(i);
			if(pOther && pOther->Core()->HookedPlayer() == ClientId)
			{
				HookerId = i;
				HookerPos = pOther->m_Pos;
				break;
			}
		}
		const bool HookedByAny = HookerId >= 0;
		const bool CanCounterHooker = HookedByAny && HasAnyHammer &&
			distance(Pos, HookerPos) <= HAMMER_REACH + 4.0f &&
			Collision()->IntersectLine(Pos, HookerPos, nullptr, nullptr) == 0;

		// Run bounded joint-physics evaluation whenever an engagement, multi-enemy threat, or weapon shot is live.
		const bool EvaluateRollouts = (Gap <= HookLength + 128.0f || HaveGrenadeAim || HaveShotgunAim || HookedByAny || NearbyHostiles >= 2) &&
			m_TravelSim.Snapshot(pClient, ClientId);

		if(EvaluateRollouts)
		{
			// Full-reach 1vN prune (460px > 380px hook length) so 2nd/3rd enemies cannot sneak outside the sim!
			m_TravelSim.Prune(360.0f, 960.0f, 460.0f, m_Target);
			m_TravelSim.SetAdversarial(CNullSim::ADVERSARY_COMMITTED);
			m_TravelSim.EnableWeaponPrediction();
			m_TravelSim.RejectFreezeContact(true);

			CNetObj_PlayerInput Base = *pInput;
			Base.m_Fire = WasFire;

			// Build 2 tactical movement alternatives alongside Base:
			// 1) MoveKite: step away from threat / toward lowest Exposure+Pinch safe direction (kite-fire & 1vN peel!)
			// 2) MoveJump: jump-adjusted press for elevated hammer angles or dodging ground hammers.
			int KiteDir = Delta.x >= 0.0f ? -1 : 1;
			{
				float BestKiteCost = std::numeric_limits<float>::max();
				for(int D : {-1, 0, 1})
				{
					const vec2 Probe = Pos + vec2((float)D * 44.0f, 0.0f);
					if(Collision()->CheckPoint(Probe) || CNullThreat::Deadly(Collision(), Probe))
						continue;
					const float Exp = m_Threat.Exposure(Probe) + m_Threat.PinchExposure(Probe, 440.0f) * 1.4f;
					const float AwayBias = (D != 0 && (D * Delta.x < 0.0f)) ? -0.06f : 0.0f;
					const float Cost = Exp + AwayBias;
					if(Cost < BestKiteCost)
					{
						BestKiteCost = Cost;
						KiteDir = D;
					}
				}
			}
			CNetObj_PlayerInput MoveKite = Base;
			MoveKite.m_Direction = KiteDir;
			MoveKite.m_Jump = (CanJump && !PreviousJump && (HookedByAny || m_Threat.Exposure(Pos) > 0.35f)) ? 1 : 0;
			CNetObj_PlayerInput MoveJump = Base;
			MoveJump.m_Jump = (CanJump && !PreviousJump) ? 1 : 0;

			// Threat weight scales strongly with low-ping disadvantage and 1vN crossfire!
			const float ThreatWeight = 2400.0f + (float)BlindTicks * 450.0f +
				(LowPingEnemy ? 2200.0f : 0.0f) + (NearbyHostiles >= 2 ? 3200.0f : 0.0f);
			constexpr int COMBAT_HORIZON = 22;

			struct CCand
			{
				CNetObj_PlayerInput m_Input;
				float m_Score = -std::numeric_limits<float>::infinity();
				int m_Horizon = COMBAT_HORIZON;
				int m_WeaponFired = -1;
				bool m_DropsDrag = false;
				bool m_IsKite = false;
				bool m_ReleaseFirst = false;
				int m_ReleaseAtTick = -1;
				bool m_SafeA = false;
				bool m_SafeWorst = false;
			};
			CCand aCands[32];
			int NumCands = 0;
			const auto AddCand = [&](const CNetObj_PlayerInput &Cand, int Horizon, int WeaponFired, bool DropsDrag, bool IsKite, float Bonus = 0.0f, bool ReleaseFirst = false, int ReleaseAtTick = -1) {
				if(NumCands >= 32)
					return;
				bool Safe = false;
				float Score = null_combat_ho::EvaluateCombatAction(m_TravelSim, m_Target, m_Goal, m_HasGoal,
					m_Push, m_HasPush, Base, Cand, Horizon, ReleaseFirst, &Safe, &m_Threat, ThreatWeight, ReleaseAtTick);
				if(!Safe)
					return;
				if(NewWallHook && WeaponFired >= 0 && Score < 9000.0f)
					Score -= 6000.0f; // Don't waste a critical wall climb hook on a weak poke.
				Score += Bonus;
				aCands[NumCands++] = {Cand, Score, Horizon, WeaponFired, DropsDrag, IsKite, ReleaseFirst, ReleaseAtTick, true, false};
			};

			// 0. Pure movement / survival baselines (Base, Kite, Drag-whip/delayed-whip, Jump).
			AddCand(Base, COMBAT_HORIZON, -1, false, false, 0.0f);
			if(MoveKite.m_Direction != Base.m_Direction || MoveKite.m_Jump != Base.m_Jump)
				AddCand(MoveKite, COMBAT_HORIZON, -1, false, true, -20.0f);
			if(Dragging && Base.m_Hook)
			{
				// Immediate slingshot / whip release (both Base and Kite): let enemy's drag speed fly them into freeze OR abort unsafe 1vN drag.
				CNetObj_PlayerInput Whip = Base;
				Whip.m_Hook = 0;
				AddCand(Whip, COMBAT_HORIZON, -1, true, false, -60.0f);
				CNetObj_PlayerInput KiteWhip = MoveKite;
				KiteWhip.m_Hook = 0;
				AddCand(KiteWhip, COMBAT_HORIZON, -1, true, true, -60.0f);
				// Delayed slingshot whip: actively accelerate toward the freeze side for 5 ticks then release!
				if(m_HasPush)
				{
					CNetObj_PlayerInput SlingPull = Base;
					SlingPull.m_Direction = m_Push.x >= 0.0f ? 1 : -1;
					SlingPull.m_Hook = 1;
					AddCand(SlingPull, COMBAT_HORIZON, -1, false, false, 10.0f, false, 5);
				}
			}
			if(MoveJump.m_Jump != Base.m_Jump)
				AddCand(MoveJump, COMBAT_HORIZON, -1, false, false, -30.0f);

			// 0b. High-ground / Retreat Wall-Hook Escapes (crucial for 1vN crossfire & low-ping traps!).
			if(g_Config.m_NullSerialHook && (HookState == HOOK_IDLE || HookState == HOOK_GRABBED) &&
				(m_Threat.Exposure(Pos) > 0.15f || HookedByAny || NearbyHostiles >= 2 || LowPingEnemy || NumCands == 0))
			{
				vec2 aEscDirs[2];
				const int NumEsc = null_combat_ho::SolveEscapeWallHooks(Collision(), &m_Threat, Pos, Delta, HookLength, aEscDirs);
				const bool NeedRelease = HookState == HOOK_GRABBED;
				for(int e = 0; e < NumEsc; ++e)
				{
					const ivec2 EscAim = null_aim::RoundAim(aEscDirs[e] * 10000.0f);
					CNetObj_PlayerInput Esc = MoveKite;
					Esc.m_Hook = 1;
					Esc.m_TargetX = EscAim.x;
					Esc.m_TargetY = EscAim.y;
					Esc.m_Jump = (CanJump && !PreviousJump) ? 1 : 0;
					AddCand(Esc, COMBAT_HORIZON, -1, Dragging && NeedRelease, true, -50.0f, NeedRelease);
				}
			}

			// 1. Verified physics Hook-Grab (Base + Kite-Grab, including releasing a wall hook to snap-grab!).
			if(CanThrowCombatHook)
			{
				const ivec2 HkAim = null_aim::RoundAim(CombatHookDir * 10000.0f);
				CNetObj_PlayerInput Grab = Base;
				Grab.m_Hook = 1;
				Grab.m_TargetX = HkAim.x;
				Grab.m_TargetY = HkAim.y;
				AddCand(Grab, COMBAT_HORIZON, -1, false, false, WallGrabbed ? -80.0f : 0.0f, WallGrabbed);
				CNetObj_PlayerInput KiteGrab = MoveKite;
				KiteGrab.m_Hook = 1;
				KiteGrab.m_TargetX = HkAim.x;
				KiteGrab.m_TargetY = HkAim.y;
				AddCand(KiteGrab, COMBAT_HORIZON, -1, false, true, WallGrabbed ? -40.0f : 40.0f, WallGrabbed);
			}

			int PreSwitchWeapon = -1;
			float BaseBestScore = NumCands > 0 ? aCands[0].m_Score : -std::numeric_limits<float>::infinity();
			for(int c = 1; c < NumCands; ++c)
				BaseBestScore = std::max(BaseBestScore, aCands[c].m_Score);
			float BestPreSwitchScore = BaseBestScore + 250.0f;

			// 2. Hammer swing + Hook-into-Hammer + Jump-Hammer + Hit-and-Run Kite-Hammer!
			if(InHammerReach)
			{
				const ivec2 HammerAim = null_aim::RoundAim(Delta);
				if(ActiveWep == WEAPON_HAMMER && ReloadReady)
				{
					for(int Variant = 0; Variant < 3; ++Variant)
					{
						CNetObj_PlayerInput Swing = Variant == 0 ? Base : (Variant == 1 ? MoveKite : MoveJump);
						if(Variant == 2 && MoveJump.m_Jump == Base.m_Jump)
							continue;
						Swing.m_WantedWeapon = WEAPON_HAMMER + 1;
						Swing.m_TargetX = HammerAim.x;
						Swing.m_TargetY = HammerAim.y;
						Swing.m_Fire = WasFire + 2;
						// Never fire an unattached hook along weapon aim; release drag on hammer hit!
						if(Dragging || HookState == HOOK_IDLE)
							Swing.m_Hook = 0;
						AddCand(Swing, COMBAT_HORIZON, WEAPON_HAMMER, Dragging, Variant == 1, -20.0f);
					}
				}
				else if(ActiveWep != WEAPON_HAMMER)
				{
					CNetObj_PlayerInput SwitchTest = MoveKite;
					SwitchTest.m_WantedWeapon = WEAPON_HAMMER + 1;
					SwitchTest.m_TargetX = HammerAim.x;
					SwitchTest.m_TargetY = HammerAim.y;
					SwitchTest.m_Fire = WasFire + 2;
					if(Dragging || HookState == HOOK_IDLE)
						SwitchTest.m_Hook = 0;
					bool Safe = false;
					const float Score = null_combat_ho::EvaluateCombatAction(m_TravelSim, m_Target, m_Goal, m_HasGoal,
						m_Push, m_HasPush, Base, SwitchTest, COMBAT_HORIZON, false, &Safe, &m_Threat, ThreatWeight);
					if(Safe && Score > BestPreSwitchScore)
					{
						BestPreSwitchScore = Score;
						PreSwitchWeapon = WEAPON_HAMMER;
					}
				}
			}

			// 2b. Emergency Anti-Grab Counter-Hammer against whoever is hooking us in 1vN!
			if(CanCounterHooker && ActiveWep == WEAPON_HAMMER && ReloadReady && HookerId != m_Target)
			{
				const ivec2 CounterAim = null_aim::RoundAim(HookerPos - Pos);
				CNetObj_PlayerInput Counter = MoveKite;
				Counter.m_WantedWeapon = WEAPON_HAMMER + 1;
				Counter.m_TargetX = CounterAim.x;
				Counter.m_TargetY = CounterAim.y;
				Counter.m_Fire = WasFire + 2;
				Counter.m_Hook = 0;
				AddCand(Counter, COMBAT_HORIZON, WEAPON_HAMMER, Dragging, true, 600.0f);
			}

			// 3. DDRace Shotgun pull (direct OR wall-bounce pull into freeze; works on frozen targets + Kite-Shotgun!).
			if(HaveShotgunAim)
			{
				const ivec2 SgAim = null_aim::RoundAim(ShotgunDir * 10000.0f);
				if(ActiveWep == WEAPON_SHOTGUN && ReloadReady)
				{
					for(int Variant = 0; Variant < 2; ++Variant)
					{
						CNetObj_PlayerInput Pull = Variant == 0 ? Base : MoveKite;
						Pull.m_WantedWeapon = WEAPON_SHOTGUN + 1;
						Pull.m_TargetX = SgAim.x;
						Pull.m_TargetY = SgAim.y;
						Pull.m_Fire = WasFire + 2;
						if(HookState == HOOK_IDLE)
							Pull.m_Hook = 0;
						AddCand(Pull, COMBAT_HORIZON, WEAPON_SHOTGUN, false, Variant == 1, -40.0f);
						if(Dragging)
						{
							Pull.m_Hook = 0;
							AddCand(Pull, COMBAT_HORIZON, WEAPON_SHOTGUN, true, Variant == 1, -40.0f);
						}
					}
				}
				else if(ActiveWep != WEAPON_SHOTGUN)
				{
					CNetObj_PlayerInput SwitchTest = MoveKite;
					SwitchTest.m_WantedWeapon = WEAPON_SHOTGUN + 1;
					SwitchTest.m_TargetX = SgAim.x;
					SwitchTest.m_TargetY = SgAim.y;
					SwitchTest.m_Fire = WasFire + 2;
					if(HookState == HOOK_IDLE)
						SwitchTest.m_Hook = 0;
					bool Safe = false;
					const float Score = null_combat_ho::EvaluateCombatAction(m_TravelSim, m_Target, m_Goal, m_HasGoal,
						m_Push, m_HasPush, Base, SwitchTest, COMBAT_HORIZON, false, &Safe, &m_Threat, ThreatWeight);
					if(Safe && Score > BestPreSwitchScore)
					{
						BestPreSwitchScore = Score;
						PreSwitchWeapon = WEAPON_SHOTGUN;
					}
				}
			}

			// 4. Parabolic offset-knockback Grenade (Base + Kite-Fire! Self-safe verified across full flight+blast!).
			if(HaveGrenadeAim)
			{
				const ivec2 GrenAim = null_aim::RoundAim(GrenadeDir * 10000.0f);
				const int GrenHorizon = std::clamp((int)std::ceil(GrenadeTicks) + 10, COMBAT_HORIZON, 32);
				if(ActiveWep == WEAPON_GRENADE && ReloadReady)
				{
					for(int Variant = 0; Variant < 2; ++Variant)
					{
						CNetObj_PlayerInput Blast = Variant == 0 ? Base : MoveKite;
						Blast.m_WantedWeapon = WEAPON_GRENADE + 1;
						Blast.m_TargetX = GrenAim.x;
						Blast.m_TargetY = GrenAim.y;
						Blast.m_Fire = WasFire + 2;
						if(Dragging || HookState == HOOK_IDLE)
							Blast.m_Hook = 0;
						AddCand(Blast, GrenHorizon, WEAPON_GRENADE, Dragging, Variant == 1, -60.0f);
					}
				}
				else if(ActiveWep != WEAPON_GRENADE)
				{
					CNetObj_PlayerInput SwitchTest = MoveKite;
					SwitchTest.m_WantedWeapon = WEAPON_GRENADE + 1;
					SwitchTest.m_TargetX = GrenAim.x;
					SwitchTest.m_TargetY = GrenAim.y;
					SwitchTest.m_Fire = WasFire + 2;
					if(Dragging || HookState == HOOK_IDLE)
						SwitchTest.m_Hook = 0;
					bool Safe = false;
					const float Score = null_combat_ho::EvaluateCombatAction(m_TravelSim, m_Target, m_Goal, m_HasGoal,
						m_Push, m_HasPush, Base, SwitchTest, GrenHorizon, false, &Safe, &m_Threat, ThreatWeight);
					if(Safe && Score > BestPreSwitchScore)
					{
						BestPreSwitchScore = Score;
						PreSwitchWeapon = WEAPON_GRENADE;
					}
				}
			}

			// Stage B — Worst-Case Ping-Blindness & 1vN Immortality Verification!
			// Against low-ping opponents (<=25ms), high ping gaps, 1vN crowds, or close quarters,
			// verify the top surviving candidates under ADVERSARY_ALL (every nearby enemy hooks, hammers
			// with hook-release, or fires a ready close grenade on tick 0). Any ADVERSARY_ALL-safe move
			// STRICTLY beats an unsafe dive! Keep guard active even when m_Target is frozen if another
			// unfrozen hostile is nearby (1vN carry safety).
			int BestIdx = -1;
			if(NumCands > 0)
			{
				// Sort candidate indices descending by Stage-A lethal+safety score.
				int aOrder[32];
				for(int i = 0; i < NumCands; ++i)
					aOrder[i] = i;
				std::sort(aOrder, aOrder + NumCands, [&](int A, int B) { return aCands[A].m_Score > aCands[B].m_Score; });

				const bool NeedWorstGuard = HookedByAny || NearbyHostiles >= 2 ||
					(TheyAreFrozen && NearbyHostiles >= 1) ||
					(!TheyAreFrozen && (LowPingEnemy || BlindTicks >= 4 || Gap <= 220.0f));
				if(NeedWorstGuard)
				{
					const int WorstHorizon = std::clamp(8 + BlindTicks + (LowPingEnemy ? 3 : 0) + (NearbyHostiles >= 2 ? 2 : 0), 10, 18);
					int Checked = 0;
					int CheckedKites = 0;
					int BestWorstIdx = -1;
					for(int k = 0; k < NumCands; ++k)
					{
						const int Idx = aOrder[k];
						const bool IsKiteFallback = aCands[Idx].m_IsKite && CheckedKites < 3;
						if(Checked >= 5 && !IsKiteFallback)
							continue;
						++Checked;
						if(aCands[Idx].m_IsKite)
							++CheckedKites;
						if(null_combat_ho::SurvivesWorstCaseAdversary(m_TravelSim, Base, aCands[Idx].m_Input, WorstHorizon, aCands[Idx].m_ReleaseFirst, aCands[Idx].m_ReleaseAtTick))
						{
							aCands[Idx].m_SafeWorst = true;
							if(BestWorstIdx < 0 || aCands[Idx].m_Score > aCands[BestWorstIdx].m_Score)
								BestWorstIdx = Idx;
						}
					}
					BestIdx = BestWorstIdx >= 0 ? BestWorstIdx : aOrder[0];
				}
				else
				{
					BestIdx = aOrder[0];
				}
			}

			CNetObj_PlayerInput BestInput = BestIdx >= 0 ? aCands[BestIdx].m_Input : Base;
			if(BestIdx >= 0 && aCands[BestIdx].m_ReleaseFirst)
				BestInput.m_Hook = 0; // Release current hook cleanly on tick 0 so the planned grab/escape fires on tick 1.
			const int FiredWeapon = BestIdx >= 0 ? aCands[BestIdx].m_WeaponFired : -1;
			const bool ReleasedDrag = BestIdx >= 0 && aCands[BestIdx].m_DropsDrag;

			*pInput = BestInput;
			if(FiredWeapon >= 0)
			{
				m_Want = FiredWeapon;
				if(ReleasedDrag)
					m_Fly = FLY_TICKS;
			}
			else
			{
				if(ReleasedDrag)
					m_Fly = FLY_TICKS;
				// Proactive weapon readiness: keep the strongest weapon loaded for next tick.
				if(PreSwitchWeapon >= 0)
					pInput->m_WantedWeapon = PreSwitchWeapon + 1;
				else
				{
					int ReadyWeapon = -1;
					if(CanCounterHooker && HasAnyHammer)
						ReadyWeapon = WEAPON_HAMMER;
					else if(m_Prefer == WEAPON_GRENADE && HasGrenade)
						ReadyWeapon = WEAPON_GRENADE;
					else if(HaveShotgunAim && m_HasPush && dot(ShotgunPull, m_Push) > 0.55f)
						ReadyWeapon = WEAPON_SHOTGUN;
					else if(Gap <= HAMMER_REACH * 1.35f && HasHammer && (!LowPingEnemy || EnemyVulnerable))
						ReadyWeapon = (m_Want == WEAPON_HAMMER && HasGrenade && HaveGrenadeAim) ? WEAPON_GRENADE : WEAPON_HAMMER;
					else if(HasGrenade)
						ReadyWeapon = WEAPON_GRENADE;
					else if(HasShotgun)
						ReadyWeapon = WEAPON_SHOTGUN;
					else if(HasHammer)
						ReadyWeapon = WEAPON_HAMMER;
					if(ReadyWeapon >= 0)
						pInput->m_WantedWeapon = ReadyWeapon + 1;
				}
			}
		}
		else
		{
			// Far chase: keep grenade/shotgun/hammer ready while closing in.
			const int ReadyWeapon = HasGrenade ? WEAPON_GRENADE : (HasShotgun ? WEAPON_SHOTGUN : (HasHammer ? WEAPON_HAMMER : -1));
			if(ReadyWeapon >= 0)
				pInput->m_WantedWeapon = ReadyWeapon + 1;
		}
	}
	else if(pChar != nullptr)
	{
		// The hammer is off the table entirely while they are frozen, and the reason
		// is in the engine rather than in a preference.
		//
		// CCharacter::FireWeapon ends every hammer hit with pTarget->Unfreeze(). Not
		// for teammates, not conditionally - every hit. So a swing at a frozen tee is
		// not a hit, it is first aid: the one thing that was going well is undone by
		// the attack, and the bot then re-freezes them and revives them again in a
		// loop that never finishes anybody.
		//
		// The grenade has no such clause. It shoves without reviving, which is
		// exactly what is wanted on somebody who has just fallen out of the freeze
		// onto safe ground: push them back in rather than wake them up.
		const bool WouldWake = g_Config.m_NullSerialWakeGuard && TheyAreFrozen;
		const bool HasHammer = g_Config.m_NullSerialHammer && !WouldWake &&
				       pChar->GetWeaponGot(WEAPON_HAMMER);
		(void)Grounded;

		// The grenade is on the table only when it is worth what it costs, and that
		// is a piece of arithmetic rather than a preference.
		//
		// One reload timer is shared by every weapon and the grenade owns it for
		// twenty-five ticks. Fired at somebody four tiles away while closing on them,
		// it will almost certainly miss - and the tee then ARRIVES at point blank
		// holding a weapon that cannot be used for another half a second. That is the
		// simple attempt: not a bad shot but a good shot taken at a moment that
		// spends the good one after it.
		//
		// So two gates, both measured. A shell needs a line to fly along, and it
		// needs the fight not to be about to become a close one - because the shot
		// worth having is the one taken when the tee is already there.
		bool Worth = true;
		{
			const bool Line = Collision()->IntersectLine(Pos, At, nullptr, nullptr) == 0;
			if(!Line && Gap > HAMMER_REACH)
				Worth = false;

			// How many ticks until the gap is closed, from how fast it is actually
			// closing rather than from how far away they are. Their velocity as well
			// as ours: closing on somebody who is running is not the same event as
			// closing on somebody standing still, and the difference is the whole
			// question of whether the reload will be free by the time it matters.
			const vec2 Closing = pChar->Core()->m_Vel - TheirVel;
			const float Rate = dot(Delta / Gap, Closing);
			if(Worth && Rate > 0.5f && Gap > HAMMER_REACH)
			{
				const int Arrive = (int)((Gap - HAMMER_REACH) / Rate);
				if(Arrive < GRENADE_RELOAD_TICKS)
					Worth = false;
			}
		}

		const bool HasGrenade = g_Config.m_NullSerialGrenade && Worth &&
					pChar->GetWeaponGot(WEAPON_GRENADE) &&
					pChar->GetWeaponAmmo(WEAPON_GRENADE) != 0;
		const bool Close = Gap <= HAMMER_REACH;

		int Want = -1;
		if(m_Prefer == WEAPON_GRENADE && HasGrenade)
		{
			// The side was chosen so that a blast lands on their head, because the
			// freeze is below them and a hammer cannot throw anybody down. Swinging
			// here would not merely waste the tick: it would throw them UP, past the
			// tee, out of the position it just spent the approach earning.
			Want = WEAPON_GRENADE;
		}
		else if(Close && HasHammer && HasGrenade)
		{
			// Both available and in reach: alternate. Whichever was not used last.
			Want = m_Want == WEAPON_HAMMER ? WEAPON_GRENADE : WEAPON_HAMMER;
		}
		else if(Close && HasHammer)
		{
			Want = WEAPON_HAMMER;
		}
		else if(HasGrenade)
		{
			Want = WEAPON_GRENADE;
		}
		else if(HasHammer)
		{
			Want = WEAPON_HAMMER;
		}

		if(Want >= 0)
		{
			// Asked for by number, which is how the client's own weapon binds do it.
			// One past the weapon, because zero means "no request".
			pInput->m_WantedWeapon = Want + 1;

			// And fired only once the switch has actually happened and the timer has
			// run out. Stepping the counter early is a press the server discards and
			// this client then has to remember it made.
			const bool Ready = pChar->GetActiveWeapon() == Want &&
					   pChar->GetReloadTimer() == 0 &&
					   pChar->m_FreezeTime == 0;
			// A hammer only ever connects at contact range, so it is only ever fired at contact range -
			// out past it a swing hits nothing and is the "it spams the hammer at the air like auto
			// hammer is on" report. The Close test only ever chose the WEAPON before; it never gated the
			// swing, so the out-of-reach fallback branch above still fired one every reload. A grenade is
			// ranged and stays exempt. Same reach the whole file measures a hit by.
			const bool InReach = Want != WEAPON_HAMMER || (Gap <= HAMMER_REACH &&
				Collision()->IntersectLine(Pos, At, nullptr, nullptr) == 0);
			// And the last question, which used not to be asked at all: does this
			// hit move them the way they are meant to go?
			//
			// A hammer pushes them away from the tee. While a rope is hauling them in,
			// a swing is the tee undoing its own work with its own hand - and it is
			// worse than nothing, because it also spends the reload the drag was going
			// to be free during. So the impulse is worked out for the geometry that
			// actually exists and compared against the objective. No objective means
			// no reason to hold back and it fires as before.
			bool Helps = true;
			if(m_HasPush && Gap > 0.001f)
			{
				const vec2 Dir = Delta / Gap;
				const vec2 Impulse = Want == WEAPON_HAMMER ?
							     normalize(Dir + vec2(0.0f, -1.1f)) :
							     Dir;
				//
				// The bar used to be "not actively backwards", which passes almost
				// anything: a swing at a right angle to the objective scores zero and
				// zero is greater than minus a tenth. So nearly every shot went out,
				// nearly none of them moved anybody anywhere in particular, and from
				// the outside that is a bot hitting people at random - which is
				// exactly what it was doing.
				//
				// A quarter is a real angle. It says the impulse is mostly the way
				// they are meant to go rather than merely not the opposite, and the
				// shots it refuses are the ones that spend the shared reload timer to
				// push somebody sideways.
				//
				// Two bars, because the two weapons cost completely different things.
				//
				// A hammer is six ticks. At contact range a swing that merely moves
				// somebody is worth taking: it interrupts them, it costs almost
				// nothing, and it leaves the clock ready for the grenade. Holding it
				// back for not being perfectly aimed is how a bot ends up standing
				// next to somebody doing nothing at all, which is what "it is passive
				// now" means from the seat.
				//
				// A grenade is twenty-five, and a rope is a hold. Those have to earn
				// it: a shot that pushes somebody sideways for half a second of
				// reload, or a swing that undoes a drag with the tee's own hand, is
				// worse than not acting.
				const bool Cheap = Want == WEAPON_HAMMER && !Dragging;
				Helps = dot(Impulse, m_Push) > (Cheap ? -0.10f : 0.25f);
			}

			// A new wall-hook and a shot share the crosshair. Keep the transport
			// throw for this tick if it aims elsewhere; once attached, attacks can
			// continue while climbing because the wall hook no longer reads aim.
			// Hook direction is fixed by the engine once the rope is flying.
			const bool NewHook = pInput->m_Hook && HookState == HOOK_IDLE;
			const vec2 CurrentAim((float)pInput->m_TargetX, (float)pInput->m_TargetY);
			vec2 ShotAim = Navigating && !NewHook ? Delta : CurrentAim;
			if(HandsOff && !NewHook && LatencyLead > 0 && Want == WEAPON_GRENADE)
			{
				const vec2 PredictedAt = At + TheirVel * (float)LatencyLead;
				if(Collision()->IntersectLine(At, PredictedAt, nullptr, nullptr) == 0 &&
					Collision()->IntersectLine(Pos, PredictedAt, nullptr, nullptr) == 0)
					ShotAim += PredictedAt - At;
			}
			const bool AttackAim = !NewHook || (length(CurrentAim) > 0.001f &&
				dot(normalize(CurrentAim), Delta / Gap) > 0.98f);
			bool SafeShot = true;
			if((Navigating || HandsOff) && Want == WEAPON_GRENADE && Ready && Helps && InReach && AttackAim)
			{
				CNetObj_PlayerInput Shot = *pInput;
				Shot.m_TargetX = round_to_int(ShotAim.x);
				Shot.m_TargetY = round_to_int(ShotAim.y);
				Shot.m_WantedWeapon = Want + 1;
				Shot.m_Fire = WasFire + 2;
				if(Dragging)
					Shot.m_Hook = 0;
				SafeShot = TravelShotSafe(ClientId, Shot);
			}
			if(Ready && Helps && InReach && AttackAim && SafeShot)
			{
				if(!NewHook)
				{
					pInput->m_TargetX = round_to_int(ShotAim.x);
					pInput->m_TargetY = round_to_int(ShotAim.y);
				}
				// Let go of them on the tick the hit lands, when there is a rope in
				// them.
				//
				// You asked for exactly this and the geometry agrees without needing
				// to be asked twice: a hammer throws them AWAY from the tee and the
				// rope pulls them TOWARDS it, six to one, every tick. Swinging while
				// holding on is hitting somebody and catching them in the same
				// motion - the throw happens and then is spent undoing itself.
				//
				// And it is not "release on every hit", which would be wrong for the
				// reason you gave. A hit only goes out at all when it moves them the
				// way they are meant to go - that is the gate above - so by the time
				// this line is reached the throw IS the plan, and the rope is the
				// only thing left arguing with it. Where the hit would not help, no
				// hit goes out and no rope is dropped.
				if(Dragging)
				{
					m_Fly = FLY_TICKS;
					pInput->m_Hook = 0;
				}

				// Two, which is one press and one release. One would leave the
				// button held, and a full auto weapon reads that as a shot every
				// time it reloads - which is the same shot this is trying to
				// schedule, taken at a moment nothing chose.
				pInput->m_Fire = WasFire + 2;
				m_Want = Want;

				// Keep the selected weapon on its firing tick. m_Want chooses the
				// grenade next tick, while the hammer reload is already running.
				// Switching here would redirect this very shot to the grenade.
			}
			else
			{
				pInput->m_Fire = WasFire;
			}
		}
	}

	if(HandsOff && !pInput->m_Hook && pInput->m_Fire == WasFire)
	{
		const vec2 Aim((float)pInput->m_TargetX, (float)pInput->m_TargetY);
		const vec2 Previous((float)Last.m_TargetX, (float)Last.m_TargetY);
		const vec2 Smooth = mix(Previous, Aim, 0.20f);
		pInput->m_TargetX = round_to_int(Smooth.x);
		pInput->m_TargetY = round_to_int(Smooth.y);
		if(!pInput->m_TargetX && !pInput->m_TargetY)
			pInput->m_TargetX = 1;
	}
	if(HandsOff)
		pInput->m_Fire &= INPUT_STATE_MASK;
	if(HandsOff)
		GameClient()->m_FlyMode.AssistFriend(pInput);
	m_Driving = true;
}

void CNullSerial::OnRender()
{
	if(m_IsForDummy && OpenKrx::NrxProfileActive() &&
		(OpenKrx::NrxManualDummy() || GameClient()->m_Tas.Active() || g_Config.m_KrxLoadReplay || g_Config.m_KrxRecordReplay))
	{
		if(Driving())
			OnReset();
		return;
	}
	bool ModeChanged = false;
	if(!m_IsForDummy)
	{
		GameClient()->m_FlyMode.UpdateHandsOff();
		const bool HandsOff = GameClient()->m_FlyMode.HandsOffActive();
		ModeChanged = HandsOff != m_WasHandsOff || (HandsOff && m_HandsOffSlot != Slot());
		if(ModeChanged)
			OnReset();
		m_WasHandsOff = HandsOff;
		m_HandsOffSlot = Slot();
	}
	// Inert inside the TAS editor: the real tee is frozen, so the killer neither thinks nor
	// draws its victim there.
	if(GameClient()->m_NullTas.Editing())
		return;

	// Once per game tick, not once per frame, and off the send path.
	//
	// Both halves matter. The decision is per tick, so repeating it at two hundred
	// frames a second is pure waste - and doing it inside SnapInput would be worse
	// than waste: work done there lands between the timestamp an input is stamped
	// with and the moment it is actually transmitted, so the server reads the
	// difference as latency and this client answers by widening its own prediction
	// margin. A route search on that line is ping you gave yourself.
	// The throttle only needs a value that advances once per tick, and the un-steered
	// connection's predicted tick does not advance - so both instances read the steered
	// connection's tick here. Which tee is actually worked on is decided by Slot() inside
	// Think, off ClientId, not by this gate.
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	const bool NetworkHold = !m_IsForDummy && m_WasHandsOff && GameClient()->m_FlyMode.NetworkUnreliable();
	if(NetworkHold != m_NetworkHolding)
	{
		m_NetworkHolding = NetworkHold;
		m_ThinkTick = -1;
	}
	if(Tick != m_ThinkTick || ModeChanged)
	{
		m_ThinkTick = Tick;
		Think();
	}

	// The victim ring is the steered tee's - a second ring on the dummy's prey reads as
	// clutter over the fight you are actually in. The dummy still hunts; it just does so
	// without drawing.
	if(m_IsForDummy || m_WasHandsOff || !g_Config.m_NullSerialKiller || !g_Config.m_NullSerialDraw)
		return;
	if(Client()->State() != IClient::STATE_ONLINE)
		return;
	if(m_Target < 0 || m_Target >= MAX_CLIENTS || !GameClient()->m_Snap.m_aCharacters[m_Target].m_Active)
		return;

	// A ring on the victim, and it says which of the two states this is in: solid
	// while locked, faint while it is merely taking whoever is nearest. The
	// difference decides whether a fight will be finished or abandoned halfway, so
	// it is worth being able to see without opening anything.
	const vec2 At = GameClient()->m_aClients[m_Target].m_RenderPos;
	const float Pulse = 0.5f + 0.5f * std::sin(LocalTime() * 8.0f);

	Graphics()->TextureClear();
	Graphics()->QuadsBegin();
	Graphics()->SetColor(m_Locked ?
				     ColorRGBA(1.0f, 0.35f, 0.35f, 0.45f + 0.20f * Pulse) :
				     ColorRGBA(1.0f, 0.55f, 0.35f, 0.16f + 0.08f * Pulse));

	constexpr int SEGMENTS = 28;
	constexpr float RADIUS = 38.0f;
	const float Thickness = m_Locked ? 1.6f : 0.8f;
	for(int Segment = 0; Segment < SEGMENTS; Segment++)
	{
		const float Angle = 2.0f * pi * Segment / SEGMENTS;
		const float Next = 2.0f * pi * (Segment + 1) / SEGMENTS;
		const vec2 A(std::cos(Angle), std::sin(Angle));
		const vec2 B(std::cos(Next), std::sin(Next));
		const IGraphics::CFreeformItem Item(
			At + A * (RADIUS - Thickness), At + B * (RADIUS - Thickness),
			At + A * (RADIUS + Thickness), At + B * (RADIUS + Thickness));
		Graphics()->QuadsDrawFreeform(&Item, 1);
	}

	// And a small mark on the spot it decided to fight from, coloured by how much
	// of a move away from dying it is.
	//
	// The same argument the hammer ring is drawn for, and it applies harder here.
	// A tee that stands two tiles further out than it used to, or that walks the
	// long way round a corner, is indistinguishable from a tee behaving badly - and
	// with the mark on screen it reads as the decision it is. Pale means nobody can
	// do anything about that spot; red means somebody can end it from where they are
	// standing, and it was taken anyway because everything else was worse.
	if(m_HasApproach && m_Driving)
	{
		const float Heat = std::clamp(m_Exposure, 0.0f, 1.0f);
		Graphics()->SetColor(ColorRGBA(0.45f + 0.55f * Heat, 0.85f - 0.55f * Heat, 0.55f - 0.35f * Heat,
			0.20f + 0.35f * Heat));

		constexpr int MARK_SEGMENTS = 12;
		constexpr float MARK_RADIUS = 9.0f;
		for(int Segment = 0; Segment < MARK_SEGMENTS; Segment++)
		{
			const float Angle = 2.0f * pi * Segment / MARK_SEGMENTS;
			const float Next = 2.0f * pi * (Segment + 1) / MARK_SEGMENTS;
			const vec2 A(std::cos(Angle), std::sin(Angle));
			const vec2 B(std::cos(Next), std::sin(Next));
			const IGraphics::CFreeformItem Item(
				m_Approach + A * (MARK_RADIUS - 1.2f), m_Approach + B * (MARK_RADIUS - 1.2f),
				m_Approach + A * (MARK_RADIUS + 1.2f), m_Approach + B * (MARK_RADIUS + 1.2f));
			Graphics()->QuadsDrawFreeform(&Item, 1);
		}
	}

	Graphics()->QuadsEnd();
}

#else // NULL_BUILD_SERIAL

// Elite-only feature absent from this build. Minimal stubs so the class still links (its
// menu card, binds and readouts show it locked); the framework calls these every frame and
// they do nothing. The internal brain (Think, Pick, route search, ...) is not compiled at
// all, so there is no serial-killer code in a Free or Plus binary to unlock.
void CNullSerial::OnReset() {}
void CNullSerial::OnRender() {}
void CNullSerial::OnMapLoad() {}
void CNullSerial::OnConsoleInit() {}
void CNullSerial::Apply(CNetObj_PlayerInput *pInput, int Dummy)
{
	(void)pInput;
	(void)Dummy;
}

#endif // NULL_BUILD_SERIAL
