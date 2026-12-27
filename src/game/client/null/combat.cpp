#include "combat.h"
#include "authorized_input.h"

#include <cmath>

#include <base/math.h>

#include <engine/shared/config.h>
#include <engine/shared/client_profile.h>

#include <game/collision.h>
#include <game/gamecore.h>
#include <game/mapitems.h>

#include <game/client/gameclient.h>
#include <game/client/prediction/entities/character.h>

#include "auth.h"
#include "tier.h"

namespace
{
int StopDirection(CCharacter &Self, const CTuningParams &Tune, bool GroundOnly)
{
	const float Vx = Self.Core()->m_Vel.x;
	if(absolute(Vx) <= 1.0f || Self.m_FreezeTime || Self.Core()->m_DeepFrozen)
		return 0;
	const bool Ground = Self.IsGrounded();
	if(!Ground && GroundOnly)
		return 0;
	const float Speed = Ground ? Tune.m_GroundControlSpeed : Tune.m_AirControlSpeed;
	const float Accel = Ground ? Tune.m_GroundControlAccel : Tune.m_AirControlAccel;
	const float Friction = Ground ? Tune.m_GroundFriction : Tune.m_AirFriction;
	const int Brake = Vx > 0.0f ? -1 : 1;
	return absolute(SaturatedAdd(-Speed, Speed, Vx, Accel * Brake)) < absolute(Vx * Friction) ? Brake : 0;
}

int ClingDirection(const CCharacter &Self, const CCharacter &Target, int Side)
{
	const float Offset = Target.GetProximityRadius() + Self.GetProximityRadius();
	const float Dx = Target.m_Pos.x - Self.m_Pos.x + (Side == 2 ? -Offset : Side == 3 ? Offset : 0.0f);
	return absolute(Dx) > 8.0f ? (Dx > 0.0f ? 1 : -1) : 0;
}

void StepJuke(int &Sign, int &Left, uint32_t &Rng)
{
	if(Left > 0)
	{
		--Left;
		return;
	}
	Sign = Sign >= 0 ? -1 : 1;
	Rng = Rng * 1103515245u + 12345u;
	Left = 1 + (int)((Rng >> 16) % 3u);
}

bool JukeClear(CCollision &Collision, vec2 Pos)
{
	constexpr float Clear = 44.0f; // a little over one tile
	static const vec2 s_aRing[] = {
		vec2(1.0f, 0.0f), vec2(-1.0f, 0.0f), vec2(0.0f, 1.0f), vec2(0.0f, -1.0f),
		vec2(0.707f, 0.707f), vec2(-0.707f, 0.707f), vec2(0.707f, -0.707f), vec2(-0.707f, -0.707f)};
	for(const vec2 &Offset : s_aRing)
	{
		const int Index = Collision.GetPureMapIndex(Pos + Offset * Clear);
		const int Tile = Collision.GetTileIndex(Index);
		const int Front = Collision.GetFrontTileIndex(Index);
		if(Tile == TILE_FREEZE || Front == TILE_FREEZE || Tile == TILE_DFREEZE || Front == TILE_DFREEZE ||
			Tile == TILE_DEATH || Front == TILE_DEATH)
			return false; // a hazard within a stumble - do not juke
	}
	return true;
}
} // namespace

void CNullMotion::Advance(CGameWorld &World, CCharacter &Self, CNetObj_PlayerInput &Input)
{
	const auto Pulling = [&](int Id) {
		const auto *pOther = World.GetCharacterById(Id);
		return pOther && pOther->Core()->m_HookState == HOOK_GRABBED && pOther->Core()->HookedPlayer() == Self.GetCid();
	};
	if(m_AnchorTicks > 0 && (--m_AnchorTicks == 0 || !Pulling(m_AnchorPuller)))
		Input.m_Hook = 0;
	int Dir = m_BaseDirection;
	if(const auto *pBalance = World.GetCharacterById(m_Balance))
	{
		const float Dx = pBalance->m_Pos.x - Self.m_Pos.x;
		Dir = absolute(Dx) > 10.0f ? (Dx > 0.0f ? 1 : -1) : 0;
	}
	if(!Dir && m_Stop)
		Dir = StopDirection(Self, *World.GetTuning(Self.GetOverriddenTuneZone()), m_GroundOnly);
	if(m_JukeDirection)
	{
		StepJuke(m_JukeDirection, m_JukeFlipLeft, m_JukeRng);
		if((Pulling(m_JukePuller) || --m_JukeTicks > 0) && !Self.IsGrounded() && JukeClear(*World.Collision(), Self.m_Pos))
			Dir = m_JukeDirection;
	}
	if(m_Cling >= 0 && Input.m_Hook && Self.Core()->m_HookState == HOOK_GRABBED && Self.Core()->HookedPlayer() == m_Cling)
	{
		if(const auto *pTarget = World.GetCharacterById(m_Cling))
			Dir = ClingDirection(Self, *pTarget, m_ClingSide);
	}
	Input.m_Direction = Dir;
}

void CNullCombat::OnReset()
{
	m_HammerHeld = false;
	m_GrenadeHeld = false;
	m_BalanceHeld = false;
	// Physical tees keep their own boost state across role changes. Only
	// a full reset (including map changes) invalidates both slots.
	m_aBoost = {};
	ResetForSlot();
}

void CNullCombat::ResetForSlot()
{
	m_Motion = {};
	m_ClingLast = m_ClingSide = -1;
	m_JukeTick = -1000;
	m_JukeFlip = 1;
	m_JukeLeft = m_JukeFlipLeft = 0;
	m_WasHooked = false;
	m_FlickerTick = -1000;
	m_FlickerHold = -1;
	m_AnchorTick = -1000;
	m_AnchorHold = -1;
	m_AnchorLast = -1;
	m_AnchorThrownTick = -1;
	m_AnchorUserOverride = false;
	m_AnchorReleaseTick = -1;
	m_HasLastVel = false;
	m_GrenCountdown = -1;
	m_GrenTarget = -1;
	m_GrenTick = -1000;
}

