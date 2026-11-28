#include "Effect.h"
#include "Logger.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <rapidjson/istreamwrapper.h>

namespace Fx
{
	const char* const InputNames[] = { "ParticleAge", "EmitterAge", "Speed", "Size", "CameraDistance", "Random", "User", "EffectTime" };
	const char* const ModeNames[] = { "Constant", "Random", "Curve", "RandomCurve", "Parameter" };
	const char* const InterpNames[] = { "Linear", "Smooth", "Step", "Cubic" };

	namespace
	{
		const char* const ShapeNames[] = { "Point", "Box", "Sphere", "Hemisphere", "Cylinder", "Cone", "Ring" };
		const char* const BlendNames[] = { "Transparent", "Additive", "Opaque" };
		const char* const FacingNames[] = { "Camera", "Velocity", "Horizontal", "Tumble", "Camera Position" };
		const char* const FrameModeNames[] = { "Module", "Over Lifetime", "Random" };
		const char* const LifeModeNames[] = { "Multiply", "Set", "Add" };
		const char* const ResponseNames[] = { "Bounce", "Stop", "Kill" };
		const char* const SortNames[] = { "None", "Oldest First", "Newest First" };
		const char* const RibbonUVNames[] = { "Stretch", "Tile" };
		// Without a texture (ParticleShapeAlpha in Particle.hlsli, same order)
		const char* const CardShapeNames[] = { "Soft Circle", "Square", "Soft Left / Right", "Soft Top / Bottom" };
		const char* const MeshFacingNames[] = { "Tumble", "Velocity", "Fixed" };
		const char* const SourceEventNames[] = { "Per Second", "On Spawn", "On Death", "On Collision" };

		float Component(const Math::Vector4& v, int i) { return (&v.x)[i]; }
		float& Component(Math::Vector4& v, int i) { return (&v.x)[i]; }

		Math::Vector4 Vec(float x, float y = 0.0f, float z = 0.0f, float w = 0.0f) { return Math::Vector4(x, y, z, w); }

		ParamInfo Float(const char* name, float value, const char* tooltip, Input input = Input::ParticleAge)
		{
			ParamInfo info{ name, ParamKind::Value, 1, Vec(value) };
			info.Tooltip = tooltip;
			info.DefaultInput = input;
			return info;
		}
		ParamInfo Vector2(const char* name, float x, float y, const char* tooltip)
		{
			ParamInfo info{ name, ParamKind::Value, 2, Vec(x, y) };
			info.Tooltip = tooltip;
			return info;
		}
		ParamInfo Vector3(const char* name, float x, float y, float z, const char* tooltip, Input input = Input::ParticleAge)
		{
			ParamInfo info{ name, ParamKind::Value, 3, Vec(x, y, z) };
			info.Tooltip = tooltip;
			info.DefaultInput = input;
			return info;
		}
		ParamInfo Color(const char* name, const Math::Vector4& value, const char* tooltip)
		{
			ParamInfo info{ name, ParamKind::Value, 4, value };
			info.Tooltip = tooltip;
			info.IsColor = true;
			return info;
		}
		ParamInfo Flag(const char* name, bool value, const char* tooltip)
		{
			ParamInfo info{ name, ParamKind::Bool, 0, Vec(value ? 1.0f : 0.0f) };
			info.Tooltip = tooltip;
			return info;
		}
		ParamInfo Integer(const char* name, int value, const char* tooltip)
		{
			ParamInfo info{ name, ParamKind::Int, 0, Vec(static_cast<float>(value)) };
			info.Tooltip = tooltip;
			return info;
		}
		template<size_t N>
		ParamInfo Choice(const char* name, int value, const char* const (&names)[N], const char* tooltip)
		{
			ParamInfo info{ name, ParamKind::Enum, 0, Vec(static_cast<float>(value)), names, static_cast<int>(N) };
			info.Tooltip = tooltip;
			return info;
		}
		ParamInfo File(const char* name, const char* tooltip)
		{
			ParamInfo info{ name, ParamKind::Text, 0, Vec(0.0f) };
			info.Tooltip = tooltip;
			return info;
		}

