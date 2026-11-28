#include "AnimationClip.h"
#include "IOManager.h"
#include <DirectXMath.h>

// 2: speed and looping
constexpr uint32_t AnimationFileVersion = 2;

namespace
{
	// Index of the last key at or before time, keys are sorted by time
	template<typename T>
	size_t FindKey(const std::vector<T>& keys, float time)
	{
		auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const T& key) { return t < key.Time; });
		return it == keys.begin() ? 0 : static_cast<size_t>(it - keys.begin()) - 1;
	}

	template<typename T>
	float KeyFraction(const T& from, const T& to, float time)
	{
		const float span = to.Time - from.Time;
		return span > 0.0f ? std::clamp((time - from.Time) / span, 0.0f, 1.0f) : 0.0f;
	}

	Math::Vector3 SampleVector(const std::vector<AnimationClip::VectorKey>& keys, float time)
	{
		const size_t index = FindKey(keys, time);
		if (index + 1 >= keys.size())
		{
			return keys[index].Value;
		}
		const auto& from = keys[index];
		const auto& to = keys[index + 1];
		const float fraction = KeyFraction(from, to, time);
		return Math::Vector3(
			from.Value.x + (to.Value.x - from.Value.x) * fraction,
			from.Value.y + (to.Value.y - from.Value.y) * fraction,
			from.Value.z + (to.Value.z - from.Value.z) * fraction);
	}

	Math::Vector4 SampleQuaternion(const std::vector<AnimationClip::QuaternionKey>& keys, float time)
	{
		const size_t index = FindKey(keys, time);
		if (index + 1 >= keys.size())
		{
			return keys[index].Value;
		}
		const auto& from = keys[index];
		const auto& to = keys[index + 1];
		DirectX::XMVECTOR q0 = DirectX::XMVectorSet(from.Value.x, from.Value.y, from.Value.z, from.Value.w);
		DirectX::XMVECTOR q1 = DirectX::XMVectorSet(to.Value.x, to.Value.y, to.Value.z, to.Value.w);
		DirectX::XMFLOAT4 result;
		DirectX::XMStoreFloat4(&result, DirectX::XMQuaternionSlerp(q0, q1, KeyFraction(from, to, time)));
		return Math::Vector4(result.x, result.y, result.z, result.w);
	}
}

bool AnimationClip::Load(const std::filesystem::path& file)
{
	m_path = file;
	ReadObject readObject(file);
	if (!readObject.GetFile().is_open())
	{
		return false;
	}

	uint32_t version = 0;
	readObject.Read(version);
	if (version < 1 || version > AnimationFileVersion)
	{
		Logger::Error("Unsupported animation version {} in {}", version, file.filename().string());
		return false;
	}

	readObject.Read(m_duration);
	if (version >= 2)
	{
		readObject.Read(m_speed);
		readObject.Read(m_looping);
	}
	uint32_t numChannels = 0;
	readObject.Read(numChannels);
	m_channels.resize(numChannels);
	for (auto& channel : m_channels)
	{
		readObject.Read(channel.NodeName);
		readObject.Read(channel.Positions);
		readObject.Read(channel.Rotations);
		readObject.Read(channel.Scales);
	}

	if (!readObject.GetFile())
	{
		Logger::Error("Animation {} is corrupt", file.filename().string());
		return false;
	}
	return true;
}

void AnimationClip::Save()
{
	WriteObject writeObject(m_path);
	writeObject.Write(AnimationFileVersion);
	writeObject.Write(m_duration);
	writeObject.Write(m_speed);
	writeObject.Write(m_looping);
	writeObject.Write(static_cast<uint32_t>(m_channels.size()));
	for (const auto& channel : m_channels)
	{
		writeObject.Write(channel.NodeName);
		writeObject.Write(channel.Positions);
		writeObject.Write(channel.Rotations);
		writeObject.Write(channel.Scales);
	}
}

void AnimationClip::SampleChannel(size_t channelIndex, float time, NodeTransform& transform) const
{
	const Channel& channel = m_channels[channelIndex];
	if (!channel.Positions.empty())
	{
		transform.Translation = SampleVector(channel.Positions, time);
	}
	if (!channel.Rotations.empty())
	{
		transform.Rotation = SampleQuaternion(channel.Rotations, time);
	}
	if (!channel.Scales.empty())
	{
		transform.Scale = SampleVector(channel.Scales, time);
	}
}