void CNullCombat::ApplyBalance(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote)
{
	// Held key only, and never over a rescue: survival owns the movement on a tick it steered, and
	// lining up on a foe is not worth freezing for.
	if(!NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4) || !m_BalanceHeld || SurvivalWrote || Client()->State() != IClient::STATE_ONLINE)
		return;
	if(Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_V4> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	// The nearest other player, from the predicted world so the X we chase is the one the physics
	// is about to put them at. Anyone across the map is ignored - there is nothing to line up with.
	const vec2 Self = pChar->m_Pos;
	float BestDist = 2000.0f;
	float TargetX = 0.0f;
	bool Found = false;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		const vec2 At = pOther != nullptr ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
		const float Dist = distance(Self, At);
		if(Dist < BestDist)
		{
			BestDist = Dist;
			TargetX = At.x;
			m_Motion.m_Balance = i;
			Found = true;
		}
	}
	if(!Found)
		return;

	// Close the horizontal gap at full tilt - press the whole way there for maximum accel - until
	// inside a tee-width deadzone, then release so it settles on the mark instead of jittering
	// across it. This overwrites the player's own a/d, which is the point of holding the key.
	const float Dx = TargetX - Self.x;
	constexpr float DEADZONE = 10.0f;
	pInput->m_Direction = absolute(Dx) > DEADZONE ? (Dx > 0.0f ? 1 : -1) : 0;
}

bool CNullCombat::HammerActive() const
{
	if(!g_Config.m_NullAutoHammer)
		return false;
	// With a hold key bound, it acts only while that key is down; with none bound it
	// is always on while the setting is. The bind is laid over the key rather than
	// replacing it (CNullBinds does not consume the press), so the key keeps its own job.
	return g_Config.m_NullBindAutoHammer == 0 || m_HammerHeld;
}

bool CNullCombat::GrenadeActive() const
{
	if(!g_Config.m_NullAutoGrenade)
		return false;
	// Same hold-key overlay as auto hammer.
	return g_Config.m_NullBindAutoGrenade == 0 || m_GrenadeHeld;
}

bool CNullCombat::CounterHammerActive() const
{
	if(!NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4) || !g_Config.m_NullCounterHammer)
		return false;
	// No hold key: on means on. It only ever answers whoever actually hit us, so it
	// needs no gate of its own.
	return true;
}

bool CNullCombat::HookFlickerActive() const
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	return NULL_HAS_ELITE && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PAID_HOOKS) && g_Config.m_NullHookFlicker != 0;
#else
	return false;
#endif
}

bool CNullCombat::AnchorHookActive() const
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	return g_Config.m_NullAnchorHook != 0;
#else
	return false;
#endif
}

#if NULL_BUILD_V4_HOOK_ACTIONS
void CNullCombat::YieldAnchor(CNetObj_PlayerInput *pInput, int Tick, int Hooker, bool AnchorLive)
{
	if(!m_AnchorUserOverride && m_AnchorThrownTick >= 0 && AnchorLive)
		m_AnchorReleaseTick = Tick;
	m_AnchorUserOverride = true;
	m_AnchorHold = 0;
	m_AnchorLast = Hooker;
	// Aim cannot redirect a flying/grabbed hook. Release once, then let the
	// player's unchanged aim and hook start their own throw on the next tick.
	if(m_AnchorReleaseTick == Tick)
		pInput->m_Hook = 0;
}
#endif

