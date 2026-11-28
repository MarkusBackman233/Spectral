#include "BrushGeometry.h"
#include <cmath>
#include <algorithm>

namespace
{
	// Polygons are built in double precision, they start as huge quads that are clipped down to the solid
	struct DVec
	{
		double x = 0.0, y = 0.0, z = 0.0;

		DVec() {}
		DVec(double _x, double _y, double _z) : x(_x), y(_y), z(_z) {}
		explicit DVec(const Math::Vector3& v) : x(v.x), y(v.y), z(v.z) {}

		DVec operator+(const DVec& o) const { return DVec(x + o.x, y + o.y, z + o.z); }
		DVec operator-(const DVec& o) const { return DVec(x - o.x, y - o.y, z - o.z); }
		DVec operator*(double s) const { return DVec(x * s, y * s, z * s); }
		double Dot(const DVec& o) const { return x * o.x + y * o.y + z * o.z; }
		DVec Cross(const DVec& o) const { return DVec(y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x); }
		double Length() const { return std::sqrt(Dot(*this)); }
		DVec Normalized() const { const double l = Length(); return l > 0.0 ? *this * (1.0 / l) : *this; }
		Math::Vector3 ToVector3() const { return Math::Vector3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)); }
	};

	constexpr double ClipEpsilon = 1e-4;
	constexpr double HalfPlaneSize = 65536.0;
	constexpr double PI = 3.14159265358979323846;

	// Area weighted normal (Newell), counter clockwise in the right handed sense points along it
	DVec PolygonAreaVector(const std::vector<DVec>& polygon)
	{
		DVec sum;
		for (size_t i = 0; i < polygon.size(); i++)
		{
			sum = sum + polygon[i].Cross(polygon[(i + 1) % polygon.size()]);
		}
		return sum * 0.5;
	}

	void ClipPolygon(std::vector<DVec>& polygon, const DVec& normal, double distance)
	{
		std::vector<DVec> result;
		result.reserve(polygon.size() + 1);
		for (size_t i = 0; i < polygon.size(); i++)
		{
			const DVec& a = polygon[i];
			const DVec& b = polygon[(i + 1) % polygon.size()];
			const double da = normal.Dot(a) - distance;
			const double db = normal.Dot(b) - distance;
			const bool insideA = da <= ClipEpsilon;
			const bool insideB = db <= ClipEpsilon;
			if (insideA)
			{
				result.push_back(a);
			}
			if (insideA != insideB)
			{
				const double t = da / (da - db);
				result.push_back(a + (b - a) * t);
			}
		}
		polygon = std::move(result);
	}

	void RemoveDuplicateVertices(std::vector<DVec>& polygon)
	{
		std::vector<DVec> result;
		for (const DVec& vertex : polygon)
		{
			if (result.empty() || (vertex - result.back()).Length() > 1e-5)
			{
				result.push_back(vertex);
			}
		}
		while (result.size() > 1 && (result.front() - result.back()).Length() <= 1e-5)
		{
			result.pop_back();
		}
		polygon = std::move(result);
	}

	bool IsSamePlane(const Brush::Face& a, const Brush::Face& b)
	{
		return a.Normal.Dot(b.Normal) > 1.0f - 1e-5f && std::abs(a.Distance - b.Distance) < 1e-4f;
	}

	// Polygon of face index in double precision, empty when the face is not part of the solid
	std::vector<DVec> BuildFacePolygon(const Brush::Solid& solid, size_t index)
	{
		const Brush::Face& face = solid.Faces[index];
		for (size_t j = 0; j < index; j++)
		{
			// The earlier copy of a duplicated plane gets the polygon
			if (IsSamePlane(face, solid.Faces[j]))
			{
				return {};
			}
		}

		const DVec normal = DVec(face.Normal).Normalized();
		const DVec helper = std::abs(normal.y) < 0.9 ? DVec(0.0, 1.0, 0.0) : DVec(1.0, 0.0, 0.0);
		const DVec u = helper.Cross(normal).Normalized();
		const DVec v = normal.Cross(u);
		const DVec center = normal * face.Distance;

		std::vector<DVec> polygon = {
			center + (u * -1.0 - v) * HalfPlaneSize,
			center + (u - v) * HalfPlaneSize,
			center + (u + v) * HalfPlaneSize,
			center + (v - u) * HalfPlaneSize,
		};
		for (size_t j = 0; j < solid.Faces.size() && polygon.size() >= 3; j++)
		{
			if (j != index)
			{
				ClipPolygon(polygon, DVec(solid.Faces[j].Normal), solid.Faces[j].Distance);
			}
		}
		RemoveDuplicateVertices(polygon);
		if (polygon.size() < 3 || PolygonAreaVector(polygon).Length() < 1e-8)
		{
			return {};
		}
		// Front faces are clockwise seen from outside, the opposite of the right handed area normal
		if (PolygonAreaVector(polygon).Dot(normal) > 0.0)
		{
			std::reverse(polygon.begin(), polygon.end());
		}
		return polygon;
	}

	Brush::Face MakeFace(const DVec& normal, const DVec& pointOnPlane, const Brush::Surface& surface)
	{
		const DVec n = normal.Normalized();
		Brush::Face face;
		face.Normal = n.ToVector3();
		face.Distance = static_cast<float>(n.Dot(pointOnPlane));
		face.Surface = surface;
		return face;
	}

	// Maps a shape built facing +Z around the origin into the brush box
	Math::Matrix FacingMatrix(int facing, const Math::Vector3& center)
	{
		static const Math::Vector3 forwards[4] = { {0, 0, 1}, {1, 0, 0}, {0, 0, -1}, {-1, 0, 0} };
		static const Math::Vector3 rights[4] = { {1, 0, 0}, {0, 0, -1}, {-1, 0, 0}, {0, 0, 1} };
		const int index = ((facing % 4) + 4) % 4;
		Math::Matrix matrix = Math::Matrix::MakeIdentity();
		const Math::Vector3 rows[4] = { rights[index], Math::Vector3(0, 1, 0), forwards[index], center };
		for (int row = 0; row < 4; row++)
		{
			matrix.data[row][0] = rows[row].x;
			matrix.data[row][1] = rows[row].y;
			matrix.data[row][2] = rows[row].z;
		}
		return matrix;
	}
}

