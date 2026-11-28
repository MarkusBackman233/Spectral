#include "BrushComponent.h"
#include "GameObject.h"
#include "Mesh.h"
#include "iRender.h"
#include "DefaultMaterial.h"
#include "Texture.h"
#include "ResourceManager.h"
#include "IOManager.h"
#include "PhysXManager.h"
#include "StringUtils.h"
#include <set>
#ifdef EDITOR
#include "Editor.h"
#include "src/IMGUI/imgui.h"
#endif // EDITOR

namespace
{
	std::string ToLower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	bool IsMaterialFile(const std::string& name)
	{
		return ToLower(std::filesystem::path(name).extension().string()) == IOManager::GetResourceData<ResourceType::Material>().SpectralExtension;
	}

	struct SurfaceCache
	{
		std::unordered_map<std::string, std::shared_ptr<DefaultMaterial>> Materials;
		// Texture files of the project by lower case name without extension, built once to find map companions
		std::unordered_map<std::string, std::string> TexturesByStem;
		bool TexturesIndexed = false;
	};

	SurfaceCache& GetSurfaceCache()
	{
		static SurfaceCache cache;
		return cache;
	}

	void IndexProjectTextures(SurfaceCache& cache)
	{
		cache.TexturesIndexed = true;
		const auto& extensions = IOManager::GetResourceData<ResourceType::Texture>().SupportedExtensions;
		std::error_code error;
		for (auto it = std::filesystem::recursive_directory_iterator(IOManager::ProjectDirectory, std::filesystem::directory_options::skip_permission_denied, error);
			it != std::filesystem::recursive_directory_iterator(); it.increment(error))
		{
			if (error)
			{
				break;
			}
			if (!it->is_regular_file())
			{
				continue;
			}
			const std::string extension = ToLower(it->path().extension().string());
			if (std::find(extensions.begin(), extensions.end(), extension) != extensions.end())
			{
				cache.TexturesByStem.emplace(ToLower(it->path().stem().string()), it->path().filename().string());
			}
		}
	}

	// brick_albedo -> brick, so brick_normal and the other maps can be found
	std::string GetTextureSetName(const std::string& stem)
	{
		static const char* colorSuffixes[] = { "_albedo", "_basecolor", "_base_color", "_diffuse", "_diff", "_color", "_col", "_d", "-albedo", "-basecolor", "-diffuse", "-color" };
		for (const char* suffix : colorSuffixes)
		{
			const size_t length = strlen(suffix);
			if (stem.size() > length && stem.compare(stem.size() - length, length, suffix) == 0)
			{
				return stem.substr(0, stem.size() - length);
			}
		}
		return stem;
	}

	std::shared_ptr<Texture> FindCompanionTexture(SurfaceCache& cache, const std::string& setName, std::initializer_list<const char*> suffixes)
	{
		for (const char* suffix : suffixes)
		{
			for (const char* separator : { "_", "-", "" })
			{
				auto it = cache.TexturesByStem.find(setName + separator + suffix);
				if (it != cache.TexturesByStem.end())
				{
					return ResourceManager::GetInstance()->GetResource<Texture>(it->second, true);
				}
			}
		}
		return nullptr;
	}

	std::shared_ptr<DefaultMaterial> CreateTextureMaterial(SurfaceCache& cache, const std::string& textureName)
	{
		auto texture = ResourceManager::GetInstance()->GetResource<Texture>(textureName, true);
		if (!texture)
		{
			return nullptr;
		}
		if (!cache.TexturesIndexed)
		{
			IndexProjectTextures(cache);
		}
		// Generated per texture and never saved, it only lives in the cache
		auto material = std::make_shared<DefaultMaterial>();
		material->m_filename = textureName;
		material->SetTexture(DefaultMaterial::BaseColor, texture);

		const std::string setName = GetTextureSetName(ToLower(std::filesystem::path(textureName).stem().string()));
		if (auto normal = FindCompanionTexture(cache, setName, { "normal", "normaldx", "normal_dx", "nrm", "nor", "norm", "n" }))
		{
			material->SetTexture(DefaultMaterial::Normal, normal);
		}
		if (auto roughness = FindCompanionTexture(cache, setName, { "roughness", "rough", "rgh" }))
		{
			material->SetTexture(DefaultMaterial::Roughness, roughness);
		}
		if (auto metallic = FindCompanionTexture(cache, setName, { "metallic", "metalness", "metal" }))
		{
			material->SetTexture(DefaultMaterial::Metallic, metallic);
		}
		if (auto occlusion = FindCompanionTexture(cache, setName, { "ao", "ambientocclusion", "occlusion", "occ" }))
		{
			material->SetTexture(DefaultMaterial::AmbientOcclusion, occlusion);
		}
		return material;
	}

