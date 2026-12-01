#include "TreeCutting.h"
#include "PhysXManager.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "MeshComponent.h"
#include "TerrainComponent.h"
#include "GrabbableComponent.h"
#include "ComponentFactory.h"
#include "Model.h"
#include "Mesh.h"
#include "DefaultMaterial.h"
#include "ResourceManager.h"
#include "iPhysics.h"
#include "iRender.h"
#include "Logger.h"
#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <numeric>
#include <unordered_map>
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#endif

using namespace physx;

namespace TreeCutting
{
	// A branch as the tree generator drew it: one tube of rings (TreeGen's AddTube), RingSize vertices per ring with
	// the seam vertex last. Model units (the tree at scale 1)
	struct Branch
	{
		int FirstVertex = 0;
		int RingSize = 0;
		int Rings = 0;
		std::vector<PxVec3> Centers;
		std::vector<float> Radii;
		std::vector<float> Arc;	// Length along the branch at each ring
		int Parent = -1;
		float ParentArc = 0.0f; // Where along the parent it grows out
		std::vector<int> Children;
		std::vector<int> Cards; // Sorted by Arc
		float Length() const { return Arc.back(); }
	};

	// A leaf or needle card of the leaves mesh, belongs to the nearest branch
	struct Card
	{
		int FirstVertex = 0;
		int VertexCount = 0;
		int FirstIndex = 0;
		int IndexCount = 0;
		int Branch = -1;
		float Arc = 0.0f;
	};

	struct TreeStructure
	{
		std::weak_ptr<Model> Source;
		bool Valid = false;
		std::shared_ptr<Mesh> Bark;
		std::shared_ptr<Mesh> Leaves;
		std::vector<Branch> Branches;
		std::vector<Card> Cards;
		int Trunk = -1;
		float WindingSign = 1.0f; // Sign of dot(cross(c - a, b - a), normal) of the bark's triangles
		// The model's materials without wind or LOD fading (a piece is LOD 0 geometry with its own pose), and a lighter
		// bark for the cut faces
		std::shared_ptr<DefaultMaterial> BarkMaterial;
		std::shared_ptr<DefaultMaterial> LeafMaterial;
		std::shared_ptr<DefaultMaterial> CapMaterial;
	};

	struct FelledTree
	{
		std::shared_ptr<TreeStructure> Structure;
		std::string Name;
		float Scale = 1.0f;
		uint32_t Group = 0;			// Simulation filter word2 (CustomFilterShader), the pieces of one tree pick their pairs
		std::vector<char> Jointed;	// Per branch: a main branch with its own body on a joint
		std::vector<char> Removed;	// Per branch: a thin main branch at the top, dropped when felled (TopBranchCull)
		float TopTrim = -1.0f;		// Model units along the trunk: above here the trunk is dropped too, < 0 = not
	};

	Settings& GetSettings()
	{
		static Settings settings;
		return settings;
	}
}

namespace
{
	using namespace TreeCutting;

	constexpr float Pi = 3.14159265f;
	constexpr uint32_t TrunkBit = 1;
	constexpr uint32_t BranchBit = 2;

	std::vector<TreePieceComponent*>& Pieces()
	{
		static std::vector<TreePieceComponent*> pieces;
		return pieces;
	}

	PxVec3 ToPx(const Math::Vector3& v) { return PxVec3(v.x, v.y, v.z); }
	Math::Vector3 ToMath(const PxVec3& v) { return Math::Vector3(v.x, v.y, v.z); }

	Math::Matrix ToMatrix(const PxTransform& transform)
	{
		const PxMat44 matrix(transform);
		Math::Matrix result;
		static_assert(sizeof(PxMat44) == sizeof(result.data), "Matrix and PxMat44 must have the same layout");
		std::memcpy(result.data, &matrix, sizeof(PxMat44));
		return result;
	}

	// Rigid pose and uniform scale of a world matrix, false for mirrored or degenerate ones
	bool Decompose(const Math::Matrix& world, PxTransform& pose, float& scale)
	{
		PxMat44 m;
		std::memcpy(&m, world.data, sizeof(PxMat44));
		PxVec3 axes[3] = { m.column0.getXYZ(), m.column1.getXYZ(), m.column2.getXYZ() };
		float lengths[3];
		for (int i = 0; i < 3; i++)
		{
			lengths[i] = axes[i].magnitude();
			if (lengths[i] < 1e-5f)
			{
				return false;
			}
			axes[i] /= lengths[i];
		}
		if (axes[0].cross(axes[1]).dot(axes[2]) <= 0.0f)
		{
			return false;
		}
		scale = (lengths[0] + lengths[1] + lengths[2]) / 3.0f;
		pose = PxTransform(m.getPosition(), PxQuat(PxMat33(axes[0], axes[1], axes[2])).getNormalized());
		return true;
	}

	PxVec3 Perpendicular(const PxVec3& v)
	{
		const PxVec3 helper = std::fabs(v.y) < 0.95f ? PxVec3(0.0f, 1.0f, 0.0f) : PxVec3(1.0f, 0.0f, 0.0f);
		return v.cross(helper).getNormalized();
	}

	// Closest point of segment ab to p: parameter 0..1
	float ClosestOnSegment(const PxVec3& a, const PxVec3& b, const PxVec3& p)
	{
		const PxVec3 ab = b - a;
		const float length = ab.magnitudeSquared();
		return length > 1e-12f ? std::clamp((p - a).dot(ab) / length, 0.0f, 1.0f) : 0.0f;
	}

	struct DisjointSet
	{
		std::vector<int> Parent;
		explicit DisjointSet(size_t count) : Parent(count) { std::iota(Parent.begin(), Parent.end(), 0); }
		int Find(int i)
		{
			while (Parent[i] != i)
			{
				Parent[i] = Parent[Parent[i]];
				i = Parent[i];
			}
			return i;
		}
		void Union(int a, int b)
		{
			a = Find(a);
			b = Find(b);
			if (a != b)
			{
				Parent[std::max(a, b)] = std::min(a, b);
			}
		}
	};

	// Connected parts of a mesh: vertex range and the first / last triangle of each, in index order
	struct Island
	{
		int MinVertex = INT_MAX;
		int MaxVertex = -1;
		int FirstTriangle = -1;
		int LastTriangle = -1;
		int Triangles = 0;
	};
	std::vector<Island> FindIslands(const Mesh& mesh)
	{
		const auto& indices = mesh.indices32;
		DisjointSet sets(mesh.vertexes.size());
		const size_t triangles = indices.size() / 3;
		for (size_t t = 0; t < triangles; t++)
		{
			sets.Union(indices[t * 3], indices[t * 3 + 1]);
			sets.Union(indices[t * 3], indices[t * 3 + 2]);
		}
		std::unordered_map<int, int> islandOf;
		std::vector<Island> islands;
		for (size_t t = 0; t < triangles; t++)
		{
			const int root = sets.Find(indices[t * 3]);
			auto [it, added] = islandOf.emplace(root, static_cast<int>(islands.size()));
			if (added)
			{
				islands.emplace_back();
				islands.back().FirstTriangle = static_cast<int>(t);
			}
			Island& island = islands[it->second];
			island.LastTriangle = static_cast<int>(t);
			island.Triangles++;
			for (int k = 0; k < 3; k++)
			{
				const int v = static_cast<int>(indices[t * 3 + k]);
				island.MinVertex = std::min(island.MinVertex, v);
				island.MaxVertex = std::max(island.MaxVertex, v);
			}
		}
		return islands;
	}

	// Branch segments in a grid of 1 model unit cells, for the nearest branch of a point
	struct SegmentGrid
	{
		static constexpr float Cell = 1.0f;
		std::unordered_map<int64_t, std::vector<std::pair<int, int>>> Cells; // branch, segment

		static int64_t Key(int x, int y, int z)
		{
			return (static_cast<int64_t>(x + 32768) << 40) | (static_cast<int64_t>(y + 32768) << 20) | static_cast<int64_t>(z + 32768);
		}
		void Add(const std::vector<Branch>& branches)
		{
			for (int b = 0; b < static_cast<int>(branches.size()); b++)
			{
				const Branch& branch = branches[b];
				for (int i = 0; i + 1 < branch.Rings; i++)
				{
					const PxVec3 low = branch.Centers[i].minimum(branch.Centers[i + 1]);
					const PxVec3 high = branch.Centers[i].maximum(branch.Centers[i + 1]);
					for (int x = static_cast<int>(std::floor(low.x / Cell)); x <= static_cast<int>(std::floor(high.x / Cell)); x++)
						for (int y = static_cast<int>(std::floor(low.y / Cell)); y <= static_cast<int>(std::floor(high.y / Cell)); y++)
							for (int z = static_cast<int>(std::floor(low.z / Cell)); z <= static_cast<int>(std::floor(high.z / Cell)); z++)
							{
								Cells[Key(x, y, z)].emplace_back(b, i);
							}
				}
			}
		}
		// Nearest segment (to the axis) of a branch that accept(branch) allows, within about a cell. False if none
		template<typename Accept>
		bool Nearest(const std::vector<Branch>& branches, const PxVec3& p, Accept accept, int& bestBranch, float& bestArc) const
		{
			float best = FLT_MAX;
			const int cx = static_cast<int>(std::floor(p.x / Cell));
			const int cy = static_cast<int>(std::floor(p.y / Cell));
			const int cz = static_cast<int>(std::floor(p.z / Cell));
			for (int x = cx - 1; x <= cx + 1; x++)
				for (int y = cy - 1; y <= cy + 1; y++)
					for (int z = cz - 1; z <= cz + 1; z++)
					{
						auto it = Cells.find(Key(x, y, z));
						if (it == Cells.end())
						{
							continue;
						}
						for (const auto& [b, i] : it->second)
						{
							if (!accept(b))
							{
								continue;
							}
							const Branch& branch = branches[b];
							const float t = ClosestOnSegment(branch.Centers[i], branch.Centers[i + 1], p);
							const float distance = (branch.Centers[i] + (branch.Centers[i + 1] - branch.Centers[i]) * t - p).magnitudeSquared();
							if (distance < best)
							{
								best = distance;
								bestBranch = b;
								bestArc = branch.Arc[i] + (branch.Arc[i + 1] - branch.Arc[i]) * t;
							}
						}
					}
			return best < FLT_MAX;
		}
	};