namespace Brush
{
	const char* GetShapeName(Shape shape)
	{
		switch (shape)
		{
		case Shape::Block:    return "Block";
		case Shape::Ramp:     return "Ramp";
		case Shape::Stairs:   return "Stairs";
		case Shape::Cylinder: return "Cylinder";
		case Shape::Arch:     return "Arch";
		case Shape::Pyramid:  return "Pyramid";
		case Shape::Room:     return "Room";
		case Shape::Floor:    return "Floor";
		case Shape::Ceiling:  return "Ceiling";
		default:              return "Brush";
		}
	}

	std::vector<Polygon> BuildPolygons(const Solid& solid)
	{
		std::vector<Polygon> polygons;
		for (size_t i = 0; i < solid.Faces.size(); i++)
		{
			std::vector<DVec> polygon = BuildFacePolygon(solid, i);
			if (polygon.empty())
			{
				continue;
			}
			Polygon& result = polygons.emplace_back();
			result.FaceIndex = static_cast<int>(i);
			result.Vertices.reserve(polygon.size());
			for (const DVec& vertex : polygon)
			{
				result.Vertices.push_back(vertex.ToVector3());
			}
		}
		return polygons;
	}

	float GetVolume(const Solid& solid)
	{
		// Divergence theorem, every face contributes its area times its plane distance
		double volume = 0.0;
		for (size_t i = 0; i < solid.Faces.size(); i++)
		{
			const std::vector<DVec> polygon = BuildFacePolygon(solid, i);
			if (!polygon.empty())
			{
				volume += PolygonAreaVector(polygon).Length() * solid.Faces[i].Distance / 3.0;
			}
		}
		return static_cast<float>(volume);
	}

