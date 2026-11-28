#pragma once
#include "pch.h"
#include "Vector2.h"
#include "Vector3.h"
#include "Matrix.h"

// Geometry of level building brushes. A brush is made of convex solids, each solid is the intersection of the
// half spaces behind its face planes (the representation Quake, Hammer and TrenchBroom use). Planes make
// carving, splitting and moving faces exact, polygons are built from them when the solid is drawn.
namespace Brush
{
	// How a texture is laid on a face. UVs are projected from world space, so faces with the same
	// settings tile seamlessly into each other, whatever shape or size the brush has
	struct Surface
	{
		// Material (.material) or texture file name, empty uses the default grid material
		std::string Material;
		// World units one texture repeat covers
		Math::Vector2 Scale = Math::Vector2(1.0f, 1.0f);
		// In texture repeats
		Math::Vector2 Offset = Math::Vector2(0.0f, 0.0f);
		// Degrees around the face normal
		float Rotation = 0.0f;

		bool operator==(const Surface& other) const
		{
			return Material == other.Material && Scale.x == other.Scale.x && Scale.y == other.Scale.y &&
				Offset.x == other.Offset.x && Offset.y == other.Offset.y && Rotation == other.Rotation;
		}
	};

	struct Face
	{
		// Points out of the solid, unit length
		Math::Vector3 Normal;
		// dot(Normal, p) for every point p on the face
		float Distance = 0.0f;
		Brush::Surface Surface;
	};

	struct Solid
	{
		std::vector<Face> Faces;
	};

	// Vertices are clockwise seen from outside, the engine's front facing order
	struct Polygon
	{
		int FaceIndex = -1;
		std::vector<Math::Vector3> Vertices;
	};

	enum class Shape
	{
		Block,
		Ramp,
		Stairs,
		Cylinder,
		Arch,
		Pyramid,
		Room,
		// Thin slabs, the level builder places them: a floor's top on the cursor, a ceiling on top of the walls
		Floor,
		Ceiling,

		Num,
	};
	const char* GetShapeName(Shape shape);

	struct ShapeSettings
	{
		// Direction ramps and stairs rise toward and arches span across, 0..3 = +Z, +X, -Z, -X
		int Facing = 0;
		// Cylinder and arch segments
		int Sides = 16;
		// Stair step height, the number of steps follows from the brush height
		float StepHeight = 0.25f;
		// Arch and room wall thickness
		float Thickness = 0.25f;
	};

	// One polygon per face that is part of the solid, faces outside the solid get none
	std::vector<Polygon> BuildPolygons(const Solid& solid);
	// Removes faces that do not touch the solid. False when nothing (or a flat sliver) is left
	bool Clean(Solid& solid);
	float GetVolume(const Solid& solid);
	bool GetBounds(const Solid& solid, Math::Vector3& min, Math::Vector3& max);

	// Moves the planes into the space of matrix (row vectors, p * matrix), face order is kept
	Solid Transform(const Solid& solid, const Math::Matrix& matrix);

	// Parts of solid in front of (along normal) and behind the plane, empty when nothing is on that side.
	// The new faces along the cut use frontCap and backCap
	void Split(const Solid& solid, const Math::Vector3& normal, float distance, const Surface& frontCap, const Surface& backCap, Solid& front, Solid& back);
	// Surface of the face that faces most like normal, used for faces made by cuts so a hole in a brick wall is lined with bricks
	const Surface& GetClosestSurface(const Solid& solid, const Math::Vector3& normal);
	bool Intersects(const Solid& a, const Solid& b);
	// Convex pieces of solid that are outside cutter. Returns false and leaves pieces empty when they do not overlap
	bool Subtract(const Solid& solid, const Solid& cutter, std::vector<Solid>& pieces);
	// Walls of the solid with the given thickness, the inside becomes empty space
	std::vector<Solid> Hollow(const Solid& solid, float thickness);

	// Closest entry point of a ray from outside, distance is along the (not necessarily unit) direction
	bool Raycast(const Solid& solid, const Math::Vector3& origin, const Math::Vector3& direction, float& distance, int& faceIndex);

	Solid CreateBox(const Math::Vector3& min, const Math::Vector3& max, const Surface& surface);
	// Convex footprint (x and z of the points are used, any winding) extruded from bottom to top
	Solid CreatePrism(const std::vector<Math::Vector3>& footprint, float bottom, float top, const Surface& surface);
	// Fills the box from min to max with the shape
	std::vector<Solid> CreateShape(Shape shape, const Math::Vector3& min, const Math::Vector3& max, const ShapeSettings& settings, const Surface& surface);

	// Corners of the solid, every position once
	std::vector<Math::Vector3> GetVertices(const Solid& solid);
	// Smallest convex solid around the points, false when they are flat. Faces get the surface of the reference
	// face that points the same way, so moving vertices keeps the textures
	bool ConvexHull(const std::vector<Math::Vector3>& points, const Solid& reference, Solid& result);
	// Box with edges along the axes u, v and n (unit length, perpendicular) around center
	Solid CreateOrientedBox(const Math::Vector3& center, const Math::Vector3& u, const Math::Vector3& v, const Math::Vector3& n, const Math::Vector3& halfExtents, const Surface& surface);
	// Splits a simple polygon (x and z of the points, any winding, may be concave) into convex polygons
	std::vector<std::vector<Math::Vector3>> DecomposePolygon(const std::vector<Math::Vector3>& polygon);

	// Texture axes of a face in world space, scaled by the surface so uv = (dot(p, u), dot(p, v)) + offset
	void GetTextureAxes(const Math::Vector3& normal, const Surface& surface, Math::Vector3& u, Math::Vector3& v);
	Math::Vector2 GetTextureCoordinate(const Math::Vector3& worldPosition, const Math::Vector3& u, const Math::Vector3& v, const Surface& surface);
}
