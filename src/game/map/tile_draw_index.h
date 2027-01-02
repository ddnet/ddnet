#ifndef GAME_MAP_TILE_DRAW_INDEX_H
#define GAME_MAP_TILE_DRAW_INDEX_H

#include <cstddef>
#include <cstdint>
#include <vector>

struct STileLayerDrawInfo;

// Tiles are uploaded in row-major order, omitting empty cells. Store one
// offset and a coverage mask per 32 cells instead of an offset per cell.
class CTileDrawIndex
{
private:
	class CBlock
	{
	public:
		uint32_t m_FirstTile;
		uint32_t m_Mask;
	};
	std::vector<CBlock> m_vBlocks;

public:
	void Init(size_t CellCount);
	void MarkDraw(size_t Cell);
	void Finish();

	class CRange
	{
	public:
		uint32_t m_FirstIndex;
		uint32_t m_IndexCount;
	};

	// Half-open range of cells within a row, excluding border geometry.
	CRange IndexRange(size_t Begin, size_t End) const;
	void AppendDraws(size_t Width, size_t X0, size_t X1, size_t Y0, size_t Y1, std::vector<STileLayerDrawInfo> &vDraws) const;

private:
	uint32_t CountBefore(size_t Cell) const;
};

#endif