	template<typename Accept>
	bool NearestAnywhere(const std::vector<Branch>& branches, const PxVec3& p, Accept accept, int& bestBranch, float& bestArc)
	{
		float best = FLT_MAX;
		for (int b = 0; b < static_cast<int>(branches.size()); b++)
		{
			if (!accept(b))
			{
				continue;
			}
			const Branch& branch = branches[b];
			for (int i = 0; i + 1 < branch.Rings; i++)
			{
				const float t = ClosestOnSegment(branch.Centers[i], branch.Centers[i + 1], p);
				const float distance = (branch.Centers[i] + (branch.Centers[i + 1] - branch.Centers[i]) * t - p).magnitudeSquared();
				if (distance < best)
				{
					best = distance;
					bestBranch = b;
					bestArc = branch.Arc[i] + (branch.Arc[i + 1] - branch.Arc[i]) * t;
				}
			}
		}
		return best < FLT_MAX;
	}

	std::shared_ptr<DefaultMaterial> StillMaterial(const std::shared_ptr<DefaultMaterial>& source)
	{
		if (!source)
		{
			return nullptr;
		}
		auto material = DefaultMaterial::CreateInstance(source);
		auto& parameters = material->GetShaderParameters();
		parameters["TrunkBend"] = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		parameters["BranchSway"] = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		parameters["LeafFlutter"] = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		// x = 0 turns LodFade off: a piece is LOD 0 only, it would dither away past the first LOD's distance
		parameters["LodDistances"] = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		return material;
	}

	std::shared_ptr<TreeStructure> BuildStructure(const std::shared_ptr<Model>& model)
	{
		auto structure = std::make_shared<TreeStructure>();
		structure->Source = model;
		if (!model || !model->HasLods())
		{
			return structure;
		}
		// LOD 0 as TreeGen's MakeRoot makes it: bark (material 0) and leaves (material 1), no transforms
		for (const SubMesh& subMesh : model->m_root.m_submeshes)
		{
			if (subMesh.m_mesh && subMesh.m_materialIndex == 0)
			{
				structure->Bark = subMesh.m_mesh;
			}
			else if (subMesh.m_mesh && subMesh.m_materialIndex == 1)
			{
				structure->Leaves = subMesh.m_mesh;
			}
		}
		const std::shared_ptr<Mesh>& bark = structure->Bark;
		if (!bark || bark->indices32.size() < 6 || bark->vertexes.empty())
		{
			return structure;
		}
		const auto& vertices = bark->vertexes;
		const auto& indices = bark->indices32;

		// ---- Branches: every island of the bark is one tube
		int rejected = 0;
		for (const Island& island : FindIslands(*bark))
		{
			const int a = static_cast<int>(indices[island.FirstTriangle * 3]);
			const int ring = static_cast<int>(indices[island.FirstTriangle * 3 + 1]) - a;
			const int count = island.MaxVertex - island.MinVertex + 1;
			if (a != island.MinVertex || ring < 4 || count % ring != 0 || count / ring < 2)
			{
				rejected++;
				continue;
			}
			Branch branch;
			branch.FirstVertex = island.MinVertex;
			branch.RingSize = ring;
			branch.Rings = count / ring;
			for (int r = 0; r < branch.Rings; r++)
			{
				PxVec3 center(0.0f);
				const int sides = ring - 1; // The last vertex repeats the first (texture seam)
				for (int j = 0; j < sides; j++)
				{
					center += ToPx(vertices[branch.FirstVertex + r * ring + j].position);
				}
				center /= static_cast<float>(sides);
				float radius = 0.0f;
				for (int j = 0; j < sides; j++)
				{
					radius += (ToPx(vertices[branch.FirstVertex + r * ring + j].position) - center).magnitude();
				}
				branch.Centers.push_back(center);
				branch.Radii.push_back(radius / sides);
				branch.Arc.push_back(r == 0 ? 0.0f : branch.Arc.back() + (center - branch.Centers[r - 1]).magnitude());
			}
			if (branch.Length() > 1e-4f)
			{
				structure->Branches.push_back(std::move(branch));
			}
		}
		auto& branches = structure->Branches;
		if (branches.empty() || rejected > static_cast<int>(branches.size()) / 10)
		{
			return structure;
		}
		{
			const PxVec3 a = ToPx(vertices[indices[0]].position);
			const PxVec3 c = ToPx(vertices[indices[1]].position);
			const PxVec3 b = ToPx(vertices[indices[2]].position);
			structure->WindingSign = (c - a).cross(b - a).dot(ToPx(vertices[indices[0]].normal)) >= 0.0f ? 1.0f : -1.0f;
		}

		// ---- The trunk is the thickest, every other branch grows out of the nearest thicker one
		structure->Trunk = 0;
		for (int b = 1; b < static_cast<int>(branches.size()); b++)
		{
			if (branches[b].Radii[0] > branches[structure->Trunk].Radii[0])
			{
				structure->Trunk = b;
			}
		}
		SegmentGrid grid;
		grid.Add(branches);
		for (int b = 0; b < static_cast<int>(branches.size()); b++)
		{
			if (b == structure->Trunk)
			{
				continue;
			}
			// Strictly thicker (ties by index), so there are no loops
			auto thicker = [&](int other)
			{
				return other != b && (branches[other].Radii[0] > branches[b].Radii[0] || (branches[other].Radii[0] == branches[b].Radii[0] && other < b));
			};
			int parent = -1;
			float arc = 0.0f;
			if (!grid.Nearest(branches, branches[b].Centers[0], thicker, parent, arc))
			{
				NearestAnywhere(branches, branches[b].Centers[0], thicker, parent, arc);
			}
			if (parent < 0)
			{
				parent = structure->Trunk;
				arc = 0.0f;
			}
			branches[b].Parent = parent;
			branches[b].ParentArc = arc;
			branches[parent].Children.push_back(b);
		}

		// ---- Leaf cards: islands of the leaves mesh, given to the branch nearest to their base
		if (structure->Leaves && !structure->Leaves->indices32.empty())
		{
			const auto& leafVertices = structure->Leaves->vertexes;
			for (const Island& island : FindIslands(*structure->Leaves))
			{
				Card card;
				card.FirstVertex = island.MinVertex;
				card.VertexCount = island.MaxVertex - island.MinVertex + 1;
				card.FirstIndex = island.FirstTriangle * 3;
				card.IndexCount = (island.LastTriangle - island.FirstTriangle + 1) * 3;
				if (card.IndexCount != island.Triangles * 3)
				{
					continue; // Not one run of triangles, not a card as the generator writes them
				}
				const PxVec3 base = card.VertexCount > 1
					? (ToPx(leafVertices[card.FirstVertex].position) + ToPx(leafVertices[card.FirstVertex + 1].position)) * 0.5f
					: ToPx(leafVertices[card.FirstVertex].position);
				auto any = [](int) { return true; };
				if (!grid.Nearest(branches, base, any, card.Branch, card.Arc))
				{
					NearestAnywhere(branches, base, any, card.Branch, card.Arc);
				}
				if (card.Branch >= 0)
				{
					branches[card.Branch].Cards.push_back(static_cast<int>(structure->Cards.size()));
					structure->Cards.push_back(card);
				}
			}
			for (Branch& branch : branches)
			{
				std::sort(branch.Cards.begin(), branch.Cards.end(), [&](int x, int y) { return structure->Cards[x].Arc < structure->Cards[y].Arc; });
			}
		}

		auto& materials = model->GetMaterials();
		structure->BarkMaterial = StillMaterial(materials.size() > 0 ? materials[0] : nullptr);
		structure->LeafMaterial = StillMaterial(materials.size() > 1 ? materials[1] : nullptr);
		structure->CapMaterial = StillMaterial(materials.size() > 0 ? materials[0] : nullptr);
		if (structure->CapMaterial)
		{
			// Light wood: the bark brightened towards yellow, no moss (vegetation shader)
			structure->CapMaterial->GetShaderParameters()["MossAmount"] = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
			Math::Vector4& color = structure->CapMaterial->GetMaterialSettings().Color;
			color = Math::Vector4(std::min(color.x * 2.0f, 2.0f), std::min(color.y * 1.7f, 2.0f), std::min(color.z * 1.25f, 2.0f), color.w);
		}
		structure->Valid = structure->BarkMaterial != nullptr;
		Logger::Info("Tree cutting: {} has {} branches and {} leaf cards", model->GetFilename(), branches.size(), structure->Cards.size());
		return structure;
	}

