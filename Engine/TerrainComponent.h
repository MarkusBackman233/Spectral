#pragma once
#include <cfloat>
#include "Component.h"
#include "pch.h"
#include <wrl/client.h>
#include <d3d11.h>
#include <map>
#include <unordered_map>
#include <memory>
#include <array>
#include "Vector2.h"
#include "Vector3.h"
#include "Vector4.h"
#include "Matrix.h"
#include "InstanceManager.h"

namespace physx
{
	class PxRigidActor;
	class PxShape;
}

class Model;
class Texture;
class DefaultMaterial;
class Shader;
class Mesh;

// Rectangle of grid indices, [X0, X1) x [Z0, Z1). Cells or vertices, depending on the map
struct TerrainRect
{
	int X0 = 0;
	int Z0 = 0;
	int X1 = 0;
	int Z1 = 0;

	bool IsEmpty() const { return X1 <= X0 || Z1 <= Z0; }
	void Add(const TerrainRect& other);
	TerrainRect Clamped(int width, int height) const;
	TerrainRect Expanded(int amount) const { return { X0 - amount, Z0 - amount, X1 + amount, Z1 + amount }; }
};

// The heavy part of a terrain: heights, layer paint, holes, grass density and the painted detail meshes, all in
// terrain space (meters from the terrain's corner, y up). Saved to its own file (TerrainData::File) when the scene is
// saved. Components that load the same file share one TerrainData, so the undo of an inspector edit (which replaces the
// component) keeps the unsaved terrain
class TerrainData
{
public:
	static constexpr int MaxLayers = 8;
	static constexpr int MaxGrassTypes = 4;
	static constexpr int PhysicsChunkCells = 128; // Cells per PhysX height field
	static constexpr int PatchQuads = 32;		  // Quads per side of the finest LOD patch
	static constexpr int GrassTileCells = 8;	  // Cells per side of a grass tile (the unit grass is culled in)
	// Cells around a tile that count towards its maxima: the grass VS reads the maps bilinearly (half a cell into the
	// next tile), moves the lookup by noise up to 1.5 cells (TerrainGrassCell) and clumps pull blades up to about a
	// clump's size, so grass reaches past the tile's own cells
	static constexpr int GrassTileBorder = 3;

	~TerrainData();

	// A flat terrain of resolution x resolution cells
	void Create(int resolution, float cellSize, float height);
	bool IsValid() const { return Resolution > 0 && !Heights.empty(); }
	int VertexCount() const { return Resolution + 1; }
	float GetSize() const { return Resolution * CellSize; }

	// ---- Maps. Heights are per grid vertex ((Resolution + 1)^2), the others per cell (Resolution^2)
	int Resolution = 0;
	float CellSize = 1.0f;
	std::vector<float> Heights;
	std::array<std::vector<uint32_t>, 2> Splat; // RGBA8: weights of layers 0-3 and 4-7, adding up to 255
	std::vector<uint8_t> Holes;					// 1 = hole
	std::vector<uint32_t> Grass;				// RGBA8: density of grass types 0-3
	// Painted detail meshes in terrain space, per model file
	std::map<std::string, std::vector<Math::Matrix>> Details;

	float GetHeight(int x, int z) const; // Grid vertex, clamped to the grid
	// Height at a cell coordinate (terrain space xz / CellSize), on the same triangles the terrain is drawn and collides with
	float SampleHeight(float cellX, float cellZ) const;
	Math::Vector3 SampleNormal(float cellX, float cellZ) const;
	bool IsHole(float cellX, float cellZ) const;
	// 0..1 paint weight of a layer in the cell
	float GetLayerWeight(float cellX, float cellZ, int layer) const;
	// The paint weight as the terrain draws it: read at PaintCell (the shaders' TerrainPaintCell), bilinear between cells
	float GetDrawnLayerWeight(float cellX, float cellZ, int layer) const;
	// The noise-moved cell coordinate the paint and grass maps are read at (irregular outlines instead of cell squares),
	// the same as TerrainPaintCell in SpectralTerrain.hlsli
	static void PaintCell(float& cellX, float& cellZ);
	float GetGrassDensity(float cellX, float cellZ, int grassType) const;
	// The heaviest layer in the cell, -1 off the terrain
	int GetDominantLayer(float cellX, float cellZ) const;
	void GetHeightRange(float& minHeight, float& maxHeight) const;

