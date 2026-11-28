#include "AnimatorComponent.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "Model.h"
#include "ResourceManager.h"
#include "StringUtils.h"
#include "DxMathUtils.h"
#include <DirectXMath.h>
#include <limits>
#ifdef EDITOR
#include "Editor.h"
#endif // EDITOR

namespace
{
	Math::Matrix ComposeTransform(const NodeTransform& transform)
	{
		using namespace DirectX;
		XMMATRIX matrix =
			XMMatrixScaling(transform.Scale.x, transform.Scale.y, transform.Scale.z) *
			XMMatrixRotationQuaternion(XMVectorSet(transform.Rotation.x, transform.Rotation.y, transform.Rotation.z, transform.Rotation.w)) *
			XMMatrixTranslation(transform.Translation.x, transform.Translation.y, transform.Translation.z);

		Math::Matrix result;
		XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(result.data), matrix);
		return result;
	}

	DirectX::XMVECTOR ToQuaternion(const Math::Vector4& rotation)
	{
		return DirectX::XMVectorSet(rotation.x, rotation.y, rotation.z, rotation.w);
	}

	Math::Vector4 FromQuaternion(DirectX::FXMVECTOR quaternion)
	{
		DirectX::XMFLOAT4 rotation;
		DirectX::XMStoreFloat4(&rotation, quaternion);
		return Math::Vector4(rotation.x, rotation.y, rotation.z, rotation.w);
	}

	Math::Vector3 Lerp(const Math::Vector3& a, const Math::Vector3& b, float weight)
	{
		return Math::Vector3(a.x + (b.x - a.x) * weight, a.y + (b.y - a.y) * weight, a.z + (b.z - a.z) * weight);
	}

	NodeTransform BlendTransforms(const NodeTransform& from, const NodeTransform& to, float weight)
	{
		const DirectX::XMVECTOR rotation = DirectX::XMQuaternionSlerp(ToQuaternion(from.Rotation), ToQuaternion(to.Rotation), weight);
		return NodeTransform{ Lerp(from.Translation, to.Translation, weight), FromQuaternion(rotation), Lerp(from.Scale, to.Scale, weight) };
	}

	// Adds the difference between source and reference to base, scaled by weight. The rotation difference is applied
	// in the node's own frame, so an aim offset bends the spine the same way relative to the torso whatever the base does
	void AddDifference(NodeTransform& base, const NodeTransform& source, const NodeTransform& reference, float weight)
	{
		using namespace DirectX;
		XMVECTOR delta = XMQuaternionMultiply(ToQuaternion(source.Rotation), XMQuaternionInverse(ToQuaternion(reference.Rotation)));
		if (weight < 1.0f)
		{
			delta = XMQuaternionSlerp(XMQuaternionIdentity(), delta, weight);
		}
		base.Rotation = FromQuaternion(XMQuaternionNormalize(XMQuaternionMultiply(delta, ToQuaternion(base.Rotation))));

		base.Translation.x += (source.Translation.x - reference.Translation.x) * weight;
		base.Translation.y += (source.Translation.y - reference.Translation.y) * weight;
		base.Translation.z += (source.Translation.z - reference.Translation.z) * weight;

		const auto scaleRatio = [weight](float source, float reference)
		{
			return std::abs(reference) > 1e-6f ? 1.0f + (source / reference - 1.0f) * weight : 1.0f;
		};
		base.Scale.x *= scaleRatio(source.Scale.x, reference.Scale.x);
		base.Scale.y *= scaleRatio(source.Scale.y, reference.Scale.y);
		base.Scale.z *= scaleRatio(source.Scale.z, reference.Scale.z);
	}

	std::string ClipDisplayName(const std::shared_ptr<AnimationClip>& clip)
	{
		return clip ? std::filesystem::path(clip->GetFilename()).stem().string() : "None";
	}

	float WrapNormalized(float time)
	{
		time = std::fmod(time, 1.0f);
		return time < 0.0f ? time + 1.0f : time;
	}
}

AnimatorComponent::AnimatorComponent(GameObject* owner)
	: Component(owner)
{
}

AnimatorComponent::AnimatorComponent(GameObject* owner, AnimatorComponent* animatorComponent)
	: Component(owner)
	, m_clips(animatorComponent->m_clips)
	, m_defaultClip(animatorComponent->m_defaultClip)
	, m_speed(animatorComponent->m_speed)
	, m_playOnStart(animatorComponent->m_playOnStart)
	, m_hitReaction(animatorComponent->m_hitReaction)
{
}

void AnimatorComponent::ClearRuntimeState()
{
	m_playing = false;
	m_base = Track();
	m_blendSpaces.clear();
	m_layers.clear();
	m_reactions.clear();
	m_poseDirty = true;
}

void AnimatorComponent::Start()
{
	m_initialState.Valid = true;
	m_initialState.Speed = m_speed;
	m_initialState.NumClips = m_clips.size();

	// Scripts start after the other components, so blend spaces and layers they set up in Start stay
	ClearRuntimeState();
	if (m_playOnStart && m_defaultClip >= 0 && m_defaultClip < static_cast<int>(m_clips.size()))
	{
		PlayClip(m_defaultClip, 0.0f);
	}
}

void AnimatorComponent::Reset()
{
	if (m_initialState.Valid)
	{
		m_speed = m_initialState.Speed;
		// Clips added by scripts during play are removed again
		m_clips.resize(std::min(m_clips.size(), m_initialState.NumClips));
	}
	ClearRuntimeState();
}

void AnimatorComponent::Update(float deltaTime)
{
	UpdateHitReactions(deltaTime);
	if (m_playing)
	{
		AdvanceTrack(m_base, deltaTime);
		m_poseDirty = true;
	}

	for (auto& layer : m_layers)
	{
		AdvanceTrack(layer.Playback, deltaTime * layer.Speed);
		if (layer.WeightRate > 0.0f)
		{
			const float step = layer.WeightRate * deltaTime;
			if (std::abs(layer.TargetWeight - layer.Weight) <= step)
			{
				layer.Weight = layer.TargetWeight;
				layer.WeightRate = 0.0f;
			}
			else
			{
				layer.Weight += layer.TargetWeight > layer.Weight ? step : -step;
			}
		}
		m_poseDirty = true;
	}
	std::erase_if(m_layers, [](const Layer& layer) { return layer.Stopping && layer.Weight <= 0.0f; });


	m_owner->UpdateTransform();
}

