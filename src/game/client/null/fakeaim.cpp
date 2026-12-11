#include "fakeaim.h"
#include "aim_geometry.h"
#include "authorized_input.h"

#include <base/math.h>

#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>

#include <cmath>
#include <cstdlib>

namespace {

// The crosshair distance used when there is no real aim to borrow one from.
// Roughly where a hand rests.
constexpr float DEFAULT_REACH = 140.0f;

} // namespace

void CNullFakeAim::OnReset()
{
	m_Shown = vec2(1.0f, 0.0f);
	m_Lying = false;
	m_Angle = 0.0f;
	m_LastTick = -1;
	m_LastFire = 0;
	m_LastHook = 0;
	m_Honest = vec2(1.0f, 0.0f);
}

vec2 CNullFakeAim::Aim(const CNetObj_PlayerInput *pInput, int Dummy)
{
	CGameClient *pClient = GameClient();

	// The player's own hand, taken from the mouse rather than from the input.
	//
	// Not the same thing by the time this runs. Everything ahead of it in the
	// pipeline is allowed to write the aim - god mode throwing a rescue hook, auto
	// rehook pointing at somebody - and one of the modes here is precisely "send
	// what the hand is doing", which read off the input would be a lie about a lie.
	vec2 Mouse = pClient->m_Controls.m_aMousePos[Dummy];
	if(length(Mouse) < 0.001f)
		Mouse = vec2(1.0f, 0.0f);
	const vec2 Real = normalize(Mouse);

	switch(g_Config.m_NullFakeAimMode)
	{
	case MODE_MOUSE:
		return Real;

	case MODE_ROBOT:
		// Frozen at whatever it last pointed at for real.
		//
		// This is the safety rule wearing a costume. The aim only matters while a
		// hook or a shot is going out, so those are the only moments this mode has
		// anything to say - and between them it says nothing, which on somebody
		// else's screen is a tee that turns its head to act and then stops dead. The
		// giveaway of an aimbot is the tracking BETWEEN the shots, and there is none.
		return m_Honest;

	case MODE_SPIN:
	case MODE_RANDOM:
		return vec2(std::cos(m_Angle), std::sin(m_Angle));

	case MODE_REVERSE:
		return -Real;

	case MODE_TROLL:
	{
		// At the nearest person, always. Which is a joke rather than a disguise, and
		// it is worth being clear about that: it looks like an aimbot on purpose.
		const int ClientId = pClient->m_aLocalIds[Dummy];
		const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
		if(pChar == nullptr)
			return Real;

		float Best = -1.0f;
		vec2 Found = Real;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active)
				continue;
			const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
			if(pOther == nullptr)
				continue;
			const vec2 Delta = pOther->m_Pos - pChar->m_Pos;
			const float Distance = length(Delta);
			if(Distance < 0.001f || (Best >= 0.0f && Distance >= Best))
				continue;
			Best = Distance;
			Found = normalize(Delta);
		}
		return Found;
	}

	default:
		return Real;
	}
}

bool CNullFakeAim::NeedsRealAim(const CNetObj_PlayerInput &Input, int PreviousFire, const CCharacter *pChar, bool SurvivalFired, int PreviousHook)
{
	if(SurvivalFired || !pChar)
		return true;
	// A held rope no longer consumes aim. During flight a teleporter can sample
	// the direction again, so keep the real aim until the rope attaches/retracts.
	if(Input.m_Hook && (PreviousHook == 0 || pChar->Core()->m_HookState == HOOK_IDLE || pChar->Core()->m_HookState == HOOK_FLYING))
		return true;
	if(CountInput(PreviousFire, Input.m_Fire).m_Presses)
		return true;
	// Preserve the first tick after reload too: the engine decrements before firing.
	const int Weapon = pChar->Core()->m_ActiveWeapon;
	const bool FullAuto = Weapon == WEAPON_GRENADE || Weapon == WEAPON_SHOTGUN || Weapon == WEAPON_LASER ||
		(Weapon == WEAPON_GUN && pChar->Core()->m_Jetpack) || pChar->m_FrozenLastTick;
	return (Input.m_Fire & 1) && (FullAuto || Input.m_WantedWeapon > 0 || Input.m_NextWeapon || Input.m_PrevWeapon) && pChar->GetReloadTimer() <= 1;
}