		std::vector<ModuleInfo> BuildModules()
		{
			// The order of every Params list is the order of the enums in Fx::P
			std::vector<ModuleInfo> m;
			m.push_back({ ModuleType::EmitterProperties, "Emitter", Stage::Emitter, {
				Float("Duration", 1.0f, "Seconds of one loop: spawn rates and bursts run on it"),
				Integer("Loops", 0, "How many times it plays, 0 = forever"),
				Float("Delay", 0.0f, "Seconds before it starts (a random range picks one per loop)"),
				Flag("Delay First Loop Only", false, "Later loops start right away"),
				Flag("Local Space", false, "Particles move with the object"),
				Integer("Max Particles", 1000, "No more are spawned while this many are alive"),
				Choice("Draw Order", 0, SortNames, "Without back to front sorting: which particles are drawn on top"),
				Flag("Prewarm", false, "A looping emitter starts as if it had run for a while"),
			}, "Timing and space of the emitter", true });
			m.push_back({ ModuleType::SpawnRate, "Spawn Rate", Stage::Spawn, {
				Float("Rate", 10.0f, "Particles per second, a curve over the emitter's loop changes it over time", Input::EmitterAge),
				Float("Scale", 1.0f, "Multiplies the rate", Input::EmitterAge),
			}, "Particles per second", false });
			m.push_back({ ModuleType::SpawnBurst, "Spawn Burst", Stage::Spawn, {
				Float("Time", 0.0f, "Seconds into each loop"),
				Float("Count", 10.0f, "Particles at once (a random range picks one per loop)"),
			}, "Many particles at one moment of each loop", false });
			m.push_back({ ModuleType::SpawnPerUnit, "Spawn Per Meter", Stage::Spawn, {
				Float("Per Meter", 5.0f, "Particles per meter the emitter moves (trails)"),
				Flag("Ignore Rate While Moving", false, "The spawn rate stops while the emitter moves"),
			}, "Particles along the emitter's path", true });
			m.push_back({ ModuleType::Lifetime, "Lifetime", Stage::Initialize, {
				Float("Lifetime", 2.0f, "Seconds a particle lives", Input::EmitterAge),
			}, "How long particles live", true });
			m.push_back({ ModuleType::ShapeLocation, "Shape Location", Stage::Initialize, {
				Choice("Shape", 0, ShapeNames, "Where in the object's space particles start"),
				Vector3("Size", 1.0f, 1.0f, 1.0f, "Box: its size. Sphere / cylinder / cone / ring: x = radius, y = height (cylinder, cone), z = cone angle", Input::EmitterAge),
				Vector3("Offset", 0.0f, 0.0f, 0.0f, "Moves the shape (meters)", Input::EmitterAge),
				Flag("Surface Only", false, "On the shape's surface instead of inside it"),
				Float("Outward Speed", 0.0f, "Starting speed away from the shape's center (m/s)", Input::EmitterAge),
			}, "Starting position in a shape", false });
			m.push_back({ ModuleType::Velocity, "Velocity", Stage::Initialize, {
				Vector3("Velocity", 0.0f, 1.0f, 0.0f, "Starting velocity (m/s), a random range picks one per particle", Input::EmitterAge),
				Float("Radial", 0.0f, "Extra speed away from the emitter's origin (m/s)", Input::EmitterAge),
				Flag("World Space", false, "The velocity is in world space, not the object's"),
			}, "Starting velocity", false });
			m.push_back({ ModuleType::ConeVelocity, "Cone Velocity", Stage::Initialize, {
				Vector3("Direction", 0.0f, 1.0f, 0.0f, "The cone's axis in the object's space"),
				Float("Angle", 15.0f, "Degrees from the axis", Input::EmitterAge),
				Float("Speed", 2.0f, "m/s", Input::EmitterAge),
			}, "Starting velocity inside a cone", false });
			m.push_back({ ModuleType::InheritVelocity, "Inherit Velocity", Stage::Initialize, {
				Float("Share", 1.0f, "Share of the emitter's own velocity", Input::EmitterAge),
			}, "Particles keep some of the emitter's motion", true });
			m.push_back({ ModuleType::InitialSize, "Initial Size", Stage::Initialize, {
				Vector2("Size", 0.2f, 0.2f, "Width and length of the card in meters (length runs along the velocity for velocity facing)"),
				Flag("Uniform", true, "Length = width"),
			}, "Starting size", true });
			m.push_back({ ModuleType::InitialRotation, "Initial Rotation", Stage::Initialize, {
				Float("Angle", 0.0f, "Degrees, a random range 0..360 turns every card differently", Input::EmitterAge),
				Float("Rotation Rate", 0.0f, "Degrees per second", Input::EmitterAge),
				Flag("Random Axis", true, "Tumble facing: each card turns about its own random axis"),
			}, "Starting rotation and spin", true });
			m.push_back({ ModuleType::InitialColor, "Initial Color", Stage::Initialize, {
				Color("Color", Vec(1.0f, 1.0f, 1.0f, 1.0f), "Linear color, above 1 glows (bloom), alpha above 1 strengthens faint textures"),
			}, "Starting color", true });
			m.push_back({ ModuleType::SubUV, "Sub UV", Stage::Update, {
				Float("Frame", 0.0f, "The flip book frame (0 = first), a curve over the particle's age animates it"),
			}, "Flip book frame (the sprite renderer's Frames: Module)", true });
			m.push_back({ ModuleType::Acceleration, "Acceleration", Stage::Update, {
				Vector3("Acceleration", 0.0f, 0.0f, 0.0f, "m/s^2"),
				Float("Gravity", 0.0f, "Share of the world's gravity (9.81 down)"),
				Flag("World Space", true, "The acceleration is in world space, not the object's"),
			}, "Constant force", false });
			m.push_back({ ModuleType::Drag, "Drag", Stage::Update, {
				Float("Drag", 0.5f, "Share of the speed lost per second"),
			}, "Slows particles down", false });
			m.push_back({ ModuleType::VelocityOverLife, "Velocity Over Life", Stage::Update, {
				Vector3("Velocity", 1.0f, 1.0f, 1.0f, "Multiplies, replaces or adds to the velocity"),
				Choice("Mode", 0, LifeModeNames, "How the value is applied"),
			}, "Velocity changed over the particle's life", false });
			m.push_back({ ModuleType::ColorOverLife, "Color Over Life", Stage::Update, {
				Color("Color", Vec(1.0f, 1.0f, 1.0f, 1.0f), "Multiplies or replaces the starting color (linear, above 1 glows)"),
				Choice("Mode", 0, LifeModeNames, "How the value is applied"),
			}, "Color and alpha over the particle's life", false });
			m.push_back({ ModuleType::SizeOverLife, "Size Over Life", Stage::Update, {
				Vector2("Size", 1.0f, 1.0f, "Width and length: multiplies or replaces the starting size"),
				Choice("Mode", 0, LifeModeNames, "How the value is applied"),
			}, "Size over the particle's life", false });
			m.push_back({ ModuleType::SizeBySpeed, "Size By Speed", Stage::Update, {
				Vector2("Scale", 0.0f, 0.1f, "Size multiplier per m/s (width, length)"),
				Vector2("Max Scale", 1.0f, 4.0f, "The largest multiplier"),
			}, "Faster particles get bigger or longer (streaks)", true });
			m.push_back({ ModuleType::RotationRateOverLife, "Rotation Rate Over Life", Stage::Update, {
				Float("Multiplier", 1.0f, "Multiplies the starting rotation rate"),
			}, "Spin over the particle's life", true });
			m.push_back({ ModuleType::CurlNoise, "Curl Noise", Stage::Update, {
				Float("Strength", 1.0f, "Push of the swirls (m/s^2)"),
				Float("Scale", 1.0f, "Size of a swirl in meters"),
				Float("Pull", 0.0f, "How hard the velocity is pulled to the swirl's flow per second (Unreal vector field tightness)"),
				Float("Speed", 0.5f, "How fast the field changes over time"),
			}, "Swirling motion (turbulence, vector fields)", false });
			m.push_back({ ModuleType::Orbit, "Orbit", Stage::Update, {
				Vector3("Offset", 0.0f, 0.0f, 0.0f, "Distance from the particle's path (meters)"),
				Vector3("Rate", 0.0f, 1.0f, 0.0f, "Turns per second about each axis"),
			}, "Particles circle around their path", false });
			m.push_back({ ModuleType::PointAttractor, "Point Attractor", Stage::Update, {
				Vector3("Position", 0.0f, 0.0f, 0.0f, "In the object's space"),
				Float("Strength", 5.0f, "m/s^2 towards the point, negative pushes away"),
				Float("Radius", 5.0f, "No effect further away"),
			}, "Pulls particles to a point", false });
			m.push_back({ ModuleType::Collision, "Collision", Stage::Update, {
				Float("Bounce", 0.3f, "Share of the speed kept off the surface"),
				Float("Friction", 0.0f, "Share of the sliding speed lost per hit"),
				Choice("Response", 0, ResponseNames, "What a hit does"),
				Integer("Max Collisions", 0, "After this many hits the particle dies, 0 = no limit"),
				Float("Life Loss", 0.0f, "Share of the lifetime taken by each hit"),
			}, "Bounces off the world (physics ray casts, world space only)", true });
			m.push_back({ ModuleType::DynamicParameters, "Dynamic Parameters", Stage::Update, {
				Color("Values", Vec(0.0f, 0.0f, 0.0f, 0.0f), "Four numbers handed to the particle's material"),
			}, "Values for shader materials", true });
			m.push_back({ ModuleType::SpriteRenderer, "Sprite Renderer", Stage::Render, {
				File("Texture", "The card's image (alpha is its shape), none = a soft dot"),
				Choice("Blend", 0, BlendNames, "Transparent covers by alpha, Additive adds light, Opaque is alpha cut, lit like meshes and casts shadows"),
				Choice("Facing", 0, FacingNames, "How cards turn"),
				Integer("Columns", 1, "Flip book columns"),
				Integer("Rows", 1, "Flip book rows"),
				Integer("Frames", 0, "Frames used, 0 = columns x rows"),
				Choice("Frames From", 1, FrameModeNames, "Module: the Sub UV module's frame. Over Lifetime: plays over the life (Cycles times). Random: one frame per particle"),
				Float("Cycles", 1.0f, "Over Lifetime: times the flip book plays"),
				Flag("Blend Frames", false, "Cross fades each frame into the next"),
				Flag("Lit", false, "Shaded by the scene's lights and sky (Transparent)"),
				Float("Translucency", 0.5f, "Lit: light passing through from behind"),
				Float("Soft Distance", 0.3f, "Fades where cards cut into geometry (meters), 0 = off"),
				Float("Alpha Cutoff", 0.5f, "Opaque: alpha below this is cut away"),
				Float("Roughness", 0.8f, "Opaque: surface roughness"),
				Float("Texture Curve", 1.0f, "The texture's color is raised to 2.2 x this (2 for HDR flip books baked from Unreal)"),
				Flag("Sort Back To Front", true, "Transparent: far particles drawn first"),
				File("Material", "A .material with a particle shader (includes SpectralParticle.hlsli): draws the cards instead of the texture"),
				Choice("Shape", 0, CardShapeNames, "Without a texture: Soft Circle fades towards the edge, Square is solid, Soft Left / Right fades only towards the left and right edges (a vertical bar), Soft Top / Bottom only towards the top and bottom (a horizontal band)"),
			}, "Draws particles as cards", false });
			m.push_back({ ModuleType::RibbonRenderer, "Ribbon Renderer", Stage::Render, {
				File("Texture", "Along the ribbon (u) and across it (v)"),
				Choice("Blend", 0, BlendNames, "Transparent covers by alpha, Additive adds light, Opaque is alpha cut (the shape or the texture's alpha at 0.5), lit like meshes and casts shadows"),
				Float("Width", 1.0f, "Multiplies the particles' width"),
				Choice("UV", 0, RibbonUVNames, "Stretch: the texture once over the ribbon. Tile: repeats every Tile Length"),
				Float("Tile Length", 1.0f, "Tile: meters per repeat"),
				Flag("Lit", false, "Shaded by the scene's lights and sky"),
				Float("Translucency", 0.5f, "Lit: light passing through from behind"),
				Float("Soft Distance", 0.0f, "Fades where it cuts into geometry (meters)"),
				Float("Texture Curve", 1.0f, "The texture's color is raised to 2.2 x this"),
				File("Material", "A .material with a particle shader (includes SpectralParticle.hlsli): draws the ribbon instead of the texture"),
				Float("Min Pixel Width", 2.0f, "Never drawn thinner than this on screen (pixels), fainter instead: a thin trail far away stays a line instead of breaking into dashes. 0 = off"),
				Choice("Shape", 0, CardShapeNames, "Without a texture, over the ribbon (left / right = its ends, top / bottom = its edges): Soft Circle fades towards the ends and the edges, Square is solid, Soft Left / Right fades towards the ends only, Soft Top / Bottom towards the edges only"),
			}, "Connects the particles into a strip in spawn order: trails, ribbons (one per source particle with Spawn From Emitter's Trail)", false });
			m.push_back({ ModuleType::MeshRenderer, "Mesh Renderer", Stage::Render, {
				File("Model", "The model drawn for every particle (a .model file)"),
				File("Material", "Replaces the model's materials, none = the model's own"),
				Choice("Facing", 0, MeshFacingNames, "Tumble: turns about the particle's random axis. Velocity: its up axis along the motion. Fixed: the object's orientation turned by the particle's angle"),
				Vector3("Scale", 1.0f, 1.0f, 1.0f, "Multiplies the particle's width"),
			}, "Draws a model per particle (debris, rocks), lit and with shadows like meshes", false });
			m.push_back({ ModuleType::LightRenderer, "Light Renderer", Stage::Render, {
				Color("Color", Vec(1.0f, 1.0f, 1.0f, 1.0f), "Multiplies the particle's color"),
				Float("Radius", 4.0f, "Where the light ends, in particle widths"),
				Float("Intensity", 1.0f, "Brightness at 1 m (falls off with the distance squared), times the particle's alpha"),
				Float("Fraction", 1.0f, "Share of the particles that get a light"),
				Integer("Max Lights", 8, "At most this many lights (the scene draws 50 in all)"),
			}, "Point lights on particles (fire glow, sparks lighting the ground)", false });
			m.push_back({ ModuleType::SpawnFromEmitter, "Spawn From Emitter", Stage::Spawn, {
				File("Source", "The emitter whose particles spawn these (its name)"),
				Choice("Event", 0, SourceEventNames, "Per Second: continuously from every living source particle. On Spawn / Death / Collision: when it happens"),
				Float("Count", 10.0f, "Per second per source particle, or per event"),
				Float("Inherit Velocity", 0.0f, "Share of the source particle's velocity"),
				Flag("Trail", false, "Every source particle gets its own ribbon (with a Ribbon Renderer)"),
			}, "Particles where another emitter's particles are: trails, splashes on hits, debris on death", false });
			m.push_back({ ModuleType::LocationFromEmitter, "Location From Emitter", Stage::Initialize, {
				File("Source", "The emitter whose particles give the positions (its name)"),
				Float("Inherit Velocity", 0.0f, "Share of the source particle's velocity", Input::EmitterAge),
			}, "Starts at a random living particle of another emitter", true });
			return m;
		}

