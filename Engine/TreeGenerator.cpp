#include "TreeGenerator.h"
#include "Mesh.h"
#include "Logger.h"
#include <algorithm>
#include <cmath>
#include <cstring>

// Tree settings, presets and the geometry (skeleton, bark tubes, leaf cards, LODs). Textures, the impostor bake and
// the assets are in TreeTextures.cpp

namespace TreeGen
{
namespace
{
	constexpr float Pi = 3.14159265f;

	// Small vector type for the generator (Math::Vector3's operators aren't const correct)
	struct V3
	{
		float x = 0.0f, y = 0.0f, z = 0.0f;
		V3() = default;
		V3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
		V3 operator+(const V3& o) const { return { x + o.x, y + o.y, z + o.z }; }
		V3 operator-(const V3& o) const { return { x - o.x, y - o.y, z - o.z }; }
		V3 operator*(float s) const { return { x * s, y * s, z * s }; }
		V3 operator-() const { return { -x, -y, -z }; }
		V3& operator+=(const V3& o) { x += o.x; y += o.y; z += o.z; return *this; }
	};
	float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	V3 Cross(const V3& a, const V3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
	float Length(const V3& v) { return std::sqrt(Dot(v, v)); }
	V3 Normalize(const V3& v, const V3& fallback = V3(0.0f, 1.0f, 0.0f))
	{
		const float length = Length(v);
		return length > 1e-6f ? v * (1.0f / length) : fallback;
	}
	V3 Lerp(const V3& a, const V3& b, float t) { return a + (b - a) * t; }
	Math::Vector3 ToMath(const V3& v) { return Math::Vector3(v.x, v.y, v.z); }
	// Any unit vector at right angles to v
	V3 Perpendicular(const V3& v)
	{
		const V3 helper = std::fabs(v.y) < 0.95f ? V3(0.0f, 1.0f, 0.0f) : V3(1.0f, 0.0f, 0.0f);
		return Normalize(Cross(v, helper));
	}
	// Rodrigues' rotation of v around a unit axis
	V3 Rotate(const V3& v, const V3& axis, float angle)
	{
		const float c = std::cos(angle), s = std::sin(angle);
		return v * c + Cross(axis, v) * s + axis * (Dot(axis, v) * (1.0f - c));
	}
	float Smoothstep(float a, float b, float x)
	{
		const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	// Deterministic random numbers, the same seed always grows the same tree
	struct Rng
	{
		uint64_t State;
		explicit Rng(uint64_t seed) : State(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) { Next(); }
		uint32_t Next()
		{
			State ^= State >> 12;
			State ^= State << 25;
			State ^= State >> 27;
			return static_cast<uint32_t>((State * 0x2545F4914F6CDD1Dull) >> 32);
		}
		float Float() { return (Next() >> 8) * (1.0f / 16777216.0f); }
		float Range(float low, float high) { return low + (high - low) * Float(); }
		V3 Unit()
		{
			const float z = Range(-1.0f, 1.0f);
			const float a = Range(0.0f, 2.0f * Pi);
			const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
			return { r * std::cos(a), z, r * std::sin(a) };
		}
	};

	struct Node
	{
		V3 Position;
		float Radius;
		float Sway; // Branch sway weight at this point
	};

	struct Branch
	{
		std::vector<Node> Nodes;
		int Level = 0;		// 0 = trunk / stem
		int Parent = -1;
		float Phase = 0.0f;	// 0..1, shared by a main branch and what grows out of it
		float Length = 0.0f;
		float BaseRadius = 0.0f;
	};

	struct Card
	{
		V3 Base;
		V3 Along;		// Base to tip, unit
		V3 Across;		// Tangent (u direction), unit
		V3 Normal;		// The card's face
		float Length;
		float Width;
		int Variant;	// Atlas cell
		float Sway;
		float Phase;
		float Key;		// 0..1, LODs keep the cards under their share
		bool Needles;
	};

	struct Skeleton
	{
		std::vector<Branch> Branches;
		std::vector<Card> Cards;
		// Crown ellipsoid (ambient occlusion and bent leaf normals)
		V3 CrownCenter;
		V3 CrownRadius = V3(1.0f, 1.0f, 1.0f);
		float CrownBottom = 0.0f;
		float CrownTop = 1.0f;
	};

	// Position, tangent and radius along a branch at t (0..1 of its nodes)
	void Sample(const Branch& branch, float t, V3& position, V3& tangent, float& radius, float& sway)
	{
		const int count = static_cast<int>(branch.Nodes.size());
		const float f = std::clamp(t, 0.0f, 1.0f) * (count - 1);
		const int i = std::min(static_cast<int>(f), count - 2);
		const float u = f - i;
		const Node& a = branch.Nodes[i];
		const Node& b = branch.Nodes[i + 1];
		position = Lerp(a.Position, b.Position, u);
		tangent = Normalize(b.Position - a.Position);
		radius = a.Radius + (b.Radius - a.Radius) * u;
		sway = a.Sway + (b.Sway - a.Sway) * u;
	}

	// How long trunk branches are at t (0 = crown bottom, 1 = top) for the crown shape
	float CrownProfile(CrownShape shape, float t)
	{
		switch (shape)
		{
		case CrownShape::Conical: return 1.0f - t * 0.88f;
		case CrownShape::Columnar: return 0.55f + 0.45f * std::sin(Pi * std::clamp(t * 0.9f + 0.05f, 0.0f, 1.0f));
		case CrownShape::Spreading: return (0.35f + 0.65f * Smoothstep(0.0f, 0.55f, t)) * (1.0f - 0.55f * Smoothstep(0.6f, 1.0f, t));
		default: return 0.25f + 0.75f * std::pow(std::sin(Pi * std::clamp(0.12f + t * 0.88f, 0.0f, 1.0f)), 0.7f);
		}
	}

	// Grows a branch from start along direction: gravity pulls it down, Upward turns it to the light, wobble bends it
	void Grow(Branch& branch, const V3& start, const V3& direction, float length, float baseRadius, float tipRadius, int segments,
		float gravity, float upward, float wobble, float swayStart, float swayGain, Rng& rng)
	{
		branch.Length = length;
		branch.BaseRadius = baseRadius;
		branch.Nodes.clear();
		const float step = length / segments;
		V3 position = start;
		V3 dir = Normalize(direction);
		V3 bend = rng.Unit() * wobble;
		for (int i = 0; i <= segments; i++)
		{
			const float t = static_cast<float>(i) / segments;
			const float radius = baseRadius + (tipRadius - baseRadius) * std::pow(t, 0.85f);
			branch.Nodes.push_back({ position, radius, std::min(swayStart + swayGain * t, 1.0f) });
			// Slowly changing random bend, so branches curve instead of zigzagging
			bend = Normalize(bend + rng.Unit() * 0.6f, bend) * wobble;
			const float k = 1.0f / segments;
			dir = Normalize(dir + V3(0.0f, -gravity * 2.2f * k, 0.0f) + V3(0.0f, upward * 1.5f * k, 0.0f) + bend * (2.0f * k), dir);
			position += dir * step;
		}
	}

	void GrowChildren(Skeleton& skeleton, const TreeSettings& s, int parentIndex, int level, Rng& rng, float averageParentLength)
	{
		if (level > std::clamp(s.Levels, 1, 3))
		{
			return;
		}
		const BranchLevel& p = s.Branches[level - 1];
		const Branch parent = skeleton.Branches[parentIndex]; // Copy, the vector grows below
		const bool fromTrunk = parent.Level == 0;
		const bool conifer = s.Leaves == LeafStyle::Needles;

		int count = p.Count;
		float startT = std::clamp(p.Start, 0.0f, 0.95f);
		if (fromTrunk)
		{
			// The crown starts at CrownStart of the tree's height
			const float trunkTop = parent.Nodes.back().Position.y;
			startT = std::clamp(s.CrownStart * s.Height / std::max(trunkTop, 0.01f), 0.0f, 0.95f);
		}
		else
		{
			count = static_cast<int>(std::round(p.Count * std::clamp(parent.Length / std::max(averageParentLength, 0.01f), 0.3f, 1.8f)));
		}
		count = std::clamp(count, 0, 400);

		float azimuth = rng.Range(0.0f, 2.0f * Pi);
		const float golden = 2.39996f; // 137.5 degrees, leaves and branches spiral like this
		for (int i = 0; i < count; i++)
		{
			const float t = startT + (0.985f - startT) * ((i + rng.Range(0.15f, 0.85f)) / count);
			V3 position, tangent;
			float parentRadius, parentSway;
			Sample(parent, t, position, tangent, parentRadius, parentSway);

			// Direction: tilted away from the parent by Angle, around it on a spiral. Conifer side shoots stay roughly
			// in the plane of their branch, left and right
			V3 side;
			if (conifer && !fromTrunk)
			{
				const V3 flat = Normalize(Cross(V3(0.0f, 1.0f, 0.0f), tangent), Perpendicular(tangent));
				side = (i % 2 == 0 ? flat : -flat);
				side = Normalize(side + V3(0.0f, rng.Range(-0.25f, 0.35f), 0.0f));
			}
			else
			{
				azimuth += golden + rng.Range(-0.3f, 0.3f);
				const V3 a = Perpendicular(tangent);
				side = Rotate(a, tangent, azimuth);
			}
			const float angle = (p.Angle + rng.Range(-0.18f, 0.18f) * p.Angle) * Pi / 180.0f;
			V3 dir = Normalize(tangent * std::cos(angle) + side * std::sin(angle));

			float length;
			if (fromTrunk)
			{
				const float crownT = (t - startT) / std::max(1.0f - startT, 0.01f);
				length = s.Height * p.Length * CrownProfile(s.Crown, crownT) * rng.Range(0.8f, 1.15f);
			}
			else
			{
				length = parent.Length * p.Length * (1.0f - 0.55f * t) * rng.Range(0.75f, 1.2f);
			}
			if (length < 0.05f)
			{
				continue;
			}
			const float baseRadius = std::min(parentRadius * p.Radius, parentRadius * 0.85f) * rng.Range(0.85f, 1.1f);
			const int segments = std::clamp(static_cast<int>(length / (level == 1 ? 0.35f : 0.22f)), 3, level == 1 ? 14 : 8);
			static const float swayGain[4] = { 0.0f, 0.45f, 0.35f, 0.25f };

			Branch child;
			child.Level = level;
			child.Parent = parentIndex;
			child.Phase = fromTrunk ? rng.Float() : std::fmod(parent.Phase + rng.Range(-0.08f, 0.08f) + 1.0f, 1.0f);
			// Starts inside the parent, the joint is hidden
			Grow(child, position - dir * (parentRadius * 0.5f), dir, length, baseRadius, std::max(baseRadius * 0.12f, 0.004f), segments,
				p.Gravity, s.Upward, p.Wobble, parentSway, swayGain[level], rng);
			skeleton.Branches.push_back(child);
		}
	}

	void AddLeafCards(Skeleton& skeleton, const TreeSettings& s, Rng& rng)
	{
		if (s.LeafDensity <= 0.0f || s.LeafSize <= 0.0f)
		{
			return;
		}
		const int lastLevel = std::clamp(s.Levels, 1, 3);
		const bool needles = s.Leaves == LeafStyle::Needles;
		const V3 up(0.0f, 1.0f, 0.0f);
		for (const Branch& branch : skeleton.Branches)
		{
			// Twigs carry the leaves, the outer part of the level before them too so its tips aren't bare
			float from;
			if (branch.Level == lastLevel)
			{
				from = needles ? 0.1f : 0.25f;
			}
			else if (branch.Level == lastLevel - 1 && branch.Level > 0)
			{
				from = 0.55f;
			}
			else
			{
				continue;
			}

			if (needles)
			{
				// Needle sprays follow the shoot in pieces, folded into a shallow V
				const float pieceLength = s.LeafSize * 0.9f;
				const int pieces = std::clamp(static_cast<int>(std::round(branch.Length * (1.0f - from) * s.LeafDensity / pieceLength)), 1, 24);
				for (int i = 0; i < pieces; i++)
				{
					const float t0 = from + (1.0f - from) * (static_cast<float>(i) / pieces);
					V3 p0, tangent;
					float radius, sway;
					Sample(branch, t0, p0, tangent, radius, sway);
					Card card{};
					card.Base = p0;
					card.Along = Normalize(tangent + rng.Unit() * 0.1f);
					V3 normal = Normalize(up - card.Along * Dot(up, card.Along), Perpendicular(card.Along));
					normal = Normalize(Rotate(normal, card.Along, rng.Range(-0.7f, 0.7f)));
					card.Normal = normal;
					card.Across = Normalize(Cross(-card.Along, normal));
					card.Length = pieceLength * rng.Range(0.95f, 1.15f);
					card.Width = s.LeafSize * rng.Range(0.85f, 1.1f);
					card.Variant = static_cast<int>(rng.Next() % 4);
					card.Sway = std::min(sway + 0.05f, 1.0f);
					card.Phase = branch.Phase;
					card.Key = rng.Float();
					card.Needles = true;
					skeleton.Cards.push_back(card);
					if (rng.Float() < 0.5f)
					{
						// A second spray turned around the shoot
						Card cross = card;
						cross.Normal = Normalize(Rotate(card.Normal, card.Along, rng.Range(1.1f, 1.9f) * (rng.Float() < 0.5f ? 1.0f : -1.0f)));
						cross.Across = Normalize(Cross(-cross.Along, cross.Normal));
						cross.Variant = static_cast<int>(rng.Next() % 4);
						cross.Width *= 0.85f;
						cross.Key = rng.Float();
						skeleton.Cards.push_back(cross);
					}
				}
				continue;
			}

			const int cards = std::clamp(static_cast<int>(std::round(branch.Length * (1.0f - from) * s.LeafDensity / (s.LeafSize * 0.45f))), 1, 16);
			for (int i = 0; i < cards; i++)
			{
				const float t = from + (1.0f - from) * ((i + rng.Range(0.2f, 1.0f)) / cards);
				V3 position, tangent;
				float radius, sway;
				Sample(branch, t, position, tangent, radius, sway);
				const V3 outward = Normalize(V3(position.x, 0.0f, position.z), rng.Unit());
				Card card{};
				card.Along = Normalize(tangent * 0.5f + outward * 0.35f + up * 0.3f + rng.Unit() * 0.5f);
				V3 face = Normalize(up * 0.7f + outward * 0.3f + rng.Unit() * 0.45f);
				// A random side up mirrors the atlas cell, more variety from the same four clusters
				if (rng.Float() < 0.5f)
				{
					face = -face;
				}
				card.Normal = Normalize(face - card.Along * Dot(face, card.Along), Perpendicular(card.Along));
				card.Across = Normalize(Cross(-card.Along, card.Normal));
				card.Length = s.LeafSize * rng.Range(0.8f, 1.2f);
				card.Width = card.Length;
				card.Base = position - card.Along * (card.Length * 0.12f);
				card.Variant = static_cast<int>(rng.Next() % 4);
				card.Sway = std::min(sway + 0.05f, 1.0f);
				card.Phase = branch.Phase;
				card.Key = rng.Float();
				card.Needles = false;
				skeleton.Cards.push_back(card);
			}
		}
	}

	void BuildSkeleton(const TreeSettings& s, Skeleton& skeleton)
	{
		Rng rng(s.Seed);
		const int stems = std::clamp(s.Stems, 1, 16);
		const float sink = std::min(0.3f, s.Height * 0.04f);
		for (int stem = 0; stem < stems; stem++)
		{
			V3 direction(0.0f, 1.0f, 0.0f);
			V3 start(0.0f, -sink, 0.0f);
			float height = s.Height;
			if (stems > 1)
			{
				// Bushes: stems around the middle leaning outwards
				const float azimuth = (stem + rng.Range(-0.3f, 0.3f)) / stems * 2.0f * Pi;
				const float spread = s.StemSpread * rng.Range(0.6f, 1.2f) * Pi / 180.0f;
				const V3 out(std::cos(azimuth), 0.0f, std::sin(azimuth));
				direction = Normalize(V3(0.0f, std::cos(spread), 0.0f) + out * std::sin(spread));
				start = start + out * (s.TrunkRadius * rng.Range(0.5f, 2.0f));
				height *= rng.Range(0.7f, 1.0f);
			}
			else
			{
				const float lean = s.Lean * rng.Range(0.5f, 1.5f);
				const float azimuth = rng.Range(0.0f, 2.0f * Pi);
				direction = Normalize(V3(std::cos(azimuth) * lean, 1.0f, std::sin(azimuth) * lean));
			}
			Branch trunk;
			trunk.Level = 0;
			trunk.Phase = rng.Float();
			const int segments = std::clamp(static_cast<int>(height / 0.45f), 10, 48);
			Grow(trunk, start, direction, height + sink, s.TrunkRadius, std::max(s.TrunkRadius * s.TrunkTaper, 0.01f), segments,
				0.0f, 0.0f, s.TrunkWobble * 0.6f, 0.0f, 0.0f, rng);
			skeleton.Branches.push_back(trunk);
		}

		// Level by level, so the average parent length of a level is known
		for (int level = 1; level <= std::clamp(s.Levels, 1, 3); level++)
		{
			float total = 0.0f;
			int parents = 0;
			const size_t count = skeleton.Branches.size();
			for (size_t i = 0; i < count; i++)
			{
				if (skeleton.Branches[i].Level == level - 1)
				{
					total += skeleton.Branches[i].Length;
					parents++;
				}
			}
			const float average = parents > 0 ? total / parents : 1.0f;
			for (size_t i = 0; i < count; i++)
			{
				if (skeleton.Branches[i].Level == level - 1)
				{
					GrowChildren(skeleton, s, static_cast<int>(i), level, rng, average);
				}
			}
		}
		AddLeafCards(skeleton, s, rng);

		// The crown: the box around the leaves (or the branches of a bare tree)
		V3 low(1e9f, 1e9f, 1e9f), high(-1e9f, -1e9f, -1e9f);
		auto grow = [&](const V3& p)
		{
			low = V3(std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z));
			high = V3(std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z));
		};
		for (const Card& card : skeleton.Cards)
		{
			grow(card.Base + card.Along * (card.Length * 0.5f));
		}
		if (skeleton.Cards.empty())
		{
			for (const Branch& branch : skeleton.Branches)
			{
				if (branch.Level > 0)
				{
					grow(branch.Nodes.back().Position);
				}
			}
		}
		if (low.x > high.x)
		{
			low = V3(-1.0f, 0.0f, -1.0f);
			high = V3(1.0f, s.Height, 1.0f);
		}
		skeleton.CrownCenter = (low + high) * 0.5f;
		skeleton.CrownRadius = V3(std::max((high.x - low.x) * 0.5f, 0.3f), std::max((high.y - low.y) * 0.5f, 0.3f), std::max((high.z - low.z) * 0.5f, 0.3f));
		skeleton.CrownBottom = low.y;
		skeleton.CrownTop = high.y;
	}