void CNullCombat::ApplyAnchorHook(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool PlayerHook)
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	// Never suppresses god mode: on a tick survival steered, stand aside. Also resets so a fresh
	// hook re-arms the cycle from the start.
	if(!AnchorHookActive() || SurvivalWrote || Client()->State() != IClient::STATE_ONLINE ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
	{
		m_AnchorHold = -1;
		m_AnchorLast = -1;
		m_AnchorThrownTick = -1;
		m_AnchorUserOverride = false;
		m_AnchorReleaseTick = -1;
		return;
	}
	// A Survival feature, gated on the survival core rather than the combat tab's FEATURE_MISC.
	if(!NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PAID_HOOKS))
	{
		m_AnchorHold = -1;
		m_AnchorLast = -1;
		m_AnchorThrownTick = -1;
		m_AnchorUserOverride = false;
		m_AnchorReleaseTick = -1;
		return;
	}

	CNullAuthorizedInput<CNullAuth::FEATURE_PAID_HOOKS> AuthorizedHookAction(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	// Who has US on their rope? The first enemy whose grabbed hook points at us.
	int Hooker = -1;
	const auto IsOwnLocal = [&](int Id) {
		return Id == pClient->m_aLocalIds[0] || Id == pClient->m_aLocalIds[1];
	};
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(IsOwnLocal(i) || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		if(pOther != nullptr && pOther->Core()->m_HookState == HOOK_GRABBED && pOther->Core()->HookedPlayer() == ClientId)
		{
			Hooker = i;
			break;
		}
	}
	const int Tick = Client()->PredGameTick(Dummy);
	if(PlayerHook)
	{
		const int HookState = pChar->Core()->m_HookState;
		YieldAnchor(pInput, Tick, Hooker, HookState == HOOK_GRABBED || HookState == HOOK_FLYING);
		return;
	}
	if(Hooker < 0)
	{
		m_AnchorHold = -1;
		m_AnchorLast = -1;
		m_AnchorThrownTick = -1;
		m_AnchorUserOverride = false;
		m_AnchorReleaseTick = -1;
		return; // nobody is pulling us - nothing to brace against
	}
	if(m_AnchorUserOverride && m_AnchorLast == Hooker)
		return; // Do not resume automation during the grab the player cancelled.

	const CCharacter *pHooker = pClient->m_PredictedWorld.GetCharacterById(Hooker);
	if(pHooker == nullptr)
		return;
	const vec2 Pos = pChar->m_Pos;
	const vec2 HookerPos = pHooker->m_Pos;

	// Step the cycle once per tick: arm on a fresh grab, then count the hold down while anchoring.
	if(Tick != m_AnchorTick)
	{
		m_AnchorTick = Tick;
		if(Hooker != m_AnchorLast || m_AnchorHold < 0)
		{
			// A fresh grab - a new puller, or the same one hooking again after a release
			// cleared m_AnchorLast (see the reset above) - arms exactly one anchor for the
			// chosen hold. This is what makes it one hook per hook of theirs.
			m_AnchorLast = Hooker;
			m_AnchorHold = std::max(2, g_Config.m_NullAnchorHookTicks);
			m_AnchorThrownTick = -1;
			m_AnchorUserOverride = false;
			m_AnchorReleaseTick = -1;
		}
		else if(m_AnchorHold > 0)
		{
			m_AnchorHold--;
			// Rehook (the old behaviour): reaching zero spends one tick released and then
			// re-arms at once, an endless brace/release/brace cycle for as long as they
			// hold us. Off (the default), zero is final - one anchor per grab.
			if(m_AnchorHold == 0 && g_Config.m_NullAnchorHookRehook)
			{
				pInput->m_Hook = 0;
				m_AnchorHold = std::max(2, g_Config.m_NullAnchorHookTicks);
				m_AnchorThrownTick = -1;
				return;
			}
		}
	}

	// Hold spent, default single-anchor mode: release our hook and keep it released for
	// the rest of this grab. m_AnchorHold sits at 0 (not below, so it is not mistaken for
	// disarmed and re-armed); a fresh grab re-arms it above, and their release resets us
	// at the top. This is the "if they let go, we let go" the rest of the function relies
	// on, extended to "and when our hold runs out we let go too".
	if(m_AnchorHold == 0)
	{
		pInput->m_Hook = 0;
		return;
	}

	// One throw per grab (default). Once our anchor has flown and is no longer flying or held, it
	// missed or slipped - holding the hook button would just re-throw it every tick, which is the
	// "arka arkaya hook atıyor" spam. So release and wait for their next hook instead. Rehook wants
	// exactly that re-throwing, so it is exempt. The +1 tick of grace is because the throw we make
	// below is only reflected in m_HookState next tick, so the freshly thrown hook is not mistaken
	// for a miss.
	if(!g_Config.m_NullAnchorHookRehook && m_AnchorThrownTick >= 0 && Tick > m_AnchorThrownTick + 1)
	{
		const int MyHook = pChar->Core()->m_HookState;
		if(MyHook != HOOK_GRABBED && MyHook != HOOK_FLYING)
		{
			pInput->m_Hook = 0;
			return;
		}
	}

	// The direction opposite the puller, and the nearest wall in a cone around it within reach - the
	// spot nearest to "straight away from them" that we can actually anchor on.
	vec2 Away = Pos - HookerPos;
	if(length(Away) < 1.0f)
		return;
	Away = normalize(Away);
	const float HookLength = pClient->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength;
	const float Base = std::atan2(Away.y, Away.x);
	vec2 BestHit(0.0f, 0.0f);
	float BestDist = HookLength + 1.0f;
	bool Found = false;
	for(int k = -3; k <= 3; k++)
	{
		const float Ang = Base + (float)k * 0.20f; // a ~+-34 degree cone facing away from the puller
		const vec2 Dir(std::cos(Ang), std::sin(Ang));
		vec2 Hit(0.0f, 0.0f);
		int TeleNr = 0;
		if(Collision()->IntersectLineTeleHook(Pos, Pos + Dir * HookLength, &Hit, nullptr, &TeleNr) == TILE_SOLID && !TeleNr)
		{
			const float Dist = distance(Pos, Hit);
			if(Dist < BestDist)
			{
				BestDist = Dist;
				BestHit = Hit;
				Found = true;
			}
		}
	}
	if(!Found)
		return; // no wall to anchor to opposite them - leave the input untouched

	const vec2 Delta = BestHit - Pos;
	if(length(Delta) > 0.001f)
	{
		const vec2 Dir = normalize(Delta);
		const float Len = std::max(100.0f, length(Delta));
		pInput->m_TargetX = (int)(Dir.x * Len);
		pInput->m_TargetY = (int)(Dir.y * Len);
	}
	m_AnchorProposalSlot = Dummy;
	m_AnchorProposalX = pInput->m_TargetX;
	m_AnchorProposalY = pInput->m_TargetY;
	m_Motion.m_AnchorTicks = m_AnchorHold;
	m_Motion.m_AnchorPuller = Hooker;
	pInput->m_Hook = 1; // throw / hold our hook at the wall behind us, bracing against the drag
#endif
}

void CNullCombat::ConfirmAnchorThrow(const CNetObj_PlayerInput &Input, int Dummy)
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	// Movement can be rejected independently of the hook and its aim.
	if(m_AnchorProposalSlot != Dummy || Input.m_Hook != 1 ||
		Input.m_TargetX != m_AnchorProposalX || Input.m_TargetY != m_AnchorProposalY)
		return;
	if(m_AnchorThrownTick < 0)
		m_AnchorThrownTick = Client()->PredGameTick(Dummy); // confirmed on the final packet
#else
	(void)Input;
	(void)Dummy;
#endif
}

#if NULL_BUILD_V4_HOOK_ACTIONS
int CNullCombat::RandFlickerHold()
{
	// A small LCG so each hold gap differs within the mode - the flicks never fall into a rhythm a
	// predictor could latch onto. Ranges are in ticks (50/s): slow ~0.7-1.2s, fast ~0.14-0.3s.
	m_FlickerRng = m_FlickerRng * 1103515245u + 12345u;
	const uint32_t R = (m_FlickerRng >> 16) & 0x7FFFu;
	int Lo = 18, Hi = 32; // medium (default)
	if(g_Config.m_NullHookFlickerDelay == 0)
	{
		Lo = 35;
		Hi = 60; // slow: a wider gap between flicks
	}
	else if(g_Config.m_NullHookFlickerDelay == 2)
	{
		Lo = 7;
		Hi = 15; // fast: rapid flicks
	}
	return Lo + (int)(R % (uint32_t)(Hi - Lo + 1));
}
#endif