		Json VectorJson(const Math::Vector4& v, int components)
		{
			if (components <= 1)
			{
				return Json(v.x);
			}
			Json::Array array;
			for (int i = 0; i < components; i++)
			{
				array.push_back(Json(Component(v, i)));
			}
			return Json(array);
		}

		Math::Vector4 ReadVector(const rapidjson::Value& json, const Math::Vector4& fallback)
		{
			Math::Vector4 v = fallback;
			if (json.IsNumber())
			{
				const float x = json.GetFloat();
				return Math::Vector4(x, x, x, x);
			}
			if (json.IsArray())
			{
				for (rapidjson::SizeType i = 0; i < json.Size() && i < 4; i++)
				{
					if (json[i].IsNumber())
					{
						Component(v, static_cast<int>(i)) = json[i].GetFloat();
					}
				}
			}
			return v;
		}

		template<size_t N>
		int IndexOf(const std::string& name, const char* const (&names)[N], int fallback)
		{
			for (size_t i = 0; i < N; i++)
			{
				if (name == names[i])
				{
					return static_cast<int>(i);
				}
			}
			return fallback;
		}

		int IndexOf(const std::string& name, const char* const* names, int count, int fallback)
		{
			for (int i = 0; i < count; i++)
			{
				if (name == names[i])
				{
					return i;
				}
			}
			return fallback;
		}

