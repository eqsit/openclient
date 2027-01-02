/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include <base/dbg.h>
#include <base/io.h>
#include <base/log.h>
#include <base/str.h>

#include <engine/config.h>
#include <engine/console.h>
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>
#include <engine/shared/console.h>
#include <engine/shared/protocol.h>
#include <engine/storage.h>

#include <algorithm>

CConfig g_Config;

// ----------------------- Config Variables

static void EscapeParam(char *pDst, const char *pSrc, int Size)
{
	str_escape(&pDst, pSrc, pDst + Size);
}

void SConfigVariable::ExecuteLine(const char *pLine) const
{
	m_pConsole->ExecuteLine(pLine, (m_Flags & CFGFLAG_GAME) != 0 ? IConsole::CLIENT_ID_GAME : IConsole::CLIENT_ID_UNSPECIFIED);
}

bool SConfigVariable::CheckReadOnly() const
{
	if(!m_ReadOnly)
		return false;
	log_error("config", "The config variable '%s' cannot be changed right now.", m_pScriptName);
	return true;
}

// -----

void SIntConfigVariable::CommandCallback(IConsole::IResult *pResult, void *pUserData)
{
	SIntConfigVariable *pData = static_cast<SIntConfigVariable *>(pUserData);

	if(pResult->NumArguments())
	{
		if(pData->CheckReadOnly())
			return;

		int Value = pResult->GetInteger(0);

		// Earlier builds stored seconds under the original on/off key.
		if(Value >= 10 && Value <= 120 &&
			(str_comp(pData->m_pScriptName, "krx_autosavereplay") == 0 ||
				str_comp(pData->m_pScriptName, "nrx_krx_autosavereplay") == 0))
		{
			char aLine[64];
			str_format(aLine, sizeof(aLine), "%s_interval %d", pData->m_pScriptName, Value);
			pData->ExecuteLine(aLine);
			return;
		}

		// Ignore deferred TAS actions, including legacy names and toggle binds.
		// Keep settings such as the replay filename editable for either profile.
		if(Value && (pData->m_Flags & CFGFLAG_CLIENT) != 0)
		{
			const char *pNrx = str_startswith(pData->m_pScriptName, "nrx_");
			const char *pName = pNrx ? pNrx : pData->m_pScriptName;
			if(!OpenKrx::KrxProfileActive() &&
				(str_comp(pName, "krx_recordreplay") == 0 || str_comp(pName, "krx_loadreplay") == 0 ||
					str_comp(pName, "krx_tasrewind") == 0 || str_comp(pName, "krx_tasforward") == 0 ||
					str_comp(pName, "krx_tasrespawn") == 0 || str_comp(pName, "krx_taspause") == 0 ||
					str_comp(pName, "krx_loadreplayfromfile") == 0))
				return;
		}

		// do clamping
		if(pData->m_Min != pData->m_Max)
		{
			if(Value < pData->m_Min)
				Value = pData->m_Min;
			if(pData->m_Max != 0 && Value > pData->m_Max)
				Value = pData->m_Max;
		}

		*pData->m_pVariable = Value;
		pData->m_InheritOnLoad = false;
		if(pResult->m_ClientId != IConsole::CLIENT_ID_GAME)
			pData->m_OldValue = Value;
	}
	else
	{
		log_info("config", "Value: %d", *pData->m_pVariable);
	}
}

void SIntConfigVariable::Register()
{
	m_pConsole->Register(m_pScriptName, "?i", m_Flags, CommandCallback, this, m_pHelp);
	if(str_comp(m_pScriptName, "krx_autosavereplay") == 0)
		m_pConsole->Register("openkrx_autosavereplay_enabled", "?i", m_Flags & ~CFGFLAG_SAVE, CommandCallback, this, m_pHelp);
	else if(str_comp(m_pScriptName, "nrx_krx_autosavereplay") == 0)
	{
		m_pConsole->Register("nrx_openkrx_autosavereplay_enabled", "?i", m_Flags & ~CFGFLAG_SAVE, CommandCallback, this, m_pHelp);
		m_pConsole->Register("nlrx_openkrx_autosavereplay_enabled", "?i", m_Flags & ~CFGFLAG_SAVE, CommandCallback, this, m_pHelp);
	}
}

bool SIntConfigVariable::IsDefault() const
{
	return *m_pVariable == m_Default;
}

