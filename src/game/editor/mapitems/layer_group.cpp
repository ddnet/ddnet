#include "layer_group.h"

#include "layer_tiles.h"

#include <engine/graphics.h>
#include <engine/shared/config.h>

#include <game/editor/editor.h>

#include <algorithm>

CLayerGroup::CLayerGroup(CEditorMap *pMap) :
	CMapObject(pMap)
{
	m_vpLayers.clear();
	m_aName[0] = 0;
	m_Visible = true;
	m_Collapse = false;
	m_GameGroup = false;
	m_OffsetX = 0;
	m_OffsetY = 0;
	m_ParallaxX = 100;
	m_ParallaxY = 100;

	m_UseClipping = 0;
	m_ClipX = 0;
	m_ClipY = 0;
	m_ClipW = 0;
	m_ClipH = 0;
}

void CLayerGroup::OnAttach(CEditorMap *pMap)
{
	CMapObject::OnAttach(pMap);
	for(const auto &pLayer : m_vpLayers)
	{
		pLayer->OnAttach(pMap);
	}
}

void CLayerGroup::Convert(CUIRect *pRect) const
{
	pRect->x += m_OffsetX;
	pRect->y += m_OffsetY;
}

CScreenRect CLayerGroup::Mapping() const
{
	float NormalParallaxZoom = std::clamp((float)std::max(m_ParallaxX, m_ParallaxY), 0.0f, 100.0f);
	float ParallaxZoom = Map()->m_PreviewZoom ? NormalParallaxZoom : 100.0f;

	CScreenRect ScreenRect = Graphics()->MapScreenToWorld(
		Editor()->MapView()->GetWorldOffset().x, Editor()->MapView()->GetWorldOffset().y,
		m_ParallaxX, m_ParallaxY, ParallaxZoom, m_OffsetX, m_OffsetY,
		Graphics()->ScreenAspect(), Editor()->MapView()->GetWorldZoom());

	ScreenRect = ScreenRect.Move(Editor()->MapView()->GetEditorOffset());
	return ScreenRect;
}

void CLayerGroup::MapScreen()
{
	CScreenRect ScreenRect = Mapping();
	Graphics()->MapScreen(ScreenRect);
}

void CLayerGroup::Render(const CEditorMap *pRenderMap)
{
	MapScreen();

	if(m_UseClipping)
	{
		CScreenRect ScreenRect = Map()->m_pGameGroup->Mapping();
		float ScreenWidth = ScreenRect.Width();
		float ScreenHeight = ScreenRect.Height();
		float Left = m_ClipX - ScreenRect.m_TopLeft.x;
		float Top = m_ClipY - ScreenRect.m_TopLeft.y;
		float Right = (m_ClipX + m_ClipW) - ScreenRect.m_TopLeft.x;
		float Bottom = (m_ClipY + m_ClipH) - ScreenRect.m_TopLeft.y;

		int ClipX = (int)std::round(Left * Graphics()->ScreenWidth() / ScreenWidth);
		int ClipY = (int)std::round(Top * Graphics()->ScreenHeight() / ScreenHeight);

		Graphics()->ClipEnable(
			ClipX,
			ClipY,
			(int)std::round(Right * Graphics()->ScreenWidth() / ScreenWidth) - ClipX,
			(int)std::round(Bottom * Graphics()->ScreenHeight() / ScreenHeight) - ClipY);
	}

	for(auto &pLayer : m_vpLayers)
	{
		if(pLayer->m_Visible)
		{
			if(pLayer->m_Type == LAYERTYPE_TILES)
			{
				std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);

				if(g_Config.m_EdShowIngameEntities &&
					(pLayer == Map()->m_pGameLayer || pLayer == Map()->m_pFrontLayer || pLayer == Map()->m_pSwitchLayer))
				{
					Editor()->RenderIngameEntities(*this, *pTiles);
				}

				if(pTiles->m_HasGame || pTiles->m_HasFront || pTiles->m_HasTele || pTiles->m_HasSpeedup || pTiles->m_HasTune || pTiles->m_HasSwitch)
					continue;
			}
			if(pRenderMap->m_ShowDetail || !(pLayer->m_Flags & LAYERFLAG_DETAIL))
				pLayer->Render(pRenderMap);
		}
	}

	for(auto &pLayer : m_vpLayers)
	{
		if(pLayer->m_Visible && pLayer->m_Type == LAYERTYPE_TILES && !pLayer->IsEntitiesLayer())
		{
			std::shared_ptr<CLayerTiles> pTiles = std::static_pointer_cast<CLayerTiles>(pLayer);
			if(pTiles->m_HasGame || pTiles->m_HasFront || pTiles->m_HasTele || pTiles->m_HasSpeedup || pTiles->m_HasTune || pTiles->m_HasSwitch)
			{
				pLayer->Render(pRenderMap);
			}
		}
	}

	if(m_UseClipping)
		Graphics()->ClipDisable();
}

