#pragma once
#include "Undo.h"
#include "TerrainComponent.h"
#include <map>

// Puts back terrain maps (heights, paint, holes, grass), painted details or the whole terrain data as they were before
// a brush stroke or a terrain operation. Regions are rectangles copied out of the maps, so a stroke over a large
// terrain only keeps what it touched
class UndoTerrain :
    public Undo
{
public:
    enum class Map
    {
        Heights, // Vertices
        Paint,	 // Cells, both splat maps
        Holes,	 // Cells
        Grass,	 // Cells
    };

    UndoTerrain(const GameObject* terrainObject);
    ~UndoTerrain() override;

    void Execute() override;

    // The rectangle of a map as it is now in data, call before changing it
    void Capture(const TerrainData& data, Map map, const TerrainRect& rect);
    // The rectangle out of a copy of the maps taken before the change (strokes keep a copy from their start)
    void CaptureFrom(const TerrainData& snapshot, Map map, const TerrainRect& rect);
    void CaptureDetails(const TerrainData& data);
    // The whole data object (recreated or replaced terrains)
    void CaptureData(std::shared_ptr<TerrainData> data);
    // The object's world matrix (adding or removing segments moves the terrain's corner)
    void CaptureTransform(GameObject* object);

    bool IsEmpty() const { return m_regions.empty() && !m_hasDetails && !m_hasData && !m_hasTransform; }

private:
    struct Region
    {
        Map Map;
        TerrainRect Rect;
        int Resolution = 0;
        std::vector<float> Heights;
        std::vector<uint32_t> Words[2];
        std::vector<uint8_t> Bytes;
    };

    unsigned long long m_objectId;
    std::vector<Region> m_regions;
    bool m_hasDetails = false;
    std::map<std::string, std::vector<Math::Matrix>> m_details;
    bool m_hasData = false;
    std::shared_ptr<TerrainData> m_data;
    bool m_hasTransform = false;
    Math::Matrix m_transform;
};
