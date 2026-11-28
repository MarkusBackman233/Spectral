#include "ArmIKComponent.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "Model.h"
#include "Logger.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#include "iRender.h"
#include "Editor.h"
#endif // EDITOR

namespace
{
	Math::Vector3 Row(const Math::Matrix& matrix, int row)
	{
		return Math::Vector3(matrix.data[row][0], matrix.data[row][1], matrix.data[row][2]);
	}

	void SetRow(Math::Matrix& matrix, int row, const Math::Vector3& value)
	{
		matrix.data[row][0] = value.x;
		matrix.data[row][1] = value.y;
		matrix.data[row][2] = value.z;
	}

	Math::Vector3 AnyPerpendicular(const Math::Vector3& direction)
	{
		const Math::Vector3 other = std::abs(direction.y) < 0.9f ? Math::Vector3(0.0f, 1.0f, 0.0f) : Math::Vector3(1.0f, 0.0f, 0.0f);
		return (other - direction * other.Dot(direction)).GetNormal();
	}

	// Rotation that turns the direction of from into the direction of to (row vectors: v * R).
	// MakeRotationAA is the column vector matrix, for row vectors it turns the other way, hence -angle
	Math::Matrix RotationFromTo(const Math::Vector3& from, const Math::Vector3& to)
	{
		const float fromLength = from.Length();
		const float toLength = to.Length();
		if (fromLength < 1e-8f || toLength < 1e-8f)
		{
			return Math::Matrix();
		}
		const Math::Vector3 a = from / fromLength;
		const Math::Vector3 b = to / toLength;
		Math::Vector3 axis = a.Cross(b);
		const float sine = axis.Length();
		const float cosine = std::clamp(a.Dot(b), -1.0f, 1.0f);
		if (sine < 1e-7f)
		{
			if (cosine > 0.0f)
			{
				return Math::Matrix();
			}
			axis = AnyPerpendicular(a);
		}
		else
		{
			axis = axis / sine;
		}
		return Math::Matrix::MakeRotationAA(axis, -std::atan2(sine, cosine));
	}

	// A model space transform turned around a model space point
	Math::Matrix RotateAbout(const Math::Matrix& model, const Math::Matrix& rotation, const Math::Vector3& pivot)
	{
		return model * Math::Matrix::MakeTranslation(-pivot) * rotation * Math::Matrix::MakeTranslation(pivot);
	}

	void ModelPose(const Skeleton& skeleton, const std::vector<Math::Matrix>& local, std::vector<Math::Matrix>& model)
	{
		const auto& nodes = skeleton.Nodes;
		model.resize(nodes.size());
		for (size_t i = 0; i < nodes.size(); i++)
		{
			model[i] = nodes[i].Parent >= 0 ? local[i] * model[nodes[i].Parent] : local[i];
		}
	}

	// Local transform that puts a node at a model space transform, its parent staying where it is
	void SetModel(const Skeleton& skeleton, std::vector<Math::Matrix>& local, const std::vector<Math::Matrix>& model, int32_t node, const Math::Matrix& newModel)
	{
		const int32_t parent = skeleton.Nodes[node].Parent;
		local[node] = parent >= 0 ? newModel * model[parent].GetInverse() : newModel;
	}

	bool IsBelow(const Skeleton& skeleton, int32_t node, int32_t ancestor)
	{
		for (int32_t parent = node >= 0 ? skeleton.Nodes[node].Parent : -1; parent >= 0; parent = skeleton.Nodes[parent].Parent)
		{
			if (parent == ancestor)
			{
				return true;
			}
		}
		return false;
	}

	std::string ToLower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	bool Contains(const std::string& text, const char* part)
	{
		return text.find(part) != std::string::npos;
	}

	// "mixamorig:LeftArm" -> "LeftArm"
	std::string WithoutNamespace(const std::string& name)
	{
		const size_t colon = name.find_last_of(':');
		return colon == std::string::npos ? name : name.substr(colon + 1);
	}

