/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#include "controls.h"

#include <base/dbg.h>
#include <base/mem.h>
#include <base/time.h>
#include <base/vmath.h>

#include <engine/client.h>
#include <engine/shared/config.h>
#include <engine/shared/client_profile.h>

#include <generated/protocol.h>

#include <game/client/components/camera.h>
#include <game/client/components/chat.h>
#include <game/client/components/menus.h>
#include <game/client/components/scoreboard.h>
#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/localization.h>

#include <algorithm>

// TAS uses full 32-bit counters. Copy deltas modulo 2^32 across wraparound.
static void CopyInputCounters(CNetObj_PlayerInput &Dummy, const CNetObj_PlayerInput &Current,
	const CNetObj_PlayerInput &Previous, bool CopyFire)
{
	if(CopyFire)
		Dummy.m_Fire = static_cast<unsigned>(Dummy.m_Fire) + Current.m_Fire - Previous.m_Fire;
	Dummy.m_NextWeapon = static_cast<unsigned>(Dummy.m_NextWeapon) + Current.m_NextWeapon - Previous.m_NextWeapon;
	Dummy.m_PrevWeapon = static_cast<unsigned>(Dummy.m_PrevWeapon) + Current.m_PrevWeapon - Previous.m_PrevWeapon;
}

static bool SharesAim(const CNetObj_PlayerInput &Before, const CNetObj_PlayerInput &After)
{
	return Before.m_TargetX == After.m_TargetX && Before.m_TargetY == After.m_TargetY &&
		Before.m_Hook == After.m_Hook && Before.m_Fire == After.m_Fire && Before.m_WantedWeapon == After.m_WantedWeapon;
}

static OpenKrx::CAimbotSettings CurrentKrxAimbotSettings()
{
	OpenKrx::CAimbotSettings S;
	S.m_Enabled = !OpenKrx::NrxProfileActive() && g_Config.m_KrxAimbot;
	S.m_AutoHook = g_Config.m_KrxAimbotAutoHookKey;
	S.m_AutoShoot = g_Config.m_KrxAimbotAutoShootKey;
	S.m_PerfectSilent = g_Config.m_KrxAimbotPerfectSilent;
	S.m_Advanced = g_Config.m_KrxAimbotAdvancedSettings;
	S.m_Accuracy = g_Config.m_KrxAimbotAccuracy;
	S.m_ShotPercentage = g_Config.m_KrxAimbotShotPercentage;
	S.m_MinShootLength = g_Config.m_KrxAimbotMinShootLength;
	S.m_MaxShootLength = g_Config.m_KrxAimbotMaxShootLength;
	S.m_GrenadeMovePrediction = g_Config.m_KrxAimbotGrenadeMovePrediction;
	S.m_Hook = {g_Config.m_KrxAimbotWeaponHook != 0, g_Config.m_KrxAimbotFovHook, g_Config.m_KrxAimbotTargetPriorityHook, g_Config.m_KrxAimbotSilentHook != 0, g_Config.m_KrxAimbotIgnoreFriendsHook != 0};
	S.m_aWeapons[WEAPON_HAMMER] = {g_Config.m_KrxAimbotWeaponHammer != 0, g_Config.m_KrxAimbotFovHammer, g_Config.m_KrxAimbotTargetPriorityHammer, g_Config.m_KrxAimbotSilentHammer != 0, g_Config.m_KrxAimbotIgnoreFriendsHammer != 0};
	S.m_aWeapons[WEAPON_GUN] = {g_Config.m_KrxAimbotWeaponGun != 0, g_Config.m_KrxAimbotFovGun, g_Config.m_KrxAimbotTargetPriorityGun, g_Config.m_KrxAimbotSilentGun != 0, g_Config.m_KrxAimbotIgnoreFriendsGun != 0};
	S.m_aWeapons[WEAPON_SHOTGUN] = {g_Config.m_KrxAimbotWeaponShotgun != 0, g_Config.m_KrxAimbotFovShotgun, g_Config.m_KrxAimbotTargetPriorityShotgun, g_Config.m_KrxAimbotSilentShotgun != 0, g_Config.m_KrxAimbotIgnoreFriendsShotgun != 0};
	S.m_aWeapons[WEAPON_GRENADE] = {g_Config.m_KrxAimbotWeaponGrenade != 0, g_Config.m_KrxAimbotFovGrenade, g_Config.m_KrxAimbotTargetPriorityGrenade, g_Config.m_KrxAimbotSilentGrenade != 0, g_Config.m_KrxAimbotIgnoreFriendsGrenade != 0};
	S.m_aWeapons[WEAPON_LASER] = {g_Config.m_KrxAimbotWeaponLaser != 0, g_Config.m_KrxAimbotFovLaser, g_Config.m_KrxAimbotTargetPriorityLaser, g_Config.m_KrxAimbotSilentLaser != 0, g_Config.m_KrxAimbotIgnoreFriendsLaser != 0};
	return S;
}

CControls::CControls()
{
	mem_zero(&m_aLastData, sizeof(m_aLastData));
	std::fill(std::begin(m_aMousePos), std::end(m_aMousePos), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aMousePosOnAction), std::end(m_aMousePosOnAction), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aTargetPos), std::end(m_aTargetPos), vec2(0.0f, 0.0f));
	std::fill(std::begin(m_aMouseInputType), std::end(m_aMouseInputType), EMouseInputType::ABSOLUTE);
}

void CControls::OnReset()
{
	ResetInput(0);
	ResetInput(1);
	for(auto &State : m_aKrxInput)
		State = {};
	std::fill(std::begin(m_aAmmoCount), std::end(m_aAmmoCount), 0);
	ResetProfileInput();
}

void CControls::ResetProfileInput()
{
	m_DummyButtons = {};
	m_SubTickAction = false;
	std::fill(std::begin(m_aLastSendTick), std::end(m_aLastSendTick), -1);
	m_LastMenuSendTime = 0;
}

void CControls::ResetInput(int Dummy, bool PreserveKeys)
{
	if(!PreserveKeys || !m_aPhysicalFire[Dummy])
		m_aFireKeys[Dummy].reset();
	if(!PreserveKeys || !m_aPhysicalHook[Dummy])
		m_aHookKeys[Dummy].reset();
	if(m_ShotBackup.m_Slot == Dummy)
		m_ShotBackup = {};
	m_aPhysicalHook[Dummy] = 0;
	m_aNrxReleaseTick[Dummy] = 0;
	m_aFastAutoHook[Dummy] = false;
	m_aPhysicalFire[Dummy] = false;
	m_aManualJump[Dummy] = {};
	if(Dummy == g_Config.m_ClDummy)
		m_PhysicalJump = 0;
	m_aLastData[Dummy].m_Direction = 0;
	// simulate releasing the fire button
	const unsigned Fire = m_aLastData[Dummy].m_Fire;
	m_aLastData[Dummy].m_Fire = (Fire + (Fire & 1U)) & INPUT_STATE_MASK;
	m_aLastData[Dummy].m_Jump = 0;
	if(OpenKrx::NrxProfileActive())
		m_aLastData[Dummy].m_Hook = 0;
	m_aInputData[Dummy] = m_aLastData[Dummy];

	m_aInputDirectionLeft[Dummy] = 0;
	m_aInputDirectionRight[Dummy] = 0;
}

void CControls::OnPlayerDeath()
{
	if(OpenKrx::NrxProfileActive())
		m_aKrxInput[0] = m_aKrxInput[1] = {};
	m_ShotBackup = {};
	m_aFastAutoHook[g_Config.m_ClDummy] = false;
	if(OpenKrx::NullProfileActive())
	{
		GameClient()->m_NullMisc.ResetHook();
		GameClient()->m_GodMode.ManualWeapon();
	}
	if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
		GameClient()->m_NullCombat.ManualWeapon(Client()->PredGameTick(g_Config.m_ClDummy));
	// Keep a generated fire release alive through death, like the reference's
	// process-wide release state. OnReset would drop the timer but leave the
	// live input odd. A reconnect still resets both controls and Rocket.
	GameClient()->m_RocketSave.CancelWeaponRestore();
	std::fill(std::begin(m_aAmmoCount), std::end(m_aAmmoCount), 0);
}

struct CInputState
{
	CControls *m_pControls;
	int *m_apVariables[NUM_DUMMIES];
	bool m_IsMouseAction;
};

void CControls::ReleaseJumpKey(int Key)
{
	for(int Slot = 0; Slot < NUM_DUMMIES; ++Slot)
	{
		auto &Jump = m_aManualJump[Slot];
		if(!Jump.m_Keys.test(Key))
			continue;
		Jump.m_Keys.reset(Key);
		if(Jump.m_Keys.none())
		{
			Jump = {};
			if(Slot == g_Config.m_ClDummy)
				m_aInputData[Slot].m_Jump = 0;
		}
	}
}