void SIntConfigVariable::Serialize(char *pOut, size_t Size, int Value) const
{
	str_format(pOut, Size, "%s %i", m_pScriptName, Value);
}

void SIntConfigVariable::Serialize(char *pOut, size_t Size) const
{
	Serialize(pOut, Size, *m_pVariable);
}

void SIntConfigVariable::SetValue(int Value)
{
	if(CheckReadOnly())
		return;
	char aBuf[IConsole::CMDLINE_LENGTH];
	Serialize(aBuf, sizeof(aBuf), Value);
	ExecuteLine(aBuf);
}

void SIntConfigVariable::ResetToDefault()
{
	SetValue(m_Default);
}

void SIntConfigVariable::ResetToOld()
{
	*m_pVariable = m_OldValue;
}

// -----

void SColorConfigVariable::CommandCallback(IConsole::IResult *pResult, void *pUserData)
{
	SColorConfigVariable *pData = static_cast<SColorConfigVariable *>(pUserData);
	if(pResult->NumArguments())
	{
		if(pData->CheckReadOnly())
			return;

		const auto Color = pResult->GetColor(0, pData->m_DarkestLighting);
		const unsigned Value = Color.Pack(pData->m_DarkestLighting, pData->m_Alpha);

		*pData->m_pVariable = Value;
		if(pResult->m_ClientId != IConsole::CLIENT_ID_GAME)
			pData->m_OldValue = Value;
	}
	else
	{
		log_info("config", "Value: %u", *pData->m_pVariable);

		const ColorHSLA Hsla = ColorHSLA(*pData->m_pVariable, true).UnclampLighting(pData->m_DarkestLighting);
		log_info("config", "H: %d°, S: %d%%, L: %d%%", round_to_int(Hsla.h * 360), round_to_int(Hsla.s * 100), round_to_int(Hsla.l * 100));

		const ColorRGBA Rgba = color_cast<ColorRGBA>(Hsla);
		log_info("config", "R: %d, G: %d, B: %d, #%06X", round_to_int(Rgba.r * 255), round_to_int(Rgba.g * 255), round_to_int(Rgba.b * 255), Rgba.Pack(false));

		if(pData->m_Alpha)
		{
			log_info("config", "A: %d%%", round_to_int(Hsla.a * 100));
		}
	}
}

void SColorConfigVariable::Register()
{
	m_pConsole->Register(m_pScriptName, "?c", m_Flags, CommandCallback, this, m_pHelp);
}

bool SColorConfigVariable::IsDefault() const
{
	return *m_pVariable == m_Default;
}

void SColorConfigVariable::Serialize(char *pOut, size_t Size, unsigned Value) const
{
	str_format(pOut, Size, "%s %u", m_pScriptName, Value);
}

void SColorConfigVariable::Serialize(char *pOut, size_t Size) const
{
	Serialize(pOut, Size, *m_pVariable);
}

void SColorConfigVariable::SetValue(unsigned Value)
{
	if(CheckReadOnly())
		return;
	char aBuf[IConsole::CMDLINE_LENGTH];
	Serialize(aBuf, sizeof(aBuf), Value);
	ExecuteLine(aBuf);
}

void SColorConfigVariable::ResetToDefault()
{
	SetValue(m_Default);
}

void SColorConfigVariable::ResetToOld()
{
	*m_pVariable = m_OldValue;
}

// -----

SStringConfigVariable::SStringConfigVariable(IConsole *pConsole, const char *pScriptName, EVariableType Type, int Flags, const char *pHelp, char *pStr, const char *pDefault, size_t MaxSize, char *pOldValue) :
	SConfigVariable(pConsole, pScriptName, Type, Flags, pHelp),
	m_pStr(pStr),
	m_pDefault(pDefault),
	m_MaxSize(MaxSize),
	m_pOldValue(pOldValue)
{
	str_copy(m_pStr, m_pDefault, m_MaxSize);
	str_copy(m_pOldValue, m_pDefault, m_MaxSize);
}

void SStringConfigVariable::CommandCallback(IConsole::IResult *pResult, void *pUserData)
{
	SStringConfigVariable *pData = static_cast<SStringConfigVariable *>(pUserData);

	if(pResult->NumArguments())
	{
		if(pData->CheckReadOnly())
			return;

		const char *pString = pResult->GetString(0);
		str_copy(pData->m_pStr, pString, pData->m_MaxSize);

		if(pResult->m_ClientId != IConsole::CLIENT_ID_GAME)
			str_copy(pData->m_pOldValue, pData->m_pStr, pData->m_MaxSize);
	}
	else
	{
		log_info("config", "Value: %s", pData->m_pStr);
	}
}