	bool MatricesEqual(const Math::Matrix& a, const Math::Matrix& b)
	{
		return memcmp(a.data, b.data, sizeof(a.data)) == 0;
	}

	Json::Array ToJson(const Math::Vector2& vector)
	{
		return Json::Array{ vector.x, vector.y };
	}

	Math::Vector2 ReadVector2(const rapidjson::Value& object, const char* name, const Math::Vector2& fallback)
	{
		if (!object.HasMember(name) || !object[name].IsArray() || object[name].Size() < 2)
		{
			return fallback;
		}
		return Math::Vector2(object[name][0].GetFloat(), object[name][1].GetFloat());
	}
}

BrushComponent::BrushComponent(GameObject* owner)
	: Component(owner)
{
}

BrushComponent::BrushComponent(GameObject* owner, BrushComponent* brushComponent)
	: Component(owner)
	, m_solids(brushComponent->m_solids)
	, m_collision(brushComponent->m_collision)
{
}

BrushComponent::~BrushComponent()
{
	ReleaseActor();
}

void BrushComponent::SetSolids(std::vector<Brush::Solid> solids)
{
	m_solids = std::move(solids);
	MarkDirty();
}

void BrushComponent::ReleaseActor()
{
	if (m_actor && PhysXManager::IsShutDown())
	{
		m_actor = nullptr; // released with the PhysX scene at exit
	}
	if (m_actor)
	{
		PhysXManager::GetInstance()->DetachShapesFromActor(m_actor);
		m_actor->release();
		m_actor = nullptr;
	}
}

void BrushComponent::Start()
{
	ReleaseActor();
	m_simulating = true;
	if (m_geometryDirty)
	{
		RebuildPolygons();
	}
	if (!m_collision)
	{
		return;
	}

	// Brushes are static level geometry, one triangle mesh holds every solid
	auto collisionMesh = std::make_shared<Mesh>(m_owner->GetName());
	for (const auto& polygons : m_polygons)
	{
		for (const Brush::Polygon& polygon : polygons)
		{
			const uint32_t first = static_cast<uint32_t>(collisionMesh->vertexes.size());
			for (const Math::Vector3& position : polygon.Vertices)
			{
				Mesh::Vertex vertex{};
				vertex.position = position;
				collisionMesh->vertexes.push_back(vertex);
			}
			for (uint32_t i = 1; i + 1 < polygon.Vertices.size(); i++)
			{
				collisionMesh->indices32.insert(collisionMesh->indices32.end(), { first, first + i, first + i + 1 });
			}
		}
	}
	if (collisionMesh->indices32.empty())
	{
		return;
	}

	m_actor = PhysXManager::GetInstance()->CreateActor(PhysXManager::PhysicsType::StaticActor, m_owner->GetWorldMatrix());
	m_actor->userData = m_owner;
	m_actor->setGlobalPose(PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix()));
	auto shape = PhysXManager::GetInstance()->CreateTriangleShape(collisionMesh, m_owner->GetWorldMatrix().GetScale());
	PxFilterData filter;
	filter.word0 = 1;
	shape->setQueryFilterData(filter);
	m_actor->attachShape(*shape);
	shape->release(); // the actor holds the reference now
}

void BrushComponent::Reset()
{
	ReleaseActor();
	m_simulating = false;
	// Back to world space textures where the object was moved to
	m_meshesBuilt = false;
}

void BrushComponent::OnActiveChanged(bool active)
{
	// Kept while inactive, so a disabled group's brushes collide again when it is enabled
	PhysXManager::SetActorInScene(m_actor, active);
}