void AnimatorComponent::AddHitReaction(const Math::Vector3& position, const Math::Vector3& force)
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	std::shared_ptr<Model> model = mesh ? mesh->GetMesh() : nullptr;
	if (!model || !model->HasSkeleton() || force.LengthSquared() <= 0.0f)
	{
		return;
	}
	if (m_reactionModel != model.get())
	{
		m_reactions.clear();
		m_reactionModel = model.get();
	}

	// Everything in model space, so the reaction turns with the character
	const auto& nodes = model->m_skeleton.Nodes;
	const Math::Matrix toModel = m_owner->GetWorldMatrix().GetInverse();
	const Math::Vector3 point = position.Transform(toModel);
	const Math::Vector3 push = force.TransformNormal(toModel);

	std::vector<Math::Vector3> origins(nodes.size());
	for (size_t i = 0; i < nodes.size(); i++)
	{
		Math::Matrix bone;
		if (mesh->GetBoneModelMatrix(static_cast<int32_t>(i), bone))
		{
			origins[i] = bone.GetPosition();
		}
	}

	// The skinned bone closest to the hit, measured to the segment from the bone to its first child
	int32_t hitNode = -1;
	float closest = std::numeric_limits<float>::max();
	for (size_t i = 0; i < nodes.size(); i++)
	{
		if (nodes[i].BoneIndex < 0)
		{
			continue;
		}
		Math::Vector3 end = origins[i];
		for (size_t j = i + 1; j < nodes.size(); j++)
		{
			if (nodes[j].Parent == static_cast<int32_t>(i))
			{
				end = origins[j];
				break;
			}
		}
		const Math::Vector3 segment = end - origins[i];
		const float lengthSquared = segment.LengthSquared();
		const float t = lengthSquared > 1e-10f ? std::clamp((point - origins[i]).Dot(segment) / lengthSquared, 0.0f, 1.0f) : 0.0f;
		const float distance = (point - (origins[i] + segment * t)).Length();
		if (distance < closest)
		{
			closest = distance;
			hitNode = static_cast<int32_t>(i);
		}
	}

	// The bone and its parents turn around their joints so the hit point moves along the force. The angular
	// velocity is the force's sideways part over the lever arm. The root bone (pelvis) stays, so the legs keep standing
	float weight = 1.0f;
	int32_t node = hitNode;
	for (int level = 0; level <= m_hitReaction.Spread && node >= 0; level++)
	{
		const int32_t parent = nodes[node].Parent;
		if (parent < 0 || nodes[parent].BoneIndex < 0)
		{
			break;
		}
		const Math::Vector3 arm = point - origins[node];
		const Math::Vector3 kick = arm.Cross(push) * (m_hitReaction.Strength * weight / (arm.LengthSquared() + 0.01f));
		auto reaction = std::find_if(m_reactions.begin(), m_reactions.end(), [node](const BoneReaction& r) { return r.Node == node; });
		if (reaction == m_reactions.end())
		{
			BoneReaction added;
			added.Node = node;
			m_reactions.push_back(added);
			reaction = m_reactions.end() - 1;
		}
		reaction->Velocity += kick;
		weight *= m_hitReaction.Falloff;
		node = parent;
	}
}

void AnimatorComponent::UpdateHitReactions(float deltaTime)
{
	if (m_reactions.empty() || deltaTime <= 0.0f)
	{
		return;
	}
	// Damped spring per bone, in small steps so stiff springs stay stable at low frame rates
	const float stiffness = std::max(m_hitReaction.Stiffness, 1.0f);
	const float damping = 2.0f * std::max(m_hitReaction.Damping, 0.0f) * std::sqrt(stiffness);
	const float maxAngle = std::max(m_hitReaction.MaxAngle, 0.0f) * DirectX::XM_PI / 180.0f;
	deltaTime = std::min(deltaTime, 0.1f);
	const int steps = std::max(1, static_cast<int>(std::ceil(deltaTime * 240.0f)));
	const float step = deltaTime / steps;
	for (auto& reaction : m_reactions)
	{
		for (int i = 0; i < steps; i++)
		{
			reaction.Velocity += (reaction.Angle * -stiffness - reaction.Velocity * damping) * step;
			reaction.Angle += reaction.Velocity * step;
			const float angle = reaction.Angle.Length();
			if (angle > maxAngle && angle > 0.0f)
			{
				// Stops at the limit: no further outward speed
				const Math::Vector3 direction = reaction.Angle / angle;
				reaction.Angle = direction * maxAngle;
				const float outward = reaction.Velocity.Dot(direction);
				if (outward > 0.0f)
				{
					reaction.Velocity -= direction * outward;
				}
			}
		}
	}
	std::erase_if(m_reactions, [](const BoneReaction& r) { return r.Angle.LengthSquared() < 1e-8f && r.Velocity.LengthSquared() < 1e-6f; });
}

void AnimatorComponent::ApplyHitReactions(const Model& model, std::vector<Math::Matrix>& localPose) const
{
	const auto& nodes = model.m_skeleton.Nodes;
	if (m_reactions.empty() || &model != m_reactionModel || localPose.size() != nodes.size())
	{
		return;
	}
	std::vector<int32_t> reactionOf(nodes.size(), -1);
	for (size_t i = 0; i < m_reactions.size(); i++)
	{
		if (m_reactions[i].Node >= 0 && m_reactions[i].Node < static_cast<int32_t>(nodes.size()))
		{
			reactionOf[m_reactions[i].Node] = static_cast<int32_t>(i);
		}
	}

	// Parents come first, so each bone turns in the frame its parent's reaction left it in
	std::vector<Math::Matrix> modelPose(nodes.size());
	for (size_t i = 0; i < nodes.size(); i++)
	{
		const int32_t parent = nodes[i].Parent;
		modelPose[i] = parent >= 0 ? localPose[i] * modelPose[parent] : localPose[i];
		if (reactionOf[i] < 0)
		{
			continue;
		}
		const Math::Vector3& rotation = m_reactions[reactionOf[i]].Angle;
		const float angle = rotation.Length();
		if (angle < 1e-5f)
		{
			continue;
		}
		// The model space axis in the bone's own frame: rotating there turns the bone around its joint
		Math::Vector3 axis = (rotation / angle).TransformNormal(modelPose[i].GetInverse());
		if (axis.LengthSquared() < 1e-10f)
		{
			continue;
		}
		axis.Normalize();
		Math::Matrix turn;
		DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4*>(turn.data), DirectX::XMMatrixRotationAxis(DirectX::XMVectorSet(axis.x, axis.y, axis.z, 0.0f), angle));
		localPose[i] = turn * localPose[i];
		modelPose[i] = parent >= 0 ? localPose[i] * modelPose[parent] : localPose[i];
	}
}

const std::vector<float>& AnimatorComponent::GetBlendWeights(const BlendSpace& blendSpace) const
{
	if (blendSpace.Dimensions == 1)
	{
		std::vector<float> positions;
		for (const auto& entry : blendSpace.Entries)
		{
			positions.push_back(entry.X);
		}
		ComputeBlendWeights1D(positions, blendSpace.X, m_weightScratch);
	}
	else
	{
		std::vector<std::pair<float, float>> positions;
		for (const auto& entry : blendSpace.Entries)
		{
			positions.emplace_back(entry.X, entry.Y);
		}
		ComputeBlendWeights2D(positions, blendSpace.X, blendSpace.Y, blendSpace.Directional, m_weightScratch);
	}
	return m_weightScratch;
}