	// 'L', 'R' or 0: LeftArm, LArmUpper1, L_UpperArm, upperarm_l, Bip01 L UpperArm
	char SideOf(const std::string& name)
	{
		const std::string core = WithoutNamespace(name);
		const std::string lower = ToLower(core);
		if (Contains(lower, "left"))
		{
			return 'L';
		}
		if (Contains(lower, "right"))
		{
			return 'R';
		}
		if (core.size() >= 2 && (core[0] == 'L' || core[0] == 'R' || core[0] == 'l' || core[0] == 'r'))
		{
			const char next = core[1];
			if (std::isupper(static_cast<unsigned char>(next)) || next == '_' || next == '.' || next == ' ')
			{
				return static_cast<char>(std::toupper(static_cast<unsigned char>(core[0])));
			}
		}
		for (const char side : { 'l', 'r' })
		{
			for (const char separator : { '_', '.', ' ' })
			{
				const std::string suffix{ separator, side };
				const std::string middle{ separator, side, separator };
				if ((lower.size() >= 2 && lower.compare(lower.size() - 2, 2, suffix) == 0) || Contains(lower, middle.c_str()))
				{
					return static_cast<char>(std::toupper(static_cast<unsigned char>(side)));
				}
			}
		}
		return 0;
	}

	Json::Array MatrixToJson(const Math::Matrix& matrix)
	{
		Json::Array array;
		for (size_t i = 0; i < 16; i++)
		{
			array.push_back(matrix.data[i / 4][i % 4]);
		}
		return array;
	}
}

ArmIKComponent::ArmIKComponent(GameObject* owner)
	: Component(owner)
{
}

ArmIKComponent::ArmIKComponent(GameObject* owner, ArmIKComponent* other)
	: Component(owner)
	, m_arms(other->m_arms)
{
}

std::vector<ArmIKComponent::Arm> ArmIKComponent::AutoSetup(const Model& model)
{
	enum Category { Upper, Lower, Hand, None };
	const auto& nodes = model.m_skeleton.Nodes;
	const auto categoryOf = [](const std::string& name)
	{
		std::string core = ToLower(WithoutNamespace(name));
		while (!core.empty() && (std::isdigit(static_cast<unsigned char>(core.back())) || core.back() == '_' || core.back() == ' ' || core.back() == '.'))
		{
			core.pop_back();
		}
		const bool finger = Contains(core, "thumb") || Contains(core, "index") || Contains(core, "middle") || Contains(core, "mid") ||
			Contains(core, "ring") || Contains(core, "pinky") || Contains(core, "finger") || Contains(core, "end");
		if (Contains(core, "hand") && !finger)
		{
			return Hand;
		}
		if (Contains(core, "forearm") || Contains(core, "lowerarm") || Contains(core, "lower_arm") || Contains(core, "lower arm") || Contains(core, "armlower"))
		{
			return Lower;
		}
		const bool endsWithArm = core.size() >= 3 && core.compare(core.size() - 3, 3, "arm") == 0;
		if (!Contains(core, "armature") && (Contains(core, "upperarm") || Contains(core, "upper_arm") || Contains(core, "upper arm") || Contains(core, "armupper") || endsWithArm))
		{
			return Upper;
		}
		return None;
	};

	std::vector<Arm> result;
	for (const char side : { 'L', 'R' })
	{
		// The first of each kind in skeleton order is the top one, twist bones below it follow it
		int32_t found[3] = { -1, -1, -1 };
		for (size_t i = 0; i < nodes.size(); i++)
		{
			const Category category = categoryOf(nodes[i].Name);
			if (category != None && found[category] < 0 && SideOf(nodes[i].Name) == side)
			{
				found[category] = static_cast<int32_t>(i);
			}
		}
		if (found[Upper] < 0 || found[Lower] < 0 || found[Hand] < 0 ||
			!IsBelow(model.m_skeleton, found[Lower], found[Upper]) || !IsBelow(model.m_skeleton, found[Hand], found[Lower]))
		{
			continue;
		}
		Arm arm;
		arm.Name = side == 'L' ? "Left" : "Right";
		arm.UpperBone = nodes[found[Upper]].Name;
		arm.LowerBone = nodes[found[Lower]].Name;
		arm.HandBone = nodes[found[Hand]].Name;
		result.push_back(arm);
	}
	return result;
}

