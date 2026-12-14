#include "binds.h"

#include <engine/shared/config.h>
#include <engine/shared/client_profile.h>

#include <game/client/gameclient.h>

#include "auth.h"
#include "tier.h"

const CNullBinds::SBindable *CNullBinds::Table(int &Count)
{
	// The one list the settings page and the input handler both read. g_Config is a
	// global, so taking the address of its members here is a constant. Add a feature
	// by adding a row (and its null_bind_* config var); nothing else needs to change.
	static const SBindable s_aTable[] = {
		{"Counter hammer", &g_Config.m_NullCounterHammer, &g_Config.m_NullBindCounterHammer, CNullAuth::FEATURE_V4, KIND_TOGGLE, CAT_COMBAT},
		{"Hook flicker", &g_Config.m_NullHookFlicker, &g_Config.m_NullBindHookFlicker, CNullAuth::FEATURE_PAID_HOOKS, KIND_TOGGLE, CAT_COMBAT},
		{"Juke", &g_Config.m_NullJuke, &g_Config.m_NullBindJuke, CNullAuth::FEATURE_PAID_HOOKS, KIND_TOGGLE, CAT_COMBAT},
		{"Hook cling", &g_Config.m_NullHookCling, &g_Config.m_NullBindHookCling, CNullAuth::FEATURE_PAID_HOOKS, KIND_TOGGLE, CAT_COMBAT},
		{"Anchor hook", &g_Config.m_NullAnchorHook, &g_Config.m_NullBindAnchorHook, CNullAuth::FEATURE_PAID_HOOKS, KIND_TOGGLE, CAT_COMBAT},
		{"Quick stop", &g_Config.m_NullQuickStop, &g_Config.m_NullBindQuickStop, CNullAuth::FEATURE_V4, KIND_TOGGLE, CAT_COMBAT},
		{"Auto hammer", &g_Config.m_NullAutoHammer, &g_Config.m_NullBindAutoHammerToggle, CNullAuth::FEATURE_MISC, KIND_TOGGLE, CAT_COMBAT},
		{"Auto grenade", &g_Config.m_NullAutoGrenade, &g_Config.m_NullBindAutoGrenadeToggle, CNullAuth::FEATURE_AUTOGRENADE, KIND_TOGGLE, CAT_COMBAT},
		{"Grenade boost", &g_Config.m_NullGrenadeBoost, &g_Config.m_NullBindGrenadeBoost, CNullAuth::FEATURE_DODGING, KIND_TOGGLE, CAT_SURVIVAL, &g_Config.m_NrxBindGrenadeBoost},
		{"Avoid rockets", &g_Config.m_NullGodModeAvoidRocket, &g_Config.m_NullBindAvoidRocket, CNullAuth::FEATURE_V4, KIND_TOGGLE, CAT_SURVIVAL, &g_Config.m_NrxBindAvoidRocket},
		{"Dummy laser auto unfreeze", &g_Config.m_NullDummyLaserUnfreeze, &g_Config.m_NullBindDummyLaserUnfreeze, CNullAuth::FEATURE_DUMMY, KIND_TOGGLE, CAT_SURVIVAL, &g_Config.m_NrxBindDummyLaserUnfreeze},
		{"Hook counter", &g_Config.m_NullGodModeHookCounter, &g_Config.m_NullBindHookCounter, CNullAuth::FEATURE_SERIAL, KIND_TOGGLE, CAT_COMBAT, &g_Config.m_NrxBindHookCounter},
		{"Avoid Freeze", &g_Config.m_NullGodMode, &g_Config.m_NullBindGodMode, CNullAuth::FEATURE_NEVERDIE, KIND_TOGGLE, CAT_SURVIVAL},
		{"Avoid Freeze (dummy)", &g_Config.m_NullGodModeDummy, &g_Config.m_NullBindGodModeDummy, CNullAuth::FEATURE_DUMMY, KIND_TOGGLE, CAT_SURVIVAL, &g_Config.m_NrxBindGodModeDummy},
		{"Dodging shots", &g_Config.m_NullGodModeWeapons, &g_Config.m_NullBindDodging, CNullAuth::FEATURE_DODGING, KIND_TOGGLE, CAT_SURVIVAL, &g_Config.m_NrxBindDodging},
		{"Avoid hammers", &g_Config.m_NullGodModeHammerDodge, &g_Config.m_NullBindHammerDodge, CNullAuth::FEATURE_HAMMERRANGE, KIND_TOGGLE, CAT_SURVIVAL, &g_Config.m_NrxBindHammerDodge},
		{"Auto hammer (hold)", nullptr, &g_Config.m_NullBindAutoHammer, CNullAuth::FEATURE_MISC, KIND_HAMMER_HOLD, CAT_COMBAT},
		{"Auto grenade (hold)", nullptr, &g_Config.m_NullBindAutoGrenade, CNullAuth::FEATURE_AUTOGRENADE, KIND_GRENADE_HOLD, CAT_COMBAT},
		{"Serial Killer", &g_Config.m_NullSerialKiller, &g_Config.m_NullBindSerial, CNullAuth::FEATURE_SERIAL, KIND_TOGGLE, CAT_COMBAT},
		{"Serial Killer (dummy)", &g_Config.m_NullSerialKillerDummy, &g_Config.m_NullBindSerialDummy, CNullAuth::FEATURE_DUMMY, KIND_TOGGLE, CAT_COMBAT, &g_Config.m_NrxBindSerialDummy},
		{"Aimbot", &g_Config.m_NullAimbot, &g_Config.m_NullBindAimbot, CNullAuth::FEATURE_AIMBOT, KIND_TOGGLE, CAT_AIMBOT, &g_Config.m_NrxBindAimbot},
		{"Aimbot hook", nullptr, &g_Config.m_NullBindAimbotHook, CNullAuth::FEATURE_AIMBOT, KIND_AIMHOOK_HOLD, CAT_AIMBOT, &g_Config.m_NrxBindAimbotHook},
		{"Balance bot (hold)", nullptr, &g_Config.m_NullBindBalanceBot, CNullAuth::FEATURE_V4, KIND_BALANCE_HOLD, CAT_COMBAT},
		{"Fly Mode", &g_Config.m_NullFlyMode, &g_Config.m_NullBindFlyMode, CNullAuth::FEATURE_FLY, KIND_TOGGLE, CAT_FLY, &g_Config.m_NrxBindFlyMode},
		{"Fly Mode (hold)", nullptr, &g_Config.m_NullBindFlyHold, CNullAuth::FEATURE_FLY, KIND_FLY_HOLD, CAT_FLY, &g_Config.m_NrxBindFlyHold},
		{"Fake Aim", &g_Config.m_NullFakeAim, &g_Config.m_NullBindFakeAim, CNullAuth::FEATURE_MISC, KIND_TOGGLE, CAT_MISC},
		{"Version Spoof", &g_Config.m_NullVersionSpoof, &g_Config.m_NullBindVersionSpoof, CNullAuth::FEATURE_VERSIONSPOOF, KIND_TOGGLE, CAT_MISC},
	};
	Count = (int)(sizeof(s_aTable) / sizeof(s_aTable[0]));
	return s_aTable;
}

