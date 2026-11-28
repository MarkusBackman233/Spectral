#pragma once
#include "ProbeRayScene.h"
#include <vector>
#include <chrono>
#include <filesystem>
#include <array>
#include <d3d11.h>
#include <wrl.h>
#include "Vector3.h"
#include "Vector4.h"

class SkyboxManager;
struct Light;

// What a GIVolumeComponent hands to the renderer every frame
struct IrradianceVolume
{
	Math::Vector3 Position;			// center of the box
	Math::Vector3 Extents;			// half size
	float Spacing = 1.5f;			// distance between probes near geometry
	// How far from geometry the probes stay at Spacing. Further out the cells double in size level by level
	float DetailDistance = 2.0f;
	float Intensity = 1.0f;
	// Rays traced from each probe, a multiple of 256 (IrradianceVolumeManager::ClampRaysPerProbe). More is less noisy
	// and catches smaller bright spots, the bake takes about that much longer
	int RaysPerProbe = 2048;
	bool BakeRequested = false;		// the editor's bake button, the manager clears it
};

// Diffuse global illumination from a sparse grid of probes filling a box around the level (like Unity's adaptive
// probe volumes, with DDGI's visibility), baked by ray tracing in compute shaders: the scene's triangles go into a BVH
// (ProbeRayScene), IrradianceTrace_CS traces the volume's RaysPerProbe rays from each probe and IrradianceFilter_CS
// sums them up.
//
// The box is split into chunks of 2^m_level finest cells per edge, each chunk is an octree. A cell is split while
// geometry is within RefineDistance(level) of it, so cells have the volume's spacing near geometry and double in size
// per level away from it (open air, solid ground). The distance grows by a cell size per level, which keeps
// neighbouring cells within one level of each other without a balancing pass. Probes are the cells' corners and are
// shared between cells (Unity's 4x4x4 bricks store their border probes twice). A probe on a face or edge of a larger
// neighbour (a hanging probe) is given the light that cell interpolates there after every bounce
// (StitchHangingProbes), so the light doesn't step where the cell size changes.
//
// Each probe stores
//  - the light arriving from six directions (an "ambient cube", 7 texels in a row of 256 probes of the irradiance
//    texture, the 7th holds where the probe was moved to and its level + 1, 0 = unused)
//  - a 16x16 octahedral map of the mean distance and mean squared distance to the geometry around it.
// Cells that geometry splits (a thin wall or ceiling between their probes) also get a small voxel block of which of
// their probes are on each spot's side (ComputeCellSides). When shading, a pixel finds its cell through the chunk and
// entry tables, blends the cell's probes on its side and drops the ones the distance map says can't see it
// (IrradianceVolume.hlsli)
class IrradianceVolumeManager
{
public:
	// The distance tiles fill at most a 4096 x 16384 texture
	static constexpr int MaxProbes = 262144;
	static constexpr unsigned int ProbesPerRow = 256;
	// Levels above the finest one: a chunk is at most 16 finest cells per edge
	static constexpr int MaxLevel = 4;
	// Visibility needs detail: with 8x8 distance texels directions that graze a wall mixed "wall right here" with
	// "open sky" and corners leaked. 16x16 is DDGI's size
	static constexpr unsigned int DepthTileSize = 16;
	// Rays per probe come in steps of 256 (IrradianceFilter_CS reads them in groups of 256). A frame traces at most
	// MaxRaysPerFrame, so many rays per probe means fewer probes per frame
	static constexpr int MinRaysPerProbe = 256;
	static constexpr int MaxRaysPerProbe = 8192;
	static constexpr int MaxRaysPerFrame = 256 * 2048;
	static unsigned int ClampRaysPerProbe(int rays);
	static constexpr unsigned int TilesPerRow = 256;
	// Per probe of the irradiance texture: 6 ambient cube texels, then offset and level
	static constexpr unsigned int IrradianceTexels = 7;
	// Voxels per cell edge of a side block. Smaller than the thinnest wall that should keep light out: 8 is 0.19 m
	// at 1.5 m spacing. Only cells that geometry splits have a block
	static constexpr int SideResolution = 8;
	static constexpr int SideBlockBytes = SideResolution * SideResolution * SideResolution;
	// Probes per frame adapt to keep the editor near BakeFrameTime while baking, more probes per frame bake faster
	// because the rest of the frame costs the same
	static constexpr int MaxProbesPerFrame = 256;
	static constexpr float BakeFrameTime = 0.1f;
	static constexpr int Bounces = 4;
	// Passes that only look at the geometry around each probe and move it out of walls and away from surfaces
	static constexpr int RelocationPasses = 2;

