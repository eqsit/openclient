#ifndef GAME_CLIENT_NULL_AUTHORIZED_INPUT_H
#define GAME_CLIENT_NULL_AUTHORIZED_INPUT_H

#include "auth.h"
#include <generated/protocol.h>

#include <array>
#include <cstring>
#include <type_traits>

// A feature can compute a candidate, but publishing it also needs the live
// session data. Invalid authorization preserves the input present on entry,
// including work already done by another component. Never invent bad input.
template<int FeatureId, bool SurvivalModule = false, int AdditionalFeature = 0>
class CNullAuthorizedInput
{
	static_assert(std::is_trivially_copyable_v<CNetObj_PlayerInput>);
	static_assert(sizeof(CNetObj_PlayerInput) == 10 * sizeof(uint32_t));
	CNetObj_PlayerInput *m_pInput;
	const CNullAuth &m_Auth;
	bool m_RequireAdditional;
	bool m_RequireElite;
	std::array<uint32_t, 10> m_Original;
	uint32_t m_Mask;

public:
	NULL_AUTH_INLINE CNullAuthorizedInput(const CNullAuth &Auth, CNetObj_PlayerInput *pInput, bool RequireAdditional = false, bool RequireElite = false) :
		m_pInput(pInput), m_Auth(Auth), m_RequireAdditional(RequireAdditional), m_RequireElite(RequireElite), m_Mask(Auth.InputMask<FeatureId, SurvivalModule, AdditionalFeature>(RequireAdditional, RequireElite))
	{
		std::memcpy(m_Original.data(), pInput, sizeof(*pInput));
	}
	CNullAuthorizedInput(const CNullAuthorizedInput &) = delete;
	CNullAuthorizedInput &operator=(const CNullAuthorizedInput &) = delete;
	NULL_AUTH_INLINE bool Permitted() const { return (m_Mask & m_Auth.InputMask<FeatureId, SurvivalModule, AdditionalFeature>(m_RequireAdditional, m_RequireElite)) != 0; }
	NULL_AUTH_INLINE ~CNullAuthorizedInput()
	{
		std::array<uint32_t, 10> Candidate;
		std::memcpy(Candidate.data(), m_pInput, sizeof(*m_pInput));
		// Authorization must still hold when publishing; entry permission alone
		// cannot survive expiry, revocation or changed session data. A denied
		// entry stays denied even if another session is installed during work.
		const uint32_t Mask = m_Mask & m_Auth.InputMask<FeatureId, SurvivalModule, AdditionalFeature>(m_RequireAdditional, m_RequireElite);
		for(size_t i = 0; i < Candidate.size(); ++i)
			Candidate[i] = m_Original[i] ^ ((m_Original[i] ^ Candidate[i]) & Mask);
		std::memcpy(m_pInput, Candidate.data(), sizeof(*m_pInput));
	}
};

#endif