float AnimatorComponent::GetSourceDuration(const PlayState& state) const
{
	if (state.Clip >= 0 && state.Clip < static_cast<int>(m_clips.size()) && m_clips[state.Clip])
	{
		return m_clips[state.Clip]->GetDuration();
	}
	if (state.BlendSpace >= 0 && state.BlendSpace < static_cast<int>(m_blendSpaces.size()))
	{
		// The length of one cycle of the synced clips, each of them is stretched to it
		const BlendSpace& blendSpace = m_blendSpaces[state.BlendSpace];
		const std::vector<float> weights = GetBlendWeights(blendSpace);
		const float rate = GetBlendSpaceRate(blendSpace, weights);
		if (rate > 0.0f)
		{
			return 1.0f / rate;
		}
		// Only origin clips play: the longest of them
		float duration = 0.0f;
		for (const auto& entry : blendSpace.Entries)
		{
			if (entry.Clip >= 0 && entry.Clip < static_cast<int>(m_clips.size()) && m_clips[entry.Clip])
			{
				duration = std::max(duration, m_clips[entry.Clip]->GetDuration());
			}
		}
		return duration;
	}
	return 0.0f;
}

float AnimatorComponent::GetBlendSpaceRate(const BlendSpace& blendSpace, const std::vector<float>& weights) const
{
	// Weighted average of the synced clips' cycles per second, so the blended cycle takes as long as the weighted
	// average of their lengths and a heavier clip keeps its own pace. Origin clips are left out, they have their own clock
	float rate = 0.0f;
	float syncedWeight = 0.0f;
	for (size_t i = 0; i < weights.size(); i++)
	{
		const BlendSpaceEntry& entry = blendSpace.Entries[i];
		if (!entry.IsSynced() || entry.Clip < 0 || entry.Clip >= static_cast<int>(m_clips.size()) || !m_clips[entry.Clip] || m_clips[entry.Clip]->GetDuration() <= 0.0f)
		{
			continue;
		}
		rate += weights[i] * m_clips[entry.Clip]->GetSpeed() / m_clips[entry.Clip]->GetDuration();
		syncedWeight += weights[i];
	}
	return syncedWeight > 1e-6f ? rate / syncedWeight : 0.0f;
}

float AnimatorComponent::GetSourceSpeed(const PlayState& state) const
{
	if (state.Clip >= 0 && state.Clip < static_cast<int>(m_clips.size()) && m_clips[state.Clip])
	{
		return m_speed * m_clips[state.Clip]->GetSpeed();
	}
	return m_speed;
}

void AnimatorComponent::Advance(PlayState& state, float deltaTime) const
{
	if (state.BlendSpace >= 0 && state.BlendSpace < static_cast<int>(m_blendSpaces.size()))
	{
		const BlendSpace& blendSpace = m_blendSpaces[state.BlendSpace];
		const std::vector<float> weights = GetBlendWeights(blendSpace);
		state.Time = WrapNormalized(state.Time + deltaTime * m_speed * GetBlendSpaceRate(blendSpace, weights));
		state.FreeTime += deltaTime * m_speed;
		return;
	}

	if (state.Clip < 0 || state.Clip >= static_cast<int>(m_clips.size()) || !m_clips[state.Clip])
	{
		return;
	}

	const AnimationClip& clip = *m_clips[state.Clip];
	const float duration = clip.GetDuration();
	state.Time += deltaTime * m_speed * clip.GetSpeed();
	if (duration <= 0.0f)
	{
		state.Time = 0.0f;
	}
	else if (state.Looping)
	{
		// Exactly the end stays there, a held layer (speed 0) at time 1 would otherwise show the first frame
		if (state.Time > duration || state.Time < 0.0f)
		{
			state.Time = std::fmod(state.Time, duration);
			if (state.Time < 0.0f)
			{
				state.Time += duration;
			}
		}
	}
	else
	{
		state.Time = std::clamp(state.Time, 0.0f, duration);
	}
}

void AnimatorComponent::AdvanceTrack(Track& track, float deltaTime) const
{
	Advance(track.Current, deltaTime);
	if (track.FadeDuration > 0.0f)
	{
		Advance(track.Previous, deltaTime);
		track.FadeElapsed += deltaTime;
		if (track.FadeElapsed >= track.FadeDuration)
		{
			track.FadeDuration = 0.0f;
			track.Previous = PlayState();
		}
	}
}

const std::vector<Math::Matrix>* AnimatorComponent::GetLocalPose(const Model& model)
{
	if (!model.HasSkeleton() || (!m_base.Current.HasSource() && m_layers.empty()))
	{
		return nullptr;
	}

	if (m_poseDirty || m_boundModel != &model || m_localTransforms.size() != model.m_skeleton.Nodes.size())
	{
		EvaluatePose(model);
		m_poseDirty = false;
	}
	return &m_localTransforms;
}

void AnimatorComponent::BindModel(const Model& model)
{
	m_boundModel = &model;
	m_channelNodes.clear();
	for (auto& layer : m_layers)
	{
		layer.MaskModel = nullptr;
	}

	const auto& nodes = model.m_skeleton.Nodes;
	m_bindPose.resize(nodes.size());
	for (size_t i = 0; i < nodes.size(); i++)
	{
		DirectX::XMVECTOR scale, rotation, translation;
		DirectX::XMMatrixDecompose(&scale, &rotation, &translation, Spectral::DxMathUtils::ToDx(nodes[i].LocalBind));

		DirectX::XMFLOAT3 s, t;
		DirectX::XMStoreFloat3(&s, scale);
		DirectX::XMStoreFloat3(&t, translation);
		m_bindPose[i] = NodeTransform{ Math::Vector3(t.x, t.y, t.z), FromQuaternion(rotation), Math::Vector3(s.x, s.y, s.z) };
	}
}

const std::vector<int32_t>& AnimatorComponent::GetChannelNodes(const AnimationClip* clip)
{
	auto it = m_channelNodes.find(clip);
	if (it != m_channelNodes.end())
	{
		return it->second;
	}

	std::vector<int32_t> channelNodes;
	size_t unmatched = 0;
	for (const auto& channel : clip->GetChannels())
	{
		channelNodes.push_back(m_boundModel->m_skeleton.FindNode(channel.NodeName));
		unmatched += channelNodes.back() < 0 ? 1 : 0;
	}
	if (unmatched == channelNodes.size() && !channelNodes.empty())
	{
		Logger::Error("Animation {} does not match the skeleton of {}", clip->GetFilename(), m_boundModel->GetFilename());
	}
	return m_channelNodes.emplace(clip, std::move(channelNodes)).first->second;
}

void AnimatorComponent::SampleClipAt(int clipIndex, float time, std::vector<NodeTransform>& pose)
{
	pose = m_bindPose;
	if (clipIndex < 0 || clipIndex >= static_cast<int>(m_clips.size()) || !m_clips[clipIndex])
	{
		return;
	}

	const AnimationClip* clip = m_clips[clipIndex].get();
	const auto& channelNodes = GetChannelNodes(clip);
	for (size_t i = 0; i < channelNodes.size(); i++)
	{
		if (channelNodes[i] >= 0)
		{
			clip->SampleChannel(i, time, pose[channelNodes[i]]);
		}
	}
}