	// 0 in the middle of the crown, 1 on its surface and outside
	float CrownDepth(const Skeleton& skeleton, const V3& p)
	{
		const V3 d = p - skeleton.CrownCenter;
		const V3 q(d.x / skeleton.CrownRadius.x, d.y / skeleton.CrownRadius.y, d.z / skeleton.CrownRadius.z);
		return std::min(Length(q), 1.5f);
	}

	// Inside the crown is darker, lower down too (the crown shades it from the sky)
	float CrownOcclusion(const Skeleton& skeleton, const V3& p)
	{
		const float depth = CrownDepth(skeleton, p);
		const float height = std::clamp((p.y - skeleton.CrownBottom) / std::max(skeleton.CrownTop - skeleton.CrownBottom, 0.1f), 0.0f, 1.0f);
		float ao = 0.3f + 0.7f * Smoothstep(0.1f, 1.05f, depth);
		ao *= 0.72f + 0.28f * height;
		return std::clamp(ao, 0.12f, 1.0f);
	}

	uint32_t PackColor(float r, float g, float b, float a)
	{
		auto byte = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
		return byte(r) | (byte(g) << 8) | (byte(b) << 16) | (byte(a) << 24);
	}

	struct LodDetail
	{
		float SidesPerMeter;	// Ring sides per meter of radius
		int MaxSides;
		float SkipRadius;		// Thinner branches aren't drawn
		int NodeStep;
		float CardShare;		// Share of the leaf cards kept (made bigger to keep the coverage)
	};
	const LodDetail LodDetails[3] = {
		{ 40.0f, 14, 0.012f, 1, 1.0f },
		{ 22.0f, 9, 0.03f, 2, 0.45f },
		{ 13.0f, 6, 0.07f, 3, 0.16f },
	};