	std::shared_ptr<TreeStructure> GetStructure(const std::shared_ptr<Model>& model)
	{
		static std::mutex mutex;
		static std::unordered_map<const Model*, std::shared_ptr<TreeStructure>> cache;
		if (!model)
		{
			return nullptr;
		}
		std::lock_guard<std::mutex> lock(mutex);
		auto& entry = cache[model.get()];
		if (!entry || entry->Source.lock() != model)
		{
			entry = BuildStructure(model);
		}
		return entry;
	}

	// ---- Along a branch

	// Ring index and blend at a length along the branch
	void RingAt(const Branch& branch, float arc, int& ring, float& blend)
	{
		if (arc <= 0.0f)
		{
			ring = 0;
			blend = 0.0f;
			return;
		}
		if (arc >= branch.Length())
		{
			ring = branch.Rings - 1;
			blend = 0.0f;
			return;
		}
		const auto it = std::upper_bound(branch.Arc.begin(), branch.Arc.end(), arc);
		ring = std::clamp(static_cast<int>(it - branch.Arc.begin()) - 1, 0, branch.Rings - 2);
		const float span = branch.Arc[ring + 1] - branch.Arc[ring];
		blend = span > 1e-6f ? std::clamp((arc - branch.Arc[ring]) / span, 0.0f, 1.0f) : 0.0f;
	}
	PxVec3 CenterAt(const Branch& branch, float arc)
	{
		int ring;
		float blend;
		RingAt(branch, arc, ring, blend);
		return blend > 0.0f ? branch.Centers[ring] + (branch.Centers[ring + 1] - branch.Centers[ring]) * blend : branch.Centers[ring];
	}
	float RadiusAt(const Branch& branch, float arc)
	{
		int ring;
		float blend;
		RingAt(branch, arc, ring, blend);
		return blend > 0.0f ? branch.Radii[ring] + (branch.Radii[ring + 1] - branch.Radii[ring]) * blend : branch.Radii[ring];
	}
	PxVec3 DirectionAt(const Branch& branch, float arc)
	{
		int ring;
		float blend;
		RingAt(branch, arc, ring, blend);
		const int i = std::min(ring, branch.Rings - 2);
		return (branch.Centers[i + 1] - branch.Centers[i]).getNormalized();
	}

	// Nearest point of the branch's axis between start and end: how far p is outside the bark (model units, negative
	// inside) and the length along the branch there
	bool NearestOnBranch(const Branch& branch, float start, float end, const PxVec3& p, float& arc, float& outside)
	{
		outside = FLT_MAX;
		for (int i = 0; i + 1 < branch.Rings; i++)
		{
			const float a0 = std::max(branch.Arc[i], start);
			const float a1 = std::min(branch.Arc[i + 1], end);
			if (a1 < a0)
			{
				continue;
			}
			const PxVec3 p0 = CenterAt(branch, a0);
			const PxVec3 p1 = CenterAt(branch, a1);
			const float t = ClosestOnSegment(p0, p1, p);
			const float at = a0 + (a1 - a0) * t;
			const float distance = (p0 + (p1 - p0) * t - p).magnitude() - RadiusAt(branch, at);
			if (distance < outside)
			{
				outside = distance;
				arc = at;
			}
		}
		return outside < FLT_MAX;
	}

	uint32_t StillColor(uint32_t color)
	{
		// Keep occlusion (r) and phase (a), no sway (g) or flutter (b)
		return color & 0xFF0000FFu;
	}

	Mesh::Vertex Blend(const Mesh::Vertex& a, const Mesh::Vertex& b, float t)
	{
		if (t <= 0.0f)
		{
			return a;
		}
		auto lerp3 = [t](const Math::Vector3& x, const Math::Vector3& y)
		{
			return Math::Vector3(x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t);
		};
		Mesh::Vertex v = a;
		v.position = lerp3(a.position, b.position);
		v.normal = lerp3(a.normal, b.normal);
		v.tangent = lerp3(a.tangent, b.tangent);
		v.uv = Math::Vector2(a.uv.x + (b.uv.x - a.uv.x) * t, a.uv.y + (b.uv.y - a.uv.y) * t);
		return v;
	}
}

// Everything that builds and changes pieces, a friend of TreePieceComponent
class TreeCutter
{
public:
	using Part = TreePieceComponent::Part;

	static std::shared_ptr<FelledTree> MakeTree(const std::shared_ptr<TreeStructure>& structure, float scale, const std::string& name)
	{
		static uint32_t nextGroup = 0;
		auto tree = std::make_shared<FelledTree>();
		tree->Structure = structure;
		tree->Scale = scale;
		tree->Name = name;
		// Ragdolls count up from 1, trees from the top bit down
		tree->Group = 0x40000000u + (++nextGroup & 0x3FFFFFFFu);
		const Settings& settings = GetSettings();
		tree->Jointed.assign(structure->Branches.size(), 0);
		tree->Removed.assign(structure->Branches.size(), 0);
		float thickest = 0.0f;
		for (int b : structure->Branches[structure->Trunk].Children)
		{
			thickest = std::max(thickest, structure->Branches[b].Radii[0]);
		}
		for (int b = 0; b < static_cast<int>(structure->Branches.size()); b++)
		{
			const Branch& branch = structure->Branches[b];
			tree->Jointed[b] = branch.Parent == structure->Trunk && branch.Radii[0] * scale >= settings.MinBranchRadius;
			// The thinnest main branches (the top of the crown) and the trunk above the lowest of them are dropped
			if (branch.Parent == structure->Trunk && branch.Radii[0] < thickest * std::max(settings.TopBranchCull, 0.0f))
			{
				tree->Removed[b] = 1;
				tree->TopTrim = tree->TopTrim < 0.0f ? branch.ParentArc : std::min(tree->TopTrim, branch.ParentArc);
			}
		}
		return tree;
	}

	// Every branch growing out of branch (whole), without the jointed main branches
	static void CollectSubtree(const FelledTree& tree, int branch, std::vector<Part>& parts)
	{
		for (int child : tree.Structure->Branches[branch].Children)
		{
			if (tree.Jointed[child] || tree.Removed[child])
			{
				continue;
			}
			parts.push_back({ child, 0.0f, tree.Structure->Branches[child].Length() });
			CollectSubtree(tree, child, parts);
		}
	}

	// Splits parts at parts[k] (length s along its branch): a keeps parts[0] and the cut part up to s, b starts at s
	// with what grows out of the cut part beyond s
	static void Split(const FelledTree& tree, const std::vector<Part>& parts, size_t k, float s, std::vector<Part>& a, std::vector<Part>& b)
	{
		const auto& branches = tree.Structure->Branches;
		const int cut = parts[k].Branch;
		a.clear();
		b.clear();
		b.push_back({ cut, s, parts[k].End });
		for (size_t i = 0; i < parts.size(); i++)
		{
			Part part = parts[i];
			if (i == k)
			{
				part.End = s;
				a.push_back(part);
				continue;
			}
			bool beyond = false;
			for (int child = part.Branch, up = branches[child].Parent; up >= 0; child = up, up = branches[up].Parent)
			{
				if (up == cut)
				{
					beyond = branches[child].ParentArc >= s;
					break;
				}
			}
			(beyond ? b : a).push_back(part);
		}
	}

	// ---- Geometry: the parts in the piece's space (tree space at the tree's scale, minus offset)

	static void AddCap(Mesh& caps, const TreeStructure& structure, const Branch& branch, int ring, float blend, const PxVec3& normal, float scale, const PxVec3& offset)
	{
		const auto& source = structure.Bark->vertexes;
		const int sides = branch.RingSize - 1;
		const PxVec3 center = (blend > 0.0f ? branch.Centers[ring] + (branch.Centers[ring + 1] - branch.Centers[ring]) * blend : branch.Centers[ring]) * scale - offset;
		const PxVec3 t1 = Perpendicular(normal);
		const PxVec3 t2 = normal.cross(t1);
		const float uvScale = 1.0f / 0.6f; // The texture spans 60 cm
		const uint32_t first = static_cast<uint32_t>(caps.vertexes.size());
		auto add = [&](const PxVec3& position)
		{
			Mesh::Vertex vertex{};
			vertex.position = ToMath(position);
			vertex.normal = ToMath(normal);
			vertex.tangent = ToMath(t1);
			const PxVec3 d = position - center;
			vertex.uv = Math::Vector2(0.5f + d.dot(t1) * uvScale, 0.5f + d.dot(t2) * uvScale);
			vertex.color = 0xFF0000FFu; // No occlusion
			caps.vertexes.push_back(vertex);
		};
		add(center);
		for (int j = 0; j < sides; j++)
		{
			const int i0 = branch.FirstVertex + ring * branch.RingSize + j;
			const int i1 = blend > 0.0f ? i0 + branch.RingSize : i0;
			add(ToPx(Blend(source[i0], source[i1], blend).position) * scale - offset);
		}
		// The bark's winding for a face looking along normal
		const PxVec3 p0 = ToPx(caps.vertexes[first + 1].position);
		const PxVec3 p1 = ToPx(caps.vertexes[first + 2].position);
		const bool flip = (p0 - center).cross(p1 - center).dot(normal) * structure.WindingSign < 0.0f;
		for (int j = 0; j < sides; j++)
		{
			const uint32_t v0 = first + 1 + j;
			const uint32_t v1 = first + 1 + (j + 1) % sides;
			if (flip)
			{
				caps.indices32.insert(caps.indices32.end(), { first, v1, v0 });
			}
			else
			{
				caps.indices32.insert(caps.indices32.end(), { first, v0, v1 });
			}
		}
	}