	// ---- Changes: whoever edits the maps reports the rectangle, uploads and caches follow
	void HeightsChanged(const TerrainRect& vertices); // Also updates normals, LOD bounds. Physics: PhysicsChanged
	void PaintChanged(const TerrainRect& cells);
	void HolesChanged(const TerrainRect& cells);
	void GrassChanged(const TerrainRect& cells);
	void DetailsChanged();
	// Rebuilds the collision of the chunks the rectangle (vertices) touches. Costly, the editor calls it after a stroke
	void PhysicsChanged(const TerrainRect& vertices);
	void AllChanged();

	bool Dirty = false; // Unsaved changes
	unsigned int Version = 0;		 // Bumped by every change
	unsigned int DetailVersion = 0;	 // Bumped when Details change
	std::vector<unsigned int> ChunkPhysicsVersion;
	int GetPhysicsChunksPerSide() const { return (Resolution + PhysicsChunkCells - 1) / PhysicsChunkCells; }

	// ---- GPU copies, created and updated by Upload (before drawing)
	void Upload(ID3D11Device* device, ID3D11DeviceContext* context);
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> HeightSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> NormalSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> SplatSRV[2];
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> HoleSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GrassSRV;
	bool HasHoles() const { return m_holeCount > 0; }

	// ---- LOD bounds: min/max height per patch node, level 0 = PatchQuads cells, each level doubles
	int GetLodLevels() const { return static_cast<int>(m_nodeBounds.size()); }
	// Every cell of the node is a hole (or past the grid): nothing to draw. Segments that were never added are holes
	bool IsNodeEmpty(int level, int x, int z) const;
	int GetNodesPerSide(int level) const;
	Math::Vector2 GetNodeBounds(int level, int x, int z) const;

	// ---- Grass tiles: highest grass density (4 types) and layer weight (8 layers) in every GrassTileCells tile and
	// GrassTileBorder cells around it, 0..255
	int GetGrassTilesPerSide() const { return m_grassTilesPerSide; }
	const std::array<uint8_t, 12>& GetGrassTileMax(int x, int z) const { return m_grassTileMax[z * m_grassTilesPerSide + x]; }

	// ---- Files
	std::filesystem::path File; // Relative to the project
	bool Save();
	bool Load(const std::filesystem::path& file);
	// Saves every loaded terrain with unsaved changes (when the scene is saved)
	static void SaveAll();
	// The loaded data of a file, null when nothing has it loaded
	static std::shared_ptr<TerrainData> Find(const std::filesystem::path& file);
	static void Register(const std::shared_ptr<TerrainData>& data);
	// A file name in Terrain/ that no loaded terrain or file on disk uses
	static std::filesystem::path MakeUniqueFile(const std::string& baseName);
	std::shared_ptr<TerrainData> Clone() const;

	// Grid helpers
	static uint32_t PackNormal(const Math::Vector3& normal);

private:
	void UpdateNormals(const TerrainRect& vertices);
	void UpdateNodeBounds(const TerrainRect& vertices);
	void UpdateGrassTiles(const TerrainRect& cells);
	void UpdateNodeEmpty(const TerrainRect& cells);
	void CountHoles();
	void BuildCaches();

	std::vector<uint32_t> m_normals; // R16G16_SNORM: x, z of each vertex normal
	std::vector<std::vector<Math::Vector2>> m_nodeBounds;
	std::vector<std::vector<uint8_t>> m_nodeEmpty; // Per LOD level like m_nodeBounds
	std::vector<std::array<uint8_t, 12>> m_grassTileMax;
	int m_grassTilesPerSide = 0;
	int m_holeCount = 0;

	// What changed since the last Upload
	TerrainRect m_dirtyHeights;
	TerrainRect m_dirtySplat;
	TerrainRect m_dirtyHoles;
	TerrainRect m_dirtyGrass;
	bool m_gpuCreated = false;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_heightTexture;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_normalTexture;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_splatTexture[2];
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_holeTexture;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_grassTexture;
};

