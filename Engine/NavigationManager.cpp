#include "NavigationManager.h"
#include "Mesh.h"
#include <DetourNavMeshBuilder.h>
#include <DetourCommon.h>
#include <algorithm>

#include "ObjectManager.h"
#include "MeshComponent.h"
#include "BrushComponent.h"
#include "TerrainComponent.h"
#include "NavMeshBoundsComponent.h"
#include "GameObject.h"
#include "PhysicsShapeComponent.h"
#include "RigidbodyComponent.h"
#include "IOManager.h"
#include "iRender.h"
#include <random>
#include "Model.h"
#include <functional>
#include <cfloat>
#include <cstring>
#include <fstream>

namespace
{
	constexpr char CacheMagic[4] = { 'S', 'N', 'A', 'V' };
	constexpr uint32_t CacheVersion = 1;
	// A Debug build needs minutes for larger grids, and a single tile navmesh can't hold the result anyway
	constexpr long long MaxBakeCells = 8192ll * 8192ll;
	// Part of the input hash: bakes made before a change to the build show as out of date (2 = heights snapped to the input)
	constexpr uint32_t BuildVersion = 2;

	// The input's upward facing triangles in 2D bins, for the height of the real surface under a navmesh vertex
	class SurfaceHeights
	{
	public:
		SurfaceHeights(const std::vector<Math::Vector3>& vertexes, const std::vector<int>& triangles, const Math::Vector3& min, const Math::Vector3& max)
			: m_vertexes(vertexes), m_triangles(triangles), m_minX(min.x), m_minZ(min.z)
		{
			m_bin = std::max(2.0f, std::max(max.x - min.x, max.z - min.z) / 256.0f);
			m_width = std::max(1, static_cast<int>(std::ceil((max.x - min.x) / m_bin)));
			m_height = std::max(1, static_cast<int>(std::ceil((max.z - min.z) / m_bin)));
			m_bins.resize(static_cast<size_t>(m_width) * m_height);
			for (size_t t = 0; t + 2 < triangles.size(); t += 3)
			{
				const Math::Vector3& a = vertexes[triangles[t]];
				const Math::Vector3& b = vertexes[triangles[t + 1]];
				const Math::Vector3& c = vertexes[triangles[t + 2]];
				// Walls have no height to give
				const Math::Vector3 normal = (b - a).Cross(c - a);
				const float length = normal.Length();
				if (length < 1e-8f || std::abs(normal.y) < 0.2f * length)
				{
					continue;
				}
				const int x0 = std::max(0, BinX(std::min({ a.x, b.x, c.x })));
				const int x1 = std::min(m_width - 1, BinX(std::max({ a.x, b.x, c.x })));
				const int z0 = std::max(0, BinZ(std::min({ a.z, b.z, c.z })));
				const int z1 = std::min(m_height - 1, BinZ(std::max({ a.z, b.z, c.z })));
				for (int z = z0; z <= z1; z++)
				{
					for (int x = x0; x <= x1; x++)
					{
						m_bins[static_cast<size_t>(z) * m_width + x].push_back(static_cast<int>(t));
					}
				}
			}
		}

		// The surface height at (x, z) closest to y, if one is within the tolerance
		bool Find(float x, float y, float z, float tolerance, float& result) const
		{
			const int bx = BinX(x), bz = BinZ(z);
			if (bx < 0 || bz < 0 || bx >= m_width || bz >= m_height)
			{
				return false;
			}
			float best = tolerance;
			bool found = false;
			for (int t : m_bins[static_cast<size_t>(bz) * m_width + bx])
			{
				const Math::Vector3& a = m_vertexes[m_triangles[t]];
				const Math::Vector3& b = m_vertexes[m_triangles[t + 1]];
				const Math::Vector3& c = m_vertexes[m_triangles[t + 2]];
				// Barycentric coordinates in the xz plane, with a small margin so shared edges never miss
				const float d = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
				if (std::abs(d) < 1e-12f)
				{
					continue;
				}
				const float u = ((b.z - c.z) * (x - c.x) + (c.x - b.x) * (z - c.z)) / d;
				const float v = ((c.z - a.z) * (x - c.x) + (a.x - c.x) * (z - c.z)) / d;
				const float w = 1.0f - u - v;
				if (u < -1e-4f || v < -1e-4f || w < -1e-4f)
				{
					continue;
				}
				const float height = a.y * u + b.y * v + c.y * w;
				if (std::abs(height - y) < best)
				{
					best = std::abs(height - y);
					result = height;
					found = true;
				}
			}
			return found;
		}

	private:
		int BinX(float x) const { return static_cast<int>(std::floor((x - m_minX) / m_bin)); }
		int BinZ(float z) const { return static_cast<int>(std::floor((z - m_minZ) / m_bin)); }

		const std::vector<Math::Vector3>& m_vertexes;
		const std::vector<int>& m_triangles;
		float m_minX, m_minZ, m_bin;
		int m_width, m_height;
		std::vector<std::vector<int>> m_bins;
	};

