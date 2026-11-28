#include "common.hlsli"
#define PARTICLE_OPAQUE
#include "Particle.hlsli"

// Opaque particle systems into shadow maps: depth only, cut like the G-buffer pass
void main(ParticlePSInput input)
{
    ParticleOpaqueTexel(input);
}