// A paint layer: a material (its base color, normal and roughness textures) and how it tiles and blends
struct TerrainLayer
{
	std::shared_ptr<DefaultMaterial> Material;
	float TileSize = 4.0f;		  // Meters per texture repeat
	float HeightBlend = 0.6f;	  // How much the texture's brightness pushes the layer through its neighbours
	float HeightOffset = 0.0f;	  // Added to the layer's height for the blend
	float NormalStrength = 1.0f;
	bool Triplanar = false;		  // Projected from the sides on steep ground (cliffs without stretching)
	float TriplanarSteepness = 0.35f;
	float AOStrength = 1.0f;

	// Auto paint: the layer covers ground within these heights (meters, terrain space) and slopes (degrees)
	bool UseRules = false;
	float RuleHeightMin = -1000.0f;
	float RuleHeightMax = 10000.0f;
	float RuleSlopeMin = 0.0f;
	float RuleSlopeMax = 90.0f;
	float RuleFade = 5.0f;		// Meters / degrees over which a rule fades out
	float RuleNoise = 0.0f;		// Breaks the edges up, 0..1
	float RuleStrength = 1.0f;
};

// Grass grown from the density map (painted, or following a paint layer), drawn as blades near the camera
struct TerrainGrassType
{
	std::string Name = "Grass";
	bool Enabled = true;
	Math::Vector3 BaseColor = Math::Vector3(0.10f, 0.22f, 0.03f);
	Math::Vector3 TipColor = Math::Vector3(0.42f, 0.58f, 0.12f);
	Math::Vector3 DryColor = Math::Vector3(0.55f, 0.48f, 0.22f);
	float DryAmount = 0.3f;
	float HeightMin = 0.3f;
	float HeightMax = 0.7f;
	float Width = 0.06f;
	float Density = 22.0f;		// Blades per square meter at full density
	float Clumping = 0.65f;		// Share of the blades that grow in tufts
	float ClumpSize = 0.6f;		// Meters across a tuft
	float GroundTint = 0.6f;	// How much the ground under the grass takes on its color
	float Bend = 0.25f;
	float WindStrength = 0.35f;
	float WindSpeed = 1.2f;
	float MaxDistance = 80.0f;
	float Roughness = 0.8f;
	float NormalBlend = 0.35f;
	float Variation = 0.15f;
	float FieldVariation = 0.35f;	// Slow hue changes over the field (lush to yellowed), tens of meters across
	float Translucency = 0.6f;		// Sunlight shining through the blades from behind
	float Roundness = 0.6f;			// How far the normals tilt outwards across the blade, so it shades like a curved blade
	float DistantThickness = 0.0f;	// Smallest blade width on screen in pixels: far blades thinner than a pixel flicker
	float FaceCamera = 0.6f;		// Smallest share of its width a blade shows on screen: edge-on blades turn towards the camera
	float BladeDetail = 0.5f;		// Built-in midrib, edges and veins (used without a blade texture)
	std::shared_ptr<Texture> BladeTexture; // Optional: u across the blade, v from the tip down to the root
	bool CastShadows = true;		// Into the near sun cascades
	int Segments = 4;
	int Layer = -1;				// A paint layer that grows this grass by itself, -1 = only painted density
	float LayerDensity = 1.0f;	// Density where that layer is fully painted
};

// A mesh scattered with the detail brush (rocks, bushes, trees)
struct TerrainDetailType
{
	std::shared_ptr<Model> Model;
	bool Selected = true;		// The brush paints the selected ones
	float Density = 4.0f;		// Per 100 square meters
	float MinSpacing = 1.5f;	// Meters between instances of any detail
	float ScaleMin = 0.8f;
	float ScaleMax = 1.25f;
	bool RandomYaw = true;
	float AlignToNormal = 0.0f; // 0 = upright, 1 = follows the ground
	float Sink = 0.0f;			// Meters into the ground
	float SlopeMax = 60.0f;		// Degrees, steeper ground gets none
	float CullDistance = 300.0f;
	// What the painted copies collide with while the game plays. Auto: generated trees their trunk (bushes nothing),
	// other models their convex hull
	enum class CollisionShape { None, Auto, Trunk, ConvexHull, TriangleMesh };
	CollisionShape Collision = CollisionShape::Auto;
};

class TerrainComponent : public Component
{
public:
	TerrainComponent(GameObject* owner);
	~TerrainComponent();

	Component::Type GetComponentType() override { return Component::Type::Terrain; };
	void OnActiveChanged(bool active) override;
	// Painted details get their collision while the game plays (like mesh components, which make theirs at start)
	void Start() override;
	void Reset() override;
	void Render() override;
	void Update(float deltaTime) override;

	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
#endif // EDITOR