void CControls::ConKeyInputState(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;
	const int Stroke = pResult->GetInteger(0);
	auto &Controls = *pState->m_pControls;
	const int Slot = g_Config.m_ClDummy;
	if(Stroke && pState->m_IsMouseAction && g_Config.m_ClSubTickAiming && Controls.GameClient()->m_Binds.m_HandlingNewBind)
		Controls.m_SubTickAction = true;
	const bool Jump = pState->m_apVariables[Slot] == &Controls.m_aInputData[Slot].m_Jump;
	const int Key = Controls.GameClient()->m_Binds.m_ExecutingKey;
	if(Jump && !Stroke)
	{
		Controls.ReleaseJumpKey(Key);
		if(Controls.m_aManualJump[Slot].m_Held)
			return; // Preserve the other key's input, including a suppressed jump.
	}
	if(Controls.GameClient()->m_GameInfo.m_BugDDRaceInput && Controls.GameClient()->m_Snap.m_SpecInfo.m_Active &&
		(Stroke || !Controls.m_aHookKeys[Slot].test(Key) || pState->m_apVariables[Slot] != &Controls.m_aInputData[Slot].m_Hook))
		return;

	if(Jump && Stroke)
	{
		// A repeat after swapping tees is not a second physical press.
		if(Controls.m_aManualJump[!Slot].m_Keys.test(Key))
			return;
		Controls.m_aManualJump[Slot].m_Keys.set(Key);
		Controls.m_aManualJump[Slot].m_Held = true;
	}
	if(pState->m_apVariables[Slot] == &Controls.m_aInputData[Slot].m_Hook)
	{
		auto &Keys = Controls.m_aHookKeys[Slot];
		if(!Stroke)
			Controls.m_aHookKeys[!Slot].reset(Key);
		Keys.set(Key, Stroke != 0);
		if(!Stroke && Keys.any())
			return;
		if(!Stroke && Controls.m_aPhysicalHook[Slot] && OpenKrx::NrxProfileActive())
			Controls.m_aNrxReleaseTick[Slot] = Controls.Client()->PredGameTick(Slot);
		else if(Stroke)
			Controls.m_aNrxReleaseTick[Slot] = 0;
		Controls.m_aPhysicalHook[Slot] = Stroke;
		pState->m_pControls->m_aFastAutoHook[g_Config.m_ClDummy] = false;
	}
	*pState->m_apVariables[Slot] = Stroke;
}

void CControls::FinishSubTick()
{
	if(m_SubTickAction && g_Config.m_ClSubTickAiming)
	{
		const int Slot = g_Config.m_ClDummy;
		m_aMousePosOnAction[Slot] = m_aMousePos[Slot];
	}
	m_SubTickAction = false;
}

void CControls::ConKeyInputCounter(IConsole::IResult *pResult, void *pUserData)
{
	CInputState *pState = (CInputState *)pUserData;

	if(pResult->GetInteger(0) && pState->m_IsMouseAction && g_Config.m_ClSubTickAiming && pState->m_pControls->GameClient()->m_Binds.m_HandlingNewBind)
		pState->m_pControls->m_SubTickAction = true;
	auto &Controls = *pState->m_pControls;
	const int Slot = g_Config.m_ClDummy;
	const int Key = Controls.GameClient()->m_Binds.m_ExecutingKey;
	const int Stroke = pResult->GetInteger(0);
	int *pVariable = pState->m_apVariables[Slot];
	const bool Fire = pVariable == &Controls.m_aInputData[Slot].m_Fire;
	// Spectator UI consumes new actions, but a release still ends a live hold.
	if(((Controls.GameClient()->m_GameInfo.m_BugDDRaceInput && Controls.GameClient()->m_Snap.m_SpecInfo.m_Active) || Controls.GameClient()->m_Spectator.IsActive()) &&
		(Stroke || !Fire || !Controls.m_aFireKeys[Slot].test(Key)))
		return;

	if(OpenKrx::KrxProfileActive() && !g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay)
		Controls.GameClient()->m_Tas.BeforeLiveInput();
	if(Fire)
	{
		auto &Keys = Controls.m_aFireKeys[Slot];
		if(!Stroke)
			Controls.m_aFireKeys[!Slot].reset(Key);
		Keys.set(Key, Stroke != 0);
		if(!Stroke && Keys.any())
			return;
		Controls.m_aPhysicalFire[Slot] = Stroke != 0;
	}
	unsigned Counter = *pVariable;
	if(static_cast<int>(Counter & 1U) != Stroke)
		++Counter;
	*pVariable = Counter & INPUT_STATE_MASK;
}

namespace
{
class CScopedInputRestore
{
	CNetObj_PlayerInput *m_pInput = nullptr;
	CNetObj_PlayerInput m_Before{};
	bool m_RestoreWeapon = false;
	int *m_pHeldHook = nullptr;

public:
	CScopedInputRestore() = default;
	CScopedInputRestore(const CScopedInputRestore &) = delete;
	CScopedInputRestore &operator=(const CScopedInputRestore &) = delete;

	void Capture(CNetObj_PlayerInput &Input)
	{
		m_pInput = &Input;
		m_Before = Input;
		m_RestoreWeapon = false;
	}

	void CaptureIfEmpty(CNetObj_PlayerInput &Input)
	{
		if(!m_pInput)
			Capture(Input);
	}

	void RestoreHeldHook(int &Hook) { m_pHeldHook = &Hook; }
	void PreserveWeapon() { m_RestoreWeapon = true; }

	~CScopedInputRestore()
	{
		if(m_pHeldHook)
			*m_pHeldHook = 1;
		if(!m_pInput)
			return;
		m_pInput->m_Direction = m_Before.m_Direction;
		m_pInput->m_Jump = m_Before.m_Jump;
		m_pInput->m_Hook = m_Before.m_Hook;
		m_pInput->m_TargetX = m_Before.m_TargetX;
		m_pInput->m_TargetY = m_Before.m_TargetY;
		m_pInput->m_PlayerFlags = m_Before.m_PlayerFlags;
		if(m_RestoreWeapon)
			m_pInput->m_WantedWeapon = m_Before.m_WantedWeapon;
	}
};
}

struct CInputSet
{
	CControls *m_pControls;
	int *m_apVariables[NUM_DUMMIES];
	int m_Value;
};

void CControls::ConKeyInputSet(IConsole::IResult *pResult, void *pUserData)
{
	CInputSet *pSet = (CInputSet *)pUserData;
	if(pResult->GetInteger(0))
	{
		if(OpenKrx::KrxProfileActive() && !g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay)
			pSet->m_pControls->GameClient()->m_Tas.BeforeLiveInput();
		pSet->m_pControls->m_ShotBackup = {};
		pSet->m_pControls->GameClient()->m_RocketSave.CancelWeaponRestore();
		if(OpenKrx::NullProfileActive())
			pSet->m_pControls->GameClient()->m_GodMode.ManualWeapon();
		if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
			pSet->m_pControls->GameClient()->m_NullCombat.ManualWeapon(pSet->m_pControls->Client()->PredGameTick(g_Config.m_ClDummy));
		*pSet->m_apVariables[g_Config.m_ClDummy] = pSet->m_Value;
	}
}

void CControls::ConKeyInputNextPrevWeapon(IConsole::IResult *pResult, void *pUserData)
{
	auto *pSet = static_cast<CInputState *>(pUserData);
	if(pResult->GetInteger(0))
	{
		if(OpenKrx::KrxProfileActive() && !g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay)
			pSet->m_pControls->GameClient()->m_Tas.BeforeLiveInput();
		pSet->m_pControls->m_ShotBackup = {};
		pSet->m_pControls->GameClient()->m_RocketSave.CancelWeaponRestore();
		if(OpenKrx::NullProfileActive())
			pSet->m_pControls->GameClient()->m_GodMode.ManualWeapon();
		if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
			pSet->m_pControls->GameClient()->m_NullCombat.ManualWeapon(pSet->m_pControls->Client()->PredGameTick(g_Config.m_ClDummy));
	}
	ConKeyInputCounter(pResult, pSet);
	pSet->m_pControls->m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = 0;
}