void SStringConfigVariable::Register()
{
	m_pConsole->Register(m_pScriptName, "?r", m_Flags, CommandCallback, this, m_pHelp);
}

bool SStringConfigVariable::IsDefault() const
{
	return str_comp(m_pStr, m_pDefault) == 0;
}

void SStringConfigVariable::Serialize(char *pOut, size_t Size, const char *pValue) const
{
	str_copy(pOut, m_pScriptName, Size);
	str_append(pOut, " \"", Size);
	const int OutLen = str_length(pOut);
	EscapeParam(pOut + OutLen, pValue, Size - OutLen - 1); // -1 to ensure space for final quote
	str_append(pOut, "\"", Size);
}

void SStringConfigVariable::Serialize(char *pOut, size_t Size) const
{
	Serialize(pOut, Size, m_pStr);
}

void SStringConfigVariable::SetValue(const char *pValue)
{
	if(CheckReadOnly())
		return;
	char aBuf[4096];
	Serialize(aBuf, sizeof(aBuf), pValue);
	ExecuteLine(aBuf);
}

void SStringConfigVariable::ResetToDefault()
{
	SetValue(m_pDefault);
}

void SStringConfigVariable::ResetToOld()
{
	str_copy(m_pStr, m_pOldValue, m_MaxSize);
}

// ----------------------- Config Manager
namespace
{
bool MatchesConfigName(const char *pName, const char *pRequested)
{
	// toggle, +toggle and reset look up variables, not console aliases.
	if(str_comp(pRequested, "openkrx_autosavereplay_enabled") == 0)
		pRequested = "krx_autosavereplay";
	else if(str_comp(pRequested, "nrx_openkrx_autosavereplay_enabled") == 0 || str_comp(pRequested, "nlrx_openkrx_autosavereplay_enabled") == 0)
		pRequested = "nrx_krx_autosavereplay";
	if(str_comp(pName, pRequested) == 0)
		return true;
	const char *pLegacy = str_startswith(pRequested, "nlrx_");
	const char *pNrx = str_startswith(pName, "nrx_");
	return pLegacy && pNrx && str_comp(pLegacy, pNrx) == 0;
}

bool FormerlySharedNrxCombat(const char *pName)
{
	return str_startswith(pName, "null_juke") || str_startswith(pName, "null_hook_flicker") || str_startswith(pName, "null_anchor_hook") ||
	       str_comp(pName, "null_bind_juke") == 0 || str_comp(pName, "null_bind_hook_flicker") == 0 ||
	       str_comp(pName, "null_bind_anchor_hook") == 0 || str_comp(pName, "null_bind_knockback") == 0;
}

bool SharedNrxSetting(const char *pName, int Flags)
{
	const auto Starts = [pName](const char *pPrefix) { return str_startswith(pName, pPrefix) != nullptr; };
	const auto Is = [pName](const char *pOther) { return str_comp(pName, pOther) == 0; };

	if(!Starts("null_"))
	{
		// All TAS command spellings operate on the active replay. The replay
		// itself is still swapped by SuspendKrxTasProfile.
		return ((Flags & CFGFLAG_SAVE) && !Is("krx_menu_tab")) ||
		       Is("krx_spoofversion") || Is("krx_httplog") || Is("krx_sendadsdetectiontests") ||
		       Starts("krx_tas") || Starts("krx_tile_editor_") ||
		       Is("krx_recordreplay") || Is("krx_loadreplay");
	}

	// Only the Null features used by NRX keep the same values as NullClient.
	return Is("null_aimbot") || Starts("null_aimbot_") || Is("null_ping_lead") || Starts("null_bind_aimbot") ||
	       Starts("null_flymode") || Starts("null_bind_fly") || Starts("null_hands_off") ||
	       Is("null_godmode_dummy") || Is("null_bind_godmode_dummy") ||
	       (Starts("null_godmode_") && !Starts("null_godmode_visual") && !Starts("null_godmode_shot_path")) ||
	       Is("null_bind_dodging") || Is("null_bind_avoid_rocket") || Is("null_bind_hammer_dodge") || Is("null_bind_hook_counter") ||
	       Is("null_serial_killer_dummy") || (Starts("null_serial_") && !Is("null_serial_killer")) || Is("null_bind_serial_dummy") ||
	       Is("null_dummy_laser_unfreeze") || Is("null_bind_dummy_laser_unfreeze");
}
}