bool ArmIKComponent::SolveTwoBone(const Skeleton& skeleton, std::vector<Math::Matrix>& localPose, int32_t upper, int32_t lower, int32_t hand,
	const Math::Matrix& target, float weight, bool matchRotation, const Math::Vector3* pole)
{
	const int32_t count = static_cast<int32_t>(skeleton.Nodes.size());
	if (upper < 0 || lower < 0 || hand < 0 || upper >= count || lower >= count || hand >= count || localPose.size() != skeleton.Nodes.size() ||
		!IsBelow(skeleton, lower, upper) || !IsBelow(skeleton, hand, lower))
	{
		return false;
	}
	weight = std::clamp(weight, 0.0f, 1.0f);
	if (weight <= 0.0f)
	{
		return false;
	}

	std::vector<Math::Matrix> model;
	ModelPose(skeleton, localPose, model);
	const Math::Vector3 a = model[upper].GetPosition();
	const Math::Vector3 b = model[lower].GetPosition();
	const Math::Vector3 c = model[hand].GetPosition();
	const float upperLength = (b - a).Length();
	const float lowerLength = (c - b).Length();
	const float reach = upperLength + lowerLength;
	if (upperLength < 1e-6f || lowerLength < 1e-6f)
	{
		return false;
	}

	// A lower weight moves the goal toward the animated hand, so fading in and out is smooth
	const Math::Vector3 goal = c + (target.GetPosition() - c) * weight;
	const Math::Vector3 toGoal = goal - a;
	const float goalDistance = toGoal.Length();
	if (goalDistance < 1e-6f)
	{
		return false;
	}
	const Math::Vector3 direction = toGoal / goalDistance;
	// Out of reach the arm points straight at the goal, too close it folds as far as it can
	const float margin = reach * 1e-4f;
	const float distance = std::clamp(goalDistance, std::abs(upperLength - lowerLength) + margin, reach - margin);

	// The side the elbow bends to: the pole, else where the animated elbow is
	const auto sideOf = [&direction](const Math::Vector3& vector) { return vector - direction * vector.Dot(direction); };
	Math::Vector3 side = sideOf(pole ? *pole - a : b - a);
	const float straight = upperLength * 1e-3f;
	if (side.LengthSquared() < straight * straight)
	{
		// A straight arm has no side: the bend of the bind pose in the upper bone's space, then elbows down
		std::vector<Math::Matrix> bindLocal(skeleton.Nodes.size());
		for (size_t i = 0; i < skeleton.Nodes.size(); i++)
		{
			bindLocal[i] = skeleton.Nodes[i].LocalBind;
		}
		std::vector<Math::Matrix> bind;
		ModelPose(skeleton, bindLocal, bind);
		const Math::Vector3 bindA = bind[upper].GetPosition();
		const Math::Vector3 bindLine = (bind[hand].GetPosition() - bindA).GetNormal();
		const Math::Vector3 bindElbow = bind[lower].GetPosition() - bindA;
		const Math::Vector3 bindBend = bindElbow - bindLine * bindElbow.Dot(bindLine);
		side = sideOf(bindBend.TransformNormal(bind[upper].GetInverse()).TransformNormal(model[upper]));
		if (side.LengthSquared() < straight * straight)
		{
			side = sideOf(Math::Vector3(0.0f, -1.0f, 0.0f));
		}
		if (side.LengthSquared() < straight * straight)
		{
			side = AnyPerpendicular(direction);
		}
	}
	side.Normalize();

	// Law of cosines: the elbow is x along the line to the goal and h out to the side
	const float along = (upperLength * upperLength - lowerLength * lowerLength + distance * distance) / (2.0f * distance);
	const float out = std::sqrt(std::max(upperLength * upperLength - along * along, 0.0f));
	const Math::Vector3 elbow = a + direction * along + side * out;

	// The upper bone turns around the shoulder to put the elbow there
	SetModel(skeleton, localPose, model, upper, RotateAbout(model[upper], RotationFromTo(b - a, elbow - a), a));
	ModelPose(skeleton, localPose, model);

	// The lower bone turns around the elbow to put the hand on the goal
	const Math::Vector3 newElbow = model[lower].GetPosition();
	const Math::Vector3 wrist = a + direction * distance;
	SetModel(skeleton, localPose, model, lower, RotateAbout(model[lower], RotationFromTo(model[hand].GetPosition() - newElbow, wrist - newElbow), newElbow));

	if (matchRotation)
	{
		ModelPose(skeleton, localPose, model);
		// Rows blended toward the target's and made orthonormal again, scaled like the hand was. Mirrored bones keep
		// their handedness
		const Math::Matrix& current = model[hand];
		Math::Vector3 rows[3];
		float lengths[3];
		for (int i = 0; i < 3; i++)
		{
			const Math::Vector3 from = Row(current, i);
			lengths[i] = from.Length();
			const Math::Vector3 to = Row(target, i).GetNormal();
			rows[i] = from.GetNormal() + (to - from.GetNormal()) * weight;
		}
		const Math::Vector3 t0 = Row(target, 0), t1 = Row(target, 1), t2 = Row(target, 2);
		const float handedness = t0.Cross(t1).Dot(t2) < 0.0f ? -1.0f : 1.0f;
		const Math::Vector3 x = rows[0].GetNormal();
		const Math::Vector3 y = (rows[1] - x * rows[1].Dot(x)).GetNormal();
		const Math::Vector3 z = x.Cross(y) * handedness;
		if (x.LengthSquared() > 0.5f && y.LengthSquared() > 0.5f)
		{
			Math::Matrix newHand = current;
			SetRow(newHand, 0, x * lengths[0]);
			SetRow(newHand, 1, y * lengths[1]);
			SetRow(newHand, 2, z * lengths[2]);
			SetModel(skeleton, localPose, model, hand, newHand);
		}
	}
	return true;
}