	bool Clean(Solid& solid)
	{
		std::vector<Face> faces;
		for (size_t i = 0; i < solid.Faces.size(); i++)
		{
			if (!BuildFacePolygon(solid, i).empty())
			{
				faces.push_back(solid.Faces[i]);
			}
		}
		solid.Faces = std::move(faces);
		return solid.Faces.size() >= 4 && GetVolume(solid) > 1e-6f;
	}

	bool GetBounds(const Solid& solid, Math::Vector3& min, Math::Vector3& max)
	{
		min = Math::Vector3(FLT_MAX, FLT_MAX, FLT_MAX);
		max = Math::Vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
		bool any = false;
		for (const Polygon& polygon : BuildPolygons(solid))
		{
			for (const Math::Vector3& vertex : polygon.Vertices)
			{
				min = Math::Vector3(std::min(min.x, vertex.x), std::min(min.y, vertex.y), std::min(min.z, vertex.z));
				max = Math::Vector3(std::max(max.x, vertex.x), std::max(max.y, vertex.y), std::max(max.z, vertex.z));
				any = true;
			}
		}
		return any;
	}

	Solid Transform(const Solid& solid, const Math::Matrix& matrix)
	{
		// p' = p * M, so p = p' * inverse. The plane n.p = d becomes (A n).p' = d - t.n with A and t the
		// rotation and translation rows of the inverse. Dividing by the length keeps the half space side, also for mirroring
		const Math::Matrix inverse = matrix.GetInverse();
		Solid result = solid;
		for (Face& face : result.Faces)
		{
			const DVec n(face.Normal);
			DVec transformed(
				inverse.data[0][0] * n.x + inverse.data[0][1] * n.y + inverse.data[0][2] * n.z,
				inverse.data[1][0] * n.x + inverse.data[1][1] * n.y + inverse.data[1][2] * n.z,
				inverse.data[2][0] * n.x + inverse.data[2][1] * n.y + inverse.data[2][2] * n.z);
			const DVec translation(inverse.data[3][0], inverse.data[3][1], inverse.data[3][2]);
			const double length = transformed.Length();
			if (length < 1e-12)
			{
				continue;
			}
			face.Normal = (transformed * (1.0 / length)).ToVector3();
			face.Distance = static_cast<float>((face.Distance - translation.Dot(n)) / length);
		}
		return result;
	}

	const Surface& GetClosestSurface(const Solid& solid, const Math::Vector3& normal)
	{
		static const Surface defaultSurface;
		const Surface* best = &defaultSurface;
		float bestDot = -FLT_MAX;
		for (const Face& face : solid.Faces)
		{
			const float dot = face.Normal.Dot(normal);
			if (dot > bestDot)
			{
				bestDot = dot;
				best = &face.Surface;
			}
		}
		return *best;
	}

	void Split(const Solid& solid, const Math::Vector3& normal, float distance, const Surface& frontCap, const Surface& backCap, Solid& front, Solid& back)
	{
		front = solid;
		Face frontFace;
		frontFace.Normal = -normal;
		frontFace.Distance = -distance;
		frontFace.Surface = frontCap;
		front.Faces.push_back(frontFace);
		if (!Clean(front))
		{
			front.Faces.clear();
		}

		back = solid;
		Face backFace;
		backFace.Normal = normal;
		backFace.Distance = distance;
		backFace.Surface = backCap;
		back.Faces.push_back(backFace);
		if (!Clean(back))
		{
			back.Faces.clear();
		}
	}

	bool Intersects(const Solid& a, const Solid& b)
	{
		Solid combined = a;
		combined.Faces.insert(combined.Faces.end(), b.Faces.begin(), b.Faces.end());
		// Solids that only touch share a face, that leaves no volume
		return Clean(combined) && GetVolume(combined) > 1e-5f;
	}

