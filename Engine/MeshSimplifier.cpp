#include "MeshSimplifier.h"
#include "Mesh.h"
#include "iRender.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <queue>
#include <unordered_map>
#include <vector>

namespace
{
    // Symmetric 4x4 matrix of a sum of planes: xx xy xz xw yy yz yw zz zw ww
    struct Quadric
    {
        double m[10] = {};

        void AddPlane(double a, double b, double c, double d)
        {
            m[0] += a * a; m[1] += a * b; m[2] += a * c; m[3] += a * d;
            m[4] += b * b; m[5] += b * c; m[6] += b * d;
            m[7] += c * c; m[8] += c * d;
            m[9] += d * d;
        }
        void Add(const Quadric& other)
        {
            for (int i = 0; i < 10; i++)
            {
                m[i] += other.m[i];
            }
        }
        // Sum of the squared distances from p to the planes
        double Evaluate(const Math::Vector3& p) const
        {
            const double x = p.x, y = p.y, z = p.z;
            return m[0] * x * x + 2.0 * m[1] * x * y + 2.0 * m[2] * x * z + 2.0 * m[3] * x
                + m[4] * y * y + 2.0 * m[5] * y * z + 2.0 * m[6] * y
                + m[7] * z * z + 2.0 * m[8] * z
                + m[9];
        }
    };

    struct Candidate
    {
        double Cost;
        uint32_t From; // Moves onto To
        uint32_t To;
        uint32_t FromVersion;
        uint32_t ToVersion;
        bool operator>(const Candidate& other) const { return Cost > other.Cost; }
    };

    Math::Vector3 TriangleNormal(const Math::Vector3& a, const Math::Vector3& b, const Math::Vector3& c)
    {
        return (b - a).Cross(c - a);
    }

    // Squared distance from p to the triangle abc (closest point by Voronoi regions, Ericson's Real-Time Collision Detection)
    float PointTriangleDistanceSquared(const Math::Vector3& p, const Math::Vector3& a, const Math::Vector3& b, const Math::Vector3& c)
    {
        const Math::Vector3 ab = b - a, ac = c - a, ap = p - a;
        const float d1 = ab.Dot(ap), d2 = ac.Dot(ap);
        Math::Vector3 closest;
        if (d1 <= 0.0f && d2 <= 0.0f)
        {
            closest = a;
        }
        else
        {
            const Math::Vector3 bp = p - b;
            const float d3 = ab.Dot(bp), d4 = ac.Dot(bp);
            const Math::Vector3 cp = p - c;
            const float d5 = ab.Dot(cp), d6 = ac.Dot(cp);
            const float vc = d1 * d4 - d3 * d2;
            const float vb = d5 * d2 - d1 * d6;
            const float va = d3 * d6 - d5 * d4;
            if (d3 >= 0.0f && d4 <= d3)
            {
                closest = b;
            }
            else if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
            {
                closest = a + ab * (d1 / (d1 - d3));
            }
            else if (d6 >= 0.0f && d5 <= d6)
            {
                closest = c;
            }
            else if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
            {
                closest = a + ac * (d2 / (d2 - d6));
            }
            else if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
            {
                closest = b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
            }
            else
            {
                const float denominator = 1.0f / (va + vb + vc);
                closest = a + ab * (vb * denominator) + ac * (vc * denominator);
            }
        }
        const Math::Vector3 d = p - closest;
        return d.Dot(d);
    }
}