	void AddTube(Mesh& mesh, const Branch& branch, const Skeleton& skeleton, const TreeSettings& s, const LodDetail& detail, bool trunk)
	{
		if (branch.BaseRadius < detail.SkipRadius || branch.Nodes.size() < 2)
		{
			return;
		}
		const int sides = std::clamp(static_cast<int>(std::round(branch.BaseRadius * detail.SidesPerMeter)), 3, detail.MaxSides);
		// Nodes to use: every NodeStep-th, always the first and the last
		std::vector<int> nodes;
		for (int i = 0; i < static_cast<int>(branch.Nodes.size()); i += detail.NodeStep)
		{
			nodes.push_back(i);
		}
		if (nodes.back() != static_cast<int>(branch.Nodes.size()) - 1)
		{
			nodes.push_back(static_cast<int>(branch.Nodes.size()) - 1);
		}

		// The bark texture repeats BarkTiling times around the trunk, fewer times around thin branches, square texels
		const float tilesAround = trunk ? std::max(1.0f, std::round(s.BarkTiling)) : std::max(1.0f, std::round(s.BarkTiling * branch.BaseRadius / std::max(s.TrunkRadius, 0.01f)));
		const float texelLength = 2.0f * Pi * std::max(branch.BaseRadius, 0.005f) / tilesAround;
		const float baseY = branch.Nodes.front().Position.y;
		const float flareHeight = 0.25f + s.TrunkRadius * 1.5f;
		const float flarePhase = static_cast<float>(s.Seed % 97) * 0.37f;

		const uint32_t first = static_cast<uint32_t>(mesh.vertexes.size());
		V3 right;
		float v = 0.0f;
		for (size_t n = 0; n < nodes.size(); n++)
		{
			const Node& node = branch.Nodes[nodes[n]];
			const V3 prev = branch.Nodes[nodes[n > 0 ? n - 1 : n]].Position;
			const V3 next = branch.Nodes[nodes[n + 1 < nodes.size() ? n + 1 : n]].Position;
			const V3 forward = Normalize(next - prev);
			// Parallel transport: the ring doesn't twist along the branch
			if (n == 0)
			{
				right = Perpendicular(forward);
			}
			else
			{
				right = Normalize(right - forward * Dot(right, forward), Perpendicular(forward));
				v += Length(node.Position - branch.Nodes[nodes[n - 1]].Position) / texelLength;
			}
			const V3 up = Cross(forward, right);
			// Taper slope, so the normals lean along a cone
			const float slope = n + 1 < nodes.size() ? (node.Radius - branch.Nodes[nodes[n + 1]].Radius) / std::max(Length(branch.Nodes[nodes[n + 1]].Position - node.Position), 0.001f) : 0.0f;
			const float ao = trunk && node.Position.y < skeleton.CrownBottom
				? 0.55f + 0.45f * Smoothstep(-0.2f, 1.2f, node.Position.y)
				: CrownOcclusion(skeleton, node.Position);

			for (int j = 0; j <= sides; j++)
			{
				const float angle = static_cast<float>(j) / sides * 2.0f * Pi;
				const V3 radial = right * std::cos(angle) + up * std::sin(angle);
				float radius = node.Radius;
				if (trunk)
				{
					// Roots spreading at the base, buttresses between them, and a trunk that isn't perfectly round
					const float h = node.Position.y - baseY;
					const float flare = s.RootFlare * std::exp(-h / flareHeight);
					radius *= 1.0f + flare * (0.45f + 0.55f * std::pow(std::fabs(std::cos(angle * 2.5f + flarePhase)), 3.0f));
					radius *= 1.0f + 0.045f * std::sin(angle * 3.0f + h * 1.3f + flarePhase) + 0.025f * std::sin(angle * 7.0f - h * 2.1f);
				}
				Mesh::Vertex vertex{};
				const V3 position = node.Position + radial * radius;
				vertex.position = ToMath(position);
				vertex.normal = ToMath(Normalize(radial + forward * slope));
				vertex.tangent = ToMath(Normalize(right * -std::sin(angle) + up * std::cos(angle)));
				vertex.uv = Math::Vector2(static_cast<float>(j) / sides * tilesAround, v);
				vertex.color = PackColor(ao, node.Sway, 0.0f, branch.Phase);
				mesh.vertexes.push_back(vertex);
			}
		}
		const uint32_t ring = static_cast<uint32_t>(sides + 1);
		for (uint32_t n = 0; n + 1 < nodes.size(); n++)
		{
			for (uint32_t j = 0; j < static_cast<uint32_t>(sides); j++)
			{
				const uint32_t a = first + n * ring + j;
				const uint32_t b = a + 1;
				const uint32_t c = a + ring;
				const uint32_t d = c + 1;
				mesh.indices32.insert(mesh.indices32.end(), { a, c, b, b, c, d });
			}
		}
	}