	// Recast's heights come from voxel columns, rounded to the cell height (a 0.5 m cell height left the mesh up to
	// 0.5 m above or below the ground, half buried in terrain, and agents walked on it). Moves the finished tile's
	// polygon and detail vertices onto the input surface closest to them, in the Detour data's own layout (see
	// dtNavMesh::addTile), and widens the BV tree's height bounds by the largest move.
	void SnapToSurface(unsigned char* data, const SurfaceHeights& surface, float tolerance)
	{
		dtMeshHeader* header = reinterpret_cast<dtMeshHeader*>(data);
		unsigned char* d = data + dtAlign4(sizeof(dtMeshHeader));
		float* verts = reinterpret_cast<float*>(d);
		d += dtAlign4(sizeof(float) * 3 * header->vertCount);
		d += dtAlign4(sizeof(dtPoly) * header->polyCount);
		d += dtAlign4(sizeof(dtLink) * header->maxLinkCount);
		d += dtAlign4(sizeof(dtPolyDetail) * header->detailMeshCount);
		float* detailVerts = reinterpret_cast<float*>(d);
		d += dtAlign4(sizeof(float) * 3 * header->detailVertCount);
		d += dtAlign4(sizeof(unsigned char) * 4 * header->detailTriCount);
		dtBVNode* nodes = reinterpret_cast<dtBVNode*>(d);

		float largest = 0.0f;
		auto snap = [&](float* v)
		{
			float height;
			if (surface.Find(v[0], v[1], v[2], tolerance, height))
			{
				largest = std::max(largest, std::abs(height - v[1]));
				v[1] = height;
			}
		};
		// Off-mesh connection ends are stored after the polygons' vertices, they stay
		const int polyVerts = header->vertCount - header->offMeshConCount * 2;
		for (int i = 0; i < polyVerts; i++)
		{
			snap(&verts[i * 3]);
		}
		for (int i = 0; i < header->detailVertCount; i++)
		{
			snap(&detailVerts[i * 3]);
		}
		// The BV tree is quantized by 1 / cell size on every axis
		const int pad = static_cast<int>(std::ceil(largest * header->bvQuantFactor)) + 1;
		for (int i = 0; i < header->bvNodeCount; i++)
		{
			nodes[i].bmin[1] = static_cast<unsigned short>(std::max(0, nodes[i].bmin[1] - pad));
			nodes[i].bmax[1] = static_cast<unsigned short>(std::min(0xffff, nodes[i].bmax[1] + pad));
		}
	}

	struct CacheHeader
	{
		char Magic[4];
		uint32_t Version;
		uint64_t Hash;
		int32_t DataSize;
		int32_t Padding;
	};

	// FNV-1a, only used to notice that the baked geometry changed
	void HashBytes(uint64_t& hash, const void* data, size_t size)
	{
		const unsigned char* bytes = static_cast<const unsigned char*>(data);
		for (size_t i = 0; i < size; i++)
		{
			hash ^= bytes[i];
			hash *= 1099511628211ull;
		}
	}
}

NavigationManager::~NavigationManager()
{
	ReleaseNavMesh();
}

void NavigationManager::ReleaseNavMesh()
{
	if (m_crowd) { dtFreeCrowd(m_crowd); m_crowd = nullptr; }
	if (m_navQuery) { dtFreeNavMeshQuery(m_navQuery); m_navQuery = nullptr; }
	if (m_navMesh) { dtFreeNavMesh(m_navMesh); m_navMesh = nullptr; }
	m_navData.clear();
	m_hash = 0;
	m_upToDate = true;
}

void NavigationManager::Update(float deltaTime)
{
	if (!m_sceneLoaded)
	{
		LoadSceneCache();
	}
	if (m_navMesh && m_crowd)
	{
		m_crowd->update(deltaTime, nullptr);
	}
	if (m_debugRender)
	{
		DrawNavMesh();
	}
}

std::filesystem::path NavigationManager::GetCachePath()
{
	return IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder / (IOManager::CurrentSceneName + ".navmesh");
}

void NavigationManager::LoadSceneCache()
{
	m_sceneLoaded = true;
	m_sceneName = IOManager::CurrentSceneName;
	ReleaseNavMesh();
	std::error_code error;
	const std::filesystem::path path = GetCachePath();
	if (std::filesystem::exists(path, error))
	{
		LoadCache(path);
	}
}

int NavigationManager::GetPolygonCount() const
{
	if (m_navMesh == nullptr)
	{
		return 0;
	}
	int count = 0;
	for (int i = 0; i < m_navMesh->getMaxTiles(); ++i)
	{
		const dtMeshTile* tile = m_navMesh->getTileG(i);
		if (tile && tile->header)
		{
			count += tile->header->polyCount;
		}
	}
	return count;
}