void ArmIKComponent::ResizeRuntime()
{
	if (m_runtime.size() != m_arms.size())
	{
		m_runtime.resize(m_arms.size());
	}
}

bool ArmIKComponent::IsActive() const
{
	for (size_t i = 0; i < m_arms.size(); i++)
	{
		if (m_arms[i].Weight > 0.0f && (!m_arms[i].TargetBone.empty() || (i < m_runtime.size() && m_runtime[i].HasWorldTarget)))
		{
			return true;
		}
	}
	return false;
}

void ArmIKComponent::ApplyPose(const Model& model, std::vector<Math::Matrix>& localPose)
{
	const Skeleton& skeleton = model.m_skeleton;
	if (localPose.size() != skeleton.Nodes.size())
	{
		return;
	}
	ModelPose(skeleton, localPose, m_inputModel);
	m_inputModelOwner = &model;
	ResizeRuntime();

	const Math::Matrix toModel = m_owner->GetWorldMatrix().GetInverse();
	std::vector<Math::Matrix> current;
	for (size_t i = 0; i < m_arms.size(); i++)
	{
		const Arm& arm = m_arms[i];
		const Runtime& runtime = m_runtime[i];
		if (arm.Weight <= 0.0f)
		{
			continue;
		}
		const int32_t upper = skeleton.FindNode(arm.UpperBone);
		const int32_t lower = skeleton.FindNode(arm.LowerBone);
		const int32_t hand = skeleton.FindNode(arm.HandBone);
		if (upper < 0 || lower < 0 || hand < 0)
		{
			continue;
		}

		Math::Matrix target;
		bool matchRotation = arm.MatchRotation;
		if (runtime.HasWorldTarget)
		{
			target = runtime.WorldTarget * toModel;
			matchRotation &= runtime.WorldRotation;
		}
		else
		{
			const int32_t targetNode = arm.TargetBone.empty() ? -1 : skeleton.FindNode(arm.TargetBone);
			// A target that moves with the arm itself would chase its own tail
			if (targetNode < 0 || targetNode == upper || IsBelow(skeleton, targetNode, upper))
			{
				continue;
			}
			// After the arms before this one moved (the rifle in the other hand)
			ModelPose(skeleton, localPose, current);
			target = arm.TargetOffset * current[targetNode];
		}
		const Math::Vector3 pole = runtime.Pole.Transform(toModel);
		SolveTwoBone(skeleton, localPose, upper, lower, hand, target, arm.Weight, matchRotation, runtime.HasPole ? &pole : nullptr);
	}
}

