#include "TreeGenerator.h"
#include "Mesh.h"
#include "Model.h"
#include "Texture.h"
#include "DefaultMaterial.h"
#include "Shader.h"
#include "ResourceManager.h"
#include "IOManager.h"
#include "iRender.h"
#include "Logger.h"
#include "src/External/stb_image.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <cstring>

// The tree generator's textures (bark, leaf atlas), the impostor bake, the vegetation shaders and the assets

namespace TreeGen
{
namespace
{
	constexpr float Pi = 3.14159265f;

	float Saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }
	float Smoothstep(float a, float b, float x)
	{
		const float t = Saturate((x - a) / (b - a));
		return t * t * (3.0f - 2.0f * t);
	}
	float Mix(float a, float b, float t) { return a + (b - a) * t; }
	uint8_t ToByte(float v) { return static_cast<uint8_t>(Saturate(v) * 255.0f + 0.5f); }

	struct Color
	{
		float r = 0.0f, g = 0.0f, b = 0.0f;
		Color() = default;
		Color(float r_, float g_, float b_) : r(r_), g(g_), b(b_) {}
		explicit Color(const Math::Vector3& v) : r(v.x), g(v.y), b(v.z) {}
		Color operator*(float s) const { return { r * s, g * s, b * s }; }
		Color operator*(const Color& o) const { return { r * o.r, g * o.g, b * o.b }; }
		Color operator+(const Color& o) const { return { r + o.r, g + o.g, b + o.b }; }
	};
	Color Mix(const Color& a, const Color& b, float t) { return { Mix(a.r, b.r, t), Mix(a.g, b.g, t), Mix(a.b, b.b, t) }; }

	// ---- Tileable noise: the lattice wraps every period cells, so the textures repeat without seams

	uint32_t HashInt(int x, int y, uint32_t seed)
	{
		uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + seed * 2246822519u;
		h = (h ^ (h >> 13)) * 1274126177u;
		return h ^ (h >> 16);
	}
	float Hash01(int x, int y, uint32_t seed) { return (HashInt(x, y, seed) & 0xFFFFFF) / 16777216.0f; }
	int Wrap(int v, int period) { return ((v % period) + period) % period; }

	float ValueNoise(float x, float y, int px, int py, uint32_t seed)
	{
		const float fx = std::floor(x), fy = std::floor(y);
		const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
		float tx = x - fx, ty = y - fy;
		tx = tx * tx * (3.0f - 2.0f * tx);
		ty = ty * ty * (3.0f - 2.0f * ty);
		const float a = Hash01(Wrap(x0, px), Wrap(y0, py), seed);
		const float b = Hash01(Wrap(x0 + 1, px), Wrap(y0, py), seed);
		const float c = Hash01(Wrap(x0, px), Wrap(y0 + 1, py), seed);
		const float d = Hash01(Wrap(x0 + 1, px), Wrap(y0 + 1, py), seed);
		return Mix(Mix(a, b, tx), Mix(c, d, tx), ty);
	}

	float Fbm(float x, float y, int px, int py, int octaves, uint32_t seed)
	{
		float sum = 0.0f, amplitude = 0.5f, total = 0.0f;
		for (int i = 0; i < octaves; i++)
		{
			sum += ValueNoise(x, y, px, py, seed + i * 101) * amplitude;
			total += amplitude;
			amplitude *= 0.5f;
			x *= 2.0f; y *= 2.0f; px *= 2; py *= 2;
		}
		return sum / total;
	}

	// Cellular noise: distance to the nearest and second nearest feature point, and the nearest one's cell
	struct Cells
	{
		float F1;
		float F2;
		uint32_t Id;
	};
	Cells Worley(float x, float y, int px, int py, uint32_t seed)
	{
		const int cx = static_cast<int>(std::floor(x)), cy = static_cast<int>(std::floor(y));
		Cells result{ 1e9f, 1e9f, 0 };
		for (int j = -1; j <= 1; j++)
		{
			for (int i = -1; i <= 1; i++)
			{
				const int gx = cx + i, gy = cy + j;
				const int wx = Wrap(gx, px), wy = Wrap(gy, py);
				const float fx = gx + 0.15f + 0.7f * Hash01(wx, wy, seed);
				const float fy = gy + 0.15f + 0.7f * Hash01(wx, wy, seed + 7);
				const float d = std::sqrt((fx - x) * (fx - x) + (fy - y) * (fy - y));
				if (d < result.F1)
				{
					result.F2 = result.F1;
					result.F1 = d;
					result.Id = HashInt(wx, wy, seed + 13);
				}
				else if (d < result.F2)
				{
					result.F2 = d;
				}
			}
		}
		return result;
	}

	// Height map (0..1, wraps) to a tangent space normal map, x = image right, y = image down. Alpha = cavity
	// occlusion from the height
	void HeightToNormal(const std::vector<float>& height, int size, float strength, Image& normal)
	{
		normal.Resize(size, size);
		for (int y = 0; y < size; y++)
		{
			for (int x = 0; x < size; x++)
			{
				const float left = height[y * size + Wrap(x - 1, size)];
				const float right = height[y * size + Wrap(x + 1, size)];
				const float top = height[Wrap(y - 1, size) * size + x];
				const float bottom = height[Wrap(y + 1, size) * size + x];
				float nx = -(right - left) * strength;
				float ny = -(bottom - top) * strength;
				const float length = std::sqrt(nx * nx + ny * ny + 1.0f);
				uint8_t* p = normal.At(x, y);
				p[0] = ToByte(nx / length * 0.5f + 0.5f);
				p[1] = ToByte(ny / length * 0.5f + 0.5f);
				p[2] = ToByte(1.0f / length * 0.5f + 0.5f);
				p[3] = ToByte(0.35f + 0.65f * Smoothstep(0.0f, 0.75f, height[y * size + x]));
			}
		}
	}

	// ---- Bark

	void GenerateBark(const TreeSettings& s, int size, Image& albedo, Image& normal)
	{
		albedo.Resize(size, size);
		std::vector<float> height(static_cast<size_t>(size) * size);
		const Color base(s.BarkColor);
		const uint32_t seed = s.Seed * 31 + static_cast<uint32_t>(s.Bark) * 977;
		float normalStrength = 3.0f;

		// Birch: dark horizontal lenticels and rough black patches, placed up front
		struct Mark { float x, y, length, thickness; };
		std::vector<Mark> marks;
		if (s.Bark == BarkStyle::Birch)
		{
			uint32_t h = seed;
			auto next = [&h]() { h = h * 1664525u + 1013904223u; return (h >> 8) / 16777216.0f; };
			for (int i = 0; i < 260; i++)
			{
				marks.push_back({ next(), next(), 0.02f + next() * next() * 0.18f, 0.0025f + next() * 0.004f });
			}
		}

		for (int y = 0; y < size; y++)
		{
			for (int x = 0; x < size; x++)
			{
				const float u = static_cast<float>(x) / size;
				const float v = static_cast<float>(y) / size;
				const float warp = Fbm(u * 4.0f, v * 4.0f, 4, 4, 3, seed + 5) - 0.5f;
				float h = 0.5f;
				Color c = base;
				switch (s.Bark)
				{
				case BarkStyle::Furrowed:
				{
					// Long vertical ridges that wander, split and merge, between deep furrows. Short breaks across the
					// ridges, fibres along them, lichen on top
					const float wander = Fbm(u * 3.0f, v * 2.0f, 3, 2, 3, seed + 11) - 0.5f;
					const float n = Fbm(u * 9.0f + wander * 2.2f, v * 1.0f, 9, 1, 4, seed);
					float ridge = 1.0f - std::fabs(n * 2.0f - 1.0f);
					ridge = Smoothstep(0.25f, 0.95f, ridge);
					const Cells breaks = Worley(u * 9.0f + wander * 2.2f, v * 5.0f, 9, 5, seed + 17);
					ridge *= 0.75f + 0.25f * Smoothstep(0.0f, 0.06f, breaks.F2 - breaks.F1);
					const float fibres = ValueNoise(u * 96.0f, v * 8.0f, 96, 8, seed + 3);
					const float detail = Fbm(u * 16.0f, v * 16.0f, 16, 16, 4, seed + 9);
					h = ridge * 0.72f + detail * 0.16f + fibres * 0.12f;
					const float tint = 0.88f + 0.24f * Hash01(static_cast<int>(breaks.Id & 0xFFFF), 0, seed);
					c = base * ((0.38f + 0.82f * h) * tint);
					const float lichen = Smoothstep(0.62f, 0.78f, Fbm(u * 6.0f, v * 6.0f, 6, 6, 4, seed + 21)) * ridge;
					c = Mix(c, Color(0.55f, 0.58f, 0.48f) * (0.8f + 0.4f * detail), lichen * 0.65f);
					normalStrength = 5.0f;
					break;
				}
				case BarkStyle::Plated:
				{
					// Flat plates split by cracks, each plate its own shade, flaking at the edges
					const Cells cells = Worley((u + warp * 0.08f) * 6.0f, (v + warp * 0.04f) * 3.0f, 6, 3, seed);
					const float edge = cells.F2 - cells.F1;
					const float crack = Smoothstep(0.02f, 0.14f, edge);
					const float plateShade = Hash01(static_cast<int>(cells.Id & 0xFFFF), 1, seed);
					const float flakes = Fbm(u * 24.0f, v * 24.0f, 24, 24, 3, seed + 4);
					h = crack * (0.65f + 0.2f * plateShade + 0.15f * flakes) * (1.0f - 0.25f * Smoothstep(0.14f, 0.35f, edge) * flakes);
					c = base * ((0.35f + 0.75f * h) * (0.8f + 0.4f * plateShade));
					// Fresh orange-brown where flakes came off
					c = Mix(c, base * Color(1.25f, 0.95f, 0.75f), Smoothstep(0.55f, 0.7f, flakes) * crack * 0.5f);
					normalStrength = 5.5f;
					break;
				}
				case BarkStyle::Birch:
				{
					const float detail = Fbm(u * 12.0f, v * 12.0f, 12, 12, 4, seed + 2);
					h = 0.75f + 0.1f * detail;
					c = base * (0.92f + 0.12f * detail);
					// Faint peeling, warmer
					c = Mix(c, base * Color(1.0f, 0.9f, 0.78f), Smoothstep(0.6f, 0.75f, Fbm(u * 5.0f, v * 3.0f, 5, 3, 3, seed + 8)) * 0.5f);
					for (const Mark& m : marks)
					{
						float dx = std::fabs(u - m.x);
						dx = std::min(dx, 1.0f - dx);
						float dy = std::fabs(v - m.y);
						dy = std::min(dy, 1.0f - dy);
						if (dx < m.length * 0.5f && dy < m.thickness * 2.0f)
						{
							const float along = 1.0f - Smoothstep(m.length * 0.3f, m.length * 0.5f, dx);
							const float across = 1.0f - Smoothstep(m.thickness * 0.5f, m.thickness * 1.6f, dy);
							const float k = along * across;
							c = Mix(c, Color(0.12f, 0.1f, 0.09f), k * 0.9f);
							h -= k * 0.4f;
						}
					}
					// Black rough patches
					const float patch = Smoothstep(0.66f, 0.74f, Fbm(u * 3.0f, (v + warp * 0.3f) * 5.0f, 3, 5, 4, seed + 30));
					c = Mix(c, Color(0.1f, 0.09f, 0.085f) * (0.8f + 0.6f * detail), patch);
					h = Mix(h, 0.3f + 0.5f * detail, patch);
					normalStrength = 2.5f;
					break;
				}
				default:
				{
					const float detail = Fbm(u * 10.0f, v * 10.0f, 10, 10, 5, seed + 2);
					const float rings = 0.5f + 0.5f * std::sin((v + warp * 0.02f) * 2.0f * Pi * 9.0f);
					h = 0.55f + 0.3f * detail + 0.08f * rings;
					c = base * (0.75f + 0.45f * detail);
					normalStrength = 2.0f;
					break;
				}
				}
				height[static_cast<size_t>(y) * size + x] = Saturate(h);
				uint8_t* p = albedo.At(x, y);
				p[0] = ToByte(c.r);
				p[1] = ToByte(c.g);
				p[2] = ToByte(c.b);
				p[3] = 255;
			}
		}
		HeightToNormal(height, size, normalStrength * size / 512.0f, normal);
	}

