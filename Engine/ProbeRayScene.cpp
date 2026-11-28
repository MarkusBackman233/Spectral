#include "ProbeRayScene.h"
#include "Mesh.h"
#include "Model.h"
#include "ObjectManager.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "BrushComponent.h"
#include "PhysXManager.h"
#include "DefaultMaterial.h"
#include "Texture.h"
#include "TerrainComponent.h"
#include "Vector4.h"
#include "iRender.h"
#include "Logger.h"
#include "ProfilerManager.h"
#include <unordered_map>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace
{
    constexpr int Bins = 12;
    constexpr uint32_t MaxLeafSize = 4;
    // Meters between the terrain heights the rays see, plenty for occlusion and bounced light
    constexpr float TerrainStep = 2.0f;

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CreateStructuredBuffer(ID3D11Device* device, const void* data, UINT stride, UINT count)
    {
        D3D11_BUFFER_DESC bufferDesc{};
        bufferDesc.Usage = D3D11_USAGE_IMMUTABLE;
        bufferDesc.ByteWidth = stride * count;
        bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bufferDesc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA bufferData{};
        bufferData.pSysMem = data;
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        ThrowIfFailed(device->CreateBuffer(&bufferDesc, &bufferData, &buffer));
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        ThrowIfFailed(device->CreateShaderResourceView(buffer.Get(), nullptr, &srv));
        return srv;
    }

    // Row vectors: world = local * matrix
    Math::Vector3 TransformPoint(const Math::Vector3& p, const Math::Matrix& m)
    {
        return Math::Vector3(
            p.x * m.data[0][0] + p.y * m.data[1][0] + p.z * m.data[2][0] + m.data[3][0],
            p.x * m.data[0][1] + p.y * m.data[1][1] + p.z * m.data[2][1] + m.data[3][1],
            p.x * m.data[0][2] + p.y * m.data[1][2] + p.z * m.data[2][2] + m.data[3][2]);
    }

    float SrgbToLinear(float value)
    {
        return std::pow(std::clamp(value, 0.0f, 1.0f), 2.2f);
    }

    // Mean linear color of a texture and the share of it that passes the G-buffer's alpha test (alpha >= 0.1), from a
    // small mip. Formats other than 8 bit RGBA count as white and solid
    Math::Vector4 AverageTexture(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* texture, float alphaScale)
    {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if (!bgra && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
        {
            return Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
        }
        UINT mip = 0;
        while (mip + 1 < desc.MipLevels && std::max(desc.Width >> mip, desc.Height >> mip) > 32)
        {
            mip++;
        }
        D3D11_TEXTURE2D_DESC stagingDesc{};
        stagingDesc.Width = std::max(desc.Width >> mip, 1u);
        stagingDesc.Height = std::max(desc.Height >> mip, 1u);
        stagingDesc.MipLevels = 1;
        stagingDesc.ArraySize = 1;
        stagingDesc.Format = desc.Format;
        stagingDesc.SampleDesc.Count = 1;
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&stagingDesc, nullptr, staging.GetAddressOf())))
        {
            return Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
        }
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, D3D11CalcSubresource(mip, 0, desc.MipLevels), nullptr);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        {
            return Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
        }
        double sum[3] = { 0.0, 0.0, 0.0 };
        double covered = 0.0;
        for (UINT y = 0; y < stagingDesc.Height; y++)
        {
            const uint8_t* row = static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * y;
            for (UINT x = 0; x < stagingDesc.Width; x++)
            {
                const uint8_t* texel = row + x * 4;
                const float r = (bgra ? texel[2] : texel[0]) / 255.0f;
                const float b = (bgra ? texel[0] : texel[2]) / 255.0f;
                sum[0] += SrgbToLinear(r);
                sum[1] += SrgbToLinear(texel[1] / 255.0f);
                sum[2] += SrgbToLinear(b);
                covered += texel[3] / 255.0f * alphaScale >= 0.1f ? 1.0 : 0.0;
            }
        }
        context->Unmap(staging.Get(), 0);
        const double count = static_cast<double>(stagingDesc.Width) * stagingDesc.Height;
        return Math::Vector4(static_cast<float>(sum[0] / count), static_cast<float>(sum[1] / count), static_cast<float>(sum[2] / count), static_cast<float>(covered / count));
    }

    // Plain floats and no function calls: the build goes over every triangle a few dozen times, and a Debug build
    // (with ASan) calls every Vector3 operator and std::min
    struct Bounds
    {
        float Min[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
        float Max[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
        void Grow(const float* p)
        {
            Min[0] = p[0] < Min[0] ? p[0] : Min[0]; Max[0] = p[0] > Max[0] ? p[0] : Max[0];
            Min[1] = p[1] < Min[1] ? p[1] : Min[1]; Max[1] = p[1] > Max[1] ? p[1] : Max[1];
            Min[2] = p[2] < Min[2] ? p[2] : Min[2]; Max[2] = p[2] > Max[2] ? p[2] : Max[2];
        }
        void Grow(const Bounds& other)
        {
            Min[0] = other.Min[0] < Min[0] ? other.Min[0] : Min[0]; Max[0] = other.Max[0] > Max[0] ? other.Max[0] : Max[0];
            Min[1] = other.Min[1] < Min[1] ? other.Min[1] : Min[1]; Max[1] = other.Max[1] > Max[1] ? other.Max[1] : Max[1];
            Min[2] = other.Min[2] < Min[2] ? other.Min[2] : Min[2]; Max[2] = other.Max[2] > Max[2] ? other.Max[2] : Max[2];
        }
        float Area() const
        {
            if (Min[0] > Max[0])
            {
                return 0.0f;
            }
            const float x = Max[0] - Min[0], y = Max[1] - Min[1], z = Max[2] - Min[2];
            return x * y + y * z + z * x;
        }
    };

    // Binned SAH over boxes (triangles or instances). order gets the boxes in leaf order. Without boxes the root is an
    // inverted box no ray enters
    std::vector<ProbeRayScene::Node> BuildBvh(const std::vector<Bounds>& boxValues, std::vector<uint32_t>& orderValues)
    {
        using Node = ProbeRayScene::Node;
        const size_t count = boxValues.size();
        std::vector<float> centroidValues(count * 3);
        orderValues.resize(count);
        // Raw pointers in the loops below, checked vector access is slow in Debug
        const Bounds* boxes = boxValues.data();
        float* centroids = centroidValues.data();
        uint32_t* order = orderValues.data();
        Bounds sceneBounds;
        for (size_t i = 0; i < count; i++)
        {
            for (int axis = 0; axis < 3; axis++)
            {
                centroids[i * 3 + axis] = (boxes[i].Min[axis] + boxes[i].Max[axis]) * 0.5f;
            }
            order[i] = static_cast<uint32_t>(i);
            sceneBounds.Grow(boxes[i]);
        }

        std::vector<Node> nodes;
        nodes.reserve(count * 2 + 1);
        const auto setBounds = [](Node& node, const Bounds& bounds)
        {
            for (int axis = 0; axis < 3; axis++)
            {
                node.Min[axis] = bounds.Min[axis];
                node.Max[axis] = bounds.Max[axis];
            }
        };
        Node root{};
        if (count == 0)
        {
            for (int axis = 0; axis < 3; axis++)
            {
                root.Min[axis] = 1e30f;
                root.Max[axis] = -1e30f;
            }
            nodes.push_back(root);
            return nodes;
        }
        setBounds(root, sceneBounds);
        nodes.push_back(root);

        struct Task
        {
            uint32_t Node;
            uint32_t Start;
            uint32_t Count;
            Bounds NodeBounds;
        };
        std::vector<Task> tasks = { Task{ 0, 0, static_cast<uint32_t>(count), sceneBounds } };
        while (!tasks.empty())
        {
            const Task task = tasks.back();
            tasks.pop_back();
            const uint32_t end = task.Start + task.Count;
            nodes[task.Node].LeftOrFirst = task.Start;
            nodes[task.Node].Count = task.Count;
            if (task.Count <= MaxLeafSize)
            {
                continue;
            }

            Bounds centroidBounds;
            for (uint32_t i = task.Start; i < end; i++)
            {
                centroidBounds.Grow(centroids + order[i] * 3);
            }

            // Binned SAH over all three axes
            int bestAxis = -1;
            int bestSplit = 0;
            const float nodeArea = task.NodeBounds.Area();
            float bestCost = nodeArea * task.Count;
            for (int axis = 0; axis < 3; axis++)
            {
                const float axisMin = centroidBounds.Min[axis];
                const float extent = centroidBounds.Max[axis] - axisMin;
                if (extent <= 1e-6f)
                {
                    continue;
                }
                Bounds binBounds[Bins];
                uint32_t binCounts[Bins] = {};
                const float scale = Bins / extent;
                for (uint32_t i = task.Start; i < end; i++)
                {
                    const uint32_t box = order[i];
                    int bin = static_cast<int>((centroids[box * 3 + axis] - axisMin) * scale);
                    bin = bin < Bins - 1 ? bin : Bins - 1;
                    binBounds[bin].Grow(boxes[box]);
                    binCounts[bin]++;
                }
                // Areas and counts left of each split, then right of it while sweeping back
                float leftAreas[Bins - 1];
                uint32_t leftCounts[Bins - 1];
                Bounds left;
                uint32_t leftCount = 0;
                for (int split = 0; split < Bins - 1; split++)
                {
                    left.Grow(binBounds[split]);
                    leftCount += binCounts[split];
                    leftAreas[split] = left.Area();
                    leftCounts[split] = leftCount;
                }
                Bounds right;
                uint32_t rightCount = 0;
                for (int split = Bins - 2; split >= 0; split--)
                {
                    right.Grow(binBounds[split + 1]);
                    rightCount += binCounts[split + 1];
                    if (leftCounts[split] == 0 || rightCount == 0)
                    {
                        continue;
                    }
                    // One box test per side costs about as much as a triangle
                    const float cost = nodeArea + leftAreas[split] * leftCounts[split] + right.Area() * rightCount;
                    if (cost < bestCost)
                    {
                        bestCost = cost;
                        bestAxis = axis;
                        bestSplit = split;
                    }
                }
            }

            uint32_t middle = task.Start;
            if (bestAxis >= 0)
            {
                const float axisMin = centroidBounds.Min[bestAxis];
                const float scale = Bins / (centroidBounds.Max[bestAxis] - axisMin);
                // Boxes of the bins up to bestSplit to the front
                for (uint32_t i = task.Start; i < end; i++)
                {
                    const int bin = static_cast<int>((centroids[order[i] * 3 + bestAxis] - axisMin) * scale);
                    if ((bin < Bins - 1 ? bin : Bins - 1) <= bestSplit)
                    {
                        const uint32_t swap = order[i];
                        order[i] = order[middle];
                        order[middle] = swap;
                        middle++;
                    }
                }
            }
            else if (task.Count > 16)
            {
                // Splitting doesn't pay off by SAH (or every centroid is in one spot), but a huge leaf is slower still
                middle = task.Start + task.Count / 2;
            }
            else
            {
                continue;
            }
            if (middle == task.Start || middle == end)
            {
                continue;
            }

            const uint32_t leftIndex = static_cast<uint32_t>(nodes.size());
            Bounds leftBounds, rightBounds;
            for (uint32_t i = task.Start; i < middle; i++)
            {
                leftBounds.Grow(boxes[order[i]]);
            }
            for (uint32_t i = middle; i < end; i++)
            {
                rightBounds.Grow(boxes[order[i]]);
            }
            Node leftNode{}, rightNode{};
            setBounds(leftNode, leftBounds);
            setBounds(rightNode, rightBounds);
            nodes[task.Node].LeftOrFirst = leftIndex;
            nodes[task.Node].Count = 0;
            nodes.push_back(leftNode);
            nodes.push_back(rightNode);
            tasks.push_back(Task{ leftIndex, task.Start, middle - task.Start, leftBounds });
            tasks.push_back(Task{ leftIndex + 1, middle, end - middle, rightBounds });
        }
        return nodes;
    }

    // Triangles (local space) into a BVH, in its leaf order. orientation picks each triangle's front side
    void BuildMeshBvh(std::vector<ProbeRayScene::Triangle>& triangles, ProbeRayScene::MeshBvh& bvh)
    {
        std::vector<Bounds> boxes(triangles.size());
        for (size_t i = 0; i < triangles.size(); i++)
        {
            const ProbeRayScene::Triangle& triangle = triangles[i];
            const float b[3] = { triangle.Vertex[0] + triangle.Edge1[0], triangle.Vertex[1] + triangle.Edge1[1], triangle.Vertex[2] + triangle.Edge1[2] };
            const float c[3] = { triangle.Vertex[0] + triangle.Edge2[0], triangle.Vertex[1] + triangle.Edge2[1], triangle.Vertex[2] + triangle.Edge2[2] };
            boxes[i].Grow(triangle.Vertex);
            boxes[i].Grow(b);
            boxes[i].Grow(c);
        }
        std::vector<uint32_t> order;
        bvh.Nodes = BuildBvh(boxes, order);
        bvh.Triangles.resize(triangles.size());
        for (size_t i = 0; i < triangles.size(); i++)
        {
            bvh.Triangles[i] = triangles[order[i]];
        }
    }

    // The normal is flipped to agree with orientation, false for degenerate triangles
    bool MakeTriangle(const Math::Vector3& a, const Math::Vector3& b, const Math::Vector3& c, const Math::Vector3& orientation, ProbeRayScene::Triangle& triangle)
    {
        const Math::Vector3 e1 = b - a;
        const Math::Vector3 e2 = c - a;
        Math::Vector3 normal = e1.Cross(e2);
        const float length = normal.Length();
        if (!(length > 1e-10f))
        {
            return false;
        }
        normal = normal * ((normal.Dot(orientation) < 0.0f ? -1.0f : 1.0f) / length);
        triangle = ProbeRayScene::Triangle{};
        triangle.Vertex[0] = a.x; triangle.Vertex[1] = a.y; triangle.Vertex[2] = a.z;
        triangle.Edge1[0] = e1.x; triangle.Edge1[1] = e1.y; triangle.Edge1[2] = e1.z;
        triangle.Edge2[0] = e2.x; triangle.Edge2[1] = e2.y; triangle.Edge2[2] = e2.z;
        triangle.Normal[0] = normal.x; triangle.Normal[1] = normal.y; triangle.Normal[2] = normal.z;
        return true;
    }
}

void ProbeRayScene::Release()
{
    m_topNodeSRV.Reset();
    m_instanceSRV.Reset();
    m_nodeSRV.Reset();
    m_triangleSRV.Reset();
    m_materialSRV.Reset();
    m_topNodes.clear();
    m_instances.clear();
    m_localToWorld.clear();
    m_nodes.clear();
    m_triangles.clear();
    m_coverage.clear();
    m_built = false;
}

bool ProbeRayScene::IsSegmentBlocked(const Math::Vector3& from, const Math::Vector3& to) const
{
    float t;
    bool backFace;
    return Trace(from, to - from, 1.0f, true, t, backFace);
}

bool ProbeRayScene::Trace(const Math::Vector3& origin, const Math::Vector3& direction, float maxT, bool anyHit, float& hitT, bool& backFace) const
{
    hitT = maxT;
    backFace = false;
    if (m_instances.empty() || m_topNodes.empty())
    {
        return false;
    }
    // The same traversal as IrradianceTrace_CS. Raw pointers, checked vector access is slow in Debug
    const Node* topNodes = m_topNodes.data();
    const Instance* instances = m_instances.data();
    const Node* meshNodes = m_nodes.data();
    const Triangle* triangles = m_triangles.data();
    const float worldOrigin[3] = { origin.x, origin.y, origin.z };
    const float worldDirection[3] = { direction.x, direction.y, direction.z };
    bool hit = false;

    // Slab test against the closest hit so far
    const auto hitBox = [&](const float* rayOrigin, const float* inverse, const Node& node)
    {
        float entry = 0.0f, exit = hitT;
        for (int axis = 0; axis < 3; axis++)
        {
            float t0 = (node.Min[axis] - rayOrigin[axis]) * inverse[axis];
            float t1 = (node.Max[axis] - rayOrigin[axis]) * inverse[axis];
            if (t0 > t1)
            {
                std::swap(t0, t1);
            }
            entry = std::max(entry, t0);
            exit = std::min(exit, t1);
        }
        return entry <= exit;
    };
    const auto inverseOf = [](const float* d, float* inverse)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            inverse[axis] = 1.0f / (std::abs(d[axis]) > 1e-7f ? d[axis] : 1e-7f);
        }
    };
    const auto cross = [](const float* a, const float* b, float* result)
    {
        result[0] = a[1] * b[2] - a[2] * b[1];
        result[1] = a[2] * b[0] - a[0] * b[2];
        result[2] = a[0] * b[1] - a[1] * b[0];
    };
    const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };

    // In the instance's local space the direction isn't normalized, t stays the same along the ray. The front side
    // test works there too: normals go through the inverse transpose, which keeps the sign of dot(normal, direction)
    const auto traceInstance = [&](const Instance& instance)
    {
        if (instance.Material < m_coverage.size() && m_coverage[instance.Material] < 0.999f)
        {
            return;
        }
        float localOrigin[3], localDirection[3], inverse[3];
        for (int row = 0; row < 3; row++)
        {
            const float* r = instance.WorldToLocal[row];
            localOrigin[row] = r[0] * worldOrigin[0] + r[1] * worldOrigin[1] + r[2] * worldOrigin[2] + r[3];
            localDirection[row] = r[0] * worldDirection[0] + r[1] * worldDirection[1] + r[2] * worldDirection[2];
        }
        inverseOf(localDirection, inverse);
        if (!hitBox(localOrigin, inverse, meshNodes[instance.NodeOffset]))
        {
            return;
        }
        uint32_t stack[64];
        int stackSize = 0;
        uint32_t node = 0;
        for (;;)
        {
            const Node& current = meshNodes[instance.NodeOffset + node];
            if (current.Count > 0)
            {
                for (uint32_t i = 0; i < current.Count; i++)
                {
                    const Triangle& tri = triangles[instance.TriangleOffset + current.LeftOrFirst + i];
                    // Möller-Trumbore, both sides
                    float p[3], s[3], q[3];
                    cross(localDirection, tri.Edge2, p);
                    const float determinant = dot(tri.Edge1, p);
                    if (std::abs(determinant) < 1e-9f)
                    {
                        continue;
                    }
                    const float inverseDeterminant = 1.0f / determinant;
                    s[0] = localOrigin[0] - tri.Vertex[0];
                    s[1] = localOrigin[1] - tri.Vertex[1];
                    s[2] = localOrigin[2] - tri.Vertex[2];
                    const float u = dot(s, p) * inverseDeterminant;
                    cross(s, tri.Edge1, q);
                    const float v = dot(localDirection, q) * inverseDeterminant;
                    const float t = dot(tri.Edge2, q) * inverseDeterminant;
                    if (u >= 0.0f && v >= 0.0f && u + v <= 1.0f && t > 0.0f && t < hitT)
                    {
                        hitT = t;
                        backFace = dot(tri.Normal, localDirection) > 0.0f;
                        hit = true;
                        if (anyHit)
                        {
                            return;
                        }
                    }
                }
            }
            else
            {
                const uint32_t left = current.LeftOrFirst;
                const bool hitLeft = hitBox(localOrigin, inverse, meshNodes[instance.NodeOffset + left]);
                const bool hitRight = hitBox(localOrigin, inverse, meshNodes[instance.NodeOffset + left + 1]);
                if (hitLeft && hitRight && stackSize < 64)
                {
                    stack[stackSize++] = left + 1;
                }
                if (hitLeft || hitRight)
                {
                    node = hitLeft ? left : left + 1;
                    continue;
                }
            }
            if (stackSize == 0)
            {
                return;
            }
            node = stack[--stackSize];
        }
    };

    float inverse[3];
    inverseOf(worldDirection, inverse);
    if (!hitBox(worldOrigin, inverse, topNodes[0]))
    {
        return false;
    }
    uint32_t stack[64];
    int stackSize = 0;
    uint32_t node = 0;
    for (;;)
    {
        const Node& current = topNodes[node];
        if (current.Count > 0)
        {
            for (uint32_t i = 0; i < current.Count; i++)
            {
                traceInstance(instances[current.LeftOrFirst + i]);
                if (anyHit && hit)
                {
                    return true;
                }
            }
        }
        else
        {
            const uint32_t left = current.LeftOrFirst;
            const bool hitLeft = hitBox(worldOrigin, inverse, topNodes[left]);
            const bool hitRight = hitBox(worldOrigin, inverse, topNodes[left + 1]);
            if (hitLeft && hitRight && stackSize < 64)
            {
                stack[stackSize++] = left + 1;
            }
            if (hitLeft || hitRight)
            {
                node = hitLeft ? left : left + 1;
                continue;
            }
        }
        if (stackSize == 0)
        {
            return hit;
        }
        node = stack[--stackSize];
    }
}

