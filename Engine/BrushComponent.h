#pragma once
#include "Component.h"
#include "BrushGeometry.h"
#include "Matrix.h"

class Mesh;
class DefaultMaterial;

namespace physx
{
	class PxRigidActor;
}

// Level geometry built from brushes (convex solids) in the level builder. Every face has its own surface,
// textures are projected from world space so they tile seamlessly across faces and brushes
class BrushComponent : public Component
{
public:
	BrushComponent(GameObject* owner);
	BrushComponent(GameObject* owner, BrushComponent* brushComponent);
	~BrushComponent();

	Component::Type GetComponentType() override { return Component::Type::Brush; }

	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override;
	void Render() override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	void DrawGizmos(bool selected) override;
#endif // EDITOR

	// Solids are in the owner's local space. Call MarkDirty after changing them
	std::vector<Brush::Solid>& GetSolids() { return m_solids; }
	void SetSolids(std::vector<Brush::Solid> solids);
	void MarkDirty() { m_geometryDirty = true; }

	// Solid in world space, face order is the same as in the local solid
	Brush::Solid GetWorldSolid(size_t solid) const;
	// Replaces a solid with one given in world space
	void SetWorldSolid(size_t solid, const Brush::Solid& worldSolid);
	// World space polygons of a solid, for outlines and picking in the editor
	std::vector<Brush::Polygon> GetWorldPolygons(size_t solid);

	// Closest face under a world space ray
	bool Raycast(const Math::Vector3& origin, const Math::Vector3& direction, float& distance, int& solid, int& face);

	// World space triangles of every face, clockwise. Used for navmesh generation
	void GatherTriangles(std::vector<Math::Vector3>& vertices, std::vector<int>& indices);

	// Lays the texture once over the face
	void FitSurface(size_t solid, size_t face);

	bool HasCollision() const { return m_collision; }
	void SetCollision(bool collision) { m_collision = collision; }

	// Edges of world polygons, pulled toward the camera so they do not z-fight with the faces. Width is in pixels,
	// hiddenAlpha above 0 also draws the edges behind geometry that faint
	static void DrawEdges(const std::vector<Brush::Polygon>& polygons, const Math::Vector4& color, float width = 1.0f, float hiddenAlpha = 0.0f);
	static void DrawEdge(const Math::Vector3& start, const Math::Vector3& end, const Math::Vector4& color, float width = 1.0f, float hiddenAlpha = 0.0f);

	// Moves the static actor with the owner, e.g. when a script moves the object
	void SyncActorToOwner();

	// Material a surface is drawn with. Textures get a generated material, with normal, roughness, metallic
	// and ambient occlusion maps found next to them by name (brick_albedo.png, brick_normal.png...)
	static std::shared_ptr<DefaultMaterial> GetSurfaceMaterial(const std::string& name);
	// Forgets generated materials and missing files, e.g. after textures were added to the project
	static void ClearSurfaceCache();

	// The level builder hides brushes whose bottom is above a height (ceilings, upper stories) to work inside rooms.
	// Not while playing. FLT_MAX shows everything. Probe and GI captures wait while anything is hidden
	static void SetEditorHideAbove(float height) { s_hideAbove = height; }
	static bool IsEditorHiding() { return s_hideAbove < FLT_MAX; }
	bool IsHiddenInEditor() const { return !m_simulating && m_worldBottom >= s_hideAbove; }

	struct SurfaceMesh
	{
		std::shared_ptr<DefaultMaterial> Material;
		std::shared_ptr<Mesh> Mesh;
	};
	// What the brush is drawn with, one mesh per material in local space. Rebuilt (new meshes) when the brush is drawn
	// after it changed or moved in the editor
	const std::vector<SurfaceMesh>& GetSurfaceMeshes() const { return m_meshes; }

private:
	void RebuildPolygons();
	void RebuildMeshes();
	void ReleaseActor();

	std::vector<Brush::Solid> m_solids;
	bool m_collision = true;

	// Local polygons of every solid
	std::vector<std::vector<Brush::Polygon>> m_polygons;
	bool m_geometryDirty = true;

	std::vector<SurfaceMesh> m_meshes;
	// UVs come from world space, the meshes are rebuilt when the object moves in the editor
	Math::Matrix m_builtMatrix;
	bool m_meshesBuilt = false;
	// While playing the textures stay on the object, so moving brushes (doors, lifts) keep their look
	bool m_simulating = false;
	// Lowest world height of the brush, from the last mesh build
	float m_worldBottom = -FLT_MAX;
	static float s_hideAbove;

	physx::PxRigidActor* m_actor = nullptr;
};
