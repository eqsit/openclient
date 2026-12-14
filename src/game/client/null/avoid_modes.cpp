// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "avoid_modes.h"
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>
#include <engine/config.h>
#include <base/str.h>
#include <algorithm>
#include <charconv>
#include <string_view>

namespace {
struct SField { int CConfig::*m_pValue; const char *m_pName; int m_Default, m_Min, m_Max; };
const SField s_aFields[] = {
#define AVOID_FIELD(Name, Script, Default, Min, Max) {&CConfig::m_##Name, #Script, Default, Min, Max},
#include "avoid_mode_fields.h"
#undef AVOID_FIELD
};
char *Bank(int Mode)
{
	return Mode == CNullAvoidModes::GOD ? g_Config.m_NullAvoidGodSettings :
		Mode == CNullAvoidModes::BOOST ? g_Config.m_NullAvoidBoostSettings : g_Config.m_NullAvoidOverdriveSettings;
}
}

int CNullAvoidModes::DefaultValue(int Mode, const char *pName)
{
	int Value = 0;
	for(const auto &Field : s_aFields)
		if(str_comp(Field.m_pName, pName) == 0) Value = Field.m_Default;
	if(Mode != BOOST && Mode != OVERDRIVE) return Value;
	const auto Override = [&](const char *pField, int Boost, int Overdrive) {
		if(str_comp(pField, pName) == 0) Value = Mode == BOOST ? Boost : Overdrive;
	};
	Override("null_godmode_grace", 1, 2);
	Override("null_godmode_horizon", 25, 32);
	Override("null_godmode_hysteresis", 10, 12);
	Override("null_godmode_react", 11, 13);
	Override("null_godmode_freeze_cost", 9000, 15000);
	Override("null_godmode_plan_horizon", 8, 9);
	Override("null_godmode_commitment", 1600, 1500);
	Override("null_godmode_deviation", 300, 250);
	if(Mode == BOOST)
	{
		Override("null_godmode_veto_ticks", 2, 2);
		Override("null_godmode_hook_cost", 1300, 1300);
		Override("null_godmode_hook_age", 20, 20);
		Override("null_godmode_air_jump", 7000, 7000);
		Override("null_godmode_hold", 10, 10);
	}
	return Value;
}

void CNullAvoidModes::Initialize(bool PreferLive)
{
	m_Active = std::clamp(g_Config.m_NullAvoidMode, int(LEGIT), int(GOD));
	g_Config.m_NullAvoidMode = m_Active;
	for(int Mode : {BOOST, OVERDRIVE, GOD})
	{
		auto &Values = m_Values[Mode];
		Values.clear();
		for(const auto &Field : s_aFields)
			Values.push_back(DefaultValue(Mode, Field.m_pName));
		const std::string_view Saved(Bank(Mode));
		if(Saved.empty() && Mode == GOD && m_Active == GOD)
			for(size_t i = 0; i < Values.size(); ++i)
				Values[i] = std::clamp(g_Config.*s_aFields[i].m_pValue, s_aFields[i].m_Min, s_aFields[i].m_Max);
		else if(Saved.starts_with("1:"))
		{
			auto Parsed = Values;
			size_t At = 2, Index = 0;
			bool Valid = true;
			while(At < Saved.size())
			{
				const size_t End = Saved.find(',', At);
				const size_t Stop = End == std::string_view::npos ? Saved.size() : End;
				int Value;
				const auto Result = std::from_chars(Saved.data() + At, Saved.data() + Stop, Value);
				if(Result.ec != std::errc() || Result.ptr != Saved.data() + Stop || Index >= Parsed.size()) { Valid = false; break; }
				Parsed[Index] = std::clamp(Value, s_aFields[Index].m_Min, s_aFields[Index].m_Max);
				++Index;
				At = Stop + 1;
			}
			if(Valid && Index > 0) Values = std::move(Parsed);
		}
	}
	if(PreferLive && m_Active != LEGIT)
		for(size_t i = 0; i < std::size(s_aFields); ++i)
			m_Values[m_Active][i] = std::clamp(g_Config.*s_aFields[i].m_pValue, s_aFields[i].m_Min, s_aFields[i].m_Max);
	m_Initialized = true;
	Apply();
	Store();
	++m_Revision;
}