	bool Subtract(const Solid& solid, const Solid& cutter, std::vector<Solid>& pieces)
	{
		pieces.clear();
		if (!Intersects(solid, cutter))
		{
			return false;
		}
		// Peel off the part in front of every cutter plane, what is left at the end is inside the cutter
		Solid remaining = solid;
		for (const Face& face : cutter.Faces)
		{
			Solid front, back;
			Split(remaining, face.Normal, face.Distance, GetClosestSurface(solid, -face.Normal), GetClosestSurface(solid, face.Normal), front, back);
			if (!front.Faces.empty())
			{
				pieces.push_back(std::move(front));
			}
			remaining = std::move(back);
			if (remaining.Faces.empty())
			{
				break;
			}
		}
		return true;
	}

	std::vector<Solid> Hollow(const Solid& solid, float thickness)
	{
		Solid inner = solid;
		for (Face& face : inner.Faces)
		{
			face.Distance -= thickness;
		}
		std::vector<Solid> pieces;
		if (!Clean(inner) || !Subtract(solid, inner, pieces))
		{
			// Too thin to hollow
			return { solid };
		}
		return pieces;
	}

	bool Raycast(const Solid& solid, const Math::Vector3& origin, const Math::Vector3& direction, float& distance, int& faceIndex)
	{
		float enter = -FLT_MAX;
		float exit = FLT_MAX;
		int enterFace = -1;
		for (size_t i = 0; i < solid.Faces.size(); i++)
		{
			const Face& face = solid.Faces[i];
			const float denominator = face.Normal.Dot(direction);
			const float planeDistance = face.Distance - face.Normal.Dot(origin);
			if (std::abs(denominator) < 1e-8f)
			{
				if (planeDistance < 0.0f)
				{
					return false; // parallel and outside
				}
				continue;
			}
			const float t = planeDistance / denominator;
			if (denominator < 0.0f)
			{
				if (t > enter)
				{
					enter = t;
					enterFace = static_cast<int>(i);
				}
			}
			else
			{
				exit = std::min(exit, t);
			}
			if (enter > exit)
			{
				return false;
			}
		}
		// Rays starting inside the solid do not hit it
		if (enterFace < 0 || enter <= 0.0f)
		{
			return false;
		}
		distance = enter;
		faceIndex = enterFace;
		return true;
	}

	Solid CreateBox(const Math::Vector3& min, const Math::Vector3& max, const Surface& surface)
	{
		Solid solid;
		solid.Faces = {
			MakeFace(DVec(1, 0, 0), DVec(max), surface),
			MakeFace(DVec(-1, 0, 0), DVec(min), surface),
			MakeFace(DVec(0, 1, 0), DVec(max), surface),
			MakeFace(DVec(0, -1, 0), DVec(min), surface),
			MakeFace(DVec(0, 0, 1), DVec(max), surface),
			MakeFace(DVec(0, 0, -1), DVec(min), surface),
		};
		return solid;
	}

	Solid CreatePrism(const std::vector<Math::Vector3>& footprint, float bottom, float top, const Surface& surface)
	{
		Solid solid;
		if (footprint.size() < 3)
		{
			return solid;
		}
		DVec centroid;
		for (const Math::Vector3& point : footprint)
		{
			centroid = centroid + DVec(point.x, 0.0, point.z);
		}
		centroid = centroid * (1.0 / footprint.size());

		for (size_t i = 0; i < footprint.size(); i++)
		{
			const DVec a(footprint[i].x, 0.0, footprint[i].z);
			const DVec b(footprint[(i + 1) % footprint.size()].x, 0.0, footprint[(i + 1) % footprint.size()].z);
			const DVec edge = b - a;
			if (edge.Length() < 1e-6)
			{
				continue;
			}
			DVec normal(edge.z, 0.0, -edge.x);
			if (normal.Dot(centroid - a) > 0.0)
			{
				normal = normal * -1.0;
			}
			solid.Faces.push_back(MakeFace(normal, a, surface));
		}
		solid.Faces.push_back(MakeFace(DVec(0, 1, 0), DVec(0, top, 0), surface));
		solid.Faces.push_back(MakeFace(DVec(0, -1, 0), DVec(0, bottom, 0), surface));
		return solid;
	}