const CNullBinds::SBindable *CNullBinds::FindNrxBinding(const int &Key)
{
	int Count = 0;
	const SBindable *pTable = Table(Count);
	for(int i = 0; i < Count; ++i)
		if(pTable[i].m_pKey == &Key && pTable[i].m_pNrxOverride)
			return &pTable[i];
	return nullptr;
}

// Reserve the low 11 bits for a key, independent of changes to KEY_LAST.
static constexpr int NRX_MODIFIER_SCALE = 2048;
static_assert(KEY_LAST <= NRX_MODIFIER_SCALE);

CBindSlot CNullBinds::SBindable::NrxSlot() const
{
	const int Override = *m_pNrxOverride;
	if(Override < 0)
		return EMPTY_BIND_SLOT;
	const int Key = Override ? Override % NRX_MODIFIER_SCALE : *m_pKey;
	const int Mask = Override / NRX_MODIFIER_SCALE;
	if(Key <= KEY_UNKNOWN || Key >= KEY_LAST || Mask >= KeyModifier::COMBINATION_COUNT || (Mask & 1))
		return EMPTY_BIND_SLOT;
	return {Key, Mask};
}

void CNullBinds::SBindable::SetNrxSlot(CBindSlot Slot) const
{
	if(Slot.m_Key == KEY_UNKNOWN && *m_pNrxOverride)
	{
		// Clearing a combination must not erase a separate key in Null.
		*m_pNrxOverride = *m_pKey ? -1 : 0;
	}
	else if(Slot.m_ModifierMask != KeyModifier::NONE)
		*m_pNrxOverride = Slot.m_Key + NRX_MODIFIER_SCALE * Slot.m_ModifierMask;
	else
	{
		*m_pKey = Slot.m_Key;
		*m_pNrxOverride = 0;
	}
}

bool CNullBinds::Entitled(const SBindable &Bind) const
{
	if(OpenKrx::NrxProfileActive())
		return Bind.m_pNrxOverride && (Bind.m_Category != CAT_FLY || OpenKrx::NrxFlySelected());
#if !NULL_BUILD_V4_HOOK_ACTIONS
	if(Bind.m_pKey == &g_Config.m_NullBindJuke || Bind.m_pKey == &g_Config.m_NullBindHookFlicker ||
		Bind.m_pKey == &g_Config.m_NullBindAnchorHook || Bind.m_pKey == &g_Config.m_NullBindHookCling)
		return false;
#endif
	return Bind.m_Feature == 0 || GameClient()->m_NullAuth.Feature(Bind.m_Feature);
}