void CNullCombat::ApplyHookFlicker(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote)
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	// Offensive only, and never over a rescue: survival owns the hook on a tick it steered. Also
	// resets when we are not holding a hook, so the countdown starts fresh on the next grab.
	if(!HookFlickerActive() || SurvivalWrote || pInput->m_Hook == 0)
	{
		m_FlickerHold = -1;
		return;
	}

	CNullAuthorizedInput<CNullAuth::FEATURE_PAID_HOOKS> AuthorizedHookAction(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	// Only while a hook is actually GRABBED onto a PERSON. A wall/ground hook has HookedPlayer() < 0
	// and is left alone; mid-flight (HOOK_FLYING) is left alone too, or a drop would abort the throw.
	if(pChar->Core()->m_HookState != HOOK_GRABBED || pChar->Core()->HookedPlayer() < 0)
	{
		m_FlickerHold = -1;
		return;
	}

	const int TargetId = pChar->Core()->HookedPlayer();
	const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(TargetId);
	if(pTarget == nullptr)
		return; // cannot judge a re-grab without the target predicted; keep holding, do not drop

	// Re-grab feasibility - the whole safety of the feature. We only drop if a fresh hook thrown now
	// would come back to the SAME person: they are in reach, the line to them is clear of walls, and
	// no other tee sits on that line (the hook grabs the first tee it touches). Any failure -> hold.
	const vec2 From = pChar->m_Pos;
	const vec2 To = pTarget->m_Pos;
	const vec2 Delta = To - From;
	const float Dist = length(Delta);
	const float HookLength = pClient->GetTuning(pChar->GetOverriddenTuneZone())->m_HookLength;
	if(Dist < 1.0f || Dist > HookLength * 0.95f)
		return;
	int TeleNr = 0;
	if(Collision()->IntersectLineTeleHook(From, To, nullptr, nullptr, &TeleNr) != 0)
		return; // a wall between us and them - a re-throw would catch the wall, not the person

	const vec2 Dir = Delta / Dist;
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(i == ClientId || i == TargetId || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		const vec2 At = pOther != nullptr ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
		const float Along = dot(At - From, Dir);
		if(Along <= 0.0f || Along >= Dist)
			continue; // not between us and the target
		if(length((At - From) - Dir * Along) < pChar->GetProximityRadius() + 2.0f)
			return; // a tee sits on the line - a re-throw would grab THEM, so we must not let go
	}

	// Feasible. Step the countdown once per tick; when it reaches zero, drop the hook for this single
	// tick (the physics retracts and the next tick re-throws and re-grabs), then re-arm a fresh gap.
	const int Tick = Client()->PredGameTick(Dummy);
	if(Tick != m_FlickerTick)
	{
		m_FlickerTick = Tick;
		if(m_FlickerHold < 0)
			m_FlickerHold = RandFlickerHold();
		else if(m_FlickerHold > 0)
			m_FlickerHold--;
	}
	if(m_FlickerHold == 0)
	{
		pInput->m_Hook = 0; // the single-tick drop; imperceptible to us, a state blip to the enemy bot
		m_FlickerHold = RandFlickerHold();
	}
#else
#endif
}

void CNullCombat::ApplyJuke(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote)
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	// Off, offline, or the other tee's input: forget any window so the next hook starts clean.
	if(!NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PAID_HOOKS) || !g_Config.m_NullJuke || Client()->State() != IClient::STATE_ONLINE ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
	{
		m_JukeLeft = 0;
		m_WasHooked = false;
		return;
	}

	CNullAuthorizedInput<CNullAuth::FEATURE_PAID_HOOKS> AuthorizedHookAction(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	// Hook counter owns movement while an enemy holds us, so with it on the while-hooked trigger is
	// off no matter what the mode says - juke only ever runs after a release. The menu shows and
	// locks this; here is the runtime half of the same rule.
	const int Mode = g_Config.m_NullJukeMode;
	const bool Counter = g_Config.m_NullGodModeHookCounter && pClient->m_NullAuth.Feature(CNullAuth::FEATURE_SERIAL) &&
		(OpenKrx::NrxProfileActive() ? pClient->m_GodMode.NrxDefenseEnabled() :
			(g_Config.m_NullGodMode && g_Config.m_NullAvoidMode != CNullAvoidModes::LEGIT && !pClient->m_NullHud.SuspendAvoid()));
	const bool AllowWhileHooked = (Mode == 1 || Mode == 2) && !Counter;
	const bool AllowAfterFreed = Counter || Mode == 0 || Mode == 2;

	// Who has US on their rope right now.
	int Puller = -1;
	const auto IsOwnLocal = [&](int Id) {
		return Id == pClient->m_aLocalIds[0] || Id == pClient->m_aLocalIds[1];
	};
	for(int i = 0; i < MAX_CLIENTS; i++)
	{
		if(IsOwnLocal(i) || !pClient->m_Snap.m_aCharacters[i].m_Active)
			continue;
		const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
		if(pOther != nullptr && pOther->Core()->m_HookState == HOOK_GRABBED && pOther->Core()->HookedPlayer() == ClientId)
		{
			Puller = i;
			break;
		}
	}

	const bool BeingHooked = Puller >= 0;
	// State steps once per predicted tick, whether or not survival is steering this one - so a
	// rescue that ends exactly as they release still leaves us the release edge to act on.
	const int Tick = Client()->PredGameTick(Dummy);
	if(Tick != m_JukeTick)
	{
		m_JukeTick = Tick;
		// The release edge (hooked last tick, free now) opens the after-hook window.
		if(AllowAfterFreed && m_WasHooked && !BeingHooked)
			m_JukeLeft = std::max(2, g_Config.m_NullJukeTicks);
		m_WasHooked = BeingHooked;
		// The after-hook window counts down; the while-hooked twitch has no countdown - it lasts
		// as long as they hold us.
		if(!BeingHooked && m_JukeLeft > 0)
			m_JukeLeft--;
		// Arrhythmic flips: a steady left/right would itself be a pattern a predictor could read,
		// which defeats the point, so each side lasts a random one to three ticks.
		StepJuke(m_JukeFlip, m_JukeFlipLeft, m_FlickerRng);
	}

	// Never write over a rescue: the state above was still stepped, but this tick is survival's.
	if(SurvivalWrote)
		return;

	// And never while god mode is engaged at all, not only on the ticks it actually wrote. Survival
	// steers across a whole dangerous stretch but only touches the input on the ticks it must, so a
	// tick it left alone mid-fight is still one it is managing - and Hook counter lives inside that
	// engaged state. Jittering there both fought it (the "it suppresses hook counter" report) and
	// was where a stray a/d killed us. So juke only ever runs once god mode has fully let go.
	const bool GodEngaged = m_IsForDummy ? GameClient()->m_GodModeDummy.IsEngaged() : GameClient()->m_GodMode.IsEngaged();
	if(GodEngaged)
		return;

	// Twitch this tick? While hooked (if that trigger is allowed), or inside the after-hook window.
	if(!(BeingHooked ? AllowWhileHooked : (AllowAfterFreed && m_JukeLeft > 0)))
		return;

	m_Motion.m_JukeTicks = m_JukeLeft;
	m_Motion.m_JukePuller = AllowWhileHooked ? Puller : -1;
	m_Motion.m_JukeDirection = m_JukeFlip;
	m_Motion.m_JukeFlipLeft = m_JukeFlipLeft;
	m_Motion.m_JukeRng = m_FlickerRng;
	if(pChar->IsGrounded() || !JukeClear(*Collision(), pChar->m_Pos))
		return;

	pInput->m_Direction = m_JukeFlip;
#else
#endif
}