	// ---- Leaves

	struct LeafPainter
	{
		Image& Albedo;
		Image& Normal;
		std::vector<float> Depth; // Painter's order: later shapes cover earlier ones
		int CellX, CellY, CellSize;

		void Plot(int x, int y, float coverage, const Color& c, float nx, float ny, float translucency)
		{
			if (x < CellX || y < CellY || x >= CellX + CellSize || y >= CellY + CellSize || coverage <= 0.0f)
			{
				return;
			}
			uint8_t* a = Albedo.At(x, y);
			uint8_t* n = Normal.At(x, y);
			const float existing = a[3] / 255.0f;
			const float k = Saturate(coverage);
			// Over: the new shape's color where it covers, alpha adds up
			a[0] = ToByte(Mix(a[0] / 255.0f, c.r, k));
			a[1] = ToByte(Mix(a[1] / 255.0f, c.g, k));
			a[2] = ToByte(Mix(a[2] / 255.0f, c.b, k));
			a[3] = ToByte(existing + k * (1.0f - existing));
			const float length = std::sqrt(nx * nx + ny * ny + 1.0f);
			n[0] = ToByte(Mix(n[0] / 255.0f, nx / length * 0.5f + 0.5f, k));
			n[1] = ToByte(Mix(n[1] / 255.0f, ny / length * 0.5f + 0.5f, k));
			n[2] = ToByte(Mix(n[2] / 255.0f, 1.0f / length * 0.5f + 0.5f, k));
			n[3] = ToByte(Mix(n[3] / 255.0f, translucency, k));
		}

		// A tapered stem (twig, petiole, needle) from a to b, widths in pixels
		void Stem(float ax, float ay, float bx, float by, float widthA, float widthB, const Color& color, float translucency, bool rounded)
		{
			const float dx = bx - ax, dy = by - ay;
			const float length = std::max(std::sqrt(dx * dx + dy * dy), 0.001f);
			const float ux = dx / length, uy = dy / length;
			const float reach = std::max(widthA, widthB) + 2.0f;
			const int x0 = static_cast<int>(std::floor(std::min(ax, bx) - reach)), x1 = static_cast<int>(std::ceil(std::max(ax, bx) + reach));
			const int y0 = static_cast<int>(std::floor(std::min(ay, by) - reach)), y1 = static_cast<int>(std::ceil(std::max(ay, by) + reach));
			for (int y = y0; y <= y1; y++)
			{
				for (int x = x0; x <= x1; x++)
				{
					const float px = x + 0.5f - ax, py = y + 0.5f - ay;
					const float along = px * ux + py * uy;
					const float across = -px * uy + py * ux;
					const float t = along / length;
					if (t < -0.02f || t > 1.02f)
					{
						continue;
					}
					float half = Mix(widthA, widthB, Saturate(t)) * 0.5f;
					if (rounded && t > 0.85f)
					{
						half *= std::sqrt(Saturate((1.02f - t) / 0.17f));
					}
					const float coverage = Saturate(half - std::fabs(across) + 0.5f);
					if (coverage <= 0.0f)
					{
						continue;
					}
					// Round across: the normal tilts outwards from the middle line
					const float side = half > 0.0f ? across / std::max(half, 0.5f) : 0.0f;
					const float tilt = std::clamp(side, -1.0f, 1.0f) * 0.9f;
					const float shade = 0.85f + 0.15f * std::sqrt(Saturate(1.0f - side * side));
					Plot(x, y, coverage, color * shade, -uy * tilt, ux * tilt, translucency);
				}
			}
		}

		// A leaf from its base along (dx, dy) (unit, pixels), length and width in pixels
		void Leaf(float bx, float by, float dx, float dy, float length, float width, LeafStyle style, const Color& color, uint32_t seed)
		{
			const float reach = std::max(length, width) + 2.0f;
			const int x0 = static_cast<int>(std::floor(bx - reach)), x1 = static_cast<int>(std::ceil(bx + reach));
			const int y0 = static_cast<int>(std::floor(by - reach)), y1 = static_cast<int>(std::ceil(by + reach));
			const float veins = style == LeafStyle::Broadleaf ? 6.0f : style == LeafStyle::Round ? 8.0f : 5.0f;
			for (int y = y0; y <= y1; y++)
			{
				for (int x = x0; x <= x1; x++)
				{
					const float px = x + 0.5f - bx, py = y + 0.5f - by;
					const float s = (px * dx + py * dy) / length;		// 0 at the base, 1 at the tip
					const float w = (-px * dy + py * dx) / length;		// across, in lengths
					if (s < 0.0f || s > 1.0f)
					{
						continue;
					}
					float profile;
					switch (style)
					{
					case LeafStyle::Broadleaf:
						// Lobed, widest a bit past the middle
						profile = std::pow(std::sin(Pi * std::pow(s, 0.85f)), 0.8f) * (0.78f + 0.22f * std::cos(s * Pi * 9.0f + 0.6f));
						break;
					case LeafStyle::Round:
						// Ovate with a pointed tip and a fine serrated edge
						profile = std::pow(std::sin(Pi * std::pow(s, 0.7f)), 0.9f) * (1.0f - 0.07f * (std::fmod(s * 22.0f, 1.0f)));
						break;
					default:
						profile = std::sqrt(Saturate(1.0f - (2.0f * s - 1.0f) * (2.0f * s - 1.0f)));
						break;
					}
					const float half = profile * width * 0.5f / length;
					const float inside = (half - std::fabs(w)) * length; // pixels inside the edge
					const float coverage = Saturate(inside + 0.5f);
					if (coverage <= 0.0f)
					{
						continue;
					}
					const float across = half > 0.0f ? std::fabs(w) / half : 1.0f;
					// Midrib, side veins running towards the tip, darker edge, lighter towards the tip, mottling
					const float midrib = 1.0f - Smoothstep(0.004f, 0.012f, std::fabs(w));
					const float veinWave = 0.5f + 0.5f * std::cos(2.0f * Pi * (s - std::fabs(w) * 1.1f) * veins);
					const float vein = std::pow(veinWave, 14.0f) * (1.0f - Smoothstep(0.75f, 0.95f, across)) * (1.0f - midrib);
					const float mottle = ValueNoise((x + seed % 97) / 6.0f, (y + seed % 53) / 6.0f, 1 << 20, 1 << 20, seed);
					float brightness = (0.86f + 0.22f * s) * (0.9f + 0.18f * mottle) * (1.0f - 0.16f * Smoothstep(0.7f, 1.0f, across));
					brightness *= 1.0f + 0.22f * midrib + 0.1f * vein;
					Color c = color * brightness;
					c = Mix(c, color * Color(1.15f, 1.12f, 0.75f), midrib * 0.5f);
					// Folded up along the midrib: each half's normal leans towards the middle, veins are grooves
					const float fold = (w > 0.0f ? -1.0f : 1.0f) * 0.38f * (1.0f - 0.5f * across);
					const float groove = vein * 0.25f * (std::sin(2.0f * Pi * (s - std::fabs(w) * 1.1f) * veins) > 0.0f ? 1.0f : -1.0f);
					const float acrossX = -dy, acrossY = dx; // Image direction of +w
					const float nx = acrossX * fold + dx * groove;
					const float ny = acrossY * fold + dy * groove;
					Plot(x, y, coverage, c, nx, ny, 1.0f - 0.45f * Saturate(midrib + vein));
				}
			}
		}
	};