	std::vector<Solid> CreateShape(Shape shape, const Math::Vector3& min, const Math::Vector3& max, const ShapeSettings& settings, const Surface& surface)
	{
		const Math::Vector3 size = max - min;
		const Math::Vector3 center = (min + max) * 0.5f;
		const float bottom = min.y;
		const float top = max.y;
		const float height = size.y;

		// Directional shapes are built rising toward +Z around the origin, then turned into place
		const bool sideways = (((settings.Facing % 4) + 4) % 4) % 2 == 1;
		const float halfWidth = (sideways ? size.z : size.x) * 0.5f;
		const float halfDepth = (sideways ? size.x : size.z) * 0.5f;
		const Math::Matrix facing = FacingMatrix(settings.Facing, Math::Vector3(center.x, 0.0f, center.z));

		std::vector<Solid> solids;
		switch (shape)
		{
		case Shape::Block:
		case Shape::Floor:
		case Shape::Ceiling:
			solids.push_back(CreateBox(min, max, surface));
			break;
		case Shape::Ramp:
		{
			Solid ramp = CreateBox(Math::Vector3(-halfWidth, bottom, -halfDepth), Math::Vector3(halfWidth, top, halfDepth), surface);
			// The slope goes from the bottom of the front edge to the top of the back edge
			ramp.Faces.push_back(MakeFace(DVec(0.0, 2.0 * halfDepth, -height), DVec(0.0, bottom, -halfDepth), surface));
			solids.push_back(Transform(ramp, facing));
			break;
		}
		case Shape::Stairs:
		{
			const int steps = std::max(1, static_cast<int>(std::round(height / std::max(settings.StepHeight, 0.01f))));
			const float stepHeight = height / steps;
			const float stepDepth = 2.0f * halfDepth / steps;
			for (int i = 0; i < steps; i++)
			{
				// Side by side columns, overlapping steps would show their shared outer faces z-fighting
				const Math::Vector3 stepMin(-halfWidth, bottom, -halfDepth + i * stepDepth);
				const Math::Vector3 stepMax(halfWidth, bottom + (i + 1) * stepHeight, -halfDepth + (i + 1) * stepDepth);
				solids.push_back(Transform(CreateBox(stepMin, stepMax, surface), facing));
			}
			break;
		}
		case Shape::Cylinder:
		{
			const int sides = std::clamp(settings.Sides, 3, 64);
			std::vector<Math::Vector3> footprint;
			for (int i = 0; i < sides; i++)
			{
				// Half a step turned so a flat side faces each axis
				const double angle = (i + 0.5) * 2.0 * PI / sides;
				footprint.emplace_back(center.x + static_cast<float>(std::cos(angle)) * size.x * 0.5f, 0.0f, center.z + static_cast<float>(std::sin(angle)) * size.z * 0.5f);
			}
			solids.push_back(CreatePrism(footprint, bottom, top, surface));
			break;
		}
		case Shape::Arch:
		{
			// A block with a half round opening from the floor, every segment is the block cut by a wedge
			// of the arc and the chord of the segment
			const int segments = std::clamp(settings.Sides, 2, 64);
			const double radiusX = std::max(0.01, static_cast<double>(halfWidth - settings.Thickness));
			const double radiusY = std::max(0.01, static_cast<double>(height - settings.Thickness));
			const DVec arcCenter(0.0, bottom, 0.0);
			auto arcPoint = [&](double angle) { return arcCenter + DVec(std::cos(angle) * radiusX, std::sin(angle) * radiusY, 0.0); };

			const Solid block = CreateBox(Math::Vector3(-halfWidth, bottom, -halfDepth), Math::Vector3(halfWidth, top, halfDepth), surface);
			for (int i = 0; i < segments; i++)
			{
				const double a0 = PI * i / segments;
				const double a1 = PI * (i + 1) / segments;
				const DVec p0 = arcPoint(a0);
				const DVec p1 = arcPoint(a1);
				const DVec r0 = (p0 - arcCenter).Normalized();
				const DVec r1 = (p1 - arcCenter).Normalized();

				Solid segment = block;
				segment.Faces.push_back(MakeFace(DVec(r0.y, -r0.x, 0.0), arcCenter, surface));
				segment.Faces.push_back(MakeFace(DVec(-r1.y, r1.x, 0.0), arcCenter, surface));
				// The segment is on the far side of the chord, its face there points back at the center
				const DVec chord = p1 - p0;
				DVec chordNormal(chord.y, -chord.x, 0.0);
				if (chordNormal.Dot(arcCenter - p0) < 0.0)
				{
					chordNormal = chordNormal * -1.0;
				}
				segment.Faces.push_back(MakeFace(chordNormal, p0, surface));
				if (Clean(segment))
				{
					solids.push_back(Transform(segment, facing));
				}
			}
			break;
		}
		case Shape::Pyramid:
		{
			const DVec apex(center.x, top, center.z);
			Solid pyramid = CreateBox(min, max, surface);
			const double halfX = size.x * 0.5;
			const double halfZ = size.z * 0.5;
			pyramid.Faces.push_back(MakeFace(DVec(height, halfX, 0.0), apex, surface));
			pyramid.Faces.push_back(MakeFace(DVec(-height, halfX, 0.0), apex, surface));
			pyramid.Faces.push_back(MakeFace(DVec(0.0, halfZ, height), apex, surface));
			pyramid.Faces.push_back(MakeFace(DVec(0.0, halfZ, -height), apex, surface));
			solids.push_back(pyramid);
			break;
		}
		case Shape::Room:
			solids = Hollow(CreateBox(min, max, surface), settings.Thickness);
			break;
		default:
			break;
		}

		std::vector<Solid> result;
		for (Solid& solid : solids)
		{
			if (Clean(solid))
			{
				result.push_back(std::move(solid));
			}
		}
		return result;
	}

