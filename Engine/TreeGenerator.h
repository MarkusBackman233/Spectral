#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <rapidjson/document.h>
#include "Json.h"
#include "Vector3.h"

class Mesh;
class Model;
class Texture;
class DefaultMaterial;

// Procedural trees and bushes (VegetationComponent, the terrain's detail brush). Docs/Vegetation.md
//
// A tree is grown from its settings and seed: trunk(s), up to three levels of branches, leaf or needle cards on the
// outer twigs. Everything about it is generated, the geometry for three levels of detail, the bark and leaf textures,
// and an impostor (the tree photographed from 8 sides on the CPU) for the far distance. The materials draw with the
// vegetation shaders the engine writes into the project (Vegetation/Shaders), which bend the tree in the scene's wind
// (Scene Settings > Wind and Weather) and put rain and snow on it.
//
// Vertex colors carry what the wind and the lighting need: r = ambient occlusion (dark inside the crown),
// g = branch sway weight, b = leaf flutter weight, a = random phase per main branch.
namespace TreeGen
{
	enum class BarkStyle : int { Furrowed, Plated, Birch, Smooth, Count };
	enum class LeafStyle : int { Broadleaf, Round, Needles, Small, Count };
	enum class CrownShape : int { Conical, Rounded, Columnar, Spreading, Count };

	const char* GetBarkStyleName(BarkStyle style);
	const char* GetLeafStyleName(LeafStyle style);
	const char* GetCrownShapeName(CrownShape shape);

	// One level of branches growing out of the level before (level 0 grows out of the trunk)
	struct BranchLevel
	{
		int Count = 20;				// Per parent (trunk: in total, deeper levels: for an average length parent)
		float Length = 0.4f;		// Trunk children: fraction of the tree's height, deeper: of the parent's length
		float Angle = 50.0f;		// Degrees away from the parent
		float Radius = 0.5f;		// Base radius as a fraction of the parent's radius where it grows out
		float Gravity = 0.1f;		// Bends down along the branch, negative = curves up
		float Wobble = 0.2f;		// Random bending
		float Start = 0.15f;		// Where along the parent the children start (0..1)
	};

	struct TreeSettings
	{
		std::string Preset = "Oak";
		uint32_t Seed = 1;

		// ---- Trunk
		float Height = 14.0f;		// Meters, at scale 1
		float TrunkRadius = 0.32f;
		float TrunkTaper = 0.15f;	// Radius at the top as a fraction of the base
		float RootFlare = 0.6f;		// Roots spreading at the base
		float TrunkWobble = 0.2f;
		float Lean = 0.03f;
		int Stems = 1;				// Bushes: several stems from the ground
		float StemSpread = 25.0f;	// Degrees the stems lean outwards

		// ---- Crown
		CrownShape Crown = CrownShape::Rounded;
		float CrownStart = 0.3f;	// Branches start at this fraction of the height
		float Upward = 0.15f;		// Branches turn towards the light
		int Levels = 3;				// Branch levels, 1..3
		BranchLevel Branches[3];

		// ---- Leaves
		LeafStyle Leaves = LeafStyle::Broadleaf;
		float LeafSize = 0.45f;		// Meters across a leaf card
		float LeafDensity = 1.0f;	// Cards per twig
		Math::Vector3 LeafColor = Math::Vector3(0.28f, 0.42f, 0.12f); // sRGB
		float LeafColorVariation = 0.25f;
		float Autumn = 0.0f;		// 0 = summer, 1 = every leaf turned
		float Translucency = 0.65f; // Sunlight through the leaves

		// ---- Bark
		BarkStyle Bark = BarkStyle::Furrowed;
		Math::Vector3 BarkColor = Math::Vector3(0.38f, 0.32f, 0.27f); // sRGB
		float BarkTiling = 2.0f;	// Texture repeats around the trunk
		float Moss = 0.15f;			// Green on the upward side of the trunk and branches

		// ---- Your own textures (file names in the project, empty = generated). Bark: any tileable bark, the normal
		// map DirectX style. Leaves: LeafAtlasCells x LeafAtlasCells clusters (1 = the whole texture is one cluster),
		// each with its stem at the bottom middle and growing up; the cut out in the albedo's alpha or a separate
		// opacity map (red channel). The impostor is baked from these too
		std::string BarkAlbedoFile;
		std::string BarkNormalFile;
		std::string LeafAlbedoFile;
		std::string LeafNormalFile;
		std::string LeafOpacityFile;
		int LeafAtlasCells = 2;
		int LeafTextureCells() const { return LeafAlbedoFile.empty() ? 2 : LeafAtlasCells; }