	Color LeafColorFor(const TreeSettings& s, uint32_t& rng)
	{
		auto next = [&rng]() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0f; };
		const float variation = s.LeafColorVariation;
		Color c(s.LeafColor);
		c = c * (1.0f + (next() - 0.5f) * variation);
		c = Mix(c, c * Color(1.12f, 1.06f, 0.72f), next() * variation);
		if (next() < s.Autumn)
		{
			static const Color autumn[3] = { Color(0.78f, 0.38f, 0.08f), Color(0.82f, 0.62f, 0.14f), Color(0.62f, 0.14f, 0.07f) };
			const Color target = autumn[static_cast<int>(next() * 2.99f)];
			c = Mix(c, target * (0.85f + 0.3f * next()), Saturate(0.55f + next() * 0.6f));
		}
		return c;
	}

	void GenerateLeaves(const TreeSettings& s, int size, Image& albedo, Image& normal)
	{
		albedo.Resize(size, size);
		normal.Resize(size, size);
		const int cell = size / 2;
		const Color twigColor = Color(s.BarkColor) * Color(0.7f, 0.62f, 0.55f);
		for (int variant = 0; variant < 4; variant++)
		{
			uint32_t rng = s.Seed * 7919u + variant * 104729u + static_cast<uint32_t>(s.Leaves) * 31u;
			auto next = [&rng]() { rng = rng * 1664525u + 1013904223u; return (rng >> 8) / 16777216.0f; };
			LeafPainter painter{ albedo, normal, {}, (variant % 2) * cell, (variant / 2) * cell, cell };
			const float c = static_cast<float>(cell);
			const float ox = static_cast<float>(painter.CellX), oy = static_cast<float>(painter.CellY);

			// The twig, from the bottom middle (where the card meets the branch) up, slightly curved
			const float bend = (next() - 0.5f) * 0.16f * c;
			const int points = 8;
			float tx[points + 1], ty[points + 1];
			for (int i = 0; i <= points; i++)
			{
				const float t = static_cast<float>(i) / points;
				tx[i] = ox + c * 0.5f + bend * std::sin(t * Pi * 0.8f);
				ty[i] = oy + c * (0.99f - t * 0.9f);
			}
			auto twigAt = [&](float t, float& x, float& y, float& dx, float& dy)
			{
				const float f = Saturate(t) * points;
				const int i = std::min(static_cast<int>(f), points - 1);
				const float k = f - i;
				x = Mix(tx[i], tx[i + 1], k);
				y = Mix(ty[i], ty[i + 1], k);
				dx = tx[i + 1] - tx[i];
				dy = ty[i + 1] - ty[i];
				const float l = std::max(std::sqrt(dx * dx + dy * dy), 0.001f);
				dx /= l;
				dy /= l;
			};

			if (s.Leaves == LeafStyle::Needles)
			{
				// Needle spray: a twig with needles to both sides angled forward, a few lying over it, lighter new growth
				for (int i = 0; i < points; i++)
				{
					const float w0 = Mix(0.03f, 0.012f, static_cast<float>(i) / points) * c;
					const float w1 = Mix(0.03f, 0.012f, static_cast<float>(i + 1) / points) * c;
					painter.Stem(tx[i], ty[i], tx[i + 1], ty[i + 1], w0, w1, twigColor, 0.0f, false);
				}
				const int needles = 180;
				for (int i = 0; i < needles; i++)
				{
					const float t = 0.02f + 0.96f * (i + next()) / needles;
					float x, y, dx, dy;
					twigAt(t, x, y, dx, dy);
					const float side = (i % 2 == 0) ? 1.0f : -1.0f;
					const bool over = next() < 0.15f;
					const float angle = (over ? 0.15f + next() * 0.3f : 0.75f + next() * 0.45f) * side;
					const float ca = std::cos(angle), sa = std::sin(angle);
					const float nx = dx * ca - dy * sa, ny = dx * sa + dy * ca;
					const float length = c * (0.15f + 0.06f * next()) * (1.0f - 0.35f * t);
					const float width = std::max(c * 0.011f, 1.6f);
					uint32_t colorRng = rng;
					Color color = LeafColorFor(s, colorRng);
					next();
					color = Mix(color, color * Color(1.45f, 1.5f, 1.05f), Smoothstep(0.75f, 1.0f, t) * 0.8f);
					painter.Stem(x, y, x + nx * length, y + ny * length, width, width * 0.7f, color * (0.85f + 0.3f * next()), 0.55f, true);
				}
				continue;
			}

			// Leaf clusters: alternating leaves on short stalks and one at the tip, the twig drawn first
			for (int i = 0; i < points; i++)
			{
				const float w0 = Mix(0.022f, 0.008f, static_cast<float>(i) / points) * c;
				const float w1 = Mix(0.022f, 0.008f, static_cast<float>(i + 1) / points) * c;
				painter.Stem(tx[i], ty[i], tx[i + 1], ty[i + 1], w0, w1, twigColor, 0.0f, false);
			}
			int count;
			float leafLength, widthRatio;
			switch (s.Leaves)
			{
			case LeafStyle::Broadleaf: count = 6; leafLength = 0.34f; widthRatio = 0.58f; break;
			case LeafStyle::Round: count = 9; leafLength = 0.24f; widthRatio = 0.66f; break;
			default: count = 15; leafLength = 0.16f; widthRatio = 0.5f; break;
			}
			for (int i = 0; i <= count; i++)
			{
				const bool tip = i == count;
				const float t = tip ? 0.97f : 0.22f + 0.72f * (i + next() * 0.5f) / count;
				float x, y, dx, dy;
				twigAt(t, x, y, dx, dy);
				float angle = tip ? (next() - 0.5f) * 0.3f : ((i % 2 == 0) ? 1.0f : -1.0f) * (0.55f + next() * 0.5f);
				const float ca = std::cos(angle), sa = std::sin(angle);
				const float lx = dx * ca - dy * sa, ly = dx * sa + dy * ca;
				const float length = c * leafLength * (0.8f + 0.35f * next()) * (tip ? 1.05f : 1.0f - 0.25f * t);
				const float petiole = length * 0.12f;
				painter.Stem(x, y, x + lx * petiole, y + ly * petiole, c * 0.008f, c * 0.006f, twigColor * 1.2f, 0.2f, false);
				const Color color = LeafColorFor(s, rng);
				painter.Leaf(x + lx * petiole * 0.9f, y + ly * petiole * 0.9f, lx, ly, length, length * widthRatio * (0.85f + 0.3f * next()),
					s.Leaves, color, rng);
			}
		}
	}

	// Spreads the colors of covered pixels into the empty ones around them (alpha stays 0), so mip maps and filtering
	// don't pull a dark fringe into the edges of the cut out
	void Dilate(Image& image, const Image& coverage, int passes, const uint8_t* emptyColor)
	{
		const int w = image.Width, h = image.Height;
		std::vector<uint8_t> filled(static_cast<size_t>(w) * h);
		for (int i = 0; i < w * h; i++)
		{
			filled[i] = coverage.Pixels[static_cast<size_t>(i) * 4 + 3] > 0 ? 1 : 0;
		}
		std::vector<uint8_t> next = filled;
		for (int pass = 0; pass < passes; pass++)
		{
			bool changed = false;
			for (int y = 0; y < h; y++)
			{
				for (int x = 0; x < w; x++)
				{
					if (filled[static_cast<size_t>(y) * w + x])
					{
						continue;
					}
					int sum[3] = {}, count = 0;
					static const int offsets[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
					for (const auto& o : offsets)
					{
						const int nx = x + o[0], ny = y + o[1];
						if (nx < 0 || ny < 0 || nx >= w || ny >= h || !filled[static_cast<size_t>(ny) * w + nx])
						{
							continue;
						}
						const uint8_t* p = image.At(nx, ny);
						sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2];
						count++;
					}
					if (count > 0)
					{
						uint8_t* p = image.At(x, y);
						p[0] = static_cast<uint8_t>(sum[0] / count);
						p[1] = static_cast<uint8_t>(sum[1] / count);
						p[2] = static_cast<uint8_t>(sum[2] / count);
						next[static_cast<size_t>(y) * w + x] = 1;
						changed = true;
					}
				}
			}
			filled = next;
			if (!changed)
			{
				break;
			}
		}
		for (int i = 0; i < w * h; i++)
		{
			if (!filled[i])
			{
				uint8_t* p = &image.Pixels[static_cast<size_t>(i) * 4];
				p[0] = emptyColor[0]; p[1] = emptyColor[1]; p[2] = emptyColor[2];
			}
		}
	}

	// ---- CPU rasterizer for the impostor

	struct Sampled
	{
		float r, g, b, a;
	};
	Sampled SampleWrap(const Image& image, float u, float v)
	{
		const float x = u * image.Width - 0.5f, y = v * image.Height - 0.5f;
		const float fx = std::floor(x), fy = std::floor(y);
		const float tx = x - fx, ty = y - fy;
		const int x0 = Wrap(static_cast<int>(fx), image.Width), y0 = Wrap(static_cast<int>(fy), image.Height);
		const int x1 = Wrap(x0 + 1, image.Width), y1 = Wrap(y0 + 1, image.Height);
		const uint8_t* a = image.At(x0, y0);
		const uint8_t* b = image.At(x1, y0);
		const uint8_t* c = image.At(x0, y1);
		const uint8_t* d = image.At(x1, y1);
		Sampled out;
		float* channels[4] = { &out.r, &out.g, &out.b, &out.a };
		for (int i = 0; i < 4; i++)
		{
			*channels[i] = Mix(Mix(a[i], b[i], tx), Mix(c[i], d[i], tx), ty) / 255.0f;
		}
		return out;
	}

	struct Fragment
	{
		float Depth = -1e9f;
		float R = 0, G = 0, B = 0;
		float Nx = 0, Ny = 0, Nz = 1;
		bool Leaf = false;
		bool Covered = false;
	};

	struct Vec
	{
		float x, y, z;
	};
	Vec ToVec(const Math::Vector3& v) { return { v.x, v.y, v.z }; }
	Vec Add(const Vec& a, const Vec& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
	Vec Scale(const Vec& a, float s) { return { a.x * s, a.y * s, a.z * s }; }
	float DotV(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	Vec CrossV(const Vec& a, const Vec& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
	Vec NormalizeV(const Vec& v)
	{
		const float l = std::sqrt(DotV(v, v));
		return l > 1e-6f ? Scale(v, 1.0f / l) : Vec{ 0.0f, 1.0f, 0.0f };
	}

	void RasterMesh(const Mesh& mesh, const Image& albedo, const Image& normalMap, bool leaves, const Vec& right, const Vec& toCamera,
		float radius, float bottom, float top, int width, int height, std::vector<Fragment>& target)
	{
		const size_t count = mesh.indices32.size();
		for (size_t i = 0; i + 2 < count; i += 3)
		{
			const Mesh::Vertex* v[3] = { &mesh.vertexes[mesh.indices32[i]], &mesh.vertexes[mesh.indices32[i + 1]], &mesh.vertexes[mesh.indices32[i + 2]] };
			float sx[3], sy[3], sz[3];
			for (int k = 0; k < 3; k++)
			{
				const Vec p = ToVec(v[k]->position);
				sx[k] = (DotV(p, right) + radius) / (2.0f * radius) * width;
				sy[k] = (top - p.y) / (top - bottom) * height;
				sz[k] = DotV(p, toCamera);
			}
			const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
			if (std::fabs(area) < 1e-8f)
			{
				continue;
			}
			const int x0 = std::max(static_cast<int>(std::floor(std::min({ sx[0], sx[1], sx[2] }))), 0);
			const int x1 = std::min(static_cast<int>(std::ceil(std::max({ sx[0], sx[1], sx[2] }))), width - 1);
			const int y0 = std::max(static_cast<int>(std::floor(std::min({ sy[0], sy[1], sy[2] }))), 0);
			const int y1 = std::min(static_cast<int>(std::ceil(std::max({ sy[0], sy[1], sy[2] }))), height - 1);
			for (int y = y0; y <= y1; y++)
			{
				for (int x = x0; x <= x1; x++)
				{
					const float px = x + 0.5f, py = y + 0.5f;
					const float w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
					const float w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
					const float w2 = 1.0f - w0 - w1;
					if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
					{
						continue;
					}
					const float depth = sz[0] * w0 + sz[1] * w1 + sz[2] * w2;
					Fragment& f = target[static_cast<size_t>(y) * width + x];
					if (depth <= f.Depth)
					{
						continue;
					}
					const float u = v[0]->uv.x * w0 + v[1]->uv.x * w1 + v[2]->uv.x * w2;
					const float tv = v[0]->uv.y * w0 + v[1]->uv.y * w1 + v[2]->uv.y * w2;
					const Sampled color = SampleWrap(albedo, u, tv);
					if (leaves && color.a < 0.5f)
					{
						continue;
					}
					// The shaders' normal: the map in the vertex frame (binormal = cross(normal, tangent)), leaves keep
					// half of the bent normal
					const Vec n = NormalizeV(Add(Add(Scale(ToVec(v[0]->normal), w0), Scale(ToVec(v[1]->normal), w1)), Scale(ToVec(v[2]->normal), w2)));
					Vec t = Add(Add(Scale(ToVec(v[0]->tangent), w0), Scale(ToVec(v[1]->tangent), w1)), Scale(ToVec(v[2]->tangent), w2));
					t = NormalizeV(Add(t, Scale(n, -DotV(t, n))));
					const Vec b = CrossV(n, t);
					const Sampled map = SampleWrap(normalMap, u, tv);
					const Vec mapped = NormalizeV(Add(Add(Scale(t, map.r * 2.0f - 1.0f), Scale(b, map.g * 2.0f - 1.0f)), Scale(n, map.b * 2.0f - 1.0f)));
					const Vec world = leaves ? NormalizeV(Add(Scale(n, 0.55f), Scale(mapped, 0.45f))) : mapped;
					auto channel = [&](int shift) { return ((v[0]->color >> shift) & 0xFF) * w0 + ((v[1]->color >> shift) & 0xFF) * w1 + ((v[2]->color >> shift) & 0xFF) * w2; };
					const float ao = channel(0) / 255.0f * (leaves ? 1.0f : Mix(1.0f, map.a, 0.8f));
					f.Depth = depth;
					f.R = color.r * ao;
					f.G = color.g * ao;
					f.B = color.b * ao;
					f.Nx = DotV(world, right);
					f.Ny = world.y;
					f.Nz = DotV(world, toCamera);
					f.Leaf = leaves;
					f.Covered = true;
				}
			}
		}
	}

	// ---- Shaders written into the project

	const char* BarkShaderSource()
	{
		return R"HLSL(// Spectral vegetation shader 6: tree bark. Written by the engine, Docs/Vegetation.md. Change this first line to keep your edits
#include "Spectral.hlsli"

Texture2D BarkAlbedo;
Texture2D BarkNormal; // alpha = cavity occlusion

cbuffer Material : register(b2)
{
    float TreeHeight = 10.0;    // Meters at scale 1, the trunk bends from the ground up to here
    float TrunkBend = 0.2;      // Meters the top leans at wind strength 1
    float BranchSway = 0.1;     // Meters branch tips swing
    float LeafFlutter = 0.03;
    float MossAmount = 0.2;
    float3 MossColor = float3(0.3, 0.38, 0.14);
    float WeatherExposure = 1.0; // 0 = no rain or snow reaches it
    float4 LodDistances = float4(0.0, 0.0, 0.0, 0.0); // Where LOD 0..3 end, w = LOD count (set by the generator)
};

// Cross fade between the tree's LODs instead of a pop: near the distance where one LOD hands over to the next both
// are drawn, each as a screen door pattern, and the patterns complement each other. lod = this mesh's LOD (0..3).
// LodDistances = where LOD 0..3 end (meters at scale 1, as the model's LOD distances), x = 0 turns it off.
// The last LOD has no fade out, the CPU ends it at the draw distance
void LodFade(PSInput input, float lod, int lodCount)
{
    if (LodDistances.x <= 0.0)
        return;
    const float fade = 0.12; // Share of a switch distance the fade reaches to either side (Model::LodFade)
    const float scale = max(max(input.objectScale.x, input.objectScale.y), input.objectScale.z);
    // The main camera's distance, also in shadow maps (a point light's map would fade by the light's distance)
    const float d = distance(ViewerPosition.xyz, input.objectOrigin) / (max(scale, 0.01) * max(WeatherParams.w, 0.01));
    const float noise = frac(52.9829189 * frac(dot(floor(input.position.xy), float2(0.06711056, 0.00583715))));
    const int i = (int)round(lod);
    if (i > 0)
    {
        const float start = LodDistances[i - 1];
        if (noise >= saturate((d - start * (1.0 - fade)) / (2.0 * fade * start)))
            discard;
    }
    if (i < lodCount - 1)
    {
        const float end = LodDistances[i];
        if (noise < saturate((d - end * (1.0 - fade)) / (2.0 * fade * end)))
            discard;
    }
}

PSInput VSMain(VSInput input)
{
    PSInput output = DefaultVertex(input);
    const float scale = output.objectScale.y;
    // Vertex color: r = occlusion, g = branch sway, b = leaf flutter, a = phase. The trunk bends by height
    const float4 weights = float4(pow(saturate(input.position.y / max(TreeHeight, 0.1)), 1.5), input.color.g, input.color.b, input.color.a);
    output.worldPos += VegetationWind(output.worldPos, output.normal, output.objectOrigin, weights, TreeHeight * scale, TrunkBend * scale, BranchSway * scale, LeafFlutter * scale);
    output.position = WorldToClip(output.worldPos);
    // The generator stores the LOD in the tangent's length (1 = LOD 0), for LodFade
    output.objectNormal = float3(length(input.tangent) - 1.0, 0.0, 0.0);
    return output;
}

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    LodFade(input, input.objectNormal.x, (int)LodDistances.w);
#ifdef SPECTRAL_SHADOW
    return (SurfaceOutput)0; // Shadow maps only need the shape
#endif
    const float2 uv = input.texcoord;
    const float4 normalSample = BarkNormal.Sample(DefaultSampler, uv);
    Surface s = DefaultSurface(input);
    s.Normal = TangentToWorld(input, UnpackNormal(normalSample));
    s.Albedo = BarkAlbedo.Sample(DefaultSampler, uv).rgb * MaterialColor.rgb;
    s.Roughness = MaterialRoughness;
    s.AO = input.color.r * lerp(1.0, normalSample.a, 0.8);
    // Moss on the side facing up, patchy, deeper in the cracks
    const float patches = ValueNoise(input.worldPos * 2.7) - 0.5;
    const float moss = saturate((s.Normal.y + 0.3 + patches * 0.9) * 1.8 + (1.0 - normalSample.a) * 0.3) * saturate(MossAmount * 1.6);
    s.Albedo = lerp(s.Albedo, MossColor * (0.75 + 0.5 * ValueNoise(input.worldPos * 19.0)), moss);
    s.Roughness = lerp(s.Roughness, 0.95, moss);
    ApplyWeather(s, input.worldPos, WeatherExposure);
    return WriteSurface(input, s);
}
)HLSL";
	}

	const char* LeavesShaderSource()
	{
		return R"HLSL(// Spectral vegetation shader 6: leaves and needles. Written by the engine, Docs/Vegetation.md. Change this first line to keep your edits
#include "Spectral.hlsli"

Texture2D LeafAlbedo; // alpha = the cut out
Texture2D LeafNormal; // alpha = how much light passes through

cbuffer Material : register(b2)
{
    float TreeHeight = 10.0;
    float TrunkBend = 0.2;
    float BranchSway = 0.1;
    float LeafFlutter = 0.03;
    float Translucency = 0.65;   // Sunlight through the leaves from behind
    float ColorVariation = 0.25; // Each branch a bit lighter, darker or yellower
    float AlphaCutoff = 0.5;
    float WeatherExposure = 1.0;
    float4 LodDistances = float4(0.0, 0.0, 0.0, 0.0);
};

// Cross fade between the tree's LODs instead of a pop: near the distance where one LOD hands over to the next both
// are drawn, each as a screen door pattern, and the patterns complement each other. lod = this mesh's LOD (0..3).
// LodDistances = where LOD 0..3 end (meters at scale 1, as the model's LOD distances), x = 0 turns it off.
// The last LOD has no fade out, the CPU ends it at the draw distance
void LodFade(PSInput input, float lod, int lodCount)
{
    if (LodDistances.x <= 0.0)
        return;
    const float fade = 0.12; // Share of a switch distance the fade reaches to either side (Model::LodFade)
    const float scale = max(max(input.objectScale.x, input.objectScale.y), input.objectScale.z);
    // The main camera's distance, also in shadow maps (a point light's map would fade by the light's distance)
    const float d = distance(ViewerPosition.xyz, input.objectOrigin) / (max(scale, 0.01) * max(WeatherParams.w, 0.01));
    const float noise = frac(52.9829189 * frac(dot(floor(input.position.xy), float2(0.06711056, 0.00583715))));
    const int i = (int)round(lod);
    if (i > 0)
    {
        const float start = LodDistances[i - 1];
        if (noise >= saturate((d - start * (1.0 - fade)) / (2.0 * fade * start)))
            discard;
    }
    if (i < lodCount - 1)
    {
        const float end = LodDistances[i];
        if (noise < saturate((d - end * (1.0 - fade)) / (2.0 * fade * end)))
            discard;
    }
}

PSInput VSMain(VSInput input)
{
    PSInput output = DefaultVertex(input);
    const float scale = output.objectScale.y;
    const float4 weights = float4(pow(saturate(input.position.y / max(TreeHeight, 0.1)), 1.5), input.color.g, input.color.b, input.color.a);
    output.worldPos += VegetationWind(output.worldPos, output.normal, output.objectOrigin, weights, TreeHeight * scale, TrunkBend * scale, BranchSway * scale, LeafFlutter * scale);
    output.position = WorldToClip(output.worldPos);
    // The generator stores the LOD in the tangent's length (1 = LOD 0), for LodFade
    output.objectNormal = float3(length(input.tangent) - 1.0, 0.0, 0.0);
    return output;
}

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    LodFade(input, input.objectNormal.x, (int)LodDistances.w);
    const float2 uv = input.texcoord;
    const float4 albedo = LeafAlbedo.Sample(DefaultSampler, uv);
    // Mip maps average the cut out away in the distance: alpha grows with the mip level and gets a crisp edge
    const float mip = LeafAlbedo.CalculateLevelOfDetail(DefaultSampler, uv);
    float alpha = albedo.a * (1.0 + max(mip, 0.0) * 0.2);
    alpha = (alpha - AlphaCutoff) / max(fwidth(alpha), 0.0001) + 0.5;
    clip(alpha - 0.5);
#ifdef SPECTRAL_SHADOW
    return (SurfaceOutput)0; // Shadow maps only need the cut out
#endif

    const float4 normalSample = LeafNormal.Sample(DefaultSampler, uv);
    Surface s = DefaultSurface(input);
    const float branch = input.color.a;
    float3 color = albedo.rgb * MaterialColor.rgb;
    color *= lerp(1.0, 0.8 + Hash11(branch * 91.7 + 0.13) * 0.4, ColorVariation);
    color = lerp(color, color * float3(1.12, 1.05, 0.7), saturate(Hash11(branch * 37.1 + 0.7) - 0.55) * ColorVariation * 2.0);
    s.Albedo = color;
    // The bent vertex normal (rounded crown) with the leaf's own detail on top
    s.Normal = normalize(lerp(normalize(input.normal), TangentToWorld(input, UnpackNormal(normalSample)), 0.45));
    s.Roughness = MaterialRoughness;
    s.AO = input.color.r;
    s.Alpha = 1.0;
    // Leaves hold less snow than the ground (it slides off and the crown above shelters the inside)
    ApplyWeather(s, input.worldPos, WeatherExposure * lerp(0.35, 0.75, input.color.r));
    return WriteFoliageSurface(input, s, Translucency * normalSample.a);
}
)HLSL";
	}

	const char* ImpostorShaderSource()
	{
		return R"HLSL(// Spectral vegetation shader 6: tree impostor. Written by the engine, Docs/Vegetation.md. Change this first line to keep your edits
#include "Spectral.hlsli"

// The tree photographed from Frames sides, side by side. Normals are in each photo's own space
Texture2D ImpostorAlbedo;
Texture2D ImpostorNormal; // alpha = leaves (foliage lighting)

cbuffer Material : register(b2)
{
    float TreeHeight = 10.0;
    float TrunkBend = 0.2;
    float Frames = 8.0;
    float Translucency = 0.65;
    float AlphaCutoff = 0.5;
    float WeatherExposure = 1.0;
    float4 LodDistances = float4(0.0, 0.0, 0.0, 0.0);
};

// Cross fade between the tree's LODs instead of a pop: near the distance where one LOD hands over to the next both
// are drawn, each as a screen door pattern, and the patterns complement each other. lod = this mesh's LOD (0..3).
// LodDistances = where LOD 0..3 end (meters at scale 1, as the model's LOD distances), x = 0 turns it off.
// The last LOD has no fade out, the CPU ends it at the draw distance
void LodFade(PSInput input, float lod, int lodCount)
{
    if (LodDistances.x <= 0.0)
        return;
    const float fade = 0.12; // Share of a switch distance the fade reaches to either side (Model::LodFade)
    const float scale = max(max(input.objectScale.x, input.objectScale.y), input.objectScale.z);
    // The main camera's distance, also in shadow maps (a point light's map would fade by the light's distance)
    const float d = distance(ViewerPosition.xyz, input.objectOrigin) / (max(scale, 0.01) * max(WeatherParams.w, 0.01));
    const float noise = frac(52.9829189 * frac(dot(floor(input.position.xy), float2(0.06711056, 0.00583715))));
    const int i = (int)round(lod);
    if (i > 0)
    {
        const float start = LodDistances[i - 1];
        if (noise >= saturate((d - start * (1.0 - fade)) / (2.0 * fade * start)))
            discard;
    }
    if (i < lodCount - 1)
    {
        const float end = LodDistances[i];
        if (noise < saturate((d - end * (1.0 - fade)) / (2.0 * fade * end)))
            discard;
    }
}

PSInput VSMain(VSInput input)
{
    // A quad turned to the camera around y (the mesh is x = -radius..radius, y = ground..top)
    PSInput output = BillboardVertex(input, input.position.xy, true);
    const float3 origin = input.transform[3].xyz;
    const float3 xAxis = normalize(input.transform[0].xyz);
    const float3 zAxis = normalize(input.transform[2].xyz);
    // The side the tree is seen from, in its own space: from the camera, or (shadow maps of the sun, CameraPosition.w
    // = 0) from the light's direction
    const float3 right = normalize(float3(ViewProjection._11, ViewProjection._21, ViewProjection._31));
    const float3 up = normalize(float3(ViewProjection._12, ViewProjection._22, ViewProjection._32));
    float3 toViewer = CameraPosition.w > 0.5 ? CameraPosition.xyz - origin : -cross(right, up);
    toViewer.y = 0.0;
    toViewer = normalize(toViewer + float3(1e-5, 0.0, 0.0));
    output.objectNormal = float3(frac(atan2(dot(toViewer, zAxis), dot(toViewer, xAxis)) / TAU + 1.0), 0.0, 0.0);
    output.tangent = xAxis;
    output.binormal = zAxis;
    // The whole tree leans in the wind like the real one's trunk
    const float scale = output.objectScale.y;
    const float weight = pow(saturate(input.position.y / max(TreeHeight, 0.1)), 1.5);
    output.worldPos += VegetationWind(output.worldPos, float3(0.0, 0.0, 0.0), origin, float4(weight, 0.0, 0.0, 0.0), TreeHeight * scale, TrunkBend * scale, 0.0, 0.0);
    output.position = WorldToClip(output.worldPos);
    output.texcoord = input.textureUV;
    return output;
}

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    // The impostor is the last LOD
    LodFade(input, LodDistances.w - 1.0, (int)LodDistances.w);
    const float frames = max(Frames, 1.0);
    const float f = input.objectNormal.x * frames;
    const float t = frac(f);
    const float frame0 = fmod(floor(f), frames);
    const float frame1 = fmod(frame0 + 1.0, frames);
    // Texture derivatives from the quad's own coordinates: they are the same for both frames, so the mip level
    // doesn't jump where the frame changes
    const float2 quadUV = float2(clamp(input.texcoord.x, 0.01, 0.99), input.texcoord.y);
    const float2 dx = ddx(quadUV) * float2(1.0 / frames, 1.0);
    const float2 dy = ddy(quadUV) * float2(1.0 / frames, 1.0);
    const float2 uv0 = float2((frame0 + quadUV.x) / frames, quadUV.y);
    const float2 uv1 = float2((frame1 + quadUV.x) / frames, quadUV.y);

    // The two photographed sides nearest to the view, blended by how close the view is to each
    const float4 albedo0 = ImpostorAlbedo.SampleGrad(DefaultSampler, uv0, dx, dy);
    const float4 albedo1 = ImpostorAlbedo.SampleGrad(DefaultSampler, uv1, dx, dy);
    const float4 albedo = lerp(albedo0, albedo1, t);
    // Mip maps average the cut out away in the distance: alpha grows with the mip level
    float2 size;
    ImpostorAlbedo.GetDimensions(size.x, size.y);
    const float2 texels = max(abs(dx), abs(dy)) * size;
    const float mip = log2(max(max(texels.x, texels.y), 1.0));
    const float alpha = albedo.a * (1.0 + mip * 0.15);
    clip(alpha - AlphaCutoff);
#ifdef SPECTRAL_SHADOW
    return (SurfaceOutput)0; // Shadow maps only need the cut out
#endif

    const float3 xAxis = normalize(input.tangent);
    const float3 zAxis = normalize(input.binormal);
    // Each frame's normal is in that frame's own space (x right, y up, z towards the camera)
    float3 normal = 0.0;
    float leaves = 0.0;
    [unroll]
    for (int i = 0; i < 2; i++)
    {
        const float frame = i == 0 ? frame0 : frame1;
        const float4 n = ImpostorNormal.SampleGrad(DefaultSampler, i == 0 ? uv0 : uv1, dx, dy);
        const float3 local = n.xyz * 2.0 - 1.0;
        const float angle = frame / frames * TAU;
        const float3 toFrame = cos(angle) * xAxis + sin(angle) * zAxis;
        const float3 frameRight = -sin(angle) * xAxis + cos(angle) * zAxis;
        const float weight = (i == 0 ? 1.0 - t : t) * (i == 0 ? albedo0.a : albedo1.a);
        normal += (local.x * frameRight + local.y * float3(0.0, 1.0, 0.0) + local.z * toFrame) * weight;
        leaves += n.a * weight;
    }
    leaves /= max((1.0 - t) * albedo0.a + t * albedo1.a, 0.001);
    const float4 n = float4(0.0, 0.0, 0.0, leaves);
    Surface s = DefaultSurface(input);
    s.Normal = normalize(normal + float3(0.0, 1e-4, 0.0));
    // Each frame's color counts where that frame is covered
    const float w0 = (1.0 - t) * albedo0.a;
    const float w1 = t * albedo1.a;
    s.Albedo = (albedo0.rgb * w0 + albedo1.rgb * w1) / max(w0 + w1, 0.001) * MaterialColor.rgb;
    s.Roughness = MaterialRoughness;
    s.AO = 1.0;
    s.Alpha = 1.0;
    ApplyWeather(s, input.worldPos, WeatherExposure * (n.a > 0.5 ? 0.6 : 1.0));
    if (n.a > 0.5)
        return WriteFoliageSurface(input, s, Translucency);
    return WriteSurface(input, s);
}
)HLSL";
	}

	const char* BarkShaderFile = "SpectralTreeBark.hlsl";
	const char* LeavesShaderFile = "SpectralTreeLeaves.hlsl";
	const char* ImpostorShaderFile = "SpectralTreeImpostor.hlsl";

	std::string FirstLine(const std::string& text)
	{
		const size_t end = text.find_first_of("\r\n");
		return end == std::string::npos ? text : text.substr(0, end);
	}

	std::shared_ptr<Texture> MakeTexture(const Image& image, const std::string& name)
	{
		if (image.Width <= 0 || image.Pixels.empty())
		{
			return nullptr;
		}
		auto texture = std::make_shared<Texture>();
		texture->LoadTexture(const_cast<unsigned char*>(image.Pixels.data()), Math::Vector2i(image.Width, image.Height));
		texture->m_filename = name;
		return texture;
	}

	std::shared_ptr<DefaultMaterial> MakeMaterial(const std::string& name, const char* shaderFile, bool backfaceCulling, float roughness,
		const std::vector<std::pair<std::string, std::shared_ptr<Texture>>>& textures, const std::vector<std::pair<std::string, Math::Vector4>>& parameters)
	{
		auto material = std::make_shared<DefaultMaterial>();
		material->m_filename = name;
		auto& settings = material->GetMaterialSettings();
		settings.BackfaceCulling = backfaceCulling;
		settings.Roughness = roughness;
		if (auto shader = ResourceManager::GetInstance()->GetResource<Shader>(shaderFile, true))
		{
			material->SetShader(shader);
		}
		else
		{
			Logger::Warning("The vegetation shader {} is missing, {} draws with the standard shader", shaderFile, name);
		}
		for (const auto& [slot, texture] : textures)
		{
			material->GetShaderTextures()[slot] = texture;
		}
		for (const auto& [parameter, value] : parameters)
		{
			material->GetShaderParameters()[parameter] = value;
		}
		// Without the shader (or until it compiles) the standard one shows the first texture
		if (!textures.empty())
		{
			material->SetTexture(DefaultMaterial::BaseColor, textures[0].second);
		}
		return material;
	}

	SubMesh MakeRoot(const std::shared_ptr<Mesh>& bark, const std::shared_ptr<Mesh>& leaves)
	{
		SubMesh root;
		for (int i = 0; i < 2; i++)
		{
			const std::shared_ptr<Mesh>& mesh = i == 0 ? bark : leaves;
			if (mesh && !mesh->indices32.empty())
			{
				SubMesh child;
				child.m_mesh = mesh;
				child.m_materialIndex = static_cast<uint8_t>(i);
				root.m_submeshes.push_back(child);
			}
		}
		return root;
	}

	// A texture file of the project (found by its name like every resource) as RGBA8, false when missing or unreadable
	bool LoadImageFile(const std::string& name, Image& image)
	{
		if (name.empty() || IOManager::ProjectDirectory.empty())
		{
			return false;
		}
		std::filesystem::path found;
		std::error_code error;
		for (auto it = std::filesystem::recursive_directory_iterator(IOManager::ProjectDirectory, error); it != std::filesystem::recursive_directory_iterator(); it.increment(error))
		{
			if (error)
			{
				break;
			}
			if (it->is_regular_file() && it->path().filename() == std::filesystem::path(name).filename())
			{
				found = it->path();
				break;
			}
		}
		int width = 0, height = 0, channels = 0;
		unsigned char* pixels = found.empty() ? nullptr : stbi_load(found.string().c_str(), &width, &height, &channels, STBI_rgb_alpha);
		if (!pixels)
		{
			Logger::Warning("The tree texture {} can't be read (missing, or a format other than png/jpg/tga), the generated one is used", name);
			return false;
		}
		image.Resize(width, height);
		memcpy(image.Pixels.data(), pixels, image.Pixels.size());
		stbi_image_free(pixels);
		return true;
	}

	std::mutex& CacheMutex()
	{
		static std::mutex mutex;
		return mutex;
	}
}