	std::vector<Math::Vector3> GetVertices(const Solid& solid)
	{
		std::vector<Math::Vector3> vertices;
		for (const Polygon& polygon : BuildPolygons(solid))
		{
			for (const Math::Vector3& vertex : polygon.Vertices)
			{
				const bool known = std::any_of(vertices.begin(), vertices.end(), [&](const Math::Vector3& other) { return (other - vertex).LengthSquared() < 1e-8f; });
				if (!known)
				{
					vertices.push_back(vertex);
				}
			}
		}
		return vertices;
	}

	bool ConvexHull(const std::vector<Math::Vector3>& points, const Solid& reference, Solid& result)
	{
		std::vector<DVec> unique;
		for (const Math::Vector3& point : points)
		{
			const DVec p(point);
			if (std::none_of(unique.begin(), unique.end(), [&](const DVec& other) { return (other - p).Length() < 1e-5; }))
			{
				unique.push_back(p);
			}
		}
		result.Faces.clear();
		if (unique.size() < 4)
		{
			return false;
		}
		// Every plane through three points that has all points on one side is a hull face. Brushes have few
		// corners, so trying every triple is fast enough and has no special cases
		constexpr double epsilon = 1e-4;
		const size_t count = unique.size();
		for (size_t i = 0; i < count; i++)
		{
			for (size_t j = i + 1; j < count; j++)
			{
				for (size_t k = j + 1; k < count; k++)
				{
					DVec normal = (unique[j] - unique[i]).Cross(unique[k] - unique[i]);
					if (normal.Length() < 1e-9)
					{
						continue;
					}
					normal = normal.Normalized();
					double distance = normal.Dot(unique[i]);
					int above = 0, below = 0;
					for (const DVec& p : unique)
					{
						const double side = normal.Dot(p) - distance;
						above += side > epsilon;
						below += side < -epsilon;
						if (above && below)
						{
							break;
						}
					}
					if (above && below)
					{
						continue;
					}
					if (above)
					{
						normal = normal * -1.0;
						distance = -distance;
					}
					Face face;
					face.Normal = normal.ToVector3();
					face.Distance = static_cast<float>(distance);
					if (std::none_of(result.Faces.begin(), result.Faces.end(), [&](const Face& other) { return IsSamePlane(other, face); }))
					{
						face.Surface = GetClosestSurface(reference, face.Normal);
						result.Faces.push_back(face);
					}
				}
			}
		}
		return Clean(result);
	}