		Json CurveJson(const Curve& curve, int components)
		{
			Json::Array keys;
			for (const Key& key : curve.Keys)
			{
				Json::Object k;
				k.emplace("T", Json(key.Time));
				k.emplace("V", VectorJson(key.Value, components));
				if (key.Interpolation != Interp::Linear)
				{
					k.emplace("I", Json(InterpNames[static_cast<int>(key.Interpolation)]));
				}
				if (key.Interpolation == Interp::Cubic)
				{
					k.emplace("In", VectorJson(key.ArriveTangent, components));
					k.emplace("Out", VectorJson(key.LeaveTangent, components));
				}
				keys.push_back(Json(k));
			}
			return Json(keys);
		}

		void ReadCurve(const rapidjson::Value& json, Curve& curve)
		{
			curve.Keys.clear();
			if (!json.IsArray())
			{
				return;
			}
			for (const rapidjson::Value& k : json.GetArray())
			{
				if (!k.IsObject())
				{
					continue;
				}
				Key key;
				if (k.HasMember("T") && k["T"].IsNumber())
				{
					key.Time = k["T"].GetFloat();
				}
				if (k.HasMember("V"))
				{
					key.Value = ReadVector(k["V"], key.Value);
				}
				if (k.HasMember("I") && k["I"].IsString())
				{
					key.Interpolation = static_cast<Interp>(IndexOf(k["I"].GetString(), InterpNames, 0));
				}
				if (k.HasMember("In"))
				{
					key.ArriveTangent = ReadVector(k["In"], key.ArriveTangent);
				}
				if (k.HasMember("Out"))
				{
					key.LeaveTangent = ReadVector(k["Out"], key.LeaveTangent);
				}
				curve.Keys.push_back(key);
			}
			curve.Sort();
			curve.UpdateTangents();
		}
	}

	// ------------------------------------------------------------------ curves and values
	void Curve::Sort()
	{
		std::stable_sort(Keys.begin(), Keys.end(), [](const Key& a, const Key& b) { return a.Time < b.Time; });
	}

	void Curve::UpdateTangents()
	{
		for (size_t i = 0; i < Keys.size(); i++)
		{
			Key& key = Keys[i];
			if (key.Interpolation != Interp::Smooth)
			{
				continue;
			}
			// Catmull-Rom slopes, flat at the ends
			Math::Vector4 slope(0.0f, 0.0f, 0.0f, 0.0f);
			if (i > 0 && i + 1 < Keys.size())
			{
				const float span = Keys[i + 1].Time - Keys[i - 1].Time;
				if (span > 1e-6f)
				{
					for (int c = 0; c < 4; c++)
					{
						Component(slope, c) = (Component(Keys[i + 1].Value, c) - Component(Keys[i - 1].Value, c)) / span;
					}
				}
			}
			key.ArriveTangent = slope;
			key.LeaveTangent = slope;
		}
	}