void CControls::OnConsoleInit()
{
	// game commands
	{
		static CInputState s_State = {this, {&m_aInputDirectionLeft[0], &m_aInputDirectionLeft[1]}, false};
		Console()->Register("+left", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Move left");
	}
	{
		static CInputState s_State = {this, {&m_aInputDirectionRight[0], &m_aInputDirectionRight[1]}, false};
		Console()->Register("+right", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Move right");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Jump, &m_aInputData[1].m_Jump}, false};
		Console()->Register("+jump", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Jump");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Hook, &m_aInputData[1].m_Hook}, true};
		Console()->Register("+hook", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Hook");
	}
	{
		static CInputState s_State = {this, {&m_aInputData[0].m_Fire, &m_aInputData[1].m_Fire}, true};
		Console()->Register("+fire", "", CFGFLAG_CLIENT, ConKeyInputCounter, &s_State, "Fire");
	}
	{
		static CInputState s_State = {this, {&m_aShowHookColl[0], &m_aShowHookColl[1]}, false};
		Console()->Register("+showhookcoll", "", CFGFLAG_CLIENT, ConKeyInputState, &s_State, "Show Hook Collision");
	}

	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 1};
		Console()->Register("+weapon1", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to hammer");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 2};
		Console()->Register("+weapon2", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to gun");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 3};
		Console()->Register("+weapon3", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to shotgun");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 4};
		Console()->Register("+weapon4", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to grenade");
	}
	{
		static CInputSet s_Set = {this, {&m_aInputData[0].m_WantedWeapon, &m_aInputData[1].m_WantedWeapon}, 5};
		Console()->Register("+weapon5", "", CFGFLAG_CLIENT, ConKeyInputSet, &s_Set, "Switch to laser");
	}

	{
		static CInputState s_Set = {this, {&m_aInputData[0].m_NextWeapon, &m_aInputData[1].m_NextWeapon}, false};
		Console()->Register("+nextweapon", "", CFGFLAG_CLIENT, ConKeyInputNextPrevWeapon, &s_Set, "Switch to next weapon");
	}
	{
		static CInputState s_Set = {this, {&m_aInputData[0].m_PrevWeapon, &m_aInputData[1].m_PrevWeapon}, false};
		Console()->Register("+prevweapon", "", CFGFLAG_CLIENT, ConKeyInputNextPrevWeapon, &s_Set, "Switch to previous weapon");
	}

	Console()->Register("tp_to_cursor", "", CFGFLAG_CLIENT, ConTpToCursor, this, "Practice: teleport yourself to your cursor");
	Console()->Register("tp_dummy_to_cursor", "", CFGFLAG_CLIENT, ConTpDummyToCursor, this, "Practice: teleport the other tee to your cursor");
}

void CControls::ConTpToCursor(IConsole::IResult *pResult, void *pUserData)
{
	CControls *pSelf = (CControls *)pUserData;
	if(pSelf->Client()->State() != IClient::STATE_ONLINE)
		return;

	pSelf->SendPracticeTeleportToCursor(g_Config.m_ClDummy ? IClient::CONN_DUMMY : IClient::CONN_MAIN);
}

void CControls::ConTpDummyToCursor(IConsole::IResult *pResult, void *pUserData)
{
	CControls *pSelf = (CControls *)pUserData;
	if(pSelf->Client()->State() != IClient::STATE_ONLINE)
		return;

	if(!pSelf->Client()->DummyConnected())
	{
		pSelf->GameClient()->Echo(Localize("Dummy is not connected"));
		return;
	}

	// Send on the inactive connection; the server only teleports the sender.
	pSelf->SendPracticeTeleportToCursor(g_Config.m_ClDummy ? IClient::CONN_MAIN : IClient::CONN_DUMMY);
}

vec2 CControls::CursorWorldPos() const
{
	const vec2 Center = GameClient()->m_Camera.m_Center;
	const vec2 TargetPos = m_aTargetPos[g_Config.m_ClDummy];
	return Center + (TargetPos - Center) * GameClient()->m_Camera.m_Zoom;
}

void CControls::SendPracticeTeleportToCursor(int Conn)
{
	const vec2 CursorPos = CursorWorldPos();
	CNetMsg_Cl_PracticeTeleport Msg;
	Msg.m_X = round_to_int(CursorPos.x);
	Msg.m_Y = round_to_int(CursorPos.y);
	Client()->SendPackMsg(Conn, &Msg, MSGFLAG_VITAL);
}

void CControls::OnMessage(int Msg, void *pRawMsg)
{
	if(Msg == NETMSGTYPE_SV_WEAPONPICKUP)
	{
		CNetMsg_Sv_WeaponPickup *pMsg = (CNetMsg_Sv_WeaponPickup *)pRawMsg;
		if(g_Config.m_ClAutoswitchWeapons)
		{
			if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
				GameClient()->m_NullCombat.ManualWeapon(Client()->PredGameTick(g_Config.m_ClDummy));
			m_ShotBackup = {};
			GameClient()->m_RocketSave.CancelWeaponRestore();
			m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = pMsg->m_Weapon + 1;
		}
		// We don't really know ammo count, until we'll switch to that weapon, but any non-zero count will suffice here
		m_aAmmoCount[std::max(0, pMsg->m_Weapon % NUM_WEAPONS)] = 10;
	}
}

void CControls::ReleaseDummyButtons(int Slot, bool Swapping)
{
	auto &Dummy = GameClient()->m_DummyInput;
	auto &Mirror = m_aInputData[Slot];
	auto &Held = m_DummyButtons;
	const bool Playing = !Swapping && (m_aInputData[!Slot].m_PlayerFlags & PLAYERFLAG_PLAYING);
	const bool Control = !Swapping && g_Config.m_ClDummyControl;
	const bool Copy = !Swapping && g_Config.m_ClDummyCopyMoves && !Control;
	const bool Fly = !Swapping && g_Config.m_KrxDummyFly;
	auto Expired = [&](EDummySource Source, bool ControlHeld) {
		return (Source == EDummySource::COPY && !Copy) ||
			(Source == EDummySource::CONTROL && !(Control && ControlHeld)) ||
			(Source == EDummySource::FLY && !Fly);
	};
	// Control and Fly compute the final button level on playing ticks.
	// Let them take over a hold without a synthetic release/press pair.
	if(Expired(Held.m_FireSource, g_Config.m_ClDummyFire) && !(Playing && (Control || Fly)))
	{
		if(Dummy.m_Fire == Held.m_Fire)
			Mirror.m_Fire = Dummy.m_Fire = (Dummy.m_Fire + 1) & INPUT_STATE_MASK;
		Held.m_Fire = -1;
		Held.m_FireSource = EDummySource::NONE;
	}
	if(Expired(Held.m_Hook, g_Config.m_ClDummyHook))
	{
		Mirror.m_Hook = Dummy.m_Hook = 0;
		Held.m_Hook = EDummySource::NONE;
	}
	if(Expired(Held.m_Jump, g_Config.m_ClDummyJump))
	{
		Mirror.m_Jump = Dummy.m_Jump = 0;
		Held.m_Jump = EDummySource::NONE;
	}
}

int CControls::SnapInput(int *pData)
{
	GameClient()->m_NullCombat.BeginInputPacket();
	if(OpenKrx::KrxProfileActive() && !g_Config.m_KrxLoadReplay)
		GameClient()->m_Tas.BeforeLiveInput();
	const int Slot = g_Config.m_ClDummy;
	auto &Jump = m_aManualJump[Slot];
	m_PhysicalJump = Jump.m_Held;
	int ReturnWeapon = 0;
	const bool Standalone = OpenKrx::KrxProfileActive() && !OpenKrx::NrxProfileActive();
	const auto Backup = m_ShotBackup;
	m_ShotBackup = {};
	bool AutomaticShot = false;
	CScopedInputRestore InputRestore;
	m_aFastAutoHook[g_Config.m_ClDummy] = false;
	bool NullFakeAimSend = false;
	const bool NrxFlySelected = OpenKrx::NrxFlySelected();
	const bool NrxFlyActive = NrxFlySelected && GameClient()->NrxNullFlyActive();
	if(m_NrxFlyWasSelected != NrxFlySelected || m_NrxFlyWasActive != NrxFlyActive)
	{
		// NRX flight bypasses JetRide and Rescue. Finish only their own
		// pending presses before the flight controller takes over.
		if(NrxFlyActive && !g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay)
		{
			auto &Input = m_aInputData[Slot];
			GameClient()->m_MediumBots.ReleaseJetFire(Input, m_aPhysicalFire[Slot]);
			GameClient()->m_RescueBots.ReleaseOwnedInput(Input, GameClient()->m_aLocalIds[Slot], Slot, m_aPhysicalFire[Slot], m_aPhysicalHook[Slot]);
		}
		m_NrxFlyWasSelected = NrxFlySelected;
		m_NrxFlyWasActive = NrxFlyActive;
		GameClient()->m_Avoid.OnReset();
		GameClient()->m_ClassicAvoid.OnReset();
		GameClient()->m_PilotBot.OnReset();
		m_aKrxInput[0] = m_aKrxInput[1] = {};
		Jump.m_Suppressed = false;
		m_aInputData[Slot].m_Hook = m_aPhysicalHook[Slot];
		m_aInputData[Slot].m_Jump = Jump.m_Held && !Jump.m_Consumed;
	}
	if(OpenKrx::KrxProfileActive())
	{
		GameClient()->m_KrxMiscPreTas.BeforeSnapInput();
		GameClient()->m_KrxMisc.AutoTeam(GameClient());
	}
	// FNG servers may signal a frozen tee by weapon rather than a timer.
	// This pass precedes playback and uses the snapshot world, not the TAS world.
	if(OpenKrx::KrxProfileActive() && OpenKrx::IsKrxFng(GameClient()))
	{
		for(int Id = 0; Id < MAX_CLIENTS; ++Id)
		{
			auto *pCharacter = GameClient()->m_GameWorld.GetCharacterById(Id);
			if(!pCharacter || pCharacter->m_FreezeTime > 0)
				continue;

			if(GameClient()->m_Snap.m_aCharacters[Id].m_Cur.m_Weapon == WEAPON_NINJA)
				pCharacter->FreezeKrxFng();
			if(pCharacter->Core()->m_DeepFrozen)
				pCharacter->FreezeKrxFng();
			if(pCharacter->Core()->m_KrxFngFreezeEnd != 0)
				pCharacter->FreezeKrxFng();
		}
	}
	// Playback bypasses live helpers, but not the pre-flags callbacks.
	if(OpenKrx::KrxProfileActive() && g_Config.m_KrxLoadReplay)
	{
		if(GameClient()->m_Tas.ProcessInput())
		{
			const auto NetworkInput = GameClient()->m_Tas.NetworkInput();
			mem_copy(pData, &NetworkInput, sizeof(NetworkInput));
			return sizeof(NetworkInput);
		}
		auto &Input = m_aInputData[g_Config.m_ClDummy];
		if(!Input.m_TargetX && !Input.m_TargetY)
			Input.m_TargetX = 1;
		m_aLastData[g_Config.m_ClDummy] = Input;
		m_LastMenuSendTime = time_get();
		mem_copy(pData, &Input, sizeof(Input));
		return sizeof(Input);
	}
	int &PlayerFlags = m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;
	if(OpenKrx::NullProfileActive() && ((GameClient()->m_Chat.IsActive() && g_Config.m_NullHideChatBubble) ||
		(GameClient()->m_Menus.IsActive() && g_Config.m_NullPlayInMenu)))
		PlayerFlags = PLAYERFLAG_PLAYING;
	else if(GameClient()->m_Chat.IsActive())
	{
		if(!g_Config.m_KrxHideBubble || OpenKrx::NullProfileActive())
			PlayerFlags = PLAYERFLAG_CHATTING;
		else if(OpenKrx::NrxProfileActive())
			PlayerFlags &= PLAYERFLAG_PLAYING | PLAYERFLAG_IN_MENU | PLAYERFLAG_CHATTING;
	}
	else if(GameClient()->m_Menus.IsActive())
		PlayerFlags = PLAYERFLAG_IN_MENU;
	else
		PlayerFlags = PLAYERFLAG_PLAYING;

	if(GameClient()->m_Scoreboard.IsActive())
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_SCOREBOARD;

	if(Client()->ServerCapAnyPlayerFlag() && GameClient()->m_Controls.m_aShowHookColl[g_Config.m_ClDummy])
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_AIM;

	if(Client()->ServerCapAnyPlayerFlag() && GameClient()->m_Camera.CamType() == CCamera::CAMTYPE_SPEC)
		m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_SPEC_CAM;

	if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
	{
		switch(m_aMouseInputType[g_Config.m_ClDummy])
		{
		case CControls::EMouseInputType::AUTOMATED:
			m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE;
			break;
		case CControls::EMouseInputType::ABSOLUTE:
			m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_ABSOLUTE | PLAYERFLAG_INPUT_MANUAL;
			break;
		case CControls::EMouseInputType::RELATIVE:
			m_aInputData[g_Config.m_ClDummy].m_PlayerFlags |= PLAYERFLAG_INPUT_MANUAL;
			break;
		}
	}


	// TAS owns the whole packet during replay and sends neutral input while editing.
	if(OpenKrx::NullProfileActive() && !GameClient()->m_Snap.m_SpecInfo.m_Active &&
		GameClient()->m_NullTas.Active() && (GameClient()->m_NullTas.Replaying() || GameClient()->m_NullTas.Editing()))
	{
		auto &Input = m_aInputData[Slot];
		auto Packet = Input;
		Packet.m_Direction = (m_aInputDirectionRight[Slot] != 0) - (m_aInputDirectionLeft[Slot] != 0);
		Packet.m_TargetX = (int)m_aMousePos[Slot].x;
		Packet.m_TargetY = (int)m_aMousePos[Slot].y;
		GameClient()->m_NullTas.OverrideInput(&Packet, Slot);
		if(!Packet.m_TargetX && !Packet.m_TargetY)
			Packet.m_TargetX = 1;
		Input.m_Fire = Packet.m_Fire;
		Input.m_NextWeapon = Packet.m_NextWeapon;
		Input.m_PrevWeapon = Packet.m_PrevWeapon;
		if(g_Config.m_ClDummyCopyMoves)
		{
			auto &Dummy = GameClient()->m_DummyInput;
			Dummy.m_Direction = Packet.m_Direction;
			Dummy.m_Jump = Packet.m_Jump;
			Dummy.m_Hook = Packet.m_Hook;
			Dummy.m_PlayerFlags = Packet.m_PlayerFlags;
			Dummy.m_TargetX = Packet.m_TargetX;
			Dummy.m_TargetY = Packet.m_TargetY;
			Dummy.m_WantedWeapon = Packet.m_WantedWeapon;
			CopyInputCounters(Dummy, Packet, m_aLastData[Slot], !g_Config.m_ClDummyControl);
		}
		m_aLastData[Slot] = Packet;
		m_LastMenuSendTime = time_get();
		mem_copy(pData, &Packet, sizeof(Packet));
		return sizeof(Packet);
	}

	bool Send = m_aLastData[g_Config.m_ClDummy].m_PlayerFlags != PlayerFlags;
	m_aLastData[g_Config.m_ClDummy].m_PlayerFlags = PlayerFlags;

	auto &Dummy = GameClient()->m_DummyInput;
	if(Standalone)
		ReleaseDummyButtons(!Slot, false);
	auto &Held = m_DummyButtons;
	auto &CopiedFire = Held.m_Fire;

	// we freeze the input if chat or menu is activated
	if(!(m_aInputData[g_Config.m_ClDummy].m_PlayerFlags & PLAYERFLAG_PLAYING))
	{
		// Releases may be consumed by menu/chat. Never carry a manual-jump
		// rescue request across such an input reset.
		m_PhysicalJump = 0;
		m_aManualJump[g_Config.m_ClDummy] = {};
		const auto Previous = m_aLastData[Slot];
		if(!GameClient()->m_GameInfo.m_BugDDRaceInput)
			ResetInput(Slot);

		// In DDRace a release can arrive after the initial menu packet.
		// Send it immediately, before the next heartbeat overwrites history.
		const auto &Current = m_aInputData[Slot];
		Send = Send || Current.m_Fire != Previous.m_Fire || Current.m_Hook != Previous.m_Hook ||
			Current.m_Jump != Previous.m_Jump || Current.m_Direction != Previous.m_Direction;
		if(g_Config.m_ClDummyCopyMoves && !g_Config.m_ClDummyControl)
		{
			if(!(Current.m_Fire & 1) && (Dummy.m_Fire & 1) && (!Standalone || (Held.m_FireSource == EDummySource::COPY && Dummy.m_Fire == CopiedFire)))
			{
				Dummy.m_Fire = (Dummy.m_Fire + 1) & INPUT_STATE_MASK;
				m_aInputData[!Slot].m_Fire = Dummy.m_Fire;
				CopiedFire = -1;
			}
			if((!Standalone || Held.m_Hook == EDummySource::COPY) && !Current.m_Hook)
				m_aInputData[!Slot].m_Hook = Dummy.m_Hook = 0;
			if((!Standalone || Held.m_Jump == EDummySource::COPY) && !Current.m_Jump)
				m_aInputData[!Slot].m_Jump = Dummy.m_Jump = 0;
		}

		// set the target anyway though so that we can keep seeing our surroundings,
		// even if chat or menu are activated
		m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)m_aMousePos[g_Config.m_ClDummy].x;
		m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)m_aMousePos[g_Config.m_ClDummy].y;

		// send once a second just to be sure
		Send = Send || time_get() > m_LastMenuSendTime + time_freq();
	}
	else
	{
		m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)m_aMousePos[g_Config.m_ClDummy].x;
		m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)m_aMousePos[g_Config.m_ClDummy].y;

		if(g_Config.m_ClSubTickAiming && m_aMousePosOnAction[g_Config.m_ClDummy] != vec2(0.0f, 0.0f))
		{
			m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)m_aMousePosOnAction[g_Config.m_ClDummy].x;
			m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)m_aMousePosOnAction[g_Config.m_ClDummy].y;
			m_aMousePosOnAction[g_Config.m_ClDummy] = vec2(0.0f, 0.0f);
		}

		if(!m_aInputData[g_Config.m_ClDummy].m_TargetX && !m_aInputData[g_Config.m_ClDummy].m_TargetY)
		{
			m_aInputData[g_Config.m_ClDummy].m_TargetX = 1;
			m_aMousePos[g_Config.m_ClDummy].x = 1;
		}

		// set direction
		m_aInputData[g_Config.m_ClDummy].m_Direction = 0;
		if(m_aInputDirectionLeft[g_Config.m_ClDummy] && !m_aInputDirectionRight[g_Config.m_ClDummy])
			m_aInputData[g_Config.m_ClDummy].m_Direction = -1;
		if(!m_aInputDirectionLeft[g_Config.m_ClDummy] && m_aInputDirectionRight[g_Config.m_ClDummy])
			m_aInputData[g_Config.m_ClDummy].m_Direction = 1;

		const bool DummyFly = Standalone && g_Config.m_KrxDummyFly;
		// dummy copy moves
		if(g_Config.m_ClDummyCopyMoves)
		{
			CNetObj_PlayerInput *pDummyInput = &GameClient()->m_DummyInput;

			// KRX copies even while following a spectator target.
			if((OpenKrx::KrxProfileActive() && !OpenKrx::NrxProfileActive()) || !GameClient()->m_Snap.m_SpecInfo.m_Active || GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
			{
				pDummyInput->m_Direction = m_aInputData[g_Config.m_ClDummy].m_Direction;
				pDummyInput->m_Hook = m_aInputData[g_Config.m_ClDummy].m_Hook;
				pDummyInput->m_Jump = m_aInputData[g_Config.m_ClDummy].m_Jump;
				pDummyInput->m_PlayerFlags = m_aInputData[g_Config.m_ClDummy].m_PlayerFlags;
				pDummyInput->m_TargetX = m_aInputData[g_Config.m_ClDummy].m_TargetX;
				pDummyInput->m_TargetY = m_aInputData[g_Config.m_ClDummy].m_TargetY;
				pDummyInput->m_WantedWeapon = m_aInputData[g_Config.m_ClDummy].m_WantedWeapon;

				const auto &Current = m_aInputData[g_Config.m_ClDummy];
				const auto &Previous = m_aLastData[g_Config.m_ClDummy];
				const bool CopyFire = !g_Config.m_ClDummyControl;
				const bool SyncDummyFire = CopyFire && (OpenKrx::NullProfileActive() || (OpenKrx::NrxProfileActive() && !g_Config.m_KrxRecordReplay));
				CopyInputCounters(*pDummyInput, Current, Previous, CopyFire && !SyncDummyFire && !Standalone);
				if(Standalone && CopyFire && !DummyFly)
				{
					// The two connections can have different parity when copying
					// starts mid-press. A release must never turn into a shot.
					const int Fire = m_aInputData[Slot].m_Fire;
					const auto Edges = CountInput(m_aLastData[Slot].m_Fire, Fire);
					if(Edges.m_Presses || Edges.m_Releases)
					{
						const int Released = (static_cast<unsigned>(Dummy.m_Fire) + (Dummy.m_Fire & 1)) & INPUT_STATE_MASK;
						Dummy.m_Fire = (Released + 2 * Edges.m_Presses - (Fire & 1)) & INPUT_STATE_MASK;
						CopiedFire = (Dummy.m_Fire & 1) ? Dummy.m_Fire : -1;
					}
				}
				if(SyncDummyFire)
				{
					unsigned Fire = GameClient()->m_LastDummyPacket.m_Fire;
					const unsigned PreviousFire = Previous.m_Fire;
					unsigned Delta = (static_cast<unsigned>(Current.m_Fire) - PreviousFire) & INPUT_STATE_MASK;
					if(!GameClient()->m_NrxDummyWasManual || !(PreviousFire & 1U))
						Fire += Fire & 1U;
					// The dummy already released Fire. Skip the matching release, keeping later presses.
					if(Delta && (PreviousFire & ~Fire & 1U))
						--Delta;
					pDummyInput->m_Fire = (Fire + Delta) & INPUT_STATE_MASK;
				}
			}

			m_aInputData[!g_Config.m_ClDummy] = *pDummyInput;
		}

		if(g_Config.m_ClDummyControl)
		{
			CNetObj_PlayerInput *pDummyInput = &GameClient()->m_DummyInput;
			pDummyInput->m_Jump = g_Config.m_ClDummyJump;

			if(!DummyFly && (pDummyInput->m_Fire & 1) != g_Config.m_ClDummyFire)
				pDummyInput->m_Fire = (static_cast<unsigned>(pDummyInput->m_Fire) + 1U) & INPUT_STATE_MASK;
			pDummyInput->m_Hook = g_Config.m_ClDummyHook;
			if(!Standalone)
				m_aInputData[!Slot] = *pDummyInput;
		}

		if(!Standalone && g_Config.m_DbgStress)
		{
			float t = Client()->LocalTime();
			mem_zero(&m_aInputData[g_Config.m_ClDummy], sizeof(m_aInputData[0]));

			m_aInputData[g_Config.m_ClDummy].m_Direction = ((int)t / 2) & 1;
			m_aInputData[g_Config.m_ClDummy].m_Jump = ((int)t);
			m_aInputData[g_Config.m_ClDummy].m_Fire = ((int)(t * 10));
			m_aInputData[g_Config.m_ClDummy].m_Hook = ((int)(t * 2)) & 1;
			m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = ((int)t) % NUM_WEAPONS;
			m_aInputData[g_Config.m_ClDummy].m_TargetX = (int)(std::sin(t * 3) * 100.0f);
			m_aInputData[g_Config.m_ClDummy].m_TargetY = (int)(std::cos(t * 3) * 100.0f);
		}

		if(OpenKrx::KrxProfileActive())
		{
			// KRX's overridden SnapInput (0x14023e670) runs Avoid after preparing
			// this tick's direction/aim and dummy controls, before comparing with
			// the last sent input. Running it earlier loses direction and aim;
			// running it after SnapInput can skip a necessary rescue packet.
			const int KrxSlot = g_Config.m_ClDummy;
			const int KrxClientId = GameClient()->m_aLocalIds[KrxSlot];
			auto &KrxInput = m_aInputData[KrxSlot];
			const auto ManualInput = KrxInput;
			// A click can start and end between packets, leaving an even Fire counter.
			const bool ManualPress = CountInput(m_aLastData[KrxSlot].m_Fire, ManualInput.m_Fire).m_Presses > 0;
			const bool Nrx = OpenKrx::NrxProfileActive();
			const bool Fly = NrxFlyActive;
			CNetObj_PlayerInput AfterAvoid{};
			if(Nrx)
				GameClient()->m_NullCombat.ClearNrxMotion();
			bool RehookStarted = false;
			auto &aTuning = GameClient()->m_aTuning;
			if(aTuning[0].m_LaserReach < 2.0f || aTuning[1].m_LaserReach < 2.0f)
			{
				aTuning[0].m_LaserReach = 800.0f;
				aTuning[1].m_LaserReach = 800.0f;
			}
			OpenKrx::ConfigureKrxWeaponPrediction(GameClient(), GameClient()->m_GameWorld, KrxClientId);
			OpenKrx::ConfigureKrxWeaponPrediction(GameClient(), GameClient()->m_PredictedWorld, KrxClientId);
			const auto *pRehookCharacter = GameClient()->KrxGameWorld().GetCharacterById(KrxClientId);
			const CCharacterCore *pKrxCore = pRehookCharacter ? pRehookCharacter->Core() : nullptr;
			GameClient()->m_PreTasVisuals.PredictTrajectory();
			if(Fly)
			{
				GameClient()->m_KrxMisc.BeforeAvoid(GameClient());
				InputRestore.Capture(KrxInput);
				if(GameClient()->m_FlyMode.HandsOffActive())
					GameClient()->m_FlyMode.ApplyHandsOff(&KrxInput);
				else
					GameClient()->m_FlyMode.OverrideInput(&KrxInput, KrxSlot);
				GameClient()->m_NullAimbot.ClearTarget();
			}
			else
			{
				m_aKrxInput[0].ApplyMoonwalk(m_aInputData[KrxSlot], m_aLastData[KrxSlot],
					m_aInputDirectionLeft[KrxSlot] != 0, m_aInputDirectionRight[KrxSlot] != 0, g_Config.m_KrxMoonwalk);
				GameClient()->m_KrxMovementPreTas.GhostMove(m_aInputData[KrxSlot]);
				// A queued return clears WantedWeapon before the server switches away from the grenade.
				const bool ReturningGrenade = g_Config.m_RocketRestoreWeapon && g_Config.m_KrxGrenadeSaver &&
					m_aInputData[KrxSlot].m_WantedWeapon == 0 && pRehookCharacter && pRehookCharacter->GetActiveWeapon() == WEAPON_GRENADE &&
					GameClient()->m_RocketSave.IsReturningWeapon(KrxClientId, KrxSlot);
				// AutoFire must not advance Rocket's synthetic press before its release pass.
				// Relative switching leaves WantedWeapon zero even when restore is disabled.
				const int Fire = m_aInputData[KrxSlot].m_Fire;
				const bool SyntheticPulse = !m_aPhysicalFire[KrxSlot] &&
					(GameClient()->m_MediumBots.OwnsJetFire(Fire) ||
						GameClient()->m_RocketSave.OwnsPendingFire(Fire, KrxClientId, KrxSlot) ||
						GameClient()->m_Aimbot.OwnsPendingFire(Fire, KrxClientId, KrxSlot) ||
						GameClient()->m_RescueBots.OwnsPendingFire(Fire, KrxClientId, KrxSlot));
				m_aKrxInput[0].ApplyAutoFire(m_aInputData[KrxSlot], g_Config.m_KrxAutoFire && !ReturningGrenade && !SyntheticPulse && (!Nrx || m_aPhysicalFire[KrxSlot]));
				if(Nrx && (!g_Config.m_KrxAutoRehook || !pRehookCharacter))
					m_aKrxInput[KrxSlot].m_RehookPending = false;
				const bool RehookPending = m_aKrxInput[KrxSlot].m_RehookPending;
				m_aKrxInput[KrxSlot].ApplyAutoRehook(m_aInputData[KrxSlot],
					pKrxCore ? pKrxCore->HookedPlayer() : -1, pKrxCore ? pKrxCore->m_HookTick : 0,
					g_Config.m_KrxAutoRehook, pRehookCharacter != nullptr);
				RehookStarted = RehookPending && !m_aKrxInput[KrxSlot].m_RehookPending;
				GameClient()->m_KrxMisc.BeforeAvoid(GameClient());
				auto &Spam = m_aKrxInput[KrxSlot];
				const bool RestoreHook = !g_Config.m_KrxHookSpam && Spam.m_HookSpamCounter >= 0 && m_aPhysicalHook[KrxSlot];
				Spam.ApplyHookSpam(m_aInputData[KrxSlot], g_Config.m_KrxHookSpam);
				if(RestoreHook)
					m_aInputData[KrxSlot].m_Hook = 1;
				m_aInputData[KrxSlot] = GameClient()->m_MediumBots.HookRide(GameClient(), m_aInputData[KrxSlot]);
				m_aInputData[KrxSlot] = GameClient()->m_MediumBots.HookNearest(GameClient(), m_aInputData[KrxSlot]);
				GameClient()->m_KrxMiscPreTas.RunVoting();
				// AutoDrag uses current settings and the current Avoid snapshot.
				auto AimbotSettings = CurrentKrxAimbotSettings();
				GameClient()->m_Aimbot.SetSettings(AimbotSettings);
				if(Nrx ? GameClient()->NrxPairFlyOwnsDummy() : DummyFly)
					GameClient()->m_RescueBots.AdjustDummyFly(GameClient());
				if(Standalone)
				{
					const auto Buttons = g_Config.m_ClDummyControl ? EDummySource::CONTROL :
						g_Config.m_ClDummyCopyMoves ? EDummySource::COPY : EDummySource::NONE;
					const auto FlyButtons = DummyFly ? EDummySource::FLY : Buttons;
					if(FlyButtons != EDummySource::COPY)
						Held.m_Fire = FlyButtons != EDummySource::NONE && (Dummy.m_Fire & 1) ? Dummy.m_Fire : -1;
					Held.m_FireSource = Held.m_Fire >= 0 ? FlyButtons : EDummySource::NONE;
					Held.m_Hook = Dummy.m_Hook ? FlyButtons : EDummySource::NONE;
					Held.m_Jump = Dummy.m_Jump ? Buttons : EDummySource::NONE;
				}
				m_aInputData[KrxSlot] = GameClient()->m_RescueBots.AdjustAutoShotgun(GameClient(), m_aInputData[KrxSlot], KrxClientId);
				m_aInputData[KrxSlot] = GameClient()->m_MediumBots.JetRide(GameClient(), m_aInputData[KrxSlot]);
				m_aInputData[KrxSlot] = GameClient()->m_RescueBots.AdjustAutoAled(GameClient(), m_aInputData[KrxSlot], KrxClientId);
				GameClient()->m_KrxAutoEdgeNew.AutoEdge(m_aInputData[KrxSlot]);
				GameClient()->m_MediumVisuals.UpdateIdentity();
				GameClient()->m_KrxMiscPreTas.BeforeInput();
				bool KrxGrounded = false;
				if(g_Config.m_KrxQuickStop && g_Config.m_KrxQuickStopGrounded && KrxClientId >= 0 && KrxClientId < MAX_CLIENTS)
				{
					const vec2 Pos = GameClient()->m_aClients[KrxClientId].m_Predicted.m_Pos;
					KrxGrounded = Collision()->CheckPoint(round_to_int(Pos.x + 14.0f), round_to_int(Pos.y + 19.0f)) ||
						      Collision()->CheckPoint(round_to_int(Pos.x - 14.0f), round_to_int(Pos.y + 19.0f)) ||
						      (Collision()->GetMoveRestrictions(Pos + vec2(0, 18.0f), 0.0f) & CANTMOVE_DOWN);
				}
				const bool KrxCanBrake = g_Config.m_KrxQuickStop && pRehookCharacter && Client()->State() == IClient::STATE_ONLINE &&
							 (m_aInputData[KrxSlot].m_PlayerFlags & PLAYERFLAG_PLAYING) && !OpenKrx::IsAvoidSpectator(GameClient(), KrxClientId) &&
							 !OpenKrx::IsKrxCharacterFrozen(GameClient(), KrxClientId);
				OpenKrx::CQuickStop QuickStop{GameClient()->m_PredictedChar.m_Vel.x, KrxCanBrake && (!g_Config.m_KrxQuickStopGrounded || KrxGrounded)};
				const auto BeforeCombat = KrxInput;
				const bool BrakeFromIdle = QuickStop.m_Pending && BeforeCombat.m_Direction == 0;
				const bool Pvp = Nrx && (g_Config.m_NullJuke || g_Config.m_NullHookFlicker ||
					g_Config.m_NullAnchorHook || GameClient()->m_GodMode.NrxDefenseEnabled()) &&
					!GameClient()->m_Tas.Active() && !g_Config.m_KrxLoadReplay && !g_Config.m_KrxRecordReplay &&
					!GameClient()->m_Menus.IsActive() && OpenKrx::AvoidGate(GameClient(), KrxClientId, KrxInput) == OpenKrx::EAvoidGate::Pass;
				bool CombatChanged = false;
				if(Pvp)
				{
					auto Candidate = KrxInput;
					// Preserve the manual up edge through the next prediction update.
					// Blatant still gets the released input and may rescue independently.
					const int Released = m_aNrxReleaseTick[KrxSlot];
					const int Age = Client()->PredGameTick(KrxSlot) - Released;
					const bool Releasing = Released > 0 && Age >= 0 && Age <= 2;
					if(Releasing)
					{
						GameClient()->m_GodMode.ReleaseNrxHook();
					}
					GameClient()->m_NullCombat.PrepareNrx(Candidate, RehookStarted || GameClient()->m_Avoid.Diagnostic().m_OwnedHookAfter, Releasing, ManualPress || (ManualInput.m_Fire & 1));
					if(Candidate.m_Direction != KrxInput.m_Direction || Candidate.m_Jump != KrxInput.m_Jump || !SharesAim(Candidate, KrxInput))
					{
						InputRestore.CaptureIfEmpty(KrxInput);
						CombatChanged = true;
						KrxInput = Candidate;
					}
				}
				const auto Proposed = KrxInput;
				KrxInput = GameClient()->m_Avoid.AdjustInput(GameClient(), KrxInput, KrxClientId,
					m_aMousePos[KrxSlot], m_aPhysicalHook[KrxSlot] != 0, QuickStop, CombatChanged ? &BeforeCombat : nullptr);
				AfterAvoid = KrxInput;
				const auto TraceAvoid = KrxInput;
				if(Pvp && (Proposed.m_Direction != KrxInput.m_Direction || Proposed.m_Hook != KrxInput.m_Hook ||
					Proposed.m_Jump != KrxInput.m_Jump || !SharesAim(Proposed, KrxInput)))
					GameClient()->m_NullCombat.ClearNrxMotion();
				if(OpenKrx::KrxAvoidAgentsActive())
				{
					KrxInput = GameClient()->m_PilotBot.AdjustInput(GameClient(), KrxInput, KrxClientId);
					KrxInput = GameClient()->m_ClassicAvoid.AdjustInput(GameClient(), KrxInput, KrxClientId);
				}
				if(Jump.m_Held && BeforeCombat.m_Jump && !KrxInput.m_Jump)
					Jump.m_Suppressed = true;
				GameClient()->m_Fent.Update();
				// The coordinator runs Avoid before the main aimbot. AutoDrag above
				// has already selected and checked its own Avoid snapshot.
				// Preserve that order before fake aim and the later Rocket Save pass.
				if(!Nrx)
				{
					const auto AimDecision = GameClient()->m_Aimbot.AdjustInput(GameClient(), KrxInput, KrxClientId, m_aMousePos[KrxSlot], AimbotSettings);
					KrxInput = AimDecision.m_Input;
					if(AimDecision.m_ChangeVisibleAim)
						m_aMousePos[KrxSlot] = AimDecision.m_VisibleAim;
					KrxInput = GameClient()->m_MediumBots.FakeAim(GameClient(), KrxInput);
				}
				GameClient()->m_KrxMisc.AfterAvoid(GameClient());
				m_aInputData[KrxSlot] = GameClient()->m_MediumBots.AutoJumpSave(GameClient(), m_aInputData[KrxSlot]);
				m_aInputData[KrxSlot] = GameClient()->m_MediumBots.Balance(GameClient(), m_aInputData[KrxSlot]);
				// Do not turn the planner's retained brake into a held walk key.
				// A changed direction (including a deliberate coast) stays with the planner.
				const bool RetainedBrake = BrakeFromIdle && !QuickStop.m_Pending &&
					TraceAvoid.m_Direction == m_aInputData[KrxSlot].m_Direction &&
					((QuickStop.m_VelocityX > 1.0f && TraceAvoid.m_Direction == -1) ||
						(QuickStop.m_VelocityX < -1.0f && TraceAvoid.m_Direction == 1));
				if(g_Config.m_KrxPixelWalk && RetainedBrake)
					m_aKrxInput[0].m_PixelWalkLatch = false;
				else
					m_aKrxInput[0].ApplyLate(m_aInputData[KrxSlot], g_Config.m_KrxPixelWalk, QuickStop);

				m_aInputData[KrxSlot] = GameClient()->m_RescueBots.AdjustAutoUnfreeze(GameClient(), m_aInputData[KrxSlot], KrxClientId);
			}
			// A later balance or edge correction invalidates a helper forecast.
			if(Nrx && !Fly && (KrxInput.m_Direction != AfterAvoid.m_Direction ||
				KrxInput.m_Hook != AfterAvoid.m_Hook || KrxInput.m_Jump != AfterAvoid.m_Jump))
				GameClient()->m_NullCombat.ClearNrxMotion();
			const auto BeforeRocket = KrxInput;

			// KRX's pipeline evaluates the grenade saver after Avoid and before
			// packet change detection, so a rescue shot cannot be dropped.
			bool RocketBusy = false;
			m_aInputData[g_Config.m_ClDummy] = GameClient()->m_RocketSave.AdjustInput(
				GameClient(), m_aInputData[g_Config.m_ClDummy], GameClient()->m_aLocalIds[g_Config.m_ClDummy], Jump.m_Held && Jump.m_Suppressed && !Jump.m_Consumed, &RocketBusy, &ReturnWeapon);
			if(ReturnWeapon && !GameClient()->m_Tas.Active())
				KrxInput.m_WantedWeapon = 0;
			AutomaticShot = Nrx && RocketBusy && CountInput(BeforeRocket.m_Fire, KrxInput.m_Fire).m_Presses;
			// A shot-first rescue only withholds Hook for this packet. A key
			// release before the next tick must still cancel the launch.
			if(Nrx && RocketBusy && BeforeRocket.m_Hook && !KrxInput.m_Hook && m_aPhysicalHook[KrxSlot])
				InputRestore.RestoreHeldHook(KrxInput.m_Hook);
			if(Nrx && !Fly && !GameClient()->m_Tas.Active() && !g_Config.m_KrxRecordReplay && !g_Config.m_KrxLoadReplay)
			{
				const bool PlannerHook = GameClient()->m_Avoid.Diagnostic().m_OwnedHookAfter;
				// Launch needs the cursor. A flying or attached hook already has
				// its own trajectory, so a shot can use the cursor without releasing it.
				const auto *pPredicted = GameClient()->KrxPredictedWorld().GetCharacterById(KrxClientId);
				const int HookState = pPredicted ? pPredicted->Core()->m_HookState : HOOK_IDLE;
				const bool Established = KrxInput.m_Hook && m_aLastData[KrxSlot].m_Hook &&
					(HookState == HOOK_GRABBED || HookState == HOOK_FLYING);
				const bool Launch = KrxInput.m_Hook && !Established;
				// Auto Rehook supplies a button press, leaving its aim to NRX.
				const int ExpectedHook = RehookStarted ? 1 : ManualInput.m_Hook;
				const bool Reserved = ReturnWeapon != 0 || (RocketBusy && Launch) || PlannerHook || ManualInput.m_TargetX != BeforeRocket.m_TargetX ||
					ManualInput.m_TargetY != BeforeRocket.m_TargetY || ExpectedHook != BeforeRocket.m_Hook ||
					ManualInput.m_WantedWeapon != BeforeRocket.m_WantedWeapon || !SharesAim(BeforeRocket, KrxInput) ||
					GameClient()->m_RocketSave.OwnsPendingFire(KrxInput.m_Fire, KrxClientId, KrxSlot);
				const bool FireReserved = ManualInput.m_Fire != BeforeRocket.m_Fire || ManualPress;
				const bool RocketReturning = GameClient()->m_RocketSave.HasPendingWeaponRestore();
				const bool CanBoost = g_Config.m_NullGrenadeBoost != 0 && !RocketBusy && !RocketReturning &&
					!FireReserved && ManualInput.m_WantedWeapon == KrxInput.m_WantedWeapon &&
					SharesAim(BeforeRocket, KrxInput) && !GameClient()->m_RocketSave.OwnsPendingFire(KrxInput.m_Fire, KrxClientId, KrxSlot);
				bool DeferredFakeAim = false;
				auto Aimed = KrxInput;
				GameClient()->m_NullAimbot.OverrideInput(&Aimed, KrxSlot, Reserved);
				if(!SharesAim(KrxInput, Aimed) && GameClient()->NrxAimPreservesSafety(KrxInput, Aimed, KrxSlot))
				{
					InputRestore.CaptureIfEmpty(KrxInput);
					KrxInput = Aimed;
				}
				else
				{
					if(!SharesAim(KrxInput, Aimed))
						GameClient()->m_NullAimbot.ClearTarget();
					DeferredFakeAim = !Reserved && CanBoost;
					// A quick click can start and end within one packet. Its even
					// counter still fires a shot, so keep the real aim.
					if(!Reserved && !DeferredFakeAim && (!FireReserved || (KrxInput.m_Fire & 1)))
						KrxInput = GameClient()->m_MediumBots.FakeAim(GameClient(), KrxInput);
				}

				// A pending return only selects a weapon, so a hook correction can still own aim.
				auto &Combat = GameClient()->m_NullCombat;
				const bool FreeToReturn = Combat.BoostReturnPending(KrxSlot) && !RocketBusy && !RocketReturning && !FireReserved &&
					ManualInput.m_WantedWeapon == KrxInput.m_WantedWeapon && ManualInput.m_Fire == KrxInput.m_Fire &&
					!GameClient()->m_RocketSave.OwnsPendingFire(KrxInput.m_Fire, KrxClientId, KrxSlot);
				if((FreeToReturn || (CanBoost && !Launch && !RehookStarted &&
					(SharesAim(ManualInput, KrxInput) || (Established && HookState == HOOK_GRABBED)))) &&
					ManualInput.m_NextWeapon == KrxInput.m_NextWeapon && ManualInput.m_PrevWeapon == KrxInput.m_PrevWeapon)
				{
					auto Boosted = KrxInput;
					auto BoostHeld = ManualInput;
					if(Established)
					{
						BoostHeld.m_Hook = KrxInput.m_Hook;
						BoostHeld.m_TargetX = KrxInput.m_TargetX;
						BoostHeld.m_TargetY = KrxInput.m_TargetY;
					}
					if(Combat.ApplyGrenadeBoost(Boosted, BoostHeld, KrxSlot, false))
					{
						AutomaticShot = true;
						InputRestore.CaptureIfEmpty(KrxInput);
						InputRestore.PreserveWeapon();
						DeferredFakeAim = false;
						GameClient()->m_NullAimbot.ClearTarget();
					}
					// A return without a shot is a persistent selection.
					KrxInput = Boosted;
				}
				if(DeferredFakeAim)
					KrxInput = GameClient()->m_MediumBots.FakeAim(GameClient(), KrxInput);
			}
		}
		if(OpenKrx::NullProfileActive() && !GameClient()->m_Snap.m_SpecInfo.m_Active)
		{
			auto &Input = m_aInputData[g_Config.m_ClDummy];
			InputRestore.Capture(Input);
			bool Boosted = false;
			const int BeforeFire = Input.m_Fire;
			NullFakeAimSend = GameClient()->ApplyNullInput(Input, g_Config.m_ClDummy, Boosted);
			AutomaticShot = CountInput(BeforeFire, Input.m_Fire).m_Presses != 0;
			if(Boosted)
				InputRestore.PreserveWeapon();
		}
		// One real key press permits one jump. If Avoid later releases Jump,
		// holding the key must not create another air jump automatically.
		if(m_PhysicalJump && m_aInputData[g_Config.m_ClDummy].m_Jump)
			Jump.m_Consumed = true;

		// check if we need to send input
		Send = Send || ReturnWeapon != 0 || (OpenKrx::KrxProfileActive() ? ((Standalone || g_Config.m_KrxFakeAim) && g_Config.m_KrxFakeAimSendAlways) : NullFakeAimSend);
		if(OpenKrx::NrxProfileActive() && GameClient()->m_NullAimbot.Target() >= 0)
			Send = Send || m_aInputData[g_Config.m_ClDummy].m_TargetX != m_aLastData[g_Config.m_ClDummy].m_TargetX ||
				m_aInputData[g_Config.m_ClDummy].m_TargetY != m_aLastData[g_Config.m_ClDummy].m_TargetY;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Direction != m_aLastData[g_Config.m_ClDummy].m_Direction;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Jump != m_aLastData[g_Config.m_ClDummy].m_Jump;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Fire != m_aLastData[g_Config.m_ClDummy].m_Fire;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_Hook != m_aLastData[g_Config.m_ClDummy].m_Hook;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_WantedWeapon != m_aLastData[g_Config.m_ClDummy].m_WantedWeapon;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_NextWeapon != m_aLastData[g_Config.m_ClDummy].m_NextWeapon;
		Send = Send || m_aInputData[g_Config.m_ClDummy].m_PrevWeapon != m_aLastData[g_Config.m_ClDummy].m_PrevWeapon;
		// Use prediction ticks rather than wall time: frame jitter must not skip the second tick.
		const int LastTick = m_aLastSendTick[Slot];
		const int Tick = Client()->PredGameTick(Slot);
		Send = Send || LastTick < 0 || Tick < LastTick || Tick - LastTick >= 2;
		Send = Send || ((m_aInputData[Slot].m_Fire & 1) &&
			(m_aInputData[Slot].m_TargetX != m_aLastData[Slot].m_TargetX ||
				m_aInputData[Slot].m_TargetY != m_aLastData[Slot].m_TargetY));
		Send = Send || (GameClient()->m_Snap.m_pLocalCharacter && GameClient()->m_Snap.m_pLocalCharacter->m_Weapon == WEAPON_NINJA && (m_aInputData[g_Config.m_ClDummy].m_Direction || m_aInputData[g_Config.m_ClDummy].m_Jump || m_aInputData[g_Config.m_ClDummy].m_Hook));
	}

	// Retain the pre-editor packet for input deltas and shot backups.
	const auto Previous = m_aLastData[Slot];
	auto &Packet = m_aLastData[Slot];
	Packet = m_aInputData[Slot];
	if(OpenKrx::KrxProfileActive() && GameClient()->m_Tas.ProcessInput())
	{
		const auto NetworkInput = GameClient()->m_Tas.NetworkInput();
		mem_copy(pData, &NetworkInput, sizeof(NetworkInput));
		return sizeof(NetworkInput);
	}

	// Scoped restoration returns the controls to manual input after this packet.
	// Keep an automatic hold for the visual tick, until the next input or key edge.
	const auto &Live = m_aInputData[Slot];
	if(!ReturnWeapon && (AutomaticShot || Backup.m_Slot == Slot) && (PlayerFlags & PLAYERFLAG_PLAYING) &&
		!m_aPhysicalFire[Slot] && GameClient()->m_Snap.m_pLocalCharacter && !GameClient()->m_Snap.m_SpecInfo.m_Active &&
		!GameClient()->m_Chat.IsActive() && !GameClient()->m_Menus.IsActive() &&
		!GameClient()->m_Tas.Active() && !g_Config.m_KrxRecordReplay && !g_Config.m_KrxLoadReplay &&
		!GameClient()->m_NullTas.Editing() && !GameClient()->m_NullTas.Replaying() &&
		!GameClient()->m_NullSerial.Driving() && !GameClient()->m_FlyMode.HandsOffActive() && !NrxFlySelected)
	{
		const int Tick = Client()->PredGameTick(Slot);
		const int Local = GameClient()->m_aLocalIds[Slot];
		const int Profile = g_Config.m_OpenKrxAvoidProvider;
		const bool Press = CountInput(Previous.m_Fire, Live.m_Fire).m_Presses != 0;
		if(AutomaticShot && Press && Send)
			m_ShotBackup = {Tick, Slot, Local, Profile};
		else if(!Press && !AutomaticShot && Backup.m_Slot == Slot && Backup.m_ClientId == Local &&
			Backup.m_Profile == Profile && Tick == Backup.m_Tick + 1 &&
			(Live.m_WantedWeapon == Previous.m_WantedWeapon || GameClient()->m_NullCombat.IsBoostReturn(Slot, Live.m_WantedWeapon)) &&
			Live.m_NextWeapon == Previous.m_NextWeapon && Live.m_PrevWeapon == Previous.m_PrevWeapon &&
			(Live.m_Fire == Previous.m_Fire || ((Previous.m_Fire & 1) && Live.m_Fire == ((Previous.m_Fire + 1) & INPUT_STATE_MASK))))
		{
			// A new hook uses this same aim. Only a hook already in flight
			// or attached can safely share the packet with the shot.
			const auto *pChr = GameClient()->NullPredictionWorld(Slot).GetCharacterById(Local);
			const int State = pChr ? pChr->Core()->m_HookState : HOOK_IDLE;
			if(!Live.m_Hook || (Previous.m_Hook && (State == HOOK_FLYING || State == HOOK_GRABBED)))
			{
				Packet.m_TargetX = Previous.m_TargetX;
				Packet.m_TargetY = Previous.m_TargetY;
				// Keep an automatic weapon return out of the backup packet.
				// Live retains the return request for the following tick.
				Packet.m_WantedWeapon = Previous.m_WantedWeapon;
				Send = true;
			}
		}
	}
	m_aFastAutoHook[Slot] = OpenKrx::NrxProfileActive() && !NrxFlySelected &&
		(PlayerFlags & PLAYERFLAG_PLAYING) && !m_aPhysicalHook[Slot] && m_aLastData[Slot].m_Hook;

	if(!Send)
		return 0;

	m_aLastSendTick[Slot] = Client()->PredGameTick(Slot);
	m_LastMenuSendTime = time_get();
	auto Output = Packet;
	if(ReturnWeapon)
		Output.m_WantedWeapon = ReturnWeapon;
	GameClient()->m_NullCombat.ConfirmAnchorThrow(Output, Slot);
	mem_copy(pData, &Output, sizeof(Output));
	return sizeof(Packet);
}

void CControls::OnRender()
{
	if(Client()->State() != IClient::STATE_ONLINE && Client()->State() != IClient::STATE_DEMOPLAYBACK)
		return;

	if(g_Config.m_ClAutoswitchWeaponsOutOfAmmo && !GameClient()->m_GameInfo.m_UnlimitedAmmo && GameClient()->m_Snap.m_pLocalCharacter)
	{
		// Keep track of ammo count, we know weapon ammo only when we switch to that weapon, this is tracked on server and protocol does not track that
		m_aAmmoCount[std::max(0, GameClient()->m_Snap.m_pLocalCharacter->m_Weapon % NUM_WEAPONS)] = GameClient()->m_Snap.m_pLocalCharacter->m_AmmoCount;
		// Autoswitch weapon if we're out of ammo
		if(m_aInputData[g_Config.m_ClDummy].m_Fire % 2 != 0 &&
			GameClient()->m_Snap.m_pLocalCharacter->m_AmmoCount == 0 &&
			GameClient()->m_Snap.m_pLocalCharacter->m_Weapon != WEAPON_HAMMER &&
			GameClient()->m_Snap.m_pLocalCharacter->m_Weapon != WEAPON_NINJA)
		{
			int Weapon;
			for(Weapon = WEAPON_LASER; Weapon > WEAPON_GUN; Weapon--)
			{
				if(Weapon == GameClient()->m_Snap.m_pLocalCharacter->m_Weapon)
					continue;
				if(m_aAmmoCount[Weapon] > 0)
					break;
			}
			if(Weapon != GameClient()->m_Snap.m_pLocalCharacter->m_Weapon)
			{
				if(OpenKrx::NullProfileActive() || OpenKrx::NrxProfileActive())
					GameClient()->m_NullCombat.ManualWeapon(Client()->PredGameTick(g_Config.m_ClDummy));
				m_ShotBackup = {};
				GameClient()->m_RocketSave.CancelWeaponRestore();
				m_aInputData[g_Config.m_ClDummy].m_WantedWeapon = Weapon + 1;
			}
		}
	}

	// update target pos
	if(GameClient()->m_Snap.m_pGameInfoObj && !GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		// make sure to compensate for smooth dyncam to ensure the cursor stays still in world space if zoomed
		vec2 DyncamOffsetDelta = GameClient()->m_Camera.m_DyncamTargetCameraOffset - GameClient()->m_Camera.m_aDyncamCurrentCameraOffset[g_Config.m_ClDummy];
		float Zoom = GameClient()->m_Camera.m_Zoom;
		m_aTargetPos[g_Config.m_ClDummy] = GameClient()->m_LocalCharacterPos + m_aMousePos[g_Config.m_ClDummy] - DyncamOffsetDelta + DyncamOffsetDelta / Zoom;
	}
	else if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_UsePosition)
	{
		m_aTargetPos[g_Config.m_ClDummy] = GameClient()->m_Snap.m_SpecInfo.m_Position + m_aMousePos[g_Config.m_ClDummy];
	}
	else
	{
		m_aTargetPos[g_Config.m_ClDummy] = m_aMousePos[g_Config.m_ClDummy];
	}
}