	Solid CreateOrientedBox(const Math::Vector3& center, const Math::Vector3& u, const Math::Vector3& v, const Math::Vector3& n, const Math::Vector3& halfExtents, const Surface& surface)
	{
		Solid solid;
		const Math::Vector3 axes[3] = { u, v, n };
		const float extents[3] = { halfExtents.x, halfExtents.y, halfExtents.z };
		for (int i = 0; i < 3; i++)
		{
			const DVec axis = DVec(axes[i]).Normalized();
			solid.Faces.push_back(MakeFace(axis, DVec(center) + axis * extents[i], surface));
			solid.Faces.push_back(MakeFace(axis * -1.0, DVec(center) - axis * extents[i], surface));
		}
		return solid;
	}

	std::vector<std::vector<Math::Vector3>> DecomposePolygon(const std::vector<Math::Vector3>& polygon)
	{
		auto cross = [](const Math::Vector3& a, const Math::Vector3& b, const Math::Vector3& c)
		{
			return (b.x - a.x) * (c.z - b.z) - (b.z - a.z) * (c.x - b.x);
		};
		std::vector<Math::Vector3> points = polygon;
		double area = 0.0;
		for (size_t i = 0; i < points.size(); i++)
		{
			const Math::Vector3& a = points[i];
			const Math::Vector3& b = points[(i + 1) % points.size()];
			area += static_cast<double>(a.x) * b.z - static_cast<double>(b.x) * a.z;
		}
		if (area < 0.0)
		{
			std::reverse(points.begin(), points.end());
		}

		// Ear clipping into triangles
		std::vector<std::vector<int>> pieces;
		std::vector<int> remaining(points.size());
		for (size_t i = 0; i < points.size(); i++)
		{
			remaining[i] = static_cast<int>(i);
		}
		auto inside = [&](const Math::Vector3& p, const Math::Vector3& a, const Math::Vector3& b, const Math::Vector3& c)
		{
			return cross(a, b, p) >= -1e-6f && cross(b, c, p) >= -1e-6f && cross(c, a, p) >= -1e-6f;
		};
		size_t guard = 0;
		while (remaining.size() > 3 && guard++ < points.size() * points.size())
		{
			bool clipped = false;
			for (size_t i = 0; i < remaining.size(); i++)
			{
				const int previous = remaining[(i + remaining.size() - 1) % remaining.size()];
				const int current = remaining[i];
				const int next = remaining[(i + 1) % remaining.size()];
				if (cross(points[previous], points[current], points[next]) <= 1e-6f)
				{
					continue; // reflex or straight corner
				}
				bool empty = true;
				for (int other : remaining)
				{
					if (other != previous && other != current && other != next && inside(points[other], points[previous], points[current], points[next]))
					{
						empty = false;
						break;
					}
				}
				if (empty)
				{
					pieces.push_back({ previous, current, next });
					remaining.erase(remaining.begin() + i);
					clipped = true;
					break;
				}
			}
			if (!clipped)
			{
				break; // self intersecting outline
			}
		}
		if (remaining.size() == 3)
		{
			pieces.push_back(remaining);
		}

		// Merge neighbouring pieces while they stay convex (Hertel-Mehlhorn), fewer brushes and faces
		auto isConvex = [&](const std::vector<int>& piece)
		{
			for (size_t i = 0; i < piece.size(); i++)
			{
				if (cross(points[piece[i]], points[piece[(i + 1) % piece.size()]], points[piece[(i + 2) % piece.size()]]) < -1e-6f)
				{
					return false;
				}
			}
			return true;
		};
		bool merged = true;
		while (merged)
		{
			merged = false;
			for (size_t a = 0; a < pieces.size() && !merged; a++)
			{
				for (size_t b = a + 1; b < pieces.size() && !merged; b++)
				{
					const auto& first = pieces[a];
					const auto& second = pieces[b];
					for (size_t i = 0; i < first.size() && !merged; i++)
					{
						const int from = first[i];
						const int to = first[(i + 1) % first.size()];
						// The shared edge runs the other way in the neighbour
						for (size_t j = 0; j < second.size(); j++)
						{
							if (second[j] != to || second[(j + 1) % second.size()] != from)
							{
								continue;
							}
							std::vector<int> combined;
							for (size_t k = 0; k < first.size(); k++)
							{
								combined.push_back(first[(i + 1 + k) % first.size()]);
							}
							combined.pop_back(); // ends with from, the neighbour starts with it
							for (size_t k = 0; k < second.size() - 1; k++)
							{
								combined.push_back(second[(j + 1 + k) % second.size()]);
							}
							if (isConvex(combined))
							{
								pieces[a] = combined;
								pieces.erase(pieces.begin() + b);
								merged = true;
							}
							break;
						}
					}
				}
			}
		}

		std::vector<std::vector<Math::Vector3>> result;
		for (const auto& piece : pieces)
		{
			std::vector<Math::Vector3>& convex = result.emplace_back();
			for (int index : piece)
			{
				convex.push_back(points[index]);
			}
		}
		return result;
	}