bool CNullBinds::OnInput(const IInput::CEvent &Event)
{
	// Only while actually playing. The menu, console and chat take keys first (a key
	// reader assigning a bind must see the press, not have us fire the bind on it), and
	// a feature toggled while typing is never what was meant.
	const bool UiActive = GameClient()->m_Menus.IsActive() || GameClient()->m_GameConsole.IsActive() || GameClient()->m_Chat.IsActive();
	const bool Press = !UiActive && (Event.m_Flags & IInput::FLAG_PRESS);
	const bool Release = (Event.m_Flags & IInput::FLAG_RELEASE) != 0;
	if(!Press && !Release)
		return false;

	int Count = 0;
	const SBindable *pTable = Table(Count);
	const bool Nrx = OpenKrx::NrxProfileActive();
	const bool Repeat = (Event.m_Flags & IInput::FLAG_REPEAT) != 0;
	const int KeyMask = Nrx ? CBinds::GetModifierMaskOfKey(Event.m_Key) : KeyModifier::NONE;
	const int Modifiers = Nrx ? Event.m_ModifierMask & ~KeyMask : KeyModifier::NONE;
	bool Handled = false;
	for(int i = 0; i < Count; i++)
	{
		const SBindable &Bind = pTable[i];
		if(Nrx && !Bind.m_pNrxOverride)
			continue;
		const CBindSlot Slot = Nrx ? Bind.NrxSlot() : CBindSlot(*Bind.m_pKey, KeyModifier::NONE);
		if(Slot.m_Key == KEY_UNKNOWN)
			continue;
		const bool Primary = Event.m_Key == Slot.m_Key;
		// An NRX hold ends when either its key or a required modifier is released.
		const bool EndHold = Release && (Primary || (Slot.m_ModifierMask & KeyMask));
		const bool Match = Press && Primary && Slot.m_ModifierMask == Modifiers;
		if(!Match && !EndHold)
			continue;
		// A feature outside the account's tier can never fire, even if a key was somehow
		// assigned - the same gate the feature carries in its own code.
		if(!Entitled(Bind))
			continue;

		// Consume repeat events for dedicated binds without toggling again.
		// Overlay keys continue through the ordinary input stack.
		if(Repeat && !EndHold)
		{
			Handled |= Bind.m_Kind == KIND_TOGGLE || Bind.m_Kind == KIND_FLY_HOLD;
			continue;
		}

		switch(Bind.m_Kind)
		{
		case KIND_FLY_HOLD:
			if(Match)
				GameClient()->m_FlyMode.SetHeld(true);
			if(EndHold)
				GameClient()->m_FlyMode.SetHeld(false);
			Handled = true; // consumed: the key is fly mode's while it is bound
			break;

		case KIND_HAMMER_HOLD:
			if(Match)
				GameClient()->m_NullCombat.SetHammerHeld(true);
			if(EndHold)
				GameClient()->m_NullCombat.SetHammerHeld(false);
			// Overlay: NOT consumed. The press falls through to the game's own binds, so
			// the key keeps its function - hold mouse1 and it both fires and auto-hammers.
			break;

		case KIND_GRENADE_HOLD:
			if(Match)
				GameClient()->m_NullCombat.SetGrenadeHeld(true);
			if(EndHold)
				GameClient()->m_NullCombat.SetGrenadeHeld(false);
			// Overlay, same as auto hammer: the key keeps whatever it already does.
			break;

		case KIND_AIMHOOK_HOLD:
			if(Match)
				GameClient()->m_NullAimbot.SetHookHeld(true);
			if(EndHold)
				GameClient()->m_NullAimbot.SetHookHeld(false);
			// Overlay, same as above: the key keeps whatever it already does.
			break;

		case KIND_BALANCE_HOLD:
			if(Match)
				GameClient()->m_NullCombat.SetBalanceHeld(true);
			if(EndHold)
				GameClient()->m_NullCombat.SetBalanceHeld(false);
			// Overlay: the key still moves you (a/d), the bot just takes the wheel while it is down.
			break;

		case KIND_TOGGLE:
		default:
			if(Match && Bind.m_pToggle != nullptr)
			{
				if(Bind.m_pToggle == &g_Config.m_NullGrenadeBoost)
				{
					// Boost has two enabled modes. A boolean XOR would turn 2 into 3.
					if(g_Config.m_NullGrenadeBoost)
					{
						g_Config.m_NullGrenadeBoostResume = g_Config.m_NullGrenadeBoost;
						g_Config.m_NullGrenadeBoost = 0;
					}
					else
						g_Config.m_NullGrenadeBoost = g_Config.m_NullGrenadeBoostResume;
				}
				else
					*Bind.m_pToggle ^= 1;
				Handled = true;
			}
			break;
		}
	}

	// The TAS play/stop key. Kept out of the shared table on purpose: the feature is
	// hidden, so its bind lives on the TAS page rather than on the main Binds page, and it
	// only fires while the feature is revealed. Its press plays the loaded run or stops the
	// one running - a dedicated action key, so it is consumed.
	if(OpenKrx::NullProfileActive() && g_Config.m_NullTasEnabled && g_Config.m_NullBindTas != 0 &&
		Event.m_Key == g_Config.m_NullBindTas && Press)
	{
		if(!Repeat)
			GameClient()->m_NullTas.TogglePlay();
		Handled = true;
	}

	return Handled;
}