void ArmIKComponent::Start()
{
	m_initialArms = m_arms;
	m_runtime.clear();
	ResizeRuntime();
	m_started = true;
}

void ArmIKComponent::Reset()
{
	if (m_started)
	{
		m_arms = m_initialArms;
		m_started = false;
	}
	m_runtime.clear();
}

void ArmIKComponent::Update(float deltaTime)
{
	ResizeRuntime();
	for (size_t i = 0; i < m_arms.size(); i++)
	{
		Runtime& runtime = m_runtime[i];
		if (runtime.WeightRate <= 0.0f)
		{
			continue;
		}
		float& weight = m_arms[i].Weight;
		const float step = runtime.WeightRate * deltaTime;
		weight = std::abs(runtime.TargetWeight - weight) <= step ? runtime.TargetWeight : weight + (runtime.TargetWeight > weight ? step : -step);
		if (weight == runtime.TargetWeight)
		{
			runtime.WeightRate = 0.0f;
		}
	}
}

int ArmIKComponent::FindArm(const std::string& name) const
{
	for (size_t i = 0; i < m_arms.size(); i++)
	{
		if (m_arms[i].Name == name)
		{
			return static_cast<int>(i);
		}
	}
	return -1;
}

bool ArmIKComponent::SetTarget(const std::string& arm, const Math::Vector3& position)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		Logger::Warning("Arm IK on {}: no arm named {}", m_owner->GetName(), arm);
		return false;
	}
	ResizeRuntime();
	m_runtime[index].HasWorldTarget = true;
	m_runtime[index].WorldRotation = false;
	m_runtime[index].WorldTarget = Math::Matrix::MakeTranslation(position);
	return true;
}

bool ArmIKComponent::SetTargetTransform(const std::string& arm, const Math::Matrix& world)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		Logger::Warning("Arm IK on {}: no arm named {}", m_owner->GetName(), arm);
		return false;
	}
	ResizeRuntime();
	m_runtime[index].HasWorldTarget = true;
	m_runtime[index].WorldRotation = true;
	m_runtime[index].WorldTarget = world;
	return true;
}

bool ArmIKComponent::ClearTarget(const std::string& arm)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		return false;
	}
	ResizeRuntime();
	m_runtime[index].HasWorldTarget = false;
	return true;
}

bool ArmIKComponent::SetTargetBone(const std::string& arm, const std::string& bone, const Math::Matrix& offset)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		Logger::Warning("Arm IK on {}: no arm named {}", m_owner->GetName(), arm);
		return false;
	}
	ResizeRuntime();
	m_arms[index].TargetBone = bone;
	m_arms[index].TargetOffset = offset;
	m_runtime[index].HasWorldTarget = false;
	return true;
}

bool ArmIKComponent::SetWeight(const std::string& arm, float weight, float fadeSeconds)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		Logger::Warning("Arm IK on {}: no arm named {}", m_owner->GetName(), arm);
		return false;
	}
	ResizeRuntime();
	weight = std::clamp(weight, 0.0f, 1.0f);
	Runtime& runtime = m_runtime[index];
	runtime.TargetWeight = weight;
	if (fadeSeconds <= 0.0f)
	{
		m_arms[index].Weight = weight;
		runtime.WeightRate = 0.0f;
	}
	else
	{
		runtime.WeightRate = std::max(std::abs(weight - m_arms[index].Weight) / fadeSeconds, 1e-6f);
	}
	return true;
}

float ArmIKComponent::GetWeight(const std::string& arm) const
{
	const int index = FindArm(arm);
	return index >= 0 ? m_arms[index].Weight : 0.0f;
}

