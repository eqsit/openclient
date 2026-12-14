#include "misc.h"
#include "authorized_input.h"

#include <base/math.h>

#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>

void CNullMisc::OnReset()
{
	m_LastHooked = -1;
	m_RehookReleaseTick = -1;
	m_RehookTicks = 0;
	m_RehookTarget = -1;
	m_RehookLastTick = -1;
	m_LastKillTick = -1000;
}

void CNullMisc::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool SurvivalFired)
{
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_MISC) ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy) || Client()->State() != IClient::STATE_ONLINE)
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_MISC> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);

	// ------------------------------------------------------------ auto fire --
	//
	// The fire field is a counter and the server reads the difference, counting odd
	// steps as presses. Two is one press and one release, which is exactly one shot;
	// one would leave the button held, and a full auto weapon reads that as a shot
	// every time it reloads.
	//
	// Rate limiting comes from the engine rather than from a delay invented here:
	// while the reload timer is running the shot would not happen anyway, so
	// stepping the counter then is a press the server throws away and a press this
	// client then has to remember it made.
	//
	// Never on a tick god mode fired. Two steps in one input is two shots, and the
	// one it wanted was the one it had a rollout for.
	if(g_Config.m_NullAutoFire && !SurvivalFired && pChar != nullptr)
	{
		const bool Holding = (pInput->m_Fire & 1) != 0;
		const int Weapon = pChar->GetActiveWeapon();
		if(Holding && pChar->GetReloadTimer() == 0 && pChar->m_FreezeTime == 0 &&
			pChar->GetWeaponAmmo(Weapon) != 0)
		{
			// Two, and the reason is the same one that makes the counter work at
			// all. Odd means the button is down. Stepping by one flips that to even,
			// so the very next tick reads as "not holding" and nothing fires again -
			// which is a feature that works exactly once. Two is a press and a
			// release: one shot, and the button is still down afterwards.
			pInput->m_Fire = (pInput->m_Fire + 2) & INPUT_STATE_MASK;
		}
	}

	// ---------------------------------------------------------- auto rehook --
	//
	// Losing a grip is a transition, not a state, and it is read off the character
	// rather than off the key: a rope can go without anybody letting go of anything
	// - they escape it, or it times out at sixty ticks - and those are exactly the
	// moments worth catching.
	//
	// It is a two step move. A hook that is not idle has to be released for a tick
	// before it can fire again, so pressing on the very next tick achieves nothing
	// and pressing every tick is a key held down that never throws.
	if(pChar != nullptr)
	{
		const int Hooked = pChar->Core()->HookedPlayer();
		const int Tick = Client()->PredGameTick(Dummy);

		// Silent while god mode has the tee, and silent while a cut is running.
		//
		// The cut is the important half. It takes the rope on purpose, and something
		// that presses it again a tick later does not merely undo the cut - it
		// produces the alternating grab and release this file has already spent a
		// round removing, which is worse than either choice made consistently.
		const bool Yield = SurvivalWrote || !g_Config.m_NullAutoRehook;

		if(Yield || pInput->m_Hook == 0)
		{
			m_RehookReleaseTick = -1;
			m_RehookTicks = 0;
			m_RehookTarget = -1;
		}
		else if(m_LastHooked >= 0 && Hooked < 0)
		{
			// They are still asking for it and it is gone. One tick of release
			// first: a hook that is not idle cannot fire again until it has been
			// let go of, so pressing straight away throws nothing.
			m_RehookReleaseTick = Tick;
			m_RehookTicks = g_Config.m_NullAutoRehookTicks;
			m_RehookTarget = m_LastHooked;
		}
		else if(Hooked >= 0)
		{
			// Back on somebody. Done.
			m_RehookReleaseTick = -1;
			m_RehookTicks = 0;
			m_RehookTarget = -1;
		}

		if(m_RehookReleaseTick == Tick)
		{
			pInput->m_Hook = 0;
		}
		else if((m_RehookTicks > 0 || m_RehookLastTick == Tick) && m_RehookTarget >= 0 && m_RehookTarget < MAX_CLIENTS)
		{
			// And now the throw, aimed at where they ARE.
			//
			// On this tick and not the release tick, which is the whole of why the
			// first version missed: the aim only matters on the tick the rope leaves,
			// and it was being set on the tick the rope was being let go of. Held for
			// as long as the reach lasts, because they are moving and a rope thrown
			// at where they were a fifth of a second ago catches nothing.
			//
			// The crosshair is not taken permanently: controls.cpp puts the player's
			// aim back the moment the packet has been copied, so this travels to the
			// server and leaves the screen alone.
			const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(m_RehookTarget);
			if(pTarget == nullptr)
			{
				m_RehookTicks = 0;
				m_RehookTarget = -1;
			}
			else
			{
				const vec2 Delta = pTarget->m_Pos - pChar->m_Pos;
				if(length(Delta) > 0.001f)
				{
					pInput->m_TargetX = (int)Delta.x;
					pInput->m_TargetY = (int)Delta.y;
				}
				pInput->m_Hook = 1;
				if(m_RehookLastTick != Tick)
					m_RehookTicks--;
				m_RehookLastTick = Tick;
			}
		}

		m_LastHooked = Hooked;
	}
	else
	{
		m_LastHooked = -1;
		m_RehookReleaseTick = m_RehookLastTick = -1;
		m_RehookTicks = 0;
		m_RehookTarget = -1;
	}

	// ---------------------------------------------------- hide chat bubble --
	//
	// The flag does two things and only one of them is the bubble: the character
	// also throws the whole input away while it is set, which is why a tee stops
	// dead when its player starts typing. Hidden, the tee keeps whatever it was
	// doing - a side effect rather than a bonus, and worth knowing before it
	// surprises somebody mid-corridor.
	if(g_Config.m_NullHideChatBubble && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_HIDE_CHAT))
		pInput->m_PlayerFlags &= ~PLAYERFLAG_CHATTING;
}