	Math::Vector4 Curve::Evaluate(float time) const
	{
		if (Keys.empty())
		{
			return Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f);
		}
		if (Keys.size() == 1 || time <= Keys.front().Time)
		{
			return Keys.front().Value;
		}
		if (time >= Keys.back().Time)
		{
			return Keys.back().Value;
		}
		// The segment holding the time
		size_t i = 0;
		size_t low = 0, high = Keys.size() - 1;
		while (high - low > 1)
		{
			const size_t middle = (low + high) / 2;
			if (Keys[middle].Time <= time)
			{
				low = middle;
			}
			else
			{
				high = middle;
			}
		}
		i = low;
		const Key& a = Keys[i];
		const Key& b = Keys[i + 1];
		const float span = b.Time - a.Time;
		if (span <= 1e-9f || a.Interpolation == Interp::Step)
		{
			return a.Value;
		}
		const float t = (time - a.Time) / span;
		Math::Vector4 result;
		if (a.Interpolation == Interp::Linear)
		{
			for (int c = 0; c < 4; c++)
			{
				Component(result, c) = Component(a.Value, c) + (Component(b.Value, c) - Component(a.Value, c)) * t;
			}
			return result;
		}
		// Hermite with the slopes scaled to the segment (Smooth keys have theirs from UpdateTangents). The end key's
		// arrive slope is used as long as it is smooth or cubic, a linear end key arrives in a straight line
		const float t2 = t * t, t3 = t2 * t;
		const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
		const float h10 = t3 - 2.0f * t2 + t;
		const float h01 = -2.0f * t3 + 3.0f * t2;
		const float h11 = t3 - t2;
		for (int c = 0; c < 4; c++)
		{
			const float va = Component(a.Value, c), vb = Component(b.Value, c);
			const float out = Component(a.LeaveTangent, c);
			const float in = b.Interpolation == Interp::Linear || b.Interpolation == Interp::Step ? (vb - va) / span : Component(b.ArriveTangent, c);
			Component(result, c) = h00 * va + h10 * span * out + h01 * vb + h11 * span * in;
		}
		return result;
	}

	Value Value::Constant(const Math::Vector4& value)
	{
		Value v;
		v.A = value;
		v.B = value;
		return v;
	}

	Json Value::Save(int components) const
	{
		if (ValueMode == Mode::Constant)
		{
			return VectorJson(A, components);
		}
		Json::Object object;
		object.emplace("Mode", Json(ModeNames[static_cast<int>(ValueMode)]));
		switch (ValueMode)
		{
		case Mode::Random:
			object.emplace("A", VectorJson(A, components));
			object.emplace("B", VectorJson(B, components));
			break;
		case Mode::Curve:
		case Mode::RandomCurve:
			object.emplace("Input", Json(InputNames[static_cast<int>(CurveInput)]));
			if (InputMin != 0.0f || InputMax != 1.0f)
			{
				object.emplace("Range", Json(Json::Array{ Json(InputMin), Json(InputMax) }));
			}
			object.emplace("Keys", CurveJson(CurveA, components));
			if (ValueMode == Mode::RandomCurve)
			{
				object.emplace("KeysB", CurveJson(CurveB, components));
			}
			if (CurveInput == Input::User)
			{
				object.emplace("Parameter", Json(Parameter));
			}
			break;
		case Mode::Parameter:
			object.emplace("Parameter", Json(Parameter));
			break;
		default:
			break;
		}
		if (!Uniform && components > 1 && (ValueMode == Mode::Random || ValueMode == Mode::RandomCurve))
		{
			object.emplace("Uniform", Json(false));
		}
		return Json(object);
	}

	void Value::Load(const rapidjson::Value& json)
	{
		if (!json.IsObject())
		{
			ValueMode = Mode::Constant;
			A = ReadVector(json, A);
			B = A;
			return;
		}
		if (json.HasMember("Mode") && json["Mode"].IsString())
		{
			ValueMode = static_cast<Mode>(IndexOf(json["Mode"].GetString(), ModeNames, 0));
		}
		if (json.HasMember("A"))
		{
			A = ReadVector(json["A"], A);
		}
		B = A;
		if (json.HasMember("B"))
		{
			B = ReadVector(json["B"], B);
		}
		if (json.HasMember("Input") && json["Input"].IsString())
		{
			CurveInput = static_cast<Input>(IndexOf(json["Input"].GetString(), InputNames, 0));
		}
		if (json.HasMember("Range") && json["Range"].IsArray() && json["Range"].Size() == 2)
		{
			InputMin = json["Range"][0].GetFloat();
			InputMax = json["Range"][1].GetFloat();
		}
		if (json.HasMember("Keys"))
		{
			ReadCurve(json["Keys"], CurveA);
		}
		if (json.HasMember("KeysB"))
		{
			ReadCurve(json["KeysB"], CurveB);
		}
		if (json.HasMember("Parameter") && json["Parameter"].IsString())
		{
			Parameter = json["Parameter"].GetString();
		}
		if (json.HasMember("Uniform") && json["Uniform"].IsBool())
		{
			Uniform = json["Uniform"].GetBool();
		}
	}

	float Hash01(uint32_t seed, uint32_t slot)
	{
		uint32_t h = seed * 0x9E3779B1u ^ (slot + 0x7F4A7C15u) * 0x85EBCA77u;
		h ^= h >> 16;
		h *= 0x7FEB352Du;
		h ^= h >> 15;
		h *= 0x846CA68Bu;
		h ^= h >> 16;
		return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f;
	}

	Math::Vector4 Evaluate(const Value& value, const Context& context, uint32_t slot)
	{
		switch (value.ValueMode)
		{
		case Mode::Constant:
			return value.A;
		case Mode::Random:
		{
			Math::Vector4 result;
			const float shared = Hash01(context.Seed, slot * 8u);
			for (int c = 0; c < 4; c++)
			{
				const float r = value.Uniform ? shared : Hash01(context.Seed, slot * 8u + static_cast<uint32_t>(c));
				Component(result, c) = Component(value.A, c) + (Component(value.B, c) - Component(value.A, c)) * r;
			}
			return result;
		}
		case Mode::Curve:
		case Mode::RandomCurve:
		{
			float x = 0.0f;
			switch (value.CurveInput)
			{
			case Input::ParticleAge: x = context.ParticleAge; break;
			case Input::EmitterAge: x = context.EmitterAge; break;
			case Input::EffectTime: x = context.EffectTime; break;
			case Input::Speed: x = context.Speed; break;
			case Input::Size: x = context.Size; break;
			case Input::CameraDistance: x = context.CameraDistance; break;
			case Input::Random: x = Hash01(context.Seed, slot * 8u + 5u); break;
			case Input::User:
				if (context.Parameters)
				{
					auto it = context.Parameters->find(value.Parameter);
					x = it != context.Parameters->end() ? it->second.x : 0.0f;
				}
				break;
			default: break;
			}
			const float span = value.InputMax - value.InputMin;
			const float time = std::abs(span) > 1e-9f ? (x - value.InputMin) / span : 0.0f;
			const Math::Vector4 a = value.CurveA.Evaluate(time);
			if (value.ValueMode == Mode::Curve)
			{
				return a;
			}
			const Math::Vector4 b = value.CurveB.Evaluate(time);
			Math::Vector4 result;
			const float shared = Hash01(context.Seed, slot * 8u);
			for (int c = 0; c < 4; c++)
			{
				const float r = value.Uniform ? shared : Hash01(context.Seed, slot * 8u + static_cast<uint32_t>(c));
				Component(result, c) = Component(a, c) + (Component(b, c) - Component(a, c)) * r;
			}
			return result;
		}
		case Mode::Parameter:
			if (context.Parameters)
			{
				auto it = context.Parameters->find(value.Parameter);
				if (it != context.Parameters->end())
				{
					return it->second;
				}
			}
			return value.A;
		default:
			return value.A;
		}
	}

	// ------------------------------------------------------------------ modules
	const std::vector<ModuleInfo>& GetModuleInfos()
	{
		static const std::vector<ModuleInfo> infos = BuildModules();
		return infos;
	}

	const ModuleInfo& GetModuleInfo(ModuleType type)
	{
		return GetModuleInfos()[static_cast<size_t>(type)];
	}

	bool ModuleTypeFromName(const std::string& name, ModuleType& type)
	{
		for (const ModuleInfo& info : GetModuleInfos())
		{
			if (name == info.Name)
			{
				type = info.Type;
				return true;
			}
		}
		return false;
	}

	Module Module::Create(ModuleType type)
	{
		Module module;
		module.Type = type;
		for (const ParamInfo& info : GetModuleInfo(type).Params)
		{
			Param param;
			if (info.Kind == ParamKind::Value)
			{
				param.V = Value::Constant(info.Default);
				param.V.CurveInput = info.DefaultInput;
			}
			else
			{
				param.Option = static_cast<int>(info.Default.x);
			}
			module.Params.push_back(param);
		}
		return module;
	}

	Json Module::Save() const
	{
		Json::Object object;
		const ModuleInfo& info = Info();
		object.emplace("Type", Json(info.Name));
		if (!Enabled)
		{
			object.emplace("Enabled", Json(false));
		}
		for (size_t i = 0; i < info.Params.size() && i < Params.size(); i++)
		{
			const ParamInfo& p = info.Params[i];
			switch (p.Kind)
			{
			case ParamKind::Value: object.emplace(p.Name, Params[i].V.Save(p.Components)); break;
			case ParamKind::Bool: object.emplace(p.Name, Json(Params[i].Option != 0)); break;
			case ParamKind::Int: object.emplace(p.Name, Json(Params[i].Option)); break;
			case ParamKind::Enum: object.emplace(p.Name, Json(p.EnumNames[std::clamp(Params[i].Option, 0, p.EnumCount - 1)])); break;
			case ParamKind::Text: object.emplace(p.Name, Json(Params[i].Text)); break;
			}
		}
		return Json(object);
	}

	bool Module::Load(const rapidjson::Value& json)
	{
		if (!json.IsObject() || !json.HasMember("Type") || !json["Type"].IsString())
		{
			return false;
		}
		ModuleType type;
		if (!ModuleTypeFromName(json["Type"].GetString(), type))
		{
			Logger::Warning("Effect module {} is unknown, left out", json["Type"].GetString());
			return false;
		}
		*this = Create(type);
		if (json.HasMember("Enabled") && json["Enabled"].IsBool())
		{
			Enabled = json["Enabled"].GetBool();
		}
		const ModuleInfo& info = Info();
		for (size_t i = 0; i < info.Params.size(); i++)
		{
			const ParamInfo& p = info.Params[i];
			if (!json.HasMember(p.Name))
			{
				continue;
			}
			const rapidjson::Value& v = json[p.Name];
			switch (p.Kind)
			{
			case ParamKind::Value:
				Params[i].V.Load(v);
				break;
			case ParamKind::Bool:
				if (v.IsBool()) Params[i].Option = v.GetBool() ? 1 : 0;
				break;
			case ParamKind::Int:
				if (v.IsNumber()) Params[i].Option = v.IsInt() ? v.GetInt() : static_cast<int>(v.GetFloat());
				break;
			case ParamKind::Enum:
				if (v.IsString()) Params[i].Option = IndexOf(v.GetString(), p.EnumNames, p.EnumCount, Params[i].Option);
				else if (v.IsInt()) Params[i].Option = std::clamp(v.GetInt(), 0, p.EnumCount - 1);
				break;
			case ParamKind::Text:
				if (v.IsString()) Params[i].Text = v.GetString();
				break;
			}
		}
		return true;
	}

	Json Emitter::Save() const
	{
		Json::Object object;
		object.emplace("Name", Json(Name));
		if (!Enabled)
		{
			object.emplace("Enabled", Json(false));
		}
		object.emplace("Properties", Properties.Save());
		Json::Array modules;
		for (const Module& module : Modules)
		{
			modules.push_back(module.Save());
		}
		object.emplace("Modules", Json(modules));
		Json::Array renderers;
		for (const Module& renderer : Renderers)
		{
			renderers.push_back(renderer.Save());
		}
		object.emplace("Renderers", Json(renderers));
		return Json(object);
	}

	void Emitter::Load(const rapidjson::Value& json)
	{
		if (json.HasMember("Name") && json["Name"].IsString())
		{
			Name = json["Name"].GetString();
		}
		if (json.HasMember("Enabled") && json["Enabled"].IsBool())
		{
			Enabled = json["Enabled"].GetBool();
		}
		if (json.HasMember("Properties"))
		{
			Module properties;
			if (properties.Load(json["Properties"]) && properties.Type == ModuleType::EmitterProperties)
			{
				Properties = properties;
			}
		}
		Modules.clear();
		if (json.HasMember("Modules") && json["Modules"].IsArray())
		{
			for (const rapidjson::Value& m : json["Modules"].GetArray())
			{
				Module module;
				if (module.Load(m) && module.Info().ModuleStage != Stage::Render && module.Info().ModuleStage != Stage::Emitter)
				{
					Modules.push_back(module);
				}
			}
		}
		Renderers.clear();
		if (json.HasMember("Renderers") && json["Renderers"].IsArray())
		{
			for (const rapidjson::Value& m : json["Renderers"].GetArray())
			{
				Module module;
				if (module.Load(m) && module.Info().ModuleStage == Stage::Render)
				{
					Renderers.push_back(module);
				}
			}
		}
	}
}