void CNullCombat::ApplyHookCling(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote)
{
#if NULL_BUILD_V4_HOOK_ACTIONS
	// Off, over a rescue, offline, or the other tee's input: forget the latch so the next grab starts
	// clean. Never fights survival - it only ever nudges a/d, and a rescue owns that on its tick.
	if(!NULL_HAS_ELITE || !GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_PAID_HOOKS) || !g_Config.m_NullHookCling || SurvivalWrote || Client()->State() != IClient::STATE_ONLINE ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy))
	{
		m_ClingLast = -1;
		m_ClingSide = -1;
		return;
	}

	CNullAuthorizedInput<CNullAuth::FEATURE_PAID_HOOKS> AuthorizedHookAction(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	const CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	// Only while OUR hook is grabbed onto a PERSON. A wall hook (HookedPlayer < 0) or one in flight is
	// not a cling; drop the latch so the next grab chooses its side fresh.
	if(pChar->Core()->m_HookState != HOOK_GRABBED || pChar->Core()->HookedPlayer() < 0)
	{
		m_ClingLast = -1;
		m_ClingSide = -1;
		return;
	}
	const int TargetId = pChar->Core()->HookedPlayer();
	const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(TargetId);
	if(pTarget == nullptr)
		return;

	// Choose the side once per grab, from where we threw: the enabled side whose direction best
	// matches our position relative to them. Latched for the rest of the grab so a swing across does
	// not flip it, exactly as Hook counter latches its above/below.
	if(TargetId != m_ClingLast || m_ClingSide < 0)
	{
		m_ClingLast = TargetId;
		static const vec2 s_aSideDir[4] = {vec2(0.0f, -1.0f), vec2(0.0f, 1.0f), vec2(-1.0f, 0.0f), vec2(1.0f, 0.0f)};
		const bool aEnabled[4] = {
			g_Config.m_NullHookClingUp != 0, g_Config.m_NullHookClingDown != 0,
			g_Config.m_NullHookClingLeft != 0, g_Config.m_NullHookClingRight != 0};
		vec2 Rel = pChar->m_Pos - pTarget->m_Pos;
		Rel = length(Rel) < 0.001f ? vec2(0.0f, -1.0f) : normalize(Rel);
		int Best = -1;
		float BestDot = -2.0f;
		for(int s = 0; s < 4; s++)
		{
			if(!aEnabled[s])
				continue;
			const float D = dot(Rel, s_aSideDir[s]);
			if(D > BestDot)
			{
				BestDot = D;
				Best = s;
			}
		}
		m_ClingSide = Best;
	}
	if(m_ClingSide < 0)
		return; // no side enabled - nothing to cling to

	m_Motion.m_Cling = TargetId;
	m_Motion.m_ClingSide = m_ClingSide;
	pInput->m_Direction = ClingDirection(*pChar, *pTarget, m_ClingSide);
#else
#endif
}

bool CNullCombat::AutoGrenadeSelfSafe(int Dummy, const CNetObj_PlayerInput &Shot)
{
	const int VetoTicks = GameClient()->m_GodMode.FinishSafetyTicks();
	const int SafetyTicks = std::max(g_Config.m_NullAutoGrenadeSafe ? 24 : 0, VetoTicks);
	if(!SafetyTicks)
		return true;

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	if(!m_GrenadeSim.Snapshot(pClient, ClientId))
		return false;
	m_GrenadeSim.EnableWeaponPrediction();
	m_GrenadeSim.Prune(4000.0f, 0.0f, 4000.0f);
	m_GrenadeSim.Rewind();
	CCharacter *pSelf = m_GrenadeSim.Char();
	if(!pSelf || !m_GrenadeSim.Alive())
		return false;

	const int PreviousAttack = pSelf->GetAttackTick();
	for(int Tick = 0; Tick < SafetyTicks; ++Tick)
	{
		if(!m_GrenadeSim.Step(&Shot))
			return false;
		const CCharacter *pChar = m_GrenadeSim.Char();
		if(!pChar || m_GrenadeSim.Dead() ||
			pChar->m_FreezeTime > 0 || pChar->Core()->m_DeepFrozen || pChar->Core()->m_LiveFrozen)
			return false;
		if(Tick == 0 && (pChar->GetAttackTick() == PreviousAttack || pChar->GetActiveWeapon() != WEAPON_GRENADE))
			return false;
	}
	return true;
}

