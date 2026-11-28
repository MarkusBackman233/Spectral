#include "ReflectionProbePlacement.h"
#include "ProbeRayScene.h"
#include "RenderManager.h"
#include "DeviceResources.h"
#include "IrradianceVolumeManager.h"
#include "Logger.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <execution>
#include <numeric>
#include <queue>

namespace
{
    // Points in the grid, the cell size grows with the area to keep the number about here
    constexpr float TargetPoints = 60000.0f;
    // Only the space up to this far above a floor counts, where players are and look from. Higher points are the air
    // above roofless rooms or around the level, a probe at head height can't see most of them
    constexpr float MaxFloorDistance = 3.0f;
    // Head height above the floor, where a player's view is
    constexpr float CaptureHeight = 1.7f;
    // Lower spaces are crawlspaces and gaps under floors, no one stands in them
    constexpr float MinHeadroom = 1.6f;
    // Open areas get several probes instead of one stretched over the whole level
    constexpr float MaxHalfSize = 24.0f;
    // A region smaller than this is left to the probes around it (cupboards, the space under stairs, wall tops)
    constexpr float MinRegionVolume = 25.0f;

    const Math::Vector3 Directions[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };

    struct Grid
    {
        Math::Vector3 Min;
        float Cell = 1.0f;
        int Counts[3] = { 0, 0, 0 };

        int Index(int x, int y, int z) const { return x + y * Counts[0] + z * Counts[0] * Counts[1]; }
        Math::Vector3 Position(int index) const
        {
            const int x = index % Counts[0], y = (index / Counts[0]) % Counts[1], z = index / (Counts[0] * Counts[1]);
            return Min + Math::Vector3((x + 0.5f) * Cell, (y + 0.5f) * Cell, (z + 0.5f) * Cell);
        }
        // Grid cells whose points are inside [min, max]
        void Range(const Math::Vector3& min, const Math::Vector3& max, int low[3], int high[3]) const
        {
            for (int axis = 0; axis < 3; axis++)
            {
                const float origin = (&Min.x)[axis];
                low[axis] = std::max(static_cast<int>(std::ceil(((&min.x)[axis] - origin) / Cell - 0.5f)), 0);
                high[axis] = std::min(static_cast<int>(std::floor(((&max.x)[axis] - origin) / Cell - 0.5f)), Counts[axis] - 1);
            }
        }
    };

    // Distance to the first surface in each axis direction, at most to the edge of the area (or MaxHalfSize
    // sideways). hits[d] is false when the ray left the area without hitting anything. backFaces counts the
    // directions whose first surface was seen from behind, aboveIsBack is that for the ray up
    void MeasureBox(const ProbeRayScene& scene, const Math::Vector3& point, const Math::Vector3& areaMin, const Math::Vector3& areaMax,
        float spread, std::array<float, 6>& distances, std::array<bool, 6>& hits, int& backFaces, bool& aboveIsBack)
    {
        backFaces = 0;
        aboveIsBack = false;
        for (int d = 0; d < 6; d++)
        {
            const int axis = d / 2;
            const bool positive = d % 2 == 0;
            float limit = positive ? (&areaMax.x)[axis] - (&point.x)[axis] : (&point.x)[axis] - (&areaMin.x)[axis];
            if (axis != 1)
            {
                limit = std::min(limit, MaxHalfSize);
            }
            limit = std::max(limit, 0.0f);
            // One ray, or the median of five parallel ones so a doorway or a prop doesn't decide the wall
            const int rays = spread > 0.0f ? 5 : 1;
            const Math::Vector3 u = Directions[((axis + 1) % 3) * 2], v = Directions[((axis + 2) % 3) * 2];
            const Math::Vector3 offsets[5] = { {0, 0, 0}, u * spread, u * -spread, v * spread, v * -spread };
            std::array<float, 5> found{};
            int hitCount = 0;
            for (int r = 0; r < rays; r++)
            {
                float t;
                bool backFace;
                if (scene.Trace(point + offsets[r], Directions[d], limit, false, t, backFace))
                {
                    found[r] = t;
                    hitCount++;
                    backFaces += (r == 0 && backFace) ? 1 : 0;
                    aboveIsBack |= r == 0 && d == 2 && backFace;
                }
                else
                {
                    found[r] = limit;
                }
            }
            std::sort(found.begin(), found.begin() + rays);
            distances[d] = found[rays / 2];
            hits[d] = hitCount * 2 > rays;
        }
    }
}