	static std::shared_ptr<Model> BuildModel(const FelledTree& tree, const std::vector<Part>& parts, const PxVec3& offset)
	{
		const TreeStructure& structure = *tree.Structure;
		const float scale = tree.Scale;
		auto bark = std::make_shared<Mesh>("Bark");
		auto leaves = std::make_shared<Mesh>("Leaves");
		auto caps = std::make_shared<Mesh>("Cut");
		const auto& source = structure.Bark->vertexes;
		auto transform = [&](Mesh::Vertex v)
		{
			v.position = ToMath(ToPx(v.position) * scale - offset);
			v.normal = v.normal.GetNormal();
			v.tangent = v.tangent.GetNormal(); // The generator keeps the LOD in its length
			v.color = StillColor(v.color);
			return v;
		};

		for (size_t p = 0; p < parts.size(); p++)
		{
			const Part& part = parts[p];
			const Branch& branch = structure.Branches[part.Branch];
			const float length = branch.Length();
			const bool cutStart = part.Start > 1e-4f;
			const bool cutEnd = part.End < length - 1e-4f;
			// Each side of a cut is drawn half the saw gap short of it, so the halves show a gap (at least 2 cm stays)
			const float gap = std::max(GetSettings().CutGap, 0.0f) * 0.5f / scale;
			float drawStart = cutStart ? part.Start + gap : part.Start;
			float drawEnd = cutEnd ? part.End - gap : part.End;
			if (drawEnd - drawStart < 0.02f / scale)
			{
				const float middle = (part.Start + part.End) * 0.5f;
				drawStart = cutStart ? std::max(part.Start, middle - 0.01f / scale) : part.Start;
				drawEnd = cutEnd ? std::min(part.End, middle + 0.01f / scale) : part.End;
			}

			// Rings: the cut ones blended between their neighbours, the ones between as they are
			std::vector<std::pair<int, float>> stations;
			int ring;
			float blend;
			RingAt(branch, drawStart, ring, blend);
			stations.emplace_back(ring, blend);
			const int startRing = ring;
			RingAt(branch, drawEnd, ring, blend);
			const int endRing = ring;
			const float endBlend = blend;
			for (int r = startRing + 1; r <= endRing; r++)
			{
				if (branch.Arc[r] > drawStart + 1e-4f && branch.Arc[r] < drawEnd - 1e-4f)
				{
					stations.emplace_back(r, 0.0f);
				}
			}
			if (cutEnd || stations.back().first != endRing)
			{
				stations.emplace_back(endRing, endBlend);
			}
			if (stations.size() >= 2)
			{
				const uint32_t first = static_cast<uint32_t>(bark->vertexes.size());
				const uint32_t ringSize = static_cast<uint32_t>(branch.RingSize);
				for (const auto& [r, t] : stations)
				{
					for (int j = 0; j < branch.RingSize; j++)
					{
						const int i0 = branch.FirstVertex + r * branch.RingSize + j;
						const int i1 = t > 0.0f ? i0 + branch.RingSize : i0;
						bark->vertexes.push_back(transform(Blend(source[i0], source[i1], t)));
					}
				}
				for (uint32_t n = 0; n + 1 < stations.size(); n++)
				{
					for (uint32_t j = 0; j + 1 < ringSize; j++)
					{
						const uint32_t a = first + n * ringSize + j;
						const uint32_t b = a + 1;
						const uint32_t c = a + ringSize;
						const uint32_t d = c + 1;
						bark->indices32.insert(bark->indices32.end(), { a, c, b, b, c, d });
					}
				}
			}

			// Cut faces, and the base of a main branch (hidden in the trunk until it breaks off)
			if (p == 0 && (cutStart || part.Branch != structure.Trunk))
			{
				RingAt(branch, drawStart, ring, blend);
				AddCap(*caps, structure, branch, ring, blend, -DirectionAt(branch, drawStart), scale, offset);
			}
			if (cutEnd)
			{
				RingAt(branch, drawEnd, ring, blend);
				AddCap(*caps, structure, branch, ring, blend, DirectionAt(branch, drawEnd), scale, offset);
			}

			// Leaves along the part
			if (structure.Leaves)
			{
				const auto& leafSource = structure.Leaves->vertexes;
				const auto& leafIndices = structure.Leaves->indices32;
				for (int c : branch.Cards)
				{
					const Card& card = structure.Cards[c];
					if (card.Arc < part.Start || (cutEnd && card.Arc >= part.End))
					{
						continue;
					}
					const uint32_t first = static_cast<uint32_t>(leaves->vertexes.size());
					for (int v = 0; v < card.VertexCount; v++)
					{
						leaves->vertexes.push_back(transform(leafSource[card.FirstVertex + v]));
					}
					for (int i = 0; i < card.IndexCount; i++)
					{
						leaves->indices32.push_back(first + leafIndices[card.FirstIndex + i] - static_cast<uint32_t>(card.FirstVertex));
					}
				}
			}
		}

		auto model = std::make_shared<Model>();
		model->m_filename = tree.Name + " piece";
		model->GetMaterials() = { structure.BarkMaterial, structure.LeafMaterial ? structure.LeafMaterial : structure.BarkMaterial, structure.CapMaterial ? structure.CapMaterial : structure.BarkMaterial };
		const std::shared_ptr<Mesh> meshes[3] = { bark, leaves, caps };
		for (uint8_t i = 0; i < 3; i++)
		{
			if (meshes[i]->indices32.empty())
			{
				continue;
			}
			meshes[i]->CalculateBoundingBox();
			meshes[i]->CreateVertexAndIndexBuffer(Render::GetDevice());
			SubMesh subMesh;
			subMesh.m_mesh = meshes[i];
			subMesh.m_materialIndex = i;
			model->m_root.m_submeshes.push_back(subMesh);
		}
		model->CalculateBoundingBox();
		return model;
	}

	// ---- Physics

	static void AddCapsules(PxRigidActor& actor, const FelledTree& tree, const Branch& branch, float start, float end, bool insetStart, bool insetEnd,
		int segments, const PxVec3& offset, const PxFilterData& simulation, int& shapes)
	{
		const float scale = tree.Scale;
		PxMaterial* material = PhysXManager::GetInstance()->GetDefaultMaterial();
		PxFilterData query;
		query.word0 = 1; // Game ray casts
		for (int s = 0; s < segments && shapes < 32; s++)
		{
			const float a0 = start + (end - start) * s / segments;
			const float a1 = start + (end - start) * (s + 1) / segments;
			PxVec3 p0 = CenterAt(branch, a0) * scale - offset;
			PxVec3 p1 = CenterAt(branch, a1) * scale - offset;
			const float radius = std::max((RadiusAt(branch, a0) + RadiusAt(branch, a1)) * 0.5f * scale * 0.95f, 0.01f);
			PxVec3 axis = p1 - p0;
			const float length = axis.magnitude();
			axis = length > 1e-5f ? axis / length : DirectionAt(branch, a0);
			// The rounded ends stay inside a cut, so the halves of a cut don't start overlapping
			if (insetStart && s == 0)
			{
				p0 += axis * std::min(radius, length * 0.5f);
			}
			if (insetEnd && s == segments - 1)
			{
				p1 -= axis * std::min(radius, length * 0.5f);
			}
			const float halfHeight = std::max((p1 - p0).magnitude() * 0.5f, 0.001f);
			PxShape* shape = PxRigidActorExt::createExclusiveShape(actor, PxCapsuleGeometry(radius, halfHeight), *material);
			if (!shape)
			{
				continue;
			}
			// PhysX capsules lie along x
			shape->setLocalPose(PxTransform((p0 + p1) * 0.5f, PxShortestRotation(PxVec3(1.0f, 0.0f, 0.0f), axis)));
			shape->setQueryFilterData(query);
			shape->setSimulationFilterData(simulation);
			shapes++;
		}
	}

