// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_AVOID_MODES_H
#define GAME_CLIENT_NULL_AVOID_MODES_H
#include <array>
#include <string>
#include <vector>
class IConfigManager;

// Saved tuning banks. The active bank is mirrored into the existing planner
// config, so God/Boost/Overdrive use exactly the established physics engine.
class CNullAvoidModes
{
public:
	enum { LEGIT, BOOST, OVERDRIVE, GOD, COUNT };
	// PreferLive lets edits made while another provider was active win over a
	// bank that was initialized before the edit (e.g. a session started in NRX).
	void Sync(bool PreferLive = false);
	void ResetMode();
	bool ResetField(const char *pName);
	void SaveConfig(IConfigManager *pConfig);
	void Forget() { m_Initialized = false; ++m_Revision; }
	unsigned Revision() const { return m_Revision; }
	static int DefaultValue(int Mode, const char *pName);
private:
	void Initialize(bool PreferLive = false);
	void Store();
	void Apply();
	bool m_Initialized = false;
	int m_Active = GOD;
	unsigned m_Revision = 0;
	std::array<std::vector<int>, COUNT> m_Values;
	std::array<std::string, COUNT> m_Stored;
};
#endif
