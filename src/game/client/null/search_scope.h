#pragma once

class CWorldCore;
class CCollision;

// Only boost simulations opt in. Never infer ownership from a
// profile flag: the same worker may also execute live prediction or Avoid.
class CSearchScope
{
	inline static thread_local const CSearchScope *s_pScope = nullptr;
	const CSearchScope *m_pPrevious;
	const CWorldCore *m_pCore;
	CCollision *m_pCollision;

public:
	CSearchScope(const CWorldCore *pCore, CCollision *pCollision) :
		m_pPrevious(s_pScope), m_pCore(pCore), m_pCollision(pCollision)
	{
		s_pScope = this;
	}
	~CSearchScope() { s_pScope = m_pPrevious; }
	CSearchScope(const CSearchScope &) = delete;
	CSearchScope &operator=(const CSearchScope &) = delete;
	static CCollision *Map(const CWorldCore *pCore)
	{
		return s_pScope && s_pScope->m_pCore == pCore ? s_pScope->m_pCollision : nullptr;
	}
};