void BrushComponent::SyncActorToOwner()
{
	if (m_actor)
	{
		m_actor->setGlobalPose(PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix()));
	}
}

void BrushComponent::RebuildPolygons()
{
	m_polygons.clear();
	for (const Brush::Solid& solid : m_solids)
	{
		m_polygons.push_back(Brush::BuildPolygons(solid));
	}
	m_geometryDirty = false;
	m_meshesBuilt = false;
}

float BrushComponent::s_hideAbove = FLT_MAX;

void BrushComponent::RebuildMeshes()
{
	float bottom = FLT_MAX;
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const Math::Matrix inverseWorld = world.GetInverse();

	std::unordered_map<std::string, std::shared_ptr<DefaultMaterial>> materialsByName;
	std::unordered_map<DefaultMaterial*, size_t> meshIndices;
	std::vector<SurfaceMesh> meshes;

	for (size_t solidIndex = 0; solidIndex < m_solids.size() && solidIndex < m_polygons.size(); solidIndex++)
	{
		const Brush::Solid& solid = m_solids[solidIndex];
		// World planes give the right normals also for scaled objects
		const Brush::Solid worldSolid = Brush::Transform(solid, world);
		for (const Brush::Polygon& polygon : m_polygons[solidIndex])
		{
			const Brush::Face& face = solid.Faces[polygon.FaceIndex];
			const Brush::Surface& surface = face.Surface;

			auto materialIt = materialsByName.find(surface.Material);
			if (materialIt == materialsByName.end())
			{
				materialIt = materialsByName.emplace(surface.Material, GetSurfaceMaterial(surface.Material)).first;
			}
			const std::shared_ptr<DefaultMaterial>& material = materialIt->second;
			auto [meshIt, inserted] = meshIndices.try_emplace(material.get(), meshes.size());
			if (inserted)
			{
				meshes.push_back(SurfaceMesh{ material, std::make_shared<Mesh>(m_owner->GetName()) });
			}
			Mesh& mesh = *meshes[meshIt->second].Mesh;

			Math::Vector3 axisU, axisV;
			Brush::GetTextureAxes(worldSolid.Faces[polygon.FaceIndex].Normal, surface, axisU, axisV);
			Math::Vector3 tangent = axisU.TransformNormal(inverseWorld);
			tangent = tangent.LengthSquared() > 1e-12f ? tangent.GetNormal() : Math::Vector3(1.0f, 0.0f, 0.0f);

			const uint32_t first = static_cast<uint32_t>(mesh.vertexes.size());
			for (const Math::Vector3& position : polygon.Vertices)
			{
				Mesh::Vertex vertex{};
				vertex.position = position;
				vertex.color = 0xFFFFFFFF;
				const Math::Vector3 worldPosition = position.Transform(world);
				bottom = std::min(bottom, worldPosition.y);
				vertex.uv = Brush::GetTextureCoordinate(worldPosition, axisU, axisV, surface);
				vertex.normal = face.Normal;
				vertex.tangent = tangent;
				mesh.vertexes.push_back(vertex);
			}
			for (uint32_t i = 1; i + 1 < polygon.Vertices.size(); i++)
			{
				mesh.indices32.insert(mesh.indices32.end(), { first, first + i, first + i + 1 });
			}
		}
	}

	for (SurfaceMesh& surfaceMesh : meshes)
	{
		surfaceMesh.Mesh->CalculateBoundingBox();
		surfaceMesh.Mesh->CreateVertexAndIndexBuffer(Render::GetDevice());
	}
	m_meshes = std::move(meshes);
	m_worldBottom = bottom == FLT_MAX ? -FLT_MAX : bottom;
	m_builtMatrix = world;
	m_meshesBuilt = true;
}

void BrushComponent::Render()
{
	if (m_geometryDirty)
	{
		RebuildPolygons();
	}
	if (!m_meshesBuilt || (!m_simulating && !MatricesEqual(m_builtMatrix, m_owner->GetWorldMatrix())))
	{
		RebuildMeshes();
	}
	if (IsHiddenInEditor())
	{
		return;
	}
	for (const SurfaceMesh& surfaceMesh : m_meshes)
	{
		if (surfaceMesh.Material && !surfaceMesh.Mesh->indices32.empty())
		{
			Render::DrawInstance(surfaceMesh.Mesh, surfaceMesh.Material, m_owner->GetWorldMatrix());
		}
	}
}