	// ---- Data
	bool HasData() const { return m_data && m_data->IsValid(); }
	TerrainData* GetData() const { return m_data.get(); }
	const std::shared_ptr<TerrainData>& GetSharedData() const { return m_data; }
	// Replaces the terrain with a flat one
	void CreateFlat(int resolution, float cellSize, float height);
	// Replaces the terrain's data (generators, undo of a recreate)
	void SetData(std::shared_ptr<TerrainData> data);
	// Another live terrain uses the same data (a duplicated object): gives this one its own copy
	bool IsDataShared() const;
	void MakeDataUnique();

	// ---- Placement: terrain space is the object's position and rotation (scale is not used, set the cell size instead)
	Math::Matrix GetTerrainToWorld() const;
	Math::Vector3 WorldToTerrain(const Math::Vector3& world) const;
	Math::Vector3 TerrainToWorld(const Math::Vector3& local) const;
	float GetTerrainSize() const { return HasData() ? m_data->GetSize() : 0.0f; }

	// ---- Queries in world space. False/0 off the terrain or in a hole
	// hitHoles: holes count as ground (the hole brush has to point at them)
	bool Raycast(const Math::Vector3& origin, const Math::Vector3& direction, float maxDistance, float& distance, bool hitHoles = false) const;
	bool GetHeightAt(const Math::Vector3& worldPosition, float& height) const;
	Math::Vector3 GetNormalAt(const Math::Vector3& worldPosition) const;
	int GetLayerAt(const Math::Vector3& worldPosition) const;
	float GetLayerWeightAt(const Math::Vector3& worldPosition, int layer) const;
	bool IsHoleAt(const Math::Vector3& worldPosition) const;
	// Old name, terrain space position (x, z), 0 off the terrain
	float GetHeightAtPosition(const Math::Vector3& terrainPosition) const;

	// ---- Settings
	std::vector<TerrainLayer>& GetLayers() { return m_layers; }
	std::vector<TerrainGrassType>& GetGrassTypes() { return m_grassTypes; }
	std::vector<TerrainDetailType>& GetDetailTypes() { return m_detailTypes; }
	std::string GetLayerName(int layer) const;

	struct Settings
	{
		float HeightBlend = 0.25f;		// Height difference layers blend over
		float MacroVariation = 0.18f;	// Slow brightness noise against tiling
		float FarStart = 25.0f;			// Layer textures switch to a larger scale from here...
		float FarRange = 60.0f;			// ...over this many meters
		float FarScale = 0.3f;
		float LodDistance = 3.0f;		// Patch LOD ranges in patch sizes, higher = more detail further out
		bool CastShadows = true;
		bool Collision = true;
		float WindDirection = 30.0f;	// Degrees around y, for the grass (when UseSceneWind is off)
		bool UseSceneWind = true;		// Grass blows with the scene's wind (direction, and its strength scales the grass's)
		bool GrassInteraction = true;	// Characters push the grass aside
		float GrassDistanceScale = 1.0f;
		float ColorMapStrength = 0.0f;
		float ColorMapDistance = 300.0f;
		// Ground details: the tiny meshes the layer materials list (DefaultMaterial::GetGroundDetails), scattered in a
		// pool of cells around the camera
		bool GroundDetails = true;
		float GroundDetailDistance = 30.0f;	// Meters from the camera, they shrink away over the last quarter
		float GroundDetailDensity = 1.0f;	// Scales every material's density
	};
	Settings& GetSettings() { return m_settings; }
	// Ground detail copies drawn this frame (all their mesh parts)
	size_t GetGroundDetailCount() const { return m_groundMatrices.size(); }
	const std::vector<Math::Matrix>& GetGroundDetailMatrices() const { return m_groundMatrices; }
	std::shared_ptr<Texture> GetColorMap() const { return m_colorMap; }

	// A project shader (includes SpectralTerrain.hlsli) instead of the standard TerrainSurface, null = standard
	std::shared_ptr<Shader> GetShader() const { return m_shader; }
	void SetShader(std::shared_ptr<Shader> shader) { m_shader = std::move(shader); }
	std::map<std::string, std::shared_ptr<Texture>>& GetShaderTextures() { return m_shaderTextures; }
	std::map<std::string, Math::Vector4>& GetShaderParameters() { return m_shaderParameters; }

