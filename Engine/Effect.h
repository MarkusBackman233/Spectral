#pragma once
#include "pch.h"
#include "LoadableResource.h"
#include "Json.h"
#include "Vector3.h"
#include "Vector4.h"
#include <rapidjson/document.h>

// Particle effects (.vfx files, user guide Docs/Particles.md). An effect is a list of emitters, an emitter a list of
// modules (emitter properties, spawning, initial values, per frame updates) and renderers. Every module is described
// by a table of parameters (ModuleInfo), so saving, loading, the editor and the Unreal converter treat all modules the
// same way. Numeric parameters are Values: a constant, a random range, a curve, a random value between two curves, or
// a user parameter of the effect, so anything can change over a particle's life, the emitter's time, speed, distance
// to the camera or a value a script sets. Simulated by EffectComponent.
namespace Fx
{
	// What a curve's horizontal axis is
	enum class Input : uint8_t
	{
		ParticleAge,	// 0 at birth, 1 at death
		EmitterAge,		// 0 to 1 over the emitter's duration (the current loop)
		Speed,			// m/s
		Size,			// the particle's width in meters
		CameraDistance,	// meters
		Random,			// a random number per particle (0 to 1)
		User,			// an effect parameter (its x)
		EffectTime,		// seconds since the effect started playing (not reset by loops)
		Count
	};
	extern const char* const InputNames[];

	enum class Mode : uint8_t
	{
		Constant,
		Random,			// between A and B, per particle (spawn values) or per evaluation
		Curve,			// CurveA over the input
		RandomCurve,	// between CurveA and CurveB, per particle (Unreal's uniform curves)
		Parameter,		// the effect's user parameter of that name
		Count
	};
	extern const char* const ModeNames[];

	enum class Interp : uint8_t
	{
		Linear,
		Smooth,			// automatic tangents (Catmull-Rom like, Unreal's Auto)
		Step,			// holds its value until the next key
		Cubic,			// the key's own tangents (Unreal's User / Break)
		Count
	};
	extern const char* const InterpNames[];