bool ArmIKComponent::SetPole(const std::string& arm, const Math::Vector3& position)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		Logger::Warning("Arm IK on {}: no arm named {}", m_owner->GetName(), arm);
		return false;
	}
	ResizeRuntime();
	m_runtime[index].HasPole = true;
	m_runtime[index].Pole = position;
	return true;
}

bool ArmIKComponent::ClearPole(const std::string& arm)
{
	const int index = FindArm(arm);
	if (index < 0)
	{
		return false;
	}
	ResizeRuntime();
	m_runtime[index].HasPole = false;
	return true;
}

Json::Object ArmIKComponent::SaveComponent()
{
	Json::Object object;
	Json::Array arms;
	for (const auto& arm : m_arms)
	{
		Json::Object entry;
		entry.emplace("Name", arm.Name);
		entry.emplace("Upper", arm.UpperBone);
		entry.emplace("Lower", arm.LowerBone);
		entry.emplace("Hand", arm.HandBone);
		entry.emplace("TargetBone", arm.TargetBone);
		entry.emplace("TargetOffset", MatrixToJson(arm.TargetOffset));
		entry.emplace("Weight", arm.Weight);
		entry.emplace("MatchRotation", arm.MatchRotation);
		arms.push_back(entry);
	}
	object.emplace("Arms", arms);
	return object;
}

void ArmIKComponent::LoadComponent(const rapidjson::Value& object)
{
	m_arms.clear();
	m_runtime.clear();
	if (!object.HasMember("Arms") || !object["Arms"].IsArray())
	{
		return;
	}
	const auto readString = [](const rapidjson::Value& entry, const char* key)
	{
		return entry.HasMember(key) && entry[key].IsString() ? std::string(entry[key].GetString()) : std::string();
	};
	for (const auto& entry : object["Arms"].GetArray())
	{
		if (!entry.IsObject())
		{
			continue;
		}
		Arm arm;
		arm.Name = readString(entry, "Name");
		arm.UpperBone = readString(entry, "Upper");
		arm.LowerBone = readString(entry, "Lower");
		arm.HandBone = readString(entry, "Hand");
		arm.TargetBone = readString(entry, "TargetBone");
		if (entry.HasMember("TargetOffset") && entry["TargetOffset"].IsArray() && entry["TargetOffset"].Size() == 16)
		{
			for (rapidjson::SizeType i = 0; i < 16; i++)
			{
				arm.TargetOffset.data[i / 4][i % 4] = entry["TargetOffset"][i].GetFloat();
			}
		}
		if (entry.HasMember("Weight") && entry["Weight"].IsNumber())
		{
			arm.Weight = entry["Weight"].GetFloat();
		}
		if (entry.HasMember("MatchRotation") && entry["MatchRotation"].IsBool())
		{
			arm.MatchRotation = entry["MatchRotation"].GetBool();
		}
		m_arms.push_back(arm);
	}
}

#ifdef EDITOR
bool ArmIKComponent::GetTargetWorld(int arm, Math::Matrix& world)
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	if (!mesh || !mesh->GetMesh() || arm < 0 || arm >= static_cast<int>(m_arms.size()) || m_arms[arm].TargetBone.empty())
	{
		return false;
	}
	Math::Matrix bone;
	if (!mesh->GetBoneModelMatrix(m_arms[arm].TargetBone, bone))
	{
		return false;
	}
	world = m_arms[arm].TargetOffset * bone * m_owner->GetWorldMatrix();
	return true;
}

void ArmIKComponent::SetTargetWorld(int arm, const Math::Matrix& world)
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	Math::Matrix bone;
	if (!mesh || arm < 0 || arm >= static_cast<int>(m_arms.size()) || !mesh->GetBoneModelMatrix(m_arms[arm].TargetBone, bone))
	{
		return;
	}
	m_arms[arm].TargetOffset = world * m_owner->GetWorldMatrix().GetInverse() * bone.GetInverse();
}