void AnimatorComponent::Sample(const PlayState& state, std::vector<NodeTransform>& pose)
{
	if (state.BlendSpace < 0 || state.BlendSpace >= static_cast<int>(m_blendSpaces.size()))
	{
		SampleClipAt(state.Clip, state.Time, pose);
		return;
	}

	const BlendSpace& blendSpace = m_blendSpaces[state.BlendSpace];
	const std::vector<float> weights = GetBlendWeights(blendSpace);

	// Weighted average of the clips' poses, each clip at the same fraction of its own length
	m_blendAccumulator.assign(m_bindPose.size(), NodeTransform{ Math::Vector3(0.0f, 0.0f, 0.0f), Math::Vector4(0.0f, 0.0f, 0.0f, 0.0f), Math::Vector3(0.0f, 0.0f, 0.0f) });
	float totalWeight = 0.0f;
	for (size_t entry = 0; entry < weights.size(); entry++)
	{
		const float weight = weights[entry];
		const int clip = blendSpace.Entries[entry].Clip;
		if (weight < 1e-4f || clip < 0 || clip >= static_cast<int>(m_clips.size()) || !m_clips[clip])
		{
			continue;
		}
		totalWeight += weight;
		float clipTime = state.Time * m_clips[clip]->GetDuration();
		if (!blendSpace.Entries[entry].IsSynced())
		{
			// Origin clips loop on their own clock
			const float duration = m_clips[clip]->GetDuration();
			clipTime = duration > 0.0f ? std::fmod(state.FreeTime * m_clips[clip]->GetSpeed(), duration) : 0.0f;
			clipTime = clipTime < 0.0f ? clipTime + duration : clipTime;
		}
		SampleClipAt(clip, clipTime, m_blendClipPose);
		for (size_t i = 0; i < m_blendClipPose.size(); i++)
		{
			const NodeTransform& sample = m_blendClipPose[i];
			NodeTransform& sum = m_blendAccumulator[i];
			sum.Translation.x += sample.Translation.x * weight;
			sum.Translation.y += sample.Translation.y * weight;
			sum.Translation.z += sample.Translation.z * weight;
			sum.Scale.x += sample.Scale.x * weight;
			sum.Scale.y += sample.Scale.y * weight;
			sum.Scale.z += sample.Scale.z * weight;
			// q and -q are the same rotation, keep them on the same side so they don't cancel out
			const float dot = sum.Rotation.x * sample.Rotation.x + sum.Rotation.y * sample.Rotation.y + sum.Rotation.z * sample.Rotation.z + sum.Rotation.w * sample.Rotation.w;
			const float sign = dot < 0.0f ? -weight : weight;
			sum.Rotation.x += sample.Rotation.x * sign;
			sum.Rotation.y += sample.Rotation.y * sign;
			sum.Rotation.z += sample.Rotation.z * sign;
			sum.Rotation.w += sample.Rotation.w * sign;
		}
	}

	if (totalWeight <= 0.0f)
	{
		pose = m_bindPose;
		return;
	}

	pose.resize(m_bindPose.size());
	const float inverse = 1.0f / totalWeight;
	for (size_t i = 0; i < pose.size(); i++)
	{
		const NodeTransform& sum = m_blendAccumulator[i];
		pose[i].Translation = Math::Vector3(sum.Translation.x * inverse, sum.Translation.y * inverse, sum.Translation.z * inverse);
		pose[i].Scale = Math::Vector3(sum.Scale.x * inverse, sum.Scale.y * inverse, sum.Scale.z * inverse);
		const DirectX::XMVECTOR rotation = ToQuaternion(sum.Rotation);
		pose[i].Rotation = DirectX::XMVectorGetX(DirectX::XMQuaternionLengthSq(rotation)) > 1e-12f
			? FromQuaternion(DirectX::XMQuaternionNormalize(rotation))
			: m_bindPose[i].Rotation;
	}
}

void AnimatorComponent::SampleTrack(const Track& track, std::vector<NodeTransform>& pose, std::vector<NodeTransform>& fadeScratch)
{
	Sample(track.Current, pose);
	if (track.FadeDuration > 0.0f)
	{
		Sample(track.Previous, fadeScratch);
		const float weight = std::clamp(track.FadeElapsed / track.FadeDuration, 0.0f, 1.0f);
		for (size_t i = 0; i < pose.size(); i++)
		{
			pose[i] = BlendTransforms(fadeScratch[i], pose[i], weight);
		}
	}
}

void AnimatorComponent::ApplyLayer(Layer& layer, const Model& model)
{
	if (layer.Weight <= 0.0f || !layer.Playback.Current.HasSource())
	{
		return;
	}

	const auto& nodes = model.m_skeleton.Nodes;
	if (layer.MaskModel != &model || layer.Mask.size() != nodes.size())
	{
		layer.MaskModel = &model;
		layer.Mask.assign(nodes.size(), 1.0f);
		if (!layer.MaskBone.empty())
		{
			const int32_t maskRoot = model.m_skeleton.FindNode(layer.MaskBone);
			if (maskRoot < 0)
			{
				Logger::Warning("Animator layer {}: {} has no node named {}, the layer affects every node", layer.Name, model.GetFilename(), layer.MaskBone);
			}
			else
			{
				// Parents are stored before their children
				for (size_t i = 0; i < nodes.size(); i++)
				{
					const bool inside = static_cast<int32_t>(i) == maskRoot || (nodes[i].Parent >= 0 && layer.Mask[nodes[i].Parent] > 0.0f);
					layer.Mask[i] = inside ? 1.0f : 0.0f;
				}
			}
		}
	}

	SampleTrack(layer.Playback, m_layerPose, m_fadePose);

	if (!layer.Additive)
	{
		for (size_t i = 0; i < m_pose.size(); i++)
		{
			const float weight = layer.Weight * layer.Mask[i];
			if (weight > 0.0f)
			{
				m_pose[i] = weight >= 1.0f ? m_layerPose[i] : BlendTransforms(m_pose[i], m_layerPose[i], weight);
			}
		}
		return;
	}

	if (layer.ReferenceClip >= 0)
	{
		SampleClipAt(layer.ReferenceClip, 0.0f, m_referencePose);
	}
	else
	{
		PlayState start = layer.Playback.Current;
		start.Time = 0.0f;
		Sample(start, m_referencePose);
	}
	for (size_t i = 0; i < m_pose.size(); i++)
	{
		const float weight = layer.Weight * layer.Mask[i];
		if (weight > 0.0f)
		{
			AddDifference(m_pose[i], m_layerPose[i], m_referencePose[i], weight);
		}
	}
}

void AnimatorComponent::EvaluatePose(const Model& model)
{
	if (m_boundModel != &model || m_bindPose.size() != model.m_skeleton.Nodes.size())
	{
		BindModel(model);
	}

	if (m_base.Current.HasSource())
	{
		SampleTrack(m_base, m_pose, m_fadePose);
	}
	else
	{
		m_pose = m_bindPose;
	}

	for (auto& layer : m_layers)
	{
		ApplyLayer(layer, model);
	}

	m_localTransforms.resize(m_pose.size());
	for (size_t i = 0; i < m_pose.size(); i++)
	{
		m_localTransforms[i] = ComposeTransform(m_pose[i]);
	}
}