Brush::Solid BrushComponent::GetWorldSolid(size_t solid) const
{
	return Brush::Transform(m_solids[solid], m_owner->GetWorldMatrix());
}

void BrushComponent::SetWorldSolid(size_t solid, const Brush::Solid& worldSolid)
{
	m_solids[solid] = Brush::Transform(worldSolid, m_owner->GetWorldMatrix().GetInverse());
	MarkDirty();
}

std::vector<Brush::Polygon> BrushComponent::GetWorldPolygons(size_t solid)
{
	if (m_geometryDirty)
	{
		RebuildPolygons();
	}
	std::vector<Brush::Polygon> polygons = solid < m_polygons.size() ? m_polygons[solid] : std::vector<Brush::Polygon>();
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	for (Brush::Polygon& polygon : polygons)
	{
		for (Math::Vector3& vertex : polygon.Vertices)
		{
			vertex = vertex.Transform(world);
		}
	}
	return polygons;
}

bool BrushComponent::Raycast(const Math::Vector3& origin, const Math::Vector3& direction, float& distance, int& solid, int& face)
{
	// The ray is moved into local space, the hit point goes back to world space for a world distance
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	const Math::Matrix inverseWorld = world.GetInverse();
	const Math::Vector3 localOrigin = origin.Transform(inverseWorld);
	const Math::Vector3 localDirection = direction.TransformNormal(inverseWorld);

	bool hit = false;
	float closest = FLT_MAX;
	for (size_t i = 0; i < m_solids.size(); i++)
	{
		float t = 0.0f;
		int faceIndex = -1;
		if (Brush::Raycast(m_solids[i], localOrigin, localDirection, t, faceIndex))
		{
			const float worldDistance = ((localOrigin + localDirection * t).Transform(world) - origin).Length();
			if (worldDistance < closest)
			{
				closest = worldDistance;
				solid = static_cast<int>(i);
				face = faceIndex;
				hit = true;
			}
		}
	}
	if (hit)
	{
		distance = closest;
	}
	return hit;
}

void BrushComponent::GatherTriangles(std::vector<Math::Vector3>& vertices, std::vector<int>& indices)
{
	for (size_t solid = 0; solid < m_solids.size(); solid++)
	{
		for (const Brush::Polygon& polygon : GetWorldPolygons(solid))
		{
			const int first = static_cast<int>(vertices.size());
			vertices.insert(vertices.end(), polygon.Vertices.begin(), polygon.Vertices.end());
			for (int i = 1; i + 1 < static_cast<int>(polygon.Vertices.size()); i++)
			{
				indices.insert(indices.end(), { first, first + i, first + i + 1 });
			}
		}
	}
}

void BrushComponent::FitSurface(size_t solid, size_t face)
{
	if (solid >= m_solids.size() || face >= m_solids[solid].Faces.size())
	{
		return;
	}
	const Brush::Solid worldSolid = GetWorldSolid(solid);
	Brush::Surface& surface = m_solids[solid].Faces[face].Surface;
	// Measure the face along the unscaled texture axes
	Brush::Surface unit = surface;
	unit.Scale = Math::Vector2(1.0f, 1.0f);
	unit.Offset = Math::Vector2(0.0f, 0.0f);
	Math::Vector3 axisU, axisV;
	Brush::GetTextureAxes(worldSolid.Faces[face].Normal, unit, axisU, axisV);

	float minU = FLT_MAX, maxU = -FLT_MAX, minV = FLT_MAX, maxV = -FLT_MAX;
	for (const Brush::Polygon& polygon : GetWorldPolygons(solid))
	{
		if (polygon.FaceIndex != static_cast<int>(face))
		{
			continue;
		}
		for (const Math::Vector3& vertex : polygon.Vertices)
		{
			minU = std::min(minU, vertex.Dot(axisU));
			maxU = std::max(maxU, vertex.Dot(axisU));
			minV = std::min(minV, vertex.Dot(axisV));
			maxV = std::max(maxV, vertex.Dot(axisV));
		}
	}
	if (maxU - minU < 1e-4f || maxV - minV < 1e-4f)
	{
		return;
	}
	surface.Scale = Math::Vector2(maxU - minU, maxV - minV);
	surface.Offset = Math::Vector2(-minU / surface.Scale.x, -minV / surface.Scale.y);
	m_meshesBuilt = false;
}

