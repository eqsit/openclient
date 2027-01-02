#include "rocket_save.h"
#include "simulation.h"

#include <base/dbg.h>
#include <base/str.h>
#include <base/vmath.h>

#include <engine/serverbrowser.h>
#include <engine/shared/client_profile.h>
#include <engine/shared/config.h>

#include <game/client/avoid/avoid.h>
#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>
#include <game/client/prediction/entities/projectile.h>
#include <game/client/prediction/gameworld.h>
#include <game/client/projectile_data.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace OpenKrx
{
	int RandomReleaseModulo()
	{
		thread_local std::random_device s_Seed;
		std::mt19937 Generator(s_Seed());
		// Multiply-high bounded draw. For five buckets the rejection threshold is one.
		uint64_t Product;
		do
			Product = static_cast<uint64_t>(Generator()) * 5;
		while(static_cast<uint32_t>(Product) == 0);
		return 1 + static_cast<int>(Product >> 32);
	}

	bool IsKrxFng(CGameClient *pGameClient)
	{
		if(!pGameClient->m_Snap.m_pLocalInfo)
			return false;
		return pGameClient->m_GameWorld.m_WorldConfig.m_IsFNG ||
		       str_find(pGameClient->Client()->ServerInfo().m_aGameType, "fng") != nullptr;
	}

	void ConfigureKrxWeaponPrediction(CGameClient *pGameClient, CGameWorld &World, int ClientId)
	{
		World.m_WorldConfig.m_IsFNG = IsKrxFng(pGameClient);
		World.m_WorldConfig.m_KrxAimLaserReach = pGameClient->m_aTuning[0].m_LaserReach < 2.0f ||
				pGameClient->m_aTuning[1].m_LaserReach < 2.0f ? 800.0f : 0.0f;
		if(World.m_WorldConfig.m_IsFNG)
			if(auto *pCharacter = World.GetCharacterById(ClientId))
			{
				auto Core = pCharacter->GetCore();
				Core.m_HammerHitDisabled = false;
				pCharacter->SetCore(Core);
			}
	}

	namespace
	{
		void PrepareRocketWorld(CGameClient *pGameClient, CGameWorld &World)
		{
			World.CopyWorldIsolated(&pGameClient->KrxPredictedWorld());
			ConfigureKrxWeaponPrediction(pGameClient, World, pGameClient->m_aLocalIds[g_Config.m_ClDummy]);
			World.m_WorldConfig.m_PredictTiles = true;
			World.m_WorldConfig.m_PredictFreeze = 1;
			World.m_WorldConfig.m_PredictWeapons = true;
			World.m_WorldConfig.m_PredictDDRace = true;
			World.m_WorldConfig.m_KrxPrediction = true;
			World.m_WorldConfig.m_KrxAvoidDeath = g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 2 && g_Config.m_AvoidBlatantDeath;
			World.m_WorldConfig.m_KrxAvoidTeles = g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 2 && g_Config.m_AvoidBlatantTeles;
			World.m_WorldConfig.m_KrxExplosionStrengthValid = true;
			World.m_WorldConfig.m_KrxExplosionStrength = pGameClient->m_aTuning[g_Config.m_ClDummy].m_ExplosionStrength;
		}

		bool ObservedGrenade(CGameClient *pGameClient, int ClientId, int AttackTick)
		{
			auto &World = pGameClient->KrxGameWorld();
			if(pGameClient->m_Tas.Active())
			{
				for(auto *pEntity = World.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEntity; pEntity = pEntity->TypeNext())
				{
					const auto *pProjectile = static_cast<const CProjectile *>(pEntity);
					if(pProjectile->GetOwner() == ClientId && pProjectile->GetStartTick() == AttackTick && pProjectile->GetData().m_Type == WEAPON_GRENADE)
						return true;
				}
				return false;
			}
			for(const auto &Entity : pGameClient->SnapEntities())
			{
				const int Type = Entity.m_Item.m_Type;
				if(Type != NETOBJTYPE_PROJECTILE && Type != NETOBJTYPE_DDRACEPROJECTILE && Type != NETOBJTYPE_DDNETPROJECTILE)
					continue;
				const auto Data = ExtractProjectileInfo(Type, Entity.m_Item.m_pData, &World, Entity.m_pDataEx);
				if(Data.m_Type == WEAPON_GRENADE && Data.m_Owner == ClientId && Data.m_StartTick == AttackTick)
					return true;
			}
			return false;
		}

		bool InAttackCooldown(const CGameWorld &World, const CCharacter &Character, int AttackTick, bool ConfirmedGrenade)
		{
			if(AttackTick <= 0)
				return false;
			const auto &Tuning = *World.GetTuning(Character.GetOverriddenTuneZone());
			float Delay = Tuning.GetWeaponFireDelayMilliseconds(WEAPON_GRENADE);
			if(!ConfirmedGrenade)
			{
				// The snapshot has one attack tick for all weapons. The current
				// weapon may have changed after that attack.
				Delay = std::max(Delay, (float)Tuning.m_HammerHitFireDelay);
				for(int Weapon = WEAPON_HAMMER; Weapon < WEAPON_NINJA; ++Weapon)
					Delay = std::max(Delay, Tuning.GetWeaponFireDelayMilliseconds(Weapon));
			}
			return World.GameTick() - AttackTick < (int)(Delay * World.GameTickSpeed() / 1000.0f);
		}

		// Translate the reference's 44-byte scored-input sort (2b9390/2b8e20).
		// GCC's std::sort permutes equal lifetimes differently, changing shot angles.
		// The scan has at most 65 entries; the reference's median-of-nine partition
		// and stable insertion sort for <=32 entries cover this bounded input.
		template<typename T>
		void Median3(T &First, T &Middle, T &Last)
		{
			if(Middle.m_Life > First.m_Life)
				std::swap(Middle, First);
			if(Last.m_Life > Middle.m_Life)
			{
				std::swap(Last, Middle);
				if(Middle.m_Life > First.m_Life)
					std::swap(Middle, First);
			}
		}

		template<typename It>
		std::pair<It, It> Partition(It First, It Last)
		{
			It Middle = First + (Last - First) / 2;
			It Final = Last - 1;
			if(Last - First > 41)
			{
				const auto Step = (Last - First) / 8;
				Median3(*First, *(First + Step), *(First + 2 * Step));
				Median3(*(Middle - Step), *Middle, *(Middle + Step));
				Median3(*(Final - 2 * Step), *(Final - Step), *Final);
				Median3(*(First + Step), *Middle, *(Final - Step));
			}
			else
				Median3(*First, *Middle, *Final);
			It PivotFirst = Middle, PivotLast = Middle + 1;
			while(First < PivotFirst && (PivotFirst - 1)->m_Life == PivotFirst->m_Life)
				--PivotFirst;
			while(PivotLast < Last && PivotLast->m_Life == PivotFirst->m_Life)
				++PivotLast;
			It GreaterFirst = PivotLast, GreaterLast = PivotFirst;
			for(;;)
			{
				for(; GreaterFirst < Last; ++GreaterFirst)
				{
					if(PivotFirst->m_Life > GreaterFirst->m_Life)
						continue;
					if(GreaterFirst->m_Life > PivotFirst->m_Life)
						break;
					if(PivotLast != GreaterFirst)
						std::iter_swap(PivotLast, GreaterFirst);
					++PivotLast;
				}
				for(; First < GreaterLast; --GreaterLast)
				{
					const It Previous = GreaterLast - 1;
					if(Previous->m_Life > PivotFirst->m_Life)
						continue;
					if(PivotFirst->m_Life > Previous->m_Life)
						break;
					if(--PivotFirst != Previous)
						std::iter_swap(PivotFirst, Previous);
				}
				if(GreaterLast == First && GreaterFirst == Last)
					return {PivotFirst, PivotLast};
				if(GreaterLast == First)
				{
					if(PivotLast != GreaterFirst)
						std::iter_swap(PivotFirst, PivotLast);
					++PivotLast;
					std::iter_swap(PivotFirst, GreaterFirst);
					++PivotFirst;
					++GreaterFirst;
				}
				else if(GreaterFirst == Last)
				{
					if(--GreaterLast != --PivotFirst)
						std::iter_swap(GreaterLast, PivotFirst);
					std::iter_swap(PivotFirst, --PivotLast);
				}
				else
				{
					std::iter_swap(GreaterFirst, --GreaterLast);
					++GreaterFirst;
				}
			}
		}

		template<typename It>
		void ReferenceSort(It First, It Last)
		{
			while(Last - First > 32)
			{
				const auto [PivotFirst, PivotLast] = Partition(First, Last);
				if(PivotFirst - First < Last - PivotLast)
				{
					ReferenceSort(First, PivotFirst);
					First = PivotLast;
				}
				else
				{
					ReferenceSort(PivotLast, Last);
					Last = PivotFirst;
				}
			}
			if(First == Last)
				return;
			for(It Current = First + 1; Current != Last; ++Current)
			{
				auto Value = *Current;
				It Hole = Current;
				while(Hole != First && Value.m_Life > (Hole - 1)->m_Life)
				{
					*Hole = *(Hole - 1);
					--Hole;
				}
				*Hole = Value;
			}
		}

		bool Frozen(const CCharacter *pCharacter)
		{
			return !pCharacter || pCharacter->m_FreezeTime > 0 || pCharacter->Core()->m_DeepFrozen || pCharacter->Core()->m_IsInFreeze;
		}

		void Tick(CGameWorld &World, int ClientId, const CNetObj_PlayerInput &Input)
		{
			if(auto *pCharacter = World.GetCharacterById(ClientId))
			{
				pCharacter->OnDirectInput(&Input);
				++World.m_GameTick;
				pCharacter->OnPredictedInput(&Input);
				World.Tick();
			}
		}

		// 0x1402b6760 probes CheckTicks+1 steps and uses a different absent-character
		// sentinel (-1) from Blatant's constant-life helper (-5).
		int Life(CGameWorld &World, int ClientId, const CNetObj_PlayerInput &Input, int CheckTicks)
		{
			World.m_WorldConfig.m_KrxPrediction = true;
			if(!World.GetCharacterById(ClientId))
				return -1;
			for(int Step = 0; Step <= CheckTicks; ++Step)
			{
				Tick(World, ClientId, Input);
				if(Frozen(World.GetCharacterById(ClientId)))
					return Step;
			}
			return 9999;
		}

		class CWorldRocketProbe final : public IRocketSaveProbe
		{
			const CGameWorld &m_Source;
			int m_ClientId;
			int m_ReleaseModulo;
			int m_ReleaseClock;
			const CImmediateWeaponSwitch *m_pImmediateSwitch;

		public:
			CWorldRocketProbe(const CGameWorld &Source, int ClientId, int ReleaseModulo = 0, int ReleaseClock = 0,
				const CImmediateWeaponSwitch *pImmediateSwitch = nullptr) :
				m_Source(Source), m_ClientId(ClientId), m_ReleaseModulo(ReleaseModulo), m_ReleaseClock(ReleaseClock),
				m_pImmediateSwitch(pImmediateSwitch) {}

			int DangerLife(const CNetObj_PlayerInput &CurrentInput, const CNetObj_PlayerInput &ShotInput) const override
			{
				CGameWorld Danger;
				Danger.CopyWorldIsolated(&m_Source);
				Danger.m_WorldConfig.m_KrxPrediction = true;
				// Only this danger world is stripped. Rescue probes retain projectiles,
				// lasers and other tees because they can affect a grenade's outcome.
				for(CEntity *pEntity = Danger.FindFirst(CGameWorld::ENTTYPE_PROJECTILE); pEntity;)
				{
					CEntity *pNext = pEntity->TypeNext();
					delete pEntity;
					pEntity = pNext;
				}
				for(int Id = 0; Id < MAX_CLIENTS; ++Id)
				{
					auto *pCharacter = Danger.GetCharacterById(Id);
					// KRX also preserves the other local tee (predicted dummy):
					// 2ba473 skips character+0x98, the IsLocal field written by
					// CCharacter::Read at 2195fd. Removing it changes danger
					// prediction while the full rescue search still contains it.
					if(pCharacter && Id != m_ClientId && !pCharacter->m_IsLocal)
						delete pCharacter;
				}
				Tick(Danger, m_ClientId, CurrentInput);
				return Life(Danger, m_ClientId, ShotInput, 10);
			}

			int ShotLife(const CNetObj_PlayerInput &ShotInput) const override
			{
				CGameWorld Shot;
				Shot.CopyWorldIsolated(&m_Source);
				// The ordinary scan ranks survival under a fixed input. Only the
				// immediate switch, manual rescue and boost extensions model a timed grenade pulse.
				if(m_ReleaseModulo == 0)
					return Life(Shot, m_ClientId, ShotInput, 21);
				Shot.m_WorldConfig.m_KrxPrediction = true;
				const auto *pCharacter = Shot.GetCharacterById(m_ClientId);
				if(!pCharacter)
					return -1;
				const int PreviousAttack = pCharacter->GetAttackTick();
				auto Input = ShotInput;
				Input.m_WantedWeapon = WEAPON_GRENADE + 1;
				if(m_pImmediateSwitch)
					m_pImmediateSwitch->Apply(Input);
				bool Fired = false;
				for(int Step = 0; Step <= 21; ++Step)
				{
					if(Step > 0 && CRocketSave::ShouldReleaseFire(m_ReleaseClock + Step, m_ReleaseModulo, Input.m_Fire))
						Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
					Tick(Shot, m_ClientId, Input);
					pCharacter = Shot.GetCharacterById(m_ClientId);
					Fired |= pCharacter && pCharacter->GetActiveWeapon() == WEAPON_GRENADE && pCharacter->GetAttackTick() != PreviousAttack;
					if(Step == 0 && m_pImmediateSwitch && !Fired)
						return -1;
					if(Frozen(pCharacter))
						return Fired ? Step : -1;
				}
				return Fired ? 9999 : -1;
			}

			int NoShotLife(const CNetObj_PlayerInput &Input) const override
			{
				CGameWorld ExistingOnly;
				ExistingOnly.CopyWorldIsolated(&m_Source);
				if(auto *pLocal = ExistingOnly.GetCharacterById(m_ClientId))
					pLocal->SetWeaponAmmo(WEAPON_GRENADE, 0);
				return Life(ExistingOnly, m_ClientId, Input, 21);
			}
		};

		// A hook takes its aim only at launch. Check both the intended
		// separation and a one-tick slip, using the actual fire pulse.
		bool SplitSurvives(const CGameWorld &Source, int ClientId, CNetObj_PlayerInput Hook,
			const CNetObj_PlayerInput &Shot, bool HookFirst, int Delay)
		{
			CGameWorld World;
			World.CopyWorldIsolated(&Source);
			auto *pLocal = World.GetCharacterById(ClientId);
			const int Attack = pLocal->GetAttackTick();
			const int FireAt = HookFirst ? Delay : 0;
			const int HookAt = HookFirst ? 0 : Delay;
			// Count the full rescue horizon from the shot, even when delayed.
			for(int Step = 0; Step <= 21 + FireAt; ++Step)
			{
				auto Sample = Step < FireAt ? Hook : Shot;
				Sample.m_Hook = Step >= HookAt;
				if(Step > FireAt)
				{
					Sample.m_Fire = (Shot.m_Fire + 1) & INPUT_STATE_MASK;
					Sample.m_TargetX = Hook.m_TargetX;
					Sample.m_TargetY = Hook.m_TargetY;
				}
				Tick(World, ClientId, Sample);
				pLocal = World.GetCharacterById(ClientId);
				if(Frozen(pLocal))
					return false;
				if(Step == FireAt && (pLocal->GetAttackTick() == Attack || pLocal->GetActiveWeapon() != WEAPON_GRENADE))
					return false;
				if(Step == HookAt && pLocal->Core()->m_HookState == HOOK_IDLE)
					return false;
			}
			return true;
		}

		enum class ERescueOrder { TOGETHER, HOOK_FIRST, SHOT_FIRST };

		ERescueOrder RescueOrder(const CGameWorld &Source, int ClientId, const CNetObj_PlayerInput &Hook,
			CNetObj_PlayerInput &Shot, float Radius)
		{
			const auto Start = std::chrono::steady_clock::now();
			// Interleave coarse and fine directions. Preserve the native shot
			// on timeout or if neither sequence clears the full horizon.
			for(bool HookFirst : {true, false})
			{
				const auto Deadline = Start + std::chrono::microseconds(HookFirst ? 850 : 1500);
				auto Trial = Shot;
				for(int i = -1; i < 32; ++i)
				{
					if(std::chrono::steady_clock::now() >= Deadline)
						break;
					if(i >= 0)
					{
						const float Angle = ((i % 16) * 2 + i / 16) * pi / 16.f;
						Trial.m_TargetX = (int)(std::cos(Angle) * Radius);
						Trial.m_TargetY = (int)(std::sin(Angle) * Radius);
					}
					if(SplitSurvives(Source, ClientId, Hook, Trial, HookFirst, 1) &&
						SplitSurvives(Source, ClientId, Hook, Trial, HookFirst, 2))
					{
						Shot = Trial;
						return HookFirst ? ERescueOrder::HOOK_FIRST : ERescueOrder::SHOT_FIRST;
					}
				}
			}
			return ERescueOrder::TOGETHER;
		}
	}

	bool RocketShotReady(const CCharacter *pPredicted, const CCharacter *pAuthoritative)
	{
		for(const auto *pCharacter : {pPredicted, pAuthoritative})
		{
			if(!pCharacter || pCharacter->GetActiveWeapon() != WEAPON_GRENADE ||
				pCharacter->DiagnosticReloadTimer() != 0 || pCharacter->DiagnosticNumInputs() < 2 ||
				pCharacter->m_FreezeTime > 0 || pCharacter->Core()->m_DeepFrozen || pCharacter->Core()->m_LiveFrozen ||
				!pCharacter->Core()->m_aWeapons[WEAPON_GRENADE].m_Got ||
				pCharacter->Core()->m_aWeapons[WEAPON_GRENADE].m_Ammo == 0)
				return false;
		}
		return true;
	}

	CRocketSaveDecision CRocketSave::RequireReadyShot(CRocketSaveDecision Decision, const CNetObj_PlayerInput &Original, bool Ready)
	{
		if(Ready || !Decision.m_Fired)
			return Decision;
		// Prepare the weapon without firing the wrong weapon or jumping early.
		Decision.m_Input = Original;
		Decision.m_Input.m_WantedWeapon = WEAPON_GRENADE + 1;
		Decision.m_Fired = false;
		Decision.m_KeptManualJump = false;
		return Decision;
	}

	bool IsKrxCharacterFrozen(CGameClient *pGameClient, int ClientId)
	{
		if(ClientId == -1)
			ClientId = pGameClient->m_aLocalIds[g_Config.m_ClDummy];
		if(ClientId < 0 || ClientId >= MAX_CLIENTS)
			return false;
		auto &Authoritative = pGameClient->KrxGameWorld();
		const auto *pCharacter = Authoritative.GetCharacterById(ClientId);
		if(!pCharacter)
			return false;
		// 2b43a0 reads game type; 2b4310 reads the adjacent server *name*.
		// Their different fields are significant on FNG and non-DDNet servers.
		const bool NamedDDNet = str_find(pGameClient->Client()->ServerInfo().m_aName, "DDNet") != nullptr;
		return CRocketSave::FrozenGate(IsKrxFng(pGameClient), NamedDDNet, pCharacter->m_FreezeTime,
			pCharacter->Core()->m_DeepFrozen, pCharacter->Core()->m_IsInFreeze,
			pGameClient->m_Snap.m_aCharacters[ClientId].m_Cur.m_Weapon);
	}

	CRocketSaveDecision CRocketSave::Search(const IRocketSaveProbe &Probe, CNetObj_PlayerInput Input, float MouseRadius)
	{
		CRocketSaveDecision Result;
		Result.m_Input = Input;
		if((Input.m_Fire & 1) != 0)
			return Result;
		CNetObj_PlayerInput Shot = Input;
		++Shot.m_Fire;
		Result.m_BaselineLife = Probe.DangerLife(Input, Shot);
		if(Result.m_BaselineLife >= 7)
			return Result;
		return SearchShots(Probe, Input, MouseRadius, Result.m_BaselineLife);
	}

	CRocketSaveDecision CRocketSave::SearchShots(const IRocketSaveProbe &Probe, CNetObj_PlayerInput Input, float MouseRadius, int BaselineLife)
	{
		CRocketSaveDecision Result;
		Result.m_Input = Input;
		Result.m_BaselineLife = BaselineLife;
		auto Shot = Input;
		++Shot.m_Fire;
		Result.m_Triggered = true;
		Result.m_Input.m_WantedWeapon = WEAPON_GRENADE + 1;
		struct CScored
		{
			CNetObj_PlayerInput m_Input;
			int m_Life;
		};
		std::vector<CScored> vCandidates;
		// Keep floating-point accumulation and the inclusive final bound: the
		// original increments by float pi/32, rather than using an integer index.
		constexpr float STEP = 0.09817477315664291f;
		constexpr float END = 6.2831854820251465f;
		for(float Angle = 0.0f; Angle <= END; Angle += STEP)
		{
			const vec2 Ray(std::cos(Angle), std::sin(Angle));
			// 2ba64e/652 divide each component directly before integer truncation.
			const vec2 Direction = normalize_pre_length(Ray, length(Ray));
			Shot.m_TargetX = static_cast<int>(Direction.x * MouseRadius);
			Shot.m_TargetY = static_cast<int>(Direction.y * MouseRadius);
			vCandidates.push_back({Shot, Probe.ShotLife(Shot)});
		}
		ReferenceSort(vCandidates.begin(), vCandidates.end());
		if(!vCandidates.empty())
		{
			Result.m_BestLife = vCandidates.front().m_Life;
			if(Result.m_BestLife > 8)
			{
				// KRX writes only aim and increments the live fire counter. It does
				// not replace movement, hook, jump or flags with the simulated shot.
				Result.m_Input.m_TargetX = vCandidates.front().m_Input.m_TargetX;
				Result.m_Input.m_TargetY = vCandidates.front().m_Input.m_TargetY;
				++Result.m_Input.m_Fire;
				Result.m_Fired = true;
			}
		}
		return Result;
	}

	CRocketSaveDecision CRocketSave::SearchWithManualJump(const IRocketSaveProbe &Probe, CNetObj_PlayerInput Input, float MouseRadius, bool ManualJump)
	{
		// This is the user's requested manual-input extension. The original
		// Search and its thresholds remain unchanged, including the fallback.
		if(ManualJump && Input.m_Jump == 0 && !(Input.m_Fire & 1))
		{
			auto JumpInput = Input;
			JumpInput.m_Jump = 1;
			// The manual variant may start while the player has the gun selected.
			// Probe the same grenade switch that will be sent with the rescue.
			JumpInput.m_WantedWeapon = WEAPON_GRENADE + 1;
			auto WithJump = Search(Probe, JumpInput, MouseRadius);
			if(!WithJump.m_Fired && !WithJump.m_Triggered)
			{
				const int WithoutShot = Probe.NoShotLife(JumpInput);
				// The original danger probe itself fires a hypothetical grenade.
				// It can therefore say SAFE precisely when a rocket WOULD rescue
				// the jump. For this manual-only extension, also test the real
				// no-new-shot jump before deciding that no rescue is necessary.
				if(WithoutShot >= 0 && WithoutShot != 9999)
				{
					WithJump = SearchShots(Probe, JumpInput, MouseRadius, WithJump.m_BaselineLife);
					WithJump.m_ManualJumpLife = WithoutShot;
				}
			}
			if(WithJump.m_Fired)
			{
				WithJump.m_KeptManualJump = true;
				return WithJump;
			}
			auto Fallback = Search(Probe, Input, MouseRadius);
			Fallback.m_ManualJumpLife = WithJump.m_ManualJumpLife;
			return Fallback;
		}
		return Search(Probe, Input, MouseRadius);
	}

	CRocketSaveDecision CRocketSave::SearchWorld(const CGameWorld &World, int ClientId, CNetObj_PlayerInput Input,
		float MouseRadius, bool ManualJump, bool CanFire, int ReleaseModulo, int ReleaseClock,
		const CImmediateWeaponSwitch *pImmediateSwitch)
	{
		const bool TimedPulse = ManualJump || pImmediateSwitch != nullptr || NrxProfileActive();
		const CWorldRocketProbe Probe(World, ClientId, TimedPulse ? ReleaseModulo : 0, ReleaseClock, pImmediateSwitch);
		// An already flying grenade can support the manual jump even while the
		// original release state prevents firing again. Do not invent a shot.
		if(ManualJump && Input.m_Jump == 0)
		{
			auto &Source = const_cast<CGameWorld &>(World);
			bool HasOwnGrenade = false;
			for(auto *pProjectile = static_cast<CProjectile *>(Source.FindFirst(CGameWorld::ENTTYPE_PROJECTILE)); pProjectile;
				pProjectile = static_cast<CProjectile *>(pProjectile->TypeNext()))
				HasOwnGrenade |= pProjectile->GetOwner() == ClientId && pProjectile->GetData().m_Type == WEAPON_GRENADE;
			if(HasOwnGrenade)
			{
				auto JumpInput = Input;
				JumpInput.m_Jump = 1;
				// Do not count another full-auto shot after reload as support from
				// the already flying grenade. Existing projectiles still explode.
				if(Probe.NoShotLife(JumpInput) == 9999)
				{
					CRocketSaveDecision Result;
					Result.m_Input = JumpInput;
					Result.m_KeptManualJump = true;
					return Result;
				}
			}
		}
		if(!CanFire)
		{
			CRocketSaveDecision Result;
			Result.m_Input = Input;
			return Result;
		}
		auto Decision = SearchWithManualJump(Probe, Input, MouseRadius, ManualJump);
		if(ManualJump && !Decision.m_KeptManualJump && !pImmediateSwitch && !NrxProfileActive())
		{
			// The ordinary fallback must evaluate the same input as a non-jump save.
			const int ManualLife = Decision.m_ManualJumpLife;
			Decision = Search(CWorldRocketProbe(World, ClientId), Input, MouseRadius);
			Decision.m_ManualJumpLife = ManualLife;
		}
		else if(Decision.m_Fired && pImmediateSwitch)
			pImmediateSwitch->Apply(Decision.m_Input);
		return Decision;
	}

	bool CRocketSave::SafeWithoutShot(const CGameWorld &World, int ClientId, CNetObj_PlayerInput Input, bool ManualJump)
	{
		// Preparing the grenade must not prevent abandoning an unnecessary or
		// failed save. Test the actual no-new-shot trajectory, not DangerLife's
		// hypothetical shot. A suppressed physical jump remains part of the test.
		if(ManualJump && Input.m_Jump == 0)
			Input.m_Jump = 1;
		return CWorldRocketProbe(World, ClientId).NoShotLife(Input) == 9999;
	}

	CNetObj_PlayerInput CRocketSave::AdjustInput(CGameClient *pGameClient, CNetObj_PlayerInput Input, int ClientId, bool ManualJump, bool *pDefensiveIntent, int *pReturnWeapon)
	{
		if(pReturnWeapon)
			*pReturnWeapon = 0;
		if(pDefensiveIntent)
			*pDefensiveIntent = false;
		if(NullProfileActive())
		{
			if(m_GeneratedFire >= 0 && Input.m_Fire == m_GeneratedFire && (Input.m_Fire & 1))
				Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
			OnReset();
			return Input;
		}
		auto &Authoritative = pGameClient->KrxGameWorld();
		const auto *pCharacter = Authoritative.GetCharacterById(ClientId);
		const bool Valid = g_Config.m_RocketRestoreWeapon && g_Config.m_KrxGrenadeSaver && pCharacter &&
				   pGameClient->Client()->State() == IClient::STATE_ONLINE &&
				   !pGameClient->m_Snap.m_SpecInfo.m_Active && pGameClient->m_Snap.m_pLocalCharacter;
		if(!Valid || m_RestoreClientId != ClientId || m_RestoreSlot != g_Config.m_ClDummy)
			ResetRestoreState();
		int AttackTick = -1;
		if(Valid)
		{
			if(m_WeaponRestore.Weapon() >= 0 && !pCharacter->Core()->m_aWeapons[m_WeaponRestore.Weapon()].m_Got)
				CancelWeaponRestore();
			AttackTick = pGameClient->m_Tas.Active() ? pCharacter->GetAttackTick() : pGameClient->m_Snap.m_pLocalCharacter->m_AttackTick;
			const bool Confirmed = m_WeaponRestore.AwaitsAttack(AttackTick) && ObservedGrenade(pGameClient, ClientId, AttackTick);
			if(Confirmed)
			{
				m_ConfirmedGrenadeTick = AttackTick;
			}
			// Before the first return packet reaches the server the original
			// weapon may still be visible in a pre-preparation snapshot.
			if(Authoritative.GameTick() >= m_ReturnInputTick || Confirmed)
				m_WeaponRestore.ObserveKrx(pCharacter->GetActiveWeapon(), Confirmed);
			if(m_WeaponRestore.Weapon() < 0)
				CancelWeaponRestore();
			m_RestoreClientId = ClientId;
			m_RestoreSlot = g_Config.m_ClDummy;
		}
		const int Slot = g_Config.m_ClDummy;
		// NRX helpers can advance a pending odd counter while refining a shot.
		// Leave that pulse to AdjustInputCore unless physical Fire took over.
		const bool NrxPulse = NrxProfileActive() && ClientId == m_GeneratedClientId && Slot == m_GeneratedSlot && (Input.m_Fire & 1);
		if(m_ReleaseModulo != 0 && ((!NrxPulse && !OwnsPendingFire(Input.m_Fire, ClientId, Slot)) || pGameClient->m_Controls.m_aPhysicalFire[Slot]))
			ClearPulse();
		bool DefensiveIntent = m_ReleaseModulo != 0;
		const auto Output = AdjustInputCore(pGameClient, Input, ClientId, ManualJump, DefensiveIntent);
		if(pDefensiveIntent)
			*pDefensiveIntent = DefensiveIntent;
		auto Restored = Output;
		if(Valid)
		{
			const bool Issued = Output.m_Fire != Input.m_Fire && (Output.m_Fire & 1) &&
					    OwnsPendingFire(Output.m_Fire, ClientId, g_Config.m_ClDummy);
			const bool Immediate = Issued && Output.m_WantedWeapon == 0 &&
				(Output.m_NextWeapon != Input.m_NextWeapon || Output.m_PrevWeapon != Input.m_PrevWeapon);
			// Capture before the first automatic WantedWeapon=4 reaches controls.
			// Persistent WantedWeapon=4 on later ticks must never replace this slot.
			if(Immediate || (Output.m_WantedWeapon == WEAPON_GRENADE + 1 && Input.m_WantedWeapon != WEAPON_GRENADE + 1))
			{
				const int Previous = pCharacter->GetActiveWeapon();
				if(Previous != WEAPON_GRENADE && Previous >= 0 && Previous < WEAPON_NINJA && pCharacter->Core()->m_aWeapons[Previous].m_Got)
					m_WeaponRestore.Prepare(Previous);
			}
			if(Issued && m_WeaponRestore.Weapon() >= 0)
			{
				m_ReturnInputTick = -1;
				m_WeaponRestore.OnKrxIssued(AttackTick);
				m_ShotInputTick = pGameClient->m_Tas.Active() ? Authoritative.GameTick() + 1 : pGameClient->Client()->PredGameTick(g_Config.m_ClDummy);
			}
			const auto *pPredicted = pGameClient->KrxPredictedWorld().GetCharacterById(ClientId);
			const int LastFire = pGameClient->m_Controls.m_aLastData[g_Config.m_ClDummy].m_Fire;
			bool Safe = false;
			if(m_WeaponRestore.Weapon() >= 0 && pPredicted &&
				CRocketWeaponRestore::CanKrxReturn(DefensiveIntent || Issued || m_ReleaseModulo != 0,
					pCharacter->DiagnosticReloadTimer() != 0 || pPredicted->DiagnosticReloadTimer() != 0,
					Output.m_Fire, LastFire) && Authoritative.GameTick() >= m_ShotInputTick &&
				!InAttackCooldown(Authoritative, *pCharacter, AttackTick, m_ConfirmedGrenadeTick == AttackTick) &&
				!pCharacter->Core()->m_aWeapons[WEAPON_NINJA].m_Got && !IsKrxCharacterFrozen(pGameClient, ClientId))
			{
				CGameWorld Snapshot;
				PrepareRocketWorld(pGameClient, Snapshot);
				auto ReturnInput = Output;
				ReturnInput.m_WantedWeapon = m_WeaponRestore.Weapon() + 1;
				Safe = SafeWithoutShot(Snapshot, ClientId, ReturnInput, false);
				if(Safe && ManualJump && !ReturnInput.m_Jump)
					Safe = SafeWithoutShot(Snapshot, ClientId, ReturnInput, true);
				if(Safe && m_WeaponRestore.NeedsSafeExit())
				{
					m_WeaponRestore.OnSafeWithoutShot();
				}
			}
			const int Wanted = m_WeaponRestore.KrxWantedWeapon(Safe);
			if(Wanted)
			{
				// A queued return can beat a later reselect of the already-active
				// grenade. Only ask to return on a safe, idle input.
				if(m_ReturnInputTick < 0)
					m_ReturnInputTick = pGameClient->m_Tas.Active() ? Authoritative.GameTick() + 1 : pGameClient->Client()->PredGameTick(Slot);
				Restored.m_WantedWeapon = Wanted;
				if(pReturnWeapon)
					*pReturnWeapon = Wanted;
			}
		}
		return Restored;
	}

	CNetObj_PlayerInput CRocketSave::AdjustInputCore(CGameClient *pGameClient, CNetObj_PlayerInput Input, int ClientId, bool ManualJump, bool &DefensiveIntent)
	{
		const int ActiveSlot = g_Config.m_ClDummy;
		const int PredTick = pGameClient->Client()->PredGameTick(ActiveSlot);
		const auto Pending = m_Sequence;
		m_Sequence = {};
		const auto *pAuthoritative = pGameClient->KrxGameWorld().GetCharacterById(ClientId);
		const int PrepareTick = m_PrepareTick;
		m_PrepareTick = -1;
		// Release the owned press even after death or disabling the helper.
		if(m_ReleaseModulo != 0)
		{
			if(Input.m_Fire != m_GeneratedFire || ReleasesPendingFireNow(pGameClient->KrxGameWorld().GameTick(), Input.m_Fire))
			{
				Input.m_Fire = (Input.m_Fire + 1) & INPUT_STATE_MASK;
				ClearPulse();
			}
			else if(!NrxProfileActive())
				return Input;
			// NRX may still preserve a manual jump using a grenade in flight.
		}
		if(!g_Config.m_KrxGrenadeSaver || ClientId < 0 || pGameClient->Client()->State() != IClient::STATE_ONLINE ||
			IsAvoidSpectator(pGameClient, ClientId) || !pGameClient->m_Snap.m_pLocalCharacter)
			return Input;
		if(!pAuthoritative || IsKrxCharacterFrozen(pGameClient, ClientId))
			return Input;
		ManualJump = ManualJump && g_Config.m_RocketPreserveJump && Input.m_Jump == 0;
		const int Slot = g_Config.m_ClDummy;
		const bool CanFire = !(Input.m_Fire & 1) && pAuthoritative->Core()->m_aWeapons[WEAPON_GRENADE].m_Got &&
			!pGameClient->m_Controls.m_aPhysicalFire[Slot] &&
			CountInput(pGameClient->m_Controls.m_aLastData[Slot].m_Fire, Input.m_Fire).m_Presses == 0;
		if(!CanFire && !ManualJump)
			return Input;
		CGameWorld &Source = pGameClient->KrxPredictedWorld();
		if(!Source.GetCharacterById(ClientId))
			return Input;
		CGameWorld Snapshot;
		PrepareRocketWorld(pGameClient, Snapshot);
		// A first automatic Wanted request may still be reading the gun's old
		// selection on direct input. Retry only our own preparation, once, and
		// only if both worlds still pass all the relative-switch checks.
		auto SwitchInput = Input;
		if(PrepareTick >= 0 && Source.GameTick() == PrepareTick + 1 && m_PrepareClientId == ClientId && m_PrepareSlot == Slot &&
			Input.m_WantedWeapon == WEAPON_GRENADE + 1 && pGameClient->m_Controls.m_aLastData[Slot].m_WantedWeapon == Input.m_WantedWeapon)
			SwitchInput.m_WantedWeapon = 0;
		const auto ImmediateSwitch = CanFire ? ImmediateWeaponSwitch(*pGameClient, ClientId, SwitchInput, WEAPON_GRENADE) : std::nullopt;
		// NRX also needs the pulse duration for its split rescue and boost probes.
		int ReleaseModulo = ImmediateSwitch ? 1 : ((ManualJump || NrxProfileActive()) && CanFire ? RandomReleaseModulo() : 0);
		const int ReleaseClock = pGameClient->KrxGameWorld().GameTick();
		auto Decision = SearchWorld(Snapshot, ClientId, Input, pGameClient->m_Controls.GetMaxMouseDistance(),
			ManualJump, CanFire, ReleaseModulo, ReleaseClock, ImmediateSwitch ? &*ImmediateSwitch : nullptr);
		const auto &Last = pGameClient->m_Controls.m_aLastData[ActiveSlot];
		const int HookState = Source.GetCharacterById(ClientId)->Core()->m_HookState;
		const bool ManualHook = NrxProfileActive() && CanFire && Input.m_Hook && pGameClient->m_Controls.m_aPhysicalHook[ActiveSlot] &&
			!pGameClient->NrxNullFlyActive() && !pGameClient->m_Tas.Active() && !g_Config.m_KrxRecordReplay && !g_Config.m_KrxLoadReplay;
		const bool Follow = ManualHook && Pending.m_Tick == PredTick && Pending.m_Client == ClientId && Pending.m_Slot == ActiveSlot;
		// The first grenade can still be in flight while an older snapshot
		// reports a ready weapon. Do not steal the launch with a second pulse.
		if(Follow && Pending.m_ShotFirst && !Last.m_Hook && HookState == HOOK_IDLE)
		{
			DefensiveIntent = true;
			return Input;
		}
		const bool HookEstablished = Last.m_Hook && (HookState == HOOK_GRABBED || HookState == HOOK_FLYING);
		if(Follow && !Pending.m_ShotFirst && HookEstablished && (!Decision.m_Fired || Decision.m_BestLife < 9999) && !ManualJump && Last.m_NextWeapon == Input.m_NextWeapon &&
			Last.m_PrevWeapon == Input.m_PrevWeapon && Last.m_WantedWeapon == Input.m_WantedWeapon)
		{
			// The ordinary danger threshold can expire after the hook. Recheck
			// the hint from scratch and skip it if the hook alone now saves us.
			auto Shot = Input;
			++Shot.m_Fire;
			Shot.m_TargetX = Pending.m_X;
			Shot.m_TargetY = Pending.m_Y;
			Shot.m_WantedWeapon = WEAPON_GRENADE + 1;
			const CWorldRocketProbe Probe(Snapshot, ClientId, 1, ReleaseClock, ImmediateSwitch ? &*ImmediateSwitch : nullptr);
			if((Decision.m_Fired || Probe.NoShotLife(Input) < 9999) && Probe.ShotLife(Shot) == 9999)
			{
				if(ImmediateSwitch)
					ImmediateSwitch->Apply(Shot);
				Decision.m_Input = Shot;
				Decision.m_Fired = Decision.m_Triggered = true;
				Decision.m_BestLife = 9999;
				ReleaseModulo = 1;
			}
		}
		if(Decision.m_Fired && !ImmediateSwitch)
		{
			// Selection alone does not guarantee a shot now. Holding Fire through
			// reload would let a later packet supply an unrelated direction.
			const bool Ready = (pGameClient->m_Tas.Active() || pGameClient->m_Snap.m_pLocalCharacter->m_Weapon == WEAPON_GRENADE) &&
				RocketShotReady(Source.GetCharacterById(ClientId), pAuthoritative) &&
				WeaponOnDirectInput(Source, ClientId, Decision.m_Input) == WEAPON_GRENADE &&
				WeaponOnDirectInput(pGameClient->KrxGameWorld(), ClientId, Decision.m_Input) == WEAPON_GRENADE;
			Decision = RequireReadyShot(Decision, Input, Ready);
		}
		if(!Decision.m_Fired && Decision.m_Input.m_WantedWeapon == WEAPON_GRENADE + 1 &&
			Input.m_WantedWeapon != Decision.m_Input.m_WantedWeapon &&
			(!Input.m_WantedWeapon || Input.m_WantedWeapon == pAuthoritative->GetActiveWeapon() + 1))
		{
			m_PrepareTick = Source.GameTick();
			m_PrepareClientId = ClientId;
			m_PrepareSlot = Slot;
		}
		bool SplitShot = false;
		if(Decision.m_Fired && ManualHook && !Last.m_Hook && HookState == HOOK_IDLE && !Decision.m_KeptManualJump &&
			(Input.m_TargetX || Input.m_TargetY) &&
			dot(normalize(vec2(Input.m_TargetX, Input.m_TargetY)), normalize(vec2(Decision.m_Input.m_TargetX, Decision.m_Input.m_TargetY))) < 0.99999f)
		{
			const auto Order = RescueOrder(Snapshot, ClientId, Input, Decision.m_Input, pGameClient->m_Controls.GetMaxMouseDistance());
			if(Order == ERescueOrder::HOOK_FIRST)
			{
				m_Sequence = {PredTick + 1, ClientId, ActiveSlot, Decision.m_Input.m_TargetX, Decision.m_Input.m_TargetY, false};
				DefensiveIntent = true;
				return Input;
			}
			if(Order == ERescueOrder::SHOT_FIRST)
			{
				m_Sequence = {PredTick + 1, ClientId, ActiveSlot, 0, 0, true};
				Decision.m_Input.m_Hook = 0;
				ReleaseModulo = 1;
				SplitShot = true;
			}
		}
		// Only refine a ready shot. Rocket Save owns the pulse, jump and switch.
		if(Decision.m_Fired && !SplitShot && NrxProfileActive() && g_Config.m_NullGrenadeBoost && g_Config.m_NrxBoostSave &&
			!pGameClient->NrxNullFlyActive() && !pGameClient->m_Tas.Active() &&
			!g_Config.m_KrxRecordReplay && !g_Config.m_KrxLoadReplay)
		{
			const CWorldRocketProbe Probe(Snapshot, ClientId, ReleaseModulo, ReleaseClock, ImmediateSwitch ? &*ImmediateSwitch : nullptr);
			// Use the very same pulse duration in the boost world. Holding Fire
			// through reload would simulate a second, nonexistent explosion.
			const int ReleaseAfter = ReleaseModulo - ReleaseClock % ReleaseModulo;
			pGameClient->m_NullCombat.ApplyGrenadeBoost(Decision.m_Input, Input, g_Config.m_ClDummy, true, nullptr,
				[&](const CNetObj_PlayerInput &Candidate) {
					// ShotLife applies the immediate switch itself, just like SearchShots.
					auto Trial = Decision.m_Input;
					Trial.m_NextWeapon = Input.m_NextWeapon;
					Trial.m_PrevWeapon = Input.m_PrevWeapon;
					Trial.m_WantedWeapon = WEAPON_GRENADE + 1;
					Trial.m_TargetX = Candidate.m_TargetX;
					Trial.m_TargetY = Candidate.m_TargetY;
					return Probe.ShotLife(Trial) >= Decision.m_BestLife;
				}, ReleaseAfter);
		}
		DefensiveIntent |= Decision.m_Triggered || Decision.m_Fired || Decision.m_KeptManualJump ||
				   Decision.m_Input.m_WantedWeapon != Input.m_WantedWeapon;
		if(Decision.m_Fired)
		{
			m_GeneratedFire = Decision.m_Input.m_Fire;
			m_GeneratedClientId = ClientId;
			m_GeneratedSlot = g_Config.m_ClDummy;
			m_ReleaseModulo = ReleaseModulo ? ReleaseModulo : RandomReleaseModulo();
		}
		return Decision.m_Input;
	}
}