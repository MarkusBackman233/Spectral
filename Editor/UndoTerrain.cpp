#include "UndoTerrain.h"
#include "GameObject.h"
#include <algorithm>

namespace
{
    template<typename T>
    std::vector<T> CopyRect(const std::vector<T>& source, int width, const TerrainRect& rect)
    {
        std::vector<T> out;
        out.reserve(static_cast<size_t>(rect.X1 - rect.X0) * (rect.Z1 - rect.Z0));
        for (int z = rect.Z0; z < rect.Z1; z++)
        {
            const T* row = &source[static_cast<size_t>(z) * width];
            out.insert(out.end(), row + rect.X0, row + rect.X1);
        }
        return out;
    }

    template<typename T>
    void PasteRect(std::vector<T>& target, int width, const TerrainRect& rect, const std::vector<T>& values)
    {
        const int rowLength = rect.X1 - rect.X0;
        for (int z = rect.Z0; z < rect.Z1; z++)
        {
            std::copy_n(values.begin() + static_cast<size_t>(z - rect.Z0) * rowLength, rowLength, target.begin() + static_cast<size_t>(z) * width + rect.X0);
        }
    }
}

UndoTerrain::UndoTerrain(const GameObject* terrainObject)
    : m_objectId(terrainObject->GetId())
{
}

UndoTerrain::~UndoTerrain()
{
}

void UndoTerrain::Capture(const TerrainData& data, Map map, const TerrainRect& rect)
{
    CaptureFrom(data, map, rect);
}

void UndoTerrain::CaptureFrom(const TerrainData& snapshot, Map map, const TerrainRect& rect)
{
    // A stroke's snapshot only holds the map it changes
    const size_t vertices = static_cast<size_t>(snapshot.VertexCount()) * snapshot.VertexCount();
    const size_t cells = static_cast<size_t>(snapshot.Resolution) * snapshot.Resolution;
    const bool present =
        (map == Map::Heights && snapshot.Heights.size() == vertices) ||
        (map == Map::Paint && snapshot.Splat[0].size() == cells && snapshot.Splat[1].size() == cells) ||
        (map == Map::Holes && snapshot.Holes.size() == cells) ||
        (map == Map::Grass && snapshot.Grass.size() == cells);
    if (snapshot.Resolution <= 0 || !present)
    {
        return;
    }
    Region region;
    region.Map = map;
    region.Resolution = snapshot.Resolution;
    switch (map)
    {
    case Map::Heights:
        region.Rect = rect.Clamped(snapshot.VertexCount(), snapshot.VertexCount());
        if (!region.Rect.IsEmpty())
        {
            region.Heights = CopyRect(snapshot.Heights, snapshot.VertexCount(), region.Rect);
        }
        break;
    case Map::Paint:
        region.Rect = rect.Clamped(snapshot.Resolution, snapshot.Resolution);
        if (!region.Rect.IsEmpty())
        {
            region.Words[0] = CopyRect(snapshot.Splat[0], snapshot.Resolution, region.Rect);
            region.Words[1] = CopyRect(snapshot.Splat[1], snapshot.Resolution, region.Rect);
        }
        break;
    case Map::Holes:
        region.Rect = rect.Clamped(snapshot.Resolution, snapshot.Resolution);
        if (!region.Rect.IsEmpty())
        {
            region.Bytes = CopyRect(snapshot.Holes, snapshot.Resolution, region.Rect);
        }
        break;
    case Map::Grass:
        region.Rect = rect.Clamped(snapshot.Resolution, snapshot.Resolution);
        if (!region.Rect.IsEmpty())
        {
            region.Words[0] = CopyRect(snapshot.Grass, snapshot.Resolution, region.Rect);
        }
        break;
    }
    if (!region.Rect.IsEmpty())
    {
        m_regions.push_back(std::move(region));
    }
}

void UndoTerrain::CaptureDetails(const TerrainData& data)
{
    m_hasDetails = true;
    m_details = data.Details;
}

void UndoTerrain::CaptureData(std::shared_ptr<TerrainData> data)
{
    m_hasData = true;
    m_data = std::move(data);
}

void UndoTerrain::CaptureTransform(GameObject* object)
{
    m_hasTransform = true;
    m_transform = object->GetWorldMatrix();
}

void UndoTerrain::Execute()
{
    GameObject* object = FindGameObject(m_objectId);
    auto terrain = object ? object->GetComponentOfType<TerrainComponent>() : nullptr;
    if (!terrain)
    {
        return;
    }
    if (m_hasTransform)
    {
        object->SetWorldMatrix(m_transform);
    }
    if (m_hasData)
    {
        terrain->SetData(m_data);
        return;
    }
    TerrainData* data = terrain->GetData();
    if (!data || !data->IsValid())
    {
        return;
    }
    // Later regions were captured later, the earliest state wins: put them back in reverse
    for (auto it = m_regions.rbegin(); it != m_regions.rend(); ++it)
    {
        const Region& region = *it;
        if (region.Resolution != data->Resolution)
        {
            continue;
        }
        switch (region.Map)
        {
        case Map::Heights:
            PasteRect(data->Heights, data->VertexCount(), region.Rect, region.Heights);
            data->HeightsChanged(region.Rect);
            data->PhysicsChanged(region.Rect);
            break;
        case Map::Paint:
            PasteRect(data->Splat[0], data->Resolution, region.Rect, region.Words[0]);
            PasteRect(data->Splat[1], data->Resolution, region.Rect, region.Words[1]);
            data->PaintChanged(region.Rect);
            break;
        case Map::Holes:
            PasteRect(data->Holes, data->Resolution, region.Rect, region.Bytes);
            data->HolesChanged(region.Rect);
            // Holes are in the collision, which is per vertex rectangle
            data->PhysicsChanged({ region.Rect.X0, region.Rect.Z0, region.Rect.X1 + 1, region.Rect.Z1 + 1 });
            break;
        case Map::Grass:
            PasteRect(data->Grass, data->Resolution, region.Rect, region.Words[0]);
            data->GrassChanged(region.Rect);
            break;
        }
    }
    if (m_hasDetails)
    {
        data->Details = m_details;
        data->DetailsChanged();
    }
}
