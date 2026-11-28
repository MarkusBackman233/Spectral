#include "PhysicsVisualizer.h"
#include "PhysXManager.h"
#include "ObjectManager.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "Model.h"
#include "iRender.h"
#include "Logger.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>
#include "extensions/PxShapeExt.h"
#ifdef EDITOR
#include "Editor.h"
#endif // EDITOR

using namespace physx;

namespace
{
	PhysicsVisualizer::Settings s_settings;
	size_t s_lastLines = 0;
	size_t s_lastSkipped = 0;
	uint64_t s_frame = 0;

	// Local space edges (pairs of points) of a cooked mesh. The mesh's address can be reused after a brush rebuilds its
	// collision, the counts and first vertex tell an entry from a new mesh at the same address
	struct EdgeCache
	{
		std::vector<PxVec3> Points;
		PxU32 Vertices = 0;
		PxU32 Faces = 0;
		PxVec3 FirstVertex;
		bool HideCoplanar = true;
		uint64_t LastUsed = 0;
	};
	std::unordered_map<const void*, EdgeCache> s_edges;

	struct EdgeKey
	{
		int64_t A[3];
		int64_t B[3];
		bool operator==(const EdgeKey& other) const { return std::equal(A, A + 3, other.A) && std::equal(B, B + 3, other.B); }
	};
	struct EdgeKeyHash
	{
		size_t operator()(const EdgeKey& key) const
		{
			size_t hash = 1469598103934665603ull;
			for (int i = 0; i < 3; i++)
			{
				hash = (hash ^ static_cast<size_t>(key.A[i])) * 1099511628211ull;
				hash = (hash ^ static_cast<size_t>(key.B[i])) * 1099511628211ull;
			}
			return hash;
		}
	};

	// Edges keyed by their end points on a 1 mm grid: vertices split at UV seams still share their edges
	EdgeKey MakeKey(const PxVec3& a, const PxVec3& b)
	{
		EdgeKey key;
		const PxVec3* points[2] = { &a, &b };
		int64_t q[2][3];
		for (int p = 0; p < 2; p++)
		{
			q[p][0] = static_cast<int64_t>(std::llround(points[p]->x * 1000.0));
			q[p][1] = static_cast<int64_t>(std::llround(points[p]->y * 1000.0));
			q[p][2] = static_cast<int64_t>(std::llround(points[p]->z * 1000.0));
		}
		const bool swap = std::lexicographical_compare(q[1], q[1] + 3, q[0], q[0] + 3);
		std::copy(q[swap ? 1 : 0], q[swap ? 1 : 0] + 3, key.A);
		std::copy(q[swap ? 0 : 1], q[swap ? 0 : 1] + 3, key.B);
		return key;
	}