// ---- Textures

void GenerateTextures(const TreeSettings& settings, TreeTextures& textures)
{
	const int size = std::clamp(settings.TextureSize, 256, 2048);
	GenerateBark(settings, size, textures.BarkAlbedo, textures.BarkNormal);
	GenerateLeaves(settings, size, textures.LeafAlbedo, textures.LeafNormal);
	const Color leaf(settings.LeafColor);
	const uint8_t leafColor[3] = { ToByte(leaf.r), ToByte(leaf.g), ToByte(leaf.b) };
	const uint8_t flatNormal[3] = { 128, 128, 255 };
	Dilate(textures.LeafAlbedo, textures.LeafAlbedo, 12, leafColor);
	Dilate(textures.LeafNormal, textures.LeafAlbedo, 12, flatNormal);

	// The project's own textures replace the generated ones
	LoadImageFile(settings.BarkAlbedoFile, textures.BarkAlbedo);
	LoadImageFile(settings.BarkNormalFile, textures.BarkNormal);
	const bool ownLeaves = LoadImageFile(settings.LeafAlbedoFile, textures.LeafAlbedo);
	Image normal;
	if (LoadImageFile(settings.LeafNormalFile, normal))
	{
		textures.LeafNormal = normal;
	}
	else if (ownLeaves)
	{
		// The generated normal map belongs to the generated leaves: flat, fully translucent
		textures.LeafNormal.Resize(4, 4);
		for (size_t i = 0; i < textures.LeafNormal.Pixels.size(); i += 4)
		{
			textures.LeafNormal.Pixels[i] = 128; textures.LeafNormal.Pixels[i + 1] = 128; textures.LeafNormal.Pixels[i + 2] = 255; textures.LeafNormal.Pixels[i + 3] = 255;
		}
	}
	Image opacity;
	if (ownLeaves && LoadImageFile(settings.LeafOpacityFile, opacity))
	{
		Image& albedo = textures.LeafAlbedo;
		for (int y = 0; y < albedo.Height; y++)
		{
			for (int x = 0; x < albedo.Width; x++)
			{
				albedo.At(x, y)[3] = opacity.At(x * opacity.Width / albedo.Width, y * opacity.Height / albedo.Height)[0];
			}
		}
	}
	if (ownLeaves)
	{
		Dilate(textures.LeafAlbedo, textures.LeafAlbedo, 12, leafColor);
	}
}