	// Logs: prisms with an uneven seven sided outline instead of capsules. A round log rolls down any slope, this one
	// has to tip over an edge and settles (with RollingResistance). The outline is the same for every segment and every
	// piece of a branch (seeded by the branch, built in tree space), so cut halves still match
	static void AddPrisms(PxRigidActor& actor, const FelledTree& tree, int branchIndex, float start, float end, bool insetStart, bool insetEnd,
		int segments, const PxVec3& offset, const PxFilterData& simulation, int& shapes)
	{
		constexpr int Sides = 7;
		const Branch& branch = tree.Structure->Branches[branchIndex];
		const float scale = tree.Scale;
		PhysXManager* physX = PhysXManager::GetInstance();
		PxMaterial* material = physX->GetDefaultMaterial();
		PxFilterData query;
		query.word0 = 1; // Game ray casts
		float angles[Sides];
		float factors[Sides];
		for (int k = 0; k < Sides; k++)
		{
			auto hash = [&](uint32_t salt)
			{
				uint32_t h = static_cast<uint32_t>(branchIndex) * 2654435761u ^ (static_cast<uint32_t>(k) * 2246822519u + salt);
				h ^= h >> 15;
				h *= 2246822519u;
				h ^= h >> 13;
				return (h & 0xFFFF) / 65535.0f;
			};
			angles[k] = (k + (hash(17u) - 0.5f) * 0.5f) * 2.0f * Pi / Sides;
			factors[k] = 0.84f + 0.16f * hash(91u);
		}
		for (int s = 0; s < segments && shapes < 32; s++)
		{
			const float a0 = start + (end - start) * s / segments;
			const float a1 = start + (end - start) * (s + 1) / segments;
			PxVec3 p0 = CenterAt(branch, a0) * scale - offset;
			PxVec3 p1 = CenterAt(branch, a1) * scale - offset;
			PxVec3 axis = p1 - p0;
			const float length = axis.magnitude();
			axis = length > 1e-5f ? axis / length : DirectionAt(branch, a0);
			// Half the saw gap off a cut, like the drawn wood
			const float inset = std::max(GetSettings().CutGap * 0.5f, 0.005f);
			if (insetStart && s == 0)
			{
				p0 += axis * std::min(inset, length * 0.25f);
			}
			if (insetEnd && s == segments - 1)
			{
				p1 -= axis * std::min(inset, length * 0.25f);
			}
			const PxVec3 u = Perpendicular(axis);
			const PxVec3 v = axis.cross(u);
			const float radii[2] = { std::max(RadiusAt(branch, a0) * scale, 0.01f), std::max(RadiusAt(branch, a1) * scale, 0.01f) };
			PxVec3 points[Sides * 2];
			for (int end2 = 0; end2 < 2; end2++)
			{
				for (int k = 0; k < Sides; k++)
				{
					points[end2 * Sides + k] = (end2 == 0 ? p0 : p1) + (u * std::cos(angles[k]) + v * std::sin(angles[k])) * (radii[end2] * factors[k]);
				}
			}
			PxConvexMeshDesc desc;
			desc.points.count = Sides * 2;
			desc.points.stride = sizeof(PxVec3);
			desc.points.data = points;
			desc.flags = PxConvexFlag::eCOMPUTE_CONVEX;
			PxConvexMesh* mesh = PxCreateConvexMesh(physX->GetCookingParams(), desc, physX->GetPhysics()->getPhysicsInsertionCallback());
			if (!mesh)
			{
				continue;
			}
			PxShape* shape = PxRigidActorExt::createExclusiveShape(actor, PxConvexMeshGeometry(mesh), *material);
			mesh->release(); // The shape keeps it
			if (!shape)
			{
				continue;
			}
			shape->setQueryFilterData(query);
			shape->setSimulationFilterData(simulation);
			shapes++;
		}
	}

	static float WoodVolume(const Branch& branch, float start, float end, float scale)
	{
		float volume = 0.0f;
		for (int i = 0; i + 1 < branch.Rings; i++)
		{
			const float a0 = std::max(branch.Arc[i], start);
			const float a1 = std::min(branch.Arc[i + 1], end);
			if (a1 > a0)
			{
				const float r = (RadiusAt(branch, a0) + RadiusAt(branch, a1)) * 0.5f * scale;
				volume += Pi * r * r * (a1 - a0) * scale;
			}
		}
		return volume;
	}