void NavigationManager::DrawNavMesh()
{
	if (m_navMesh == nullptr)
	{
		return;
	}
	// A see through fill, the walkable area's outline bright and the edges between polygons faint. Both follow the
	// detail mesh's heights, and everything is pulled a little toward the camera so it isn't lost in the ground it
	// lies on (a white wireframe of every detail triangle was unreadable on terrain).
	const Math::Vector3 camera = Render::GetCameraPosition();
	// Along the view ray, so only the depth changes: 2% of the distance, at least 15 cm, wins against the terrain's
	// ground details and short grass but not against hills
	auto lift = [&](const float* v)
	{
		const Math::Vector3 p(v[0], v[1], v[2]);
		const Math::Vector3 toCamera = camera - p;
		const float distance = toCamera.Length();
		return distance > 0.3f ? p + toCamera * (std::max(0.02f * distance, 0.15f) / distance) : p;
	};
	std::vector<Math::Vector3> fill, outline, inner;
	for (int i = 0; i < m_navMesh->getMaxTiles(); ++i)
	{
		const dtMeshTile* tile = m_navMesh->getTileG(i);
		if (tile == nullptr || tile->header == nullptr)
		{
			continue;
		}
		for (int j = 0; j < tile->header->polyCount; ++j)
		{
			const dtPoly& p = tile->polys[j];
			if (p.getType() != DT_POLYTYPE_GROUND)
			{
				continue; // off-mesh connections
			}
			const dtPolyDetail& pd = tile->detailMeshes[j];
			auto vertex = [&](int index) -> const float*
			{
				return index < p.vertCount ? &tile->verts[p.verts[index] * 3] : &tile->detailVerts[(pd.vertBase + index - p.vertCount) * 3];
			};
			for (int k = 0; k < pd.triCount; ++k)
			{
				const unsigned char* t = &tile->detailTris[(pd.triBase + k) * 4];
				const float* corners[3] = { vertex(t[0]), vertex(t[1]), vertex(t[2]) };
				for (int m = 0; m < 3; ++m)
				{
					fill.push_back(lift(corners[m]));
				}
				// Detail edges on the polygon's boundary: find the polygon edge they lie on, outline if nothing is across it
				for (int m = 0; m < 3; ++m)
				{
					if ((dtGetDetailTriEdgeFlags(t[3], m) & DT_DETAIL_EDGE_BOUNDARY) == 0)
					{
						continue;
					}
					const float* a = corners[m];
					const float* b = corners[(m + 1) % 3];
					bool outer = false;
					for (int e = 0; e < p.vertCount; ++e)
					{
						const float* ea = &tile->verts[p.verts[e] * 3];
						const float* eb = &tile->verts[p.verts[(e + 1) % p.vertCount] * 3];
						float s;
						if (dtDistancePtSegSqr2D(a, ea, eb, s) < 0.0001f && dtDistancePtSegSqr2D(b, ea, eb, s) < 0.0001f)
						{
							outer = p.neis[e] == 0;
							break;
						}
					}
					std::vector<Math::Vector3>& lines = outer ? outline : inner;
					lines.push_back(lift(a));
					lines.push_back(lift(b));
				}
			}
		}
	}
	Render::DrawTriangles(fill.data(), fill.size(), Math::Vector4(0.0f, 0.7f, 1.0f, 0.3f));
	Render::DrawLines(inner.data(), inner.size(), Math::Vector4(0.0f, 0.55f, 0.75f, 0.45f));
	Render::DrawLines(outline.data(), outline.size(), Math::Vector4(0.35f, 0.95f, 1.0f, 1.0f));
}

