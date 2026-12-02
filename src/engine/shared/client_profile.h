#ifndef ENGINE_SHARED_CLIENT_PROFILE_H
#define ENGINE_SHARED_CLIENT_PROFILE_H

#include <engine/shared/config.h>

namespace OpenKrx
{
inline bool g_NullStandalone = false;
inline const char *ClientName() { return g_NullStandalone ? "NullClient" : "OpenClient"; }

// Keep the saved legacy selector so existing beta profiles retain their choice.
// It selects the whole feature pipeline, including input, visuals and networking.
inline constexpr int PROFILE_KRX = 0, PROFILE_NULL = 1, PROFILE_NRX = 2;
inline constexpr const char *PROFILE_NAMES[] = {"KRX", "NullClient", "NRX"};

inline bool NullProfileActive() { return g_Config.m_OpenKrxAvoidProvider == PROFILE_NULL; }
inline bool NrxProfileActive() { return g_Config.m_OpenKrxAvoidProvider == PROFILE_NRX; }
inline bool KrxProfileActive() { return !NullProfileActive(); }
inline bool NrxFlySelected() { return NrxProfileActive() && g_Config.m_NrxFlySelected; }
inline bool KrxAvoidAgentsActive() { return KrxProfileActive() && !NrxFlySelected(); }

inline bool NullAimActive() { return NrxProfileActive() ? g_Config.m_NrxAimbot : NullProfileActive() && g_Config.m_NullAimbot; }
inline bool NrxManualDummy() { return g_Config.m_ClDummyCopyMoves || g_Config.m_ClDummyControl; }
inline bool NullSerialActive(int Slot)
{
	if(NrxProfileActive())
		return Slot != g_Config.m_ClDummy && g_Config.m_NrxDummySerial && !NrxManualDummy();
	return NullProfileActive() && (Slot == g_Config.m_ClDummy ? g_Config.m_NullSerialKiller : g_Config.m_NullSerialKillerDummy);
}

inline const char *SettingsFilename() { return g_NullStandalone ? CONFIG_FILE : OPENCLIENT_CONFIG_FILE; }
inline int &ProfilePredictionMargin()
{
	return !g_NullStandalone && NullProfileActive() ? g_Config.m_NullPredictionMargin : g_Config.m_ClPredictionMargin;
}
}

#endif
