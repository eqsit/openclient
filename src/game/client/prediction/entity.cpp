/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "entity.h"

#include <base/mem.h>

#include <engine/shared/client_profile.h>

#include <game/collision.h>

#include <array>
#include <cstdlib>

namespace
{
	// Objects may be allocated and destroyed by different prediction workers.
	// Recycle into the deleting thread's own size class after destruction.
	class CEntityMemory
	{
		struct CBlocks
		{
			size_t m_Size = 0;
			size_t m_Count = 0;
			std::array<void *, 256> m_apBlocks;
		};
		std::array<CBlocks, CGameWorld::NUM_ENTTYPES> m_aBins;

	public:
		~CEntityMemory()
		{
			for(auto &Bin : m_aBins)
				while(Bin.m_Count)
					std::free(Bin.m_apBlocks[--Bin.m_Count]);
		}

		void *Take(size_t Size)
		{
			for(auto &Bin : m_aBins)
				if(Bin.m_Size == Size && Bin.m_Count)
					return Bin.m_apBlocks[--Bin.m_Count];
			return nullptr;
		}

		bool Keep(void *pPtr, size_t Size)
		{
			for(auto &Bin : m_aBins)
			{
				if(!Bin.m_Size)
					Bin.m_Size = Size;
				if(Bin.m_Size == Size)
				{
					if(Bin.m_Count == Bin.m_apBlocks.size())
						return false;
					Bin.m_apBlocks[Bin.m_Count++] = pPtr;
					return true;
				}
			}
			return false;
		}
	};

	thread_local bool s_ReuseEntityMemory = false;
	thread_local CEntityMemory s_EntityMemory;
}

CEntity::CScopedMemoryReuse::CScopedMemoryReuse() :
	m_Previous(s_ReuseEntityMemory)
{
#if !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
	s_ReuseEntityMemory = true;
#endif
}

CEntity::CScopedMemoryReuse::~CScopedMemoryReuse()
{
	s_ReuseEntityMemory = m_Previous;
}

void *CEntity::operator new(size_t Size)
{
	void *pMemory = s_ReuseEntityMemory ? s_EntityMemory.Take(Size) : nullptr;
	if(!pMemory)
		pMemory = std::malloc(Size);
	dbg_assert(pMemory, "could not allocate prediction entity");
	mem_zero(pMemory, Size);
	return pMemory;
}

void CEntity::operator delete(void *pPtr, size_t Size) noexcept
{
	if(pPtr && (!s_ReuseEntityMemory || !s_EntityMemory.Keep(pPtr, Size)))
		std::free(pPtr);
}

//////////////////////////////////////////////////
// Entity
//////////////////////////////////////////////////
CEntity::CEntity(CGameWorld *pGameWorld, int ObjType, vec2 Pos, int ProximityRadius)
{
	m_pGameWorld = pGameWorld;

	m_ObjType = ObjType;
	m_Pos = Pos;
	m_ProximityRadius = ProximityRadius;

	m_MarkedForDestroy = false;
	m_Id = -1;

	m_pPrevTypeEntity = nullptr;
	m_pNextTypeEntity = nullptr;
	m_SnapTicks = -1;

	// DDRace
	m_pParent = nullptr;
	m_pChild = nullptr;
	m_DestroyTick = -1;
	m_LastRenderTick = -1;
}

CEntity::~CEntity()
{
	if(GameWorld())
		GameWorld()->RemoveEntity(this);
}

bool CEntity::KrxTileRules() const
{
	// Live prediction belongs to KRX only. NRX shares KRX trials, not its live world.
	const int Profile = m_pGameWorld->m_Core.PredictionProfile();
	return !m_pGameWorld->m_WorldConfig.m_NullPrediction &&
		(Profile == OpenKrx::PROFILE_KRX ||
			(Profile == OpenKrx::PROFILE_NRX && m_pGameWorld->m_WorldConfig.m_KrxPrediction));
}

bool CEntity::KrxNearestAirPos(vec2 Pos, vec2 PrevPos, vec2 *pOutPos)
{
	// Retreat up to 16 pixels, then test the three 28x28 corner fits.
	for(int Step = 0; Step < 16 && Collision()->CheckPoint(Pos); ++Step)
		Pos -= normalize(PrevPos - Pos);
	const vec2 InBlock(round_to_int(Pos.x) % 32, round_to_int(Pos.y) % 32);
	const vec2 Center = vec2(round_to_int(Pos.x), round_to_int(Pos.y)) - InBlock + vec2(16.0f, 16.0f);
	*pOutPos = vec2(Center.x + (InBlock.x < 16.0f ? -2.0f : 1.0f), Pos.y);
	if(!Collision()->TestBox(*pOutPos, CCharacterCore::PhysicalSizeVec2()))
		return true;
	*pOutPos = vec2(Pos.x, Center.y + (InBlock.y < 16.0f ? -2.0f : 1.0f));
	if(!Collision()->TestBox(*pOutPos, CCharacterCore::PhysicalSizeVec2()))
		return true;
	*pOutPos = vec2(Center.x + (InBlock.x < 16.0f ? -2.0f : 1.0f), Center.y + (InBlock.y < 16.0f ? -2.0f : 1.0f));
	return !Collision()->TestBox(*pOutPos, CCharacterCore::PhysicalSizeVec2());
}

bool CEntity::KrxNearestAirPosPlayer(vec2 PlayerPos, vec2 *pOutPos)
{
	// Top-down candidate order is part of the chosen destination.
	for(int Offset = 5; Offset >= -1; --Offset)
	{
		*pOutPos = vec2(PlayerPos.x, PlayerPos.y - Offset);
		if(!Collision()->TestBox(*pOutPos, CCharacterCore::PhysicalSizeVec2()))
			return true;
	}
	return false;
}

bool CEntity::GameLayerClipped(vec2 CheckPos)
{
	return round_to_int(CheckPos.x) / 32 < -200 || round_to_int(CheckPos.x) / 32 > Collision()->GetWidth() + 200 ||
	       round_to_int(CheckPos.y) / 32 < -200 || round_to_int(CheckPos.y) / 32 > Collision()->GetHeight() + 200;
}