// ---------------------------------------------------------------------- asset
Json EffectAsset::ToJson() const
{
	Json::Object object;
	object.emplace("Version", Json(1));
	Json::Array parameters;
	for (const Fx::UserParameter& p : Parameters)
	{
		Json::Object parameter;
		parameter.emplace("Name", Json(p.Name));
		parameter.emplace("Value", Json(Json::Array{ Json(p.Default.x), Json(p.Default.y), Json(p.Default.z), Json(p.Default.w) }));
		parameters.push_back(Json(parameter));
	}
	object.emplace("Parameters", Json(parameters));
	object.emplace("Sorting", Json(SortingName(ParticleSorting)));
	Json::Array emitters;
	for (const Fx::Emitter& emitter : Emitters)
	{
		emitters.push_back(emitter.Save());
	}
	object.emplace("Emitters", Json(emitters));
	return Json(object);
}

const char* EffectAsset::SortingName(Sorting sorting)
{
	static const char* const names[] = { "Per Emitter", "Particles", "Particle Spheres" };
	return names[std::min(static_cast<int>(sorting), static_cast<int>(Sorting::Count) - 1)];
}

void EffectAsset::FromJson(const rapidjson::Value& json)
{
	Emitters.clear();
	Parameters.clear();
	ParticleSorting = Sorting::Particles;
	if (json.HasMember("Sorting") && json["Sorting"].IsString())
	{
		for (int i = 0; i < static_cast<int>(Sorting::Count); i++)
		{
			if (std::string(json["Sorting"].GetString()) == SortingName(static_cast<Sorting>(i)))
			{
				ParticleSorting = static_cast<Sorting>(i);
			}
		}
	}
	if (json.HasMember("Parameters") && json["Parameters"].IsArray())
	{
		for (const rapidjson::Value& p : json["Parameters"].GetArray())
		{
			if (!p.IsObject() || !p.HasMember("Name") || !p["Name"].IsString())
			{
				continue;
			}
			Fx::UserParameter parameter;
			parameter.Name = p["Name"].GetString();
			if (p.HasMember("Value") && p["Value"].IsArray())
			{
				float* v = &parameter.Default.x;
				for (rapidjson::SizeType i = 0; i < p["Value"].Size() && i < 4; i++)
				{
					if (p["Value"][i].IsNumber())
					{
						v[i] = p["Value"][i].GetFloat();
					}
				}
			}
			Parameters.push_back(parameter);
		}
	}
	if (json.HasMember("Emitters") && json["Emitters"].IsArray())
	{
		for (const rapidjson::Value& e : json["Emitters"].GetArray())
		{
			if (e.IsObject())
			{
				Fx::Emitter emitter;
				emitter.Load(e);
				Emitters.push_back(emitter);
			}
		}
	}
	m_version++;
}