NavigationManager::BuildInput NavigationManager::GatherInput()
{
	BuildInput input;
	ObjectManager* objectManager = ObjectManager::GetMainInstance();

	// The first active bounds component limits the bake and holds the settings
	NavMeshBoundsComponent* bounds = nullptr;
	int boundsCount = 0;
	for (auto& object : objectManager->GetComponentsOfType(Component::Type::NavMeshBounds))
	{
		auto component = std::dynamic_pointer_cast<NavMeshBoundsComponent>(object.lock());
		if (!component || !component->GetOwner()->IsActive())
		{
			continue;
		}
		if (bounds == nullptr)
		{
			bounds = component.get();
		}
		boundsCount++;
	}
	if (boundsCount > 1)
	{
		Logger::Warning("The scene has {} Navigation Bounds components, only the one on \"{}\" is used", boundsCount, bounds->GetOwner()->GetName());
	}
	// Without bounds the scene has no navmesh, nothing to gather
	if (bounds == nullptr)
	{
		return input;
	}
	Math::Vector3 boundsMin;
	Math::Vector3 boundsMax;
	input.HasBounds = true;
	input.Settings = bounds->GetSettings();
	bounds->GetWorldBounds(boundsMin, boundsMax);

	std::vector<Math::Vector3>& vertexes = input.Vertexes;
	std::vector<int>& triangles = input.Triangles;

	// Adds clockwise triangles (engine winding) as counter clockwise ones, skipping those outside the bounds
	auto addTriangles = [&](const std::vector<Math::Vector3>& positions, const auto& indices)
	{
		const int offset = static_cast<int>(vertexes.size());
		vertexes.insert(vertexes.end(), positions.begin(), positions.end());
		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			const int a = static_cast<int>(indices[i]);
			const int b = static_cast<int>(indices[i + 1]);
			const int c = static_cast<int>(indices[i + 2]);
			const Math::Vector3& pa = positions[a];
			const Math::Vector3& pb = positions[b];
			const Math::Vector3& pc = positions[c];
			const Math::Vector3 triMin(std::min({ pa.x, pb.x, pc.x }), std::min({ pa.y, pb.y, pc.y }), std::min({ pa.z, pb.z, pc.z }));
			const Math::Vector3 triMax(std::max({ pa.x, pb.x, pc.x }), std::max({ pa.y, pb.y, pc.y }), std::max({ pa.z, pb.z, pc.z }));
			if (triMax.x < boundsMin.x || triMax.y < boundsMin.y || triMax.z < boundsMin.z ||
				triMin.x > boundsMax.x || triMin.y > boundsMax.y || triMin.z > boundsMax.z)
			{
				continue;
			}
			triangles.push_back(a + offset);
			triangles.push_back(c + offset);
			triangles.push_back(b + offset);
		}
	};

	// Every static mesh with collision is walkable geometry or an obstacle.
	// Dynamic objects (props, doors, characters) are ignored and handled by the crowd/physics instead.
	std::vector<Math::Vector3> positions;
	std::function<void(const SubMesh&, const Math::Matrix&)> gatherSubMesh = [&](const SubMesh& subMesh, const Math::Matrix& worldMatrix)
	{
		if (subMesh.m_mesh)
		{
			const Math::Matrix matrix = subMesh.m_localMatrix * worldMatrix;
			positions.clear();
			positions.reserve(subMesh.m_mesh->vertexes.size());
			for (const auto& vertex : subMesh.m_mesh->vertexes)
			{
				positions.push_back(vertex.position.Transform(matrix));
			}
			addTriangles(positions, subMesh.m_mesh->indices32);
		}
		for (const auto& child : subMesh.m_submeshes)
		{
			gatherSubMesh(child, worldMatrix);
		}
	};

	for (auto& object : objectManager->GetComponentsOfType(Component::Type::Mesh))
	{
		auto meshComp = std::dynamic_pointer_cast<MeshComponent>(object.lock());
		if (!meshComp || !meshComp->GetMesh())
		{
			continue;
		}
		if (meshComp->GetPhysicsType() != PhysXManager::PhysicsType::StaticActor)
		{
			continue;
		}
		gatherSubMesh(meshComp->GetMesh()->m_root, meshComp->GetOwner()->GetWorldMatrix());
	}

	// Level builder brushes with collision are static geometry too
	for (auto& object : objectManager->GetComponentsOfType(Component::Type::Brush))
	{
		auto brush = std::dynamic_pointer_cast<BrushComponent>(object.lock());
		if (!brush || !brush->HasCollision() || !brush->GetOwner()->IsActive())
		{
			continue;
		}
		std::vector<Math::Vector3> brushVertices;
		std::vector<int> brushIndices;
		brush->GatherTriangles(brushVertices, brushIndices);
		addTriangles(brushVertices, brushIndices);
	}

	// Terrains with collision: their triangles inside the bounds, split like the collision ((x+1, z) to (x, z+1)),
	// holes (and the squares a terrain doesn't have) left out
	for (auto& object : objectManager->GetComponentsOfType(Component::Type::Terrain))
	{
		auto terrain = std::dynamic_pointer_cast<TerrainComponent>(object.lock());
		if (!terrain || !terrain->HasData() || !terrain->GetOwner()->IsActive() || !terrain->GetSettings().Collision)
		{
			continue;
		}
		const TerrainData& data = *terrain->GetData();
		const Math::Matrix toWorld = terrain->GetTerrainToWorld();
		const Math::Matrix toTerrain = toWorld.GetInverse();
		// The cells under the bounds: the box's corners in terrain space
		float lowX = FLT_MAX, lowZ = FLT_MAX, highX = -FLT_MAX, highZ = -FLT_MAX;
		for (int corner = 0; corner < 8; corner++)
		{
			const Math::Vector3 p = Math::Vector3(corner & 1 ? boundsMax.x : boundsMin.x, corner & 2 ? boundsMax.y : boundsMin.y, corner & 4 ? boundsMax.z : boundsMin.z).Transform(toTerrain);
			lowX = std::min(lowX, p.x); highX = std::max(highX, p.x);
			lowZ = std::min(lowZ, p.z); highZ = std::max(highZ, p.z);
		}
		const float cs = data.CellSize;
		const int x0 = std::clamp(static_cast<int>(std::floor(lowX / cs)), 0, data.Resolution);
		const int x1 = std::clamp(static_cast<int>(std::ceil(highX / cs)), 0, data.Resolution);
		const int z0 = std::clamp(static_cast<int>(std::floor(lowZ / cs)), 0, data.Resolution);
		const int z1 = std::clamp(static_cast<int>(std::ceil(highZ / cs)), 0, data.Resolution);
		if (x1 <= x0 || z1 <= z0)
		{
			continue;
		}
		const int offset = static_cast<int>(vertexes.size());
		const int width = x1 - x0 + 1;
		vertexes.reserve(vertexes.size() + static_cast<size_t>(width) * (z1 - z0 + 1));
		for (int z = z0; z <= z1; z++)
		{
			for (int x = x0; x <= x1; x++)
			{
				vertexes.push_back(Math::Vector3(x * cs, data.GetHeight(x, z), z * cs).Transform(toWorld));
			}
		}
		// Recast wants the triangles facing up: counter clockwise seen from above, whichever way the terrain is turned
		auto addUp = [&](int a, int b, int c)
		{
			const Math::Vector3& pa = vertexes[a];
			const Math::Vector3& pb = vertexes[b];
			const Math::Vector3& pc = vertexes[c];
			const float ux = pb.x - pa.x, uz = pb.z - pa.z, vx = pc.x - pa.x, vz = pc.z - pa.z;
			// y of cross(b - a, c - a)
			const bool up = uz * vx - ux * vz > 0.0f;
			triangles.push_back(a);
			triangles.push_back(up ? b : c);
			triangles.push_back(up ? c : b);
		};
		for (int z = z0; z < z1; z++)
		{
			for (int x = x0; x < x1; x++)
			{
				if (data.Holes[static_cast<size_t>(z) * data.Resolution + x] != 0)
				{
					continue;
				}
				const int a = offset + (z - z0) * width + (x - x0); // (x, z)
				const int b = a + 1;							   // (x + 1, z)
				const int c = a + width;						   // (x, z + 1)
				const int d = c + 1;							   // (x + 1, z + 1)
				addUp(a, b, c);
				addUp(b, d, c);
			}
		}
	}

	// Recast clips everything to the box
	input.Min = boundsMin;
	input.Max = boundsMax;

	uint64_t hash = 14695981039346656037ull;
	HashBytes(hash, &BuildVersion, sizeof(BuildVersion));
	HashBytes(hash, &input.Settings, sizeof(input.Settings));
	HashBytes(hash, input.Min.Data(), sizeof(float) * 3);
	HashBytes(hash, input.Max.Data(), sizeof(float) * 3);
	// Only the vertices that are used, so geometry outside the bounds doesn't matter
	for (int index : triangles)
	{
		HashBytes(hash, vertexes[index].Data(), sizeof(float) * 3);
	}
	input.Hash = hash;
	return input;
}

