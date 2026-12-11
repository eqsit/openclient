// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#include "legit_avoid.h"
#include <algorithm>
#include <cstdlib>
#include <game/client/prediction/entities/character.h>

namespace {
bool AgainstMovement(int Direction, float Horizontal)
{
	return (Direction < 0 && Horizontal > 0.0f) || (Direction > 0 && Horizontal < 0.0f);
}
bool ManualHookBalance(const CNetObj_PlayerInput &Input)
{
	return Input.m_Hook && AgainstMovement(Input.m_Direction, (float)Input.m_TargetX);
}
}

CNullLegitAvoid::SDecision CNullLegitAvoid::Decide(CNullSim &Sim, const CNetObj_PlayerInput &Held, bool ProtectHook)
{
	SDecision Decision;
	bool PreserveBalance = ManualHookBalance(Held);
	bool FirstRollout = true, SlowAttachedHook = false;
	const auto SafeTicks = [&](int Direction, bool Cut, int DelayTicks) {
		Sim.Rewind();
		if(FirstRollout)
		{
			// An attached rope keeps pulling from its anchor even after the mouse
			// has turned elsewhere. Preserve that counter-input too.
			if(Held.m_Hook && Sim.Alive() && Sim.Char()->Core()->m_HookState == HOOK_GRABBED)
				PreserveBalance |= AgainstMovement(Held.m_Direction, Sim.Char()->Core()->m_HookPos.x - Sim.Char()->m_Pos.x);
			SlowAttachedHook = Held.m_Hook && Held.m_Direction != 0 && Sim.Alive() &&
				Sim.Char()->Core()->m_HookState == HOOK_GRABBED && std::abs(Sim.Char()->Core()->m_Vel.x) <= 3.0f;
			FirstRollout = false;
		}
		for(int Tick = 0; Tick < HORIZON; ++Tick)
		{
			auto Input = Held;
			if(Tick >= DelayTicks) { Input.m_Direction = Direction; if(Cut) Input.m_Hook = 0; }
			if(!Sim.Step(&Input) || Sim.Dead() || Sim.Frozen()) return Tick;
		}
		return HORIZON;
	};
	const int HeldDirection = std::clamp(Held.m_Direction, -1, 1);
	const int Original = SafeTicks(HeldDirection, false, 0);
	if(Original == HORIZON) { Sim.Rewind(); return Decision; }
	int Best = Original, BestDirection = HeldDirection;
	for(int Direction : {0, -1, 1})
	{
		// Releasing A/D also removes the player's counter-pull, even if we do
		// not press the opposite key. Keep it across hook throws and re-grabs.
		if(PreserveBalance && Direction != HeldDirection) continue;
		// Do not turn a deliberate, slow hooked approach into an automatic
		// retreat. Keep the original A/D search for all other movement.
		if(SlowAttachedHook && Direction == -HeldDirection) continue;
		const int Safe = SafeTicks(Direction, false, 0);
		if(Safe > Best || (Safe == Best && Safe > Original && std::abs(Direction - HeldDirection) < std::abs(BestDirection - HeldDirection)))
		{ Best = Safe; BestDirection = Direction; }
	}
	// Include the next input publication tick when deciding whether we can wait.
	if(Best > Original && (Best < HORIZON || SafeTicks(BestDirection, false, 2) < HORIZON))
	{ Decision.m_Direction = BestDirection; Decision.m_ChangeDirection = true; }
	if(ProtectHook && Held.m_Hook && Best < HORIZON)
	{
		int Released = -1, ReleaseDirection = HeldDirection, Delayed = -1;
		for(int Direction : {HeldDirection, 0, -1, 1})
		{
			if(PreserveBalance && Direction != HeldDirection) continue;
			if(SlowAttachedHook && Direction == -HeldDirection) continue;
			const int Safe = SafeTicks(Direction, true, 0);
			if(Safe > Released) { Released = Safe; ReleaseDirection = Direction; }
			Delayed = std::max(Delayed, SafeTicks(Direction, true, 2));
		}
		if(Released == HORIZON && Delayed < HORIZON)
		{
			Decision.m_CutHook = true;
			Decision.m_Direction = ReleaseDirection;
			Decision.m_ChangeDirection = ReleaseDirection != HeldDirection;
		}
	}
	Sim.Rewind();
	return Decision;
}
void CNullLegitAvoid::Think(CGameClient *pClient, int ClientId, const CNetObj_PlayerInput &Held, bool ProtectHook)
{
	Reset();
	if(!m_Sim.Snapshot(pClient, ClientId) || m_Sim.Frozen() || m_Sim.Dead()) return;
	m_Sim.Prune(320.0f, 320.0f, 640.0f);
	m_Decision = Decide(m_Sim, Held, ProtectHook);
	m_HeldDirection = Held.m_Direction;
	m_HeldJump = Held.m_Jump;
	m_HeldHook = Held.m_Hook;
	m_Ready = true;
}
void CNullLegitAvoid::Apply(CNetObj_PlayerInput *pInput) const
{
	// A changed key needs a fresh prediction, not yesterday's correction.
	if(!m_Ready || pInput->m_Direction != m_HeldDirection || pInput->m_Jump != m_HeldJump || pInput->m_Hook != m_HeldHook) return;
	// The mouse can turn after the render calculation. Reject the whole stale
	// direction/release combination rather than publish only half of that plan.
	if(ManualHookBalance(*pInput) && m_Decision.m_ChangeDirection && m_Decision.m_Direction != pInput->m_Direction) return;
	if(m_Decision.m_ChangeDirection) pInput->m_Direction = m_Decision.m_Direction;
	if(m_Decision.m_CutHook) pInput->m_Hook = 0;
}