CConfigManager::CConfigManager(const char *pFilename) :
	m_pFilename(pFilename ? pFilename : CONFIG_FILE)
{
	m_pConsole = nullptr;
	m_pStorage = nullptr;
	m_ConfigFile = nullptr;
	m_Failed = false;
}

void CConfigManager::Init()
{
	m_pConsole = Kernel()->RequestInterface<IConsole>();
	m_pStorage = Kernel()->RequestInterface<IStorage>();

	const auto &&AddVariable = [this](SConfigVariable *pVariable) {
		m_vpAllVariables.push_back(pVariable);
		if((pVariable->m_Flags & CFGFLAG_GAME) != 0)
			m_vpGameVariables.push_back(pVariable);
		pVariable->Register();
		if(const char *pSuffix = str_startswith(pVariable->m_pScriptName, "nrx_"))
		{
			char aLegacyName[128];
			str_format(aLegacyName, sizeof(aLegacyName), "nlrx_%s", pSuffix);
			const auto *pInfo = m_pConsole->GetCommandInfo(pVariable->m_pScriptName, pVariable->m_Flags, false);
			constexpr IConsole::FCommandCallback apCallbacks[] = {
				SIntConfigVariable::CommandCallback, SColorConfigVariable::CommandCallback, SStringConfigVariable::CommandCallback,
			};
			m_pConsole->Register(m_ConfigHeap.StoreString(aLegacyName), pInfo->Params(), pVariable->m_Flags & ~CFGFLAG_SAVE,
				apCallbacks[pVariable->m_Type], pVariable, "Legacy NRX configuration name");
		}
	};

	const auto NrxName = [this](const char *pScriptName, int Flags) -> const char * {
		if(str_comp(m_pFilename, OPENCLIENT_CONFIG_FILE) != 0 || !(Flags & CFGFLAG_CLIENT) || (Flags & CFGFLAG_GAME) ||
			str_comp(pScriptName, "openkrx_profile") == 0 || str_comp(pScriptName, "krx_avoid_defaults_version") == 0 ||
			str_comp(pScriptName, "krx_sendads") == 0 || str_comp(pScriptName, "krx_ad_interval") == 0)
			return nullptr;
		if(!str_startswith(pScriptName, "krx_") && !str_startswith(pScriptName, "openkrx_") &&
			!str_startswith(pScriptName, "null_") && !str_startswith(pScriptName, "cl_avoid_") &&
			!str_startswith(pScriptName, "cl_fast_input") && !str_startswith(pScriptName, "cl_tee_trail_") &&
			str_comp(pScriptName, "cl_prediction_margin") != 0)
			return nullptr;
		// Retain the public NRX command names while binding them to the 4.2 variables.
		constexpr const char *aAliases[][2] = {
			{"null_aimbot", "nrx_aimbot"},
			{"null_godmode_dummy", "nrx_dummy_avoid"},
			{"null_dummy_laser_unfreeze", "nrx_dummy_laser"},
			{"null_serial_killer_dummy", "nrx_dummy_serial"},
			{"null_flymode", "nrx_fly"},
		};
		for(const auto &[pBase, pNrx] : aAliases)
			if(str_comp(pScriptName, pBase) == 0)
				return pNrx;
		char aName[128];
		str_format(aName, sizeof(aName), "nrx_%s", pScriptName);
		return m_ConfigHeap.StoreString(aName);
	};

	const auto &&AddIntVariable = [this, AddVariable, NrxName](const char *pScriptName, int Flags, const char *pDesc, int *pVariable, int *pNrxVariable, int Default, int Min, int Max) {
		// These point counts use equal nonzero bounds to disable clamping.
		const bool UnboundedPoints = Min == 1 && Max == 1 &&
			(str_comp(pScriptName, "krx_unfreezebotpoints") == 0 || str_comp(pScriptName, "krx_autoshotgunpoints") == 0);
		dbg_assert(UnboundedPoints || Min == 0 || Max == 0 || Min < Max, "MACRO_CONFIG_INT(%s): minimum (%d) must be less than maximum (%d)", pScriptName, Min, Max);
		dbg_assert(UnboundedPoints || ((Min == 0 || Default >= Min) && (Max == 0 || Default <= Max)), "MACRO_CONFIG_INT(%s): default (%d) must be in range of minimum (%d) and maximum (%d)", pScriptName, Default, Min, Max);

		char aHelp[512];
		size_t HelpSize;
		if(UnboundedPoints || (Min == 0 && Max == 0))
			HelpSize = str_format(aHelp, sizeof(aHelp), "%s (default: %d)", pDesc, Default);
		else if(Max == 0)
			HelpSize = str_format(aHelp, sizeof(aHelp), "%s (default: %d, min: %d)", pDesc, Default, Min);
		else
			HelpSize = str_format(aHelp, sizeof(aHelp), "%s (default: %d, min: %d, max: %d)", pDesc, Default, Min, Max);
		dbg_assert(HelpSize < sizeof(aHelp) - UTF8_BYTE_LENGTH - 1, "MACRO_CONFIG_INT(%s): help text possibly truncated. Increase size of aHelp.", pScriptName);

		const char *pHelp = m_ConfigHeap.StoreString(aHelp);
		auto *pBase = m_ConfigHeap.Allocate<SIntConfigVariable>(
			m_pConsole, pScriptName, SConfigVariable::VAR_INT, Flags, pHelp, pVariable, Default, Min, Max);
		AddVariable(pBase);
		if(const char *pName = NrxName(pScriptName, Flags))
		{
			// Old settings files and binds still use the NRX name. Both names
			// address the same value for shared features and we save it once.
			const bool Shared = SharedNrxSetting(pScriptName, Flags);
			auto *pNrx = m_ConfigHeap.Allocate<SIntConfigVariable>(
				m_pConsole, pName, SConfigVariable::VAR_INT, Shared ? Flags & ~CFGFLAG_SAVE : Flags, pHelp, Shared ? pVariable : pNrxVariable, Default, Min, Max);
			if(FormerlySharedNrxCombat(pScriptName))
			{
				pNrx->m_pLegacyBase = pBase;
				pNrx->m_InheritOnLoad = true;
			}
			AddVariable(pNrx);
			if(!Shared)
				m_vNrxVariables.push_back({pBase, pNrx});
		}
	};

	const auto &&AddColorVariable = [this, AddVariable, NrxName](const char *pScriptName, int Flags, const char *pDesc, unsigned *pVariable, unsigned *pNrxVariable, unsigned Default) {
		const bool Alpha = (Flags & CFGFLAG_COLALPHA) != 0;

		char aHelp[512];
		const size_t HelpSize = str_format(aHelp, sizeof(aHelp), "%s (default: $%0*X)", pDesc, Alpha ? 8 : 6, color_cast<ColorRGBA>(ColorHSLA(Default, Alpha)).Pack(Alpha));
		dbg_assert(HelpSize < sizeof(aHelp) - UTF8_BYTE_LENGTH - 1, "MACRO_CONFIG_COL(%s): help text possibly truncated. Increase size of aHelp.", pScriptName);

		const char *pHelp = m_ConfigHeap.StoreString(aHelp);
		auto *pBase = m_ConfigHeap.Allocate<SColorConfigVariable>(
			m_pConsole, pScriptName, SConfigVariable::VAR_COLOR, Flags, pHelp, pVariable, Default);
		AddVariable(pBase);
		if(const char *pName = NrxName(pScriptName, Flags))
		{
			const bool Shared = SharedNrxSetting(pScriptName, Flags);
			auto *pNrx = m_ConfigHeap.Allocate<SColorConfigVariable>(
				m_pConsole, pName, SConfigVariable::VAR_COLOR, Shared ? Flags & ~CFGFLAG_SAVE : Flags, pHelp, Shared ? pVariable : pNrxVariable, Default);
			AddVariable(pNrx);
			if(!Shared)
				m_vNrxVariables.push_back({pBase, pNrx});
		}
	};

	const auto &&AddStringVariable = [this, AddVariable, NrxName](const char *pScriptName, int Flags, const char *pDesc, char *pVariable, char *pNrxVariable, size_t Len, const char *pDefault) {
		dbg_assert(Len > 0 && Len <= 16 * 1024, "MACRO_CONFIG_STR(%s): length (%" PRIzu ") is invalid.", pScriptName, Len);

		char aHelp[512];
		const size_t HelpSize = str_format(aHelp, sizeof(aHelp), "%s (default: \"%s\", max length: %" PRIzu ")", pDesc, pDefault, Len - 1);
		dbg_assert(HelpSize < sizeof(aHelp) - UTF8_BYTE_LENGTH - 1, "MACRO_CONFIG_STR(%s): help text possibly truncated. Increase size of aHelp.", pScriptName);

		char *pOldValue = static_cast<char *>(m_ConfigHeap.Allocate(Len));

		const char *pHelp = m_ConfigHeap.StoreString(aHelp);
		auto *pBase = m_ConfigHeap.Allocate<SStringConfigVariable>(
			m_pConsole, pScriptName, SConfigVariable::VAR_STRING, Flags, pHelp, pVariable, pDefault, Len, pOldValue);
		AddVariable(pBase);
		if(const char *pName = NrxName(pScriptName, Flags))
		{
			const bool Shared = SharedNrxSetting(pScriptName, Flags);
			auto *pNrx = m_ConfigHeap.Allocate<SStringConfigVariable>(
				m_pConsole, pName, SConfigVariable::VAR_STRING, Shared ? Flags & ~CFGFLAG_SAVE : Flags, pHelp, Shared ? pVariable : pNrxVariable, pDefault, Len, static_cast<char *>(m_ConfigHeap.Allocate(Len)));
			AddVariable(pNrx);
			if(!Shared)
				m_vNrxVariables.push_back({pBase, pNrx});
		}
	};

#define MACRO_CONFIG_INT(Name, ScriptName, Def, Min, Max, Flags, Desc) AddIntVariable(#ScriptName, Flags, Desc, &g_Config.m_##Name, &m_NrxConfig.m_##Name, Def, Min, Max);
#define MACRO_CONFIG_COL(Name, ScriptName, Def, Flags, Desc) AddColorVariable(#ScriptName, Flags, Desc, &g_Config.m_##Name, &m_NrxConfig.m_##Name, Def);
#define MACRO_CONFIG_STR(Name, ScriptName, Len, Def, Flags, Desc) AddStringVariable(#ScriptName, Flags, Desc, g_Config.m_##Name, m_NrxConfig.m_##Name, Len, Def);

#include "config_variables.h"

#undef MACRO_CONFIG_INT
#undef MACRO_CONFIG_COL
#undef MACRO_CONFIG_STR

	m_pConsole->Register("reset", "s[config-name]", CFGFLAG_SERVER | CFGFLAG_CLIENT | CFGFLAG_STORE, Con_Reset, this, "Reset a config to its default value");
	m_pConsole->Register("toggle", "s[config-option] s[value 1] s[value 2]", CFGFLAG_SERVER | CFGFLAG_CLIENT, Con_Toggle, this, "Toggle config value");
	m_pConsole->Register("+toggle", "s[config-option] s[value 1] s[value 2]", CFGFLAG_CLIENT, Con_ToggleStroke, this, "Toggle config value via keypress");
}