	// Painted details as draw batches (world space), rebuilt when they or the object change
	struct DetailBatch
	{
		std::shared_ptr<Mesh> Mesh;
		std::shared_ptr<DefaultMaterial> Material;
		InstanceManager::InstanceData Instances;
		bool Billboard = false;
		std::shared_ptr<BillboardVertexData> BillboardData;
		Math::Vector3 Center;
		float CullDistance = 300.0f;
		// Models with LODs (generated trees): drawn while the camera's distance to the box around the batch's
		// instances is in [MinDistance, CullDistance). Group = the physics chunk, whose far instances are one Coarse
		// batch of the last LOD (impostors) instead of many small ones
		float MinDistance = 0.0f;
		bool UseBox = false;
		Math::Vector3 BoxMin;
		Math::Vector3 BoxMax;
		int Group = -1;
		bool Coarse = false;
	};
	// Painted models with LODs: near buckets pick each tree's LODs every frame (exactly the ones its distance needs,
	// two inside a cross fade) into one dynamic buffer; a bucket past every geometry LOD draws its static impostors
	struct LodModelBatches
	{
		struct Part
		{
			std::shared_ptr<Mesh> Mesh;
			std::shared_ptr<DefaultMaterial> Material;
			Math::Matrix Local;
			bool Identity = true;
		};
		std::shared_ptr<Model> Model;
		std::vector<std::vector<Part>> Lods;
		float Radius = 1.0f;
		float CullDistance = 300.0f;
	};
	struct LodBucket
	{
		int ModelIndex = 0;
		int Group = -1;
		std::vector<Math::Matrix> Poses;
		std::vector<float> Scales;
		Math::Vector3 Low;
		Math::Vector3 High;
		float MaxScale = 0.01f;
		float ImpostorOnlyFrom = FLT_MAX;	// From this distance (to the nearest tree) every tree is past its geometry LODs
		std::vector<DetailBatch> Impostors; // Static, drawn then
	};
	struct DetailGroup
	{
		Math::Vector3 BoxMin;
		Math::Vector3 BoxMax;
		float CoarseStart = FLT_MAX; // From this distance on every instance draws its last LOD
		bool DrawCoarse = false;	 // This frame
	};

	physx::PxRigidActor* GetActor();

	// Takes a painted detail out while the game plays (a felled tree becomes objects, TreeCutting.h). Its collision is
	// rebuilt right away, so nothing spawned in its place starts inside it. Reset puts every removed copy back
	bool RemovePaintedDetail(const std::string& modelName, size_t index);

#ifdef EDITOR
	// Inspector UI for a new terrain: size and how to start it (flat, height map, generated)
	void CreationEditor();
	// UI for one layer, grass type or detail, shared by the inspector and the terrain editor. True when changed
	bool EditLayer(int index);
	bool EditGrassType(int index);
	bool EditDetailType(int index);
	// Thumbnails of the layers, click selects. True when the selection changed
	bool LayerPalette(int& selected, float thumbnailSize);
	// Removes a layer, its paint goes to the others (with an undo step for the paint)
	void RemoveLayer(int index);
	void RemoveGrassType(int index);
	void ShaderEditor();
	void SettingsEditor();
#endif

private:
	void SyncPhysics();
	void ReleasePhysics();
	// One static actor with a shape per painted detail that has collision, following the terrain like m_actor
	void BuildDetailCollision();
	void ReleaseDetailCollision();
	void RebuildPhysicsChunk(int chunkX, int chunkZ);
	void RebuildDetailBatches();
	void LoadLegacyTerrain();

	std::shared_ptr<TerrainData> m_data;
	std::vector<TerrainLayer> m_layers;
	std::vector<TerrainGrassType> m_grassTypes;
	std::vector<TerrainDetailType> m_detailTypes;
	Settings m_settings;
	std::shared_ptr<Texture> m_colorMap;
	std::shared_ptr<Shader> m_shader;
	std::map<std::string, std::shared_ptr<Texture>> m_shaderTextures;
	std::map<std::string, Math::Vector4> m_shaderParameters;

