#include "Model.h"
#include "Logger.h"
#include "IOManager.h"
#include "Mesh.h"
#include "iRender.h"
#include "DefaultMaterial.h"
#include "ResourceManager.h"
#include <cfloat>
#include <algorithm>

// Optional section after the billboards, older model files end before it
constexpr uint32_t SkinSectionTag = 0x4E494B53; // "SKIN"
constexpr uint32_t SkinSectionVersion = 1;
// Optional LOD section after the skin (or after the billboards when there is no skin)
constexpr uint32_t LodSectionTag = 0x53444F4C; // "LODS"
constexpr uint32_t LodSectionVersion = 1;

float Model::LodBias = 1.0f;

int Model::SelectLod(float distance, float scale) const
{
	if (!HasLods())
	{
		return 0;
	}
	const float scaled = distance / (std::max(scale, 0.01f) * std::max(LodBias, 0.01f));
	for (size_t i = 0; i < m_lodDistances.size(); i++)
	{
		if (scaled < m_lodDistances[i])
		{
			return static_cast<int>(i);
		}
	}
	return -1;
}

void Model::LinkShadowProxies()
{
	// The impostor (4 LODs, the last one a single quad): far and local shadows draw it for every geometry LOD, with a
	// copy of its material that never fades (in a shadow map it stands in for whichever LOD the camera sees)
	if (GetLodCount() >= 4 && !m_lods.empty())
	{
		const SubMesh& impostor = m_lods.back();
		const SubMesh* quad = impostor.m_submeshes.empty() ? nullptr : &impostor.m_submeshes[0];
		if (quad && quad->m_mesh && quad->m_materialIndex < m_materials.size() && m_materials[quad->m_materialIndex])
		{
			auto material = DefaultMaterial::CreateInstance(m_materials[quad->m_materialIndex]);
			material->GetShaderParameters()["LodDistances"] = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
			for (int lod = 0; lod < GetLodCount() - 1; lod++)
			{
				bool first = true;
				for (const SubMesh& child : GetLodRoot(lod).m_submeshes)
				{
					if (!child.m_mesh)
					{
						continue;
					}
					child.m_mesh->ShadowImpostor = first ? quad->m_mesh : nullptr;
					child.m_mesh->ShadowImpostorMaterial = first ? material : nullptr;
					child.m_mesh->SkipInImpostorShadows = !first;
					first = false;
				}
			}
		}
	}

	// Geometry LODs: the last LOD is the impostor when there are 4, every one of 3 is geometry
	const int geometryLods = GetLodCount() >= 4 ? GetLodCount() - 1 : GetLodCount();
	// A copy of another LOD's mesh of the same material, tagged as lod (the tangent's length is 1 + LOD for the
	// shaders' cross fade)
	const auto makeProxy = [&](int lod, int from, uint8_t materialIndex) -> std::shared_ptr<Mesh>
	{
		for (const SubMesh& other : GetLodRoot(from).m_submeshes)
		{
			if (!other.m_mesh || other.m_materialIndex != materialIndex || other.m_mesh->indices32.empty())
			{
				continue;
			}
			auto proxy = std::make_shared<Mesh>(other.m_mesh->GetFilename() + " (shadow)");
			proxy->vertexes = other.m_mesh->vertexes;
			for (Mesh::Vertex& vertex : proxy->vertexes)
			{
				const float length = vertex.tangent.Length();
				if (length > 1e-6f)
				{
					vertex.tangent = vertex.tangent * ((1.0f + lod) / length);
				}
			}
			proxy->indices32 = other.m_mesh->indices32;
			proxy->CalculateBoundingBox();
			proxy->CreateVertexAndIndexBuffer(Render::GetDevice());
			return proxy;
		}
		return nullptr;
	};
	for (int lod = 0; lod + 1 < geometryLods; lod++)
	{
		for (const SubMesh& child : GetLodRoot(lod).m_submeshes)
		{
			if (!child.m_mesh)
			{
				continue;
			}
			child.m_mesh->ShadowProxy = makeProxy(lod, lod + 1, child.m_materialIndex);
			child.m_mesh->ShadowProxyFar = lod + 1 == geometryLods - 1 ? child.m_mesh->ShadowProxy : makeProxy(lod, geometryLods - 1, child.m_materialIndex);
		}
	}
}

float Model::GetLodStart(int lod, float scale) const
{
	if (!HasLods() || lod <= 0)
	{
		return 0.0f;
	}
	return m_lodDistances[std::min(lod, static_cast<int>(m_lodDistances.size())) - 1] * std::max(scale, 0.01f) * std::max(LodBias, 0.01f);
}

float Model::GetLodEnd(int lod, float scale) const
{
	if (!HasLods())
	{
		return FLT_MAX;
	}
	return m_lodDistances[std::clamp(lod, 0, static_cast<int>(m_lodDistances.size()) - 1)] * std::max(scale, 0.01f) * std::max(LodBias, 0.01f);
}