void CNullAvoidModes::Apply()
{
	if(m_Active == LEGIT) return;
	for(size_t i = 0; i < std::size(s_aFields); ++i) g_Config.*s_aFields[i].m_pValue = m_Values[m_Active][i];
}

void CNullAvoidModes::Store()
{
	for(int Mode : {BOOST, OVERDRIVE, GOD})
	{
		std::string Saved = "1:";
		for(size_t i = 0; i < m_Values[Mode].size(); ++i)
		{
			if(i) Saved += ',';
			Saved += std::to_string(m_Values[Mode][i]);
		}
		str_copy(Bank(Mode), Saved.c_str(), 1024);
		m_Stored[Mode] = Saved;
	}
}

void CNullAvoidModes::Sync(bool PreferLive)
{
	if(!m_Initialized) { Initialize(PreferLive); return; }
	for(int Mode : {BOOST, OVERDRIVE, GOD})
		if(m_Stored[Mode] != Bank(Mode)) { Initialize(PreferLive); return; }
	bool Changed = false;
	if(m_Active != LEGIT)
		for(size_t i = 0; i < std::size(s_aFields); ++i)
		{
			const int Value = std::clamp(g_Config.*s_aFields[i].m_pValue, s_aFields[i].m_Min, s_aFields[i].m_Max);
			Changed |= Value != m_Values[m_Active][i];
			m_Values[m_Active][i] = Value;
		}
	const int Next = std::clamp(g_Config.m_NullAvoidMode, int(LEGIT), int(GOD));
	g_Config.m_NullAvoidMode = Next;
	if(Next != m_Active) { m_Active = Next; Apply(); ++m_Revision; }
	if(Changed) Store();
}

bool CNullAvoidModes::ResetField(const char *pName)
{
	Sync();
	if(m_Active == LEGIT) return false;
	for(size_t i = 0; i < std::size(s_aFields); ++i)
		if(str_comp(pName, s_aFields[i].m_pName) == 0)
		{
			m_Values[m_Active][i] = DefaultValue(m_Active, pName);
			Apply(); Store(); return true;
		}
	return false;
}

void CNullAvoidModes::ResetMode()
{
	Sync();
	if(m_Active == LEGIT) { g_Config.m_NullAvoidLegitHook = 0; return; }
	for(size_t i = 0; i < std::size(s_aFields); ++i) m_Values[m_Active][i] = DefaultValue(m_Active, s_aFields[i].m_pName);
	Apply(); Store(); ++m_Revision;
}

void CNullAvoidModes::SaveConfig(IConfigManager *pConfig)
{
	// In NRX the normal serializer already saved both sets of banks under
	// their own names. Never append the active NRX values as Null overrides.
	if(OpenKrx::NrxProfileActive())
		return;
	Sync();
	char aLine[1200];
	// Written after ordinary variables: older clients ignore the bank keys and
	// receive God tuning, while this client restores its selected bank on load.
	for(size_t i = 0; i < std::size(s_aFields); ++i)
	{
		str_format(aLine, sizeof(aLine), "%s %d", s_aFields[i].m_pName, m_Values[GOD][i]);
		pConfig->WriteLine(aLine);
	}
	for(int Mode : {BOOST, OVERDRIVE, GOD})
	{
		const char *pName = Mode == GOD ? "null_avoid_god_settings" : Mode == BOOST ? "null_avoid_boost_settings" : "null_avoid_overdrive_settings";
		str_format(aLine, sizeof(aLine), "%s \"%s\"", pName, Bank(Mode));
		pConfig->WriteLine(aLine);
	}
}