	physx::PxRigidActor* m_actor = nullptr;
	physx::PxRigidActor* m_detailActor = nullptr;
	unsigned int m_detailCollisionVersion = 0;
	bool m_detailCollisionWanted = false; // Between Start and Reset
	std::vector<std::pair<std::string, Math::Matrix>> m_removedDetails; // RemovePaintedDetail, put back on Reset
	bool m_dirtyBeforeRemovals = false;
	std::vector<physx::PxShape*> m_chunkShapes;
	std::vector<unsigned int> m_chunkPhysicsVersion;
	Math::Matrix m_actorPose;
	bool m_collisionBuilt = false;

	std::vector<DetailBatch> m_detailBatches;
	std::vector<DetailGroup> m_detailGroups;
	std::vector<LodModelBatches> m_lodModels;
	std::vector<LodBucket> m_lodBuckets;
	// The frame's per tree matrices of the near buckets
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_frameInstanceBuffer;
	uint32_t m_frameInstanceCapacity = 0;
	std::vector<Math::Matrix> m_frameMatrices;
	void QueueNearTrees(const Math::Vector3& camera);

	// ---- Ground details. A cell is filled once when it comes within reach (its own random seed, so the same pebbles are
	// back where they were) and dropped when it leaves; every frame the kept cells' copies go into one buffer
	static constexpr float GroundCellSize = 4.0f; // Meters, terrain space
	struct GroundKind // One ground detail of one layer's material
	{
		std::shared_ptr<Model> Model;
		int Layer = 0;
		float Density = 0.0f;
		float ScaleMin = 1.0f;
		float ScaleMax = 1.0f;
		float AlignToGround = 0.0f;
		float Sink = 0.0f;
		bool CastShadows = false;
		struct Part
		{
			std::shared_ptr<Mesh> Mesh;
			std::shared_ptr<DefaultMaterial> Material;
			Math::Matrix Local;
			bool Identity = true;
			// Lower detail copies of Mesh (MeshSimplifier, never saved) and how far each moved the surface (model
			// units). A copy is drawn with the coarsest one whose error stays under about a pixel on screen
			std::vector<std::shared_ptr<::Mesh>> Lods;
			std::vector<float> LodErrors;
			float LocalScale = 1.0f;
		};
		std::vector<Part> Parts;
		float Radius = 0.0f; // Of the model at scale 1, for the batch bounds
		size_t ModelHash = 0; // The model's meshes and materials when the kind was made (ModelDrawHash)
	};
	struct GroundCell
	{
		std::vector<std::vector<Math::Matrix>> Poses; // Per kind, terrain space
	};
	void QueueGroundDetails(const Math::Matrix& toWorld);
	size_t GroundDetailSignature() const;
	void RebuildGroundKinds();
	void FillGroundCell(int cellX, int cellZ, GroundCell& cell) const;
	std::vector<GroundKind> m_groundKinds;
	// Simplified copies of the ground detail meshes, kept while the mesh is the same (painting rebuilds the kinds often)
	struct GroundLods
	{
		std::weak_ptr<::Mesh> Source;
		uint32_t Version = 0;
		std::vector<std::shared_ptr<::Mesh>> Meshes;
		std::vector<float> Errors;
	};
	std::unordered_map<const ::Mesh*, GroundLods> m_groundLodCache;
	const GroundLods& GetGroundLods(const std::shared_ptr<::Mesh>& mesh);
	std::unordered_map<int64_t, GroundCell> m_groundCells;
	size_t m_groundSignature = 0;
	std::vector<Math::Matrix> m_groundMatrices;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_groundBuffer;
	uint32_t m_groundCapacity = 0;
	unsigned int m_detailBatchVersion = ~0u;
	Math::Matrix m_detailBatchMatrix;
	const TerrainData* m_detailBatchData = nullptr;
	// The models the batches were made from and their meshes / materials then: a change rebuilds the batches
	std::vector<std::shared_ptr<Model>> m_detailModels;
	size_t m_detailModelHash = 0;

	// Creation settings shown before the terrain exists
	int m_newResolution = 512;
	float m_newCellSize = 1.0f;
	float m_newHeight = 0.0f;
	float m_importHeightScale = 100.0f;
	std::shared_ptr<Texture> m_importTexture;
	// Inspector selections
	int m_selectedLayer = 0;
	int m_selectedGrass = 0;
	int m_selectedDetail = 0;

	friend class TerrainRenderer;
};
