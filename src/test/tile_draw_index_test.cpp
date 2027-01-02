#include <engine/graphics.h>

#include <game/map/tile_draw_index.h>

#include <gtest/gtest.h>

TEST(TileDrawIndex, VisibleRanges)
{
	CTileDrawIndex Index;
	for(int Width : {1, 31, 32, 33, 63, 64, 65, 255, 256, 257})
	{
		const int Height = 5;
		Index.Init(Width * Height);
		// Empty, full, partial, both borders, then another empty row.
		const auto Draw = [Width](int x, int y) {
			return y == 1 || (y == 2 && x % 3 == 0) || (y == 3 && (x == 0 || x == Width - 1));
		};
		for(int y = 0; y < Height; ++y)
		{
			for(int x = 0; x < Width; ++x)
			{
				if(Draw(x, y))
					Index.MarkDraw(y * Width + x);
			}
		}
		Index.Finish();

		unsigned int FirstIndex = 0;
		for(int y = 0; y < Height; ++y)
		{
			for(int Left = 0; Left <= Width; ++Left)
			{
				unsigned int Count = 0;
				for(int Right = Left; Right <= Width; ++Right)
				{
					const auto Range = Index.IndexRange(y * Width + Left, y * Width + Right);
					ASSERT_EQ(Range.m_FirstIndex, FirstIndex);
					ASSERT_EQ(Range.m_IndexCount, Count);
					if(Right < Width && Draw(Right, y))
						Count += 6;
				}
				if(Left < Width && Draw(Left, y))
					FirstIndex += 6;
			}
		}
	}
}

TEST(TileDrawIndex, VisibleRows)
{
	constexpr size_t Width = 65;
	constexpr size_t Height = 5;
	CTileDrawIndex Index;
	Index.Init(Width * Height);
	std::vector<uint32_t> vPrefix(Width * Height + 1);
	for(size_t i = 0; i < Width * Height; ++i)
	{
		const bool Draw = i / Width != 2 && i % 3 == 0;
		if(Draw)
			Index.MarkDraw(i);
		vPrefix[i + 1] = vPrefix[i] + (Draw ? 6 : 0);
	}
	Index.Finish();
	for(size_t X0 = 0; X0 < Width; ++X0)
	{
		for(size_t X1 = X0 + 1; X1 <= Width; ++X1)
		{
			for(size_t Y0 = 0; Y0 < Height; ++Y0)
			{
				for(size_t Y1 = Y0 + 1; Y1 <= Height; ++Y1)
				{
					std::vector<STileLayerDrawInfo> vDraws;
					Index.AppendDraws(Width, X0, X1, Y0, Y1, vDraws);
					size_t DrawIndex = 0;
					for(size_t y = Y0; y < Y1; ++y)
					{
						const uint32_t First = vPrefix[y * Width + X0];
						const uint32_t Count = vPrefix[y * Width + X1] - First;
						if(Count == 0)
							continue;
						ASSERT_LT(DrawIndex, vDraws.size());
						EXPECT_EQ(vDraws[DrawIndex].m_FirstIndex, First);
						EXPECT_EQ(vDraws[DrawIndex].m_IndexCount, Count);
						EXPECT_EQ(vDraws[DrawIndex].m_Y, (float)y);
						++DrawIndex;
					}
					EXPECT_EQ(DrawIndex, vDraws.size());
				}
			}
		}
	}
}
