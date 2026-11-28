#pragma once
#include <vector>
#include <wrl/client.h>
#include <d3d11.h>
#include "Matrix.h"
#include "Vector3.h"
#include "Vector4.h"

class TerrainComponent;
class DeviceResources;

// Draws terrains: CDLOD patches (a quadtree of fixed grids, picked by distance and morphed into the next coarser grid
// so neighbours of different LOD meet without cracks), the grass blades and the terrain's sun shadows. The shaders come
// from SpectralTerrain.hlsli and are compiled when the renderer is created, a terrain with a project shader draws its
// pixels with that one
class TerrainRenderer
{
public:
	static void CreateResources(ID3D11Device* device);

	// G-buffer pass. Grass is left out of reflection probe captures (drawGrass false)
	static void Render(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const std::vector<TerrainComponent*>& terrains, bool drawGrass);
	// Depth only, into the bound shadow map. viewProjection is transposed like the cameras' (shader layout).
	// grassTexelSize > 0 also draws the grass the camera sees inside it (the cascade's texel size in meters)
	// Sun cascades: sphere = the cascade's (world), nothing whose shadow stays out of it is drawn. coveredBy = the
	// previous cascade's sphere, what it covers isn't drawn again. sunDirection = the light's
	static void RenderShadows(ID3D11DeviceContext* context, const std::vector<TerrainComponent*>& terrains, const Math::Matrix& viewProjection, float grassTexelSize = 0.0f,
		const Math::Vector4* sphere = nullptr, const Math::Vector4* coveredBy = nullptr, const Math::Vector3& sunDirection = Math::Vector3(0.0f, -1.0f, 0.0f));

	// The terrain editor's brush, drawn on the terrain under it
	struct Brush
	{
		TerrainComponent* Terrain = nullptr; // Null = no brush
		Math::Vector3 Center;				 // Terrain space
		float Radius = 0.0f;
		float Hardness = 0.5f;
		float Strength = 1.0f;
		Math::Vector4 Color = Math::Vector4(1.0f, 0.8f, 0.2f, 1.0f);
	};
	static Brush& GetBrush() { return s_brush; }

	// Editor views of the terrain
	enum class DebugView
	{
		None,
		Layers,	// Paint weights in colors
		Slope,
		Lod,	// Patch LOD levels
	};
	static DebugView& GetDebugView() { return s_debugView; }
	static bool& ShowGrid() { return s_showGrid; }

	// Patches drawn last frame, for the editor's statistics
	static int GetLastPatchCount() { return s_lastPatchCount; }
	static int GetLastGrassBladeCount() { return s_lastGrassBlades; }

	// A terrain being destroyed must not stay the brush's terrain
	static void Forget(TerrainComponent* terrain);

private:
	static Brush s_brush;
	static DebugView s_debugView;
	static bool s_showGrid;
	static int s_lastPatchCount;
	static int s_lastGrassBlades;
};
