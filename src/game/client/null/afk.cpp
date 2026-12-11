#include "afk.h"

#include <engine/shared/config.h>

#include <game/client/gameclient.h>

#include <algorithm>

void CNullAfk::OnReset()
{
	m_LastTick = -1;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		m_aTracked[i] = false;
		m_aStillTicks[i] = 0;
	}
}

bool CNullAfk::IsAfk(int ClientId) const
{
	if(ClientId < 0 || ClientId >= MAX_CLIENTS)
		return false;
	return m_aTracked[ClientId] && m_aStillTicks[ClientId] >= AFK_TICKS;
}

void CNullAfk::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE)
	{
		OnReset();
		return;
	}

	// Once a game tick, not once a frame. The counters are in ticks, so a stall that
	// skips several is credited by the real gap rather than by one.
	const int Tick = Client()->GameTick(g_Config.m_ClDummy);
	if(Tick == m_LastTick)
		return;
	const int Elapsed = m_LastTick < 0 ? 1 : std::max(1, Tick - m_LastTick);
	m_LastTick = Tick;

	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(!GameClient()->m_Snap.m_aCharacters[i].m_Active)
		{
			m_aTracked[i] = false;
			m_aStillTicks[i] = 0;
			continue;
		}

		const CNetObj_Character &Cur = GameClient()->m_Snap.m_aCharacters[i].m_Cur;
		// Activity is the tee's own INPUT, never its position.
		//
		// Position is what a dragged tee changes the whole time while doing nothing at all: an
		// idle player hooked and hauled around, or one jostled inside a pile of idle tees, moves
		// every tick without asking for any of it - and judging by position called all of them
		// active, which is exactly the crowd this was meant to skip. So read what the tee is
		// actually asking for instead: walking (m_Direction), aiming (m_Angle) or firing
		// (m_AttackTick). A tee being flung about with all of those still is idle, however far it
		// travels; the instant it steers, aims or shoots it counts again.
		//
		// Hooking is deliberately NOT counted. A tee that just grabs a wall and swings, with no
		// steering, aim or fire, is idle for our purposes - it is not coming at us or attacking,
		// and if it ever does it will steer, aim or fire and count again at that instant. Anyone
		// whose rope is in US is a holder and is simulated regardless of this, and anyone who
		// swings into the near band is kept by the prune, so calling an idle swinger AFK is safe.
		const bool Active =
			!m_aTracked[i] ||
			Cur.m_Direction != 0 ||
			Cur.m_Angle != m_aAngle[i] ||
			Cur.m_AttackTick != m_aAttackTick[i];
		if(!Active)
			m_aStillTicks[i] += Elapsed;
		else
			m_aStillTicks[i] = 0;

		m_aAngle[i] = Cur.m_Angle;
		m_aAttackTick[i] = Cur.m_AttackTick;
		m_aTracked[i] = true;
	}
}