	static void CreatePhysics(TreePieceComponent& piece, const PxTransform& pose)
	{
		const FelledTree& tree = *piece.m_tree;
		const TreeStructure& structure = *tree.Structure;
		const Settings& settings = GetSettings();
		PhysXManager* physX = PhysXManager::GetInstance();
		PxRigidActor* actor = piece.m_static ? static_cast<PxRigidActor*>(physX->GetPhysics()->createRigidStatic(pose))
			: static_cast<PxRigidActor*>(physX->GetPhysics()->createRigidDynamic(pose));
		if (!actor)
		{
			return;
		}
		actor->userData = piece.GetOwner();

		const bool trunk = piece.m_parts[0].Branch == structure.Trunk;
		PxFilterData simulation;
		simulation.word2 = tree.Group;
		// Within a tree: trunk pieces collide with each other (cut logs stack), branches with nothing of their tree
		// (they start inside the trunk and each other)
		simulation.word1 = trunk ? TrunkBit : BranchBit;
		simulation.word3 = trunk ? BranchBit : (TrunkBit | BranchBit);

		int shapes = 0;
		float volume = 0.0f;
		int cards = 0;
		for (size_t p = 0; p < piece.m_parts.size(); p++)
		{
			const Part& part = piece.m_parts[p];
			const Branch& branch = structure.Branches[part.Branch];
			const float length = (part.End - part.Start) * tree.Scale;
			volume += WoodVolume(branch, part.Start, part.End, tree.Scale);
			for (int c : branch.Cards)
			{
				const float arc = structure.Cards[c].Arc;
				cards += arc >= part.Start && arc <= part.End ? 1 : 0;
			}
			const bool insetStart = part.Start > 1e-4f;
			const bool insetEnd = part.End < branch.Length() - 1e-4f;
			if (p == 0 && trunk)
			{
				AddPrisms(*actor, tree, part.Branch, part.Start, part.End, insetStart, insetEnd, std::clamp(static_cast<int>(std::ceil(length / 1.2f)), 1, 12),
					ToPx(piece.m_offset), simulation, shapes);
			}
			else if (p == 0)
			{
				AddCapsules(*actor, tree, branch, part.Start, part.End, insetStart, insetEnd, std::clamp(static_cast<int>(std::ceil(length / 1.2f)), 1, 12),
					ToPx(piece.m_offset), simulation, shapes);
			}
			else if (branch.Radii[0] * tree.Scale >= 0.03f && length > 0.2f)
			{
				// Thick side branches, the twigs and leaves only weigh
				AddCapsules(*actor, tree, branch, part.Start, part.End, false, insetEnd, std::clamp(static_cast<int>(std::ceil(length / 1.5f)), 1, 3),
					ToPx(piece.m_offset), simulation, shapes);
			}
		}
		if (shapes == 0)
		{
			PxShape* shape = PxRigidActorExt::createExclusiveShape(*actor, PxSphereGeometry(0.05f), *physX->GetDefaultMaterial());
			if (shape)
			{
				PxFilterData query;
				query.word0 = 1;
				shape->setQueryFilterData(query);
				shape->setSimulationFilterData(simulation);
			}
		}
		piece.m_mass = std::max(volume * settings.WoodDensity + cards * 0.03f, 0.5f);
		if (trunk && !piece.m_static)
		{
			const Part& main = piece.m_parts[0];
			const Branch& branch = structure.Branches[main.Branch];
			const PxVec3 axis = CenterAt(branch, main.End) - CenterAt(branch, main.Start);
			piece.m_rollAxis = ToMath(axis.getNormalized());
			piece.m_rollRadius = (RadiusAt(branch, main.Start) + RadiusAt(branch, (main.Start + main.End) * 0.5f) + RadiusAt(branch, main.End)) / 3.0f * tree.Scale;
		}

		if (PxRigidDynamic* body = actor->is<PxRigidDynamic>())
		{
			PxRigidBodyExt::setMassAndUpdateInertia(*body, piece.m_mass);
			body->setSolverIterationCounts(16, 4);
			body->setLinearDamping(0.05f);
			body->setAngularDamping(0.3f);
			body->setMaxDepenetrationVelocity(3.0f);
			if (trunk)
			{
				body->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_CCD, true);
			}
		}
		physX->GetScene()->addActor(*actor);
		piece.m_actor = actor;
		if (!piece.m_static)
		{
			piece.m_hasPreviousPose = false;
			piece.m_wasAwake = true;
			physX->RegisterInterpolatedBody(static_cast<Physics::InterpolatedBody*>(&piece));
		}
	}

	// A spawned object with the piece's mesh and body. treeFrame = tree space (at the tree's scale) to world
	static TreePieceComponent* CreatePiece(const std::shared_ptr<FelledTree>& tree, std::vector<Part> parts, const PxTransform& treeFrame, bool isStatic, const std::string& name)
	{
		const Part& main = parts[0];
		const Branch& branch = tree->Structure->Branches[main.Branch];
		const PxVec3 offset = CenterAt(branch, (main.Start + main.End) * 0.5f) * tree->Scale;
		auto model = BuildModel(*tree, parts, offset);
		const PxTransform pose = treeFrame * PxTransform(offset);

		ObjectManager* objects = ObjectManager::GetInstance();
		GameObject* object = objects->CreateObject(name, true);
		object->SetWorldMatrix(ToMatrix(pose));
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
		mesh->SetPhysicsType(PhysXManager::PhysicsType::NoCollision);
		mesh->SetMesh(model);
		object->AddComponent(mesh);
		mesh->Start();
		// Logs can be picked up and carried (Grabber Component, up to its Max Mass). Added before the piece, so on reset
		// and destruction it lets go of the grabber before the piece releases the body
		if (!isStatic && parts[0].Branch == tree->Structure->Trunk)
		{
			object->AddComponent(ComponentFactory::CreateComponent(object, Component::Type::Grabbable));
		}

		auto piece = std::make_shared<TreePieceComponent>(object);
		piece->m_tree = tree;
		piece->m_parts = std::move(parts);
		piece->m_offset = ToMath(offset);
		piece->m_static = isStatic;
		object->AddComponent(piece);
		objects->RegisterComponent(piece);
		CreatePhysics(*piece, pose);
		return piece.get();
	}

	// The joint of a main branch to the trunk piece it grows out of: a spring that bends it back, stopped by a cone,
	// and a break force and torque from its weight
	static void Attach(TreePieceComponent& branchPiece, TreePieceComponent& trunkPiece)
	{
		if (!branchPiece.m_actor || !trunkPiece.m_actor || branchPiece.m_static)
		{
			return;
		}
		const FelledTree& tree = *branchPiece.m_tree;
		const Settings& settings = GetSettings();
		const int b = branchPiece.m_parts[0].Branch;
		const Branch& branch = tree.Structure->Branches[b];
		const PxVec3 anchor = branch.Centers[0] * tree.Scale;
		const PxVec3 direction = (branch.Centers[std::min(2, branch.Rings - 1)] - branch.Centers[0]).getNormalized();
		const PxQuat rotation = PxShortestRotation(PxVec3(1.0f, 0.0f, 0.0f), direction);
		PxD6Joint* joint = PxD6JointCreate(*PhysXManager::GetInstance()->GetPhysics(),
			trunkPiece.m_actor, PxTransform(anchor - ToPx(trunkPiece.m_offset), rotation),
			branchPiece.m_actor, PxTransform(anchor - ToPx(branchPiece.m_offset), rotation));
		if (!joint)
		{
			return;
		}
		const float swing = std::clamp(settings.BranchSwing, 1.0f, 150.0f) * Pi / 180.0f;
		joint->setMotion(PxD6Axis::eTWIST, PxD6Motion::eLIMITED);
		joint->setMotion(PxD6Axis::eSWING1, PxD6Motion::eLIMITED);
		joint->setMotion(PxD6Axis::eSWING2, PxD6Motion::eLIMITED);
		joint->setTwistLimit(PxJointAngularLimitPair(-swing * 0.5f, swing * 0.5f));
		joint->setSwingLimit(PxJointLimitCone(swing, swing));
		// Break at Strength times the branch's weight (as a force, and as the torque of that weight at its center of
		// mass), some branches weaker than others
		const PxRigidBody* body = branchPiece.m_actor->is<PxRigidBody>();
		const PxVec3 massCenter = body ? body->getCMassLocalPose().p + ToPx(branchPiece.m_offset) : anchor;
		const float lever = std::max((massCenter - anchor).magnitude(), 0.2f);
		const float variation = 0.65f + 0.7f * static_cast<float>((static_cast<uint32_t>(b) * 2654435761u >> 8) & 0xFFFF) / 65535.0f;
		const float weight = branchPiece.m_mass * 9.81f * std::max(settings.BranchStrength, 0.1f) * variation;

		// The spring: the branch's inertia about the joint times the frequency squared, so every branch springs back at
		// the same rate whatever it weighs. Force drives: PhysX 5.9's acceleration drives (and the SLERP drive) let the
		// branches swing freely into the cone and snap off while the tree was still standing
		const PxVec3 principal = body ? body->getMassSpaceInertiaTensor() : PxVec3(0.0f);
		const float inertia = std::max(principal.maxElement() + branchPiece.m_mass * lever * lever, 0.01f);
		const float w = 2.0f * Pi * std::max(settings.BranchStiffness, 0.05f);
		const PxD6JointDrive drive(inertia * w * w, 2.0f * std::max(settings.BranchDamping, 0.0f) * w * inertia, PX_MAX_F32, false);
		joint->setDrive(PxD6Drive::eSWING1, drive);
		joint->setDrive(PxD6Drive::eSWING2, drive);
		joint->setDrive(PxD6Drive::eTWIST, drive);
		joint->setDrivePosition(PxTransform(PxIdentity));

		joint->setBreakForce(weight * 3.0f, weight * lever);

		branchPiece.m_joint = joint;
		branchPiece.m_jointParent = &trunkPiece;
	}

	// A branch cut off the tree: its joint lets go, it collides with static geometry only (falls to the ground, nothing
	// moving bumps into it), game ray casts pass through it, and TreePieceComponent::Update fades it away
	static void CutOff(TreePieceComponent& piece)
	{
		if (piece.m_cutOff)
		{
			return;
		}
		piece.m_cutOff = true;
		piece.m_cutOffTime = 0.0f;
		if (piece.m_joint)
		{
			piece.m_joint->release();
			piece.m_joint = nullptr;
		}
		piece.m_jointParent = nullptr;
		if (!piece.m_actor)
		{
			return;
		}
		std::vector<PxShape*> shapes(piece.m_actor->getNbShapes());
		piece.m_actor->getShapes(shapes.data(), static_cast<PxU32>(shapes.size()));
		for (PxShape* shape : shapes)
		{
			PxFilterData simulation = shape->getSimulationFilterData();
			simulation.word0 |= PhysXManager::FilterStaticOnly;
			shape->setSimulationFilterData(simulation);
			shape->setQueryFilterData(PxFilterData());
		}
		if (PxScene* scene = piece.m_actor->getScene())
		{
			scene->resetFiltering(*piece.m_actor);
		}
		if (PxRigidDynamic* body = piece.m_actor->is<PxRigidDynamic>())
		{
			body->wakeUp();
		}
	}

	static void SetRigidVelocity(TreePieceComponent& piece, const PxVec3& linear, const PxVec3& angular, const PxVec3& around)
	{
		PxRigidDynamic* body = piece.m_actor ? piece.m_actor->is<PxRigidDynamic>() : nullptr;
		if (!body)
		{
			return;
		}
		const PxVec3 massCenter = body->getGlobalPose().transform(body->getCMassLocalPose().p);
		body->setLinearVelocity(linear + angular.cross(massCenter - around));
		body->setAngularVelocity(angular);
	}

	static std::string PieceName(const FelledTree& tree, const std::vector<Part>& parts, bool stump)
	{
		if (stump)
		{
			return tree.Name + " Stump";
		}
		return tree.Name + (parts[0].Branch == tree.Structure->Trunk ? " Log" : " Branch");
	}

	// ---- What a ray hits

	struct Target
	{
		enum class Kind { None, Piece, Painted, Object } Type = Kind::None;
		TreePieceComponent* Piece = nullptr;
		TerrainComponent* Terrain = nullptr;
		std::string ModelName;
		size_t Index = 0;
		GameObject* Object = nullptr;
		std::shared_ptr<Model> TreeModel;
		PxTransform Frame;	// Standing trees: tree space to world (the tree's scale is not in it)
		float Scale = 1.0f;
		size_t PartIndex = 0;
		float Arc = 0.0f;	// Model units along the branch
		PxVec3 Hit;
		std::string Reason;	// Aimed at a tree that can't be cut there: why (prompts), empty otherwise
	};

	// Where a standing tree is cut: on the trunk, above the base and leaving a top
	static bool FindFellPoint(const TreeStructure& structure, const PxTransform& frame, float scale, const PxVec3& hit, float& arc, std::string& reason)
	{
		const Settings& settings = GetSettings();
		const Branch& trunk = structure.Branches[structure.Trunk];
		const PxVec3 local = frame.transformInv(hit) / scale;
		float outside;
		if (!NearestOnBranch(trunk, 0.0f, trunk.Length(), local, arc, outside) || outside * scale > settings.MaxAimDistance)
		{
			return false;
		}
		const float minLength = settings.MinPieceLength / scale;
		if (arc < minLength)
		{
			reason = "Too close to the ground to cut";
			return false;
		}
		if (trunk.Length() - arc < minLength)
		{
			reason = "Too close to the top to cut";
			return false;
		}
		return true;
	}

	static bool FindTarget(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore, Target& target)
	{
		const Physics::RaycastHit hit = Physics::RaycastIgnore(origin, direction, maxDistance, ignore);
		if (!hit.hasHit || !hit.gameObject)
		{
			return false;
		}
		const Settings& settings = GetSettings();
		target.Hit = ToPx(hit.position);

		// A piece: the nearest of its parts
		if (auto piece = hit.gameObject->GetComponentOfType<TreePieceComponent>())
		{
			if (piece->m_static)
			{
				target.Reason = "A stump can't be cut";
				return false;
			}
			if (piece->m_cutOff || !piece->m_actor || !piece->m_tree)
			{
				return false;
			}
			const FelledTree& tree = *piece->m_tree;
			const PxTransform frame = piece->m_actor->getGlobalPose() * PxTransform(-ToPx(piece->m_offset));
			const PxVec3 local = frame.transformInv(target.Hit) / tree.Scale;
			float best = FLT_MAX;
			for (size_t p = 0; p < piece->m_parts.size(); p++)
			{
				const Part& part = piece->m_parts[p];
				float arc, outside;
				if (NearestOnBranch(tree.Structure->Branches[part.Branch], part.Start, part.End, local, arc, outside) && outside < best)
				{
					best = outside;
					target.PartIndex = p;
					target.Arc = arc;
				}
			}
			if (best * tree.Scale > settings.MaxAimDistance)
			{
				return false;
			}
			target.Type = Target::Kind::Piece;
			target.Piece = piece.get();
			const Part& part = piece->m_parts[target.PartIndex];
			// A branch comes off whole: a branch piece where it was hit, a branch growing out of a log at its base. One that is
			// off the tree already (snapped off when it landed) isn't offered: cutting it would only make it fade
			if (piece->m_parts[0].Branch != tree.Structure->Trunk)
			{
				return piece->IsAttached();
			}
			if (target.PartIndex != 0)
			{
				target.Arc = part.Start;
				return true;
			}
			const float minLength = settings.MinPieceLength / tree.Scale;
			// A log has to leave a piece on both sides
			if (part.End - part.Start < 2.0f * minLength)
			{
				target.Reason = "Too short to cut";
				return false;
			}
			if (part.End - target.Arc < minLength || target.Arc - part.Start < minLength)
			{
				target.Reason = "Too close to the end to cut";
				return false;
			}
			return true;
		}

		// A tree painted on a terrain: its trunk capsule was hit (not the ground next to it)
		if (auto terrain = hit.gameObject->GetComponentOfType<TerrainComponent>())
		{
			if (!terrain->HasData() || std::fabs(hit.normal.y) > 0.7f)
			{
				return false;
			}
			const Math::Matrix toWorld = terrain->GetTerrainToWorld();
			float best = FLT_MAX;
			for (const auto& [modelName, poses] : terrain->GetData()->Details)
			{
				if (poses.empty())
				{
					continue;
				}
				auto model = ResourceManager::GetInstance()->GetResource<Model>(modelName, true);
				auto structure = GetStructure(model);
				if (!structure || !structure->Valid)
				{
					continue;
				}
				const Branch& trunk = structure->Branches[structure->Trunk];
				for (size_t i = 0; i < poses.size(); i++)
				{
					const Math::Matrix world = poses[i] * toWorld;
					const PxVec3 position = ToPx(world.GetPosition());
					if ((position - target.Hit).magnitude() > trunk.Length() * 3.0f + 2.0f)
					{
						continue;
					}
					PxTransform frame;
					float scale;
					if (!Decompose(world, frame, scale))
					{
						continue;
					}
					const PxVec3 local = frame.transformInv(target.Hit) / scale;
					float arc, outside;
					if (NearestOnBranch(trunk, 0.0f, trunk.Length(), local, arc, outside) && outside * scale < best)
					{
						best = outside * scale;
						target.Terrain = terrain.get();
						target.ModelName = modelName;
						target.Index = i;
						target.TreeModel = model;
						target.Frame = frame;
						target.Scale = scale;
					}
				}
			}
			if (!target.TreeModel || !FindFellPoint(*GetStructure(target.TreeModel), target.Frame, target.Scale, target.Hit, target.Arc, target.Reason))
			{
				return false;
			}
			target.Type = Target::Kind::Painted;
			return true;
		}

		// A mesh component showing a generated tree
		if (auto mesh = hit.gameObject->GetComponentOfType<MeshComponent>())
		{
			auto structure = GetStructure(mesh->GetMesh());
			if (!structure || !structure->Valid || !Decompose(hit.gameObject->GetWorldMatrix(), target.Frame, target.Scale)
				|| !FindFellPoint(*structure, target.Frame, target.Scale, target.Hit, target.Arc, target.Reason))
			{
				return false;
			}
			target.Type = Target::Kind::Object;
			target.Object = hit.gameObject;
			target.TreeModel = mesh->GetMesh();
			return true;
		}
		return false;
	}

	// ---- Cutting

	static bool Fell(Target& target, const PxVec3& rayDirection)
	{
		auto structure = GetStructure(target.TreeModel);
		std::string name = target.TreeModel->GetFilename();
		name = name.substr(0, name.find_last_of('.'));
		auto tree = MakeTree(structure, target.Scale, name);
		const auto& branches = structure->Branches;
		const int trunkIndex = structure->Trunk;

		// The source goes away first: the painted copy's collision is rebuilt without it, the object leaves at the end
		// of the update (a scene object comes back when the game stops)
		if (target.Type == Target::Kind::Painted)
		{
			if (!target.Terrain->RemovePaintedDetail(target.ModelName, target.Index))
			{
				return false;
			}
		}
		else
		{
			if (auto mesh = target.Object->GetComponentOfType<MeshComponent>(); mesh && mesh->GetActor())
			{
				PhysXManager::SetActorInScene(mesh->GetActor(), false);
			}
			ObjectManager::GetInstance()->QueueDestroy(target.Object);
		}

		// The top of the crown (thinnest main branches and the trunk above them) is dropped, unless the cut is up there
		const float minLength = GetSettings().MinPieceLength / tree->Scale;
		if (tree->TopTrim >= 0.0f && target.Arc > tree->TopTrim - minLength)
		{
			std::fill(tree->Removed.begin(), tree->Removed.end(), 0);
			tree->TopTrim = -1.0f;
		}
		const float trunkEnd = tree->TopTrim >= 0.0f ? tree->TopTrim : branches[trunkIndex].Length();
		std::vector<Part> whole{ { trunkIndex, 0.0f, trunkEnd } };
		CollectSubtree(*tree, trunkIndex, whole);
		std::vector<Part> lower, upper;
		Split(*tree, whole, 0, target.Arc, lower, upper);
		const PxTransform treeFrame = target.Frame;
		TreePieceComponent* stump = CreatePiece(tree, lower, treeFrame, true, PieceName(*tree, lower, true));
		TreePieceComponent* top = CreatePiece(tree, upper, treeFrame, false, PieceName(*tree, upper, false));

		// Main branches on their own bodies, held by joints
		std::vector<TreePieceComponent*> onTop{ top };
		for (int b : branches[trunkIndex].Children)
		{
			if (!tree->Jointed[b] || tree->Removed[b])
			{
				continue;
			}
			std::vector<Part> parts{ { b, 0.0f, branches[b].Length() } };
			CollectSubtree(*tree, b, parts);
			TreePieceComponent* piece = CreatePiece(tree, std::move(parts), treeFrame, false, tree->Name + " Branch");
			const bool above = branches[b].ParentArc >= target.Arc;
			Attach(*piece, above ? *top : *stump);
			if (above)
			{
				onTop.push_back(piece);
			}
		}

		// A push to fall away from the cutter: the top turns about the cut
		const Settings& settings = GetSettings();
		const Branch& trunk = branches[trunkIndex];
		const PxVec3 cut = treeFrame.transform(CenterAt(trunk, target.Arc) * tree->Scale);
		const PxVec3 tip = treeFrame.transform(trunk.Centers.back() * tree->Scale);
		PxVec3 up = tip - cut;
		const float height = up.magnitude();
		PxVec3 push(rayDirection.x, 0.0f, rayDirection.z);
		if (height > 0.01f && push.magnitudeSquared() > 1e-6f && settings.FellPush > 0.0f)
		{
			up /= height;
			push.normalize();
			const PxVec3 axis = up.cross(push);
			if (axis.magnitudeSquared() > 1e-6f)
			{
				const PxVec3 angular = axis.getNormalized() * (settings.FellPush / height);
				for (TreePieceComponent* piece : onTop)
				{
					SetRigidVelocity(*piece, PxVec3(0.0f), angular, cut);
				}
			}
		}
		Logger::Info("Felled {} at {:.2f} m, {} kg above the cut", name, target.Arc * tree->Scale, static_cast<int>(top->m_mass));
		return true;
	}

	static bool CutPiece(Target& target)
	{
		TreePieceComponent& old = *target.Piece;
		auto tree = old.m_tree;
		if (old.m_parts[0].Branch != tree->Structure->Trunk)
		{
			CutOff(old);
			return true;
		}
		PxRigidDynamic* body = old.m_actor ? old.m_actor->is<PxRigidDynamic>() : nullptr;
		if (!body)
		{
			return false;
		}
		const PxTransform treeFrame = body->getGlobalPose() * PxTransform(-ToPx(old.m_offset));
		const PxVec3 oldMassCenter = body->getGlobalPose().transform(body->getCMassLocalPose().p);
		const PxVec3 linear = body->getLinearVelocity();
		const PxVec3 angular = body->getAngularVelocity();

		std::vector<Part> a, b;
		Split(*tree, old.m_parts, target.PartIndex, target.Arc, a, b);
		// A side branch cut at its base leaves nothing of it on the log
		a.erase(std::remove_if(a.begin() + 1, a.end(), [](const Part& part) { return part.End - part.Start < 1e-5f; }), a.end());
		const bool trunkCut = target.PartIndex == 0 && old.m_parts[0].Branch == tree->Structure->Trunk;

		// Who was held by joints before the old piece lets go of them
		TreePieceComponent* holder = old.IsAttached() ? old.m_jointParent : nullptr;
		std::vector<TreePieceComponent*> held;
		for (TreePieceComponent* other : Pieces())
		{
			if (other->m_jointParent == &old && other->IsAttached())
			{
				held.push_back(other);
			}
		}
		const std::string nameA = PieceName(*tree, a, false);
		const std::string nameB = PieceName(*tree, b, false);
		// A log being carried is dropped first, the grabber's joint holds its body
		if (auto grabbable = old.GetOwner()->GetComponentOfType<GrabbableComponent>())
		{
			grabbable->ReleaseFromHolder();
		}
		old.ReleasePhysics();
		if (auto mesh = old.GetOwner()->GetComponentOfType<MeshComponent>())
		{
			mesh->SetVisible(false);
		}
		ObjectManager::GetInstance()->QueueDestroy(old.GetOwner());

		TreePieceComponent* pieceA = CreatePiece(tree, std::move(a), treeFrame, false, nameA);
		TreePieceComponent* pieceB = CreatePiece(tree, std::move(b), treeFrame, false, nameB);
		SetRigidVelocity(*pieceA, linear, angular, oldMassCenter);
		SetRigidVelocity(*pieceB, linear, angular, oldMassCenter);
		if (!trunkCut)
		{
			CutOff(*pieceB);
		}

		// The part with the base stays on what held it, the branches on the trunk go with the half they grow out of
		if (holder)
		{
			Attach(*pieceA, *holder);
		}
		for (TreePieceComponent* branch : held)
		{
			const float arc = tree->Structure->Branches[branch->m_parts[0].Branch].ParentArc;
			Attach(*branch, trunkCut && arc >= target.Arc ? *pieceB : *pieceA);
		}
		return true;
	}
};

