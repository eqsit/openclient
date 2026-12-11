// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "autopsy.h"

#include <base/io.h>
#include <base/log.h>
#include <base/math.h>

#include <engine/shared/config.h>
#include <engine/storage.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/projectile.h>
#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>
#include <game/version.h>

#include <cmath>

namespace {

const char *REPORT_FILE = "null_autopsy.txt";

constexpr float TILE = 32.0f;

// Where a hammer actually reaches, centre to centre. 1.25 of the attacker's
// radius plus ours, out of FireWeapon and FindEntities rather than out of taste.
constexpr float HAMMER_REACH = 63.0f;

// The outer radius of an explosion, from CGameWorld::CreateExplosion.
constexpr float BLAST_RADIUS = 135.0f;

// A step in velocity larger than any key can produce in one tick. A jump is
// thirteen, so this is above the loudest thing the tee can do to itself and
// anything over it was done to it by somebody.
constexpr float SHOVE_STEP = 9.0f;

const char *WeaponName(int Weapon)
{
	switch(Weapon)
	{
	case WEAPON_HAMMER: return "hammer";
	case WEAPON_GUN: return "gun";
	case WEAPON_SHOTGUN: return "shotgun";
	case WEAPON_GRENADE: return "grenade";
	case WEAPON_LASER: return "laser";
	case WEAPON_NINJA: return "ninja";
	default: return "none";
	}
}

const char *HookName(int State)
{
	switch(State)
	{
	case HOOK_RETRACTED: return "retracted";
	case HOOK_IDLE: return "idle";
	case HOOK_FLYING: return "flying";
	case HOOK_GRABBED: return "grabbed";
	default: return "retracting";
	}
}

const char *StandbyName(int Standby)
{
	switch(Standby)
	{
	case 0: return "acting";
	case 1: return "calm";
	case 2: return "defer-rescue";
	default: return "unknown";
	}
}

const char *ReasonName(int Reason)
{
	switch(Reason)
	{
	case 0: return "none";
	case 1: return "survival";
	case 2: return "knockback-idle";
	case 3: return "knockback-active";
	case 4: return "hammer-dodge";
	case 5: return "rocket-dodge";
	default: return "unknown";
	}
}

/** What kind of tile this is, for the picture and for the findings. */
char TileGlyph(const CCollision *pCollision, vec2 At)
{
	if(pCollision->CheckPoint(At))
		return '#';

	const int Index = pCollision->GetPureMapIndex(At);
	const int Tile = pCollision->GetTileIndex(Index);
	const int Front = pCollision->GetFrontTileIndex(Index);
	if(Tile == TILE_DEATH || Front == TILE_DEATH)
		return 'X';
	if(Tile == TILE_DFREEZE || Front == TILE_DFREEZE)
		return '%';
	if(Tile == TILE_FREEZE || Front == TILE_FREEZE)
		return '*';
	return '.';
}

const char *TileWord(char Glyph)
{
	switch(Glyph)
	{
	case '#': return "solid";
	case 'X': return "kill tile";
	case '%': return "deep freeze";
	case '*': return "freeze";
	default: return "open";
	}
}

} // namespace

void CNullAutopsy::OnReset()
{
	m_Head = 0;
	m_Count = 0;
	m_SampleTick = -1;
	m_HasLatest = false;
	m_LastFireCounter = 0;
	m_WasAlive = false;
	m_WasFrozen = false;
	m_LastReportTick = -1000;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		m_aWasFrozenFoe[i] = 0;
		m_aWasAliveFoe[i] = false;
	}
}

int CNullAutopsy::Slot() const
{
	return m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy;
}

const char *CNullAutopsy::ReportFile() const
{
	return m_IsForDummy ? "null_autopsy_dummy.txt" : REPORT_FILE;
}

int CNullAutopsy::SerialTarget() const
{
	return (m_IsForDummy ? GameClient()->m_NullSerialDummy : GameClient()->m_NullSerial).Target();
}

void CNullAutopsy::OnConsoleInit()
{
	// One registration of each command, on the steered instance. The dummy autopsy runs
	// the same sampling but shares no console command - two of each would assert.
	if(m_IsForDummy)
		return;
	Console()->Register("null_autopsy_clear", "", CFGFLAG_CLIENT, ConClear, this,
		"Delete the killer death reports and start a fresh file");
	Console()->Register("null_autopsy_now", "", CFGFLAG_CLIENT, ConNow, this,
		"Write a report for right now, without waiting for anybody to die");
}

void CNullAutopsy::ConClear(IConsole::IResult *pResult, void *pUserData)
{
	CNullAutopsy *pThis = (CNullAutopsy *)pUserData;
	(void)pResult;

	// The ring goes with the file, for the reason god mode's black box does: it
	// holds the ticks either side of this moment, and they belong to the run being
	// thrown away. Left in place, the first record in the fresh file would be half
	// old - which is the one thing a recording must never be.
	pThis->m_Head = 0;
	pThis->m_Count = 0;
	pThis->m_Reports = 0;
	pThis->m_LastReportTick = -1000;

	// Also clear the dummy's ring, so the command the player runs once wipes both tees'
	// records rather than leaving the dummy's half old.
	pThis->GameClient()->m_NullAutopsyDummy.m_Head = 0;
	pThis->GameClient()->m_NullAutopsyDummy.m_Count = 0;
	pThis->GameClient()->m_NullAutopsyDummy.m_Reports = 0;
	pThis->GameClient()->m_NullAutopsyDummy.m_LastReportTick = -1000;

	const bool Removed = pThis->Storage()->RemoveFile(REPORT_FILE, IStorage::TYPE_SAVE);
	const bool RemovedDummy = pThis->Storage()->RemoveFile("null_autopsy_dummy.txt", IStorage::TYPE_SAVE);
	if(Removed || RemovedDummy)
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/autopsy", "reports deleted");
	else
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/autopsy", "no reports to delete");
}

void CNullAutopsy::ConNow(IConsole::IResult *pResult, void *pUserData)
{
	CNullAutopsy *pThis = (CNullAutopsy *)pUserData;
	(void)pResult;

	if(pThis->m_Count == 0)
	{
		pThis->Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/autopsy",
			"nothing recorded yet - switch null_autopsy on first");
		return;
	}

	CGameClient *pClient = pThis->GameClient();
	const int Self = pClient->m_aLocalIds[g_Config.m_ClDummy];
	pThis->Write(EVENT_KILL, Self, pClient->m_NullSerial.Target());
}