void CConfigManager::Reset(const char *pScriptName)
{
	for(SConfigVariable *pVariable : m_vpAllVariables)
	{
		if((pVariable->m_Flags & m_pConsole->FlagMask()) != 0 && MatchesConfigName(pVariable->m_pScriptName, pScriptName))
		{
			pVariable->ResetToDefault();
			return;
		}
	}

	log_error("config", "Invalid command: '%s'.", pScriptName);
}

void CConfigManager::SetNrxSettingsActive(bool Active)
{
	// Also initialize the inactive bank when starting in KRX or Null.
	for(const auto &Pair : m_vNrxVariables)
	{
		if(Pair.m_pNrx->m_Type != SConfigVariable::VAR_INT)
			continue;
		auto &Nrx = *static_cast<SIntConfigVariable *>(Pair.m_pNrx);
		if(Nrx.m_InheritOnLoad)
		{
			*Nrx.m_pVariable = Nrx.m_OldValue = *Nrx.m_pLegacyBase->m_pVariable;
			Nrx.m_InheritOnLoad = false;
		}
	}
	if(m_NrxSettingsActive == Active)
		return;
	m_NrxSettingsActive = Active;
	// Keep the runtime addresses stable for menu controls and bind callbacks.
	// Console names and serialization remain attached to their own profile.
	for(const auto &[pBase, pNrx] : m_vNrxVariables)
	{
		switch(pBase->m_Type)
		{
		case SConfigVariable::VAR_INT:
		{
			auto &Base = *static_cast<SIntConfigVariable *>(pBase);
			auto &Nrx = *static_cast<SIntConfigVariable *>(pNrx);
			std::swap(*Base.m_pVariable, *Nrx.m_pVariable);
			std::swap(Base.m_pVariable, Nrx.m_pVariable);
			break;
		}
		case SConfigVariable::VAR_COLOR:
		{
			auto &Base = *static_cast<SColorConfigVariable *>(pBase);
			auto &Nrx = *static_cast<SColorConfigVariable *>(pNrx);
			std::swap(*Base.m_pVariable, *Nrx.m_pVariable);
			std::swap(Base.m_pVariable, Nrx.m_pVariable);
			break;
		}
		case SConfigVariable::VAR_STRING:
		{
			auto &Base = *static_cast<SStringConfigVariable *>(pBase);
			auto &Nrx = *static_cast<SStringConfigVariable *>(pNrx);
			std::swap_ranges(Base.m_pStr, Base.m_pStr + Base.m_MaxSize, Nrx.m_pStr);
			std::swap(Base.m_pStr, Nrx.m_pStr);
			break;
		}
		}
	}
}