// ---- Impostor

void BakeImpostor(const TreeSettings& settings, const TreeGeometry& geometry, const TreeTextures& textures, Image& albedo, Image& normal)
{
	if (geometry.Lods.empty())
	{
		return;
	}
	const float bottom = std::max(geometry.MinY, 0.0f);
	const float top = geometry.MaxY;
	const float radius = geometry.Radius;
	const int frameWidth = std::clamp(settings.TextureSize / 4, 128, 512);
	int frameHeight = static_cast<int>(std::round(frameWidth * (top - bottom) / (2.0f * radius) / 4.0f)) * 4;
	frameHeight = std::clamp(frameHeight, frameWidth / 2, frameWidth * 2);
	albedo.Resize(frameWidth * ImpostorFrames, frameHeight);
	normal.Resize(frameWidth * ImpostorFrames, frameHeight);

	// Drawn at twice the size, then averaged down
	const int ss = 2;
	const int width = frameWidth * ss, height = frameHeight * ss;
	std::vector<Fragment> fragments(static_cast<size_t>(width) * height);
	const TreeGeometry::Lod& lod = geometry.Lods[0];
	for (int frame = 0; frame < ImpostorFrames; frame++)
	{
		const float angle = static_cast<float>(frame) / ImpostorFrames * 2.0f * Pi;
		// From the tree towards the camera, and the camera's right: the impostor shader rebuilds the same axes
		const Vec toCamera{ std::cos(angle), 0.0f, std::sin(angle) };
		const Vec right{ -std::sin(angle), 0.0f, std::cos(angle) };
		std::fill(fragments.begin(), fragments.end(), Fragment{});
		if (lod.Bark)
		{
			RasterMesh(*lod.Bark, textures.BarkAlbedo, textures.BarkNormal, false, right, toCamera, radius, bottom, top, width, height, fragments);
		}
		if (lod.Leaves)
		{
			RasterMesh(*lod.Leaves, textures.LeafAlbedo, textures.LeafNormal, true, right, toCamera, radius, bottom, top, width, height, fragments);
		}
		for (int y = 0; y < frameHeight; y++)
		{
			for (int x = 0; x < frameWidth; x++)
			{
				float r = 0, g = 0, b = 0, nx = 0, ny = 0, nz = 0;
				int covered = 0, leaves = 0;
				for (int sy = 0; sy < ss; sy++)
				{
					for (int sx = 0; sx < ss; sx++)
					{
						const Fragment& f = fragments[static_cast<size_t>(y * ss + sy) * width + x * ss + sx];
						if (!f.Covered)
						{
							continue;
						}
						r += f.R; g += f.G; b += f.B;
						nx += f.Nx; ny += f.Ny; nz += f.Nz;
						covered++;
						leaves += f.Leaf ? 1 : 0;
					}
				}
				uint8_t* a = albedo.At(frame * frameWidth + x, y);
				uint8_t* n = normal.At(frame * frameWidth + x, y);
				if (covered == 0)
				{
					a[3] = 0;
					n[0] = 128; n[1] = 128; n[2] = 255; n[3] = 0;
					continue;
				}
				const float k = 1.0f / covered;
				a[0] = ToByte(r * k); a[1] = ToByte(g * k); a[2] = ToByte(b * k);
				a[3] = ToByte(static_cast<float>(covered) / (ss * ss));
				const float length = std::max(std::sqrt(nx * nx + ny * ny + nz * nz), 1e-4f);
				n[0] = ToByte(nx / length * 0.5f + 0.5f);
				n[1] = ToByte(ny / length * 0.5f + 0.5f);
				n[2] = ToByte(nz / length * 0.5f + 0.5f);
				n[3] = leaves * 2 >= covered ? 255 : 0;
			}
		}
	}
	const Color leaf(settings.LeafColor);
	const uint8_t leafColor[3] = { ToByte(leaf.r * 0.6f), ToByte(leaf.g * 0.6f), ToByte(leaf.b * 0.6f) };
	const uint8_t flatNormal[3] = { 128, 128, 255 };
	Dilate(albedo, albedo, 16, leafColor);
	Dilate(normal, albedo, 16, flatNormal);
}