	void GetTextureAxes(const Math::Vector3& normal, const Surface& surface, Math::Vector3& u, Math::Vector3& v)
	{
		const DVec n = DVec(normal).Normalized();
		DVec tangent;
		if (std::abs(n.y) > 0.7)
		{
			// Floors, ceilings and gentle slopes follow world X, so the texture runs on across a slope onto a floor
			tangent = DVec(1.0, 0.0, 0.0) - n * n.x;
			if (tangent.Length() < 1e-6)
			{
				tangent = DVec(0.0, 0.0, 1.0) - n * n.z;
			}
		}
		else
		{
			// Walls are upright, u runs horizontally to the right seen from the front
			tangent = n.Cross(DVec(0.0, 1.0, 0.0));
		}
		tangent = tangent.Normalized();
		const DVec bitangent = n.Cross(tangent);

		const double angle = surface.Rotation * PI / 180.0;
		const DVec rotatedU = tangent * std::cos(angle) + bitangent * std::sin(angle);
		const DVec rotatedV = bitangent * std::cos(angle) - tangent * std::sin(angle);
		const double scaleU = std::abs(surface.Scale.x) > 1e-4f ? surface.Scale.x : 1.0;
		const double scaleV = std::abs(surface.Scale.y) > 1e-4f ? surface.Scale.y : 1.0;
		u = (rotatedU * (1.0 / scaleU)).ToVector3();
		v = (rotatedV * (1.0 / scaleV)).ToVector3();
	}

	Math::Vector2 GetTextureCoordinate(const Math::Vector3& worldPosition, const Math::Vector3& u, const Math::Vector3& v, const Surface& surface)
	{
		return Math::Vector2(worldPosition.Dot(u) + surface.Offset.x, worldPosition.Dot(v) + surface.Offset.y);
	}
}
