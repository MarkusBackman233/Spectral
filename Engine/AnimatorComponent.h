#pragma once
#include "pch.h"
#include "Component.h"
#include "Matrix.h"
#include "AnimationClip.h"
#include <optional>

class Model;

// Plays animation clips on the skinned model of the owner's mesh component.
// The base layer plays a clip or a blend space (clips blended by one or two parameters, e.g. idle/walk/run by speed
// and direction). Layers on top of it play more clips or blend spaces, either replacing the pose (optionally only
// below a bone, e.g. reloading with the upper body) or added to it (aim offsets: the difference between a clip's
// pose and its first frame is added to whatever the base layer plays). Blend spaces and layers are set up by
// scripts and are not saved.
class AnimatorComponent : public Component
{
public:
	AnimatorComponent(GameObject* owner);
	AnimatorComponent(GameObject* owner, AnimatorComponent* animatorComponent);

	Component::Type GetComponentType() override { return Component::Type::Animator; };

	void Start() override;
	void Reset() override;
	void Update(float deltaTime) override;
	Json::Object SaveComponent() override;
	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
#endif // EDITOR

	// Animated transform of every skeleton node relative to its parent node.
	// Null when nothing plays and the model should be drawn in its bind pose
	const std::vector<Math::Matrix>* GetLocalPose(const Model& model);

	void AddClip(std::shared_ptr<AnimationClip> clip);
	const std::vector<std::shared_ptr<AnimationClip>>& GetClips() const { return m_clips; }

	// Clips are found by file name with or without the .anim extension, clips not in the list are loaded and added.
	// Asking for the clip that is already running keeps it going unless restart is set, a finished one shot always restarts
	bool Play(const std::string& clipName, bool restart = false);
	bool CrossFade(const std::string& clipName, float fadeSeconds, bool restart = false);
	// Plays the current clip again from the start
	void Restart();
	void Stop();
	bool IsPlaying() const { return m_playing; }
	// True when a clip that does not loop reached its end
	bool IsFinished() const;
	bool IsLayerClipFinished(const std::string& layer);
	// Name of the clip or blend space the base layer plays
	std::string GetCurrentClipName() const;

	// Multiplies the speed of every clip, the clip's own speed is stored in the .anim file
	void SetSpeed(float speed) { m_speed = speed; }
	float GetSpeed() const { return m_speed; }
	// Looping comes from the clip when it starts, this overrides it for the current playback only
	void SetLooping(bool looping) { m_base.Current.Looping = looping; }
	bool IsLooping() const { return m_base.Current.Looping; }
	void SetTime(float time);
	float GetTime() const;
	float GetDuration() const;

	// Blend spaces. The first clip added decides the dimensions: a y position makes it 2D.
	// The clips play in sync (they share a normalized time), so walk and run cycles of different length line up
	bool AddToBlendSpace(const std::string& blendSpace, const std::string& clipName, float x, std::optional<float> y);
	bool SetBlendSpaceValue(const std::string& blendSpace, float x, std::optional<float> y);
	// 2D only. "directional" (default) treats the position as a direction and speed (gradient bands in polar
	// coordinates, right for idle/walk/run in several directions), "cartesian" treats x and y as independent values
	bool SetBlendSpaceMode(const std::string& blendSpace, const std::string& mode);
	bool PlayBlendSpace(const std::string& blendSpace, float fadeSeconds);

	struct LayerOptions
	{
		float Weight = 1.0f;
		float FadeSeconds = 0.0f;
		bool Additive = false;
		std::string Reference; // Additive only: clip whose first frame is the zero pose, empty = the source's first frame
		std::string MaskBone;  // Only this bone and the nodes below it, empty = every node
		float Speed = 1.0f;
		std::optional<float> NormalizedTime;
		bool Restart = false;
	};
	// Plays a clip or blend space on a layer above the base layer. Layers are applied in the order they were first played.
	// Playing what the layer already plays only updates the options
	bool PlayLayer(const std::string& layer, const std::string& source, const LayerOptions& options);
	void StopLayer(const std::string& layer, float fadeSeconds);
	bool HasLayer(const std::string& layer) const;
	void SetLayerWeight(const std::string& layer, float weight, float fadeSeconds);
	float GetLayerWeight(const std::string& layer) const;
	void SetLayerSpeed(const std::string& layer, float speed);
	// 0 is the start of the layer's clip, 1 the end
	void SetLayerNormalizedTime(const std::string& layer, float normalizedTime);
	float GetLayerNormalizedTime(const std::string& layer) const;

	// Hit reactions: a push at a world position bends the closest bone and a few of its parents around their joints
	// in the direction of the force, then springs back. The force's length is roughly how fast (m/s) the hit point
	// is knocked away, e.g. bullet direction * 2. Added on top of whatever plays, also while nothing plays
	void AddHitReaction(const Math::Vector3& position, const Math::Vector3& force);
	bool HasHitReactions() const { return !m_reactions.empty(); }
	// Called by MeshComponent::UpdatePose: rotates the reacting bones of the local pose
	void ApplyHitReactions(const Model& model, std::vector<Math::Matrix>& localPose) const;

	struct HitReactionSettings
	{
		float Strength = 1.0f;   // Multiplies every force
		float Stiffness = 120.0f; // Spring pulling the bones back, higher = shorter and snappier
		float Damping = 0.45f;    // 1 = returns without overshooting, lower wobbles
		int Spread = 3;           // How many parents of the hit bone bend along (spine for a chest hit)
		float Falloff = 0.55f;    // Each parent bends this much of the bone below it
		float MaxAngle = 35.0f;   // Degrees, per bone
	};
	HitReactionSettings& GetHitReactionSettings() { return m_hitReaction; }

