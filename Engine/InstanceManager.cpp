#include "InstanceManager.h"
#include "iRender.h"
#include "ProfilerManager.h"
#include "Mesh.h"
#include "IMaterial.h"
#include <algorithm>

constexpr uint32_t InitialMaxInstances = 8;

namespace
{
    // Union of the mesh box moved by every instance matrix (row vectors: world = local * matrix)
    void UpdateBounds(const DrawableInstance& drawable, const std::vector<Math::Matrix>& matrices, InstanceManager::InstanceData& data)
    {
        data.BoundsMin = Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        data.BoundsMax = Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
        const std::shared_ptr<Mesh> mesh = drawable.GetMesh();
        data.Positions.clear();
        if (!mesh || matrices.empty())
        {
            return;
        }
        {
            const Math::Vector3 localCenter = (mesh->GetBoundingBoxMin() + mesh->GetBoundingBoxMax()) * 0.5f;
            const bool validBox = mesh->GetBoundingBoxMin().x <= mesh->GetBoundingBoxMax().x;
            const float c[3] = { validBox ? localCenter.x : 0.0f, validBox ? localCenter.y : 0.0f, validBox ? localCenter.z : 0.0f };
            data.Positions.reserve(matrices.size());
            for (const Math::Matrix& m : matrices)
            {
                data.Positions.emplace_back(
                    c[0] * m.data[0][0] + c[1] * m.data[1][0] + c[2] * m.data[2][0] + m.data[3][0],
                    c[0] * m.data[0][1] + c[1] * m.data[1][1] + c[2] * m.data[2][1] + m.data[3][1],
                    c[0] * m.data[0][2] + c[1] * m.data[1][2] + c[2] * m.data[2][2] + m.data[3][2]);
            }
        }
        const Math::Vector3 meshMin = mesh->GetBoundingBoxMin();
        const Math::Vector3 meshMax = mesh->GetBoundingBoxMax();
        // Bounds that were never calculated
        if (!(meshMin.x <= meshMax.x && meshMin.y <= meshMax.y && meshMin.z <= meshMax.z) || (meshMin.x == meshMax.x && meshMin.y == meshMax.y && meshMin.z == meshMax.z))
        {
            return;
        }

        // Skinned meshes animate out of their bind pose box, some padding covers that
        const Math::Vector3 center = (meshMin + meshMax) * 0.5f;
        const Math::Vector3 extent = (meshMax - meshMin) * 0.5f * 1.25f + Math::Vector3(0.1f, 0.1f, 0.1f);

        Math::Vector3 boundsMin(FLT_MAX, FLT_MAX, FLT_MAX);
        Math::Vector3 boundsMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        for (const Math::Matrix& m : matrices)
        {
            const float c[3] = { center.x, center.y, center.z };
            const float e[3] = { extent.x, extent.y, extent.z };
            float worldCenter[3];
            float worldExtent[3];
            for (int j = 0; j < 3; j++)
            {
                worldCenter[j] = c[0] * m.data[0][j] + c[1] * m.data[1][j] + c[2] * m.data[2][j] + m.data[3][j];
                worldExtent[j] = fabsf(e[0] * m.data[0][j]) + fabsf(e[1] * m.data[1][j]) + fabsf(e[2] * m.data[2][j]);
            }
            boundsMin.x = std::min(boundsMin.x, worldCenter[0] - worldExtent[0]);
            boundsMin.y = std::min(boundsMin.y, worldCenter[1] - worldExtent[1]);
            boundsMin.z = std::min(boundsMin.z, worldCenter[2] - worldExtent[2]);
            boundsMax.x = std::max(boundsMax.x, worldCenter[0] + worldExtent[0]);
            boundsMax.y = std::max(boundsMax.y, worldCenter[1] + worldExtent[1]);
            boundsMax.z = std::max(boundsMax.z, worldCenter[2] + worldExtent[2]);
        }
        data.BoundsMin = boundsMin;
        data.BoundsMax = boundsMax;
    }
}

void InstanceManager::AddInstance(DrawableInstance drawable, const Math::Matrix& matrix)
{
    m_pendingInstances[drawable].push_back(matrix);
}

void InstanceManager::AddInstance(DrawableInstance drawable, const InstanceData& staticInstanceData)
{
    m_pendingStaticInstances.push_back(std::make_pair(drawable, staticInstanceData));
}