bool NavigationManager::Bake()
{
	BuildInput input = GatherInput();
	if (!Build(input, MaxBakeCells))
	{
		return false;
	}
	m_sceneLoaded = true;
	m_sceneName = IOManager::CurrentSceneName;
	return SaveCache(GetCachePath());
}

void NavigationManager::CheckUpToDate()
{
	if (m_navMesh)
	{
		m_upToDate = GatherInput().Hash == m_hash;
	}
}

void NavigationManager::PrepareForPlay()
{
	if (!m_sceneLoaded || m_sceneName != IOManager::CurrentSceneName)
	{
		LoadSceneCache();
	}
	// Nothing is baked here: only the Bake button of a Navigation Bounds component bakes, and a scene without one has no navmesh
	BuildInput input = GatherInput();
	if (!input.HasBounds)
	{
		if (m_navMesh)
		{
			Logger::Warning("Scene \"{}\" has a baked navmesh but no Navigation Bounds component, the navmesh is not used", IOManager::CurrentSceneName);
			ReleaseNavMesh();
		}
		return;
	}
	if (!m_navMesh)
	{
		Logger::Warning("Scene \"{}\" has no baked navmesh, press Bake on the Navigation Bounds component", IOManager::CurrentSceneName);
		return;
	}
	// Baked by hand: an outdated bake is still used until the user bakes again
	m_upToDate = m_hash == input.Hash;
	if (!m_upToDate)
	{
		Logger::Warning("The navmesh of scene \"{}\" is out of date (static geometry or bake settings changed), press Bake on the Navigation Bounds component", IOManager::CurrentSceneName);
	}
	// Fresh agent slots for this run
	InitCrowd();
}

bool NavigationManager::InitFromData(unsigned char* data, int size)
{
	m_navMesh = dtAllocNavMesh();
	if (!m_navMesh)
	{
		dtFree(data);
		log(RC_LOG_ERROR, "Could not create Detour navmesh");
		return false;
	}
	dtStatus status = m_navMesh->init(data, size, DT_TILE_FREE_DATA);
	if (dtStatusFailed(status))
	{
		dtFree(data);
		dtFreeNavMesh(m_navMesh);
		m_navMesh = nullptr;
		log(RC_LOG_ERROR, "Could not init Detour navmesh");
		return false;
	}
	m_navQuery = dtAllocNavMeshQuery();
	if (!m_navQuery || dtStatusFailed(m_navQuery->init(m_navMesh, 2048)))
	{
		log(RC_LOG_ERROR, "Could not init Detour navmesh query");
		ReleaseNavMesh();
		return false;
	}
	InitCrowd();
	return true;
}

bool NavigationManager::LoadCache(const std::filesystem::path& path)
{
	std::ifstream file(path, std::ios::binary);
	CacheHeader header{};
	if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) || std::memcmp(header.Magic, CacheMagic, 4) != 0 || header.DataSize < 0)
	{
		Logger::Warning("{} is not a navmesh file, bake the navmesh again", path.string());
		return false;
	}
	if (header.Version != CacheVersion)
	{
		Logger::Warning("{} was saved by another engine version, bake the navmesh again", path.string());
		return false;
	}
	if (header.DataSize == 0)
	{
		// Written by an earlier version when an automatic bake failed: no navmesh
		return false;
	}
	std::vector<unsigned char> bytes(header.DataSize);
	if (!file.read(reinterpret_cast<char*>(bytes.data()), header.DataSize))
	{
		Logger::Warning("{} is cut off, bake the navmesh again", path.string());
		return false;
	}
	unsigned char* data = static_cast<unsigned char*>(dtAlloc(header.DataSize, DT_ALLOC_PERM));
	std::memcpy(data, bytes.data(), bytes.size());
	if (!InitFromData(data, header.DataSize))
	{
		return false;
	}
	m_navData = std::move(bytes);
	m_hash = header.Hash;
	m_upToDate = true;
	return true;
}

bool NavigationManager::SaveCache(const std::filesystem::path& path) const
{
	if (m_navData.empty())
	{
		return false;
	}
	// A new project has no Scenes folder until its scene is saved
	std::error_code error;
	std::filesystem::create_directories(path.parent_path(), error);
	std::ofstream file(path, std::ios::binary | std::ios::trunc);
	CacheHeader header{};
	std::memcpy(header.Magic, CacheMagic, 4);
	header.Version = CacheVersion;
	header.Hash = m_hash;
	header.DataSize = static_cast<int32_t>(m_navData.size());
	file.write(reinterpret_cast<const char*>(&header), sizeof(header));
	file.write(reinterpret_cast<const char*>(m_navData.data()), m_navData.size());
	if (!file)
	{
		Logger::Error("Could not write the navmesh to {}", path.string());
		return false;
	}
	Logger::Info("Navmesh saved to {}", path.string());
	return true;
}