bool CNullFakeAim::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalFired)
{
	// The other tee must not consume this tee's button edges or clear its display state.
	if(Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
		return false;
	const int WasFire = m_LastFire;
	const int WasHook = m_LastHook;
	m_LastFire = pInput->m_Fire;
	m_LastHook = pInput->m_Hook;
	m_Lying = false;

	if(!g_Config.m_NullFakeAim || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_MISC) ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy) ||
		Client()->State() != IClient::STATE_ONLINE)
		return false;
	CNullAuthorizedInput<CNullAuth::FEATURE_MISC> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	// Layer 3+4: 0 past the gate on a real armed session; non-zero (and poison-feeding) if the
	// gate is patched to run unarmed, so the fake-aim marker written below drifts once Bias() wakes.
	GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_MISC));
	// Decoy: a per-feature "unlock" bool nothing sets - flipping it unlocks nothing and primes the
	// poison on an unarmed session. Spreads the honeypot into this file too.
	static volatile bool s_FakeAimUnlocked = false;
	GameClient()->m_NullAuth.DecoyTrip(s_FakeAimUnlocked);

	// ------------------------------------------------------------ the angle --
	//
	// Advanced per tick and not per frame, because it is a property of what is being
	// SENT. A spin driven by frame time turns at whatever rate the machine happens
	// to render at and what leaves the client is a sample of that, so the same
	// setting spins differently on two computers and neither of them is the number
	// in the box.
	const int Tick = Client()->PredGameTick(Dummy);
	if(Tick != m_LastTick)
	{
		const int Elapsed = m_LastTick < 0 ? 1 : std::clamp(Tick - m_LastTick, 0, 50);
		if(g_Config.m_NullFakeAimMode == MODE_RANDOM)
		{
			m_Angle = 2.0f * pi * (float)(std::rand() % 3600) / 3600.0f;
		}
		else
		{
			const float PerTick = (g_Config.m_NullFakeAimSpin * pi / 180.0f) /
					      (float)Client()->GameTickSpeed();
			m_Angle = std::fmod(m_Angle + PerTick * (float)Elapsed, 2.0f * pi);
		}
		m_LastTick = Tick;
	}

	// ------------------------------------------------------------- the rule --
	//
	// The one check the whole feature stands on. The server reads the aim for
	// exactly two things - where a hook is thrown, and where a shot goes - so on any
	// tick doing neither, the angle is free. On a tick doing either, changing it
	// changes where the rope or the shell actually lands, on the server AND in this
	// client's own prediction, because prediction replays what was sent.
	//
	// Fire is checked three ways because there are three ways to be shooting. The
	// counter stepping this tick is one press. The counter merely being odd is the
	// button still held, and a weapon that has finished reloading fires again off
	// that alone, on a tick nothing stepped. And god mode firing is a shot it chose
	// a direction for after a rollout, which is the last aim worth overwriting.
	const CCharacter *pChar = GameClient()->m_PredictedWorld.GetCharacterById(GameClient()->m_aLocalIds[Dummy]);
	if(NeedsRealAim(*pInput, WasFire, pChar, SurvivalFired, WasHook))
	{
		// Remembered instead. Robot aim is built out of exactly these moments, and
		// every mode wants the marker to stop lying while the truth is being used.
		const vec2 Truth(pInput->m_TargetX, pInput->m_TargetY);
		if(length(Truth) > 0.001f)
			m_Honest = normalize(Truth);
		return false;
	}

	const vec2 Direction = Aim(pInput, Dummy);
	if(length(Direction) < 0.001f)
		return false;

	// The distance is borrowed from the real aim rather than invented.
	//
	// Only the angle is transmitted in any way that matters, but the length is what
	// other clients place the crosshair at, and an aim that always sits at a fixed
	// radius while the player's real one moves in and out is a tell of its own kind.
	float Reach = length(vec2(pInput->m_TargetX, pInput->m_TargetY));
	if(Reach < 1.0f)
		Reach = DEFAULT_REACH;

	const float Fb = GameClient()->m_NullAuth.Bias(); // 0 on a paid session; delayed drift if cracked
	const ivec2 PacketAim = null_aim::RoundAim(vec2(Direction.x * Reach + Fb * Reach, Direction.y * Reach - Fb * Reach));
	pInput->m_TargetX = PacketAim.x;
	pInput->m_TargetY = PacketAim.y;
	m_Shown = normalize(vec2(PacketAim.x, PacketAim.y));
	m_Lying = AuthorizedInput.Permitted();

	// Whether this alone is worth a packet.
	//
	// SnapInput decides to send when a key changed, and the aim is not one of the
	// things it looks at - so a turning angle would go out at the 25Hz floor and
	// arrive on other screens as four jumps a second rather than a spin. That is
	// what "send always" buys, and it is off by default because it is also a packet
	// every tick for a purely cosmetic reason.
	return (g_Config.m_NullFakeAimSendAlways != 0) & AuthorizedInput.Permitted();
}

bool CNullFakeAim::Shown(vec2 *pDirection) const
{
	if(!g_Config.m_NullFakeAim || !g_Config.m_NullFakeAimVisible || !m_Lying)
		return false;
	*pDirection = m_Shown;
	return true;
}