// ---- TreePieceComponent

TreePieceComponent::TreePieceComponent(GameObject* owner)
	: Component(owner)
	, m_offset(0.0f, 0.0f, 0.0f)
{
	Pieces().push_back(this);
}

TreePieceComponent::~TreePieceComponent()
{
	ReleasePhysics();
	auto& pieces = Pieces();
	pieces.erase(std::remove(pieces.begin(), pieces.end(), this), pieces.end());
}

void TreePieceComponent::ReleasePhysics()
{
	if (PhysXManager::IsShutDown())
	{
		m_actor = nullptr;
		m_joint = nullptr;
		m_jointParent = nullptr;
		return;
	}
	// Joints first: the branches this piece holds, then its own
	for (TreePieceComponent* other : Pieces())
	{
		if (other != this && other->m_jointParent == this)
		{
			if (other->m_joint)
			{
				other->m_joint->release();
			}
			other->m_joint = nullptr;
			other->m_jointParent = nullptr;
		}
	}
	if (m_joint)
	{
		m_joint->release();
		m_joint = nullptr;
	}
	m_jointParent = nullptr;
	if (m_actor)
	{
		PhysXManager::GetInstance()->UnregisterInterpolatedBody(static_cast<Physics::InterpolatedBody*>(this));
		if (m_actor->getScene())
		{
			m_actor->getScene()->removeActor(*m_actor);
		}
		m_actor->release();
		m_actor = nullptr;
	}
}