int32_t Skeleton::FindNode(const std::string& name) const
{
	for (size_t i = 0; i < Nodes.size(); i++)
	{
		if (Nodes[i].Name == name)
		{
			return static_cast<int32_t>(i);
		}
	}
	return -1;
}

void Skeleton::EvaluatePose(const std::vector<Math::Matrix>& localTransforms, SkeletonPose& pose) const
{
	pose.NodeTransforms.resize(Nodes.size());
	pose.SkinMatrices.resize(BoneOffsets.size());
	for (size_t i = 0; i < Nodes.size(); i++)
	{
		const Math::Matrix& local = localTransforms[i];
		pose.NodeTransforms[i] = Nodes[i].Parent >= 0 ? local * pose.NodeTransforms[Nodes[i].Parent] : local;

		if (Nodes[i].BoneIndex >= 0)
		{
			pose.SkinMatrices[Nodes[i].BoneIndex] = BoneOffsets[Nodes[i].BoneIndex] * pose.NodeTransforms[i];
		}
	}
}

bool Model::Load(const std::filesystem::path& file)
{
	m_path = file;

	Logger::Info(std::string("Loading Model: ") + file.filename().string());
	ReadObject readObject(file);
	if (!readObject.GetFile().is_open())
	{
		return false;
	}

	readObject.Read(m_filename);

	uint8_t numMaterials = 0;
	readObject.Read(numMaterials);
	for (uint8_t i = 0; i < numMaterials; i++)
	{
		std::string materialName;
		readObject.Read(materialName);
		m_materials.push_back(ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName));
	}

	LoadSubmesh(readObject, m_root);
	readObject.Read(m_billboardVertices);
	// Optional sections, each starts with its tag
	for (int section = 0; section < 8; section++)
	{
		uint32_t tag = 0;
		readObject.Read(tag);
		if (!readObject.GetFile())
		{
			break;
		}
		if (tag == SkinSectionTag)
		{
			LoadSkin(readObject);
		}
		else if (tag == LodSectionTag)
		{
			LoadLods(readObject);
		}
		else
		{
			break;
		}
	}
	CalculateBoundingBox();
	if (HasLods())
	{
		LinkShadowProxies();
	}
	if (!m_billboardVertices.empty())
	{
		m_billboardBuffer = std::make_shared<BillboardVertexData>();
		m_billboardBuffer->Buffer = Render::CreateVertexBuffer(Render::GetDevice(), m_billboardVertices);
		m_billboardBuffer->NbVertices = static_cast<uint32_t>(m_billboardVertices.size());
	}
	return true;
}

void Model::Save()
{
	WriteObject writeObject(m_path);
	writeObject.Write(GetFilename());
	writeObject.Write(static_cast<uint8_t>(m_materials.size()));

	for (auto& material : m_materials)
	{
		writeObject.Write(material ? material->GetFilename() : std::string());
	}

	SaveSubmesh(writeObject, m_root);


	writeObject.Write(m_billboardVertices);
	SaveSkin(writeObject);
	SaveLods(writeObject);
}

void Model::LoadSubmesh(ReadObject& readObject, SubMesh& subMesh)
{

	bool meshExists = false;
	readObject.Read(meshExists);
	if (meshExists)
	{
		std::string meshName;
		readObject.Read(meshName);
		subMesh.m_mesh = std::make_shared<Mesh>(meshName);
		readObject.Read(subMesh.m_mesh->vertexes);
		readObject.Read(subMesh.m_mesh->indices32);
		readObject.Read(subMesh.m_materialIndex);

	}

	readObject.Read(subMesh.m_localMatrix);



	uint32_t numChildren = 0;
	readObject.Read(numChildren);
	for (uint32_t i = 0; i < numChildren; i++)
	{
		subMesh.m_submeshes.push_back(SubMesh());
		LoadSubmesh(readObject, subMesh.m_submeshes.back());
	}
	if (meshExists)
	{
		subMesh.m_mesh->CalculateBoundingBox();
		subMesh.m_mesh->CreateVertexAndIndexBuffer(Render::GetDevice());
	}
}

void Model::LoadLods(ReadObject& readObject)
{
	uint32_t version = 0;
	readObject.Read(version);
	if (version != LodSectionVersion)
	{
		Logger::Error("Unsupported LOD version {} in {}", version, GetFilename());
		return;
	}
	readObject.Read(m_lodDistances);
	uint32_t count = 0;
	readObject.Read(count);
	if (!readObject.GetFile() || count > 16)
	{
		Logger::Error("LOD data in {} is corrupt", GetFilename());
		m_lodDistances.clear();
		return;
	}
	m_lods.resize(count);
	for (SubMesh& lod : m_lods)
	{
		LoadSubmesh(readObject, lod);
	}
	if (!readObject.GetFile())
	{
		Logger::Error("LOD data in {} is corrupt", GetFilename());
		m_lods.clear();
		m_lodDistances.clear();
	}
}