std::shared_ptr<DefaultMaterial> BrushComponent::GetSurfaceMaterial(const std::string& name)
{
	auto defaultMaterial = [] { return ResourceManager::GetInstance()->GetResource<DefaultMaterial>("Default.material", true); };
	if (name.empty())
	{
		return defaultMaterial();
	}
	SurfaceCache& cache = GetSurfaceCache();
	auto it = cache.Materials.find(name);
	if (it == cache.Materials.end())
	{
		// Missing files are remembered as null so the project is not searched again every rebuild
		std::shared_ptr<DefaultMaterial> material = IsMaterialFile(name)
			? ResourceManager::GetInstance()->GetResource<DefaultMaterial>(name, true)
			: CreateTextureMaterial(cache, name);
		if (!material)
		{
			Logger::Warning("Brush surface {} was not found, the default material is used", name);
		}
		it = cache.Materials.emplace(name, material).first;
	}
	return it->second ? it->second : defaultMaterial();
}

void BrushComponent::ClearSurfaceCache()
{
	SurfaceCache& cache = GetSurfaceCache();
	cache.Materials.clear();
	cache.TexturesByStem.clear();
	cache.TexturesIndexed = false;
}

Json::Object BrushComponent::SaveComponent()
{
	Json::Array solids;
	for (const Brush::Solid& solid : m_solids)
	{
		Json::Array faces;
		for (const Brush::Face& face : solid.Faces)
		{
			Json::Object faceObject;
			faceObject.emplace("Plane", Json::Array{ face.Normal.x, face.Normal.y, face.Normal.z, face.Distance });
			if (!face.Surface.Material.empty())
			{
				faceObject.emplace("Material", face.Surface.Material);
			}
			faceObject.emplace("Scale", ToJson(face.Surface.Scale));
			faceObject.emplace("Offset", ToJson(face.Surface.Offset));
			faceObject.emplace("Rotation", face.Surface.Rotation);
			faces.push_back(faceObject);
		}
		solids.push_back(Json::Object{ { "Faces", faces } });
	}
	Json::Object object;
	object.emplace("Collision", m_collision);
	object.emplace("Solids", solids);
	return object;
}

void BrushComponent::LoadComponent(const rapidjson::Value& object)
{
	if (object.HasMember("Collision") && object["Collision"].IsBool())
	{
		m_collision = object["Collision"].GetBool();
	}
	m_solids.clear();
	if (object.HasMember("Solids") && object["Solids"].IsArray())
	{
		for (const auto& solidObject : object["Solids"].GetArray())
		{
			if (!solidObject.HasMember("Faces") || !solidObject["Faces"].IsArray())
			{
				continue;
			}
			Brush::Solid& solid = m_solids.emplace_back();
			for (const auto& faceObject : solidObject["Faces"].GetArray())
			{
				if (!faceObject.HasMember("Plane") || !faceObject["Plane"].IsArray() || faceObject["Plane"].Size() < 4)
				{
					continue;
				}
				const auto& plane = faceObject["Plane"];
				Brush::Face& face = solid.Faces.emplace_back();
				face.Normal = Math::Vector3(plane[0].GetFloat(), plane[1].GetFloat(), plane[2].GetFloat());
				if (face.Normal.LengthSquared() > 1e-12f)
				{
					face.Normal = face.Normal.GetNormal();
				}
				face.Distance = plane[3].GetFloat();
				if (faceObject.HasMember("Material") && faceObject["Material"].IsString())
				{
					face.Surface.Material = faceObject["Material"].GetString();
				}
				face.Surface.Scale = ReadVector2(faceObject, "Scale", Math::Vector2(1.0f, 1.0f));
				face.Surface.Offset = ReadVector2(faceObject, "Offset", Math::Vector2(0.0f, 0.0f));
				if (faceObject.HasMember("Rotation") && faceObject["Rotation"].IsNumber())
				{
					face.Surface.Rotation = faceObject["Rotation"].GetFloat();
				}
			}
		}
	}
	MarkDirty();
}

