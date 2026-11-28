#pragma once
#include "pch.h"
#include "LoadableResource.h"
#include "Vector3.h"
#include "Vector4.h"

// Local transform of a skeleton node, rotation is a quaternion stored as x y z w
struct NodeTransform
{
	Math::Vector3 Translation;
	Math::Vector4 Rotation;
	Math::Vector3 Scale;
};

class AnimationClip : public Resource
{
public:
	struct VectorKey
	{
		float Time;
		Math::Vector3 Value;
	};

	struct QuaternionKey
	{
		float Time;
		Math::Vector4 Value;
	};

	// Keys of a single skeleton node, matched to the model's nodes by name
	struct Channel
	{
		std::string NodeName;
		std::vector<VectorKey> Positions;
		std::vector<QuaternionKey> Rotations;
		std::vector<VectorKey> Scales;
	};

	ResourceType GetResourceType() override { return ResourceType::Animation; }
	static ResourceType StaticType() { return ResourceType::Animation; }
	bool Load(const std::filesystem::path& file) override;
	void Save() override;

	// Overwrites the parts of the transform the channel has keys for, time is in seconds
	void SampleChannel(size_t channelIndex, float time, NodeTransform& transform) const;

	float GetDuration() const { return m_duration; }
	const std::vector<Channel>& GetChannels() const { return m_channels; }

	// Playback settings of the clip, saved in the .anim file. The animator multiplies the speed by its own
	float GetSpeed() const { return m_speed; }
	void SetSpeed(float speed) { m_speed = speed; }
	bool IsLooping() const { return m_looping; }
	void SetLooping(bool looping) { m_looping = looping; }

	float m_duration = 0.0f;
	std::vector<Channel> m_channels;
	float m_speed = 1.0f;
	bool m_looping = true;
};