void TreePieceComponent::Reset()
{
	ReleasePhysics();
}

void TreePieceComponent::OnActiveChanged(bool active)
{
	PhysXManager::SetActorInScene(m_actor, active);
}

void TreePieceComponent::Update(float deltaTime)
{
	if (!m_cutOff)
	{
		return;
	}
	const Settings& settings = GetSettings();
	m_cutOffTime += deltaTime;
	if (m_cutOffTime < settings.BranchFadeDelay)
	{
		return;
	}
	const float fade = 1.0f - (m_cutOffTime - settings.BranchFadeDelay) / std::max(settings.BranchFadeTime, 0.01f);
	if (fade <= 0.0f)
	{
		ObjectManager::GetInstance()->QueueDestroy(m_owner);
		return;
	}
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	if (!mesh)
	{
		return;
	}
	if (m_fadeMaterials.empty())
	{
		// Copies for this piece: dithered alpha fades the bark (and standard materials), the leaf shader's cut out is
		// raised until no leaf is left
		const auto materials = mesh->GetDrawnMaterials();
		for (size_t slot = 0; slot < materials.size(); slot++)
		{
			if (!materials[slot])
			{
				continue;
			}
			auto copy = DefaultMaterial::CreateInstance(materials[slot]);
			copy->GetMaterialSettings().DitheredAlpha = true;
			Math::Vector4 cutoff(0.5f, 0.0f, 0.0f, 0.0f);
			// Project shaders (the vegetation leaves) may cut out by AlphaCutoff, 0.5 when the material doesn't set it
			const bool hasCutoff = materials[slot]->GetShader() != nullptr;
			if (hasCutoff)
			{
				materials[slot]->FindShaderParameter("AlphaCutoff", cutoff);
			}
			mesh->SetMaterial(slot, copy);
			m_fadeMaterials.push_back(copy);
			m_fadeCutoffs.push_back(hasCutoff ? cutoff.x : -1.0f);
		}
	}
	for (size_t i = 0; i < m_fadeMaterials.size(); i++)
	{
		m_fadeMaterials[i]->GetMaterialSettings().Color.w = fade;
		if (m_fadeCutoffs[i] >= 0.0f)
		{
			m_fadeMaterials[i]->GetShaderParameters()["AlphaCutoff"] = Math::Vector4(m_fadeCutoffs[i] + (1.6f - m_fadeCutoffs[i]) * (1.0f - fade), 0.0f, 0.0f, 0.0f);
		}
	}
}

void TreePieceComponent::SetPose(const Math::Matrix& world)
{
	PxTransform pose;
	float scale;
	if (!m_actor || !Decompose(world, pose, scale))
	{
		return;
	}
	// Joints would yank it back
	for (TreePieceComponent* other : Pieces())
	{
		if (other->m_jointParent == this && other->m_joint)
		{
			other->m_joint->release();
			other->m_joint = nullptr;
			other->m_jointParent = nullptr;
		}
	}
	if (m_joint)
	{
		m_joint->release();
		m_joint = nullptr;
		m_jointParent = nullptr;
	}
	m_actor->setGlobalPose(pose);
	if (PxRigidDynamic* body = m_actor->is<PxRigidDynamic>())
	{
		body->setLinearVelocity(PxVec3(0.0f));
		body->setAngularVelocity(PxVec3(0.0f));
		body->wakeUp();
	}
	m_hasPreviousPose = false;
	m_owner->SetWorldMatrix(ToMatrix(pose));
}

void TreePieceComponent::BeforeStep(float stepTime)
{
	PxRigidDynamic* body = m_actor ? m_actor->is<PxRigidDynamic>() : nullptr;
	if (!body || m_rollRadius <= 0.0f || body->isSleeping() || !m_owner->IsActive())
	{
		return;
	}
	// Carried logs turn as the grabber says
	if (auto grabbable = m_owner->GetComponentOfType<GrabbableComponent>(); grabbable && grabbable->IsHeld())
	{
		return;
	}
	// Rolling resistance: a torque against turning about the log's length, at most stopping that turn this step
	const PxTransform pose = body->getGlobalPose();
	const PxVec3 axis = pose.q.rotate(ToPx(m_rollAxis));
	const PxVec3 angular = body->getAngularVelocity();
	const float spin = angular.dot(axis);
	if (std::fabs(spin) < 1e-4f)
	{
		return;
	}
	const PxVec3 local = (pose.q * body->getCMassLocalPose().q).rotateInv(axis);
	const PxVec3 inertia = body->getMassSpaceInertiaTensor();
	const float axisInertia = std::max(inertia.x * local.x * local.x + inertia.y * local.y * local.y + inertia.z * local.z * local.z, 1e-4f);
	const float torque = std::max(GetSettings().RollingResistance, 0.0f) * body->getMass() * 9.81f * m_rollRadius;
	const float change = std::min(torque / axisInertia * stepTime, std::fabs(spin));
	body->setAngularVelocity(angular - axis * (spin > 0.0f ? change : -change));
}

bool TreePieceComponent::IsAttached() const
{
	return m_joint && m_jointParent && !(m_joint->getConstraintFlags() & PxConstraintFlag::eBROKEN);
}

float TreePieceComponent::GetLength() const
{
	return m_parts.empty() || !m_tree ? 0.0f : (m_parts[0].End - m_parts[0].Start) * m_tree->Scale;
}

void TreePieceComponent::CapturePreviousPose()
{
	if (PxRigidDynamic* body = m_actor ? m_actor->is<PxRigidDynamic>() : nullptr)
	{
		const PxTransform pose = body->getGlobalPose();
		const float values[7] = { pose.q.x, pose.q.y, pose.q.z, pose.q.w, pose.p.x, pose.p.y, pose.p.z };
		std::copy(values, values + 7, m_previousPose);
		m_hasPreviousPose = true;
	}
}

void TreePieceComponent::WriteInterpolatedPose(float alpha)
{
	PxRigidDynamic* body = m_actor ? m_actor->is<PxRigidDynamic>() : nullptr;
	if (!body || !m_owner->IsActive())
	{
		return;
	}
	// Once more after falling asleep, so the last step's pose is drawn
	const bool awake = !body->isSleeping();
	if (!awake && !m_wasAwake)
	{
		return;
	}
	m_wasAwake = awake;
	PxTransform pose = body->getGlobalPose();
	if (m_hasPreviousPose && alpha < 1.0f)
	{
		const PxTransform previous(PxVec3(m_previousPose[4], m_previousPose[5], m_previousPose[6]), PxQuat(m_previousPose[0], m_previousPose[1], m_previousPose[2], m_previousPose[3]));
		pose = PxTransform(previous.p + (pose.p - previous.p) * alpha, PxSlerp(alpha, previous.q, pose.q).getNormalized());
	}
	m_owner->SetWorldMatrix(ToMatrix(pose));
}

#ifdef EDITOR
void TreePieceComponent::ComponentEditor()
{
	ImGui::TextDisabled("Made by cutting a tree while the game plays");
	if (m_tree)
	{
		ImGui::Text("%s, %d part(s)", m_static ? "Stump" : (m_parts[0].Branch == m_tree->Structure->Trunk ? "Log" : "Branch"), static_cast<int>(m_parts.size()));
		ImGui::Text("Length %.2f m, mass %.0f kg", GetLength(), m_mass);
		if (m_joint)
		{
			ImGui::Text(IsAttached() ? "Held by its joint" : "Joint broken");
		}
	}
}
#endif

// ---- Entry points

bool TreeCutting::IsCuttable(const std::shared_ptr<Model>& model)
{
	auto structure = GetStructure(model);
	return structure && structure->Valid;
}

bool TreeCutting::CanCut(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore, std::string* reason)
{
	TreeCutter::Target target;
	const bool can = TreeCutter::FindTarget(origin, direction, maxDistance, ignore, target);
	if (reason)
	{
		*reason = can ? std::string() : target.Reason;
	}
	return can;
}

bool TreeCutting::Cut(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, GameObject* ignore)
{
	TreeCutter::Target target;
	if (!TreeCutter::FindTarget(origin, direction, maxDistance, ignore, target))
	{
		return false;
	}
	if (target.Type == TreeCutter::Target::Kind::Piece)
	{
		return TreeCutter::CutPiece(target);
	}
	PxVec3 rayDirection = ToPx(direction);
	rayDirection.normalizeSafe();
	return TreeCutter::Fell(target, rayDirection);
}