	struct Key
	{
		float Time = 0.0f;
		Math::Vector4 Value = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		Math::Vector4 ArriveTangent = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);	// slopes (value per time unit)
		Math::Vector4 LeaveTangent = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		Interp Interpolation = Interp::Linear;	// of the segment after this key
	};

	struct Curve
	{
		std::vector<Key> Keys;	// sorted by time
		Math::Vector4 Evaluate(float time) const;
		// Fills in the tangents of Smooth keys, after keys changed
		void UpdateTangents();
		void Sort();
	};

	struct Value
	{
		Mode ValueMode = Mode::Constant;
		Math::Vector4 A = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);	// constant, or the random range's low end
		Math::Vector4 B = Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);	// the random range's high end
		Curve CurveA, CurveB;
		Input CurveInput = Input::ParticleAge;
		float InputMin = 0.0f, InputMax = 1.0f;	// the input's span mapped onto curve time 0..1
		bool Uniform = true;		// one random number for every component (a grey stays grey)
		std::string Parameter;		// Mode::Parameter, or Input::User

		static Value Constant(const Math::Vector4& value);
		bool IsConstant() const { return ValueMode == Mode::Constant; }
		Json Save(int components) const;
		void Load(const rapidjson::Value& json);
	};

	// Everything a value may depend on, filled by the simulation
	struct Context
	{
		float ParticleAge = 0.0f;
		float EmitterAge = 0.0f;
		float EffectTime = 0.0f;
		float Speed = 0.0f;
		float Size = 0.0f;
		float CameraDistance = 0.0f;
		float Random = 0.0f;
		uint32_t Seed = 0;			// the particle's (or the emitter loop's) random seed
		const std::unordered_map<std::string, Math::Vector4>* Parameters = nullptr;
	};

	// A random number in [0, 1) for a seed and a slot: every value of every particle draws its own, repeatably
	float Hash01(uint32_t seed, uint32_t slot);
	Math::Vector4 Evaluate(const Value& value, const Context& context, uint32_t slot);

	// ------------------------------------------------------------------ modules
	enum class Stage : uint8_t { Emitter, Spawn, Initialize, Update, Render };

	enum class ModuleType : uint8_t
	{
		EmitterProperties,
		SpawnRate,
		SpawnBurst,
		SpawnPerUnit,
		Lifetime,
		ShapeLocation,
		Velocity,
		ConeVelocity,
		InheritVelocity,
		InitialSize,
		InitialRotation,
		InitialColor,
		SubUV,
		Acceleration,
		Drag,
		VelocityOverLife,
		ColorOverLife,
		SizeOverLife,
		SizeBySpeed,
		RotationRateOverLife,
		CurlNoise,
		Orbit,
		PointAttractor,
		Collision,
		DynamicParameters,
		SpriteRenderer,
		RibbonRenderer,
		MeshRenderer,
		LightRenderer,
		SpawnFromEmitter,
		LocationFromEmitter,
		Count
	};

	enum class ParamKind : uint8_t
	{
		Value,		// animatable, 1 to 4 components
		Bool,
		Int,
		Enum,
		Text,		// a file name (texture, material, mesh)
	};

	struct ParamInfo
	{
		const char* Name;
		ParamKind Kind;
		int Components;				// Value: 1 float, 2, 3 vector, 4 color (rgba)
		Math::Vector4 Default;		// Value / Int (x) / Bool (x != 0) / Enum (x)
		const char* const* EnumNames = nullptr;
		int EnumCount = 0;
		const char* Tooltip = "";
		bool IsColor = false;
		Input DefaultInput = Input::ParticleAge;	// what a new curve on this value is over
	};

	struct ModuleInfo
	{
		ModuleType Type;
		const char* Name;			// saved in the file
		Stage ModuleStage;
		std::vector<ParamInfo> Params;
		const char* Tooltip;
		bool Single;				// at most one per emitter
	};
	const ModuleInfo& GetModuleInfo(ModuleType type);
	const std::vector<ModuleInfo>& GetModuleInfos();
	bool ModuleTypeFromName(const std::string& name, ModuleType& type);

	struct Param
	{
		Value V;
		int Option = 0;				// Bool / Int / Enum
		std::string Text;
	};

	struct Module
	{
		ModuleType Type = ModuleType::Lifetime;
		bool Enabled = true;
		std::vector<Param> Params;	// in ModuleInfo::Params order

		static Module Create(ModuleType type);
		const ModuleInfo& Info() const { return GetModuleInfo(Type); }
		// By the parameter's index in ModuleInfo::Params
		const Value& V(int index) const { return Params[index].V; }
		int Option(int index) const { return Params[index].Option; }
		bool Flag(int index) const { return Params[index].Option != 0; }
		const std::string& Text(int index) const { return Params[index].Text; }
		Json Save() const;
		bool Load(const rapidjson::Value& json);
	};

	struct Emitter
	{
		std::string Name = "Emitter";
		bool Enabled = true;
		Module Properties = Module::Create(ModuleType::EmitterProperties);
		std::vector<Module> Modules;		// spawn, initialize and update modules in the order they run
		std::vector<Module> Renderers;
		Json Save() const;
		void Load(const rapidjson::Value& json);
	};

	struct UserParameter
	{
		std::string Name;
		Math::Vector4 Default = Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f);
	};

	// Parameter indices, the simulation reads modules by them
	namespace P
	{
		enum EmitterProperties { Duration, Loops, Delay, DelayFirstLoopOnly, LocalSpace, MaxParticles, Sort, Prewarm };
		enum SpawnRate { Rate, RateScale };
		enum SpawnBurst { BurstTime, BurstCount };
		enum SpawnPerUnit { PerMeter, IgnoreRateWhileMoving };
		enum Lifetime { LifetimeValue };
		enum ShapeLocation { Shape, ShapeSize, ShapeOffset, SurfaceOnly, NormalSpeed };
		enum Velocity { VelocityValue, Radial, VelocityWorldSpace };
		enum ConeVelocity { ConeDirection, ConeAngle, ConeSpeed };
		enum InheritVelocity { InheritShare };
		enum InitialSize { SizeValue, SizeUniform };
		enum InitialRotation { RotationAngle, RotationRate, RandomAxis };
		enum InitialColor { ColorValue };
		enum SubUV { FrameIndex };
		enum Acceleration { AccelerationValue, Gravity, AccelerationWorldSpace };
		enum Drag { DragValue };
		enum VelocityOverLife { VelocityLife, VelocityLifeMode };
		enum ColorOverLife { ColorLife, ColorLifeMode };
		enum SizeOverLife { SizeLife, SizeLifeMode };
		enum SizeBySpeed { SpeedScale, SpeedMaxScale };
		enum RotationRateOverLife { RateMultiplier };
		enum CurlNoise { NoiseStrength, NoiseScale, NoisePull, NoiseSpeed };
		enum Orbit { OrbitOffset, OrbitRate };
		enum PointAttractor { AttractorPosition, AttractorStrength, AttractorRadius };
		enum Collision { Bounce, Friction, Response, MaxCollisions, LifeLoss };
		enum DynamicParameters { Dynamic };
		enum SpriteRenderer { Texture, Blend, Facing, Columns, Rows, Frames, FrameMode, Cycles, BlendFrames, Lit, Translucency, SoftDistance, AlphaCutoff, Roughness, TextureCurve, SortParticles, SpriteMaterial, SpriteShape };
		enum RibbonRenderer { RibbonTexture, RibbonBlend, RibbonWidth, RibbonUV, RibbonTileLength, RibbonLit, RibbonTranslucency, RibbonSoftDistance, RibbonTextureCurve, RibbonMaterial, RibbonMinPixels, RibbonShape };
		enum MeshRenderer { MeshModel, MeshMaterial, MeshFacing, MeshScale };
		enum LightRenderer { LightColor, LightRadius, LightIntensity, LightFraction, LightMax };
		enum SpawnFromEmitter { SourceEmitter, SourceEvent, SourceCount, SourceInheritVelocity, SourceTrail };
		enum LocationFromEmitter { LocationSource, LocationInheritVelocity };
	}

	enum class Shape : uint8_t { Point, Box, Sphere, Hemisphere, Cylinder, Cone, Ring, Count };
	enum class BlendMode : uint8_t { Transparent, Additive, Opaque, Count };
	enum class Facing : uint8_t { Camera, Velocity, Horizontal, Tumble, CameraPosition, Count };
	enum class FrameMode : uint8_t { Module, OverLifetime, Random, Count };
	enum class LifeMode : uint8_t { Multiply, Set, Add, Count };
	enum class Response : uint8_t { Bounce, Stop, Kill, Count };
	enum class SortMode : uint8_t { None, OldestFirst, NewestFirst, Count };
	enum class RibbonUV : uint8_t { Stretch, Tile, Count };
	enum class MeshFacing : uint8_t { Tumble, Velocity, Fixed, Count };
	enum class SourceEvent : uint8_t { PerSecond, OnSpawn, OnDeath, OnCollision, Count };
}