bool CControls::OnCursorMove(float x, float y, IInput::ECursorType CursorType)
{
	if(GameClient()->IsWorldPaused())
		return false;

	if(CursorType == IInput::CURSOR_JOYSTICK && g_Config.m_InpControllerAbsolute && GameClient()->m_Snap.m_pGameInfoObj && !GameClient()->m_Snap.m_SpecInfo.m_Active)
	{
		vec2 AbsoluteDirection;
		if(Input()->GetActiveJoystick()->Absolute(&AbsoluteDirection.x, &AbsoluteDirection.y))
		{
			m_aMousePos[g_Config.m_ClDummy] = AbsoluteDirection * GetMaxMouseDistance();
			GameClient()->m_Controls.m_aMouseInputType[g_Config.m_ClDummy] = CControls::EMouseInputType::ABSOLUTE;
		}
		return true;
	}

	float Factor = 1.0f;
	if(GameClient()->m_Camera.DyncamEnabled() && g_Config.m_ClDyncamMousesens)
	{
		Factor = g_Config.m_ClDyncamMousesens / 100.0f;
	}
	else
	{
		switch(CursorType)
		{
		case IInput::CURSOR_MOUSE:
			Factor = g_Config.m_InpMousesens / 100.0f;
			break;
		case IInput::CURSOR_JOYSTICK:
			Factor = g_Config.m_InpControllerSens / 100.0f;
			break;
		default:
			dbg_assert_failed("CControls::OnCursorMove CursorType %d", (int)CursorType);
		}
	}

	if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
		Factor *= GameClient()->m_Camera.m_Zoom;

	m_aMousePos[g_Config.m_ClDummy] += vec2(x, y) * Factor;
	GameClient()->m_Controls.m_aMouseInputType[g_Config.m_ClDummy] = CControls::EMouseInputType::RELATIVE;
	ClampMousePos();
	return true;
}

