#pragma once
#include "pch.h"
#include <d3d11.h>
#include <wrl/client.h>
#include "Vector3.h"
#include "Vector4.h"
#include "Matrix.h"

class Texture;
class DefaultMaterial;
class DeviceResources;

// Draws particle systems as cards. Blended systems in the transparent pass (DeferredPipeline::RenderTransparent),
// opaque (alpha cut) ones into the G-buffer (end of RenderGBuffer) and the shadow maps (ShadowManager).
// Each pass uploads its systems' particles into one structured buffer (Upload), each system is one draw of six
// vertices per particle with its own settings (Particle_VS, Particle_PS / Particle_GBuffer_PS / Particle_Shadow_PS,
// Particle.hlsli)
namespace ParticleRenderer
{
	// Must match GpuParticle in Particle.hlsli
	struct GpuParticle
	{
		Math::Vector3 Position;
		float Size;			// width
		Math::Vector4 Color;
		Math::Vector3 Axis;	// velocity, or the tumble axis
		float Rotation;
		float Frame;
		float Stretch;
		float Length;		// along the card's up side (the velocity with velocity facing), 0 = Size
		float Padding;		// ribbons: the ribbon's id (bits)
		Math::Vector4 Dynamic;	// Dynamic Parameters module, for particle shaders
		float Age;			// relative, 0..1
		float Random;
		float Padding2[2];
	};
	static_assert(sizeof(GpuParticle) == 96, "GpuParticle must match Particle.hlsli");

	// One draw: a sprite renderer of an emitter with its particles of the frame (EffectComponent fills them)
	struct Batch
	{
		std::vector<GpuParticle> Particles;
		Math::Vector3 BoundsMin, BoundsMax;
		uint32_t GpuFirst = 0;
		std::shared_ptr<Texture> Image;
		int Blend = 0;			// Fx::BlendMode
		int Facing = 0;			// Fx::Facing
		int Columns = 1, Rows = 1, Frames = 1;
		bool BlendFrames = false;
		bool Lit = false;
		float Translucency = 0.5f;
		float SoftDistance = 0.0f;
		float AlphaCutoff = 0.5f;
		float Roughness = 0.8f;
		float TextureCurve = 1.0f;
		int Shape = 0;			// without a texture: 0 soft circle, 1 square, 2 soft left / right, 3 soft top / bottom
		float MinPixelWidth = 0.0f;	// ribbons: thinnest on screen, the color's alpha drops by the widening instead
		// A .material whose shader includes SpectralParticle.hlsli: draws the particles instead of the texture
		std::shared_ptr<DefaultMaterial> Material;
		bool UsesShader() const;
		int Kind = 0;			// 0 sprites, 1 ribbon (Ribbon_VS: a strip through the particles in order)
		// Transparent sorting: the batches of one effect are sorted as one at SortCenter (its object), in SortOrder
		// (emitter, then renderer) among themselves, like Cascade / Niagara draw a system's emitters in list order.
		// Without it each batch sorts by its bounds' center
		bool HasSortCenter = false;
		Math::Vector3 SortCenter;
		int SortOrder = 0;
		// Effects sorting their particles together: stretches of this batch's particles, each drawn as its own
		// transparent item at its place in the effect's order (Order). Empty = the batch is one item
		struct Run { uint32_t First; uint32_t Count; int Order; };
		std::vector<Run> Runs;
		// Sprites and ribbons: alpha cut into the G-buffer and the shadow maps (a ribbon's Opaque used to fall back to Additive)
		bool IsOpaque() const { return Blend == 2; }
		bool IsAdditive() const { return Blend == 1; }
	};

	enum class Pass { Transparent, GBuffer, Shadow };

	// Writes the batches' particles into the buffer and gives each its first index. Uploading again later in the
	// frame is fine, draws already submitted keep the data they had (the buffer is discarded)
	void Upload(ID3D11DeviceContext* context, const std::vector<Batch*>& batches);
	// The opaque batches with particles this frame
	std::vector<Batch*> GetOpaque(const std::vector<Batch*>& batches);
	// True when the batch's box is outside the side planes of the view projection (rows 0, 1, 3, stored transposed)
	bool IsOutsideView(const Math::Matrix& viewProjection, const Batch& batch);
	// Blend and depth states are set by the caller. Transparent and G-buffer passes set the particle rasterizer,
	// shadow passes keep the caller's. viewProjection replaces the camera's (shadow views); the cards still face the
	// main camera, so shadows match what is seen. Leaves the particle registers unbound and the particle shaders set
	// first / count: a stretch of the batch's particles (sprites only), default all
	void Draw(ID3D11DeviceContext* context, const DeviceResources& deviceResources, const Batch& batch, Pass pass = Pass::Transparent, const Math::Matrix* viewProjection = nullptr,
		uint32_t first = 0, uint32_t count = UINT32_MAX);
}