	void CreateResources(ID3D11Device* device);

	// Called by the volume component while the scene is drawn, only the first volume is used
	void SubmitVolume(IrradianceVolume* volume);
	void RequestBake() { m_bakeRequested = true; }

	struct BakeJob
	{
		std::vector<int> Probes;	// probe indices to trace this frame
		int Bounce = 0;				// 0 = direct light only, 1 = plus the first bounce
		bool Relocation = false;	// only geometry is needed: no lighting, the probe is classified instead of filtered
		int NextProbe = 0;			// where the next job starts, probes that need no tracing are skipped
		bool EndsPass = false;		// FinishJob has to run even when every remaining probe was skipped
	};
	// Rebuilds the grid when the volume changed and returns the probes to trace this frame. A new grid uses the
	// scene's baked data file when it matches instead of baking
	BakeJob Update(ID3D11DeviceContext* context);
	Math::Vector3 GetProbePosition(int index) const;
	// Traces the job's probes and writes their irradiance and distances, or in relocation passes what they see (back
	// faces, nearest surfaces) for MoveProbes. The scene is built from the current objects when a bake starts and kept
	// until it ends, the lights are the frame's
	void TraceProbes(ID3D11DeviceContext* context, const BakeJob& job, const std::vector<const Light*>& lights, const SkyboxManager& skybox);
	// After all of a job's probes were finished
	void FinishJob(ID3D11DeviceContext* context, const BakeJob& job);

	// Baked data is kept in Scenes/<scene>.gi. A finished bake is written there when the scene file exists, saving
	// the scene writes it too (new or renamed scenes)
	static std::filesystem::path GetBakedDataPath();
	void RequestSave() { m_saveRequested = true; }
	// The GI self test bakes throwaway rooms, they must not replace the scene's data
	void SetUseBakedFiles(bool use) { m_useBakedFiles = use; }
	// The file holds the cells and the settings it was baked for, loading fails when those don't match the volume
	bool SaveBakedData(ID3D11DeviceContext* context, const std::filesystem::path& path);
	bool LoadBakedData(ID3D11DeviceContext* context, const std::filesystem::path& path);

	bool IsBaking() const { return m_volume != nullptr && m_pass < RelocationPasses + Bounces; }
	// True once when a bake has finished, reflection probes are baked again then so they see the new light
	bool ConsumeBakeFinished();
	float GetBakeProgress() const;