void AnimatorComponent::ComputeBlendWeights1D(const std::vector<float>& positions, float value, std::vector<float>& weights)
{
	weights.assign(positions.size(), 0.0f);
	if (positions.empty())
	{
		return;
	}

	// The closest position on each side of the value
	int lower = -1;
	int upper = -1;
	for (int i = 0; i < static_cast<int>(positions.size()); i++)
	{
		if (positions[i] <= value && (lower < 0 || positions[i] > positions[lower]))
		{
			lower = i;
		}
		if (positions[i] >= value && (upper < 0 || positions[i] < positions[upper]))
		{
			upper = i;
		}
	}

	if (lower < 0 || upper < 0 || positions[upper] - positions[lower] <= 1e-6f)
	{
		// Outside the range the closest end plays on its own
		weights[lower >= 0 ? lower : upper] = 1.0f;
		return;
	}
	const float t = (value - positions[lower]) / (positions[upper] - positions[lower]);
	weights[lower] = 1.0f - t;
	weights[upper] = t;
}

void AnimatorComponent::ComputeBlendWeights2D(const std::vector<std::pair<float, float>>& positions, float x, float y, bool directional, std::vector<float>& weights)
{
	// Gradient band interpolation (Johansen, "Automated Semi-Procedural Animation for Character Locomotion"):
	// each point's influence falls off linearly towards every other point, the smallest falloff wins.
	// Directional spaces measure the distance between two points as (difference in length, angle between them),
	// so a sample between two directions blends those two directions at a speed between idle and the clips' speed
	constexpr float epsilon = 1e-6f;
	constexpr float angleScale = 2.0f;
	const size_t count = positions.size();
	weights.assign(count, 0.0f);
	if (count == 0)
	{
		return;
	}
	if (count == 1)
	{
		weights[0] = 1.0f;
		return;
	}

	const auto length = [](float px, float py) { return std::sqrt(px * px + py * py); };
	const auto signedAngle = [](float ax, float ay, float bx, float by) { return std::atan2(ax * by - ay * bx, ax * bx + ay * by); };
	const float sampleLength = length(x, y);

	float total = 0.0f;
	for (size_t i = 0; i < count; i++)
	{
		const auto [ix, iy] = positions[i];
		float influence = std::numeric_limits<float>::max();
		for (size_t j = 0; j < count; j++)
		{
			if (i == j)
			{
				continue;
			}
			const auto [jx, jy] = positions[j];
			float toOtherX, toOtherY, toSampleX, toSampleY;
			if (directional)
			{
				const float lengthI = length(ix, iy);
				const float lengthJ = length(jx, jy);
				const float averageLength = (lengthI + lengthJ) * 0.5f;
				if (averageLength <= epsilon)
				{
					continue;
				}
				// The direction of a point at the origin (idle) doesn't matter
				const bool hasAngle = lengthI > epsilon && lengthJ > epsilon;
				toOtherX = (lengthJ - lengthI) / averageLength;
				toOtherY = hasAngle ? signedAngle(ix, iy, jx, jy) * angleScale : 0.0f;
				toSampleX = (sampleLength - lengthI) / averageLength;
				toSampleY = hasAngle && sampleLength > epsilon ? signedAngle(ix, iy, x, y) * angleScale : 0.0f;
			}
			else
			{
				toOtherX = jx - ix;
				toOtherY = jy - iy;
				toSampleX = x - ix;
				toSampleY = y - iy;
			}
			const float lengthSquared = toOtherX * toOtherX + toOtherY * toOtherY;
			if (lengthSquared <= epsilon)
			{
				continue;
			}
			influence = std::min(influence, 1.0f - (toSampleX * toOtherX + toSampleY * toOtherY) / lengthSquared);
		}
		weights[i] = influence == std::numeric_limits<float>::max() ? 1.0f : std::max(influence, 0.0f);
		total += weights[i];
	}

	if (total <= epsilon)
	{
		// Can happen with points on top of each other, the closest one plays
		size_t closest = 0;
		float closestDistance = std::numeric_limits<float>::max();
		for (size_t i = 0; i < count; i++)
		{
			const float distance = length(positions[i].first - x, positions[i].second - y);
			if (distance < closestDistance)
			{
				closestDistance = distance;
				closest = i;
			}
		}
		std::fill(weights.begin(), weights.end(), 0.0f);
		weights[closest] = 1.0f;
		return;
	}
	for (float& weight : weights)
	{
		weight /= total;
	}
}

void AnimatorComponent::AddClip(std::shared_ptr<AnimationClip> clip)
{
	if (clip && std::find(m_clips.begin(), m_clips.end(), clip) == m_clips.end())
	{
		m_clips.push_back(clip);
	}
}

int AnimatorComponent::FindClip(const std::string& clipName)
{
	for (size_t i = 0; i < m_clips.size(); i++)
	{
		if (m_clips[i] && (StringUtils::StringEqualsCaseInsensitive(m_clips[i]->GetFilename(), clipName) ||
			StringUtils::StringEqualsCaseInsensitive(ClipDisplayName(m_clips[i]), clipName)))
		{
			return static_cast<int>(i);
		}
	}

	std::filesystem::path filename = clipName;
	if (filename.extension() != IOManager::GetResourceData<ResourceType::Animation>().SpectralExtension)
	{
		// "Soldier@Walk" has no extension, but a name like "Walk.v2" would look like one
		filename += IOManager::GetResourceData<ResourceType::Animation>().SpectralExtension;
	}
	if (auto clip = ResourceManager::GetInstance()->GetResource<AnimationClip>(filename, true))
	{
		m_clips.push_back(clip);
		return static_cast<int>(m_clips.size()) - 1;
	}

	Logger::Error("{} has no animation named {}", m_owner->GetName(), clipName);
	return -1;
}

int AnimatorComponent::FindBlendSpace(const std::string& name) const
{
	for (size_t i = 0; i < m_blendSpaces.size(); i++)
	{
		if (StringUtils::StringEqualsCaseInsensitive(m_blendSpaces[i].Name, name))
		{
			return static_cast<int>(i);
		}
	}
	return -1;
}

AnimatorComponent::Layer* AnimatorComponent::FindLayer(const std::string& name)
{
	for (auto& layer : m_layers)
	{
		if (StringUtils::StringEqualsCaseInsensitive(layer.Name, name))
		{
			return &layer;
		}
	}
	return nullptr;
}

const AnimatorComponent::Layer* AnimatorComponent::FindLayer(const std::string& name) const
{
	return const_cast<AnimatorComponent*>(this)->FindLayer(name);
}

bool AnimatorComponent::FindSource(const std::string& name, PlayState& state)
{
	state = PlayState();
	state.BlendSpace = FindBlendSpace(name);
	if (state.BlendSpace >= 0)
	{
		return true;
	}
	state.Clip = FindClip(name);
	return state.Clip >= 0;
}

void AnimatorComponent::StartSource(Track& track, const PlayState& source, float fadeSeconds, float speed)
{
	if (fadeSeconds > 0.0f && track.Current.HasSource() && !track.Current.SameSource(source))
	{
		track.Previous = track.Current;
		track.FadeDuration = fadeSeconds;
		track.FadeElapsed = 0.0f;
	}
	else
	{
		track.FadeDuration = 0.0f;
		track.Previous = PlayState();
	}

	track.Current = source;
	if (source.Clip >= 0)
	{
		const auto& clip = m_clips[source.Clip];
		track.Current.Looping = clip ? clip->IsLooping() : true;
		// A clip played backwards starts at its end
		track.Current.Time = speed * (clip ? clip->GetSpeed() : 1.0f) < 0.0f ? GetSourceDuration(source) : 0.0f;
	}
	else
	{
		track.Current.Looping = true;
		track.Current.Time = 0.0f;
	}
	m_poseDirty = true;
}