void Model::SaveLods(WriteObject& writeObject)
{
	if (!HasLods())
	{
		return;
	}
	writeObject.Write(LodSectionTag);
	writeObject.Write(LodSectionVersion);
	writeObject.Write(m_lodDistances);
	writeObject.Write(static_cast<uint32_t>(m_lods.size()));
	for (const SubMesh& lod : m_lods)
	{
		SaveSubmesh(writeObject, lod);
	}
}

// The tag was read by Load
void Model::LoadSkin(ReadObject& readObject)
{
	uint32_t version = 0;
	readObject.Read(version);
	if (version != SkinSectionVersion)
	{
		Logger::Error("Unsupported skin version {} in {}", version, GetFilename());
		return;
	}

	uint32_t numNodes = 0;
	readObject.Read(numNodes);
	m_skeleton.Nodes.resize(numNodes);
	for (auto& node : m_skeleton.Nodes)
	{
		readObject.Read(node.Name);
		readObject.Read(node.Parent);
		readObject.Read(node.LocalBind);
		readObject.Read(node.BoneIndex);
	}
	readObject.Read(m_skeleton.BoneOffsets);
	LoadSkinnedSubmesh(readObject, m_root);

	if (!readObject.GetFile())
	{
		Logger::Error("Skin data in {} is corrupt", GetFilename());
		m_skeleton = Skeleton();
	}
}

void Model::SaveSkin(WriteObject& writeObject)
{
	if (!HasSkeleton())
	{
		return;
	}

	writeObject.Write(SkinSectionTag);
	writeObject.Write(SkinSectionVersion);
	writeObject.Write(static_cast<uint32_t>(m_skeleton.Nodes.size()));
	for (const auto& node : m_skeleton.Nodes)
	{
		writeObject.Write(node.Name);
		writeObject.Write(node.Parent);
		writeObject.Write(node.LocalBind);
		writeObject.Write(node.BoneIndex);
	}
	writeObject.Write(m_skeleton.BoneOffsets);
	SaveSkinnedSubmesh(writeObject, m_root);
}

void Model::LoadSkinnedSubmesh(ReadObject& readObject, SubMesh& subMesh)
{
	readObject.Read(subMesh.m_nodeIndex);
	if (subMesh.m_mesh)
	{
		readObject.Read(subMesh.m_mesh->skinWeights);
	}
	for (auto& child : subMesh.m_submeshes)
	{
		LoadSkinnedSubmesh(readObject, child);
	}
}

void Model::SaveSkinnedSubmesh(WriteObject& writeObject, const SubMesh& subMesh)
{
	writeObject.Write(subMesh.m_nodeIndex);
	if (subMesh.m_mesh)
	{
		writeObject.Write(subMesh.m_mesh->skinWeights);
	}
	for (const auto& child : subMesh.m_submeshes)
	{
		SaveSkinnedSubmesh(writeObject, child);
	}
}

void Model::AddSubMeshBound(SubMesh& subMesh, const Math::Matrix& parent)
{
	const Math::Matrix matrix = subMesh.m_localMatrix * parent;
	if (subMesh.m_mesh)
	{
		// All eight corners: a rotated part's min and max corners alone don't bound it
		const Math::Vector3 low = subMesh.m_mesh->GetBoundingBoxMin();
		const Math::Vector3 high = subMesh.m_mesh->GetBoundingBoxMax();
		for (int corner = 0; corner < 8; corner++)
		{
			const Math::Vector3 point = Math::Vector3((corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y, (corner & 4) ? high.z : low.z).Transform(matrix);
			m_minBounds.x = std::min(m_minBounds.x, point.x);
			m_minBounds.y = std::min(m_minBounds.y, point.y);
			m_minBounds.z = std::min(m_minBounds.z, point.z);
			m_maxBounds.x = std::max(m_maxBounds.x, point.x);
			m_maxBounds.y = std::max(m_maxBounds.y, point.y);
			m_maxBounds.z = std::max(m_maxBounds.z, point.z);
		}
	}

	for (auto& child : subMesh.m_submeshes)
	{
		AddSubMeshBound(child, matrix);
	}
}

void Model::CalculateBoundingBox()
{
	m_minBounds = Math::Vector3(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
	m_maxBounds = Math::Vector3(std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest());

	AddSubMeshBound(m_root);
}

std::vector<std::shared_ptr<DefaultMaterial>>& Model::GetMaterials()
{
	return m_materials;
}



void Model::SaveSubmesh(WriteObject& writeObject, const SubMesh& subMesh)
{

	bool meshExists = subMesh.m_mesh != nullptr;


	writeObject.Write(meshExists);
	if (meshExists)
	{
		writeObject.Write(subMesh.m_mesh->GetFilename());
		writeObject.Write(subMesh.m_mesh->vertexes);
		writeObject.Write(subMesh.m_mesh->indices32);
		writeObject.Write(subMesh.m_materialIndex);
	}



	writeObject.Write(subMesh.m_localMatrix);
	writeObject.Write(static_cast<uint32_t>(subMesh.m_submeshes.size()));

	for (auto& child : subMesh.m_submeshes)
	{
		SaveSubmesh(writeObject, child);
	}
}