bool ProbeRayScene::GetBounds(Math::Vector3& min, Math::Vector3& max) const
{
    if (m_instances.empty() || m_topNodes.empty())
    {
        return false;
    }
    min = Math::Vector3(m_topNodes[0].Min[0], m_topNodes[0].Min[1], m_topNodes[0].Min[2]);
    max = Math::Vector3(m_topNodes[0].Max[0], m_topNodes[0].Max[1], m_topNodes[0].Max[2]);
    return true;
}

bool ProbeRayScene::OverlapsBox(const Math::Vector3& boxMin, const Math::Vector3& boxMax) const
{
    if (m_instances.empty() || m_topNodes.empty() || m_localToWorld.size() != m_instances.size())
    {
        return false;
    }
    const float queryMin[3] = { boxMin.x, boxMin.y, boxMin.z };
    const float queryMax[3] = { boxMax.x, boxMax.y, boxMax.z };
    const float center[3] = { (boxMin.x + boxMax.x) * 0.5f, (boxMin.y + boxMax.y) * 0.5f, (boxMin.z + boxMax.z) * 0.5f };
    const float half[3] = { (boxMax.x - boxMin.x) * 0.5f, (boxMax.y - boxMin.y) * 0.5f, (boxMax.z - boxMin.z) * 0.5f };
    const auto overlaps = [](const Node& node, const float* min, const float* max)
    {
        return node.Min[0] <= max[0] && node.Max[0] >= min[0] && node.Min[1] <= max[1] && node.Max[1] >= min[1] &&
            node.Min[2] <= max[2] && node.Max[2] >= min[2];
    };
    // Separating axis test of a triangle against the box (Akenine-Möller): the box's axes, the triangle's normal and
    // the nine cross products of their edges
    const auto triangleOverlaps = [&](const float* a, const float* b, const float* c)
    {
        float v[3][3];
        for (int axis = 0; axis < 3; axis++)
        {
            v[0][axis] = a[axis] - center[axis];
            v[1][axis] = b[axis] - center[axis];
            v[2][axis] = c[axis] - center[axis];
            const float low = std::min(v[0][axis], std::min(v[1][axis], v[2][axis]));
            const float high = std::max(v[0][axis], std::max(v[1][axis], v[2][axis]));
            if (low > half[axis] || high < -half[axis])
            {
                return false;
            }
        }
        float edges[3][3];
        for (int axis = 0; axis < 3; axis++)
        {
            edges[0][axis] = v[1][axis] - v[0][axis];
            edges[1][axis] = v[2][axis] - v[1][axis];
            edges[2][axis] = v[0][axis] - v[2][axis];
        }
        const auto separates = [&](const float* direction)
        {
            const float p0 = direction[0] * v[0][0] + direction[1] * v[0][1] + direction[2] * v[0][2];
            const float p1 = direction[0] * v[1][0] + direction[1] * v[1][1] + direction[2] * v[1][2];
            const float p2 = direction[0] * v[2][0] + direction[1] * v[2][1] + direction[2] * v[2][2];
            const float radius = half[0] * std::abs(direction[0]) + half[1] * std::abs(direction[1]) + half[2] * std::abs(direction[2]);
            return std::min(p0, std::min(p1, p2)) > radius || std::max(p0, std::max(p1, p2)) < -radius;
        };
        const float normal[3] = {
            edges[0][1] * edges[1][2] - edges[0][2] * edges[1][1],
            edges[0][2] * edges[1][0] - edges[0][0] * edges[1][2],
            edges[0][0] * edges[1][1] - edges[0][1] * edges[1][0] };
        if (separates(normal))
        {
            return false;
        }
        for (int edge = 0; edge < 3; edge++)
        {
            const float* e = edges[edge];
            const float axes[3][3] = { { 0.0f, -e[2], e[1] }, { e[2], 0.0f, -e[0] }, { -e[1], e[0], 0.0f } };
            for (int axis = 0; axis < 3; axis++)
            {
                if (separates(axes[axis]))
                {
                    return false;
                }
            }
        }
        return true;
    };

    const auto instanceOverlaps = [&](uint32_t index)
    {
        const Instance& instance = m_instances[index];
        const float* toWorld = m_localToWorld[index].data();
        // The query box in the mesh's local space, as a box around its corners
        float localMin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
        float localMax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
        for (int corner = 0; corner < 8; corner++)
        {
            const float world[3] = { corner & 1 ? queryMax[0] : queryMin[0], corner & 2 ? queryMax[1] : queryMin[1], corner & 4 ? queryMax[2] : queryMin[2] };
            for (int row = 0; row < 3; row++)
            {
                const float* r = instance.WorldToLocal[row];
                const float local = r[0] * world[0] + r[1] * world[1] + r[2] * world[2] + r[3];
                localMin[row] = std::min(localMin[row], local);
                localMax[row] = std::max(localMax[row], local);
            }
        }
        const auto toWorldPoint = [&](const float* local, float* world)
        {
            for (int row = 0; row < 3; row++)
            {
                world[row] = toWorld[row * 4] * local[0] + toWorld[row * 4 + 1] * local[1] + toWorld[row * 4 + 2] * local[2] + toWorld[row * 4 + 3];
            }
        };
        if (!overlaps(m_nodes[instance.NodeOffset], localMin, localMax))
        {
            return false;
        }
        uint32_t stack[64];
        int stackSize = 0;
        uint32_t node = 0;
        for (;;)
        {
            const Node& current = m_nodes[instance.NodeOffset + node];
            if (current.Count > 0)
            {
                for (uint32_t i = 0; i < current.Count; i++)
                {
                    const Triangle& tri = m_triangles[instance.TriangleOffset + current.LeftOrFirst + i];
                    const float b[3] = { tri.Vertex[0] + tri.Edge1[0], tri.Vertex[1] + tri.Edge1[1], tri.Vertex[2] + tri.Edge1[2] };
                    const float c[3] = { tri.Vertex[0] + tri.Edge2[0], tri.Vertex[1] + tri.Edge2[1], tri.Vertex[2] + tri.Edge2[2] };
                    float wa[3], wb[3], wc[3];
                    toWorldPoint(tri.Vertex, wa);
                    toWorldPoint(b, wb);
                    toWorldPoint(c, wc);
                    if (triangleOverlaps(wa, wb, wc))
                    {
                        return true;
                    }
                }
            }
            else
            {
                const uint32_t left = current.LeftOrFirst;
                const bool hitLeft = overlaps(m_nodes[instance.NodeOffset + left], localMin, localMax);
                const bool hitRight = overlaps(m_nodes[instance.NodeOffset + left + 1], localMin, localMax);
                if (hitLeft && hitRight && stackSize < 64)
                {
                    stack[stackSize++] = left + 1;
                }
                if (hitLeft || hitRight)
                {
                    node = hitLeft ? left : left + 1;
                    continue;
                }
            }
            if (stackSize == 0)
            {
                return false;
            }
            node = stack[--stackSize];
        }
    };

    if (!overlaps(m_topNodes[0], queryMin, queryMax))
    {
        return false;
    }
    uint32_t stack[64];
    int stackSize = 0;
    uint32_t node = 0;
    for (;;)
    {
        const Node& current = m_topNodes[node];
        if (current.Count > 0)
        {
            for (uint32_t i = 0; i < current.Count; i++)
            {
                if (instanceOverlaps(current.LeftOrFirst + i))
                {
                    return true;
                }
            }
        }
        else
        {
            const uint32_t left = current.LeftOrFirst;
            const bool hitLeft = overlaps(m_topNodes[left], queryMin, queryMax);
            const bool hitRight = overlaps(m_topNodes[left + 1], queryMin, queryMax);
            if (hitLeft && hitRight && stackSize < 64)
            {
                stack[stackSize++] = left + 1;
            }
            if (hitLeft || hitRight)
            {
                node = hitLeft ? left : left + 1;
                continue;
            }
        }
        if (stackSize == 0)
        {
            return false;
        }
        node = stack[--stackSize];
    }
}