void AnimatorComponent::PlayClip(int clipIndex, float fadeSeconds)
{
	PlayState source;
	source.Clip = clipIndex;
	StartSource(m_base, source, m_playing ? fadeSeconds : 0.0f, m_speed);
	m_playing = true;
}

bool AnimatorComponent::Play(const std::string& clipName, bool restart)
{
	return CrossFade(clipName, 0.0f, restart);
}

bool AnimatorComponent::CrossFade(const std::string& clipName, float fadeSeconds, bool restart)
{
	const int clipIndex = FindClip(clipName);
	if (clipIndex < 0)
	{
		return false;
	}
	// Asking for the clip that is already playing keeps it going, scripts can call this every frame.
	// A one shot that reached its end plays again
	if (!restart && m_playing && clipIndex == m_base.Current.Clip && !IsFinished())
	{
		return true;
	}
	PlayClip(clipIndex, fadeSeconds);
	return true;
}

void AnimatorComponent::Restart()
{
	if (m_base.Current.HasSource())
	{
		StartSource(m_base, m_base.Current, 0.0f, m_speed);
		m_playing = true;
	}
}

void AnimatorComponent::Stop()
{
	// Keeps the current pose
	m_playing = false;
}

bool AnimatorComponent::IsFinished() const
{
	const PlayState& current = m_base.Current;

	if (current.Looping || current.Clip < 0 || current.Clip >= static_cast<int>(m_clips.size()) || !m_clips[current.Clip])
	{
		return false;
	}
	// Clips played backwards end at the start
	const float speed = m_speed * m_clips[current.Clip]->GetSpeed();
	return speed < 0.0f ? current.Time <= 0.0f : current.Time >= GetDuration();
}

bool AnimatorComponent::IsLayerClipFinished(const std::string& layer)
{

	for (auto& l : m_layers)
	{
		if (l.Name == layer)
		{
			if (l.Playback.Current.Clip < 0)
			{
				return false;
			}
			// Clips played backwards end at the start
			const float speed = m_speed * m_clips[l.Playback.Current.Clip]->GetSpeed();
			return speed < 0.0f ? l.Playback.Current.Time <= 0.0f : l.Playback.Current.Time >= m_clips[l.Playback.Current.Clip]->m_duration;
		}
	}

	return false;
}

std::string AnimatorComponent::GetCurrentClipName() const
{
	const PlayState& current = m_base.Current;
	if (current.BlendSpace >= 0 && current.BlendSpace < static_cast<int>(m_blendSpaces.size()))
	{
		return m_blendSpaces[current.BlendSpace].Name;
	}
	if (current.Clip < 0 || current.Clip >= static_cast<int>(m_clips.size()))
	{
		return "";
	}
	return ClipDisplayName(m_clips[current.Clip]);
}

void AnimatorComponent::SetTime(float time)
{
	const float duration = GetDuration();
	if (m_base.Current.BlendSpace >= 0)
	{
		m_base.Current.Time = duration > 0.0f ? WrapNormalized(time / duration) : 0.0f;
	}
	else
	{
		m_base.Current.Time = std::clamp(time, 0.0f, duration);
	}
	m_poseDirty = true;
}

float AnimatorComponent::GetTime() const
{
	return m_base.Current.BlendSpace >= 0 ? m_base.Current.Time * GetDuration() : m_base.Current.Time;
}

float AnimatorComponent::GetDuration() const
{
	return GetSourceDuration(m_base.Current);
}

bool AnimatorComponent::AddToBlendSpace(const std::string& blendSpaceName, const std::string& clipName, float x, std::optional<float> y)
{
	const int clip = FindClip(clipName);
	if (clip < 0)
	{
		return false;
	}

	const int dimensions = y.has_value() ? 2 : 1;
	int index = FindBlendSpace(blendSpaceName);
	if (index < 0)
	{
		BlendSpace& blendSpace = m_blendSpaces.emplace_back();
		blendSpace.Name = blendSpaceName;
		blendSpace.Dimensions = dimensions;
		index = static_cast<int>(m_blendSpaces.size()) - 1;
	}

	BlendSpace& blendSpace = m_blendSpaces[index];
	if (blendSpace.Dimensions != dimensions)
	{
		Logger::Error("Blend space {} is {}D, {} was added with {} position values", blendSpaceName, blendSpace.Dimensions, clipName, dimensions);
		return false;
	}

	// Adding a clip again moves it
	auto existing = std::find_if(blendSpace.Entries.begin(), blendSpace.Entries.end(), [clip](const BlendSpaceEntry& entry) { return entry.Clip == clip; });
	BlendSpaceEntry& entry = existing != blendSpace.Entries.end() ? *existing : blendSpace.Entries.emplace_back();
	entry.Clip = clip;
	entry.X = x;
	entry.Y = y.value_or(0.0f);
	m_poseDirty = true;
	return true;
}

bool AnimatorComponent::SetBlendSpaceValue(const std::string& blendSpaceName, float x, std::optional<float> y)
{
	const int index = FindBlendSpace(blendSpaceName);
	if (index < 0)
	{
		Logger::Error("{} has no blend space named {}", m_owner->GetName(), blendSpaceName);
		return false;
	}
	m_blendSpaces[index].X = x;
	m_blendSpaces[index].Y = y.value_or(m_blendSpaces[index].Y);
	m_poseDirty = true;
	return true;
}

bool AnimatorComponent::SetBlendSpaceMode(const std::string& blendSpaceName, const std::string& mode)
{
	const int index = FindBlendSpace(blendSpaceName);
	if (index < 0)
	{
		Logger::Error("{} has no blend space named {}", m_owner->GetName(), blendSpaceName);
		return false;
	}
	if (StringUtils::StringEqualsCaseInsensitive(mode, "directional"))
	{
		m_blendSpaces[index].Directional = true;
	}
	else if (StringUtils::StringEqualsCaseInsensitive(mode, "cartesian"))
	{
		m_blendSpaces[index].Directional = false;
	}
	else
	{
		Logger::Error("Unknown blend space mode {}, use \"directional\" or \"cartesian\"", mode);
		return false;
	}
	m_poseDirty = true;
	return true;
}

bool AnimatorComponent::PlayBlendSpace(const std::string& blendSpaceName, float fadeSeconds)
{
	PlayState source;
	source.BlendSpace = FindBlendSpace(blendSpaceName);
	if (source.BlendSpace < 0)
	{
		Logger::Error("{} has no blend space named {}", m_owner->GetName(), blendSpaceName);
		return false;
	}
	// Safe to call every frame
	if (m_playing && m_base.Current.SameSource(source))
	{
		return true;
	}
	StartSource(m_base, source, m_playing ? fadeSeconds : 0.0f, m_speed);
	m_playing = true;
	return true;
}