void CControls::ClampMousePos()
{
	if(GameClient()->m_Snap.m_SpecInfo.m_Active && GameClient()->m_Snap.m_SpecInfo.m_SpectatorId < 0)
	{
		m_aMousePos[g_Config.m_ClDummy].x = std::clamp(m_aMousePos[g_Config.m_ClDummy].x, -201.0f * 32, (Collision()->GetWidth() + 201.0f) * 32.0f);
		m_aMousePos[g_Config.m_ClDummy].y = std::clamp(m_aMousePos[g_Config.m_ClDummy].y, -201.0f * 32, (Collision()->GetHeight() + 201.0f) * 32.0f);
	}
	else
	{
		const float MouseMin = GetMinMouseDistance();
		const float MouseMax = GetMaxMouseDistance();

		float MouseDistance = length(m_aMousePos[g_Config.m_ClDummy]);
		if(MouseDistance < 0.001f)
		{
			m_aMousePos[g_Config.m_ClDummy].x = 0.001f;
			m_aMousePos[g_Config.m_ClDummy].y = 0;
			MouseDistance = 0.001f;
		}
		if(MouseDistance < MouseMin)
			m_aMousePos[g_Config.m_ClDummy] = normalize_pre_length(m_aMousePos[g_Config.m_ClDummy], MouseDistance) * MouseMin;
		MouseDistance = length(m_aMousePos[g_Config.m_ClDummy]);
		if(!(OpenKrx::KrxProfileActive() && g_Config.m_KrxSuperDyncam) && MouseDistance > MouseMax)
			m_aMousePos[g_Config.m_ClDummy] = normalize_pre_length(m_aMousePos[g_Config.m_ClDummy], MouseDistance) * MouseMax;
	}
}

float CControls::GetMinMouseDistance() const
{
	return GameClient()->m_Camera.DyncamEnabled() ? g_Config.m_ClDyncamMinDistance : g_Config.m_ClMouseMinDistance;
}

float CControls::GetMaxMouseDistance() const
{
	float CameraMaxDistance = 200.0f;
	// 2ba5ba: multiply by float .01 before the camera-distance division.
	float FollowFactor = (GameClient()->m_Camera.DyncamEnabled() ? g_Config.m_ClDyncamFollowFactor : g_Config.m_ClMouseFollowfactor) * 0.01f;
	float DeadZone = GameClient()->m_Camera.DyncamEnabled() ? g_Config.m_ClDyncamDeadzone : g_Config.m_ClMouseDeadzone;
	float MaxDistance = GameClient()->m_Camera.DyncamEnabled() ? g_Config.m_ClDyncamMaxDistance : g_Config.m_ClMouseMaxDistance;
	return std::min(FollowFactor != 0.0f ? CameraMaxDistance / FollowFactor + DeadZone : MaxDistance, MaxDistance);
}