void CNullAutopsy::Sent(const CNetObj_PlayerInput &Input, int Dummy, bool SurvivalWrote, bool SurvivalFired)
{
	if(Dummy != Slot() || g_Config.m_NullAutopsy == 0 ||
		!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DIAGNOSTICS))
		return;

	// A copy and nothing else. See the note in the header: this call sits between
	// the moment an input is timestamped and the moment it is transmitted.
	m_Latest = Input;
	m_HasLatest = true;
	m_LatestSurvivalWrote = SurvivalWrote;
	m_LatestSurvivalFired = SurvivalFired;
	const CFlyMode &Fly = GameClient()->m_FlyMode;
	m_LatestHandsOff = !m_IsForDummy && Fly.m_WasHandsOff && Fly.m_HasOutput;
	if(m_LatestHandsOff)
	{
		m_LatestHandsOffRoute = !Fly.m_NoRoute;
		m_LatestHandsOffSafe = Fly.m_Planner.WonSafe();
		m_LatestHandsOffWaypoint = Fly.m_Waypoint;
		m_LatestHandsOffInput = Fly.m_HandsOffWanted;
	}
}

const CNullAutopsy::CFrame *CNullAutopsy::Back(int Ago) const
{
	if(Ago < 0 || Ago >= m_Count)
		return nullptr;
	int Index = m_Head - 1 - Ago;
	while(Index < 0)
		Index += WINDOW;
	return &m_aRing[Index];
}

void CNullAutopsy::Sample()
{
	CGameClient *pClient = GameClient();
	const int Self = pClient->m_aLocalIds[Slot()];
	if(Self < 0 || Self >= MAX_CLIENTS)
		return;

	CFrame Frame;
	Frame.m_Tick = Client()->PredGameTick(g_Config.m_ClDummy);

	const CCharacter *pSelf = pClient->m_PredictedWorld.GetCharacterById(Self);
	Frame.m_Alive = pSelf != nullptr;
	if(pSelf != nullptr)
	{
		Frame.m_Pos = pSelf->m_Pos;
		Frame.m_Vel = pSelf->Core()->m_Vel;
		Frame.m_Grounded = const_cast<CCharacter *>(pSelf)->IsGrounded();
		Frame.m_Freeze = pSelf->m_FreezeTime;
		Frame.m_Deep = pSelf->Core()->m_DeepFrozen;
		Frame.m_Weapon = pSelf->GetActiveWeapon();
		Frame.m_Reload = pSelf->GetReloadTimer();
		Frame.m_HookState = pSelf->Core()->m_HookState;
		Frame.m_Hooked = pSelf->Core()->HookedPlayer();
		Frame.m_HookPos = pSelf->Core()->m_HookPos;
		Frame.m_Jumped = pSelf->GetJumped();
	}
	else
	{
		Frame.m_Pos = pClient->m_aClients[Self].m_RenderPos;
	}

	Frame.m_HasSent = m_HasLatest;
	if(m_HasLatest && m_LatestHandsOff)
	{
		Frame.m_HandsOff = true;
		Frame.m_HandsOffRoute = m_LatestHandsOffRoute;
		Frame.m_HandsOffSafe = m_LatestHandsOffSafe;
		Frame.m_HandsOffWaypoint = m_LatestHandsOffWaypoint;
		Frame.m_HandsOffInput = m_LatestHandsOffInput;
	}
	if(m_HasLatest)
	{
		Frame.m_Sent = m_Latest;
		Frame.m_SurvivalWrote = m_LatestSurvivalWrote;
		Frame.m_SurvivalFired = m_LatestSurvivalFired;

		// The fire counter is a counter and not a key: what the server reads is the
		// difference between consecutive inputs. Written down as the difference so
		// the record says "a shot went out" rather than "the number was 46".
		Frame.m_FireDelta = m_Latest.m_Fire - m_LastFireCounter;
		m_LastFireCounter = m_Latest.m_Fire;
		m_HasLatest = false;
	}

	const CNullSerial::CReadout Serial = (m_IsForDummy ? pClient->m_NullSerialDummy : pClient->m_NullSerial).Readout();
	Frame.m_Driving = Serial.m_Driving;
	Frame.m_Target = Serial.m_Target;
	Frame.m_HasGoal = Serial.m_HasGoal;
	Frame.m_Carry = Serial.m_Carry;
	Frame.m_Goal = Serial.m_Goal;
	Frame.m_HasApproach = Serial.m_HasApproach;
	Frame.m_Approach = Serial.m_Approach;
	Frame.m_Exposure = Serial.m_Exposure;
	Frame.m_Prefer = Serial.m_Prefer;
	Frame.m_Fly = Serial.m_Fly;
	Frame.m_HasRoute = Serial.m_HasRoute;

	const CGodMode::CReadout God = (m_IsForDummy ? pClient->m_GodModeDummy : pClient->m_GodMode).Readout();
	Frame.m_GodWatching = God.m_Watching;
	Frame.m_GodEngaged = God.m_Engaged;
	Frame.m_GodLetGo = God.m_LetGo;
	Frame.m_GodDoomed = God.m_Doomed;
	Frame.m_GodStandby = God.m_Standby;
	Frame.m_GodReason = God.m_Reason;
	Frame.m_GodReact = God.m_React;
	Frame.m_GodWatchTicks = God.m_WatchTicks;
	Frame.m_GodVeto = God.m_Veto;
	Frame.m_HammerIn = God.m_HammerIn;
	Frame.m_RocketIn = God.m_RocketIn;

	// The nearest few other tees, nearest first, so the ones that matter survive the
	// cut when there are more of them than there is room for.
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == Self || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;

		CFoeFrame Foe;
		Foe.m_Id = i;
		Foe.m_Pos = pClient->m_aClients[i].m_RenderPos;
		const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		if(pOther != nullptr)
		{
			Foe.m_Pos = pOther->m_Pos;
			Foe.m_Vel = pOther->Core()->m_Vel;
			Foe.m_Weapon = pOther->GetActiveWeapon();
			Foe.m_Freeze = pOther->m_FreezeTime;
			Foe.m_Deep = pOther->Core()->m_DeepFrozen;
			Foe.m_HookState = pOther->Core()->m_HookState;
			Foe.m_Hooked = pOther->Core()->HookedPlayer();
			Foe.m_HookPos = pOther->Core()->m_HookPos;
		}
		else
		{
			const CNetObj_Character &Cur = pClient->m_Snap.m_aCharacters[i].m_Cur;
			Foe.m_Vel = vec2(Cur.m_VelX / 256.0f, Cur.m_VelY / 256.0f);
			Foe.m_Weapon = Cur.m_Weapon;
		}
		Foe.m_Gap = distance(Foe.m_Pos, Frame.m_Pos);

		// Insertion sort into a list four long. Simpler than it looks and there is
		// nothing here worth being clever about.
		int Slot = Frame.m_NumFoes;
		while(Slot > 0 && Frame.m_aFoes[Slot - 1].m_Gap > Foe.m_Gap)
			Slot--;
		if(Slot >= FOES)
			continue;
		for(int Move = std::min((int)FOES - 1, Frame.m_NumFoes); Move > Slot; Move--)
			Frame.m_aFoes[Move] = Frame.m_aFoes[Move - 1];
		Frame.m_aFoes[Slot] = Foe;
		Frame.m_NumFoes = std::min((int)FOES, Frame.m_NumFoes + 1);
	}

	// And whatever is in the air. A shell is the one thing in this game that creates
	// a danger and delivers it between two ticks, so a record with no shells in it
	// cannot answer the commonest question there is about a sudden death.
	for(CEntity *pEntity = pClient->m_PredictedWorld.FindFirst(CGameWorld::ENTTYPE_PROJECTILE);
		pEntity != nullptr && Frame.m_NumShots < SHOTS; pEntity = pEntity->TypeNext())
	{
		CProjectile *pShot = (CProjectile *)pEntity;

		// Worked out from the launch rather than read off m_Pos, because m_Pos is
		// where it was FIRED from: CProjectile::Tick recomputes where it is from the
		// start tick every tick and throws the answer away. Sampled the naive way,
		// every shell in the recording would sit motionless at somebody's muzzle -
		// which would quietly make the blast findings below always say no.
		const float Time = (pClient->m_PredictedWorld.GameTick() - pShot->GetStartTick()) /
				   (float)pClient->m_PredictedWorld.GameTickSpeed();
		const vec2 ShotAt = pShot->GetPos(Time);
		if(distance(ShotAt, Frame.m_Pos) > 600.0f)
			continue;

		CShotFrame Shot;
		Shot.m_Id = pShot->GetId();
		Shot.m_Pos = ShotAt;
		Shot.m_Owner = pShot->GetOwner();
		Shot.m_Weapon = pShot->GetWeapon();
		Frame.m_aShots[Frame.m_NumShots++] = Shot;
	}

	m_aRing[m_Head] = Frame;
	m_Head = (m_Head + 1) % WINDOW;
	if(m_Count < WINDOW)
		m_Count++;
}