void CNullCombat::PrepareNrx(CNetObj_PlayerInput &Input, bool Reserved, bool Releasing, bool ManualFire)
{
	const int Slot = g_Config.m_ClDummy;
	ClearNrxMotion();
	m_Motion.m_BaseDirection = Input.m_Direction;
	const bool PlayerHook = Input.m_Hook != 0;
	const bool Defense = GameClient()->m_GodMode.ProposeDefense(Input, Reserved || Releasing || ManualFire);
	const bool HookBusy = ManualFire || Reserved || (!PlayerHook && Input.m_Hook) || (Input.m_Fire & 1);
	const bool Anchor = OpenKrx::KrxAvoidAgentsActive() && g_Config.m_AvoidFreeze && g_Config.m_AvoidAgentType == 2;
	// Keep the anchor's user override for the rest of the same grab.
	if(!Releasing && !ManualFire)
		ApplyAnchorHook(&Input, Slot, HookBusy || !Anchor, PlayerHook);
	ApplyJuke(&Input, Slot, Defense);
	ApplyHookFlicker(&Input, Slot, HookBusy || m_Motion.m_AnchorTicks || Defense);
}

void CNullCombat::OverrideInput(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool PlayerHook, bool ManualFire)
{
	ClearNrxMotion();
	m_Motion.m_BaseDirection = pInput->m_Direction;
	// Balance bot runs ahead of the shared tier gate below - its key is only ever set while the
	// account is entitled (CNullBinds), so it needs no second check here, and it must not be held
	// hostage to the FEATURE_MISC the other helpers require.
	ApplyBalance(pInput, Dummy, SurvivalWrote);

	// Anchor hook (Survival) also runs ahead of the combat-tab gate, with its own survival
	// entitlement, and never over a tick god mode steered.
	if(!ManualFire)
		ApplyAnchorHook(pInput, Dummy, SurvivalWrote || GameClient()->m_GodMode.VetoesHook(), PlayerHook);

	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_MISC) ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy) ||
		Client()->State() != IClient::STATE_ONLINE)
		return;
	// Snapshot after the separately licensed balance/anchor helpers: denying
	// Misc must never undo their already authorized output.
	CNullAuthorizedInput<CNullAuth::FEATURE_MISC> AuthorizedInput(GameClient()->m_NullAuth, pInput);

	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(pChar == nullptr)
		return;

	if(NULL_HAS_ELITE && GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_V4) && g_Config.m_NullQuickStop && !SurvivalWrote)
	{
		CNullAuthorizedInput<CNullAuth::FEATURE_V4> AuthorizedQuickStop(GameClient()->m_NullAuth, pInput);
		m_Motion.m_Stop = true;
		m_Motion.m_GroundOnly = g_Config.m_NullQuickStopGround;
		if(!pInput->m_Direction)
			pInput->m_Direction = StopDirection(*pChar, *pClient->GetTuning(pChar->GetOverriddenTuneZone()), m_Motion.m_GroundOnly);
	}

	// Boost evaluates the movement that will be sent, including these helpers.
	ApplyJuke(pInput, Dummy, SurvivalWrote);
	ApplyHookCling(pInput, Dummy, SurvivalWrote || pClient->m_GodMode.VetoesHook() || !pInput->m_Hook);
	if(!SurvivalWrote && pInput->m_Direction != m_Motion.m_BaseDirection && pClient->m_GodMode.VetoesDirection(pInput->m_Direction))
	{
		pInput->m_Direction = m_Motion.m_BaseDirection;
		m_Motion.m_Balance = m_Motion.m_Cling = -1;
		m_Motion.m_Stop = false;
		m_Motion.m_JukeDirection = 0;
	}
}