bool AnimatorComponent::PlayLayer(const std::string& layerName, const std::string& sourceName, const LayerOptions& options)
{
	PlayState source;
	if (!FindSource(sourceName, source))
	{
		return false;
	}

	Layer* layer = FindLayer(layerName);
	const bool isNew = layer == nullptr;
	if (isNew)
	{
		layer = &m_layers.emplace_back();
		layer->Name = layerName;
		// A new layer fades in from nothing
		layer->Weight = options.FadeSeconds > 0.0f ? 0.0f : options.Weight;
	}

	if (isNew || options.Restart || !layer->Playback.Current.SameSource(source))
	{
		StartSource(layer->Playback, source, isNew ? 0.0f : options.FadeSeconds, m_speed * options.Speed);
	}

	layer->Stopping = false;
	layer->Additive = options.Additive;
	layer->ReferenceClip = options.Reference.empty() ? -1 : FindClip(options.Reference);
	if (layer->MaskBone != options.MaskBone)
	{
		layer->MaskBone = options.MaskBone;
		layer->MaskModel = nullptr;
	}
	layer->Speed = options.Speed;
	if (options.NormalizedTime.has_value())
	{
		SetLayerNormalizedTime(layerName, options.NormalizedTime.value());
	}
	SetLayerWeight(layerName, options.Weight, options.FadeSeconds);
	m_poseDirty = true;
	return true;
}

void AnimatorComponent::StopLayer(const std::string& layerName, float fadeSeconds)
{
	Layer* layer = FindLayer(layerName);
	if (!layer)
	{
		return;
	}
	if (fadeSeconds <= 0.0f)
	{
		std::erase_if(m_layers, [layer](const Layer& other) { return &other == layer; });
	}
	else
	{
		layer->Stopping = true;
		layer->TargetWeight = 0.0f;
		layer->WeightRate = layer->Weight / fadeSeconds;
	}
	m_poseDirty = true;
}

bool AnimatorComponent::HasLayer(const std::string& layerName) const
{
	const Layer* layer = FindLayer(layerName);
	return layer && !layer->Stopping;
}

void AnimatorComponent::SetLayerWeight(const std::string& layerName, float weight, float fadeSeconds)
{
	Layer* layer = FindLayer(layerName);
	if (!layer)
	{
		Logger::Error("{} has no animator layer named {}", m_owner->GetName(), layerName);
		return;
	}
	layer->TargetWeight = std::clamp(weight, 0.0f, 1.0f);
	if (fadeSeconds > 0.0f && layer->TargetWeight != layer->Weight)
	{
		layer->WeightRate = std::abs(layer->TargetWeight - layer->Weight) / fadeSeconds;
	}
	else
	{
		layer->Weight = layer->TargetWeight;
		layer->WeightRate = 0.0f;
	}
	m_poseDirty = true;
}

float AnimatorComponent::GetLayerWeight(const std::string& layerName) const
{
	const Layer* layer = FindLayer(layerName);
	return layer ? layer->Weight : 0.0f;
}

void AnimatorComponent::SetLayerSpeed(const std::string& layerName, float speed)
{
	if (Layer* layer = FindLayer(layerName))
	{
		layer->Speed = speed;
	}
}

void AnimatorComponent::SetLayerNormalizedTime(const std::string& layerName, float normalizedTime)
{
	Layer* layer = FindLayer(layerName);
	if (!layer)
	{
		Logger::Error("{} has no animator layer named {}", m_owner->GetName(), layerName);
		return;
	}
	PlayState& current = layer->Playback.Current;
	if (current.BlendSpace >= 0)
	{
		current.Time = WrapNormalized(normalizedTime);
	}
	else
	{
		current.Time = std::clamp(normalizedTime, 0.0f, 1.0f) * GetSourceDuration(current);
	}
	m_poseDirty = true;
}

float AnimatorComponent::GetLayerNormalizedTime(const std::string& layerName) const
{
	const Layer* layer = FindLayer(layerName);
	if (!layer)
	{
		return 0.0f;
	}
	const PlayState& current = layer->Playback.Current;
	if (current.BlendSpace >= 0)
	{
		return current.Time;
	}
	const float duration = GetSourceDuration(current);
	return duration > 0.0f ? current.Time / duration : 0.0f;
}

Json::Object AnimatorComponent::SaveComponent()
{
	Json::Object object;
	Json::Array clips;
	for (const auto& clip : m_clips)
	{
		if (clip)
		{
			clips.push_back(clip->GetFilename());
		}
	}
	object.emplace("Clips", clips);
	object.emplace("DefaultClip", m_defaultClip);
	object.emplace("Speed", m_speed);
	object.emplace("PlayOnStart", m_playOnStart);
	Json::Object hitReaction;
	hitReaction.emplace("Strength", m_hitReaction.Strength);
	hitReaction.emplace("Stiffness", m_hitReaction.Stiffness);
	hitReaction.emplace("Damping", m_hitReaction.Damping);
	hitReaction.emplace("Spread", m_hitReaction.Spread);
	hitReaction.emplace("Falloff", m_hitReaction.Falloff);
	hitReaction.emplace("MaxAngle", m_hitReaction.MaxAngle);
	object.emplace("HitReaction", hitReaction);
	return std::move(object);
}

void AnimatorComponent::LoadComponent(const rapidjson::Value& object)
{
	if (object.HasMember("Clips") && object["Clips"].IsArray())
	{
		for (const auto& clipName : object["Clips"].GetArray())
		{
			if (clipName.IsString())
			{
				AddClip(ResourceManager::GetInstance()->GetResource<AnimationClip>(clipName.GetString()));
			}
		}
	}
	if (object.HasMember("DefaultClip") && object["DefaultClip"].IsInt())
	{
		m_defaultClip = object["DefaultClip"].GetInt();
	}
	if (object.HasMember("Speed") && object["Speed"].IsNumber())
	{
		m_speed = object["Speed"].GetFloat();
	}
	// "Looping" of older scenes is ignored, looping is a setting of the clip now
	if (object.HasMember("PlayOnStart") && object["PlayOnStart"].IsBool())
	{
		m_playOnStart = object["PlayOnStart"].GetBool();
	}
	if (object.HasMember("HitReaction") && object["HitReaction"].IsObject())
	{
		const auto& hitReaction = object["HitReaction"];
		const auto readFloat = [&hitReaction](const char* name, float& value)
		{
			if (hitReaction.HasMember(name) && hitReaction[name].IsNumber())
			{
				value = hitReaction[name].GetFloat();
			}
		};
		readFloat("Strength", m_hitReaction.Strength);
		readFloat("Stiffness", m_hitReaction.Stiffness);
		readFloat("Damping", m_hitReaction.Damping);
		readFloat("Falloff", m_hitReaction.Falloff);
		readFloat("MaxAngle", m_hitReaction.MaxAngle);
		if (hitReaction.HasMember("Spread") && hitReaction["Spread"].IsInt())
		{
			m_hitReaction.Spread = hitReaction["Spread"].GetInt();
		}
	}
}