void CNullMisc::OnRender()
{
	// ------------------------------------------------------- kill on freeze --
	//
	// After god mode, never instead of it. God mode spends its whole design not
	// being here; this is what to do once it has failed, and asking it any earlier
	// would be killing a tee that was about to be saved.
	//
	// Deep freeze is told apart because they are different situations: ordinary
	// freeze wears off and somebody can pull you out of it, deep freeze needs
	// another player and for a run is over. Somebody who wants the second killed
	// does not necessarily want the first.
	if(Client()->State() != IClient::STATE_ONLINE)
		return;
	if(g_Config.m_NullKillOnFreeze == 0 && g_Config.m_NullKillOnDeepFreeze == 0)
		return;
	if(GameClient()->m_Snap.m_SpecInfo.m_Active || !GameClient()->Predict())
		return;

	const int ClientId = GameClient()->m_aLocalIds[m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy];
	const CCharacter *pChar = GameClient()->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	// Two independent questions, and neither is a refinement of the other. Ordinary
	// freeze wears off and somebody can pull you out of it; deep freeze needs
	// another player and for a run is over. Wanting the second killed says nothing
	// about wanting the first.
	const bool Deep = pChar->Core()->m_DeepFrozen;
	const bool Ordinary = pChar->m_FreezeTime > 0 && !Deep;
	const bool Wanted = (Deep && g_Config.m_NullKillOnDeepFreeze) ||
			    (Ordinary && g_Config.m_NullKillOnFreeze);
	if(!Wanted)
		return;

	// One freeze, one kill. Without this the request goes out on every tick of the
	// freeze, and a server that rate limits kills answers with a chat line for each
	// one of them.
	const int Tick = Client()->PredGameTick(g_Config.m_ClDummy);
	if(Tick - m_LastKillTick < 50)
		return;
	m_LastKillTick = Tick;
	GameClient()->SendKill();
}
