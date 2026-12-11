// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorse (aliumutidiz)
// Part of the Null Client Avoid / God Mode / Never Die / Hands-Off survival engine.
// See LICENSE_GPLv3.txt and LICENSE_NULL.txt in the repository root for license terms.

#ifndef GAME_CLIENT_NULL_LEGIT_AVOID_H
#define GAME_CLIENT_NULL_LEGIT_AVOID_H
#include "sim.h"
class CNullLegitAvoid
{
	friend struct CNullLegitAvoidTestAccess;
public:
	static constexpr int HORIZON = 16;
	struct SDecision { int m_Direction = 0; bool m_CutHook = false; bool m_ChangeDirection = false; };
	static SDecision Decide(CNullSim &Sim, const CNetObj_PlayerInput &Held, bool ProtectHook);
	void Think(CGameClient *pClient, int ClientId, const CNetObj_PlayerInput &Held, bool ProtectHook);
	void Apply(CNetObj_PlayerInput *pInput) const;
	void Reset() { m_Decision = {}; m_Ready = false; }
private:
	CNullSim m_Sim;
	SDecision m_Decision;
	int m_HeldDirection = 0, m_HeldJump = 0, m_HeldHook = 0;
	bool m_Ready = false;
};
#endif