std::shared_ptr<Mesh> MeshSimplifier::Simplify(Mesh& mesh, float targetRatio, float& error)
{
    error = 0.0f;
    const std::vector<Mesh::Vertex>& vertices = mesh.vertexes;
    const std::vector<uint32_t>& sourceIndices = mesh.indices32;
    if (mesh.IsSkinned() || vertices.empty() || sourceIndices.size() < 3 * 16)
    {
        return nullptr;
    }
    const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());

    // Triangles, degenerate ones dropped
    std::vector<uint32_t> triangles;
    triangles.reserve(sourceIndices.size());
    for (size_t i = 0; i + 2 < sourceIndices.size(); i += 3)
    {
        const uint32_t a = sourceIndices[i], b = sourceIndices[i + 1], c = sourceIndices[i + 2];
        if (a >= vertexCount || b >= vertexCount || c >= vertexCount || a == b || b == c || a == c)
        {
            continue;
        }
        triangles.insert(triangles.end(), { a, b, c });
    }
    const uint32_t triangleCount = static_cast<uint32_t>(triangles.size() / 3);
    const uint32_t target = std::max<uint32_t>(static_cast<uint32_t>(triangleCount * std::clamp(targetRatio, 0.0f, 1.0f)), 8);
    if (triangleCount <= target)
    {
        return nullptr;
    }

    // Vertices at the same position (seams) are one point of the surface
    std::vector<uint32_t> group(vertexCount);
    std::vector<uint32_t> groupSize;
    {
        struct Key
        {
            float x, y, z;
            bool operator==(const Key& o) const { return std::memcmp(this, &o, sizeof(Key)) == 0; }
        };
        struct KeyHash
        {
            size_t operator()(const Key& k) const
            {
                uint32_t bits[3];
                std::memcpy(bits, &k, sizeof(bits));
                return (static_cast<size_t>(bits[0]) * 73856093u) ^ (static_cast<size_t>(bits[1]) * 19349663u) ^ (static_cast<size_t>(bits[2]) * 83492791u);
            }
        };
        std::unordered_map<Key, uint32_t, KeyHash> groups;
        groups.reserve(vertexCount);
        for (uint32_t v = 0; v < vertexCount; v++)
        {
            const Key key{ vertices[v].position.x, vertices[v].position.y, vertices[v].position.z };
            auto [it, added] = groups.emplace(key, static_cast<uint32_t>(groupSize.size()));
            if (added)
            {
                groupSize.push_back(0);
            }
            group[v] = it->second;
            groupSize[it->second]++;
        }
    }

    // Plane quadrics per point (unweighted, so the error reads as a distance), and the edges of the welded surface:
    // an edge with one triangle is an open border, more than two is non-manifold
    std::vector<Quadric> quadrics(groupSize.size());
    std::unordered_map<uint64_t, int> edgeUse;
    edgeUse.reserve(triangles.size());
    for (uint32_t t = 0; t < triangleCount; t++)
    {
        const uint32_t* tri = &triangles[t * 3];
        const Math::Vector3& a = vertices[tri[0]].position;
        Math::Vector3 normal = TriangleNormal(a, vertices[tri[1]].position, vertices[tri[2]].position);
        const float length = normal.Length();
        if (length > 0.0f)
        {
            normal = normal / length;
            const double d = -static_cast<double>(normal.Dot(a));
            for (int k = 0; k < 3; k++)
            {
                quadrics[group[tri[k]]].AddPlane(normal.x, normal.y, normal.z, d);
            }
        }
        for (int k = 0; k < 3; k++)
        {
            const uint32_t g0 = group[tri[k]], g1 = group[tri[(k + 1) % 3]];
            edgeUse[(static_cast<uint64_t>(std::min(g0, g1)) << 32) | std::max(g0, g1)]++;
        }
    }
    std::vector<bool> lockedGroup(groupSize.size(), false);
    for (uint32_t g = 0; g < groupSize.size(); g++)
    {
        lockedGroup[g] = groupSize[g] > 1;
    }
    for (const auto& [key, uses] : edgeUse)
    {
        if (uses != 2)
        {
            lockedGroup[static_cast<uint32_t>(key >> 32)] = true;
            lockedGroup[static_cast<uint32_t>(key & 0xFFFFFFFFu)] = true;
        }
    }

    // Per vertex: its quadric (a seam vertex never moves, its own one is enough) and its triangles
    std::vector<Quadric> vertexQuadric(vertexCount);
    std::vector<bool> locked(vertexCount);
    std::vector<std::vector<uint32_t>> vertexTriangles(vertexCount);
    for (uint32_t v = 0; v < vertexCount; v++)
    {
        vertexQuadric[v] = quadrics[group[v]];
        locked[v] = lockedGroup[group[v]];
    }
    for (uint32_t t = 0; t < triangleCount; t++)
    {
        for (int k = 0; k < 3; k++)
        {
            vertexTriangles[triangles[t * 3 + k]].push_back(t);
        }
    }
    std::vector<bool> triangleAlive(triangleCount, true);
    std::vector<bool> removed(vertexCount, false);
    std::vector<uint32_t> version(vertexCount, 0);

    std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> queue;
    const auto push = [&](uint32_t from, uint32_t to)
    {
        if (locked[from] || removed[from] || removed[to])
        {
            return;
        }
        Quadric q = vertexQuadric[from];
        q.Add(vertexQuadric[to]);
        queue.push({ std::max(q.Evaluate(vertices[to].position), 0.0), from, to, version[from], version[to] });
    };
    for (uint32_t t = 0; t < triangleCount; t++)
    {
        for (int k = 0; k < 3; k++)
        {
            const uint32_t a = triangles[t * 3 + k], b = triangles[t * 3 + (k + 1) % 3];
            push(a, b);
            push(b, a);
        }
    }

    const auto neighbours = [&](uint32_t v, std::vector<uint32_t>& out)
    {
        out.clear();
        for (uint32_t t : vertexTriangles[v])
        {
            if (!triangleAlive[t])
            {
                continue;
            }
            for (int k = 0; k < 3; k++)
            {
                const uint32_t n = triangles[t * 3 + k];
                if (n != v && std::find(out.begin(), out.end(), n) == out.end())
                {
                    out.push_back(n);
                }
            }
        }
    };

    uint32_t alive = triangleCount;
    double worstCost = 0.0;
    std::vector<uint32_t> fromNeighbours, toNeighbours;
    while (alive > target && !queue.empty())
    {
        const Candidate c = queue.top();
        queue.pop();
        if (removed[c.From] || removed[c.To] || version[c.From] != c.FromVersion || version[c.To] != c.ToVersion)
        {
            continue;
        }
        // Still an edge, and the link condition: the two ends share only the corners of the triangles on the edge,
        // otherwise the collapse pinches the surface into a non-manifold one
        int shared = 0;
        for (uint32_t t : vertexTriangles[c.From])
        {
            if (triangleAlive[t] && (triangles[t * 3] == c.To || triangles[t * 3 + 1] == c.To || triangles[t * 3 + 2] == c.To))
            {
                shared++;
            }
        }
        if (shared == 0)
        {
            continue;
        }
        neighbours(c.From, fromNeighbours);
        neighbours(c.To, toNeighbours);
        int common = 0;
        for (uint32_t n : fromNeighbours)
        {
            if (std::find(toNeighbours.begin(), toNeighbours.end(), n) != toNeighbours.end())
            {
                common++;
            }
        }
        if (common != shared)
        {
            continue;
        }
        // No triangle may turn over or collapse to a sliver
        bool folds = false;
        for (uint32_t t : vertexTriangles[c.From])
        {
            const uint32_t* tri = &triangles[t * 3];
            if (!triangleAlive[t] || tri[0] == c.To || tri[1] == c.To || tri[2] == c.To)
            {
                continue;
            }
            Math::Vector3 before[3], after[3];
            for (int k = 0; k < 3; k++)
            {
                before[k] = vertices[tri[k]].position;
                after[k] = tri[k] == c.From ? vertices[c.To].position : before[k];
            }
            const Math::Vector3 n0 = TriangleNormal(before[0], before[1], before[2]);
            const Math::Vector3 n1 = TriangleNormal(after[0], after[1], after[2]);
            const float l0 = n0.Length(), l1 = n1.Length();
            if (l1 <= l0 * 1e-3f || n0.Dot(n1) < 0.3f * l0 * l1)
            {
                folds = true;
                break;
            }
        }
        if (folds)
        {
            continue;
        }

        // Collapse: the triangles on the edge go, the others of From move to To
        for (uint32_t t : vertexTriangles[c.From])
        {
            if (!triangleAlive[t])
            {
                continue;
            }
            uint32_t* tri = &triangles[t * 3];
            if (tri[0] == c.To || tri[1] == c.To || tri[2] == c.To)
            {
                triangleAlive[t] = false;
                alive--;
                continue;
            }
            for (int k = 0; k < 3; k++)
            {
                if (tri[k] == c.From)
                {
                    tri[k] = c.To;
                }
            }
            vertexTriangles[c.To].push_back(t);
        }
        removed[c.From] = true;
        vertexQuadric[c.To].Add(vertexQuadric[c.From]);
        worstCost = std::max(worstCost, c.Cost);
        version[c.To]++;
        // Edges around To cost more now
        neighbours(c.To, toNeighbours);
        for (uint32_t n : toNeighbours)
        {
            version[n]++;
        }
        for (uint32_t n : toNeighbours)
        {
            push(n, c.To);
            push(c.To, n);
            // n's other edges were invalidated with its version
            std::vector<uint32_t> around;
            neighbours(n, around);
            for (uint32_t m : around)
            {
                if (m != c.To)
                {
                    push(n, m);
                    push(m, n);
                }
            }
        }
    }

    if (alive > triangleCount - triangleCount / 4)
    {
        return nullptr;
    }

    // Compact: the vertices the remaining triangles use, in their old order
    std::vector<uint32_t> remap(vertexCount, UINT32_MAX);
    auto result = std::make_shared<Mesh>(mesh.GetFilename() + " (simplified)");
    result->indices32.reserve(static_cast<size_t>(alive) * 3);
    for (uint32_t t = 0; t < triangleCount; t++)
    {
        if (!triangleAlive[t])
        {
            continue;
        }
        for (int k = 0; k < 3; k++)
        {
            const uint32_t v = triangles[t * 3 + k];
            if (remap[v] == UINT32_MAX)
            {
                remap[v] = static_cast<uint32_t>(result->vertexes.size());
                result->vertexes.push_back(vertices[v]);
            }
            result->indices32.push_back(remap[v]);
        }
    }
    result->CalculateBoundingBox();
    result->CreateVertexAndIndexBuffer(Render::GetDevice());

    // The error is measured, not taken from the quadrics (their sums over every merged plane read several times too
    // high, and no LOD was ever close enough): the farthest any removed vertex is from the remaining surface. Kept
    // vertices didn't move. Brute force, these meshes have a few thousand triangles and it runs once per mesh
    double worst = 0.0;
    const std::vector<Mesh::Vertex>& kept = result->vertexes;
    const std::vector<uint32_t>& keptIndices = result->indices32;
    for (uint32_t v = 0; v < vertexCount; v++)
    {
        if (!removed[v])
        {
            continue;
        }
        const Math::Vector3& p = vertices[v].position;
        double nearest = DBL_MAX;
        for (size_t i = 0; i + 2 < keptIndices.size() && nearest > worst; i += 3)
        {
            nearest = std::min(nearest, static_cast<double>(PointTriangleDistanceSquared(p, kept[keptIndices[i]].position, kept[keptIndices[i + 1]].position, kept[keptIndices[i + 2]].position)));
        }
        // Only a vertex farther than the worst so far can change it (the loop above stops early otherwise)
        worst = std::max(worst, nearest == DBL_MAX ? 0.0 : nearest);
    }
    (void)worstCost;
    error = static_cast<float>(std::sqrt(worst));
    return result;
}