	struct ShaderData
	{
		Math::Vector4 Origin;	// xyz = lattice point (0, 0, 0), w = finest spacing
		Math::Vector4 Counts;	// xyz = chunks per axis, w = 1 when there is baked data to use
		Math::Vector4 Settings;	// x = intensity, y = side block voxels per cell edge (0 = none), z = finest cells per chunk edge
		Math::Vector4 BoxMin;	// the box the user placed, xyz
		Math::Vector4 BoxMax;
	};
	ShaderData GetShaderData() const;
	// What the PBR pass reads (the previous bake's while a new one hasn't finished its first bounce)
	ID3D11ShaderResourceView* GetIrradianceSRV() const { return UsesDisplay() ? m_display.Irradiance.Get() : m_irradianceSRV.Get(); }
	ID3D11ShaderResourceView* GetDistanceSRV() const { return UsesDisplay() ? m_display.Distance.Get() : m_distanceSRV.Get(); }
	// One byte per voxel of a split cell, the cell's corners on the voxel's side (bit i = corner x + 2 y + 4 z), 0 = unknown
	ID3D11ShaderResourceView* GetSideSRV() const { return UsesDisplay() ? m_display.Sides.Get() : m_sideSRV.Get(); }
	ID3D11ShaderResourceView* GetChunkSRV() const { return UsesDisplay() ? m_display.Chunks.Get() : m_chunkSRV.Get(); }
	ID3D11ShaderResourceView* GetEntrySRV() const { return UsesDisplay() ? m_display.Entries.Get() : m_entrySRV.Get(); }
	ID3D11ShaderResourceView* GetCellSRV() const { return UsesDisplay() ? m_display.Cells.Get() : m_cellSRV.Get(); }
	// The box of the volume in use, false if there is none
	bool GetBox(Math::Vector3& min, Math::Vector3& max) const;

	// Probe visualization. RequestDebugProbes every frame the probes are shown, the data is read back from the GPU
	// during Update when it changed (at most a few times a second while baking)
	enum class ProbeState : uint8_t
	{
		Used,
		Inside,		// stuck in geometry
		NotBaked,
	};
	struct DebugProbe
	{
		Math::Vector3 Position;
		Math::Vector3 GridPosition;		// before relocation
		Math::Vector3 Irradiance[6];	// +x, -x, +y, -y, +z, -z, irradiance / pi like the shader reads it
		int Level = 0;					// of the smallest cell it is a corner of
		ProbeState State = ProbeState::NotBaked;
	};
	void RequestDebugProbes() { m_debugRequested = true; }
	const std::vector<DebugProbe>& GetDebugProbes() const { return m_debugProbes; }
	float GetSpacing() const { return m_spacing; }
	int GetProbeCount() const { return m_probeCount; }
	int GetInsideCount() const { return m_insideCount; }
	int GetCellCount() const { return static_cast<int>(m_cells.size()); }
	// What a full grid at the finest spacing would need for the same box
	long long GetDenseProbeCount() const;
	// Mean of every used probe's six directions, read back from the GPU (self tests: a bake must give the same light)
	Math::Vector3 GetMeanIrradiance(ID3D11DeviceContext* context);

	// Layout shared with IrradianceVolume.hlsli (three uint4 per cell)
	struct GpuCell
	{
		uint32_t Probes[8];		// corner i = (i & 1, (i >> 1) & 1, i >> 2)
		uint32_t Level;			// size = 2^Level finest cells
		uint32_t SideBlock;		// side block, NoSides when geometry doesn't split the cell
		uint32_t Unused[2];
	};
	static constexpr uint32_t NoSides = 0xFFFFFFFF;

private:
	// The grid's frame from the volume and m_spacing: origin, chunk level and counts
	void ComputeFrame();
	// Starts a bake: builds the ray tracing scene, the cells for it and their GPU resources
	void StartBake(ID3D11DeviceContext* context);
	// Each chunk's octree from the ray tracing scene, the probes at the cells' corners and the lookup tables
	bool BuildCells();
	// Per probe the smallest and largest level it is a corner of, and the hanging probes
	void ComputeProbeLevels();
	// Irradiance, distance and classification textures for m_probeCount probes
	void CreateProbeResources(ID3D11Device* device);
	// The cells, lookup tables and side blocks to the GPU
	void UploadCells(ID3D11Device* device);
	// How close geometry must come to a cell of this level (>= 1) to split it
	float RefineDistance(int level) const;
	// The cell holding a lattice point (in finest cells from m_origin), like VolumeFindCell in the shader
	int FindCell(double x, double y, double z) const;
	Math::Vector3 GetGridPosition(int index) const;
	// Gives each probe on a face or edge of a larger cell the light that cell interpolates at its position
	void StitchHangingProbes(ID3D11DeviceContext* context);
	void ReadDebugProbes(ID3D11DeviceContext* context);
	// A probe of the irradiance texture that no pixel uses (offset.w = 0), written from the CPU
	void WriteUnusedRow(ID3D11DeviceContext* context, int index);
	// From the probes' final positions, with exact segment tests against the ray tracing scene: the corners of a cell
	// that see each other in a straight line belong together. A cell with more than one such group is split by
	// geometry, each voxel of its side block gets the group of the nearest corner it sees. Probe visibility from the
	// distance maps alone can't do this with thin walls: a probe pushed out of a 0.25 m ceiling sits 0.2 m above the
	// room, and its view of the ceiling's edge mixes "surface right here" with the open space past it
	void ComputeCellSides(ID3D11DeviceContext* context);

