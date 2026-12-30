#include "tile_draw_index.h"

#include <engine/graphics.h>

#include <bit>

void CTileDrawIndex::Init(size_t CellCount)
{
	// CountBefore(CellCount) also needs a block at an exact boundary.
	m_vBlocks.assign(CellCount / 32 + 1, {});
}

void CTileDrawIndex::MarkDraw(size_t Cell)
{
	m_vBlocks[Cell / 32].m_Mask |= uint32_t{1} << (Cell % 32);
}

void CTileDrawIndex::Finish()
{
	uint32_t Count = 0;
	for(auto &Block : m_vBlocks)
	{
		Block.m_FirstTile = Count;
		Count += std::popcount(Block.m_Mask);
	}
}

CTileDrawIndex::CRange CTileDrawIndex::IndexRange(size_t Begin, size_t End) const
{
	const uint32_t First = CountBefore(Begin);
	return {First * 6, (CountBefore(End) - First) * 6};
}

uint32_t CTileDrawIndex::CountBefore(size_t Cell) const
{
	const auto &Block = m_vBlocks[Cell / 32];
	if(Block.m_Mask == 0)
		return Block.m_FirstTile;
	const uint32_t Mask = (uint32_t{1} << (Cell % 32)) - 1;
	return Block.m_FirstTile + std::popcount(Block.m_Mask & Mask);
}

void CTileDrawIndex::AppendDraws(size_t Width, size_t X0, size_t X1, size_t Y0, size_t Y1, std::vector<STileLayerDrawInfo> &vDraws) const
{
	for(size_t y = Y0; y < Y1; ++y)
	{
		const size_t Row = y * Width;
		const auto Range = IndexRange(Row + X0, Row + X1);
		if(Range.m_IndexCount > 0)
			vDraws.push_back({Range.m_FirstIndex, Range.m_IndexCount, (float)y});
	}
}
