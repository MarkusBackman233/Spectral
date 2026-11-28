#pragma once
#include <memory>

class Mesh;

// Lower detail copies of a mesh for distance LODs (ground details, see TerrainComponent::RebuildGroundKinds).
// Garland-Heckbert quadrics with half edge collapses: a vertex moves onto a neighbour, so every kept vertex keeps its
// own uv, normal, tangent and color. Vertices on uv / normal seams (a position shared by several vertices) and on open
// borders never move, which keeps textures and outlines where they were.
namespace MeshSimplifier
{
	// A copy with about targetRatio of the triangles (fewer when it can't get there without folding the surface),
	// GPU buffers made. error = how far the surface moved at most, in the mesh's units (measured: the farthest removed
	// vertex from the remaining triangles). Null for skinned meshes and when it couldn't remove at least a quarter of
	// the triangles
	std::shared_ptr<Mesh> Simplify(Mesh& mesh, float targetRatio, float& error);
}