#ifdef EDITOR
void AnimatorComponent::ComponentEditor()
{
	auto meshComponent = m_owner->GetComponentOfType<MeshComponent>();
	if (!meshComponent || !meshComponent->GetMesh() || !meshComponent->GetMesh()->HasSkeleton())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Needs a mesh component with an animated model");
	}

	int removeClip = -1;
	for (size_t i = 0; i < m_clips.size(); i++)
	{
		ImGui::PushID(static_cast<int>(i));
		bool isDefault = m_defaultClip == static_cast<int>(i);
		if (ImGui::RadioButton("##Default", isDefault))
		{
			m_defaultClip = static_cast<int>(i);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Played on start");
		}
		ImGui::SameLine();
		ImGui::Selectable(ClipDisplayName(m_clips[i]).c_str(), m_base.Current.Clip == static_cast<int>(i), 0, ImVec2(ImGui::GetContentRegionAvail().x - 30.0f, 0.0f));
		if (Editor::GetInstance()->GetDropResource(m_clips[i]))
		{
			m_poseDirty = true;
			m_channelNodes.clear();
		}
		if (ImGui::IsItemClicked())
		{
			PlayClip(static_cast<int>(i), 0.0f);
			m_preview = true;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton("X"))
		{
			removeClip = static_cast<int>(i);
		}
		ImGui::PopID();
	}
	if (removeClip >= 0)
	{
		m_clips.erase(m_clips.begin() + removeClip);
		// Blend spaces and layers refer to clips by index
		ClearRuntimeState();
		m_defaultClip = std::clamp(m_defaultClip, 0, std::max(0, static_cast<int>(m_clips.size()) - 1));
	}

	ImGui::Button("Drop animation here", ImVec2(ImGui::GetContentRegionAvail().x, 0.0f));
	std::shared_ptr<AnimationClip> droppedClip;
	if (Editor::GetInstance()->GetDropResource(droppedClip))
	{
		AddClip(droppedClip);
	}
	ImGui::Separator();

	ImGui::PushItemWidth(104);
	ImGui::DragFloat("Speed Multiplier", &m_speed, 0.01f, -10.0f, 10.0f);
	ImGui::PopItemWidth();
	if (ImGui::IsItemHovered())
	{
		ImGui::SetTooltip("Multiplies the speed of every clip. Speed and looping of a clip are set on the .anim file in the asset inspector");
	}
	ImGui::Checkbox("Play On Start", &m_playOnStart);

	if (ImGui::CollapsingHeader("Hit Reactions"))
	{
		ImGui::PushItemWidth(104);
		ImGui::DragFloat("Strength", &m_hitReaction.Strength, 0.01f, 0.0f, 10.0f);
		ImGui::DragFloat("Stiffness", &m_hitReaction.Stiffness, 1.0f, 1.0f, 1000.0f, "%.0f");
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Spring pulling the bones back, higher returns faster");
		}
		ImGui::DragFloat("Damping", &m_hitReaction.Damping, 0.01f, 0.0f, 2.0f);
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("1 returns without overshooting, lower wobbles back");
		}
		ImGui::DragInt("Spread", &m_hitReaction.Spread, 0.05f, 0, 8);
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("How many parents of the hit bone bend along");
		}
		ImGui::DragFloat("Falloff", &m_hitReaction.Falloff, 0.01f, 0.0f, 1.0f);
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Each parent bends this much of the bone below it");
		}
		ImGui::DragFloat("Max Angle", &m_hitReaction.MaxAngle, 0.5f, 0.0f, 90.0f, "%.0f deg");
		ImGui::PopItemWidth();

		// Tries the settings: a push from the front at chest height (Lua: AddHitReaction(position, force))
		auto mesh = m_owner->GetComponentOfType<MeshComponent>();
		if (mesh && mesh->GetMesh() && ImGui::Button("Test Hit"))
		{
			const auto& model = mesh->GetMesh();
			const Math::Vector3 low = model->GetBoundingBoxMin();
			const Math::Vector3 high = model->GetBoundingBoxMax();
			const Math::Vector3 chest(0.5f * (low.x + high.x), low.y + 0.72f * (high.y - low.y), 0.5f * (low.z + high.z));
			const Math::Vector3 front = m_owner->GetFront();
			AddHitReaction(chest.Transform(m_owner->GetWorldMatrix()) + front * 0.1f, front * -2.0f);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Pushes the chest from the front, like a shot");
		}
	}
	// Update only runs while the game plays (or below for the preview), Test Hit should also spring back in the editor
	if (!Editor::GetInstance()->IsStarted() && !m_preview)
	{
		UpdateHitReactions(ImGui::GetIO().DeltaTime);
	}

	// Blend spaces and layers come from scripts, shown while the game runs
	if (!m_blendSpaces.empty() || !m_layers.empty())
	{
		ImGui::Separator();
		ImGui::TextDisabled("Set up by scripts");
		for (const auto& blendSpace : m_blendSpaces)
		{
			const std::vector<float> weights = GetBlendWeights(blendSpace);
			if (blendSpace.Dimensions == 1)
			{
				ImGui::Text("Blend space %s: %.2f", blendSpace.Name.c_str(), blendSpace.X);
			}
			else
			{
				ImGui::Text("Blend space %s: %.2f, %.2f", blendSpace.Name.c_str(), blendSpace.X, blendSpace.Y);
			}
			ImGui::Indent();
			for (size_t i = 0; i < weights.size(); i++)
			{
				if (weights[i] > 0.001f)
				{
					const int clip = blendSpace.Entries[i].Clip;
					ImGui::Text("%s %.2f", clip >= 0 && clip < static_cast<int>(m_clips.size()) ? ClipDisplayName(m_clips[clip]).c_str() : "?", weights[i]);
				}
			}
			ImGui::Unindent();
		}
		for (const auto& layer : m_layers)
		{
			const PlayState& current = layer.Playback.Current;
			const std::string source = current.BlendSpace >= 0 && current.BlendSpace < static_cast<int>(m_blendSpaces.size())
				? m_blendSpaces[current.BlendSpace].Name
				: (current.Clip >= 0 && current.Clip < static_cast<int>(m_clips.size()) ? ClipDisplayName(m_clips[current.Clip]) : "None");
			ImGui::Text("Layer %s: %s%s, weight %.2f%s%s", layer.Name.c_str(), source.c_str(), layer.Additive ? " (additive)" : "",
				layer.Weight, layer.MaskBone.empty() ? "" : ", from ", layer.MaskBone.c_str());
		}
	}

	// Update is only called while the simulation runs, the preview plays the clip in the editor
	ImGui::Separator();
	if (ImGui::Checkbox("Preview", &m_preview))
	{
		if (m_preview && !m_base.Current.HasSource() && !m_clips.empty())
		{
			PlayClip(std::clamp(m_defaultClip, 0, static_cast<int>(m_clips.size()) - 1), 0.0f);
		}
		else if (!m_preview)
		{
			ClearRuntimeState();
		}
	}
	if (m_preview && m_base.Current.HasSource())
	{
		if (!Editor::GetInstance()->IsStarted())
		{
			// Follows edits of the clip's looping in the asset inspector
			PlayState& current = m_base.Current;
			if (current.Clip >= 0 && current.Clip < static_cast<int>(m_clips.size()) && m_clips[current.Clip])
			{
				current.Looping = m_clips[current.Clip]->IsLooping();
			}
			Update(ImGui::GetIO().DeltaTime);
		}
		float time = GetTime();
		if (ImGui::SliderFloat("Time", &time, 0.0f, GetDuration(), "%.2f s"))
		{
			SetTime(time);
		}
	}
}
#endif // EDITOR