std::vector<ReflectionProbePlacement::PlacedProbe> ReflectionProbePlacement::Place(int maxProbes)
{
    const auto start = std::chrono::steady_clock::now();
    std::vector<PlacedProbe> placed;
    if (maxProbes <= 0)
    {
        return placed;
    }

    ProbeRayScene scene;
    {
        DeviceResources* deviceResources = RenderManager::GetInstance()->GetDeviceResources();
        LockedContext lockedContext = deviceResources->GetLockedDeviceContext();
        scene.Build(deviceResources->GetDevice(), lockedContext.GetContext());
    }
    Math::Vector3 areaMin, areaMax;
    if (!scene.GetBounds(areaMin, areaMax))
    {
        Logger::Warning("Placing reflection probes: there is no static geometry to place them in");
        return placed;
    }
    // The GI volume's box is the area the level designer cares about, all static geometry otherwise
    if (!RenderManager::GetInstance()->GetIrradianceVolumeManager()->GetBox(areaMin, areaMax))
    {
        areaMin -= Math::Vector3(1.0f, 1.0f, 1.0f);
        areaMax += Math::Vector3(1.0f, 4.0f, 1.0f);
    }

    Grid grid;
    grid.Min = areaMin;
    const Math::Vector3 size = areaMax - areaMin;
    grid.Cell = std::clamp(std::cbrt(std::max(size.x * size.y * size.z, 1.0f) / TargetPoints), 0.5f, 4.0f);
    for (int axis = 0; axis < 3; axis++)
    {
        grid.Counts[axis] = std::max(static_cast<int>(std::floor((&size.x)[axis] / grid.Cell)), 1);
    }
    const int pointCount = grid.Counts[0] * grid.Counts[1] * grid.Counts[2];

    // 1, 2: usable points and their boxes
    struct Point
    {
        std::array<float, 6> Distances{};
        bool Usable = false;
    };
    std::vector<Point> points(pointCount);
    std::vector<int> indices(pointCount);
    std::iota(indices.begin(), indices.end(), 0);
    std::for_each(std::execution::par, indices.begin(), indices.end(), [&](int index)
    {
        Point& point = points[index];
        std::array<bool, 6> hits;
        int backFaces;
        bool aboveIsBack;
        MeasureBox(scene, grid.Position(index), areaMin, areaMax, 0.0f, point.Distances, hits, backFaces, aboveIsBack);
        // Two rays starting behind a surface: inside geometry. The underside of a one sided floor above: below the
        // level. And a floor right below with room to stand, not one that is far away or missing
        point.Usable = backFaces < 2 && !aboveIsBack && hits[3] && point.Distances[3] <= MaxFloorDistance &&
            point.Distances[2] + point.Distances[3] >= MinHeadroom;
    });

    const auto boxOf = [&](const Math::Vector3& center, const std::array<float, 6>& d, Math::Vector3& min, Math::Vector3& max)
    {
        min = center - Math::Vector3(d[1], d[3], d[5]);
        max = center + Math::Vector3(d[0], d[2], d[4]);
    };
    std::vector<uint8_t> covered(pointCount, 0);
    const float cellVolume = grid.Cell * grid.Cell * grid.Cell;
    // Usable points no probe covers yet inside a point's box, as a volume
    const auto uncoveredVolume = [&](int index)
    {
        Math::Vector3 min, max;
        boxOf(grid.Position(index), points[index].Distances, min, max);
        int low[3], high[3];
        grid.Range(min, max, low, high);
        int count = 0;
        for (int z = low[2]; z <= high[2]; z++)
        {
            for (int y = low[1]; y <= high[1]; y++)
            {
                for (int x = low[0]; x <= high[0]; x++)
                {
                    const int other = grid.Index(x, y, z);
                    count += points[other].Usable && !covered[other] ? 1 : 0;
                }
            }
        }
        return count * cellVolume;
    };

    // 3: lazy greedy cover. Scores only go down as points get covered, so a recounted candidate that still beats
    // the next one's old score is the best
    using Candidate = std::pair<float, int>;
    std::priority_queue<Candidate> candidates;
    int usableCount = 0;
    for (int index = 0; index < pointCount; index++)
    {
        if (points[index].Usable)
        {
            const std::array<float, 6>& d = points[index].Distances;
            candidates.push({ (d[0] + d[1]) * (d[2] + d[3]) * (d[4] + d[5]), index });
            usableCount++;
        }
    }
    while (!candidates.empty() && static_cast<int>(placed.size()) < maxProbes)
    {
        const int index = candidates.top().second;
        candidates.pop();
        if (covered[index])
        {
            continue;
        }
        const float score = uncoveredVolume(index);
        if (!candidates.empty() && score < candidates.top().first)
        {
            candidates.push({ score, index });
            continue;
        }
        if (score < std::max(MinRegionVolume, cellVolume * 4.0f))
        {
            break;
        }

        // In the middle of the box, where it sees the whole space. Every point of a room has the same box, the one the
        // queue happened to pick can be in a corner, where the capture's near plane cut through the wall and the
        // room reflected the outside. The point itself if the middle is in geometry (a pillar) or out of sight
        Math::Vector3 point = grid.Position(index);
        std::array<float, 6> d = points[index].Distances;
        std::array<float, 6> distances;
        std::array<bool, 6> hits;
        int backFaces;
        bool aboveIsBack;
        {
            Math::Vector3 min, max;
            boxOf(point, d, min, max);
            const Math::Vector3 middle((min.x + max.x) * 0.5f, point.y, (min.z + max.z) * 0.5f);
            MeasureBox(scene, middle, areaMin, areaMax, 0.0f, distances, hits, backFaces, aboveIsBack);
            if (backFaces < 2 && !aboveIsBack && hits[3] && distances[3] <= MaxFloorDistance && !scene.IsSegmentBlocked(point, middle))
            {
                point = middle;
                d = distances;
            }
        }
        // Head height above the floor (at most half way up), then the box again with several rays per side
        const float floor = point.y - d[3];
        const float ceiling = point.y + d[2];
        Math::Vector3 capture(point.x, floor + std::min(CaptureHeight, (ceiling - floor) * 0.5f), point.z);
        MeasureBox(scene, capture, areaMin, areaMax, std::min(0.4f, grid.Cell * 0.5f), distances, hits, backFaces, aboveIsBack);
        // Lifted into geometry (a table, a low roof the single rays missed): the point itself
        if (backFaces >= 2 || aboveIsBack || scene.IsSegmentBlocked(point, capture))
        {
            capture = point;
            MeasureBox(scene, capture, areaMin, areaMax, std::min(0.4f, grid.Cell * 0.5f), distances, hits, backFaces, aboveIsBack);
        }
        Math::Vector3 min, max;
        boxOf(capture, distances, min, max);

        // Covered: the points in its box it sees, and its own point so the loop always gets somewhere
        covered[index] = 1;
        std::vector<int> newlyCovered;
        int low[3], high[3];
        grid.Range(min, max, low, high);
        for (int z = low[2]; z <= high[2]; z++)
        {
            for (int y = low[1]; y <= high[1]; y++)
            {
                for (int x = low[0]; x <= high[0]; x++)
                {
                    const int other = grid.Index(x, y, z);
                    if (points[other].Usable && !covered[other] && !scene.IsSegmentBlocked(capture, grid.Position(other)))
                    {
                        covered[other] = 1;
                        newlyCovered.push_back(other);
                    }
                }
            }
        }
        // The box promised more than the capture point sees (the space is broken up by props): no probe for so
        // little, the points stay covered so the next candidates don't land on the same spot again and again
        const float coveredVolume = newlyCovered.size() * cellVolume;
        if (coveredVolume < std::max(MinRegionVolume, cellVolume * 4.0f))
        {
            continue;
        }

        // Under an open sky there is no ceiling for parallax correction to match, the capture is used like a sky
        const bool outdoor = !hits[2];
        PlacedProbe probe;
        probe.Position = capture;
        probe.Probe.InfluenceShape = ReflectionProbe::Shape::Box;
        probe.Probe.Extents = (max - min) * 0.5f;
        probe.Probe.BoxOffset = (max + min) * 0.5f - capture;
        probe.Probe.Parallax = !outdoor;
        probe.Probe.BlendDistance = outdoor ? 1.0f : 0.2f;
        probe.Probe.AutoPlaced = true;
        placed.push_back(probe);
        Logger::Info("Reflection probe {} at ({:.2f}, {:.2f}, {:.2f}), box ({:.2f}, {:.2f}, {:.2f}) to ({:.2f}, {:.2f}, {:.2f}), covers {:.0f} m3 of {:.0f}{}",
            placed.size(), capture.x, capture.y, capture.z, min.x, min.y, min.z, max.x, max.y, max.z, coveredVolume, score, outdoor ? ", open sky" : "");
    }

    const int coveredCount = static_cast<int>(std::count_if(indices.begin(), indices.end(), [&](int index) { return points[index].Usable && covered[index]; }));
    Logger::Info("Placed {} reflection probes ({:.2f} m grid, {} of {} open points covered), took {:.2f} s", placed.size(), grid.Cell,
        coveredCount, usableCount, std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count());
    if (static_cast<int>(placed.size()) >= maxProbes && !candidates.empty())
    {
        Logger::Warning("Placing reflection probes: ran out of probes ({}), some areas have none", maxProbes);
    }
    return placed;
}