	IrradianceVolume* m_volume = nullptr;
	std::vector<IrradianceVolume*> m_submitted;
	bool m_bakeRequested = false;

	// The grid the current data was baked for
	Math::Vector3 m_origin;
	float m_spacing = 1.0f;			// of the finest cells
	int m_level = 0;				// of the chunks
	int m_chunkCounts[3] = { 0, 0, 0 };
	int m_probeCount = 0;
	std::vector<std::array<int32_t, 3>> m_probeCoords;	// lattice point, in finest cells from m_origin
	// xyz = moved out of geometry by, w = 1 + level of the largest cell it is a corner of, 0 if unused
	std::vector<Math::Vector4> m_probeOffsets;
	std::vector<uint8_t> m_probeMinLevels;
	std::vector<uint8_t> m_probeMaxLevels;
	std::vector<GpuCell> m_cells;
	std::vector<std::array<uint32_t, 2>> m_chunks;	// first entry, log2 of the entries per axis
	std::vector<uint32_t> m_entries;				// cell index per entry
	// Probes on a face or edge of a larger cell, with that cell. The largest cells first, their corners can hang too
	std::vector<std::pair<int, int>> m_hangingProbes;
	bool m_hasData = false;
	// What the data was baked for, a file must match the volume's settings. The spacing used can be larger
	Math::Vector3 m_bakedPosition;
	Math::Vector3 m_bakedExtents;
	float m_bakedSpacing = 0.0f;
	float m_bakedDetailDistance = 0.0f;

	// Changes to the volume are baked once they stop, so dragging the box doesn't rebake every frame
	Math::Vector3 m_lastPosition;
	Math::Vector3 m_lastExtents;
	float m_lastSpacing = 0.0f;
	float m_lastDetailDistance = 0.0f;
	int m_lastRaysPerProbe = 0;
	// What the current grid is baked with, from the volume when the grid is rebuilt
	unsigned int m_raysPerProbe = 2048;
	int m_stableFrames = 0;
	bool m_gridDirty = true;

	// Reads the classification back and moves every probe (DDGI's probe relocation). After the last pass the probes
	// that are still inside geometry are marked unused, the bounces skip them
	void MoveProbes(ID3D11DeviceContext* context, bool lastPass);

	// What relocation found out per probe, so later passes trace only what they need
	enum ProbeFlags : uint8_t
	{
		ProbeMoved = 1,		// moved in the last relocation pass, the next pass has to look again
		ProbeInside = 2,	// stuck inside geometry, unused: the bounces don't trace it
	};
	int m_insideCount = 0;

	// SideBlockBytes per split cell, x fastest
	std::vector<uint8_t> m_sides;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_sideSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_chunkSRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_entrySRV;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_cellSRV;

	std::vector<DebugProbe> m_debugProbes;
	bool m_debugRequested = false;
	bool m_debugDirty = true;
	std::chrono::steady_clock::time_point m_lastDebugRead;
	std::vector<uint8_t> m_probeFlags;
	float m_probesPerFrame = 8.0f;
	std::chrono::steady_clock::time_point m_lastUpdate;
	std::chrono::steady_clock::time_point m_bakeStart;
	bool m_bakedLastFrame = false;