bool NavigationManager::Build(const BuildInput& input, long long maxCells)
{
	ReleaseNavMesh();

	if (input.Triangles.empty())
	{
		log(RC_LOG_WARNING, "No static geometry found, skipping navmesh generation");
		return false;
	}

	const NavMeshSettings& settings = input.Settings;
	const float* verts = input.Vertexes.data()->Data();
	const int nverts = static_cast<int>(input.Vertexes.size());
	const int* tris = input.Triangles.data();
	const int ntris = static_cast<int>(input.Triangles.size()) / 3;

	const float edgeMaxLen = 12.0f;
	const float edgeMaxError = 1.3f;
	const int vertsPerPoly = 6;
	const float detailSampleDist = 6.0f;
	const float detailSampleMaxError = 1.0f;

	rcConfig cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.cs = settings.CellSize;
	cfg.ch = settings.CellHeight;
	cfg.walkableSlopeAngle = settings.AgentMaxSlope;
	cfg.walkableHeight = (int)ceilf(settings.AgentHeight / cfg.ch);
	cfg.walkableClimb = (int)floorf(settings.AgentMaxClimb / cfg.ch);
	cfg.walkableRadius = (int)ceilf(settings.AgentRadius / cfg.cs);
	cfg.maxEdgeLen = (int)(edgeMaxLen / cfg.cs);
	cfg.maxSimplificationError = edgeMaxError;
	cfg.minRegionArea = (int)rcSqr(settings.RegionMinSize);		// Note: area = size*size
	cfg.mergeRegionArea = (int)rcSqr(settings.RegionMergeSize);	// Note: area = size*size
	cfg.maxVertsPerPoly = vertsPerPoly;
	cfg.detailSampleDist = cfg.cs * detailSampleDist;
	cfg.detailSampleMaxError = cfg.ch * detailSampleMaxError;

	rcVcopy(cfg.bmin, input.Min.Data());
	rcVcopy(cfg.bmax, input.Max.Data());
	rcCalcGridSize(cfg.bmin, cfg.bmax, cfg.cs, &cfg.width, &cfg.height);
	if (static_cast<long long>(cfg.width) * cfg.height > maxCells)
	{
		Logger::Warning("Navmesh not baked: the area is {:.0f} x {:.0f} m, {} x {} cells of {} m. {}", input.Max.x - input.Min.x, input.Max.z - input.Min.z, cfg.width, cfg.height, cfg.cs,
			"Make the Navigation Bounds smaller or the cell size larger");
		return false;
	}

	resetTimers();
	startTimer(RC_TIMER_TOTAL);

	log(RC_LOG_PROGRESS, "Building navigation:");
	log(RC_LOG_PROGRESS, " - %d x %d cells", cfg.width, cfg.height);
	log(RC_LOG_PROGRESS, " - %.1fK verts, %.1fK tris", nverts / 1000.0f, ntris / 1000.0f);

	// Intermediate results, freed on every return
	rcHeightfield* solid = nullptr;
	rcCompactHeightfield* chf = nullptr;
	rcContourSet* cset = nullptr;
	rcPolyMesh* pmesh = nullptr;
	rcPolyMeshDetail* dmesh = nullptr;
	auto fail = [&](const char* message)
	{
		log(RC_LOG_ERROR, "buildNavigation: %s", message);
		rcFreeHeightField(solid);
		rcFreeCompactHeightfield(chf);
		rcFreeContourSet(cset);
		rcFreePolyMesh(pmesh);
		rcFreePolyMeshDetail(dmesh);
		return false;
	};

	// Rasterize the input polygon soup
	solid = rcAllocHeightfield();
	if (!solid || !rcCreateHeightfield(this, *solid, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch))
	{
		return fail("Could not create solid heightfield.");
	}
	{
		std::vector<unsigned char> triareas(ntris, 0);
		rcMarkWalkableTriangles(this, cfg.walkableSlopeAngle, verts, nverts, tris, ntris, triareas.data());
		if (!rcRasterizeTriangles(this, verts, nverts, tris, triareas.data(), ntris, *solid, cfg.walkableClimb))
		{
			return fail("Could not rasterize triangles.");
		}
	}

	// Remove overhangs from the conservative rasterization and spans a character can't stand on
	rcFilterLowHangingWalkableObstacles(this, cfg.walkableClimb, *solid);
	rcFilterLedgeSpans(this, cfg.walkableHeight, cfg.walkableClimb, *solid);
	rcFilterWalkableLowHeightSpans(this, cfg.walkableHeight, *solid);

	chf = rcAllocCompactHeightfield();
	if (!chf || !rcBuildCompactHeightfield(this, cfg.walkableHeight, cfg.walkableClimb, *solid, *chf))
	{
		return fail("Could not build compact data.");
	}
	rcFreeHeightField(solid);
	solid = nullptr;

	if (!rcErodeWalkableArea(this, cfg.walkableRadius, *chf))
	{
		return fail("Could not erode.");
	}

	// Watershed partitioning: the nicest tessellation, the usual choice for precomputed navmeshes
	if (!rcBuildDistanceField(this, *chf))
	{
		return fail("Could not build distance field.");
	}
	if (!rcBuildRegions(this, *chf, 0, cfg.minRegionArea, cfg.mergeRegionArea))
	{
		return fail("Could not build watershed regions.");
	}

	cset = rcAllocContourSet();
	if (!cset || !rcBuildContours(this, *chf, cfg.maxSimplificationError, cfg.maxEdgeLen, *cset))
	{
		return fail("Could not create contours.");
	}

	pmesh = rcAllocPolyMesh();
	if (!pmesh || !rcBuildPolyMesh(this, *cset, cfg.maxVertsPerPoly, *pmesh))
	{
		return fail("Could not triangulate contours.");
	}

	dmesh = rcAllocPolyMeshDetail();
	if (!dmesh || !rcBuildPolyMeshDetail(this, *pmesh, *chf, cfg.detailSampleDist, cfg.detailSampleMaxError, *dmesh))
	{
		return fail("Could not build detail mesh.");
	}
	rcFreeCompactHeightfield(chf);
	chf = nullptr;
	rcFreeContourSet(cset);
	cset = nullptr;

	for (int i = 0; i < pmesh->npolys; ++i)
	{
		pmesh->areas[i] = 1;
		pmesh->flags[i] = 1;
	}

	dtNavMeshCreateParams params;
	memset(&params, 0, sizeof(params));
	params.verts = pmesh->verts;
	params.vertCount = pmesh->nverts;
	params.polys = pmesh->polys;
	params.polyAreas = pmesh->areas;
	params.polyFlags = pmesh->flags;
	params.polyCount = pmesh->npolys;
	params.nvp = pmesh->nvp;
	params.detailMeshes = dmesh->meshes;
	params.detailVerts = dmesh->verts;
	params.detailVertsCount = dmesh->nverts;
	params.detailTris = dmesh->tris;
	params.detailTriCount = dmesh->ntris;
	params.walkableHeight = settings.AgentHeight;
	params.walkableRadius = settings.AgentRadius;
	params.walkableClimb = settings.AgentMaxClimb;
	rcVcopy(params.bmin, pmesh->bmin);
	rcVcopy(params.bmax, pmesh->bmax);
	params.cs = cfg.cs;
	params.ch = cfg.ch;
	params.buildBvTree = true;

	unsigned char* navData = nullptr;
	int navDataSize = 0;
	if (!dtCreateNavMeshData(&params, &navData, &navDataSize))
	{
		// Detour indexes vertices with 16 bits, a single tile can't hold huge levels at a small cell size
		return fail("Could not build Detour navmesh (too many vertices? Make the bounds smaller or the cell size larger).");
	}
	// Within two voxels up or down: a vertex is at most a voxel off, a ledge or a floor above is farther
	SnapToSurface(navData, SurfaceHeights(input.Vertexes, input.Triangles, input.Min, input.Max), cfg.ch * 2.0f + 0.05f);
	const int vertexCount = pmesh->nverts;
	const int polygonCount = pmesh->npolys;
	rcFreePolyMesh(pmesh);
	rcFreePolyMeshDetail(dmesh);

	std::vector<unsigned char> dataCopy(navData, navData + navDataSize);
	if (!InitFromData(navData, navDataSize))
	{
		return false;
	}
	m_navData = std::move(dataCopy);
	m_hash = input.Hash;
	m_upToDate = true;

	stopTimer(RC_TIMER_TOTAL);
	log(RC_LOG_PROGRESS, ">> Polymesh: %d vertices  %d polygons", vertexCount, polygonCount);
	return true;
}