		// ---- Wind (meters at wind strength 1, scaled with the tree)
		float TrunkBend = 0.25f;
		float BranchSway = 0.12f;
		float LeafFlutter = 0.03f;

		// ---- Optimization: LOD 0, 1, 2 and the impostor end at these distances (meters at scale 1). Beyond the last
		// the tree isn't drawn
		float LodDistances[4] = { 25.0f, 55.0f, 110.0f, 900.0f };
		bool Impostor = true;
		int TextureSize = 1024;
	};

	const std::vector<std::string>& GetPresetNames();
	// Settings of a preset (Oak, Birch, Spruce, Pine, Bush...), the Oak for unknown names
	TreeSettings MakePreset(const std::string& name);

	Json::Object SaveSettings(const TreeSettings& settings);
	void LoadSettings(const rapidjson::Value& object, TreeSettings& settings);
	// Hash of everything that changes the textures (texturesOnly) or the whole tree
	uint64_t HashSettings(const TreeSettings& settings, bool texturesOnly);

	// RGBA8 image, rows top down
	struct Image
	{
		int Width = 0;
		int Height = 0;
		std::vector<uint8_t> Pixels;
		void Resize(int width, int height) { Width = width; Height = height; Pixels.assign(static_cast<size_t>(width) * height * 4, 0); }
		uint8_t* At(int x, int y) { return &Pixels[(static_cast<size_t>(y) * Width + x) * 4]; }
		const uint8_t* At(int x, int y) const { return &Pixels[(static_cast<size_t>(y) * Width + x) * 4]; }
	};

	// Bark: albedo (sRGB) + normal map (alpha = cavity occlusion). Leaves: 2x2 atlas of leaf clusters or needle sprays,
	// albedo alpha = the cut out, normal alpha = how much light passes through
	struct TreeTextures
	{
		Image BarkAlbedo;
		Image BarkNormal;
		Image LeafAlbedo;
		Image LeafNormal;
	};
	void GenerateTextures(const TreeSettings& settings, TreeTextures& textures);

	struct TreeGeometry
	{
		struct Lod
		{
			std::shared_ptr<Mesh> Bark;
			std::shared_ptr<Mesh> Leaves;
		};
		std::vector<Lod> Lods;				// 3 levels, LOD 0 is the full tree
		std::shared_ptr<Mesh> Impostor;		// Camera facing quad (TreeImpostor shader)
		float Radius = 1.0f;				// Around the trunk in xz
		float MinY = 0.0f;
		float MaxY = 1.0f;
		int CountTriangles(int lod) const;
	};
	// CPU data only (vertexes / indices32), the caller makes the GPU buffers
	void GenerateGeometry(const TreeSettings& settings, TreeGeometry& geometry);

	// The tree photographed from ImpostorFrames directions around it (orthographic, LOD 1), side by side in one row.
	// Albedo alpha = coverage, normal in each frame's own space (x right, y up, z towards the camera), normal alpha =
	// translucency (1 on leaves)
	constexpr int ImpostorFrames = 8;
	void BakeImpostor(const TreeSettings& settings, const TreeGeometry& geometry, const TreeTextures& textures, Image& albedo, Image& normal);

	// A tree ready to draw: the model (LOD 0..2 + impostor, materials bark / leaves / impostor with the vegetation
	// shaders) and the textures it uses. Shared by every object with the same settings
	struct TreeAsset
	{
		std::shared_ptr<Model> Model;
		std::shared_ptr<TreeTextures> Images;
		Image ImpostorAlbedo;
		Image ImpostorNormal;
		std::vector<std::shared_ptr<Texture>> Textures;
		std::vector<std::shared_ptr<DefaultMaterial>> Materials;
		int Triangles[4] = {};
		float BuildSeconds = 0.0f;
	};
	// Builds the tree (cached by settings: identical trees share one asset, so they draw instanced). name prefixes the
	// texture and material names. impostor = also bake the impostor (slower), else the model ends at LOD 2
	std::shared_ptr<TreeAsset> BuildTree(const TreeSettings& settings, const std::string& name, bool impostor);

	// Writes the tree as files: <folder>/<name>.model, <name>_Bark/_Leaves/_Impostor.material and the textures
	// (TGA), so the terrain's detail brush and mesh components can use it. Returns the model's file name, empty on failure
	std::string SaveTreeAsset(const TreeSettings& settings, const std::filesystem::path& folder, const std::string& name);

	// Writes the vegetation shaders into <project>/Vegetation/Shaders when they are missing or were written by an
	// older engine (files whose first line was changed are left alone)
	void EnsureShaders();

	bool WriteTga(const std::filesystem::path& file, const Image& image);
}