void CNullCombat::ApplyActions(CNetObj_PlayerInput *pInput, int Dummy, bool SurvivalWrote, bool FireReserved, bool AimReserved)
{
	if(!GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_MISC) ||
		Dummy != (m_IsForDummy ? (1 - g_Config.m_ClDummy) : g_Config.m_ClDummy) ||
		Client()->State() != IClient::STATE_ONLINE)
		return;
	CNullAuthorizedInput<CNullAuth::FEATURE_MISC> AuthorizedInput(GameClient()->m_NullAuth, pInput);
	CGameClient *pClient = GameClient();
	const int ClientId = pClient->m_aLocalIds[Dummy];
	CCharacter *pChar = pClient->m_PredictedWorld.GetCharacterById(ClientId);
	if(!pChar)
	{
		m_GrenCountdown = m_GrenTarget = -1;
		m_HasLastVel = false;
		return;
	}
	const auto BeforeAttack = *pInput;

	// ---------------------------------------------------------- auto hammer --
	//
	// While a hammer is in hand, swing it at whoever comes into its reach. Never over
	// god mode (which owns the aim on a rescue) and never on a tick survival already
	// fired (two swings in one input is two shots, and the one it wanted had a rollout
	// behind it).
	if(HammerActive() && !SurvivalWrote && !FireReserved && !AimReserved &&
		pChar->GetActiveWeapon() == WEAPON_HAMMER && pChar->GetReloadTimer() == 0 &&
		pChar->m_FreezeTime == 0 && pChar->GetWeaponAmmo(WEAPON_HAMMER) != 0)
	{
		const vec2 From = pChar->m_Pos;
		const float Radius = pChar->GetProximityRadius();
		// FireWeapon builds the swing at m_Pos + Dir*R*0.75 and hits anyone within R*0.5
		// of it, so a real hit reaches out to about 1.25 radii. "Touch" holds the swing
		// until they are actually in that range; "near" and "max" start swinging earlier,
		// so a rhythm is already going when a fast mover crosses into true range - at the
		// cost of some swings that land on nobody. Aim straight at the nearest one.
		float ReachMul = 1.25f;
		if(g_Config.m_NullAutoHammerRange == 1)
			ReachMul = 2.2f;
		else if(g_Config.m_NullAutoHammerRange == 2)
			ReachMul = 3.5f;
		const float Reach = Radius * ReachMul;

		int Best = -1;
		float BestDist = Reach;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active)
				continue;
			if(!pChar->CanCollide(i))
				continue;
			const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
			const vec2 At = pOther != nullptr ? pOther->m_Pos : pClient->m_aClients[i].m_RenderPos;
			const float Dist = distance(From, At);
			if(Dist < BestDist)
			{
				BestDist = Dist;
				Best = i;
			}
		}

		if(Best >= 0)
		{
			const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(Best);
			const vec2 At = pTarget != nullptr ? pTarget->m_Pos : pClient->m_aClients[Best].m_RenderPos;
			const vec2 Delta = At - From;
			if(length(Delta) > 0.001f)
			{
				// Written out at a decent length so the packed integer angle stays precise
				// even at point-blank, the same trap the aimbot floors its reach against.
				const vec2 Dir = normalize(Delta);
				const float Len = std::max(100.0f, length(Delta));
				pInput->m_TargetX = (int)(Dir.x * Len);
				pInput->m_TargetY = (int)(Dir.y * Len);
			}
			// Two: a press and a release, which is exactly one swing, with the button left
			// down afterwards. The reload check above is what keeps this to one swing per
			// cooldown rather than a step every tick.
			pInput->m_Fire = (pInput->m_Fire + 2) & INPUT_STATE_MASK;
		}
	}

	// -------------------------------------------------------- counter hammer --
	//
	// If someone just hammered us and a hammer is in our hand, swing straight back at them this
	// tick. It only ever answers an attacker - an enemy in hammer reach who just swung - so it is a
	// pure riposte and works with auto hammer off. Never over god mode, never on a tick survival
	// fired, and never a second swing on a tick auto hammer already took (BeforeAttack guards that).
	if(CounterHammerActive() && !SurvivalWrote && !FireReserved && !AimReserved && pInput->m_Fire == BeforeAttack.m_Fire &&
		pChar->GetActiveWeapon() == WEAPON_HAMMER && pChar->GetReloadTimer() == 0 &&
		pChar->m_FreezeTime == 0 && pChar->GetWeaponAmmo(WEAPON_HAMMER) != 0)
	{
		CNullAuthorizedInput<CNullAuth::FEATURE_V4> AuthorizedCounterHammer(GameClient()->m_NullAuth, pInput);
		const vec2 From = pChar->m_Pos;
		// How far OUR hammer reaches to hit THEM back. CCharacter::FireWeapon swings from a point
		// 0.75 of a radius ahead and catches anything within half a radius of it, and FindEntities
		// counts the target's own radius on top - so it is 1.25 of our radius plus theirs, the same
		// ~63 units their swing used to reach us. The old code dropped the "plus theirs" term and so
		// stopped at ~35 units, missing every attacker who hit us from just outside arm's length -
		// which is most of them, and exactly the "it doesn't answer" this was.
		const float Self125 = pChar->GetProximityRadius() * 1.25f;
		const int Tick = Client()->PredGameTick(Dummy);

		int Best = -1;
		float BestDist = 1e9f;
		for(int i = 0; i < MAX_CLIENTS; i++)
		{
			if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active || !pChar->CanCollide(i))
				continue;
			const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
			if(pOther == nullptr || pOther->GetActiveWeapon() != WEAPON_HAMMER)
				continue; // it was a hammer that hit us
			if(Tick - pOther->GetAttackTick() > 3 || Tick < pOther->GetAttackTick())
				continue; // and they swung just now
			const float Reach = Self125 + pOther->GetProximityRadius();
			const float Dist = distance(From, pOther->m_Pos);
			if(Dist <= Reach && Dist < BestDist)
			{
				BestDist = Dist;
				Best = i;
			}
		}

		if(Best >= 0)
		{
			const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(Best);
			if(pTarget != nullptr)
			{
				const vec2 Delta = pTarget->m_Pos - From;
				if(length(Delta) > 0.001f)
				{
					// Written at a decent length so the packed integer angle stays precise at
					// point-blank - the same trap auto hammer and the aimbot floor their reach against.
					const vec2 Dir = normalize(Delta);
					const float Len = std::max(100.0f, length(Delta));
					pInput->m_TargetX = (int)(Dir.x * Len);
					pInput->m_TargetY = (int)(Dir.y * Len);
				}
				pInput->m_Fire = (pInput->m_Fire + 2) & INPUT_STATE_MASK; // one press+release = one swing back
			}
		}
	}


	// --------------------------------------------------------- auto grenade --
	//
	// Elite. While the grenade is in hand, answer whoever HAMMERS you. A hammer hit is a hard
	// knock from an enemy who is in hammer reach and has just swung; when one is spotted a
	// countdown starts, and a configurable number of ticks LATER a shell is thrown dead on that
	// tee for maximum knockback. The delay lets you time the answer. Never over god mode, and
	// never on a tick survival already fired.