bool EffectAsset::Load(const std::filesystem::path& file)
{
	std::ifstream stream(file);
	if (!stream)
	{
		Logger::Error("Could not open effect {}", file.string());
		return false;
	}
	rapidjson::IStreamWrapper wrapper(stream);
	rapidjson::Document document;
	document.ParseStream(wrapper);
	if (document.HasParseError() || !document.IsObject())
	{
		Logger::Error("Effect {} is not valid json", file.string());
		return false;
	}
	FromJson(document);
	SetPath(file);
	return true;
}

void EffectAsset::Save()
{
	if (m_path.empty())
	{
		Logger::Error("Effect {} has no file to save to", m_filename);
		return;
	}
	Json::Serialize(ToJson(), m_path);
	SetSaved();
}

// ---------------------------------------------------------------------- templates
namespace Fx
{
	const std::vector<EmitterTemplate>& GetEmitterTemplates()
	{
		// Written like effect files (Docs/Particles.md), raw strings stay under MSVC's 16 KB literal limit
		static const std::vector<EmitterTemplate> templates = {
			{ "Empty", R"({"Name": "Emitter", "Modules": [{"Type": "Spawn Rate"}, {"Type": "Lifetime"}, {"Type": "Velocity"}, {"Type": "Initial Size"}],
				"Renderers": [{"Type": "Sprite Renderer"}]})" },
			{ "Puffs", R"({"Name": "Puffs", "Modules": [
				{"Type": "Spawn Rate", "Rate": 10},
				{"Type": "Lifetime", "Lifetime": {"Mode": "Random", "A": 1.5, "B": 2.5}},
				{"Type": "Shape Location", "Shape": "Sphere", "Size": [0.2, 0.2, 0.2]},
				{"Type": "Cone Velocity", "Angle": 15, "Speed": 1.5},
				{"Type": "Initial Size", "Size": {"Mode": "Random", "A": [0.3, 0.3], "B": [0.5, 0.5]}},
				{"Type": "Initial Rotation", "Angle": {"Mode": "Random", "A": 0, "B": 360}},
				{"Type": "Initial Color"},
				{"Type": "Drag", "Drag": 0.5},
				{"Type": "Color Over Life", "Color": {"Mode": "Curve", "Keys": [{"T": 0, "V": [1, 1, 1, 0]}, {"T": 0.2, "V": [1, 1, 1, 1], "I": "Smooth"}, {"T": 1, "V": [1, 1, 1, 0]}]}},
				{"Type": "Size Over Life", "Size": {"Mode": "Curve", "Keys": [{"T": 0, "V": [0.6, 0.6]}, {"T": 1, "V": [1.6, 1.6]}]}}],
				"Renderers": [{"Type": "Sprite Renderer"}]})" },
			{ "Smoke", R"({"Name": "Smoke", "Properties": {"Type": "Emitter", "Prewarm": true}, "Modules": [
				{"Type": "Spawn Rate", "Rate": 8},
				{"Type": "Lifetime", "Lifetime": {"Mode": "Random", "A": 4, "B": 6}},
				{"Type": "Shape Location", "Shape": "Sphere", "Size": [0.3, 0.3, 0.3]},
				{"Type": "Cone Velocity", "Angle": 15, "Speed": {"Mode": "Random", "A": 0.5, "B": 0.9}},
				{"Type": "Initial Size", "Size": {"Mode": "Random", "A": [0.8, 0.8], "B": [1.2, 1.2]}},
				{"Type": "Initial Rotation", "Angle": {"Mode": "Random", "A": 0, "B": 360}, "Rotation Rate": {"Mode": "Random", "A": -20, "B": 20}},
				{"Type": "Initial Color", "Color": [0.4, 0.4, 0.4, 1]},
				{"Type": "Acceleration", "Acceleration": [0.3, 0.2, 0]},
				{"Type": "Drag", "Drag": 0.3},
				{"Type": "Curl Noise", "Strength": 0.4, "Scale": 1.5},
				{"Type": "Color Over Life", "Color": {"Mode": "Curve", "Keys": [{"T": 0, "V": [1, 1, 1, 0]}, {"T": 0.15, "V": [1, 1, 1, 0.6], "I": "Smooth"}, {"T": 1, "V": [1, 1, 1, 0]}]}},
				{"Type": "Size Over Life", "Size": {"Mode": "Curve", "Keys": [{"T": 0, "V": [0.8, 0.8]}, {"T": 1, "V": [3.5, 3.5], "I": "Smooth"}]}}],
				"Renderers": [{"Type": "Sprite Renderer", "Lit": true, "Soft Distance": 0.5}]})" },
			{ "Fire", R"({"Name": "Fire", "Modules": [
				{"Type": "Spawn Rate", "Rate": 40},
				{"Type": "Lifetime", "Lifetime": {"Mode": "Random", "A": 0.6, "B": 1.1}},
				{"Type": "Shape Location", "Shape": "Cylinder", "Size": [0.25, 0.05, 0]},
				{"Type": "Cone Velocity", "Angle": 10, "Speed": {"Mode": "Random", "A": 0.8, "B": 1.6}},
				{"Type": "Initial Size", "Size": {"Mode": "Random", "A": [0.35, 0.35], "B": [0.6, 0.6]}},
				{"Type": "Initial Rotation", "Angle": {"Mode": "Random", "A": 0, "B": 360}, "Rotation Rate": {"Mode": "Random", "A": -30, "B": 30}},
				{"Type": "Initial Color", "Color": [1, 1, 1, 1]},
				{"Type": "Acceleration", "Gravity": -0.3},
				{"Type": "Curl Noise", "Strength": 1.0, "Scale": 0.4},
				{"Type": "Color Over Life", "Color": {"Mode": "Curve", "Keys": [{"T": 0, "V": [4, 3.4, 1.6, 0]}, {"T": 0.2, "V": [4, 1.8, 0.4, 1], "I": "Smooth"}, {"T": 1, "V": [1.4, 0.24, 0.05, 0]}]}},
				{"Type": "Size Over Life", "Size": {"Mode": "Curve", "Keys": [{"T": 0, "V": [1, 1]}, {"T": 1, "V": [0.3, 0.3]}]}}],
				"Renderers": [{"Type": "Sprite Renderer", "Blend": "Additive", "Soft Distance": 0.2}]})" },
			{ "Sparks", R"({"Name": "Sparks", "Modules": [
				{"Type": "Spawn Rate", "Rate": 30},
				{"Type": "Spawn Burst", "Count": 20},
				{"Type": "Lifetime", "Lifetime": {"Mode": "Random", "A": 0.5, "B": 1.2}},
				{"Type": "Cone Velocity", "Angle": 35, "Speed": {"Mode": "Random", "A": 3, "B": 7}},
				{"Type": "Initial Size", "Size": {"Mode": "Random", "A": [0.03, 0.03], "B": [0.05, 0.05]}},
				{"Type": "Initial Color", "Color": [8, 4.8, 1.6, 1]},
				{"Type": "Acceleration", "Gravity": 1},
				{"Type": "Drag", "Drag": 0.2},
				{"Type": "Size By Speed", "Scale": [0, 1.5], "Max Scale": [1, 6]},
				{"Type": "Color Over Life", "Color": {"Mode": "Curve", "Keys": [{"T": 0, "V": [1, 1, 1, 1]}, {"T": 1, "V": [0.6, 0.2, 0.05, 0]}]}},
				{"Type": "Collision", "Bounce": 0.4}],
				"Renderers": [{"Type": "Sprite Renderer", "Blend": "Additive", "Facing": "Velocity", "Soft Distance": 0}]})" },
			{ "Explosion Flash", R"({"Name": "Flash", "Properties": {"Type": "Emitter", "Loops": 1, "Duration": 0.1}, "Modules": [
				{"Type": "Spawn Burst", "Count": 1},
				{"Type": "Lifetime", "Lifetime": 0.15},
				{"Type": "Initial Size", "Size": [3, 3]},
				{"Type": "Initial Color", "Color": [20, 12, 5, 1]},
				{"Type": "Color Over Life", "Color": {"Mode": "Curve", "Keys": [{"T": 0, "V": [1, 1, 1, 1]}, {"T": 1, "V": [0, 0, 0, 0]}]}},
				{"Type": "Size Over Life", "Size": {"Mode": "Curve", "Keys": [{"T": 0, "V": [0.3, 0.3]}, {"T": 0.3, "V": [1, 1], "I": "Smooth"}, {"T": 1, "V": [1.2, 1.2]}]}}],
				"Renderers": [{"Type": "Sprite Renderer", "Blend": "Additive", "Soft Distance": 0.5}]})" },
			{ "Falling Leaves", R"({"Name": "Leaves", "Properties": {"Type": "Emitter", "Prewarm": true}, "Modules": [
				{"Type": "Spawn Rate", "Rate": 8},
				{"Type": "Lifetime", "Lifetime": {"Mode": "Random", "A": 6, "B": 9}},
				{"Type": "Shape Location", "Shape": "Box", "Size": [10, 0.5, 10]},
				{"Type": "Velocity", "Velocity": {"Mode": "Random", "A": [-0.2, -0.2, -0.2], "B": [0.2, 0, 0.2], "Uniform": false}},
				{"Type": "Initial Size", "Size": {"Mode": "Random", "A": [0.08, 0.08], "B": [0.14, 0.14]}},
				{"Type": "Initial Rotation", "Angle": {"Mode": "Random", "A": 0, "B": 360}, "Rotation Rate": {"Mode": "Random", "A": -240, "B": 240}},
				{"Type": "Initial Color", "Color": [0.55, 0.2, 0.02, 1]},
				{"Type": "Acceleration", "Gravity": 0.15},
				{"Type": "Drag", "Drag": 1},
				{"Type": "Curl Noise", "Strength": 1.2, "Scale": 2},
				{"Type": "Collision", "Bounce": 0},
				{"Type": "Color Over Life", "Color": {"Mode": "Curve", "Keys": [{"T": 0, "V": [1, 1, 1, 1]}, {"T": 0.85, "V": [1, 1, 1, 1]}, {"T": 1, "V": [1, 1, 1, 0]}]}}],
				"Renderers": [{"Type": "Sprite Renderer", "Blend": "Opaque", "Facing": "Tumble", "Translucency": 0.5, "Soft Distance": 0}]})" },
		};
		return templates;
	}

	Emitter CreateEmitter(const EmitterTemplate& emitterTemplate)
	{
		Emitter emitter;
		rapidjson::Document document;
		document.Parse(emitterTemplate.Json);
		if (!document.HasParseError() && document.IsObject())
		{
			emitter.Load(document);
		}
		else
		{
			Logger::Error("Emitter template {} is not valid json", emitterTemplate.Name);
		}
		return emitter;
	}
}