void CLayerGroup::AddLayer(const std::shared_ptr<CLayer> &pLayer)
{
	Map()->OnModify();
	m_vpLayers.push_back(pLayer);
}

void CLayerGroup::DeleteLayer(int Index)
{
	if(Index < 0 || Index >= (int)m_vpLayers.size())
		return;
	m_vpLayers.erase(m_vpLayers.begin() + Index);
	Map()->OnModify();
}

void CLayerGroup::DuplicateLayer(int Index)
{
	if(Index < 0 || Index >= (int)m_vpLayers.size())
		return;

	std::shared_ptr<CLayer> pDup = m_vpLayers[Index]->Duplicate();
	m_vpLayers.insert(m_vpLayers.begin() + Index + 1, pDup);

	Map()->OnModify();
}

void CLayerGroup::GetSize(float *pWidth, float *pHeight) const
{
	*pWidth = 0.0f;
	*pHeight = 0.0f;
	for(const auto &pLayer : m_vpLayers)
	{
		float LayerWidth, LayerHeight;
		pLayer->GetSize(&LayerWidth, &LayerHeight);
		*pWidth = std::max(*pWidth, LayerWidth);
		*pHeight = std::max(*pHeight, LayerHeight);
	}
}

int CLayerGroup::MoveLayer(int IndexFrom, int IndexTo)
{
	if(IndexFrom < 0 || IndexFrom >= (int)m_vpLayers.size())
		return IndexFrom;
	if(IndexTo < 0 || IndexTo >= (int)m_vpLayers.size())
		return IndexFrom;
	if(IndexFrom == IndexTo)
		return IndexFrom;
	Map()->OnModify();
	auto pMovedLayer = m_vpLayers[IndexFrom];
	m_vpLayers.erase(m_vpLayers.begin() + IndexFrom);
	m_vpLayers.insert(m_vpLayers.begin() + IndexTo, pMovedLayer);
	return IndexTo;
}

CLayer *CLayerGroup::FindBrushLayer(const CLayer &Target, size_t PreferredIndex) const
{
	if(m_vpLayers.empty())
		return nullptr;

	const int Flags = Target.m_Type == LAYERTYPE_TILES ? static_cast<const CLayerTiles &>(Target).TilemapFlags() : 0;
	const auto Matches = [&Target, Flags](const auto &pLayer) {
		return pLayer->m_Type == Target.m_Type && (Flags == 0 || static_cast<const CLayerTiles &>(*pLayer).TilemapFlags() == Flags);
	};

	const auto &pPreferredLayer = m_vpLayers[PreferredIndex % m_vpLayers.size()];
	if(Matches(pPreferredLayer))
		return pPreferredLayer.get();
	if(Flags == 0)
		return nullptr;

	const auto It = std::ranges::find_if(m_vpLayers, Matches);
	return It == m_vpLayers.end() ? nullptr : It->get();
}

bool CLayerGroup::IsEmpty() const
{
	return m_vpLayers.empty();
}

void CLayerGroup::Clear()
{
	m_vpLayers.clear();
}

void CLayerGroup::ModifyImageIndex(const FIndexModifyFunction &IndexModifyFunction)
{
	for(auto &pLayer : m_vpLayers)
	{
		pLayer->ModifyImageIndex(IndexModifyFunction);
	}
}

void CLayerGroup::ModifyEnvelopeIndex(const FIndexModifyFunction &IndexModifyFunction)
{
	for(auto &pLayer : m_vpLayers)
	{
		pLayer->ModifyEnvelopeIndex(IndexModifyFunction);
	}
}

void CLayerGroup::ModifySoundIndex(const FIndexModifyFunction &IndexModifyFunction)
{
	for(auto &pLayer : m_vpLayers)
	{
		pLayer->ModifySoundIndex(IndexModifyFunction);
	}
}