void CConfigManager::ResetGameSettings()
{
	for(SConfigVariable *pVariable : m_vpGameVariables)
	{
		pVariable->ResetToOld();
	}
}

void CConfigManager::SetReadOnly(const char *pScriptName, bool ReadOnly)
{
	for(SConfigVariable *pVariable : m_vpAllVariables)
	{
		if(MatchesConfigName(pVariable->m_pScriptName, pScriptName))
		{
			pVariable->m_ReadOnly = ReadOnly;
			return;
		}
	}
	dbg_assert_failed("Invalid command for SetReadOnly: '%s'", pScriptName);
}

void CConfigManager::SetGameSettingsReadOnly(bool ReadOnly)
{
	for(SConfigVariable *pVariable : m_vpGameVariables)
	{
		pVariable->m_ReadOnly = ReadOnly;
	}
}

bool CConfigManager::Save()
{
	if(!m_pStorage || !g_Config.m_ClSaveSettings)
		return true;

	char aConfigFileTmp[IO_MAX_PATH_LENGTH];
	m_ConfigFile = m_pStorage->OpenFile(IStorage::FormatTmpPath(aConfigFileTmp, sizeof(aConfigFileTmp), m_pFilename), IOFLAG_WRITE, IStorage::TYPE_SAVE);

	if(!m_ConfigFile)
	{
		log_error("config", "ERROR: opening %s failed", aConfigFileTmp);
		return false;
	}

	m_Failed = false;

	char aLineBuf[4096];
	for(const SConfigVariable *pVariable : m_vpAllVariables)
	{
		if((pVariable->m_Flags & CFGFLAG_SAVE) == 0)
			continue;
		// A default NRX value must override a non-default Null value on reload.
		const auto *pBase = pVariable->m_Type == SConfigVariable::VAR_INT ?
			static_cast<const SIntConfigVariable *>(pVariable)->m_pLegacyBase : nullptr;
		if(!pVariable->IsDefault() || (pBase && !pBase->IsDefault()))
		{
			pVariable->Serialize(aLineBuf, sizeof(aLineBuf));
			WriteLine(aLineBuf);
		}
	}

	for(const auto &Callback : m_vCallbacks)
	{
		Callback.m_pfnFunc(this, Callback.m_pUserData);
	}

	for(const char *pCommand : m_vpUnknownCommands)
	{
		WriteLine(pCommand);
	}

	if(m_Failed)
	{
		log_error("config", "ERROR: writing to %s failed", aConfigFileTmp);
	}

	if(io_sync(m_ConfigFile) != 0)
	{
		m_Failed = true;
		log_error("config", "ERROR: synchronizing %s failed", aConfigFileTmp);
	}

	if(io_close(m_ConfigFile) != 0)
	{
		m_Failed = true;
		log_error("config", "ERROR: closing %s failed", aConfigFileTmp);
	}

	m_ConfigFile = nullptr;

	if(m_Failed)
	{
		return false;
	}

	if(!m_pStorage->RenameFile(aConfigFileTmp, m_pFilename, IStorage::TYPE_SAVE))
	{
		log_error("config", "ERROR: renaming %s to %s failed", aConfigFileTmp, m_pFilename);
		return false;
	}

	log_info("config", "saved to %s", m_pFilename);
	return true;
}