	const std::vector<PxVec3>& TriangleMeshEdges(const PxTriangleMesh& mesh)
	{
		EdgeCache& cache = s_edges[&mesh];
		const PxU32 vertexCount = mesh.getNbVertices();
		const PxU32 triangleCount = mesh.getNbTriangles();
		const PxVec3 first = vertexCount ? mesh.getVertices()[0] : PxVec3(0.0f);
		cache.LastUsed = s_frame;
		if (cache.Vertices == vertexCount && cache.Faces == triangleCount && cache.FirstVertex == first && cache.HideCoplanar == s_settings.HideCoplanarEdges && (vertexCount == 0 || !cache.Points.empty()))
		{
			return cache.Points;
		}
		cache = EdgeCache();
		cache.Vertices = vertexCount;
		cache.Faces = triangleCount;
		cache.FirstVertex = first;
		cache.HideCoplanar = s_settings.HideCoplanarEdges;
		cache.LastUsed = s_frame;

		const PxVec3* vertices = mesh.getVertices();
		const bool sixteenBit = mesh.getTriangleMeshFlags() & PxTriangleMeshFlag::e16_BIT_INDICES;
		const void* triangles = mesh.getTriangles();
		const auto index = [&](PxU32 triangle, int corner)
		{
			return sixteenBit ? static_cast<const PxU16*>(triangles)[triangle * 3 + corner] : static_cast<const PxU32*>(triangles)[triangle * 3 + corner];
		};

		// Every edge once, with the normal of the first triangle using it. A second triangle in the same plane makes it
		// an inner edge of a flat surface
		struct Edge
		{
			PxVec3 A, B, Normal;
			bool Visible = true;
		};
		std::vector<Edge> edges;
		std::unordered_map<EdgeKey, size_t, EdgeKeyHash> lookup;
		lookup.reserve(triangleCount * 2);
		const float coplanar = 0.9995f; // about 1.8 degrees
		for (PxU32 t = 0; t < triangleCount; t++)
		{
			const PxVec3 corners[3] = { vertices[index(t, 0)], vertices[index(t, 1)], vertices[index(t, 2)] };
			PxVec3 normal = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
			if (normal.magnitudeSquared() < 1e-20f)
			{
				continue;
			}
			normal.normalize();
			for (int e = 0; e < 3; e++)
			{
				const PxVec3& a = corners[e];
				const PxVec3& b = corners[(e + 1) % 3];
				const EdgeKey key = MakeKey(a, b);
				auto found = lookup.find(key);
				if (found == lookup.end())
				{
					lookup.emplace(key, edges.size());
					edges.push_back({ a, b, normal, true });
				}
				else if (s_settings.HideCoplanarEdges && std::abs(edges[found->second].Normal.dot(normal)) > coplanar)
				{
					edges[found->second].Visible = false;
				}
				else
				{
					edges[found->second].Visible = true;
				}
			}
		}
		for (const Edge& edge : edges)
		{
			if (edge.Visible)
			{
				cache.Points.push_back(edge.A);
				cache.Points.push_back(edge.B);
			}
		}
		return cache.Points;
	}

	const std::vector<PxVec3>& ConvexMeshEdges(const PxConvexMesh& mesh)
	{
		EdgeCache& cache = s_edges[&mesh];
		const PxU32 vertexCount = mesh.getNbVertices();
		const PxU32 polygonCount = mesh.getNbPolygons();
		const PxVec3 first = vertexCount ? mesh.getVertices()[0] : PxVec3(0.0f);
		cache.LastUsed = s_frame;
		if (cache.Vertices == vertexCount && cache.Faces == polygonCount && cache.FirstVertex == first && !cache.Points.empty())
		{
			return cache.Points;
		}
		cache = EdgeCache();
		cache.Vertices = vertexCount;
		cache.Faces = polygonCount;
		cache.FirstVertex = first;
		cache.LastUsed = s_frame;
		// Hull polygons are already merged faces: their outlines, each shared edge once
		const PxVec3* vertices = mesh.getVertices();
		const PxU8* indices = mesh.getIndexBuffer();
		std::unordered_map<EdgeKey, bool, EdgeKeyHash> seen;
		for (PxU32 p = 0; p < polygonCount; p++)
		{
			PxHullPolygon polygon;
			if (!mesh.getPolygonData(p, polygon))
			{
				continue;
			}
			for (PxU16 v = 0; v < polygon.mNbVerts; v++)
			{
				const PxVec3& a = vertices[indices[polygon.mIndexBase + v]];
				const PxVec3& b = vertices[indices[polygon.mIndexBase + (v + 1) % polygon.mNbVerts]];
				if (seen.emplace(MakeKey(a, b), true).second)
				{
					cache.Points.push_back(a);
					cache.Points.push_back(b);
				}
			}
		}
		return cache.Points;
	}

	// One shape to draw: its edges in mesh space and the transform to world space
	struct Item
	{
		const std::vector<PxVec3>* Edges = nullptr;
		std::vector<PxVec3> OwnEdges; // Primitives (boxes, spheres, capsules, height fields) are built per item
		PxMat33 Basis;                 // Rotation * mesh scale
		PxVec3 Position;
		Math::Vector4 Color;
		float Distance = 0.0f;
		size_t Lines() const { return (Edges ? Edges->size() : OwnEdges.size()) / 2; }
	};