class EffectAsset : public Resource
{
public:
	ResourceType GetResourceType() override { return ResourceType::Effect; }
	static ResourceType StaticType() { return ResourceType::Effect; }
	bool Load(const std::filesystem::path& file) override;
	void Save() override;
	Json ToJson() const;
	void FromJson(const rapidjson::Value& json);

	std::vector<Fx::Emitter> Emitters;
	std::vector<Fx::UserParameter> Parameters;

	// How the effect's blended particles are ordered for drawing. PerEmitter: each emitter as one block in list order
	// (Cascade), whole emitters pop in front of each other as the camera moves. Particles / ParticleSpheres: every
	// sprite particle of the effect by its own distance (the center, or the front of a sphere as wide as the card), so
	// smoke and flames interleave and nothing pops. Ribbons and refracting materials draw after them
	enum class Sorting : uint8_t { PerEmitter, Particles, ParticleSpheres, Count };
	Sorting ParticleSorting = Sorting::Particles;
	static const char* SortingName(Sorting sorting);

	// Bumped by every change (the editor), running instances rebuild their emitters
	uint32_t GetVersion() const { return m_version; }
	void Changed() { m_version++; SetUnsaved(); }

private:
	uint32_t m_version = 1;
};

namespace Fx
{
	// Starting points for new emitters (the effect editor's Add Emitter menu, New Effect): name and json
	struct EmitterTemplate
	{
		const char* Name;
		const char* Json;
	};
	const std::vector<EmitterTemplate>& GetEmitterTemplates();
	Emitter CreateEmitter(const EmitterTemplate& emitterTemplate);
}
