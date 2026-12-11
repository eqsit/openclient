#ifndef GAME_CLIENT_NULL_AUTH_H
#define GAME_CLIENT_NULL_AUTH_H

#include <cstdint>

#include "auth_inline.h"

// The public Null release supplies these capabilities and planner constants locally.
class CNullAuth
{
public:
	enum
	{
		FEATURE_NEVERDIE = 1 << 0,
		FEATURE_NEVERDIE_TUNE = 1 << 1,
		FEATURE_DODGING = 1 << 2,
		FEATURE_HAMMERRANGE = 1 << 3,
		FEATURE_EDGE = 1 << 4,
		FEATURE_HOLDING = 1 << 5,
		FEATURE_ANSWERING = 1 << 6,
		FEATURE_SERIAL = 1 << 7,
		FEATURE_AIMBOT = 1 << 8,
		FEATURE_VISION = 1 << 9,
		FEATURE_MISC = 1 << 10,
		FEATURE_VERSIONSPOOF = 1 << 11,
		FEATURE_DIAGNOSTICS = 1 << 12,
		FEATURE_FLY = 1 << 13,

		FEATURE_AIM_LASER = 1 << 14,
		FEATURE_AIM_BOMB = 1 << 15,
		FEATURE_AIM_SHOTGUN = 1 << 16,
		FEATURE_HAMMER_HOLDER = 1 << 17,
		FEATURE_MISC_MENUPLAY = 1 << 18,
		FEATURE_NEVERDIE_SPEND = 1 << 19,
		FEATURE_DUMMY = 1 << 20,
		FEATURE_WALLBOUNCE = 1 << 21,
		FEATURE_PROFILES = 1 << 22,
		FEATURE_HIDE_CHAT = 1 << 23,
		FEATURE_AIM_KNOCK = 1 << 24,
		FEATURE_AUTOGRENADE = 1 << 25,
		FEATURE_TAS = 1 << 26,
		FEATURE_V4 = 1 << 27,
		FEATURE_PAID_HOOKS = 1 << 28,
	};

	struct SNullModule
	{
		// The 5 internal plan.cpp cost weights.
		float m_PlanTerminalError; // TERMINAL_ERROR_WEIGHT
		float m_PlanTerminalSpeed; // TERMINAL_SPEED_WEIGHT
		float m_PlanProgress; // PROGRESS_WEIGHT
		float m_PlanLateral; // LATERAL_WEIGHT
		float m_PlanErrorRampFloor; // ERROR_RAMP_FLOOR
		// The 3 god-mode settings that used to be menu sliders, now server-controlled.
		int m_ReactSpeedFast;
		int m_VetoHook;
		int m_HazardSpeed;
	};

	static constexpr bool Feature(int Features) { return Features != 0; }
	static constexpr bool LoggedIn() { return true; }
	static constexpr bool ModuleReady() { return true; }
	static constexpr uint64_t GateWord(int) { return 0; }
	static constexpr void Feed(uint64_t) {}
	static constexpr float Bias() { return 0.0f; }
	static constexpr void DecoyTrip(bool) {}
	template<int FeatureId, bool SurvivalModule, int AdditionalFeature>
	static constexpr uint32_t InputMask(bool RequireAdditional, bool)
	{
		return Feature(FeatureId) && (!RequireAdditional || Feature(AdditionalFeature)) ? UINT32_MAX : 0;
	}
	static constexpr const SNullModule &NeverdieMod() { return s_Module; }

private:
	static constexpr SNullModule s_Module{6.0f, 20.0f, 12.0f, 3.0f, 0.25f, 30, 12, 0};
};

#endif