void CConfigManager::RegisterCallback(SAVECALLBACKFUNC pfnFunc, void *pUserData)
{
	m_vCallbacks.emplace_back(pfnFunc, pUserData);
}

void CConfigManager::WriteLine(const char *pLine)
{
	if(!m_ConfigFile ||
		io_write(m_ConfigFile, pLine, str_length(pLine)) != static_cast<unsigned>(str_length(pLine)) ||
		!io_write_newline(m_ConfigFile))
	{
		m_Failed = true;
	}
}

void CConfigManager::StoreUnknownCommand(const char *pCommand)
{
	m_vpUnknownCommands.push_back(m_ConfigHeap.StoreString(pCommand));
}

void CConfigManager::PossibleConfigVariables(const char *pStr, int FlagMask, POSSIBLECFGFUNC pfnCallback, void *pUserData)
{
	for(const SConfigVariable *pVariable : m_vpAllVariables)
	{
		if(pVariable->m_Flags & FlagMask)
		{
			if(str_find_nocase(pVariable->m_pScriptName, pStr))
			{
				pfnCallback(pVariable, pUserData);
			}
		}
	}
}

void CConfigManager::Con_Reset(IConsole::IResult *pResult, void *pUserData)
{
	static_cast<CConfigManager *>(pUserData)->Reset(pResult->GetString(0));
}

