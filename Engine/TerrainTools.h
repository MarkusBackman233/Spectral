#pragma once
#include "TerrainComponent.h"
#include <filesystem>

class Texture;

// Whole terrain operations: generators, erosion, auto paint, height map import / export, and the paint weight math the
// brushes share. All work on the maps and report the change (TerrainData::*Changed), undo is the caller's
namespace TerrainTools
{
	struct NoiseSettings
	{
		int Seed = 1;
		float FeatureSize = 400.0f;	// Meters of the largest hills
		float Height = 120.0f;		// Meters from lowest to highest
		int Octaves = 7;
		float Roughness = 0.5f;		// Strength of each finer octave
		float Ridges = 0.35f;		// 0 = rolling hills, 1 = sharp mountain ridges
		float Warp = 0.4f;			// Domain warping, bends the shapes so they look less like noise
		float Terraces = 0.0f;		// 0..1 steps
		float Valleys = 1.6f;		// > 1 flattens the low ground and sharpens peaks
		float FalloffEdges = 0.0f;	// 0..1 lowers the borders (islands)
		bool Add = false;			// Add to the current heights instead of replacing them
	};
	void GenerateNoise(TerrainData& data, const NoiseSettings& settings);

	struct ErosionSettings
	{
		int Seed = 1;
		int Droplets = 150000;
		int Radius = 3;			// Cells a droplet erodes around it
		float Inertia = 0.05f;
		float Capacity = 4.0f;
		float MinCapacity = 0.01f;
		float Erosion = 0.3f;
		float Deposition = 0.3f;
		float Evaporation = 0.02f;
		float Gravity = 4.0f;
		int MaxSteps = 64;
		bool UpdatePhysics = true;	// Brushes rebuild the collision once at the end of the stroke instead
	};
	// Hydraulic erosion: water droplets run downhill carving gullies and leaving sediment in valleys. Within cells
	// (all of the terrain when empty)
	void Erode(TerrainData& data, const ErosionSettings& settings, TerrainRect cells = TerrainRect());

	// Paints every layer that has rules on by height and slope (the layers without rules keep their paint) within cells
	void ApplyLayerRules(TerrainData& data, const std::vector<TerrainLayer>& layers, TerrainRect cells, int seed);

	// Height maps: the texture's red channel (or luminance) 0..1 becomes baseHeight..baseHeight + heightScale,
	// stretched over the whole terrain
	bool ImportHeightTexture(TerrainData& data, Texture& texture, float heightScale, float baseHeight);
	// Raw 16 bit little endian (World Machine, Gaea, Unity .raw / .r16): a square of size x size
	bool ImportRaw16(TerrainData& data, const std::filesystem::path& file, float heightScale, float baseHeight);
	bool ExportRaw16(const TerrainData& data, const std::filesystem::path& file, float& minHeight, float& maxHeight);

	// A copy with another number of cells over the same size (the cell size changes): heights are resampled
	// bilinearly, paint, holes and grass from the nearest cell, painted meshes stay where they are
	std::shared_ptr<TerrainData> Resample(const TerrainData& source, int resolution);

	// ---- Segments: the terrain grows and shrinks in squares of SegmentCells cells, in any direction. A segment exists
	// while any of its cells isn't a hole; the square grid is filled with holes where there is no segment (those
	// patches aren't drawn). Both return a new data object (undo keeps the old one) with the old file name.
	// shiftX / shiftZ = segments the terrain's corner moved by (negative when it grew towards -x / -z): the object moves
	// by shift * SegmentCells * CellSize along its own x / z
	constexpr int SegmentCells = TerrainData::PhysicsChunkCells;
	int GetSegmentsPerSide(const TerrainData& data);
	bool SegmentExists(const TerrainData& data, int sx, int sz);
	int CountSegments(const TerrainData& data);
	// Adds the segment at (sx, sz), which may be outside the grid (the grid grows). It continues the heights and paint
	// of the segments next to it, so there is no seam. Null when it would grow past maxCells per side
	std::shared_ptr<TerrainData> AddSegment(const TerrainData& data, int sx, int sz, int& shiftX, int& shiftZ, int maxCells = 8192);
	// Turns the segment into holes (painted meshes on it go), and crops the grid to the segments that are left.
	// Null when it is the last one
	std::shared_ptr<TerrainData> RemoveSegment(const TerrainData& data, int sx, int sz, int& shiftX, int& shiftZ);

	// ---- Paint weights: 8 layers in two RGBA8 words, kept adding up to 255
	void UnpackWeights(uint32_t first, uint32_t second, float weights[TerrainData::MaxLayers]);
	void PackWeights(const float weights[TerrainData::MaxLayers], uint32_t& first, uint32_t& second);
	// Moves one layer's weight towards target by amount (0..1), the others shrink or grow in proportion
	void PaintLayer(float weights[TerrainData::MaxLayers], int layer, float target, float amount);
}
