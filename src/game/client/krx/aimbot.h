#ifndef GAME_CLIENT_KRX_AIMBOT_H
#define GAME_CLIENT_KRX_AIMBOT_H

#include <base/vmath.h>

#include <engine/shared/protocol.h>

#include <generated/protocol.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class IEngine;
class CGameClient;
class CGameWorld;

namespace OpenKrx
{
	struct CAimbotWeaponSettings
	{
		bool m_Enabled = false;
		int m_Fov = 30;
		int m_Priority = 0;
		bool m_Silent = true;
		bool m_IgnoreFriends = false;
	};

	struct CAimbotSettings
	{
		bool m_Enabled = false;
		bool m_AutoHook = false;
		bool m_AutoShoot = false;
		bool m_PerfectSilent = false;
		CAimbotWeaponSettings m_Hook{true, 30, 0, true, false};
		std::array<CAimbotWeaponSettings, NUM_WEAPONS> m_aWeapons{};
		bool m_Advanced = false;
		int m_Accuracy = 8;
		int m_ShotPercentage = 100;
		int m_MinShootLength = 1;
		int m_MaxShootLength = 8;
		bool m_GrenadeMovePrediction = false;
		// Retained for source compatibility. Original aimbot evaluates the
		// post-Avoid input without an additional synthetic-hook exclusion.
		bool m_HookIsAutomated = false;
	};

	struct CAimbotDecision
	{
		CNetObj_PlayerInput m_Input{};
		bool m_ChangeVisibleAim = false;
		vec2 m_VisibleAim{};
		int m_HookTarget = -1;
		int m_WeaponTarget = -1;
	};

	class CAimbot
	{
	public:
		CAimbot();
		~CAimbot();
		void OnReset();
		bool OwnsPendingFire(int Fire, int ClientId, int Slot) const;
		void ReleaseOwnedInput(CNetObj_PlayerInput &Input, int ClientId, int Slot, bool PhysicalFire, bool PhysicalHook);
		void ResetTasAim()
		{
			m_HookAim = {};
			m_HookAcquired = false;
			m_AutoHookIssued = false;
			m_FireLength = 0;
			m_FireCounter = -1;
			m_OwnerClientId = m_OwnerSlot = -1;
		}
		void SetJobEngine(IEngine *pEngine) { m_pJobEngine = pEngine; }
		void SetSettings(const CAimbotSettings &Settings) { m_CachedSettings = Settings; }
		CAimbotDecision AdjustInput(CGameClient *pGameClient, CNetObj_PlayerInput Input,
			int ClientId, vec2 PhysicalMouse, const CAimbotSettings &Settings);
		CAimbotDecision SearchWorld(const CGameWorld &Source, CNetObj_PlayerInput Input,
			int ClientId, vec2 PhysicalMouse, const CAimbotSettings &Settings,
			float MouseRadius = 400.0f, bool TeamPlay = false,
			const std::array<bool, MAX_CLIENTS> *pFriends = nullptr);
		// Source must be an owned speculative world: selection prunes it in place.
		std::optional<vec2> FindDragAim(CGameWorld &Source, int ClientId,
			CGameClient *pGameClient, vec2 PhysicalMouse, const CNetObj_PlayerInput *pDummyInput = nullptr) const;

		int HookTarget() const { return m_HookTarget; }
		int WeaponTarget() const { return m_WeaponTarget; }

	private:
		IEngine *m_pJobEngine = nullptr;
		struct CTarget
		{
			int m_ClientId;
			bool m_Frozen;
			vec2 m_Position;
			vec2 m_Difference;
			bool m_Friend;
		};
		CAimbotDecision Search(const CGameWorld &Source, CGameClient *pGameClient,
			CNetObj_PlayerInput Input, int ClientId, vec2 PhysicalMouse,
			const CAimbotSettings &Settings, float MouseRadius, bool TeamPlay,
			const std::array<bool, MAX_CLIENTS> *pFriends);
		std::vector<CTarget> m_vCachedTargets;
		std::unique_ptr<CGameWorld> m_pTargetWorld;
		void CollectTargets(CGameWorld &World, CGameClient *pGameClient, bool TeamPlay,
			const std::array<bool, MAX_CLIENTS> *pFriends);
		void SelectTargets(CGameWorld &World, int ClientId, CGameClient *pGameClient, vec2 Mouse,
			const CAimbotSettings &Settings, bool TeamPlay);
		void PruneTargets(CGameWorld &World);
		CAimbotSettings m_CachedSettings{};
		int m_HookTarget = -1;
		int m_WeaponTarget = -1;
		int m_WeaponFov = 0;
		int m_ClientId = -1;
		vec2 m_HookAim{};
		bool m_HookAcquired = false;
		bool m_AutoHookIssued = false;
		int m_FireLength = 0;
		int m_FireCounter = -1;
		int m_OwnerClientId = -1;
		int m_OwnerSlot = -1;
	};

} // namespace OpenKrx

#endif