void CConfigManager::Con_Toggle(IConsole::IResult *pResult, void *pUserData)
{
	CConfigManager *pConfigManager = static_cast<CConfigManager *>(pUserData);
	IConsole *pConsole = pConfigManager->m_pConsole;

	const char *pScriptName = pResult->GetString(0);
	for(SConfigVariable *pVariable : pConfigManager->m_vpAllVariables)
	{
		if((pVariable->m_Flags & pConsole->FlagMask()) == 0 ||
			!MatchesConfigName(pVariable->m_pScriptName, pScriptName))
		{
			continue;
		}

		if(pVariable->m_Type == SConfigVariable::VAR_INT)
		{
			SIntConfigVariable *pIntVariable = static_cast<SIntConfigVariable *>(pVariable);
			const bool EqualToFirst = *pIntVariable->m_pVariable == pResult->GetInteger(1);
			pIntVariable->SetValue(pResult->GetInteger(EqualToFirst ? 2 : 1));
		}
		else if(pVariable->m_Type == SConfigVariable::VAR_COLOR)
		{
			SColorConfigVariable *pColorVariable = static_cast<SColorConfigVariable *>(pVariable);
			const bool EqualToFirst = *pColorVariable->m_pVariable == pResult->GetColor(1, pColorVariable->m_DarkestLighting).Pack(pColorVariable->m_DarkestLighting, pColorVariable->m_Alpha);
			const std::optional<ColorHSLA> Value = pResult->GetColor(EqualToFirst ? 2 : 1, pColorVariable->m_DarkestLighting);
			pColorVariable->SetValue(Value.value_or(ColorHSLA(0, 0, 0)).Pack(pColorVariable->m_DarkestLighting, pColorVariable->m_Alpha));
		}
		else if(pVariable->m_Type == SConfigVariable::VAR_STRING)
		{
			SStringConfigVariable *pStringVariable = static_cast<SStringConfigVariable *>(pVariable);
			const bool EqualToFirst = str_comp(pStringVariable->m_pStr, pResult->GetString(1)) == 0;
			pStringVariable->SetValue(pResult->GetString(EqualToFirst ? 2 : 1));
		}
		return;
	}

	log_error("config", "Invalid command: '%s'.", pScriptName);
}

void CConfigManager::Con_ToggleStroke(IConsole::IResult *pResult, void *pUserData)
{
	CConfigManager *pConfigManager = static_cast<CConfigManager *>(pUserData);
	IConsole *pConsole = pConfigManager->m_pConsole;

	const char *pScriptName = pResult->GetString(1);
	for(SConfigVariable *pVariable : pConfigManager->m_vpAllVariables)
	{
		if((pVariable->m_Flags & pConsole->FlagMask()) == 0 ||
			pVariable->m_Type != SConfigVariable::VAR_INT ||
			!MatchesConfigName(pVariable->m_pScriptName, pScriptName))
		{
			continue;
		}

		SIntConfigVariable *pIntVariable = static_cast<SIntConfigVariable *>(pVariable);
		pIntVariable->SetValue(pResult->GetInteger(0) == 0 ? pResult->GetInteger(3) : pResult->GetInteger(2));
		return;
	}

	log_error("config", "Invalid command: '%s'.", pScriptName);
}

IConfigManager *CreateConfigManager(const char *pFilename) { return new CConfigManager(pFilename); }