	bool m_useBakedFiles = true;
	bool m_saveRequested = false;
	bool m_forceBake = false;	// the bake button or Lua asked, the file is not used
	std::filesystem::path m_dataPath;	// the file that holds the current data, empty when it isn't saved

	// Relocation passes first, then the bounces. RelocationPasses + Bounces = idle
	int m_pass = RelocationPasses + Bounces;
	int m_nextProbe = 0;
	bool m_bakeFinished = false;

	// Layouts shared with IrradianceTrace_CS and IrradianceFilter_CS
	struct TraceConstantBuffer
	{
		uint32_t ProbeCount;
		uint32_t RayCount;
		uint32_t LightCount;
		uint32_t Mode;					// 0 = geometry only (relocation), 1 = direct light, 2 = direct light and the volume's light
		Math::Vector4 VolumeOrigin;		// xyz = lattice point (0, 0, 0), w = finest spacing
		Math::Vector4 VolumeCounts;		// xyz = chunks per axis, w = intensity
		Math::Vector4 VolumeBoxMin;
		Math::Vector4 VolumeBoxMax;
		Math::Vector4 SceneSettings;	// x = longest ray, y = sky mip, z = side block voxels per cell edge, w = finest cells per chunk edge
	};
	struct FilterConstantBuffer
	{
		uint32_t RayCount;
		uint32_t Mode;					// 0 = relocation, 1 = irradiance and distances, 2 = irradiance only
		float Unused[2];
	};
	struct JobProbe
	{
		Math::Vector4 Position;			// xyz = world position, w = probe index (as uint bits)
		Math::Vector4 Offset;
		Math::Vector4 Data;				// x = longest distance the distance map holds
	};
	struct RayLight
	{
		Math::Vector4 Position;			// w = range
		Math::Vector4 Direction;		// w = 1 if it casts shadows
		Math::Vector4 Color;			// w = attenuation
		Math::Vector4 Data;				// x = type, y, z = cos inner and outer cone
	};
	static constexpr unsigned int MaxRayLights = 64;

	ProbeRayScene m_scene;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_traceShader;
	Microsoft::WRL::ComPtr<ID3D11ComputeShader> m_filterShader;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_traceConstantBuffer;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_filterConstantBuffer;
	Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
	// Fixed directions (spherical Fibonacci), the same for every probe. Made for m_rayDirectionCount rays
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_rayDirectionBuffer;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_rayDirectionSRV;
	unsigned int m_rayDirectionCount = 0;
	// What every ray of the job saw
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_raySRV;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_rayUAV;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_jobBuffer;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_jobSRV;
	Microsoft::WRL::ComPtr<ID3D11Buffer> m_lightBuffer;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_lightSRV;

	// Sized for the probes of the current grid (CreateProbeResources)
	unsigned int m_probeRows = 0;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_irradianceSRV;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_irradianceUAV;
	// The bounces read the volume while they write it, from a copy taken before each job
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_irradianceCopySRV;
	// R16G16_UNORM, divided by the probe's max distance (and its square). Half floats lost the variance to cancellation
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_distanceSRV;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_distanceUAV;

	// The last bake's data stays on screen while a new bake builds other cells, until its first bounce is done
	struct DisplayData
	{
		bool Valid = false;
		ShaderData Data;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> Irradiance, Distance, Sides, Chunks, Entries, Cells;
	};
	DisplayData m_display;
	bool UsesDisplay() const { return m_display.Valid && !m_hasData; }

	// Three texels per probe: nearest back face (direction * distance, back face share), nearest front face, farthest
	// front face. 256 probes per row
	static constexpr unsigned int ClassificationTexels = 3;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_classificationTexture;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> m_classificationUAV;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> m_classificationReadback;
};