CNullAutopsy::ECause CNullAutopsy::Diagnose(int Subject, int *pBy) const
{
	*pBy = -1;
	const CFrame *pEnd = Back(0);
	if(pEnd == nullptr)
		return CAUSE_UNKNOWN;
	(void)Subject;

	// The largest step in our velocity, and when. Something acting on a tee is one
	// large step in a single tick - a blast, a swing, a rope catching - and it is
	// what separates being flung from walking somewhere.
	int ShoveAgo = -1;
	float Shove = 0.0f;
	for(int Ago = 0; Ago + 1 < m_Count; Ago++)
	{
		const CFrame *pNow = Back(Ago);
		const CFrame *pPrev = Back(Ago + 1);
		if(pNow == nullptr || pPrev == nullptr)
			continue;
		const float Step = distance(pNow->m_Vel, pPrev->m_Vel);
		if(Step > Shove)
		{
			Shove = Step;
			ShoveAgo = Ago;
		}
	}

	// A blast explains a step completely, so it is asked first - but only when there
	// really was a shell there, and only near the step. Anything else is a guess
	// dressed up as a finding.
	if(ShoveAgo >= 0 && Shove > SHOVE_STEP)
	{
		for(int Ago = ShoveAgo; Ago <= ShoveAgo + 3 && Ago < m_Count; Ago++)
		{
			const CFrame *pFrame = Back(Ago);
			if(pFrame == nullptr)
				continue;
			for(int i = 0; i < pFrame->m_NumShots; i++)
			{
				if(pFrame->m_aShots[i].m_Owner == Subject)
					continue;
				if(distance(pFrame->m_aShots[i].m_Pos, pFrame->m_Pos) > BLAST_RADIUS)
					continue;
				*pBy = pFrame->m_aShots[i].m_Owner;
				return CAUSE_GRENADE;
			}
		}

		// No shell, so somebody was in reach with a hand. A swing is instant and
		// leaves nothing behind, which is exactly why it has to be inferred from the
		// pair "there was a step" and "somebody was close enough".
		const CFrame *pShoveFrame = Back(ShoveAgo);
		if(pShoveFrame != nullptr)
		{
			for(int i = 0; i < pShoveFrame->m_NumFoes; i++)
			{
				if(pShoveFrame->m_aFoes[i].m_Gap > HAMMER_REACH + 8.0f)
					continue;
				if(pShoveFrame->m_aFoes[i].m_Freeze > 0)
					continue;
				*pBy = pShoveFrame->m_aFoes[i].m_Id;
				return CAUSE_HAMMER;
			}
		}
	}

	// A drag has no step in it at all - that is its whole character, and it is why
	// nothing that watches for shoves can see one coming. So it is asked after the
	// two that do leave a mark and before the two that leave none.
	for(int Ago = 0; Ago < m_Count; Ago++)
	{
		const CFrame *pFrame = Back(Ago);
		if(pFrame == nullptr)
			continue;
		for(int i = 0; i < pFrame->m_NumFoes; i++)
		{
			if(pFrame->m_aFoes[i].m_Hooked != Subject)
				continue;
			*pBy = pFrame->m_aFoes[i].m_Id;
			return CAUSE_HOOK;
		}
	}

	// Nobody did any one thing, but there were several of them. Worth saying,
	// because the answer to it is not the answer to any of the above: it is not
	// being where two people can both reach you.
	int Near = 0;
	for(int i = 0; i < pEnd->m_NumFoes; i++)
	{
		if(pEnd->m_aFoes[i].m_Gap < 260.0f && pEnd->m_aFoes[i].m_Freeze == 0)
			Near++;
	}
	if(Near >= 2)
		return CAUSE_CROWDED;

	return CAUSE_SELF;
}