void InstanceManager::AddInstance(TerrainComponent* terrain)
{
    m_terrainsToRender.push_back(terrain);
}


void InstanceManager::Clear()
{
    m_pendingStaticInstances.clear();
    m_frameInstances.clear();
    m_terrainsToRender.clear();
    m_particlesToRender.clear();

}

void InstanceManager::Map(ID3D11DeviceContext* context, ID3D11Device* device)
{
    ProfileFunction
    // A new frame for the culled instances' buffer
    m_culledUsed = 0;
    m_culledDiscard = true;
    m_culledFrameNeed = 0;
    for (auto& [mesh, instanceData] : m_instanceBuffers)
    {
        instanceData.CurrentInstanceCount = 0;
        instanceData.Matrices = nullptr;
    }

    for (auto& [mesh, matrices] : m_pendingInstances)
    {
        auto it = m_instanceBuffers.find(mesh);
        if (it == m_instanceBuffers.end())
        {

            uint32_t maxInstnaces = InitialMaxInstances;
            while (maxInstnaces < matrices.size())
            {
                maxInstnaces *= 2;
            }

            CreateInstanceBuffer(device, mesh, matrices, maxInstnaces);
            UpdateBounds(mesh, matrices, m_instanceBuffers[mesh]);
            m_instanceBuffers[mesh].Matrices = matrices.data();
            continue;
        }

        auto& instanceData = it->second;

        if (matrices.size() >= it->second.MaxInstanceCount)
        {
            instanceData.Buffer.Reset();

            uint32_t newMaxInstances = instanceData.MaxInstanceCount;
            while (newMaxInstances <= matrices.size())
            {
                newMaxInstances *= 2;
            }

            CreateInstanceBuffer(device, mesh, matrices, newMaxInstances);
            UpdateBounds(mesh, matrices, m_instanceBuffers[mesh]);
            m_instanceBuffers[mesh].Matrices = matrices.data();
            continue;
        }

        instanceData.CurrentInstanceCount = static_cast<uint32_t>(matrices.size());
        instanceData.Matrices = matrices.data();
        UpdateBounds(mesh, matrices, instanceData);
        Render::MapVectorIntoBuffer(context, instanceData.Buffer.Get(), matrices);
    }
    // The vectors (and the Matrices pointers into them) live until the next Map: swapping the maps moves no node
    std::swap(m_mappedMatrices, m_pendingInstances);
    m_pendingInstances.clear();

    // The frame's list for every pass: batches with instances, a material's batches next to each other so a pass
    // binds it once
    m_frameInstances.clear();
    m_frameInstances.reserve(m_instanceBuffers.size() + m_pendingStaticInstances.size());
    for (const auto& [drawable, data] : m_instanceBuffers)
    {
        if (data.CurrentInstanceCount > 0)
        {
            m_frameInstances.emplace_back(drawable, data);
        }
    }
    for (const auto& [drawable, data] : m_pendingStaticInstances)
    {
        if (data.CurrentInstanceCount > 0)
        {
            m_frameInstances.emplace_back(drawable, data);
        }
    }
    std::stable_sort(m_frameInstances.begin(), m_frameInstances.end(), [](const auto& a, const auto& b)
    {
        if (a.first.Material != b.first.Material)
        {
            return a.first.Material < b.first.Material;
        }
        return a.first.GetMesh() < b.first.GetMesh();
    });
}


bool InstanceManager::GetCullSphere(const Mesh& mesh, Math::Vector3& center, float& radius)
{
    const Math::Vector3 meshMin = mesh.GetBoundingBoxMin();
    const Math::Vector3 meshMax = mesh.GetBoundingBoxMax();
    if (!(meshMin.x <= meshMax.x && meshMin.y <= meshMax.y && meshMin.z <= meshMax.z) || (meshMin.x == meshMax.x && meshMin.y == meshMax.y && meshMin.z == meshMax.z))
    {
        return false;
    }
    // The same padding as the batch bounds (skinned meshes leave their bind pose box)
    center = (meshMin + meshMax) * 0.5f;
    const Math::Vector3 extent = (meshMax - meshMin) * 0.5f * 1.25f + Math::Vector3(0.1f, 0.1f, 0.1f);
    radius = std::sqrt(extent.x * extent.x + extent.y * extent.y + extent.z * extent.z);
    return true;
}