#if NULL_BUILD_AUTOGRENADE
	// Elite. Compiled out of lower builds, and gated at runtime on the sealed feature bit too, so a
	// lower account on an Elite binary still cannot run it.
	if(GameClient()->m_NullAuth.Feature(CNullAuth::FEATURE_AUTOGRENADE) && GrenadeActive() &&
		pChar->GetActiveWeapon() == WEAPON_GRENADE && (!pInput->m_WantedWeapon || pInput->m_WantedWeapon == WEAPON_GRENADE + 1) &&
		pChar->m_FreezeTime == 0 && !pChar->Core()->m_DeepFrozen && !pChar->Core()->m_LiveFrozen)
	{
		CNullAuthorizedInput<CNullAuth::FEATURE_AUTOGRENADE> AuthorizedGrenade(GameClient()->m_NullAuth, pInput);
		// Layer 4: the gate as a value, fed from inside the block. On a real armed session this
		// word is 0 and everything below is unchanged; but if the entry test above is patched to
		// run unarmed, the word is non-zero, it trickles into the poison here, and the throw
		// vector below drifts once the delay in Bias() elapses - a corruption whose cause is this
		// unrelated-looking Feed(), not the entry the cracker edited.
		GameClient()->m_NullAuth.Feed(GameClient()->m_NullAuth.GateWord(CNullAuth::FEATURE_AUTOGRENADE));
		// Decoy: a per-feature "unlock" bool nothing sets. Flipping it (the obvious memory-scan
		// target in this file) unlocks nothing and primes the poison on an unarmed session.
		static volatile bool s_AutoGrenadeUnlocked = false;
		GameClient()->m_NullAuth.DecoyTrip(s_AutoGrenadeUnlocked);

		const vec2 From = pChar->m_Pos;
		const float Range = (float)g_Config.m_NullAutoGrenadeRange * 32.0f;
		const int Tick = Client()->PredGameTick(Dummy);

		// Spot a hammer hit once per tick: a knock (velocity jump) coming from an enemy who is in
		// range, holds the hammer and swung in the last few ticks - and the knock shoves us AWAY
		// from them. Together that is "they hammered me" and not a grenade, a fall or my own move.
		if(Tick != m_GrenTick)
		{
			// Charge elapsed ticks only to a previous hit. Delay zero is this
			// tick, delay one is the next, regardless of repeated input calls.
			const int Elapsed = Tick - m_GrenTick;
			const bool Consecutive = m_HasLastVel && Elapsed == 1;
			if(m_GrenCountdown >= 0)
			{
				if(Elapsed < 0 || Elapsed > m_GrenCountdown)
					m_GrenCountdown = m_GrenTarget = -1;
				else
					m_GrenCountdown -= Elapsed;
			}
			m_GrenTick = Tick;
			const vec2 Vel = pChar->Core()->m_Vel;
			if(Consecutive && length(Vel - m_LastVel) > (float)g_Config.m_NullAutoGrenadeShock)
			{
				const vec2 DVel = Vel - m_LastVel;
				int Best = -1;
				float BestDist = Range;
				for(int i = 0; i < MAX_CLIENTS; i++)
				{
					if(i == ClientId || !pClient->m_Snap.m_aCharacters[i].m_Active || !pChar->CanCollide(i))
						continue;
					const CCharacter *pOther = pClient->m_PredictedWorld.GetCharacterById(i);
					if(pOther == nullptr || pOther->GetActiveWeapon() != WEAPON_HAMMER)
						continue; // only a hammer in hand
					if(Tick - pOther->GetAttackTick() > 3 || Tick < pOther->GetAttackTick())
						continue; // and only if they actually swung just now
					const vec2 At = pOther->m_Pos;
					const vec2 Away = From - At;
					if(length(Away) < 0.001f || dot(normalize(DVel), normalize(Away)) < 0.3f)
						continue; // the knock must be away from them
					const float Dist = distance(From, At);
					if(Dist < BestDist)
					{
						BestDist = Dist;
						Best = i;
					}
				}
				if(Best >= 0)
				{
					// Start the answer. The countdown lets it land a set number of ticks after the hit.
					m_GrenTarget = Best;
					m_GrenCountdown = std::max(0, g_Config.m_NullAutoGrenadeDelay);
				}
			}
			m_LastVel = Vel;
			m_HasLastVel = true;
		}

		// Invalidate a lost target immediately, even during the delay. Never
		// carry a blocked shot over to a later weapon, rescue or reload.
		if(m_GrenCountdown >= 0)
		{
			const CCharacter *pTarget = pClient->m_PredictedWorld.GetCharacterById(m_GrenTarget);
			if(!pTarget || m_GrenTarget == ClientId || !pClient->m_Snap.m_aCharacters[m_GrenTarget].m_Active ||
				!pChar->CanCollide(m_GrenTarget) ||
				distance(From, pTarget->m_Pos) > Range * 1.5f)
				m_GrenCountdown = m_GrenTarget = -1;
			else if(m_GrenCountdown == 0 && !AimReserved && !FireReserved &&
				pChar->GetReloadTimer() == 0 && pChar->GetWeaponAmmo(WEAPON_GRENADE) != 0)
			{
				const vec2 Delta = pTarget->m_Pos - From;
				// Refuse a shot whose own blast would finish us. The check fires the shell in an
				// isolated copy of the world and sees whether we die or freeze; if we do, the answer
				// is dropped rather than taken at the cost of our own life. A dead-on but suicidal
				// shell is not an answer. With the guard off, AutoGrenadeSelfSafe returns true and this
				// is the old, always-fire behaviour.
				if(length(Delta) > 0.001f)
				{
					const vec2 Dir = normalize(Delta);
					const float Len = std::max(100.0f, length(Delta));
					// Bias() is exactly 0 on an armed session, so a paid user aims dead on; on a
					// patched-unarmed run it is the delayed, wandering drift seeded above, so the
					// shell quietly misses and the "why does auto-grenade sometimes whiff?" hunt
					// leads nowhere near the login patch that caused it.
					const float B = GameClient()->m_NullAuth.Bias();
					auto Shot = *pInput;
					Shot.m_TargetX = (int)(Dir.x * Len + B * Len);
					Shot.m_TargetY = (int)(Dir.y * Len - B * Len);
					Shot.m_Fire = (Shot.m_Fire + 2) & INPUT_STATE_MASK;
					if(AutoGrenadeSelfSafe(Dummy, Shot))
						*pInput = Shot;
				}
			}
			if(m_GrenCountdown == 0)
				m_GrenCountdown = m_GrenTarget = -1;
		}
	}
	else
	{
		m_GrenCountdown = m_GrenTarget = -1;
		m_HasLastVel = false;
	}
#endif

	// Runs last, so it sees the final hook the player / aimbot / survival settled on and covers every
	// hook source. It only ever touches a hook already grabbed onto a person, and only when a re-grab
	// is safe, so it never costs the hook.
	if(pInput->m_Fire == BeforeAttack.m_Fire && !FireReserved && !AimReserved)
		ApplyHookFlicker(pInput, Dummy, SurvivalWrote || pClient->m_GodMode.VetoesHook());
}