	// Leaf normals bend towards the outside of the crown, so the crown shades like one soft volume instead of
	// thousands of flat cards. face = the card's side that looks out of the crown
	V3 CrownOutward(const Skeleton& skeleton, const V3& position)
	{
		const V3 d = position - skeleton.CrownCenter;
		return Normalize(V3(d.x / skeleton.CrownRadius.x, d.y / skeleton.CrownRadius.y * 0.8f + 0.15f, d.z / skeleton.CrownRadius.z));
	}
	V3 BentNormal(const Skeleton& skeleton, const V3& position, const V3& face)
	{
		return Normalize(Lerp(face, CrownOutward(skeleton, position), 0.72f), face);
	}

	void AddCard(Mesh& mesh, const Card& card, float scale, const Skeleton& skeleton, int atlasCells)
	{
		const float length = card.Length * scale;
		const float width = card.Width * scale;
		const int cells = std::clamp(atlasCells, 1, 4);
		const int variant = card.Variant % (cells * cells);
		const float cell = 1.0f / cells;
		const float cellU = (variant % cells) * cell;
		const float cellV = (variant / cells) * cell;
		const uint32_t first = static_cast<uint32_t>(mesh.vertexes.size());
		const V3 down(0.0f, -1.0f, 0.0f);
		// The side facing out of the crown is shaded. When that is the back, u is mirrored and the tangent turned, so
		// the normal map's binormal (cross(normal, tangent)) still points down the texture (base to tip = -Along)
		const bool flipped = Dot(card.Normal, CrownOutward(skeleton, card.Base + card.Along * (length * 0.5f))) < 0.0f;
		const V3 face = flipped ? -card.Normal : card.Normal;
		const V3 across = flipped ? -card.Across : card.Across;
		// Rows from the base to the tip, columns across. Leaf clusters droop towards the tip, needle sprays fold into a V
		const int columns = card.Needles ? 3 : 2;
		const int rows = card.Needles ? 2 : 3;
		for (int r = 0; r < rows; r++)
		{
			const float t = static_cast<float>(r) / (rows - 1);
			V3 center = card.Base + card.Along * (length * t);
			if (!card.Needles)
			{
				center += down * (length * 0.14f * t * t);
			}
			for (int c = 0; c < columns; c++)
			{
				const float a = static_cast<float>(c) / (columns - 1); // 0..1 across
				V3 position = center + card.Across * (width * (a - 0.5f));
				if (card.Needles)
				{
					position += card.Normal * (width * 0.22f * std::fabs(a - 0.5f) * 2.0f);
				}
				const V3 normal = BentNormal(skeleton, position, face);
				const V3 tangent = Normalize(across - normal * Dot(across, normal), Perpendicular(normal));
				Mesh::Vertex vertex{};
				vertex.position = ToMath(position);
				vertex.normal = ToMath(normal);
				vertex.tangent = ToMath(tangent);
				vertex.uv = Math::Vector2(cellU + (flipped ? 1.0f - a : a) * cell, cellV + (1.0f - t) * cell);
				const float flutter = card.Needles ? 0.35f + 0.25f * t : 0.2f + 0.8f * t;
				vertex.color = PackColor(CrownOcclusion(skeleton, position), card.Sway, flutter, card.Phase);
				mesh.vertexes.push_back(vertex);
			}
		}
		for (int r = 0; r + 1 < rows; r++)
		{
			for (int c = 0; c + 1 < columns; c++)
			{
				const uint32_t a = first + r * columns + c;
				const uint32_t b = a + 1;
				const uint32_t d = a + columns;
				const uint32_t e = d + 1;
				mesh.indices32.insert(mesh.indices32.end(), { a, d, b, b, d, e });
			}
		}
	}
}

// ---- Names

const char* GetBarkStyleName(BarkStyle style)
{
	switch (style)
	{
	case BarkStyle::Furrowed: return "Furrowed (oak)";
	case BarkStyle::Plated: return "Plated (pine, spruce)";
	case BarkStyle::Birch: return "Birch";
	case BarkStyle::Smooth: return "Smooth (beech, shrubs)";
	default: return "?";
	}
}

const char* GetLeafStyleName(LeafStyle style)
{
	switch (style)
	{
	case LeafStyle::Broadleaf: return "Broadleaf (lobed)";
	case LeafStyle::Round: return "Round (birch)";
	case LeafStyle::Needles: return "Needles";
	case LeafStyle::Small: return "Small (shrub)";
	default: return "?";
	}
}

const char* GetCrownShapeName(CrownShape shape)
{
	switch (shape)
	{
	case CrownShape::Conical: return "Conical";
	case CrownShape::Rounded: return "Rounded";
	case CrownShape::Columnar: return "Columnar";
	case CrownShape::Spreading: return "Spreading (crown on top)";
	default: return "?";
	}
}

// ---- Presets

const std::vector<std::string>& GetPresetNames()
{
	static const std::vector<std::string> names = { "Oak", "Birch", "Spruce", "Pine", "Bush", "Dead Tree" };
	return names;
}

TreeSettings MakePreset(const std::string& name)
{
	TreeSettings s;
	s.Preset = name;
	auto level = [](int count, float length, float angle, float radius, float gravity, float wobble, float start)
	{
		BranchLevel l;
		l.Count = count;
		l.Length = length;
		l.Angle = angle;
		l.Radius = radius;
		l.Gravity = gravity;
		l.Wobble = wobble;
		l.Start = start;
		return l;
	};
	auto lods = [&s](float a, float b, float c, float d)
	{
		s.LodDistances[0] = a;
		s.LodDistances[1] = b;
		s.LodDistances[2] = c;
		s.LodDistances[3] = d;
	};

	if (name == "Birch")
	{
		s.Height = 16.0f; s.TrunkRadius = 0.2f; s.TrunkTaper = 0.1f; s.RootFlare = 0.25f; s.TrunkWobble = 0.15f; s.Lean = 0.05f;
		s.Crown = CrownShape::Columnar; s.CrownStart = 0.35f; s.Upward = 0.2f; s.Levels = 3;
		s.Branches[0] = level(34, 0.28f, 38.0f, 0.5f, -0.05f, 0.25f, 0.0f);
		s.Branches[1] = level(8, 0.55f, 40.0f, 0.5f, 0.35f, 0.3f, 0.15f);
		s.Branches[2] = level(6, 0.5f, 30.0f, 0.6f, 0.65f, 0.25f, 0.1f);
		s.Leaves = LeafStyle::Round; s.LeafSize = 0.36f; s.LeafDensity = 1.7f;
		s.LeafColor = Math::Vector3(0.36f, 0.5f, 0.14f); s.LeafColorVariation = 0.25f; s.Translucency = 0.75f;
		s.Bark = BarkStyle::Birch; s.BarkColor = Math::Vector3(0.88f, 0.86f, 0.82f); s.BarkTiling = 2.0f; s.Moss = 0.05f;
		s.TrunkBend = 0.32f; s.BranchSway = 0.18f; s.LeafFlutter = 0.04f;
		lods(25.0f, 55.0f, 110.0f, 1000.0f);
	}
	else if (name == "Spruce")
	{
		s.Height = 20.0f; s.TrunkRadius = 0.33f; s.TrunkTaper = 0.03f; s.RootFlare = 0.5f; s.TrunkWobble = 0.06f; s.Lean = 0.01f;
		s.Crown = CrownShape::Conical; s.CrownStart = 0.07f; s.Upward = 0.05f; s.Levels = 2;
		s.Branches[0] = level(105, 0.3f, 96.0f, 0.3f, 0.3f, 0.12f, 0.0f);
		s.Branches[1] = level(20, 0.4f, 62.0f, 0.5f, 0.3f, 0.2f, 0.08f);
		s.Branches[2] = level(4, 0.4f, 40.0f, 0.6f, 0.1f, 0.2f, 0.1f);
		s.Leaves = LeafStyle::Needles; s.LeafSize = 0.72f; s.LeafDensity = 1.35f;
		s.LeafColor = Math::Vector3(0.13f, 0.23f, 0.11f); s.LeafColorVariation = 0.15f; s.Translucency = 0.35f;
		s.Bark = BarkStyle::Plated; s.BarkColor = Math::Vector3(0.34f, 0.26f, 0.21f); s.BarkTiling = 3.0f; s.Moss = 0.1f;
		s.TrunkBend = 0.22f; s.BranchSway = 0.1f; s.LeafFlutter = 0.01f;
		lods(30.0f, 65.0f, 130.0f, 1200.0f);
	}
	else if (name == "Pine")
	{
		s.Height = 18.0f; s.TrunkRadius = 0.3f; s.TrunkTaper = 0.08f; s.RootFlare = 0.4f; s.TrunkWobble = 0.35f; s.Lean = 0.06f;
		s.Crown = CrownShape::Spreading; s.CrownStart = 0.58f; s.Upward = 0.3f; s.Levels = 3;
		s.Branches[0] = level(36, 0.34f, 68.0f, 0.45f, 0.05f, 0.4f, 0.0f);
		s.Branches[1] = level(9, 0.5f, 45.0f, 0.5f, -0.1f, 0.35f, 0.15f);
		s.Branches[2] = level(7, 0.45f, 38.0f, 0.6f, 0.0f, 0.3f, 0.1f);
		s.Leaves = LeafStyle::Needles; s.LeafSize = 0.68f; s.LeafDensity = 1.6f;
		s.LeafColor = Math::Vector3(0.18f, 0.28f, 0.13f); s.LeafColorVariation = 0.18f; s.Translucency = 0.35f;
		s.Bark = BarkStyle::Plated; s.BarkColor = Math::Vector3(0.55f, 0.34f, 0.23f); s.BarkTiling = 2.0f; s.Moss = 0.05f;
		s.TrunkBend = 0.28f; s.BranchSway = 0.12f; s.LeafFlutter = 0.01f;
		lods(30.0f, 65.0f, 130.0f, 1200.0f);
	}
	else if (name == "Bush")
	{
		s.Height = 2.2f; s.TrunkRadius = 0.045f; s.TrunkTaper = 0.25f; s.RootFlare = 0.0f; s.TrunkWobble = 0.4f; s.Lean = 0.0f;
		s.Stems = 7; s.StemSpread = 35.0f;
		s.Crown = CrownShape::Rounded; s.CrownStart = 0.15f; s.Upward = 0.25f; s.Levels = 2;
		s.Branches[0] = level(12, 0.45f, 50.0f, 0.65f, 0.1f, 0.4f, 0.0f);
		s.Branches[1] = level(7, 0.5f, 45.0f, 0.6f, 0.05f, 0.35f, 0.15f);
		s.Branches[2] = level(4, 0.45f, 40.0f, 0.6f, 0.0f, 0.3f, 0.1f);
		s.Leaves = LeafStyle::Small; s.LeafSize = 0.32f; s.LeafDensity = 1.7f;
		s.LeafColor = Math::Vector3(0.24f, 0.38f, 0.12f); s.LeafColorVariation = 0.3f; s.Translucency = 0.6f;
		s.Bark = BarkStyle::Smooth; s.BarkColor = Math::Vector3(0.35f, 0.3f, 0.25f); s.BarkTiling = 1.0f; s.Moss = 0.0f;
		s.TrunkBend = 0.12f; s.BranchSway = 0.08f; s.LeafFlutter = 0.03f;
		lods(12.0f, 25.0f, 50.0f, 300.0f);
	}
	else if (name == "Dead Tree")
	{
		s.Height = 11.0f; s.TrunkRadius = 0.34f; s.TrunkTaper = 0.1f; s.RootFlare = 0.8f; s.TrunkWobble = 0.45f; s.Lean = 0.08f;
		s.Crown = CrownShape::Rounded; s.CrownStart = 0.35f; s.Upward = 0.1f; s.Levels = 3;
		s.Branches[0] = level(14, 0.4f, 55.0f, 0.55f, 0.05f, 0.6f, 0.0f);
		s.Branches[1] = level(6, 0.5f, 45.0f, 0.55f, 0.05f, 0.6f, 0.15f);
		s.Branches[2] = level(4, 0.45f, 40.0f, 0.6f, 0.0f, 0.5f, 0.1f);
		s.LeafDensity = 0.0f;
		s.Bark = BarkStyle::Furrowed; s.BarkColor = Math::Vector3(0.42f, 0.4f, 0.37f); s.BarkTiling = 3.0f; s.Moss = 0.35f;
		s.TrunkBend = 0.06f; s.BranchSway = 0.05f; s.LeafFlutter = 0.0f;
		lods(25.0f, 55.0f, 110.0f, 900.0f);
	}
	else
	{
		s.Preset = "Oak";
		s.Height = 14.0f; s.TrunkRadius = 0.38f; s.TrunkTaper = 0.12f; s.RootFlare = 0.7f; s.TrunkWobble = 0.3f; s.Lean = 0.04f;
		s.Crown = CrownShape::Rounded; s.CrownStart = 0.3f; s.Upward = 0.12f; s.Levels = 3;
		s.Branches[0] = level(30, 0.5f, 62.0f, 0.55f, 0.15f, 0.35f, 0.0f);
		s.Branches[1] = level(9, 0.5f, 45.0f, 0.55f, 0.08f, 0.35f, 0.15f);
		s.Branches[2] = level(6, 0.45f, 40.0f, 0.6f, 0.0f, 0.3f, 0.1f);
		s.Leaves = LeafStyle::Broadleaf; s.LeafSize = 0.5f; s.LeafDensity = 1.25f;
		s.LeafColor = Math::Vector3(0.25f, 0.38f, 0.1f); s.LeafColorVariation = 0.25f; s.Translucency = 0.65f;
		s.Bark = BarkStyle::Furrowed; s.BarkColor = Math::Vector3(0.36f, 0.31f, 0.27f); s.BarkTiling = 3.0f; s.Moss = 0.25f;
		s.TrunkBend = 0.18f; s.BranchSway = 0.12f; s.LeafFlutter = 0.03f;
		lods(25.0f, 55.0f, 110.0f, 1000.0f);
	}
	return s;
}

// ---- Saving

namespace
{
	Json::Array ToArray(const Math::Vector3& v) { return Json::Array{ Json(v.x), Json(v.y), Json(v.z) }; }