void CNullAutopsy::Picture(vec2 Centre, int Subject, int Opponent, char *pOut, int Size) const
{
	(void)Subject;

	const int Left = (int)std::floor(Centre.x / TILE) - MAP_W / 2;
	const int Top = (int)std::floor(Centre.y / TILE) - MAP_H / 2;

	// One row is MAP_W characters and a newline. Written as a flat block so the
	// overlay below can address any cell by arithmetic rather than by rebuilding it.
	const int Stride = MAP_W + 1;
	if(Size < Stride * MAP_H + 1)
	{
		pOut[0] = 0;
		return;
	}

	for(int Row = 0; Row < MAP_H; Row++)
	{
		for(int Column = 0; Column < MAP_W; Column++)
		{
			const vec2 At((Left + Column) * TILE + TILE * 0.5f, (Top + Row) * TILE + TILE * 0.5f);
			pOut[Row * Stride + Column] = TileGlyph(Collision(), At);
		}
		pOut[Row * Stride + MAP_W] = '\n';
	}
	pOut[Stride * MAP_H] = 0;

	const auto Plot = [&](vec2 At, char Glyph) {
		const int Column = (int)std::floor(At.x / TILE) - Left;
		const int Row = (int)std::floor(At.y / TILE) - Top;
		if(Column < 0 || Column >= MAP_W || Row < 0 || Row >= MAP_H)
			return;
		pOut[Row * Stride + Column] = Glyph;
	};

	// Oldest first, so that where two things share a tile the newer one is what is
	// seen. The trails are what turn a photograph into a sentence: five marks in a
	// line say "came in fast from the left" without anybody having to read a table.
	for(int Ago = 20; Ago >= 5; Ago -= 5)
	{
		const CFrame *pFrame = Back(Ago);
		if(pFrame == nullptr)
			continue;
		const char Digit = (char)('0' + Ago / 5);
		Plot(pFrame->m_Pos, Digit);
		for(int i = 0; i < pFrame->m_NumFoes; i++)
		{
			if(pFrame->m_aFoes[i].m_Id == Opponent)
				Plot(pFrame->m_aFoes[i].m_Pos, (char)('a' - 1 + Ago / 5));
		}
	}

	const CFrame *pEnd = Back(0);
	if(pEnd == nullptr)
		return;

	// What the killer was aiming at, because half of reading one of these is asking
	// whether the plan was wrong or the execution was.
	if(pEnd->m_HasGoal)
		Plot(pEnd->m_Goal, 'G');
	if(pEnd->m_HasApproach)
		Plot(pEnd->m_Approach, 'A');

	for(int i = 0; i < pEnd->m_NumShots; i++)
		Plot(pEnd->m_aShots[i].m_Pos, 'o');

	for(int i = 0; i < pEnd->m_NumFoes; i++)
	{
		if(pEnd->m_aFoes[i].m_HookState == HOOK_GRABBED || pEnd->m_aFoes[i].m_HookState == HOOK_FLYING)
			Plot(pEnd->m_aFoes[i].m_HookPos, '+');
	}
	for(int i = 0; i < pEnd->m_NumFoes; i++)
		Plot(pEnd->m_aFoes[i].m_Pos, pEnd->m_aFoes[i].m_Id == Opponent ? 'E' : 'e');

	Plot(pEnd->m_Pos, '@');
}