const ProbeRayScene::MeshBvh& ProbeRayScene::GetMeshBvh(const std::shared_ptr<Mesh>& mesh)
{
    MeshBvh& bvh = m_meshCache[mesh.get()];
    bvh.LastBuild = m_buildIndex;
    // A destroyed mesh's address can come back for a new one, the weak pointer tells them apart
    if (bvh.Source.lock() == mesh && bvh.Version == mesh->GetVersion() && bvh.VertexCount == mesh->vertexes.size() && bvh.IndexCount == mesh->indices32.size())
    {
        return bvh;
    }
    std::vector<Triangle> triangles;
    triangles.reserve(mesh->indices32.size() / 3);
    const size_t vertexCount = mesh->vertexes.size();
    for (size_t i = 0; i + 2 < mesh->indices32.size(); i += 3)
    {
        const uint32_t i0 = mesh->indices32[i], i1 = mesh->indices32[i + 1], i2 = mesh->indices32[i + 2];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
        {
            continue;
        }
        // The vertex normals tell the front side apart, so either winding works
        const Mesh::Vertex& v0 = mesh->vertexes[i0];
        const Mesh::Vertex& v1 = mesh->vertexes[i1];
        const Mesh::Vertex& v2 = mesh->vertexes[i2];
        Triangle triangle;
        if (MakeTriangle(v0.position, v1.position, v2.position, v0.normal + v1.normal + v2.normal, triangle))
        {
            triangles.push_back(triangle);
        }
    }
    BuildMeshBvh(triangles, bvh);
    bvh.Source = mesh;
    bvh.Version = mesh->GetVersion();
    bvh.VertexCount = mesh->vertexes.size();
    bvh.IndexCount = mesh->indices32.size();
    m_meshesBuilt++;
    return bvh;
}