int NavigationManager::CreateAgent(GameObject* gameObject, const dtCrowdAgentParams& params)
{
	if (!HasNavMesh())
	{
		return -1;
	}
	Math::Vector3 currentPosition = GetClosestPoint(gameObject->GetWorldMatrix().GetPosition());
	return m_crowd->addAgent(currentPosition.Data(), &params);
}

void NavigationManager::RemoveAgent(int agentId)
{
	if (m_crowd && agentId >= 0)
	{
		m_crowd->removeAgent(agentId);
	}
}

const dtCrowdAgent* NavigationManager::GetAgentData(int agentId)
{
	if (m_crowd == nullptr || agentId < 0)
	{
		return nullptr;
	}
	const dtCrowdAgent* agent = m_crowd->getAgent(agentId);
	return agent && agent->active ? agent : nullptr;
}

bool NavigationManager::RequestTarget(const Math::Vector3& target, int agentId, Math::Vector3* snappedTarget)
{
	if (!HasNavMesh() || agentId < 0)
	{
		return false;
	}
	dtPolyRef targetRef = 0;
	dtQueryFilter filter;
	filter.setIncludeFlags(0xFFFF);  // Adjust according to your walkability flags
	filter.setExcludeFlags(0);       // Exclude nothing

	float halfExtents[3] = { 4.0f, 4.0f, 4.0f };
	float nearestPoint[3] = { target.x, target.y, target.z };

	m_navQuery->findNearestPoly(target.Data(), halfExtents, &filter, &targetRef, nearestPoint);
	if (targetRef == 0)
	{
		return false;
	}
	if (snappedTarget)
	{
		*snappedTarget = Math::Vector3(nearestPoint[0], nearestPoint[1], nearestPoint[2]);
	}
	return m_crowd->requestMoveTarget(agentId, targetRef, nearestPoint);
}

void NavigationManager::ResetTarget(int agentId)
{
	if (m_crowd && agentId >= 0)
	{
		m_crowd->resetMoveTarget(agentId);
	}
}