void InstanceManager::UploadCulled(ID3D11DeviceContext* context, InstanceData& out) const
{
    const uint32_t count = static_cast<uint32_t>(m_culledMatrices.size());
    m_culledFrameNeed += count;
    // Renaming the buffer many times a frame can make the driver wait for the GPU: it is discarded once a frame and
    // holds a whole frame. A frame that doesn't fit gets a bigger one (draws already recorded keep the old one alive)
    if (!m_culledBuffer || m_culledUsed + count > m_culledCapacity)
    {
        uint32_t capacity = std::max<uint32_t>(m_culledCapacity * 2, 16384);
        while (capacity < m_culledFrameNeed * 2)
        {
            capacity *= 2;
        }
        D3D11_BUFFER_DESC desc{};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = static_cast<UINT>(sizeof(Math::Matrix) * capacity);
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        m_culledBuffer.Reset();
        ThrowIfFailed(Render::GetDevice()->CreateBuffer(&desc, nullptr, m_culledBuffer.GetAddressOf()));
        m_culledCapacity = capacity;
        m_culledUsed = 0;
        m_culledDiscard = true;
    }
    const D3D11_MAP mapType = m_culledDiscard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
    m_culledDiscard = false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    ThrowIfFailed(context->Map(m_culledBuffer.Get(), 0, mapType, 0, &mapped));
    memcpy(static_cast<Math::Matrix*>(mapped.pData) + m_culledUsed, m_culledMatrices.data(), sizeof(Math::Matrix) * count);
    context->Unmap(m_culledBuffer.Get(), 0);

    out.Buffer = m_culledBuffer;
    out.FirstInstance = m_culledUsed;
    out.CurrentInstanceCount = count;
    out.MaxInstanceCount = count;
    out.Matrices = nullptr;
    m_culledUsed += count;
}

void InstanceManager::CreateInstanceBuffer(
    ID3D11Device* device, 
    const DrawableInstance& drawable,
    const std::vector<Math::Matrix>& initialMatrices, 
    uint32_t maxInstances
)
{
    D3D11_BUFFER_DESC bufferDesc{};
    D3D11_SUBRESOURCE_DATA bufferData{};

    bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
    bufferDesc.ByteWidth = sizeof(Math::Matrix) * maxInstances;
    bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bufferDesc.MiscFlags = 0;



    std::vector<Math::Matrix> copyMatrices;
    copyMatrices.resize(maxInstances);
    memcpy(copyMatrices.data(), initialMatrices.data(), sizeof(Math::Matrix) * initialMatrices.size());
    bufferData.pSysMem = copyMatrices.data();
    bufferData.SysMemPitch = 0;
    bufferData.SysMemSlicePitch = 0;
    InstanceData instanceData{};

    ThrowIfFailed(device->CreateBuffer(&bufferDesc, &bufferData, &instanceData.Buffer));
    instanceData.MaxInstanceCount = maxInstances;
    instanceData.CurrentInstanceCount = static_cast<uint32_t>(initialMatrices.size());

    m_instanceBuffers[drawable] = instanceData;
}

InstanceManager::InstanceData InstanceManager::CreateStaticInstanceBuffer(const std::vector<Math::Matrix>& matrices)
{
    D3D11_BUFFER_DESC bufferDesc{};
    D3D11_SUBRESOURCE_DATA bufferData{};

    bufferDesc.Usage = D3D11_USAGE_DEFAULT;
    bufferDesc.ByteWidth = static_cast<UINT>(sizeof(Math::Matrix) * matrices.size());
    bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bufferDesc.CPUAccessFlags = 0;
    bufferDesc.MiscFlags = 0;
    bufferDesc.StructureByteStride = sizeof(Math::Matrix);

    bufferData.pSysMem = matrices.data();

    InstanceData instanceData{};

    ThrowIfFailed(Render::GetDevice()->CreateBuffer(&bufferDesc, &bufferData, &instanceData.Buffer));

    instanceData.MaxInstanceCount = static_cast<uint32_t>(matrices.size());
    instanceData.CurrentInstanceCount = static_cast<uint32_t>(matrices.size());

    return instanceData;
}