#ifdef EDITOR
void BrushComponent::ComponentEditor()
{
	size_t faceCount = 0;
	std::set<std::string> materials;
	for (const Brush::Solid& solid : m_solids)
	{
		faceCount += solid.Faces.size();
		for (const Brush::Face& face : solid.Faces)
		{
			materials.insert(face.Surface.Material.empty() ? std::string("Default") : face.Surface.Material);
		}
	}
	ImGui::Text("%zu solids, %zu faces", m_solids.size(), faceCount);
	for (const std::string& material : materials)
	{
		ImGui::BulletText("%s", material.c_str());
	}

	ImGui::Checkbox("Collision", &m_collision);
	ImGui::SetItemTooltip("Static collision for players, physics objects and navmesh generation");

	// Dropping a texture or material here paints the whole brush
	ImGui::Button("Drop a texture or material to paint every face", ImVec2(-1.0f, 0.0f));
	std::string dropped;
	if (ImGui::BeginDragDropTarget())
	{
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSETS_BROWSER_ITEMS"))
		{
			const FileItem* items = static_cast<const FileItem*>(payload->Data);
			for (size_t i = 0; i < payload->DataSize / sizeof(FileItem); i++)
			{
				if (items[i].m_type == ResourceType::Texture || items[i].m_type == ResourceType::Material)
				{
					dropped = items[i].m_filename;
					break;
				}
			}
		}
		ImGui::EndDragDropTarget();
	}
	if (!dropped.empty())
	{
		for (Brush::Solid& solid : m_solids)
		{
			for (Brush::Face& face : solid.Faces)
			{
				face.Surface.Material = dropped;
			}
		}
		MarkDirty();
	}

	if (ImGui::Button("Open Level Builder", ImVec2(-1.0f, 0.0f)))
	{
		Editor::GetInstance()->SetLevelBuilderActive(true);
	}
}

void BrushComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	const Math::Vector4 color(1.0f, 0.6f, 0.1f, 1.0f);
	for (size_t solid = 0; solid < m_solids.size(); solid++)
	{
		DrawEdges(GetWorldPolygons(solid), color, 2.0f, 0.3f);
	}
}
#endif // EDITOR

void BrushComponent::DrawEdge(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color, float width, float hiddenAlpha)
{
	const Math::Vector3 camera = Render::GetCameraPosition();
	// Moving the ends a little toward the camera wins the depth test against the faces the edge lies on
	const Math::Vector3 a = start + (camera - start) * 0.002f;
	const Math::Vector3 b = end + (camera - end) * 0.002f;
	if (hiddenAlpha > 0.0f)
	{
		Render::DrawLineOnTop(a, b, Math::Vector4(color.x, color.y, color.z, hiddenAlpha));
	}
	Render::DrawLine(a, b, color);
	if (width <= 1.0f)
	{
		return;
	}
	// Extra lines a pixel apart, sideways as seen from the camera
	const Math::Vector3 middle = (a + b) * 0.5f;
	Math::Vector3 side = (b - a).Cross(camera - middle);
	if (side.LengthSquared() < 1e-12f)
	{
		return;
	}
	const float pixel = (camera - middle).Length() * 0.0012f;
	side = side.GetNormal() * pixel;
	for (int i = 1; i < static_cast<int>(width + 0.5f); i++)
	{
		const Math::Vector3 offset = side * ((i % 2 == 0 ? -1.0f : 1.0f) * ((i + 1) / 2));
		Render::DrawLine(a + offset, b + offset, color);
	}
}

void BrushComponent::DrawEdges(const std::vector<Brush::Polygon>& polygons, const Math::Vector4& color, float width, float hiddenAlpha)
{
	for (const Brush::Polygon& polygon : polygons)
	{
		for (size_t i = 0; i < polygon.Vertices.size(); i++)
		{
			DrawEdge(polygon.Vertices[i], polygon.Vertices[(i + 1) % polygon.Vertices.size()], color, width, hiddenAlpha);
		}
	}
}
