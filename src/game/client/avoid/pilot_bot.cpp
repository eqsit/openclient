#include "pilot_bot.h"
#include "avoid.h"
#include "rocket_save.h"

#include <engine/engine.h>
#include <engine/shared/config.h>

#include <game/client/gameclient.h>
#include <game/client/krx/flow_field.h>
#include <game/client/krx/msvc_sort.h>
#include <game/client/krx/parallel_prediction.h>
#include <game/client/prediction/entities/character.h>
#include <game/collision.h>
#include <game/mapitems.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace OpenKrx
{
namespace
{
int ClosestPilotTarget(CGameClient *pGameClient, int Id)
{
	const auto &Own = pGameClient->m_aClients[Id];
	if(Own.m_Solo || Own.m_Spec || Own.m_HookHitDisabled)
		return -1;
	int BestId = -1;
	float BestDistance = 0;
	for(auto *pCharacter = static_cast<CCharacter *>(pGameClient->KrxPredictedWorld().FindFirst(CGameWorld::ENTTYPE_CHARACTER)); pCharacter; pCharacter = static_cast<CCharacter *>(pCharacter->TypeNext()))
	{
		const int OtherId = pCharacter->GetId();
		if(OtherId < 0 || OtherId >= MAX_CLIENTS || OtherId == Id)
			continue;
		const auto &Other = pGameClient->m_aClients[OtherId];
		if(!Other.m_Active || Other.m_Solo || Other.m_Spec || !pGameClient->m_Teams.CanCollide(OtherId, Id))
			continue;
		const float Distance = distance(pGameClient->m_LocalCharacterPos, Other.m_Predicted.m_Pos);
		if(BestId < 0 || Distance < BestDistance)
		{
			BestId = OtherId;
			BestDistance = Distance;
		}
	}
	return BestId;
}

bool Step(CGameWorld &World, int Id, const CNetObj_PlayerInput &Input)
{
	auto *pLocal = World.GetCharacterById(Id);
	if(!pLocal)
		return false;
	pLocal->OnDirectInput(&Input);
	++World.m_GameTick;
	pLocal->OnPredictedInput(&Input);
	World.Tick();
	World.m_PredictedEvents.clear();
	return World.GetCharacterById(Id) != nullptr;
}

bool SafeStep(CGameWorld &World, int Id, const CNetObj_PlayerInput &Input, bool Edge)
{
	if(!Step(World, Id, Input))
		return false;
	const auto *pLocal = World.GetCharacterById(Id);
	// 317f80 reads persistent FreezeTime, not IsInFreeze; Pilot additionally
	// rejects raw game-layer death at the post-tick position (33ba40).
	return pLocal->m_FreezeTime <= 0 && (Edge || World.Collision()->GetTileIndex(World.Collision()->GetPureMapIndex(vec2((int)pLocal->m_Pos.x, (int)pLocal->m_Pos.y))) != TILE_DEATH);
}

vec2 GuidedDirection(const CMovementSequenceSearch::CContext &Context, vec2 Position, bool &Guided)
{
	if(Context.m_Mode == 1 || Context.m_Mode == 2)
	{
		const vec2 Delta = Context.m_Target - Position;
		return Delta == vec2(0, 0) ? vec2(0, 0) : normalize(Delta);
	}
	const auto *pCell = Context.m_pField ? Context.m_pField->At(Position) : nullptr;
	if(!pCell || !pCell->Reachable())
	{
		Guided = false;
		return vec2(0, 0);
	}
	return -pCell->m_Flow;
}

void BiasedJump(std::mt19937 &Random, CNetObj_PlayerInput &Input, float Dy)
{
	if(Dy < -0.5f && CMovementSequenceSearch::Unit(Random) < 0.5f)
		Input.m_Jump = 1;
	else if(CMovementSequenceSearch::Unit(Random) < 0.1f)
		Input.m_Jump = (int)(Random() >> 31);
	else
		Input.m_Jump = 0;
}
}

uint32_t CMovementSequenceSearch::Uniform(std::mt19937 &Random, uint32_t Count)
{
	if(!Count)
		return 0;
	uint64_t Product = (uint64_t)Random() * Count;
	while((uint32_t)Product < (uint32_t)(-Count) % Count)
		Product = (uint64_t)Random() * Count;
	return (uint32_t)(Product >> 32);
}

float CMovementSequenceSearch::Unit(std::mt19937 &Random)
{
	return (float)(Random() >> 8) * 0x1p-24f;
}

bool CMovementSequenceSearch::UpdateCommands(CNetObj_PlayerInput &Cached, const CNetObj_PlayerInput &Input)
{
	// Clearing a counter can wrap it through multiple presses. A different
	// weapon or shot also invalidates the physics of the remaining steps.
	const bool Changed = Cached.m_Fire != Input.m_Fire || Cached.m_WantedWeapon != Input.m_WantedWeapon ||
		Cached.m_NextWeapon != Input.m_NextWeapon || Cached.m_PrevWeapon != Input.m_PrevWeapon;
	Cached.m_Fire = Input.m_Fire;
	Cached.m_WantedWeapon = Input.m_WantedWeapon;
	Cached.m_NextWeapon = Input.m_NextWeapon;
	Cached.m_PrevWeapon = Input.m_PrevWeapon;
	Cached.m_PlayerFlags = Input.m_PlayerFlags;
	return Changed;
}

std::vector<CNetObj_PlayerInput> CMovementSequenceSearch::GenerateEdge(std::mt19937 &Random, const CNetObj_PlayerInput &Base, vec2 Position, vec2 Velocity, vec2 Target, int Depth)
{
	std::vector<CNetObj_PlayerInput> vInputs;
	vInputs.reserve(Depth);
	auto Input = Base;
	for(int Tick = 0; Tick < Depth; ++Tick)
	{
		const vec2 Delta = Target - Position;
		const vec2 Direction = Delta == vec2(0, 0) ? vec2(0, 0) : normalize(Delta);
		if((Tick & 1) == 0)
			Input.m_Direction = Unit(Random) < 0.5f ? (Direction.x < -0.1f ? -1 : (int)(Direction.x > 0.1f)) : (int)Uniform(Random, 3) - 1;
		BiasedJump(Random, Input, Direction.y);
		Input.m_Hook = 0;
		vInputs.push_back(Input);
		// Original generator extrapolates velocity by .02 and never simulates
		// this guide position; physical validation happens in a fresh world.
		Position += Velocity * 0.02f;
	}
	return vInputs;
}

std::vector<CNetObj_PlayerInput> CMovementSequenceSearch::GeneratePilot(std::mt19937 &Random, const CNetObj_PlayerInput &Base, const CContext &Context, vec2 Position, vec2 Velocity, int Depth, bool Guided)
{
	std::vector<CNetObj_PlayerInput> vInputs;
	vInputs.reserve(Depth);
	auto Input = Base;
	for(int Tick = 0; Tick < Depth; ++Tick)
	{
		vec2 Direction(0, 0);
		if(Guided)
			Direction = GuidedDirection(Context, Position, Guided);
		if(Guided)
		{
			Input.m_TargetX = (int)(Direction.x * 500.0f);
			Input.m_TargetY = (int)(Direction.y * 500.0f);
			Input.m_Direction = Unit(Random) < 0.8f ? (Direction.x < -0.1f ? -1 : (int)(Direction.x > 0.1f)) : (int)Uniform(Random, 3) - 1;
			BiasedJump(Random, Input, Direction.y);
			if(Unit(Random) < 0.5f)
				Input.m_Hook = (int)(Random() >> 31);
		}
		else if(Tick % 3 == 0)
		{
			Input.m_Direction = (int)Uniform(Random, 3) - 1;
			Input.m_Hook = (int)(Random() >> 31);
			Input.m_Jump = (int)(Random() >> 31);
			const float Fraction = Unit(Random);
			const float Angle = (Fraction + Fraction) * pi;
			Input.m_TargetX = (int)(std::cos(Angle) * 500.0f);
			Input.m_TargetY = (int)(std::sin(Angle) * 500.0f);
		}
		vInputs.push_back(Input);
		Position += Velocity * 0.02f;
	}
	return vInputs;
}

bool CMovementSequenceSearch::Validate(const CContext &Context, const std::vector<CNetObj_PlayerInput> &vInputs)
{
	CGameWorld Copy;
	Copy.CopyWorldIsolated(Context.m_pWorld);
	if(!Copy.GetCharacterById(Context.m_Id))
		return false;
	for(const auto &Input : vInputs)
		if(!SafeStep(Copy, Context.m_Id, Input, Context.m_Edge))
			return false;
	return !Context.m_Edge || Copy.GetCharacterById(Context.m_Id)->m_FreezeTime <= 0;
}

float CMovementSequenceSearch::Score(const CContext &Context, const std::vector<CNetObj_PlayerInput> &vInputs)
{
	CGameWorld Copy;
	Copy.CopyWorldIsolated(Context.m_pWorld);
	float Penalty = 0;
	for(const auto &Input : vInputs)
	{
		if(!Step(Copy, Context.m_Id, Input))
			return -1;
		const auto *pLocal = Copy.GetCharacterById(Context.m_Id);
		if(!Context.m_Edge)
		{
			if(Context.m_Mode == 1 || (Context.m_Mode == 2 && !Context.m_FollowPath))
			{
				if(Context.m_Mode == 2 && pLocal->Core()->HookedPlayer() == Context.m_TargetId)
					Penalty = 99999.0f;
			}
			else
			{
				const auto *pCell = Context.m_pField ? Context.m_pField->At(pLocal->m_Pos) : nullptr;
				if(!pCell || !pCell->Reachable())
					Penalty += 50.0f;
				else if(length(pLocal->Core()->m_Vel) > 1.0f)
					Penalty += 1.0f + dot(pCell->m_Flow, normalize(pLocal->Core()->m_Vel));
			}
		}
	}
	auto *pLocal = Copy.GetCharacterById(Context.m_Id);
	if(!pLocal)
		return -1;
	if(Context.m_Edge)
		return distance(pLocal->m_Pos, Context.m_Target) + (pLocal->IsGrounded() ? 0.0f : 5000.0f);
	if(Context.m_Mode == 1 || (Context.m_Mode == 2 && !Context.m_FollowPath))
		return distance(pLocal->m_Pos, Context.m_Target) + Penalty;
	const auto *pCell = Context.m_pField ? Context.m_pField->At(pLocal->m_Pos) : nullptr;
	return (pCell ? pCell->m_Cost : 999999.0f) + Penalty;
}

float CMovementSequenceSearch::Evaluate(const CContext &Context, const std::vector<CNetObj_PlayerInput> &vInputs)
{
	// Teleports can resolve differently on the scoring pass.
	return Validate(Context, vInputs) ? Score(Context, vInputs) : -1.0f;
}

const CMovementSequenceSearch::CCandidate *CMovementSequenceSearch::RecheckTopK(const CContext &Context, const std::vector<CCandidate> &vCandidates, int TopK)
{
	const CCandidate *pFirst = nullptr;
	for(int I = 0; I < TopK && I < (int)vCandidates.size(); ++I)
	{
		const auto &Candidate = vCandidates[I];
		// Finish the entire batch even after finding a usable sequence.
		if(Validate(Context, Candidate.m_vInputs) && !Candidate.m_vInputs.empty() && !pFirst)
			pFirst = &Candidate;
	}
	return pFirst;
}

std::vector<CMovementSequenceSearch::CCandidate> CMovementSequenceSearch::Search(const CContext &Context, const CNetObj_PlayerInput &Base, int Population, int Depth, IEngine *pEngine)
{
	if(Population <= 0 || Depth <= 0 || !Context.m_pWorld)
		return {};
	const auto *pLocal = const_cast<CGameWorld *>(Context.m_pWorld)->GetCharacterById(Context.m_Id);
	if(!pLocal)
		return {};
	const vec2 Position = pLocal->m_Pos, Velocity = pLocal->Core()->m_Vel;
	std::vector<CCandidate> vPopulation(Population);
	// Validate and Score each clone the same snapshot. Neither processes
	// network updates or door entities; the map stays read-only until join.
	RunPredictionRanges(pEngine, Population, [&](int Begin, int End) {
		std::random_device Seed;
		for(int Index = Begin; Index < End; ++Index)
		{
			std::mt19937 Random(Seed());
			auto &Candidate = vPopulation[Index];
			Candidate.m_vInputs = Context.m_Edge ?
				GenerateEdge(Random, Base, Position, Velocity, Context.m_Target, Depth) :
				GeneratePilot(Random, Base, Context, Position, Velocity, Depth, (float)Index < (float)Population * 0.5f);
			Candidate.m_Score = Evaluate(Context, Candidate.m_vInputs);
		}
	});
	vPopulation.erase(std::remove_if(vPopulation.begin(), vPopulation.end(), [](const auto &Candidate) { return !(Candidate.m_Score >= 0); }), vPopulation.end());
	MsvcSort(vPopulation.begin(), vPopulation.end(), (ptrdiff_t)vPopulation.size(), [](const auto &A, const auto &B) { return A.m_Score < B.m_Score; });
	return vPopulation;
}

void CMovementSequenceSearch::PrepareWorld(CGameClient *pGameClient, CGameWorld &World, int Id)
{
	World.CopyWorldIsolated(&pGameClient->KrxPredictedWorld());
	World.m_WorldConfig.m_KrxPrediction = true;
	World.m_WorldConfig.m_KrxAvoidDeath = false;
	World.m_WorldConfig.m_KrxAvoidTeles = false;
	World.m_WorldConfig.m_KrxExplosionStrengthValid = true;
	World.m_WorldConfig.m_KrxExplosionStrength = pGameClient->m_aTuning[g_Config.m_ClDummy].m_ExplosionStrength;
	for(int Other = 0; Other < MAX_CLIENTS; ++Other)
	{
		auto *pCharacter = World.GetCharacterById(Other);
		if(!pCharacter || Other == Id || pCharacter->m_IsLocal)
			continue;
		if(!g_Config.m_AvoidPlayerPrediction || pGameClient->IsOtherTeam(Other) || (!pGameClient->m_Snap.m_aCharacters[Other].m_Active && pCharacter->m_SnapTicks > 10))
			delete pCharacter;
	}
}

void CPilotBot::OnReset()
{
	// Explicit host lifecycle/profile resets invalidate a plan for the old tee.
	// Ordinary temporary eligibility gates still preserve original agent state.
	*this = {};
}

CNetObj_PlayerInput CPilotBot::AdjustInput(CGameClient *pGameClient, CNetObj_PlayerInput Input, int ClientId)
{
	// A temporary gate may keep a plan, but no other tee or simulation may use it.
	const int Slot = g_Config.m_ClDummy;
	const bool Tas = pGameClient->m_Tas.Active();
	if(m_OwnerSlot != Slot || m_OwnerClientId != ClientId || m_OwnerTas != Tas)
	{
		OnReset();
		m_OwnerSlot = Slot;
		m_OwnerClientId = ClientId;
		m_OwnerTas = Tas;
	}
	if(g_Config.m_AvoidAgentType != 4 || !g_Config.m_AvoidFreeze)
		return Input;
	if(AvoidGate(pGameClient, ClientId, Input) != EAvoidGate::Pass)
		return Input;
	const int Mode = g_Config.m_AvoidPilotBotMode;
	if(Mode != m_Mode)
	{
		// Switching modes drops the plan but preserves follow progress.
		m_Mode = Mode;
		m_qPlan.clear();
		m_ReuseTicks = 0;
		m_PathTarget.reset();
		pGameClient->m_Tas.ResetFollowPath();
	}
	if(!HasAvoidSnapshot(pGameClient))
		return Input;
	CGameWorld World;
	CMovementSequenceSearch::PrepareWorld(pGameClient, World, ClientId);
	auto *pLocal = World.GetCharacterById(ClientId);
	if(!pLocal)
		return Input;
	if(!m_HaveCachedInput)
	{
		// 33aff0 reads character+2d0 = core+e8, produced by PreTick25b8b0.
		m_CachedInput = pLocal->Core()->m_Input;
		m_HaveCachedInput = true;
	}
	if(CMovementSequenceSearch::UpdateCommands(m_CachedInput, Input))
	{
		m_qPlan.clear();
		m_ReuseTicks = 0;
	}
	int TargetId = Mode == 2 ? ClosestPilotTarget(pGameClient, ClientId) : -1;
	if(TargetId >= 0 && !World.GetCharacterById(TargetId))
		TargetId = -1;
	if(m_ReuseTicks > 0 && !m_qPlan.empty())
	{
		m_CachedInput = m_qPlan.front();
		m_CachedInput.m_PlayerFlags = Input.m_PlayerFlags;
		m_qPlan.pop_front();
		--m_ReuseTicks;
		return m_CachedInput;
	}
	CMovementSequenceSearch::CContext Context;
	Context.m_pWorld = &World;
	Context.m_Id = ClientId;
	Context.m_Mode = Mode;
	Context.m_Target = pLocal->m_Pos;
	Context.m_TargetId = TargetId;
	if(Mode == 1)
		Context.m_Target += pGameClient->m_Controls.m_aMousePos[Slot];
	else if(Mode == 2)
	{
		auto *pTarget = World.GetCharacterById(Context.m_TargetId);
		if(!pTarget)
			return Input;
		Context.m_Target = pTarget->m_Pos;
		const float NearDistance = (float)pGameClient->m_aTuning[0].m_HookLength * 0.5f;
		if(distance(pLocal->m_Pos, Context.m_Target) < NearDistance)
			m_FollowState = m_StationaryTicks = 0;
		else
		{
			m_StationaryTicks = distance(pLocal->m_Pos, m_LastLocal) < 10.0f ? m_StationaryTicks + 1 : 0;
			if(m_StationaryTicks > 100)
				m_FollowState = 1;
		}
		m_LastLocal = pLocal->m_Pos;
		Context.m_FollowPath = m_FollowState == 1;
		if(Context.m_FollowPath)
		{
			// A sharp reversal can leave the target near the old field goal.
			// Check both the last observation and the cached goal.
			constexpr float RepathDistance = 192.0f;
			if(distance(Context.m_Target, m_LastTarget) > RepathDistance)
				m_PathTarget.reset();
			if((!m_PathTarget && !pGameClient->m_Tas.FlowField().Ready()) ||
				distance(Context.m_Target, m_PathTarget.value_or(vec2(-1, -1))) > RepathDistance)
			{
				// A reversal can select the same coordinates as the old TAS goal.
				pGameClient->m_Tas.ResetFollowPath();
				m_PathTarget = Context.m_Target;
			}
		}
		m_LastTarget = Context.m_Target;
		if(Context.m_FollowPath)
		{
			// Near the initial (-1,-1) goal only a ready field can be reused.
			Context.m_pField = m_PathTarget ? pGameClient->m_Tas.FollowPlayerField(*m_PathTarget) : &pGameClient->m_Tas.FlowField();
			if(!Context.m_pField)
				return Input;
		}
	}
	if(Mode == 0)
	{
		Context.m_pField = pGameClient->m_Tas.PilotField();
		if(!Context.m_pField)
			return Input;
	}
	auto vPopulation = CMovementSequenceSearch::Search(Context, m_CachedInput, g_Config.m_AvoidPilotBotPopulationSize, g_Config.m_AvoidPilotBotExplorationDepth, pGameClient->KrxEngine());
	if(vPopulation.empty())
		return Input;
	if(const auto *pBest = CMovementSequenceSearch::RecheckTopK(Context, vPopulation, g_Config.m_AvoidPilotBotTopKCandidates))
	{
		m_qPlan.assign(pBest->m_vInputs.begin(), pBest->m_vInputs.end());
		m_ReuseTicks = g_Config.m_AvoidPilotBotSequenceLength;
		m_CachedInput = m_qPlan.front();
		m_qPlan.pop_front();
		--m_ReuseTicks;
		return m_CachedInput;
	}
	m_CachedInput = vPopulation.front().m_vInputs.front();
	return m_CachedInput;
}
}