	void Circle(std::vector<PxVec3>& out, const PxVec3& center, const PxVec3& u, const PxVec3& v, float radius, int segments, float startAngle = 0.0f, float arc = PxTwoPi)
	{
		for (int i = 0; i < segments; i++)
		{
			const float a0 = startAngle + arc * i / segments;
			const float a1 = startAngle + arc * (i + 1) / segments;
			out.push_back(center + (u * std::cos(a0) + v * std::sin(a0)) * radius);
			out.push_back(center + (u * std::cos(a1) + v * std::sin(a1)) * radius);
		}
	}

	void BoxEdges(std::vector<PxVec3>& out, const PxVec3& half)
	{
		for (int i = 0; i < 8; i++)
		{
			for (int bit = 1; bit < 8; bit <<= 1)
			{
				if (!(i & bit))
				{
					const auto corner = [&half](int c) { return PxVec3(c & 1 ? half.x : -half.x, c & 2 ? half.y : -half.y, c & 4 ? half.z : -half.z); };
					out.push_back(corner(i));
					out.push_back(corner(i | bit));
				}
			}
		}
	}

	// Height field cells near the camera (camera in the shape's space), coarser steps keep it under the line budget
	void HeightFieldEdges(std::vector<PxVec3>& out, const PxHeightFieldGeometry& geometry, const PxVec3& camera, float radius, size_t budget)
	{
		const PxHeightField& field = *geometry.heightField;
		const int rows = static_cast<int>(field.getNbRows());
		const int columns = static_cast<int>(field.getNbColumns());
		const auto clampIndex = [](float value, int count) { return std::clamp(static_cast<int>(value), 0, count - 1); };
		const int row0 = clampIndex((camera.x - radius) / geometry.rowScale, rows), row1 = clampIndex((camera.x + radius) / geometry.rowScale, rows);
		const int column0 = clampIndex((camera.z - radius) / geometry.columnScale, columns), column1 = clampIndex((camera.z + radius) / geometry.columnScale, columns);
		const size_t cells = static_cast<size_t>(row1 - row0 + 1) * static_cast<size_t>(column1 - column0 + 1);
		const int step = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(cells * 2) / std::max<size_t>(budget, 1)))));
		const auto point = [&](int row, int column)
		{
			return PxVec3(row * geometry.rowScale, field.getSample(row, column).height * geometry.heightScale, column * geometry.columnScale);
		};
		for (int row = row0; row <= row1; row += step)
		{
			for (int column = column0; column <= column1; column += step)
			{
				if (row + step <= row1)
				{
					out.push_back(point(row, column));
					out.push_back(point(row + step, column));
				}
				if (column + step <= column1)
				{
					out.push_back(point(row, column));
					out.push_back(point(row, column + step));
				}
			}
		}
	}

	// The camera's view projection is stored transposed: clip x, y, w are rows 0, 1, 3
	bool OutsideView(const Math::Matrix& viewProjection, const PxBounds3& bounds)
	{
		int outside[5] = { 0, 0, 0, 0, 0 };
		for (int c = 0; c < 8; c++)
		{
			const PxVec3 p(c & 1 ? bounds.maximum.x : bounds.minimum.x, c & 2 ? bounds.maximum.y : bounds.minimum.y, c & 4 ? bounds.maximum.z : bounds.minimum.z);
			const auto row = [&](int r) { return viewProjection.data[r][0] * p.x + viewProjection.data[r][1] * p.y + viewProjection.data[r][2] * p.z + viewProjection.data[r][3]; };
			const float x = row(0), y = row(1), w = row(3);
			outside[0] += x > w;
			outside[1] += x < -w;
			outside[2] += y > w;
			outside[3] += y < -w;
			outside[4] += w <= 0.0f;
		}
		return std::any_of(outside, outside + 5, [](int count) { return count == 8; });
	}

	float DistanceTo(const PxBounds3& bounds, const PxVec3& point)
	{
		const PxVec3 closest(std::clamp(point.x, bounds.minimum.x, bounds.maximum.x), std::clamp(point.y, bounds.minimum.y, bounds.maximum.y), std::clamp(point.z, bounds.minimum.z, bounds.maximum.z));
		return (closest - point).magnitude();
	}

	const Math::Vector4 StaticColor(0.35f, 0.9f, 0.45f, 0.55f);
	const Math::Vector4 DynamicColor(1.0f, 0.6f, 0.2f, 0.9f);
	const Math::Vector4 SleepingColor(0.4f, 0.6f, 1.0f, 0.8f);
	const Math::Vector4 KinematicColor(0.8f, 0.45f, 1.0f, 0.9f);
	const Math::Vector4 TriggerColor(1.0f, 0.95f, 0.2f, 0.8f);
	const Math::Vector4 QueryColor(0.3f, 0.9f, 1.0f, 0.8f);
	const Math::Vector4 PreviewColor(0.55f, 1.0f, 0.6f, 0.45f);

	// Fills an item for one shape geometry, false when there is nothing to draw
	bool MakeItem(Item& item, const PxGeometry& geometry, const PxTransform& pose, const PxVec3& camera, size_t budget)
	{
		const PxMat33 rotation(pose.q);
		item.Basis = rotation;
		item.Position = pose.p;
		switch (geometry.getType())
		{
		case PxGeometryType::eTRIANGLEMESH:
		{
			const auto& mesh = static_cast<const PxTriangleMeshGeometry&>(geometry);
			item.Edges = &TriangleMeshEdges(*mesh.triangleMesh);
			item.Basis = rotation * mesh.scale.toMat33();
			return true;
		}
		case PxGeometryType::eCONVEXMESH:
		{
			const auto& mesh = static_cast<const PxConvexMeshGeometry&>(geometry);
			item.Edges = &ConvexMeshEdges(*mesh.convexMesh);
			item.Basis = rotation * mesh.scale.toMat33();
			return true;
		}
		case PxGeometryType::eBOX:
			BoxEdges(item.OwnEdges, static_cast<const PxBoxGeometry&>(geometry).halfExtents);
			return true;
		case PxGeometryType::eSPHERE:
		{
			const float radius = static_cast<const PxSphereGeometry&>(geometry).radius;
			Circle(item.OwnEdges, PxVec3(0.0f), PxVec3(1, 0, 0), PxVec3(0, 1, 0), radius, 24);
			Circle(item.OwnEdges, PxVec3(0.0f), PxVec3(1, 0, 0), PxVec3(0, 0, 1), radius, 24);
			Circle(item.OwnEdges, PxVec3(0.0f), PxVec3(0, 1, 0), PxVec3(0, 0, 1), radius, 24);
			return true;
		}
		case PxGeometryType::eCAPSULE:
		{
			// Along x: two rings, four lines and the half circles of the caps
			const auto& capsule = static_cast<const PxCapsuleGeometry&>(geometry);
			const float r = capsule.radius, h = capsule.halfHeight;
			const PxVec3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
			Circle(item.OwnEdges, x * h, y, z, r, 16);
			Circle(item.OwnEdges, -x * h, y, z, r, 16);
			for (const PxVec3& side : { y, -y, z, -z })
			{
				item.OwnEdges.push_back(x * h + side * r);
				item.OwnEdges.push_back(-x * h + side * r);
			}
			Circle(item.OwnEdges, x * h, y, x, r, 8, -PxHalfPi, PxPi);
			Circle(item.OwnEdges, x * h, z, x, r, 8, -PxHalfPi, PxPi);
			Circle(item.OwnEdges, -x * h, y, -x, r, 8, -PxHalfPi, PxPi);
			Circle(item.OwnEdges, -x * h, z, -x, r, 8, -PxHalfPi, PxPi);
			return true;
		}
		case PxGeometryType::eHEIGHTFIELD:
		{
			const PxVec3 local = pose.transformInv(camera);
			HeightFieldEdges(item.OwnEdges, static_cast<const PxHeightFieldGeometry&>(geometry), local, s_settings.MaxDistance, std::min<size_t>(budget, 40000));
			return !item.OwnEdges.empty();
		}
		case PxGeometryType::ePLANE:
		{
			// A plane is x = 0 in its space: a grid around the camera's foot point
			const PxVec3 local = pose.transformInv(camera);
			const float size = std::min(s_settings.MaxDistance, 50.0f);
			for (int i = -10; i <= 10; i++)
			{
				const float t = size * i / 10.0f;
				item.OwnEdges.push_back(PxVec3(0.0f, local.y + t, local.z - size));
				item.OwnEdges.push_back(PxVec3(0.0f, local.y + t, local.z + size));
				item.OwnEdges.push_back(PxVec3(0.0f, local.y - size, local.z + t));
				item.OwnEdges.push_back(PxVec3(0.0f, local.y + size, local.z + t));
			}
			return true;
		}
		default:
			return false;
		}
	}

	Math::Vector4 ColorOf(const PxRigidActor& actor, const PxShape& shape)
	{
		const PxShapeFlags flags = shape.getFlags();
		if (flags & PxShapeFlag::eTRIGGER_SHAPE)
		{
			return TriggerColor;
		}
		if (!(flags & PxShapeFlag::eSIMULATION_SHAPE))
		{
			return QueryColor;
		}
		if (const PxRigidDynamic* dynamic = actor.is<PxRigidDynamic>())
		{
			if (dynamic->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC)
			{
				return KinematicColor;
			}
			return dynamic->isSleeping() ? SleepingColor : DynamicColor;
		}
		return StaticColor;
	}

	void GatherScene(std::vector<Item>& items, const PxVec3& camera, const Math::Matrix& viewProjection)
	{
		PxScene* scene = PhysXManager::GetInstance()->GetScene();
		const PxActorTypeFlags types = PxActorTypeFlag::eRIGID_STATIC | PxActorTypeFlag::eRIGID_DYNAMIC;
		std::vector<PxActor*> actors(scene->getNbActors(types));
		scene->getActors(types, actors.data(), static_cast<PxU32>(actors.size()));
		std::vector<PxShape*> shapes;
		for (PxActor* base : actors)
		{
			PxRigidActor* actor = base->is<PxRigidActor>();
			if (!actor || (!s_settings.Statics && actor->is<PxRigidStatic>()))
			{
				continue;
			}
			const PxBounds3 bounds = actor->getWorldBounds(1.01f);
			const float distance = DistanceTo(bounds, camera);
			if (distance > s_settings.MaxDistance || OutsideView(viewProjection, bounds))
			{
				continue;
			}
			shapes.resize(actor->getNbShapes());
			actor->getShapes(shapes.data(), static_cast<PxU32>(shapes.size()));
			for (PxShape* shape : shapes)
			{
				Item item;
				if (MakeItem(item, shape->getGeometry(), PxShapeExt::getGlobalPose(*shape, *actor), camera, s_settings.MaxLines))
				{
					item.Color = ColorOf(*actor, *shape);
					item.Distance = distance;
					items.push_back(std::move(item));
				}
			}
		}
	}

	// Edit mode: the actors only exist while playing, this is what the mesh components will collide with (the same
	// rules and cached meshes as MeshComponent::Start)
	void GatherPreview(std::vector<Item>& items, const PxVec3& camera, const Math::Matrix& viewProjection)
	{
		PhysXManager* physX = PhysXManager::GetInstance();
		for (const auto& object : ObjectManager::GetMainInstance()->GetGameObjects())
		{
			if (!object->IsActive())
			{
				continue;
			}
			auto mesh = object->GetComponentOfType<MeshComponent>();
			if (!mesh || !mesh->GetMesh() || mesh->GetPhysicsType() == PhysXManager::PhysicsType::NoCollision)
			{
				continue;
			}
			const bool isStatic = mesh->GetPhysicsType() != PhysXManager::PhysicsType::DynamicActor;
			if (isStatic && !s_settings.Statics)
			{
				continue;
			}
			const Math::Matrix& world = object->GetWorldMatrix();
			const auto model = mesh->GetMesh();
			// Model bounds to world space for the culling
			const Math::Vector3 low = model->GetBoundingBoxMin(), high = model->GetBoundingBoxMax();
			PxBounds3 bounds = PxBounds3::empty();
			for (int c = 0; c < 8; c++)
			{
				const Math::Vector3 corner(c & 1 ? high.x : low.x, c & 2 ? high.y : low.y, c & 4 ? high.z : low.z);
				const Math::Vector3 p = corner.Transform(world);
				bounds.include(PxVec3(p.x, p.y, p.z));
			}
			const float distance = DistanceTo(bounds, camera);
			if (distance > s_settings.MaxDistance || OutsideView(viewProjection, bounds))
			{
				continue;
			}
			const auto shape = mesh->GetCollisionShape();
			const bool triangles = mesh->IsTrigger() ? false : shape == MeshComponent::CollisionShape::TriangleMesh ? (isStatic || mesh->IsKinematic())
				: shape == MeshComponent::CollisionShape::Auto && mesh->GetPhysicsType() == PhysXManager::PhysicsType::StaticActor;
			Item item;
			item.Color = mesh->IsTrigger() ? TriggerColor : PreviewColor;
			item.Distance = distance;
			PxTransform pose;
			Math::Vector3 scale;
			if (triangles)
			{
				PhysXManager::DecomposeForShape(world, pose, scale);
				if (PxTriangleMesh* triangleMesh = physX->GetModelTriangleMesh(model.get()))
				{
					MakeItem(item, PxTriangleMeshGeometry(triangleMesh, PxMeshScale(PxVec3(scale.x, scale.y, scale.z))), pose, camera, s_settings.MaxLines);
					items.push_back(std::move(item));
				}
			}
			else if (PxConvexMesh* convexMesh = physX->GetModelConvexMesh(model.get()))
			{
				pose = PhysXManager::MatrixToPxTransform(world);
				scale = world.GetScale();
				MakeItem(item, PxConvexMeshGeometry(convexMesh, PxMeshScale(PxVec3(scale.x, scale.y, scale.z))), pose, camera, s_settings.MaxLines);
				items.push_back(std::move(item));
			}
		}
	}
}