	float ReadFloat(const rapidjson::Value& object, const char* name, float fallback)
	{
		return object.HasMember(name) && object[name].IsNumber() ? object[name].GetFloat() : fallback;
	}
	int ReadInt(const rapidjson::Value& object, const char* name, int fallback)
	{
		return object.HasMember(name) && object[name].IsNumber() ? static_cast<int>(object[name].GetDouble()) : fallback;
	}
	Math::Vector3 ReadVector(const rapidjson::Value& object, const char* name, const Math::Vector3& fallback)
	{
		if (!object.HasMember(name) || !object[name].IsArray() || object[name].Size() < 3)
		{
			return fallback;
		}
		const auto& a = object[name];
		for (rapidjson::SizeType i = 0; i < 3; i++)
		{
			if (!a[i].IsNumber())
			{
				return fallback;
			}
		}
		return Math::Vector3(a[0].GetFloat(), a[1].GetFloat(), a[2].GetFloat());
	}
}

Json::Object SaveSettings(const TreeSettings& s)
{
	Json::Object o;
	o.emplace("Preset", s.Preset);
	o.emplace("Seed", static_cast<int>(s.Seed));
	o.emplace("Height", s.Height);
	o.emplace("TrunkRadius", s.TrunkRadius);
	o.emplace("TrunkTaper", s.TrunkTaper);
	o.emplace("RootFlare", s.RootFlare);
	o.emplace("TrunkWobble", s.TrunkWobble);
	o.emplace("Lean", s.Lean);
	o.emplace("Stems", s.Stems);
	o.emplace("StemSpread", s.StemSpread);
	o.emplace("Crown", static_cast<int>(s.Crown));
	o.emplace("CrownStart", s.CrownStart);
	o.emplace("Upward", s.Upward);
	o.emplace("Levels", s.Levels);
	Json::Array levels;
	for (const BranchLevel& l : s.Branches)
	{
		Json::Object level;
		level.emplace("Count", l.Count);
		level.emplace("Length", l.Length);
		level.emplace("Angle", l.Angle);
		level.emplace("Radius", l.Radius);
		level.emplace("Gravity", l.Gravity);
		level.emplace("Wobble", l.Wobble);
		level.emplace("Start", l.Start);
		levels.push_back(level);
	}
	o.emplace("Branches", levels);
	o.emplace("Leaves", static_cast<int>(s.Leaves));
	o.emplace("LeafSize", s.LeafSize);
	o.emplace("LeafDensity", s.LeafDensity);
	o.emplace("LeafColor", ToArray(s.LeafColor));
	o.emplace("LeafColorVariation", s.LeafColorVariation);
	o.emplace("Autumn", s.Autumn);
	o.emplace("Translucency", s.Translucency);
	o.emplace("Bark", static_cast<int>(s.Bark));
	o.emplace("BarkColor", ToArray(s.BarkColor));
	o.emplace("BarkTiling", s.BarkTiling);
	o.emplace("Moss", s.Moss);
	o.emplace("TrunkBend", s.TrunkBend);
	o.emplace("BranchSway", s.BranchSway);
	o.emplace("LeafFlutter", s.LeafFlutter);
	o.emplace("LodDistances", Json::Array{ Json(s.LodDistances[0]), Json(s.LodDistances[1]), Json(s.LodDistances[2]), Json(s.LodDistances[3]) });
	o.emplace("BarkAlbedoFile", s.BarkAlbedoFile);
	o.emplace("BarkNormalFile", s.BarkNormalFile);
	o.emplace("LeafAlbedoFile", s.LeafAlbedoFile);
	o.emplace("LeafNormalFile", s.LeafNormalFile);
	o.emplace("LeafOpacityFile", s.LeafOpacityFile);
	o.emplace("LeafAtlasCells", s.LeafAtlasCells);
	o.emplace("Impostor", s.Impostor);
	o.emplace("TextureSize", s.TextureSize);
	return o;
}

void LoadSettings(const rapidjson::Value& o, TreeSettings& s)
{
	if (!o.IsObject())
	{
		return;
	}
	// Missing values come from the preset, so files written before a setting existed keep a sensible tree
	if (o.HasMember("Preset") && o["Preset"].IsString())
	{
		s = MakePreset(o["Preset"].GetString());
		s.Preset = o["Preset"].GetString();
	}
	s.Seed = static_cast<uint32_t>(ReadInt(o, "Seed", static_cast<int>(s.Seed)));
	s.Height = ReadFloat(o, "Height", s.Height);
	s.TrunkRadius = ReadFloat(o, "TrunkRadius", s.TrunkRadius);
	s.TrunkTaper = ReadFloat(o, "TrunkTaper", s.TrunkTaper);
	s.RootFlare = ReadFloat(o, "RootFlare", s.RootFlare);
	s.TrunkWobble = ReadFloat(o, "TrunkWobble", s.TrunkWobble);
	s.Lean = ReadFloat(o, "Lean", s.Lean);
	s.Stems = ReadInt(o, "Stems", s.Stems);
	s.StemSpread = ReadFloat(o, "StemSpread", s.StemSpread);
	s.Crown = static_cast<CrownShape>(std::clamp(ReadInt(o, "Crown", static_cast<int>(s.Crown)), 0, static_cast<int>(CrownShape::Count) - 1));
	s.CrownStart = ReadFloat(o, "CrownStart", s.CrownStart);
	s.Upward = ReadFloat(o, "Upward", s.Upward);
	s.Levels = std::clamp(ReadInt(o, "Levels", s.Levels), 1, 3);
	if (o.HasMember("Branches") && o["Branches"].IsArray())
	{
		const auto& levels = o["Branches"];
		for (rapidjson::SizeType i = 0; i < levels.Size() && i < 3; i++)
		{
			BranchLevel& l = s.Branches[i];
			const auto& level = levels[i];
			if (!level.IsObject())
			{
				continue;
			}
			l.Count = ReadInt(level, "Count", l.Count);
			l.Length = ReadFloat(level, "Length", l.Length);
			l.Angle = ReadFloat(level, "Angle", l.Angle);
			l.Radius = ReadFloat(level, "Radius", l.Radius);
			l.Gravity = ReadFloat(level, "Gravity", l.Gravity);
			l.Wobble = ReadFloat(level, "Wobble", l.Wobble);
			l.Start = ReadFloat(level, "Start", l.Start);
		}
	}
	s.Leaves = static_cast<LeafStyle>(std::clamp(ReadInt(o, "Leaves", static_cast<int>(s.Leaves)), 0, static_cast<int>(LeafStyle::Count) - 1));
	s.LeafSize = ReadFloat(o, "LeafSize", s.LeafSize);
	s.LeafDensity = ReadFloat(o, "LeafDensity", s.LeafDensity);
	s.LeafColor = ReadVector(o, "LeafColor", s.LeafColor);
	s.LeafColorVariation = ReadFloat(o, "LeafColorVariation", s.LeafColorVariation);
	s.Autumn = ReadFloat(o, "Autumn", s.Autumn);
	s.Translucency = ReadFloat(o, "Translucency", s.Translucency);
	s.Bark = static_cast<BarkStyle>(std::clamp(ReadInt(o, "Bark", static_cast<int>(s.Bark)), 0, static_cast<int>(BarkStyle::Count) - 1));
	s.BarkColor = ReadVector(o, "BarkColor", s.BarkColor);
	s.BarkTiling = ReadFloat(o, "BarkTiling", s.BarkTiling);
	s.Moss = ReadFloat(o, "Moss", s.Moss);
	s.TrunkBend = ReadFloat(o, "TrunkBend", s.TrunkBend);
	s.BranchSway = ReadFloat(o, "BranchSway", s.BranchSway);
	s.LeafFlutter = ReadFloat(o, "LeafFlutter", s.LeafFlutter);
	if (o.HasMember("LodDistances") && o["LodDistances"].IsArray() && o["LodDistances"].Size() == 4)
	{
		for (rapidjson::SizeType i = 0; i < 4; i++)
		{
			if (o["LodDistances"][i].IsNumber())
			{
				s.LodDistances[i] = o["LodDistances"][i].GetFloat();
			}
		}
	}
	auto readString = [&o](const char* name, std::string& value)
	{
		if (o.HasMember(name) && o[name].IsString())
		{
			value = o[name].GetString();
		}
	};
	readString("BarkAlbedoFile", s.BarkAlbedoFile);
	readString("BarkNormalFile", s.BarkNormalFile);
	readString("LeafAlbedoFile", s.LeafAlbedoFile);
	readString("LeafNormalFile", s.LeafNormalFile);
	readString("LeafOpacityFile", s.LeafOpacityFile);
	s.LeafAtlasCells = std::clamp(ReadInt(o, "LeafAtlasCells", s.LeafAtlasCells), 1, 4);
	if (o.HasMember("Impostor") && o["Impostor"].IsBool())
	{
		s.Impostor = o["Impostor"].GetBool();
	}
	s.TextureSize = std::clamp(ReadInt(o, "TextureSize", s.TextureSize), 256, 2048);
}

uint64_t HashSettings(const TreeSettings& s, bool texturesOnly)
{
	uint64_t hash = 1469598103934665603ull;
	auto add = [&hash](const void* data, size_t size)
	{
		const uint8_t* bytes = static_cast<const uint8_t*>(data);
		for (size_t i = 0; i < size; i++)
		{
			hash = (hash ^ bytes[i]) * 1099511628211ull;
		}
	};
	auto addFloat = [&add](float v) { add(&v, sizeof(v)); };
	auto addInt = [&add](int v) { add(&v, sizeof(v)); };
	auto addVector = [&addFloat](const Math::Vector3& v) { addFloat(v.x); addFloat(v.y); addFloat(v.z); };

	// What the textures depend on
	addInt(static_cast<int>(s.Leaves));
	addVector(s.LeafColor);
	addFloat(s.LeafColorVariation);
	addFloat(s.Autumn);
	addInt(static_cast<int>(s.Bark));
	addVector(s.BarkColor);
	addInt(s.TextureSize);
	addInt(static_cast<int>(s.Seed));
	for (const std::string* file : { &s.BarkAlbedoFile, &s.BarkNormalFile, &s.LeafAlbedoFile, &s.LeafNormalFile, &s.LeafOpacityFile })
	{
		add(file->data(), file->size());
		addInt(static_cast<int>(file->size()));
	}
	if (texturesOnly)
	{
		return hash;
	}
	addFloat(s.Height); addFloat(s.TrunkRadius); addFloat(s.TrunkTaper); addFloat(s.RootFlare); addFloat(s.TrunkWobble); addFloat(s.Lean);
	addInt(s.Stems); addFloat(s.StemSpread); addInt(static_cast<int>(s.Crown)); addFloat(s.CrownStart); addFloat(s.Upward); addInt(s.Levels);
	for (const BranchLevel& l : s.Branches)
	{
		addInt(l.Count); addFloat(l.Length); addFloat(l.Angle); addFloat(l.Radius); addFloat(l.Gravity); addFloat(l.Wobble); addFloat(l.Start);
	}
	addFloat(s.LeafSize); addFloat(s.LeafDensity); addFloat(s.Translucency);
	addFloat(s.BarkTiling); addFloat(s.Moss);
	addFloat(s.TrunkBend); addFloat(s.BranchSway); addFloat(s.LeafFlutter);
	for (float d : s.LodDistances)
	{
		addFloat(d);
	}
	addInt(s.Impostor ? 1 : 0);
	addInt(s.LeafTextureCells());
	return hash;
}

// ---- Geometry

int TreeGeometry::CountTriangles(int lod) const
{
	if (lod >= static_cast<int>(Lods.size()))
	{
		return Impostor ? static_cast<int>(Impostor->indices32.size() / 3) : 0;
	}
	int count = 0;
	if (Lods[lod].Bark)
	{
		count += static_cast<int>(Lods[lod].Bark->indices32.size() / 3);
	}
	if (Lods[lod].Leaves)
	{
		count += static_cast<int>(Lods[lod].Leaves->indices32.size() / 3);
	}
	return count;
}

void GenerateGeometry(const TreeSettings& settings, TreeGeometry& geometry)
{
	Skeleton skeleton;
	BuildSkeleton(settings, skeleton);

	geometry.Lods.clear();
	for (int lod = 0; lod < 3; lod++)
	{
		const LodDetail& detail = LodDetails[lod];
		TreeGeometry::Lod level;
		level.Bark = std::make_shared<Mesh>("Bark LOD" + std::to_string(lod));
		level.Leaves = std::make_shared<Mesh>("Leaves LOD" + std::to_string(lod));
		for (const Branch& branch : skeleton.Branches)
		{
			AddTube(*level.Bark, branch, skeleton, settings, detail, branch.Level == 0);
		}
		// Fewer, bigger cards: the kept share grows by the inverse square root, the covered area stays
		const float scale = 1.0f / std::sqrt(detail.CardShare);
		for (const Card& card : skeleton.Cards)
		{
			if (card.Key < detail.CardShare)
			{
				AddCard(*level.Leaves, card, lod == 0 ? 1.0f : scale, skeleton, settings.LeafTextureCells());
			}
		}
		// The LOD in the tangent's length (1 + lod): the shaders read it for the cross fade (LodFade), everything
		// else normalizes tangents
		for (const auto& mesh : { level.Bark, level.Leaves })
		{
			for (Mesh::Vertex& vertex : mesh->vertexes)
			{
				vertex.tangent = vertex.tangent * (1.0f + lod);
			}
		}
		geometry.Lods.push_back(level);
	}

	// Bounds of the full tree
	float radius = 0.1f, minY = 0.0f, maxY = 0.1f;
	for (const auto* mesh : { geometry.Lods[0].Bark.get(), geometry.Lods[0].Leaves.get() })
	{
		for (const Mesh::Vertex& v : mesh->vertexes)
		{
			radius = std::max(radius, std::sqrt(v.position.x * v.position.x + v.position.z * v.position.z));
			minY = std::min(minY, v.position.y);
			maxY = std::max(maxY, v.position.y);
		}
	}
	geometry.Radius = radius;
	geometry.MinY = minY;
	geometry.MaxY = maxY;

	// The impostor: one quad from the ground to the top, turned to the camera by its shader. Two unused vertices make
	// its bounding box as deep as it is wide, the quad turns into every direction
	geometry.Impostor = std::make_shared<Mesh>("Impostor");
	auto& v = geometry.Impostor->vertexes;
	auto corner = [&v](float x, float y, float z, float u, float uvV)
	{
		Mesh::Vertex vertex{};
		vertex.position = Math::Vector3(x, y, z);
		vertex.normal = Math::Vector3(0.0f, 0.0f, -1.0f);
		vertex.tangent = Math::Vector3(1.0f, 0.0f, 0.0f);
		vertex.uv = Math::Vector2(u, uvV);
		vertex.color = PackColor(1.0f, 0.0f, 0.0f, 0.0f);
		v.push_back(vertex);
	};
	const float bottom = std::max(minY, 0.0f);
	corner(-radius, bottom, 0.0f, 0.0f, 1.0f);
	corner(radius, bottom, 0.0f, 1.0f, 1.0f);
	corner(-radius, maxY, 0.0f, 0.0f, 0.0f);
	corner(radius, maxY, 0.0f, 1.0f, 0.0f);
	corner(0.0f, bottom, -radius, 0.5f, 1.0f);
	corner(0.0f, maxY, radius, 0.5f, 0.0f);
	geometry.Impostor->indices32 = { 0, 2, 1, 1, 2, 3 };
}
}