	// Blend space weights for a position, exposed for tests. Entries are positions, the result has one weight per entry
	static void ComputeBlendWeights1D(const std::vector<float>& positions, float value, std::vector<float>& weights);
	static void ComputeBlendWeights2D(const std::vector<std::pair<float, float>>& positions, float x, float y, bool directional, std::vector<float>& weights);

private:
	// What a layer plays: a clip (Clip >= 0) or a blend space (BlendSpace >= 0, Time is normalized 0..1 then)
	struct PlayState
	{
		int Clip = -1;
		int BlendSpace = -1;
		float Time = 0.0f;
		// Blend spaces: seconds played, the clock of the clips at the origin (idle, standing poses), which aren't synced
		float FreeTime = 0.0f;
		bool Looping = true;
		bool HasSource() const { return Clip >= 0 || BlendSpace >= 0; }
		bool SameSource(const PlayState& other) const { return Clip == other.Clip && BlendSpace == other.BlendSpace; }
	};

	// A source and the one it is fading from
	struct Track
	{
		PlayState Current;
		PlayState Previous;
		float FadeDuration = 0.0f;
		float FadeElapsed = 0.0f;
	};

	struct BlendSpaceEntry
	{
		int Clip = -1;
		float X = 0.0f;
		float Y = 0.0f;
		// Clips at the origin play at their own pace instead of sharing the moving clips' cycle. A 2 frame aim pose or
		// an 8 second idle would otherwise speed the walk cycle up to a vibration or slow it to slow motion
		bool IsSynced() const { return X != 0.0f || Y != 0.0f; }
	};

	struct BlendSpace
	{
		std::string Name;
		int Dimensions = 1;
		bool Directional = true;
		std::vector<BlendSpaceEntry> Entries;
		float X = 0.0f;
		float Y = 0.0f;
	};

	struct Layer
	{
		std::string Name;
		Track Playback;
		float Weight = 1.0f;
		float TargetWeight = 1.0f;
		float WeightRate = 0.0f; // Weight change per second while fading, 0 = not fading
		bool Stopping = false;
		bool Additive = false;
		int ReferenceClip = -1;
		float Speed = 1.0f;
		std::string MaskBone;
		std::vector<float> Mask;
		const Model* MaskModel = nullptr;
	};

	int FindClip(const std::string& clipName);
	int FindBlendSpace(const std::string& name) const;
	Layer* FindLayer(const std::string& name);
	const Layer* FindLayer(const std::string& name) const;
	// Finds a blend space first, then a clip
	bool FindSource(const std::string& name, PlayState& state);
	void StartSource(Track& track, const PlayState& source, float fadeSeconds, float speed);
	void PlayClip(int clipIndex, float fadeSeconds);

	void Advance(PlayState& state, float deltaTime) const;
	void AdvanceTrack(Track& track, float deltaTime) const;
	float GetSourceDuration(const PlayState& state) const;
	float GetSourceSpeed(const PlayState& state) const;
	const std::vector<float>& GetBlendWeights(const BlendSpace& blendSpace) const;
	// Cycles per second of the synced clips of a blend space (weighted by their share), 0 when only origin clips play
	float GetBlendSpaceRate(const BlendSpace& blendSpace, const std::vector<float>& weights) const;

	void EvaluatePose(const Model& model);
	void Sample(const PlayState& state, std::vector<NodeTransform>& pose);
	void SampleClipAt(int clipIndex, float time, std::vector<NodeTransform>& pose);
	void SampleTrack(const Track& track, std::vector<NodeTransform>& pose, std::vector<NodeTransform>& fadeScratch);
	void ApplyLayer(Layer& layer, const Model& model);
	const std::vector<int32_t>& GetChannelNodes(const AnimationClip* clip);
	void BindModel(const Model& model);
	void ClearRuntimeState();

	std::vector<std::shared_ptr<AnimationClip>> m_clips;
	int m_defaultClip = 0;
	float m_speed = 1.0f;
	bool m_playOnStart = true;

	bool m_playing = false;
	Track m_base;
	std::vector<BlendSpace> m_blendSpaces;
	std::vector<Layer> m_layers;

	// A bone bent by hits: rotation vector (axis * radians) in model space and its angular velocity
	struct BoneReaction
	{
		int32_t Node = -1;
		Math::Vector3 Angle;
		Math::Vector3 Velocity;
	};
	std::vector<BoneReaction> m_reactions;
	const Model* m_reactionModel = nullptr;
	HitReactionSettings m_hitReaction;
	void UpdateHitReactions(float deltaTime);

	struct InitialState
	{
		bool Valid = false;
		float Speed = 1.0f;
		size_t NumClips = 0;
	} m_initialState;

	// Cached for the model the pose was last evaluated for
	const Model* m_boundModel = nullptr;
	std::vector<NodeTransform> m_bindPose;
	std::unordered_map<const AnimationClip*, std::vector<int32_t>> m_channelNodes;
	std::vector<NodeTransform> m_pose;
	std::vector<NodeTransform> m_fadePose;
	std::vector<NodeTransform> m_layerPose;
	std::vector<NodeTransform> m_referencePose;
	std::vector<NodeTransform> m_blendClipPose;
	std::vector<NodeTransform> m_blendAccumulator;
	mutable std::vector<float> m_weightScratch;
	std::vector<Math::Matrix> m_localTransforms;
	bool m_poseDirty = true;

#ifdef EDITOR
	bool m_preview = false;
#endif // EDITOR
};