void NavigationManager::UpdateAgentParameters(int agentId, const dtCrowdAgentParams& params)
{
	if (m_crowd && agentId >= 0)
	{
		m_crowd->updateAgentParameters(agentId, &params);
	}
}

Math::Vector3 NavigationManager::GetClosestPoint(const Math::Vector3& point)
{
	if (!m_navQuery)
	{
		return point;
	}
	dtPolyRef ref = 0;
	dtQueryFilter filter;
	float halfExtents[3] = { 4.0f, 6.0f, 4.0f };
	float nearest[3] = { point.x, point.y, point.z };
	m_navQuery->findNearestPoly(point.Data(), halfExtents, &filter, &ref, nearest);
	if (ref == 0)
	{
		return point;
	}
	return Math::Vector3(nearest[0], nearest[1], nearest[2]);
}

bool NavigationManager::IsPointOnNavMesh(const Math::Vector3& point, float tolerance)
{
	if (!m_navQuery)
	{
		return false;
	}
	dtPolyRef ref = 0;
	dtQueryFilter filter;
	float halfExtents[3] = { tolerance, tolerance * 2.0f, tolerance };
	float nearest[3]{};
	m_navQuery->findNearestPoly(point.Data(), halfExtents, &filter, &ref, nearest);
	return ref != 0;
}

float NavigationManager::GetPathLength(const Math::Vector3& from, const Math::Vector3& to)
{
	if (!m_navQuery)
	{
		return -1.0f;
	}
	dtQueryFilter filter;
	const float halfExtents[3] = { 2.0f, 4.0f, 2.0f };
	dtPolyRef startRef = 0;
	dtPolyRef endRef = 0;
	float startPos[3]{};
	float endPos[3]{};
	m_navQuery->findNearestPoly(from.Data(), halfExtents, &filter, &startRef, startPos);
	m_navQuery->findNearestPoly(to.Data(), halfExtents, &filter, &endRef, endPos);
	if (startRef == 0 || endRef == 0)
	{
		return -1.0f;
	}
	constexpr int MaxPolys = 256;
	dtPolyRef polys[MaxPolys];
	int polyCount = 0;
	const dtStatus status = m_navQuery->findPath(startRef, endRef, startPos, endPos, &filter, polys, &polyCount, MaxPolys);
	// A partial path ends somewhere else, the point can't be reached
	if (dtStatusFailed(status) || polyCount == 0 || polys[polyCount - 1] != endRef)
	{
		return -1.0f;
	}
	float straight[MaxPolys * 3];
	int straightCount = 0;
	m_navQuery->findStraightPath(startPos, endPos, polys, polyCount, straight, nullptr, nullptr, &straightCount, MaxPolys);
	float length = 0.0f;
	for (int i = 1; i < straightCount; ++i)
	{
		const float dx = straight[i * 3] - straight[i * 3 - 3];
		const float dy = straight[i * 3 + 1] - straight[i * 3 - 2];
		const float dz = straight[i * 3 + 2] - straight[i * 3 - 1];
		length += sqrtf(dx * dx + dy * dy + dz * dz);
	}
	return length;
}

void NavigationManager::EnableDebugRender(bool enable)
{
	m_debugRender = enable;
}

bool NavigationManager::IsDebugRendering() const
{
	return m_debugRender;
}

float generateRandomFloat() {
	static std::random_device rd;
	static std::mt19937 gen(rd());
	static std::uniform_real_distribution<float> dis(0.0f, 1.0f);
	return dis(gen);
}

Math::Vector3 NavigationManager::GetRandomPointInRadius(const Math::Vector3& center, float radius)
{

	static std::random_device rd;                      // Uses hardware entropy source if available
	static std::mt19937 gen(rd());                     // Mersenne Twister engine seeded with rd
	static std::uniform_real_distribution<float> dis(0.0, 1.0); // Uniform distribution from 0 to 1


	if (!m_navQuery)
	{
		return center;
	}

	dtPolyRef startRef = 0;
	dtQueryFilter filter;
	filter.setIncludeFlags(0xFFFF);  // Adjust according to your walkability flags
	filter.setExcludeFlags(0);       // Exclude nothing

	float halfExtents[3] = { std::max(radius, 2.0f), 4.0f, std::max(radius, 2.0f) };
	float startPoint[3] = { center.x, center.y, center.z };

	m_navQuery->findNearestPoly(center.Data(), halfExtents, &filter, &startRef, startPoint);
	if (startRef == 0)
	{
		return center;
	}
	dtPolyRef randomRef = 0;

	float t[3]{};

	dtStatus status = m_navQuery->findRandomPointAroundCircle(startRef, startPoint, radius, &filter, generateRandomFloat, &randomRef, t);
	if (dtStatusFailed(status) || randomRef == 0)
	{
		return Math::Vector3(startPoint[0], startPoint[1], startPoint[2]);
	}

	return { t[0], t[1], t[2] };
}

void NavigationManager::InitCrowd()
{
	if (m_crowd)
	{
		dtFreeCrowd(m_crowd);
	}
	m_crowd = dtAllocCrowd();
	m_crowd->init(128, 2.0f, m_navMesh);
}

void NavigationManager::doLog(const rcLogCategory category, const char* msg, const int len)
{
	switch (category)
	{
	case RC_LOG_PROGRESS:
		Logger::Info(msg);
		break;	
	case RC_LOG_WARNING:
		Logger::Info(msg);
		break;
	case RC_LOG_ERROR:
		Logger::Error(msg);
		break;
	default:
		break;
	}
}