PhysicsVisualizer::Settings& PhysicsVisualizer::GetSettings()
{
	return s_settings;
}

size_t PhysicsVisualizer::GetLastLineCount()
{
	return s_lastLines;
}

size_t PhysicsVisualizer::GetLastSkippedCount()
{
	return s_lastSkipped;
}

void PhysicsVisualizer::Draw()
{
	s_frame++;
	s_lastLines = 0;
	s_lastSkipped = 0;
	if (!s_settings.Enabled || !PhysXManager::GetInstance() || !PhysXManager::GetInstance()->GetScene())
	{
		return;
	}
	const Math::Vector3 cameraPosition = Render::GetCameraPosition();
	const PxVec3 camera(cameraPosition.x, cameraPosition.y, cameraPosition.z);
	const Math::Matrix& viewProjection = Render::GetViewProjectionMatrix();

	std::vector<Item> items;
	bool playing = true;
#ifdef EDITOR
	playing = Editor::GetInstance()->IsStarted();
#endif // EDITOR
	if (playing)
	{
		GatherScene(items, camera, viewProjection);
	}
	else
	{
		GatherPreview(items, camera, viewProjection);
	}

	// Closest first, the budget drops the far ones
	std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.Distance < b.Distance; });
	std::vector<Math::Vector3> points;
	for (const Item& item : items)
	{
		const size_t lines = item.Lines();
		if (s_lastLines + lines > s_settings.MaxLines)
		{
			s_lastSkipped++;
			continue;
		}
		const std::vector<PxVec3>& edges = item.Edges ? *item.Edges : item.OwnEdges;
		points.resize(edges.size());
		for (size_t i = 0; i < edges.size(); i++)
		{
			const PxVec3 p = item.Basis * edges[i] + item.Position;
			points[i] = Math::Vector3(p.x, p.y, p.z);
		}
		Render::DrawLines(points.data(), points.size(), item.Color);
		s_lastLines += lines;
	}

	// Meshes not seen for a while (other scenes, rebuilt brushes) give their edges back
	if (s_frame % 600 == 0)
	{
		for (auto it = s_edges.begin(); it != s_edges.end();)
		{
			it = s_frame - it->second.LastUsed > 1800 ? s_edges.erase(it) : std::next(it);
		}
	}
}
