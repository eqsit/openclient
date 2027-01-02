#ifndef GAME_CLIENT_KRX_TILE_EDITOR_H
#define GAME_CLIENT_KRX_TILE_EDITOR_H

#include <base/vmath.h>

#include <algorithm>
#include <map>
#include <vector>

namespace OpenKrx::TileEditor
{
	using COutside = std::map<std::pair<int, int>, unsigned char>;
	enum : unsigned char { TUNNEL = 1, FINISH = 2 };
	// 344230: painting one kind removes the other kind at the same tile.
	inline bool Paint(std::vector<unsigned char> &vTiles, int Width, int Height, int X, int Y, unsigned char Kind, COutside *pOutside = nullptr)
	{
		if(Width <= 0 || Height <= 0 || vTiles.size() != (size_t)Width * Height)
			return false;
		if(X < 0 || Y < 0 || X >= Width || Y >= Height)
		{
			if(!pOutside)
				return false;
			if(!Kind)
				return pOutside->erase({X, Y}) != 0;
			auto &Entry = (*pOutside)[{X, Y}];
			const bool Changed = Entry != Kind;
			Entry = Kind;
			return Changed;
		}
		auto &Tile = vTiles[(size_t)Y * Width + X];
		const unsigned char Before = Tile;
		Tile = Kind;
		return Tile != Before;
	}
	inline std::vector<vec2> Goals(const std::vector<unsigned char> &vTiles, int Width, int Height, const COutside *pOutside = nullptr)
	{
		std::vector<vec2> vGoals;
		if(Width <= 0 || Height <= 0 || vTiles.size() != (size_t)Width * Height)
			return vGoals;
		// Original std::map<pair<int,int>> traversal sorts X first, then Y.
		for(int X = 0; X < Width; ++X)
			for(int Y = 0; Y < Height; ++Y)
				if(vTiles[(size_t)Y * Width + X] & FINISH)
					vGoals.emplace_back(X * 32.0f, Y * 32.0f);
		if(pOutside && !pOutside->empty())
		{
			for(const auto &[Cell, Kind] : *pOutside)
				if(Kind & FINISH)
					vGoals.emplace_back(Cell.first * 32.0f, Cell.second * 32.0f);
			std::sort(vGoals.begin(), vGoals.end(), [](vec2 A, vec2 B) { return A.x == B.x ? A.y < B.y : A.x < B.x; });
		}
		return vGoals;
	}
	inline void ClearKind(std::vector<unsigned char> &vTiles, unsigned char Kind, COutside *pOutside = nullptr)
	{
		for(auto &Tile : vTiles)
			Tile &= ~Kind;
		if(pOutside)
			std::erase_if(*pOutside, [Kind](const auto &Entry) { return Entry.second == Kind; });
	}
}
#endif