void CNullAutopsy::Write(EEvent Event, int Subject, int Opponent)
{
	const CFrame *pEnd = Back(0);
	if(pEnd == nullptr)
		return;

	const char *pReportFile = ReportFile();
	IOHANDLE File = Storage()->OpenFile(pReportFile, IOFLAG_APPEND, IStorage::TYPE_SAVE);
	if(File == nullptr)
	{
		log_error("null/autopsy", "could not open %s", pReportFile);
		return;
	}

	CGameClient *pClient = GameClient();
	char aBuf[512];
	const auto Line = [&](const char *pText) {
		io_write(File, pText, str_length(pText));
		io_write_newline(File);
	};
	const auto Name = [&](int Id) {
		return Id >= 0 && Id < MAX_CLIENTS ? pClient->m_aClients[Id].m_aName : "?";
	};

	m_Reports++;

	// ---------------------------------------------------------------- header --
	//
	// The conventions go in every report rather than once in a manual, and the one
	// that earns its place on its own is the direction of y. It grows DOWNWARD in
	// this engine, and a reader who assumes otherwise gets a coherent, confident,
	// upside-down account of everything that happened.
	Line("################################################################################");
	str_format(aBuf, sizeof(aBuf), "# NULL AUTOPSY %d", m_Reports);
	Line(aBuf);
	Line("################################################################################");
	Line("schema: null-autopsy/1");
	str_format(aBuf, sizeof(aBuf), "build: %s", GIT_SHORTREV_HASH ? GIT_SHORTREV_HASH : "unknown");
	Line(aBuf);
	Line("conventions:");
	Line("  space: world units. 1 tile = 32 units. x grows RIGHT, y grows DOWN.");
	Line("  speed: world units per TICK. 50 ticks = 1 second. 10 u/t is a full run.");
	Line("  time:  t is relative. t=0 is the tick the event was detected,");
	Line("         t=-1 is the tick before it. Nothing after t=0 was recorded.");
	Line("  absent values are written as the word 'none', never left blank.");
	Line("");

	const char *pKind = Event == EVENT_KILL ? "KILL" : "DEATH";
	const char *pWhat = Event == EVENT_FROZE ? "froze" :
					   Event == EVENT_DEEP ? "deep-froze" :
					   Event == EVENT_DIED ? "died" :
								       "snapshot";
	Line("event:");
	str_format(aBuf, sizeof(aBuf), "  kind: %s", pKind);
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  what: %s", pWhat);
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  tick: %d", pEnd->m_Tick);
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  ticks_recorded: %d", m_Count);
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  map: %s", Client()->ServerInfo().m_aMap);
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  server: %s", Client()->ConnectAddressString());
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  ping_ms: %d",
		pClient->m_Snap.m_pLocalInfo != nullptr ? pClient->m_Snap.m_pLocalInfo->m_Latency : -1);
	Line(aBuf);
	str_format(aBuf, sizeof(aBuf), "  prediction_ms: %d", Client()->GetPredictionTime());
	Line(aBuf);
	{
		const auto &WorldConfig = pClient->m_PredictedWorld.m_WorldConfig;
		str_format(aBuf, sizeof(aBuf), "  predict_tiles: %s   predict_freeze: %s",
			WorldConfig.m_PredictTiles ? "yes" : "no",
			WorldConfig.m_PredictFreeze ? "yes" : "no");
		Line(aBuf);
		if(!WorldConfig.m_PredictFreeze)
		{
			Line("  WARNING: freeze is not predicted here, so nothing this client");
			Line("           decides about freeze on this server is worth reading.");
		}
	}
	str_format(aBuf, sizeof(aBuf), "  us: id %d \"%s\"", Subject, Name(Subject));
	Line(aBuf);
	if(Opponent >= 0)
		str_format(aBuf, sizeof(aBuf), "  opponent: id %d \"%s\"   (the one serial killer was after)",
			Opponent, Name(Opponent));
	else
		str_copy(aBuf, "  opponent: none", sizeof(aBuf));
	Line(aBuf);
	Line("");

	// ----------------------------------------------------------------- cause --
	int By = -1;
	const ECause Cause = Event == EVENT_KILL ? CAUSE_UNKNOWN : Diagnose(Subject, &By);
	const char *pCause =
		Event == EVENT_KILL ? "not applicable - this is a report of a kill" :
		Cause == CAUSE_GRENADE ? "BLAST" :
		Cause == CAUSE_HAMMER ? "HAMMER" :
		Cause == CAUSE_HOOK ? "HOOK-DRAG" :
		Cause == CAUSE_CROWDED ? "CROWD" :
		Cause == CAUSE_SELF ? "OWN-MOVEMENT" :
					    "UNKNOWN";

	Line("cause:");
	str_format(aBuf, sizeof(aBuf), "  verdict: %s", pCause);
	Line(aBuf);
	if(By >= 0)
		str_format(aBuf, sizeof(aBuf), "  by: id %d \"%s\"", By, Name(By));
	else
		str_copy(aBuf, "  by: none identified", sizeof(aBuf));
	Line(aBuf);
	Line("  how this was decided: a blast is only named when a shell of theirs was");
	Line("    really within its radius near a step in our velocity; a hammer only");
	Line("    when there was such a step and somebody was inside swing range with it;");
	Line("    a drag only when their rope was measured attached to us. Nothing here");
	Line("    is inferred from the situation looking like one of those.");
	Line("");

	// ------------------------------------------------------------- the scene --
	{
		const char Under = TileGlyph(Collision(), pEnd->m_Pos + vec2(0.0f, 40.0f));
		const char Here = TileGlyph(Collision(), pEnd->m_Pos);
		Line("final_position:");
		str_format(aBuf, sizeof(aBuf), "  world: (%.0f, %.0f)   tile: (%d, %d)",
			pEnd->m_Pos.x, pEnd->m_Pos.y,
			(int)std::floor(pEnd->m_Pos.x / TILE), (int)std::floor(pEnd->m_Pos.y / TILE));
		Line(aBuf);
		str_format(aBuf, sizeof(aBuf), "  tile_here: %s", TileWord(Here));
		Line(aBuf);
		str_format(aBuf, sizeof(aBuf), "  tile_below: %s", TileWord(Under));
		Line(aBuf);
		if((Here == '*' || Here == '%') && Under == '#')
		{
			Line("  NOTE: freeze with solid ground under it. Nobody gets out of this on");
			Line("        their own - it re-freezes whoever lies on it. This is terminal.");
		}
		Line("");
	}

	// ------------------------------------------------------------ the picture --
	{
		static char aMap[(MAP_W + 1) * MAP_H + 1];
		Picture(pEnd->m_Pos, Subject, Opponent, aMap, sizeof(aMap));

		Line("map:");
		Line("  the moment itself, one character per tile, centred on us.");
		Line("  legend:");
		Line("    .  open        #  solid        *  freeze      %  deep freeze   X  kill tile");
		Line("    @  us at t=0   E  opponent     e  other tee   o  shell in the air");
		Line("    +  their hook anchor           G  what the killer was pushing them towards");
		Line("    A  where the killer had decided to stand");
		Line("    1  us at t=-5  2  t=-10  3  t=-15  4  t=-20   (a b c d the same for E)");
		Line("  where two things share a tile, the later one is what is drawn.");

		const int Left = (int)std::floor(pEnd->m_Pos.x / TILE) - MAP_W / 2;
		const int Top = (int)std::floor(pEnd->m_Pos.y / TILE) - MAP_H / 2;
		str_format(aBuf, sizeof(aBuf),
			"  top_left_tile: (%d, %d)   so tile(col,row) = (%d + col, %d + row)",
			Left, Top, Left, Top);
		Line(aBuf);
		Line("");

		// Written a row at a time with a border, because a wall of characters with
		// nothing around it is very easy to lose the edges of.
		char aRow[MAP_W + 8];
		Line("  +---------------------------------------------+");
		const int Stride = MAP_W + 1;
		for(int Row = 0; Row < MAP_H; Row++)
		{
			aRow[0] = ' ';
			aRow[1] = ' ';
			aRow[2] = '|';
			for(int Column = 0; Column < MAP_W; Column++)
				aRow[3 + Column] = aMap[Row * Stride + Column];
			aRow[3 + MAP_W] = '|';
			aRow[4 + MAP_W] = 0;
			Line(aRow);
		}
		Line("  +---------------------------------------------+");
		Line("");
	}

	// ------------------------------------------------------- exact positions --
	//
	// The picture and the numbers both, on purpose. The picture is what makes the
	// situation legible; this is what stops anybody counting characters to work out
	// where something was and getting it wrong by a tile.
	{
		Line("positions_at_t0:");
		str_format(aBuf, sizeof(aBuf),
			"  us        world (%.0f, %.0f)  vel (%+.1f, %+.1f)  %s  weapon %s  reload %d  hook %s",
			pEnd->m_Pos.x, pEnd->m_Pos.y, pEnd->m_Vel.x, pEnd->m_Vel.y,
			pEnd->m_Grounded ? "on ground" : "airborne",
			WeaponName(pEnd->m_Weapon), pEnd->m_Reload, HookName(pEnd->m_HookState));
		Line(aBuf);
		for(int i = 0; i < pEnd->m_NumFoes; i++)
		{
			const CFoeFrame &Foe = pEnd->m_aFoes[i];
			str_format(aBuf, sizeof(aBuf),
				"  id %-2d     world (%.0f, %.0f)  vel (%+.1f, %+.1f)  gap %.0f  weapon %s  hook %s%s%s",
				Foe.m_Id, Foe.m_Pos.x, Foe.m_Pos.y, Foe.m_Vel.x, Foe.m_Vel.y, Foe.m_Gap,
				WeaponName(Foe.m_Weapon), HookName(Foe.m_HookState),
				Foe.m_Hooked == Subject ? " INTO US" : "",
				Foe.m_Freeze > 0 ? "  FROZEN" : "");
			Line(aBuf);
		}
		if(pEnd->m_HasGoal)
		{
			// Measured against the OPPONENT and nobody else. The nearest tee is not
			// the same tee, and a distance labelled "from them" that is really from
			// somebody who wandered past is the exact shape of error this format
			// exists to prevent.
			const CFoeFrame *pOpponent = nullptr;
			for(int i = 0; i < pEnd->m_NumFoes; i++)
			{
				if(pEnd->m_aFoes[i].m_Id == Opponent)
					pOpponent = &pEnd->m_aFoes[i];
			}
			if(pOpponent != nullptr)
				str_format(aBuf, sizeof(aBuf),
					"  objective world (%.0f, %.0f)  %s  %.0f from the opponent",
					pEnd->m_Goal.x, pEnd->m_Goal.y,
					pEnd->m_Carry ? "(carrying phase: somewhere they stay)" : "(fighting phase: any freeze)",
					distance(pEnd->m_Goal, pOpponent->m_Pos));
			else
				str_format(aBuf, sizeof(aBuf), "  objective world (%.0f, %.0f)  %s  opponent not in range",
					pEnd->m_Goal.x, pEnd->m_Goal.y,
					pEnd->m_Carry ? "(carrying phase: somewhere they stay)" : "(fighting phase: any freeze)");
			Line(aBuf);
		}
		else
		{
			Line("  objective none - the killer had nothing near them worth pushing them into");
		}
		Line("");
	}

	// ------------------------------------------------------------- the ticks --
	Line("motion: one row per tick, oldest first.");
	Line("  st   G on ground, A airborne, F frozen");
	Line("  gap  centre-to-centre distance to the opponent. hammer reaches 63.");
	Line("");
	Line("   t |     us_x     us_y |  us_vx  us_vy | st |   them_x   them_y | them_vx them_vy | st |   gap");
	Line("  ---+------------------+---------------+----+------------------+-----------------+----+------");
	for(int Ago = m_Count - 1; Ago >= 0; Ago--)
	{
		const CFrame *pFrame = Back(Ago);
		if(pFrame == nullptr)
			continue;

		const CFoeFrame *pFoe = nullptr;
		for(int i = 0; i < pFrame->m_NumFoes; i++)
		{
			if(pFrame->m_aFoes[i].m_Id == Opponent)
				pFoe = &pFrame->m_aFoes[i];
		}
		if(pFoe == nullptr && pFrame->m_NumFoes > 0 && Opponent < 0)
			pFoe = &pFrame->m_aFoes[0];

		const char *pOurState = !pFrame->m_Alive ? "-" : pFrame->m_Freeze > 0 ? "F" : pFrame->m_Grounded ? "G" : "A";
		if(pFoe != nullptr)
		{
			str_format(aBuf, sizeof(aBuf),
				"  %+3d | %8.0f %8.0f | %+6.1f %+6.1f | %-2s | %8.0f %8.0f | %+7.1f %+7.1f | %-2s | %5.0f",
				-Ago, pFrame->m_Pos.x, pFrame->m_Pos.y, pFrame->m_Vel.x, pFrame->m_Vel.y, pOurState,
				pFoe->m_Pos.x, pFoe->m_Pos.y, pFoe->m_Vel.x, pFoe->m_Vel.y,
				pFoe->m_Freeze > 0 ? "F" : "-", pFoe->m_Gap);
		}
		else
		{
			str_format(aBuf, sizeof(aBuf),
				"  %+3d | %8.0f %8.0f | %+6.1f %+6.1f | %-2s |     none     none |    none    none | -  |  none",
				-Ago, pFrame->m_Pos.x, pFrame->m_Pos.y, pFrame->m_Vel.x, pFrame->m_Vel.y, pOurState);
		}
		Line(aBuf);
	}
	Line("");

	// ----------------------------------------------------------- the decisions --
	Line("decisions: the same ticks, from the inside.");
	for(int Ago = m_Count - 1; Ago >= 0; --Ago)
	{
		const CFrame *pFrame = Back(Ago);
		if(pFrame == nullptr || !pFrame->m_HandsOff)
			continue;
		const auto &Wanted = pFrame->m_HandsOffInput;
		const auto &Sent = pFrame->m_Sent;
		str_format(aBuf, sizeof(aBuf),
			"  hands-off t%+d waypoint=(%.1f,%.1f) route=%d safe=%d wanted(dir,jump,hook)=(%d,%d,%d) sent=%d (%d,%d,%d) changed=%d",
			-Ago, pFrame->m_HandsOffWaypoint.x, pFrame->m_HandsOffWaypoint.y,
			pFrame->m_HandsOffRoute, pFrame->m_HandsOffSafe, Wanted.m_Direction, Wanted.m_Jump, Wanted.m_Hook,
			pFrame->m_HasSent, Sent.m_Direction, Sent.m_Jump, Sent.m_Hook,
			pFrame->m_HasSent && (Wanted.m_Direction != Sent.m_Direction || Wanted.m_Jump != Sent.m_Jump || Wanted.m_Hook != Sent.m_Hook));
		Line(aBuf);
	}
	Line("  keys  what really went to the server: L/R walk, J jump, H hook, F fired this tick");
	Line("  god   what the survival machine did. 'engaged' means it took the tick off the killer.");
	Line("  expo  the killer's own reading of how killable its chosen spot was, 0 to 1");
	Line("  fly   ticks left of a deliberate hook release");
	Line("");
	Line("   t | keys | weapon  rl | our hook      | expo | pref  | fly | god");
	Line("  ---+------+------------+---------------+------+-------+-----+---------------------------");
	for(int Ago = m_Count - 1; Ago >= 0; Ago--)
	{
		const CFrame *pFrame = Back(Ago);
		if(pFrame == nullptr)
			continue;

		char aKeys[8];
		if(pFrame->m_HasSent)
		{
			aKeys[0] = pFrame->m_Sent.m_Direction < 0 ? 'L' : pFrame->m_Sent.m_Direction > 0 ? 'R' : '-';
			aKeys[1] = pFrame->m_Sent.m_Jump ? 'J' : '-';
			aKeys[2] = pFrame->m_Sent.m_Hook ? 'H' : '-';
			aKeys[3] = pFrame->m_FireDelta > 0 ? 'F' : '-';
			aKeys[4] = 0;
		}
		else
		{
			str_copy(aKeys, "....", sizeof(aKeys));
		}

		char aHook[24];
		if(pFrame->m_Hooked >= 0)
			str_format(aHook, sizeof(aHook), "grabbed->%d", pFrame->m_Hooked);
		else
			str_copy(aHook, HookName(pFrame->m_HookState), sizeof(aHook));

		char aGod[80];
		if(pFrame->m_GodEngaged)
			str_format(aGod, sizeof(aGod), "ENGAGED %s%s%s", ReasonName(pFrame->m_GodReason == 0 ? 1 : pFrame->m_GodReason),
				pFrame->m_GodLetGo ? " (let go)" : "",
				pFrame->m_GodDoomed ? " [no surviving plan]" : "");
		else if(!pFrame->m_GodWatching)
			str_copy(aGod, "off", sizeof(aGod));
		else
			str_format(aGod, sizeof(aGod), "%s, react %d, survives %d", StandbyName(pFrame->m_GodStandby),
				pFrame->m_GodReact, pFrame->m_GodWatchTicks);

		str_format(aBuf, sizeof(aBuf), "  %+3d | %-4s | %-7s %2d | %-13s | %4.2f | %-5s | %3d | %s",
			-Ago, aKeys, WeaponName(pFrame->m_Weapon), pFrame->m_Reload, aHook,
			pFrame->m_Exposure,
			pFrame->m_Prefer < 0 ? "any" : WeaponName(pFrame->m_Prefer),
			pFrame->m_Fly, aGod);
		Line(aBuf);
	}
	Line("");

	Line("physics_detail: recorded prediction state and latest sent aim, not a full replay.");
	Line("  jumped is the core bitmask (jumped & 2 means air jump spent). freeze is remaining ticks.");
	Line("  t | position(x,y) | velocity(x,y) | jumped freeze | hook_anchor(x,y) | sent_aim(x,y)");
	for(int Ago = m_Count - 1; Ago >= 0; --Ago)
	{
		const CFrame *pFrame = Back(Ago);
		if(pFrame == nullptr || !pFrame->m_Alive)
			continue;
		char aAim[48];
		if(pFrame->m_HasSent)
			str_format(aAim, sizeof(aAim), "(%d,%d)", pFrame->m_Sent.m_TargetX, pFrame->m_Sent.m_TargetY);
		else
			str_copy(aAim, "none", sizeof(aAim));
		str_format(aBuf, sizeof(aBuf), "  %+3d | (%.3f,%.3f) | (%.3f,%.3f) | %d %d | (%.3f,%.3f) | %s",
			-Ago, pFrame->m_Pos.x, pFrame->m_Pos.y, pFrame->m_Vel.x, pFrame->m_Vel.y,
			pFrame->m_Jumped, pFrame->m_Freeze, pFrame->m_HookPos.x, pFrame->m_HookPos.y, aAim);
		Line(aBuf);
	}
	Line("");

	// ------------------------------------------------------------- shells ----
	{
		bool Any = false;
		for(int Ago = m_Count - 1; Ago >= 0; Ago--)
		{
			const CFrame *pFrame = Back(Ago);
			if(pFrame == nullptr || pFrame->m_NumShots == 0)
				continue;
			if(!Any)
			{
				Line("shells: everything in the air within 600 units, per tick.");
				Line("  a blast has an outer radius of 135 and its full force inside 48.");
				Line("");
				Any = true;
			}
			for(int i = 0; i < pFrame->m_NumShots; i++)
			{
				const CShotFrame &Shot = pFrame->m_aShots[i];
				str_format(aBuf, sizeof(aBuf),
					"  t%+3d  shell %d  %s  owner %d %s  world (%.0f, %.0f)  %.0f from us",
					-Ago, Shot.m_Id, WeaponName(Shot.m_Weapon), Shot.m_Owner,
					Shot.m_Owner == Subject ? "(OURS)" : "(theirs)",
					Shot.m_Pos.x, Shot.m_Pos.y, distance(Shot.m_Pos, pFrame->m_Pos));
				Line(aBuf);
			}
		}
		if(Any)
			Line("");
	}

	// ----------------------------------------------------------- the findings --
	//
	// Measurements, not opinions, and separated from the verdict above so that the
	// verdict can be disagreed with. Each one of these is a thing that was recorded
	// happening on a numbered tick.
	Line("findings: measured, not inferred. each is something recorded on a tick.");
	{
		int Count = 0;

		for(int Ago = m_Count - 2; Ago >= 0; Ago--)
		{
			const CFrame *pNow = Back(Ago);
			const CFrame *pPrev = Back(Ago + 1);
			if(pNow == nullptr || pPrev == nullptr)
				continue;
			const float Step = distance(pNow->m_Vel, pPrev->m_Vel);
			if(Step < SHOVE_STEP)
				continue;
			str_format(aBuf, sizeof(aBuf),
				"  - t%+d: our velocity stepped by %.1f u/t in one tick, to (%+.1f, %+.1f).",
				-Ago, Step, pNow->m_Vel.x, pNow->m_Vel.y);
			Line(aBuf);
			Line("      a step this size is not something a key can do. something hit us.");
			Count++;
		}

		int HookedAgo = -1;
		int HookedBy = -1;
		for(int Ago = m_Count - 1; Ago >= 0; Ago--)
		{
			const CFrame *pFrame = Back(Ago);
			if(pFrame == nullptr)
				continue;
			for(int i = 0; i < pFrame->m_NumFoes; i++)
			{
				if(pFrame->m_aFoes[i].m_Hooked == Subject && HookedAgo < 0)
				{
					HookedAgo = Ago;
					HookedBy = pFrame->m_aFoes[i].m_Id;
				}
			}
		}
		if(HookedAgo >= 0)
		{
			str_format(aBuf, sizeof(aBuf), "  - t%+d: id %d attached their hook to us and it stayed on.",
				-HookedAgo, HookedBy);
			Line(aBuf);
			Count++;
		}

		int InReach = 0;
		float Closest = 1e9f;
		for(int Ago = m_Count - 1; Ago >= 0; Ago--)
		{
			const CFrame *pFrame = Back(Ago);
			if(pFrame == nullptr)
				continue;
			for(int i = 0; i < pFrame->m_NumFoes; i++)
			{
				if(pFrame->m_aFoes[i].m_Freeze > 0)
					continue;
				Closest = std::min(Closest, pFrame->m_aFoes[i].m_Gap);
				if(pFrame->m_aFoes[i].m_Gap <= HAMMER_REACH)
					InReach++;
			}
		}
		if(InReach > 0)
		{
			str_format(aBuf, sizeof(aBuf),
				"  - we spent %d of %d ticks inside somebody's swing range. closest approach %.0f.",
				InReach, m_Count, Closest);
			Line(aBuf);
			Count++;
		}

		int Engaged = 0;
		int FirstEngaged = -1;
		for(int Ago = m_Count - 1; Ago >= 0; Ago--)
		{
			const CFrame *pFrame = Back(Ago);
			if(pFrame == nullptr || !pFrame->m_GodEngaged)
				continue;
			Engaged++;
			if(FirstEngaged < 0 || Ago > FirstEngaged)
				FirstEngaged = Ago;
		}
		if(Engaged == 0)
		{
			str_format(aBuf, sizeof(aBuf),
				"  - the survival machine never took a tick in this window. at t0 it read '%s'.",
				StandbyName(pEnd->m_GodStandby));
			Line(aBuf);
			Line("      so this was not a rescue that failed. it was a situation it did not");
			Line("      consider dangerous, or one it never got a chance to answer.");
			Count++;
		}
		else
		{
			str_format(aBuf, sizeof(aBuf), "  - the survival machine steered on %d of %d ticks, first at t%+d.",
				Engaged, m_Count, -FirstEngaged);
			Line(aBuf);
			Count++;
		}

		{
			float Peak = 0.0f;
			int PeakAgo = -1;
			for(int Ago = m_Count - 1; Ago >= 0; Ago--)
			{
				const CFrame *pFrame = Back(Ago);
				if(pFrame == nullptr || !pFrame->m_Driving)
					continue;
				if(pFrame->m_Exposure > Peak)
				{
					Peak = pFrame->m_Exposure;
					PeakAgo = Ago;
				}
			}
			if(PeakAgo >= 0 && Peak > 0.05f)
			{
				str_format(aBuf, sizeof(aBuf),
					"  - the killer knew: it rated its chosen spot %.2f killable at t%+d (1.00 = one move from dead).",
					Peak, -PeakAgo);
				Line(aBuf);
				Line("      so this was a place it chose while seeing the danger, not one it missed.");
				Count++;
			}
			else if(pEnd->m_Driving)
			{
				Line("  - the killer rated every spot it chose as safe. whatever did this was");
				Line("    not in its model at all, which is the useful kind of failure.");
				Count++;
			}
		}

		{
			bool Route = false;
			for(int Ago = m_Count - 1; Ago >= 0; Ago--)
			{
				const CFrame *pFrame = Back(Ago);
				if(pFrame != nullptr && pFrame->m_Driving && !pFrame->m_HasRoute)
					Route = true;
			}
			if(Route)
			{
				Line("  - at some point in this window there was no route to the target at all.");
				Line("    in that state the killer steers straight at them and relies on the rope.");
				Count++;
			}
		}

		if(Count == 0)
			Line("  - nothing measurable stands out. the tick table is the whole story.");
	}
	Line("");
	Line("# end of report");
	Line("");

	io_close(File);

	str_format(aBuf, sizeof(aBuf), "autopsy %d written (%s, %s%s) -> %s", m_Reports, pKind, pCause,
		m_IsForDummy ? ", dummy" : "", pReportFile);
	Console()->Print(IConsole::OUTPUT_LEVEL_STANDARD, "null/autopsy", aBuf);
}