void ProbeRayScene::Build(ID3D11Device* device, ID3D11DeviceContext* context)
{
    ProfileFunction
    const auto start = std::chrono::steady_clock::now();
    Release();
    m_buildIndex++;
    m_meshesBuilt = 0;

    // Material 0 is for anything that isn't a DefaultMaterial, 1 for terrains
    std::vector<Math::Vector4> materials = { Math::Vector4(0.5f, 0.5f, 0.5f, 1.0f), Math::Vector4(0.25f, 0.25f, 0.2f, 1.0f) };
    std::unordered_map<const IMaterial*, uint32_t> materialIndices;
    std::unordered_map<ID3D11Texture2D*, Math::Vector4> textureAverages;
    const auto materialIndex = [&](const std::shared_ptr<IMaterial>& material) -> uint32_t
    {
        const auto found = materialIndices.find(material.get());
        if (found != materialIndices.end())
        {
            return found->second;
        }
        uint32_t index = 0;
        if (auto defaultMaterial = std::dynamic_pointer_cast<DefaultMaterial>(material))
        {
            const DefaultMaterial::MaterialSettings& settings = defaultMaterial->GetMaterialSettings();
            Math::Vector4 texture(1.0f, 1.0f, 1.0f, 1.0f);
            const std::shared_ptr<Texture> baseColor = defaultMaterial->GetTexture(DefaultMaterial::BaseColor);
            if (baseColor && baseColor->GetTexture())
            {
                ID3D11Texture2D* resource = baseColor->GetTexture().Get();
                const auto cached = textureAverages.find(resource);
                texture = cached != textureAverages.end() ? cached->second : AverageTexture(device, context, resource, settings.Color.w);
                textureAverages[resource] = texture;
            }
            // Like the G-buffer: texture times the material's color, both in sRGB. The probes only see diffuse light,
            // metals have none
            const float diffuse = 1.0f - std::clamp(settings.Metallic, 0.0f, 1.0f);
            index = static_cast<uint32_t>(materials.size());
            materials.push_back(Math::Vector4(
                texture.x * SrgbToLinear(settings.Color.x) * diffuse,
                texture.y * SrgbToLinear(settings.Color.y) * diffuse,
                texture.z * SrgbToLinear(settings.Color.z) * diffuse,
                // Transparent and additive surfaces let the light through
                settings.BlendMode != DefaultMaterial::Opaque ? 0.0f : (baseColor ? texture.w : (settings.Color.w >= 0.1f ? 1.0f : 0.0f))));
        }
        materialIndices[material.get()] = index;
        return index;
    };

    // Only geometry that stays where it is: a bake doesn't follow things that move. Mesh components with a rigid body
    // that the physics moves or with a skeleton (animated characters) are left out
    struct Placement
    {
        const MeshBvh* Bvh;
        Math::Matrix Matrix;
        uint32_t Material;
    };
    std::vector<Placement> placements;
    const auto place = [&](const std::shared_ptr<Mesh>& mesh, const Math::Matrix& matrix, const std::shared_ptr<IMaterial>& material)
    {
        if (!mesh || mesh->vertexes.empty() || mesh->indices32.size() < 3)
        {
            return;
        }
        const uint32_t index = materialIndex(material);
        if (materials[index].w <= 0.0f)
        {
            return;
        }
        const MeshBvh& bvh = GetMeshBvh(mesh);
        if (!bvh.Triangles.empty())
        {
            placements.push_back(Placement{ &bvh, matrix, index });
        }
    };
    // Terrain chunks are built every bake (they are cheap and have no mesh to cache by), kept here until uploaded
    std::vector<std::unique_ptr<MeshBvh>> terrainBvhs;
    int staticMeshes = 0;
    int skippedMeshes = 0;
    for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (!object->IsActive())
        {
            continue;
        }
        const Math::Matrix& world = object->GetWorldMatrix();
        for (const auto& component : object->GetComponents())
        {
            if (auto* meshComponent = dynamic_cast<MeshComponent*>(component.get()))
            {
                const std::shared_ptr<Model> model = meshComponent->GetMesh();
                if (!model || !meshComponent->IsVisible())
                {
                    continue;
                }
                const int physicsType = meshComponent->GetPhysicsType();
                if (model->HasSkeleton() || physicsType == PhysXManager::DynamicActor || physicsType == PhysXManager::VehicleActor
                    || physicsType == PhysXManager::Trigger)
                {
                    skippedMeshes++;
                    continue;
                }
                staticMeshes++;
                std::vector<const SubMesh*> subMeshes = { &model->m_root };
                while (!subMeshes.empty())
                {
                    const SubMesh* subMesh = subMeshes.back();
                    subMeshes.pop_back();
                    place(subMesh->m_mesh, subMesh->m_localMatrix * world, meshComponent->GetMaterial(subMesh->m_materialIndex));
                    for (const SubMesh& child : subMesh->m_submeshes)
                    {
                        subMeshes.push_back(&child);
                    }
                }
            }
            else if (auto* brush = dynamic_cast<BrushComponent*>(component.get()))
            {
                for (const BrushComponent::SurfaceMesh& surfaceMesh : brush->GetSurfaceMeshes())
                {
                    if (surfaceMesh.Material)
                    {
                        place(surfaceMesh.Mesh, world, surfaceMesh.Material);
                    }
                }
            }
            else if (auto* terrain = dynamic_cast<TerrainComponent*>(component.get()); terrain && terrain->HasData())
            {
                // One BVH per collision chunk in terrain space, about every second meter. Quads over holes are left out
                const TerrainData& data = *terrain->GetData();
                const int step = std::max(1, static_cast<int>(std::lround(TerrainStep / data.CellSize)));
                const int chunks = data.GetPhysicsChunksPerSide();
                const Math::Matrix toWorld = terrain->GetTerrainToWorld();
                const auto point = [&](int x, int z)
                {
                    return Math::Vector3(x * data.CellSize, data.GetHeight(x, z), z * data.CellSize);
                };
                const auto hasHole = [&](int x0, int z0, int x1, int z1)
                {
                    if (!data.HasHoles())
                    {
                        return false;
                    }
                    for (int z = z0; z < z1; z++)
                    {
                        for (int x = x0; x < x1; x++)
                        {
                            if (data.Holes[static_cast<size_t>(z) * data.Resolution + x])
                            {
                                return true;
                            }
                        }
                    }
                    return false;
                };
                const Math::Vector3 up(0.0f, 1.0f, 0.0f);
                for (int cz = 0; cz < chunks; cz++)
                {
                    for (int cx = 0; cx < chunks; cx++)
                    {
                        const int x0 = cx * TerrainData::PhysicsChunkCells;
                        const int z0 = cz * TerrainData::PhysicsChunkCells;
                        const int x1 = std::min(x0 + TerrainData::PhysicsChunkCells, data.Resolution);
                        const int z1 = std::min(z0 + TerrainData::PhysicsChunkCells, data.Resolution);
                        std::vector<Triangle> triangles;
                        for (int z = z0; z < z1; z += step)
                        {
                            const int nz = std::min(z + step, z1);
                            for (int x = x0; x < x1; x += step)
                            {
                                const int nx = std::min(x + step, x1);
                                if (hasHole(x, z, nx, nz))
                                {
                                    continue;
                                }
                                Triangle triangle;
                                if (MakeTriangle(point(x, z), point(nx, z), point(x, nz), up, triangle))
                                {
                                    triangles.push_back(triangle);
                                }
                                if (MakeTriangle(point(nx, z), point(nx, nz), point(x, nz), up, triangle))
                                {
                                    triangles.push_back(triangle);
                                }
                            }
                        }
                        if (triangles.empty())
                        {
                            continue;
                        }
                        terrainBvhs.push_back(std::make_unique<MeshBvh>());
                        BuildMeshBvh(triangles, *terrainBvhs.back());
                        placements.push_back(Placement{ terrainBvhs.back().get(), toWorld, 1 });
                    }
                }
            }
        }
    }

    // Every mesh BVH once in the shared buffers, then one instance per placement
    std::vector<Node> nodes;
    std::vector<Triangle> triangles;
    std::unordered_map<const MeshBvh*, std::pair<uint32_t, uint32_t>> offsets;
    std::vector<Instance> instances;
    std::vector<std::array<float, 12>> localToWorld;
    std::vector<Bounds> instanceBounds;
    instances.reserve(placements.size());
    instanceBounds.reserve(placements.size());
    for (const Placement& placement : placements)
    {
        const Math::Matrix& m = placement.Matrix;
        // Scaled to nothing, the inverse doesn't exist
        const float determinant = m.data[0][0] * (m.data[1][1] * m.data[2][2] - m.data[1][2] * m.data[2][1])
            - m.data[0][1] * (m.data[1][0] * m.data[2][2] - m.data[1][2] * m.data[2][0])
            + m.data[0][2] * (m.data[1][0] * m.data[2][1] - m.data[1][1] * m.data[2][0]);
        if (std::abs(determinant) < 1e-12f)
        {
            continue;
        }
        auto [offset, inserted] = offsets.try_emplace(placement.Bvh, static_cast<uint32_t>(nodes.size()), static_cast<uint32_t>(triangles.size()));
        if (inserted)
        {
            nodes.insert(nodes.end(), placement.Bvh->Nodes.begin(), placement.Bvh->Nodes.end());
            triangles.insert(triangles.end(), placement.Bvh->Triangles.begin(), placement.Bvh->Triangles.end());
        }

        Instance instance{};
        // Row vectors (world = local * m), the shader wants the inverse as rows of a column vector transform
        const Math::Matrix inverse = m.GetInverse();
        for (int row = 0; row < 3; row++)
        {
            for (int column = 0; column < 4; column++)
            {
                instance.WorldToLocal[row][column] = inverse.data[column][row];
            }
        }
        instance.NodeOffset = offset->second.first;
        instance.TriangleOffset = offset->second.second;
        instance.Material = placement.Material;
        instances.push_back(instance);
        // Row vectors, so the rows of the column vector transform are the matrix's columns
        localToWorld.push_back({ m.data[0][0], m.data[1][0], m.data[2][0], m.data[3][0],
                                 m.data[0][1], m.data[1][1], m.data[2][1], m.data[3][1],
                                 m.data[0][2], m.data[1][2], m.data[2][2], m.data[3][2] });

        // World box from the corners of the mesh's box
        const Node& root = placement.Bvh->Nodes[0];
        Bounds bounds;
        for (int corner = 0; corner < 8; corner++)
        {
            const Math::Vector3 local(corner & 1 ? root.Max[0] : root.Min[0], corner & 2 ? root.Max[1] : root.Min[1], corner & 4 ? root.Max[2] : root.Min[2]);
            const Math::Vector3 position = TransformPoint(local, m);
            const float p[3] = { position.x, position.y, position.z };
            bounds.Grow(p);
        }
        instanceBounds.push_back(bounds);
    }

    std::vector<uint32_t> order;
    const std::vector<Node> topNodes = BuildBvh(instanceBounds, order);
    std::vector<Instance> sortedInstances(instances.size());
    m_localToWorld.resize(instances.size());
    for (size_t i = 0; i < instances.size(); i++)
    {
        sortedInstances[i] = instances[order[i]];
        m_localToWorld[i] = localToWorld[order[i]];
    }
    const Node& topRoot = topNodes[0];
    m_diagonal = instances.empty() ? 1.0f : Math::Vector3(topRoot.Max[0] - topRoot.Min[0], topRoot.Max[1] - topRoot.Min[1], topRoot.Max[2] - topRoot.Min[2]).Length() * 1.01f + 1.0f;

    m_topNodes = topNodes;
    m_instances = sortedInstances;
    m_nodes = nodes;
    m_triangles = triangles;
    m_coverage.resize(materials.size());
    for (size_t i = 0; i < materials.size(); i++)
    {
        m_coverage[i] = materials[i].w;
    }

    // Structured buffers can't be empty. Only the top level is read before an instance is found
    const size_t triangleCount = triangles.size();
    if (sortedInstances.empty())
    {
        sortedInstances.push_back(Instance{});
    }
    if (nodes.empty())
    {
        nodes.push_back(Node{});
    }
    if (triangles.empty())
    {
        triangles.push_back(Triangle{});
    }
    m_topNodeSRV = CreateStructuredBuffer(device, topNodes.data(), sizeof(Node), static_cast<UINT>(topNodes.size()));
    m_instanceSRV = CreateStructuredBuffer(device, sortedInstances.data(), sizeof(Instance), static_cast<UINT>(sortedInstances.size()));
    m_nodeSRV = CreateStructuredBuffer(device, nodes.data(), sizeof(Node), static_cast<UINT>(nodes.size()));
    m_triangleSRV = CreateStructuredBuffer(device, triangles.data(), sizeof(Triangle), static_cast<UINT>(triangles.size()));
    m_materialSRV = CreateStructuredBuffer(device, materials.data(), sizeof(Math::Vector4), static_cast<UINT>(materials.size()));
    m_built = true;

    // Only what this bake used stays cached. Meshes that are gone could still be alive somewhere else (the instance
    // manager keeps every mesh it ever drew), so expiring alone doesn't clear out deleted brushes
    int reused = 0;
    for (auto it = m_meshCache.begin(); it != m_meshCache.end();)
    {
        if (it->second.Source.expired() || it->second.LastBuild != m_buildIndex)
        {
            it = m_meshCache.erase(it);
        }
        else
        {
            reused++;
            ++it;
        }
    }
    reused -= m_meshesBuilt;
    Logger::Info("GI volume ray tracing scene: {} static mesh objects ({} moving or animated left out), {} instances of {} meshes, {} triangles. "
        "{} mesh BVHs built, {} reused from the cache. Took {:.2f} s", staticMeshes, skippedMeshes, instances.size(), offsets.size(), triangleCount,
        m_meshesBuilt, reused, std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count());
}