// ---- Shaders

void EnsureShaders()
{
	if (IOManager::ProjectDirectory.empty())
	{
		return;
	}
	const std::filesystem::path folder = IOManager::ProjectDirectory / "Vegetation" / "Shaders";
	const std::pair<const char*, const char*> shaders[] = {
		{ BarkShaderFile, BarkShaderSource() },
		{ LeavesShaderFile, LeavesShaderSource() },
		{ ImpostorShaderFile, ImpostorShaderSource() },
	};
	std::error_code error;
	std::filesystem::create_directories(folder, error);
	for (const auto& [file, source] : shaders)
	{
		const std::filesystem::path path = folder / file;
		const std::string wanted = source;
		if (std::filesystem::exists(path))
		{
			std::ifstream in(path, std::ios::binary);
			std::string existing((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			const std::string line = FirstLine(existing);
			// Same version, or a file the project took over (its first line no longer says it is the engine's)
			if (existing == wanted || line.rfind("// Spectral vegetation shader", 0) != 0 || line == FirstLine(wanted))
			{
				continue;
			}
		}
		std::ofstream out(path, std::ios::binary);
		out << wanted;
		if (!out)
		{
			Logger::Error("Can't write the vegetation shader {}", path.string());
		}
		else
		{
			Logger::Info("Wrote the vegetation shader {}", path.string());
		}
	}
}

// ---- Assets

std::shared_ptr<TreeAsset> BuildTree(const TreeSettings& settings, const std::string& name, bool impostor)
{
	impostor = impostor && settings.Impostor;
	const uint64_t key = HashSettings(settings, false) ^ std::hash<std::string>{}(name) ^ (impostor ? 0x5bd1e995ull : 0ull);
	const uint64_t textureKey = HashSettings(settings, true);
	static std::map<uint64_t, std::weak_ptr<TreeAsset>> trees;
	static std::map<uint64_t, std::weak_ptr<TreeTextures>> images;
	{
		std::lock_guard<std::mutex> lock(CacheMutex());
		if (auto existing = trees[key].lock())
		{
			return existing;
		}
	}

	const auto start = std::chrono::steady_clock::now();
	EnsureShaders();
	auto asset = std::make_shared<TreeAsset>();

	TreeGeometry geometry;
	GenerateGeometry(settings, geometry);

	{
		std::lock_guard<std::mutex> lock(CacheMutex());
		asset->Images = images[textureKey].lock();
	}
	if (!asset->Images)
	{
		asset->Images = std::make_shared<TreeTextures>();
		GenerateTextures(settings, *asset->Images);
		std::lock_guard<std::mutex> lock(CacheMutex());
		images[textureKey] = asset->Images;
	}
	if (impostor)
	{
		BakeImpostor(settings, geometry, *asset->Images, asset->ImpostorAlbedo, asset->ImpostorNormal);
	}

	// GPU data
	auto upload = [](const std::shared_ptr<Mesh>& mesh)
	{
		if (mesh && !mesh->indices32.empty())
		{
			mesh->CalculateBoundingBox();
			mesh->CreateVertexAndIndexBuffer(Render::GetDevice());
		}
	};
	for (const auto& lod : geometry.Lods)
	{
		upload(lod.Bark);
		upload(lod.Leaves);
	}
	upload(geometry.Impostor);

	const TreeTextures& images_ = *asset->Images;
	auto barkAlbedo = MakeTexture(images_.BarkAlbedo, name + "_BarkAlbedo.tga");
	auto barkNormal = MakeTexture(images_.BarkNormal, name + "_BarkNormal.tga");
	auto leafAlbedo = MakeTexture(images_.LeafAlbedo, name + "_LeafAlbedo.tga");
	auto leafNormal = MakeTexture(images_.LeafNormal, name + "_LeafNormal.tga");
	asset->Textures = { barkAlbedo, barkNormal, leafAlbedo, leafNormal };

	const float height = std::max(geometry.MaxY, 0.1f);
	const Math::Vector4 treeHeight(height, 0.0f, 0.0f, 0.0f);
	// Where each LOD ends (LodFade in the shaders), w = the LOD count
	const float* d = settings.LodDistances;
	const bool hasImpostor = impostor && asset->ImpostorAlbedo.Width > 0;
	std::vector<float> lodDistances = hasImpostor
		? std::vector<float>{ d[0], std::max(d[1], d[0]), std::max(d[2], d[1]), std::max(d[3], d[2]) }
		: std::vector<float>{ d[0], std::max(d[1], d[0]), std::max(d[3], d[1]) };
	const Math::Vector4 lodParameter(lodDistances[0], lodDistances[1], lodDistances[2], static_cast<float>(lodDistances.size()));
	auto scalar = [](float v) { return Math::Vector4(v, 0.0f, 0.0f, 0.0f); };
	auto bark = MakeMaterial(name + "_Bark.material", BarkShaderFile, true, 0.88f,
		{ { "BarkAlbedo", barkAlbedo }, { "BarkNormal", barkNormal } },
		{ { "TreeHeight", treeHeight }, { "TrunkBend", scalar(settings.TrunkBend) }, { "BranchSway", scalar(settings.BranchSway) },
		  { "LeafFlutter", scalar(settings.LeafFlutter) }, { "MossAmount", scalar(settings.Moss) }, { "LodDistances", lodParameter } });
	auto leaves = MakeMaterial(name + "_Leaves.material", LeavesShaderFile, false, 0.62f,
		{ { "LeafAlbedo", leafAlbedo }, { "LeafNormal", leafNormal } },
		{ { "TreeHeight", treeHeight }, { "TrunkBend", scalar(settings.TrunkBend) }, { "BranchSway", scalar(settings.BranchSway) },
		  { "LeafFlutter", scalar(settings.LeafFlutter) }, { "Translucency", scalar(settings.Translucency) },
		  { "ColorVariation", scalar(settings.LeafColorVariation) }, { "LodDistances", lodParameter } });
	asset->Materials = { bark, leaves };

	auto model = std::make_shared<Model>();
	model->m_filename = name + ".model";
	model->GetMaterials() = { bark, leaves };
	model->m_root = MakeRoot(geometry.Lods[0].Bark, geometry.Lods[0].Leaves);
	model->m_lods.push_back(MakeRoot(geometry.Lods[1].Bark, geometry.Lods[1].Leaves));
	model->m_lods.push_back(MakeRoot(geometry.Lods[2].Bark, geometry.Lods[2].Leaves));
	if (hasImpostor)
	{
		auto impostorAlbedo = MakeTexture(asset->ImpostorAlbedo, name + "_ImpostorAlbedo.tga");
		auto impostorNormal = MakeTexture(asset->ImpostorNormal, name + "_ImpostorNormal.tga");
		asset->Textures.push_back(impostorAlbedo);
		asset->Textures.push_back(impostorNormal);
		auto impostorMaterial = MakeMaterial(name + "_Impostor.material", ImpostorShaderFile, false, 0.75f,
			{ { "ImpostorAlbedo", impostorAlbedo }, { "ImpostorNormal", impostorNormal } },
			{ { "TreeHeight", treeHeight }, { "TrunkBend", scalar(settings.TrunkBend) }, { "Frames", scalar(static_cast<float>(ImpostorFrames)) },
			  { "Translucency", scalar(settings.Translucency) }, { "LodDistances", lodParameter } });
		asset->Materials.push_back(impostorMaterial);
		model->GetMaterials().push_back(impostorMaterial);
		SubMesh root;
		SubMesh quad;
		quad.m_mesh = geometry.Impostor;
		quad.m_materialIndex = 2;
		root.m_submeshes.push_back(quad);
		model->m_lods.push_back(root);
	}
	// Without an impostor LOD 2 is drawn out to the last distance
	model->m_lodDistances = lodDistances;
	model->CalculateBoundingBox();
	model->LinkShadowProxies();
	asset->Model = model;
	for (int i = 0; i < 4; i++)
	{
		asset->Triangles[i] = geometry.CountTriangles(i);
	}
	asset->BuildSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();

	std::lock_guard<std::mutex> lock(CacheMutex());
	trees[key] = asset;
	return asset;
}

bool WriteTga(const std::filesystem::path& file, const Image& image)
{
	std::ofstream out(file, std::ios::binary);
	if (!out)
	{
		return false;
	}
	uint8_t header[18] = {};
	header[2] = 2; // Uncompressed true color
	header[12] = static_cast<uint8_t>(image.Width & 0xFF);
	header[13] = static_cast<uint8_t>(image.Width >> 8);
	header[14] = static_cast<uint8_t>(image.Height & 0xFF);
	header[15] = static_cast<uint8_t>(image.Height >> 8);
	header[16] = 32;
	header[17] = 0x28; // 8 alpha bits, rows from the top
	out.write(reinterpret_cast<const char*>(header), sizeof(header));
	std::vector<uint8_t> row(static_cast<size_t>(image.Width) * 4);
	for (int y = 0; y < image.Height; y++)
	{
		for (int x = 0; x < image.Width; x++)
		{
			const uint8_t* p = image.At(x, y);
			uint8_t* o = &row[static_cast<size_t>(x) * 4];
			o[0] = p[2]; o[1] = p[1]; o[2] = p[0]; o[3] = p[3];
		}
		out.write(reinterpret_cast<const char*>(row.data()), row.size());
	}
	return static_cast<bool>(out);
}

std::string SaveTreeAsset(const TreeSettings& settings, const std::filesystem::path& folder, const std::string& name)
{
	auto asset = BuildTree(settings, name, true);
	if (!asset || !asset->Model)
	{
		return {};
	}
	std::error_code error;
	std::filesystem::create_directories(folder, error);

	// Textures as files, the in memory ones registered under their names so nothing loads them again
	const TreeTextures& images = *asset->Images;
	const std::pair<const Image*, std::string> files[] = {
		{ &images.BarkAlbedo, name + "_BarkAlbedo.tga" },
		{ &images.BarkNormal, name + "_BarkNormal.tga" },
		{ &images.LeafAlbedo, name + "_LeafAlbedo.tga" },
		{ &images.LeafNormal, name + "_LeafNormal.tga" },
		{ &asset->ImpostorAlbedo, name + "_ImpostorAlbedo.tga" },
		{ &asset->ImpostorNormal, name + "_ImpostorNormal.tga" },
	};
	for (const auto& [image, file] : files)
	{
		if (image->Width == 0)
		{
			continue;
		}
		if (!WriteTga(folder / file, *image))
		{
			Logger::Error("Can't write {}", (folder / file).string());
			return {};
		}
	}
	for (const auto& texture : asset->Textures)
	{
		if (texture)
		{
			texture->SetPath(folder / texture->GetFilename());
			ResourceManager::GetInstance()->AddResource<Texture>(texture);
		}
	}
	for (const auto& material : asset->Materials)
	{
		material->SetPath(folder / material->GetFilename());
		material->Save();
		ResourceManager::GetInstance()->AddResource<DefaultMaterial>(material);
	}
	asset->Model->SetPath(folder / asset->Model->GetFilename());
	asset->Model->Save();
	ResourceManager::GetInstance()->AddResource<Model>(asset->Model);
	Logger::Info("Saved the tree {} to {}", asset->Model->GetFilename(), folder.string());
	return asset->Model->GetFilename();
}
}
