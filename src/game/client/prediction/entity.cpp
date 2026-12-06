/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "entity.h"

#include <base/mem.h>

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

bool CEntity::GameLayerClipped(vec2 CheckPos)
{
	return round_to_int(CheckPos.x) / 32 < -200 || round_to_int(CheckPos.x) / 32 > Collision()->GetWidth() + 200 ||
	       round_to_int(CheckPos.y) / 32 < -200 || round_to_int(CheckPos.y) / 32 > Collision()->GetHeight() + 200;
}