void ArmIKComponent::ComponentEditor()
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	auto model = mesh ? mesh->GetMesh() : nullptr;
	if (!model || !model->HasSkeleton())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Needs a mesh component with a skinned model");
		return;
	}
	const auto& skeleton = model->m_skeleton;
	const auto& nodes = skeleton.Nodes;

	// A new component starts with the arms found by name (one undo step)
	if (m_arms.empty() && !Editor::GetInstance()->IsStarted())
	{
		m_arms = AutoSetup(*model);
	}
	if (ImGui::Button("Auto Setup"))
	{
		m_arms = AutoSetup(*model);
		m_editedTarget = -1;
	}
	ImGui::SetItemTooltip("Replaces the list with the left and right arm found by their bone names");
	ImGui::SameLine();
	if (ImGui::Button("Add Arm"))
	{
		Arm arm;
		arm.Name = "Arm" + std::to_string(m_arms.size() + 1);
		m_arms.push_back(arm);
	}
	if (m_arms.empty())
	{
		ImGui::TextDisabled("No arms found by name, add them with Add Arm");
	}

	const auto boneCombo = [&nodes](const char* label, std::string& bone, bool allowNone)
	{
		bool changed = false;
		ImGui::SetNextItemWidth(-80.0f);
		if (ImGui::BeginCombo(label, bone.empty() ? "(None)" : bone.c_str()))
		{
			if (allowNone && ImGui::Selectable("(None)", bone.empty()))
			{
				bone.clear();
				changed = true;
			}
			for (const auto& node : nodes)
			{
				if (ImGui::Selectable(node.Name.c_str(), node.Name == bone))
				{
					changed = node.Name != bone;
					bone = node.Name;
				}
			}
			ImGui::EndCombo();
		}
		return changed;
	};

	int remove = -1;
	for (size_t i = 0; i < m_arms.size(); i++)
	{
		Arm& arm = m_arms[i];
		ImGui::PushID(static_cast<int>(i));
		const std::string header = (arm.Name.empty() ? std::string("Arm") : arm.Name) + "###Arm";
		if (ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			char name[64] = {};
			strncpy_s(name, arm.Name.c_str(), sizeof(name) - 1);
			ImGui::SetNextItemWidth(-80.0f);
			if (ImGui::InputText("Name", name, sizeof(name)))
			{
				arm.Name = name;
			}
			ImGui::SetItemTooltip("Scripts refer to the arm by this name");
			boneCombo("Upper", arm.UpperBone, false);
			ImGui::SetItemTooltip("Upper arm, turns at the shoulder");
			boneCombo("Lower", arm.LowerBone, false);
			ImGui::SetItemTooltip("Forearm, turns at the elbow");
			boneCombo("Hand", arm.HandBone, false);
			ImGui::SetItemTooltip("The bone that reaches the target");

			const int32_t upper = skeleton.FindNode(arm.UpperBone);
			const int32_t lower = skeleton.FindNode(arm.LowerBone);
			const int32_t hand = skeleton.FindNode(arm.HandBone);
			if (upper < 0 || lower < 0 || hand < 0 || !IsBelow(skeleton, lower, upper) || !IsBelow(skeleton, hand, lower))
			{
				ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Lower has to be below Upper and Hand below Lower");
			}

			const std::string previousTarget = arm.TargetBone;
			if (boneCombo("Target", arm.TargetBone, true) && hand >= 0 && !arm.TargetBone.empty() &&
				m_inputModelOwner == model.get() && m_inputModel.size() == nodes.size())
			{
				// A new target starts where the hand is, so picking it doesn't throw the arm somewhere
				const int32_t target = skeleton.FindNode(arm.TargetBone);
				if (target >= 0)
				{
					arm.TargetOffset = m_inputModel[hand] * m_inputModel[target].GetInverse();
				}
			}
			ImGui::SetItemTooltip("Bone of this model the hand reaches for, e.g. the weapon bone for the support hand.\n(None) = only targets set by scripts");
			const int32_t targetNode = arm.TargetBone.empty() ? -1 : skeleton.FindNode(arm.TargetBone);
			if (targetNode >= 0 && (targetNode == upper || IsBelow(skeleton, targetNode, upper)))
			{
				ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "The target moves with this arm, it is ignored");
			}
			if (targetNode >= 0)
			{
				const bool canCapture = hand >= 0 && m_inputModelOwner == model.get() && m_inputModel.size() == nodes.size();
				ImGui::BeginDisabled(!canCapture);
				if (ImGui::Button("Capture Hand"))
				{
					arm.TargetOffset = m_inputModel[hand] * m_inputModel[targetNode].GetInverse();
				}
				ImGui::EndDisabled();
				ImGui::SetItemTooltip("The target becomes where the animated hand is now, relative to the target bone.\nPose the animation (preview) so the hand is right, then capture");
				ImGui::SameLine();
				bool editing = m_editedTarget == static_cast<int>(i);
				if (ImGui::Checkbox("Move Target", &editing))
				{
					m_editedTarget = editing ? static_cast<int>(i) : -1;
					if (editing)
					{
						mesh->SetSelectedBone(-1);
					}
				}
				ImGui::SetItemTooltip("The viewport gizmo moves and turns the target (W / E)");
				ImGui::SameLine();
				if (ImGui::Button("Reset Offset"))
				{
					arm.TargetOffset = Math::Matrix();
				}
				ImGui::SetItemTooltip("The hand goes to the target bone itself");
			}
			else if (m_editedTarget == static_cast<int>(i))
			{
				m_editedTarget = -1;
			}

			ImGui::SetNextItemWidth(-80.0f);
			ImGui::SliderFloat("Weight", &arm.Weight, 0.0f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("0 = the animation, 1 = the hand on the target");
			ImGui::Checkbox("Match Rotation", &arm.MatchRotation);
			ImGui::SetItemTooltip("The hand also turns like the target, off = it keeps the animated rotation");
			ImGui::SameLine();
			if (ImGui::SmallButton("Remove"))
			{
				remove = static_cast<int>(i);
			}
		}
		ImGui::PopID();
	}
	if (remove >= 0)
	{
		m_arms.erase(m_arms.begin() + remove);
		m_editedTarget = -1;
	}
	ImGui::TextDisabled("Scripts set world targets, weights and elbow poles while the game plays");
}

void ArmIKComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	if (!mesh || !mesh->GetMesh())
	{
		return;
	}
	const Math::Matrix& world = m_owner->GetWorldMatrix();
	for (size_t i = 0; i < m_arms.size(); i++)
	{
		Math::Matrix target;
		if (i < m_runtime.size() && m_runtime[i].HasWorldTarget)
		{
			target = m_runtime[i].WorldTarget;
		}
		else if (!GetTargetWorld(static_cast<int>(i), target))
		{
			continue;
		}
		const Math::Vector4 color = m_editedTarget == static_cast<int>(i) ? Math::Vector4(1.0f, 0.75f, 0.25f, 1.0f) : Math::Vector4(0.3f, 1.0f, 0.5f, 1.0f);
		const Math::Vector3 position = target.GetPosition();
		const float size = 0.04f * (std::abs(world.GetScale().x) + std::abs(world.GetScale().y) + std::abs(world.GetScale().z)) / 3.0f;
		Render::DrawWireSphere(position, size * 0.5f, color);
		// The target's axes, the hand turns to them with Match Rotation
		Render::DrawLineOnTop(position, position + Row(target, 0).GetNormal() * size * 2.0f, Math::Vector4(1.0f, 0.2f, 0.2f, 1.0f));
		Render::DrawLineOnTop(position, position + Row(target, 1).GetNormal() * size * 2.0f, Math::Vector4(0.2f, 1.0f, 0.2f, 1.0f));
		Render::DrawLineOnTop(position, position + Row(target, 2).GetNormal() * size * 2.0f, Math::Vector4(0.3f, 0.5f, 1.0f, 1.0f));
		Math::Matrix hand;
		if (mesh->GetBoneModelMatrix(m_arms[i].HandBone, hand))
		{
			Render::DrawLineOnTop((hand * world).GetPosition(), position, color);
		}
	}
}
#endif // EDITOR