void CNullAutopsy::OnRender()
{
	if(g_Config.m_NullAutopsy == 0 || Client()->State() != IClient::STATE_ONLINE ||
		!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_DIAGNOSTICS))
		return;

	CGameClient *pClient = GameClient();
	if(pClient->m_Snap.m_SpecInfo.m_Active)
		return;

	const int Self = pClient->m_aLocalIds[Slot()];
	if(Self < 0 || Self >= MAX_CLIENTS)
		return;

	// Once per game tick, not once per frame. The whole record is per tick, and
	// sampling it at two hundred frames a second would fill the window with a
	// sixth of a second of the same three positions. Timed on the steered clock (the
	// un-steered dummy tick does not advance).
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(Tick == m_SampleTick)
		return;
	m_SampleTick = Tick;

	Sample();

	const CCharacter *pSelf = pClient->m_PredictedWorld.GetCharacterById(Self);
	const bool Alive = pSelf != nullptr;
	const bool Frozen = Alive && (pSelf->m_FreezeTime > 0 || pSelf->Core()->m_DeepFrozen);
	const bool Deep = Alive && pSelf->Core()->m_DeepFrozen;

	// One report per event, and not two for the same one. Freezing and then dying
	// in the freeze is one thing that happened, and a second report of it is a
	// second copy of the same thirty-two ticks with a different word at the top.
	const bool Cooled = Tick - m_LastReportTick > 40;

	if(Cooled && m_Count >= 8)
	{
		if(m_WasAlive && !Alive)
		{
			m_LastReportTick = Tick;
			Write(EVENT_DIED, Self, SerialTarget());
		}
		else if(!m_WasFrozen && Frozen)
		{
			m_LastReportTick = Tick;
			Write(Deep ? EVENT_DEEP : EVENT_FROZE, Self, SerialTarget());
		}
	}

	m_WasAlive = Alive;
	m_WasFrozen = Frozen;

	// And the other half, when it is asked for: the ones we finished. Reading a win
	// next to a loss is how the difference between them stops being a matter of
	// opinion - and the win is the shorter read, because it is the one where the
	// plan and the outcome agree.
	if(g_Config.m_NullAutopsy >= 2)
	{
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
			const bool TheyAlive = i != Self && pClient->m_Snap.m_aCharacters[i].m_Active;
			const bool TheyFrozen = pOther != nullptr &&
						(pOther->m_FreezeTime > 0 || pOther->Core()->m_DeepFrozen);

			if(TheyAlive && m_aWasAliveFoe[i] && !m_aWasFrozenFoe[i] && TheyFrozen &&
				Tick - m_LastReportTick > 40 && SerialTarget() == i && m_Count >= 8)
			{
				m_LastReportTick = Tick;
				Write(EVENT_KILL, Self, i);
			}

			m_aWasFrozenFoe[i] = TheyFrozen ? 1 : 0;
			m_aWasAliveFoe[i] = TheyAlive;
		}
	}
}
