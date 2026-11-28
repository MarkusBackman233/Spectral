#include "RagdollComponent.h"
#include "GameObject.h"
#include "MeshComponent.h"
#include "Model.h"
#include "Mesh.h"
#include "PhysXManager.h"
#include "Logger.h"
#include <algorithm>
#include <cfloat>
#include <cstring>
#include <format>
#include <functional>
#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#include "iRender.h"
#include "Editor.h"
#endif // EDITOR

using namespace physx;

namespace
{
	uint32_t s_nextRagdollId = 1;

	Math::Matrix ToMatrix(const PxTransform& transform)
	{
		const PxMat44 matrix(transform);
		Math::Matrix result;
		static_assert(sizeof(PxMat44) == sizeof(result.data), "Matrix and PxMat44 must have the same layout");
		std::memcpy(result.data, &matrix, sizeof(PxMat44));
		return result;
	}

	Math::Vector3 Row(const Math::Matrix& matrix, int row)
	{
		return Math::Vector3(matrix.data[row][0], matrix.data[row][1], matrix.data[row][2]);
	}

	// Rigid frame with x along axisX, y as close to hintY as possible
	Math::Matrix MakeFrame(const Math::Vector3& axisX, const Math::Vector3& hintY, const Math::Vector3& position)
	{
		const Math::Vector3 x = axisX.GetNormal();
		Math::Vector3 y = hintY - x * hintY.Dot(x);
		if (y.LengthSquared() < 1e-6f)
		{
			const Math::Vector3 other = std::abs(x.y) < 0.9f ? Math::Vector3(0.0f, 1.0f, 0.0f) : Math::Vector3(1.0f, 0.0f, 0.0f);
			y = other - x * other.Dot(x);
		}
		y.Normalize();
		const Math::Vector3 z = x.Cross(y);

		Math::Matrix frame;
		const Math::Vector3 rows[4] = { x, y, z, position };
		for (int row = 0; row < 4; row++)
		{
			frame.data[row][0] = rows[row].x;
			frame.data[row][1] = rows[row].y;
			frame.data[row][2] = rows[row].z;
			frame.data[row][3] = row == 3 ? 1.0f : 0.0f;
		}
		return frame;
	}

	float Percentile(std::vector<float> values, float fraction)
	{
		if (values.empty())
		{
			return 0.0f;
		}
		const size_t index = std::min(values.size() - 1, static_cast<size_t>(fraction * (values.size() - 1) + 0.5f));
		std::nth_element(values.begin(), values.begin() + index, values.end());
		return values[index];
	}

	// Principal axis of a point cloud by power iteration on its covariance
	Math::Vector3 PrincipalAxis(const std::vector<Math::Vector3>& points, const Math::Vector3& centroid)
	{
		double c[3][3] = {};
		for (const auto& point : points)
		{
			const double d[3] = { point.x - centroid.x, point.y - centroid.y, point.z - centroid.z };
			for (int i = 0; i < 3; i++)
			{
				for (int j = 0; j < 3; j++)
				{
					c[i][j] += d[i] * d[j];
				}
			}
		}
		double v[3] = { 0.3, 1.0, 0.2 };
		for (int iteration = 0; iteration < 32; iteration++)
		{
			double next[3] = {};
			for (int i = 0; i < 3; i++)
			{
				next[i] = c[i][0] * v[0] + c[i][1] * v[1] + c[i][2] * v[2];
			}
			const double length = std::sqrt(next[0] * next[0] + next[1] * next[1] + next[2] * next[2]);
			if (length < 1e-12)
			{
				return Math::Vector3(0.0f, 1.0f, 0.0f);
			}
			for (int i = 0; i < 3; i++)
			{
				v[i] = next[i] / length;
			}
		}
		return Math::Vector3(static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]));
	}

	float SegmentDistance(const Math::Vector3& point, const Math::Vector3& a, const Math::Vector3& b)
	{
		const Math::Vector3 ab = b - a;
		const float lengthSquared = ab.LengthSquared();
		const float t = lengthSquared > 1e-12f ? std::clamp((point - a).Dot(ab) / lengthSquared, 0.0f, 1.0f) : 0.0f;
		return (point - (a + ab * t)).Length();
	}

	// Closest distance between segments p0-p1 and q0-q1
	float SegmentSegmentDistance(const Math::Vector3& p0, const Math::Vector3& p1, const Math::Vector3& q0, const Math::Vector3& q1)
	{
		const Math::Vector3 d1 = p1 - p0;
		const Math::Vector3 d2 = q1 - q0;
		const Math::Vector3 r = p0 - q0;
		const float a = d1.Dot(d1);
		const float e = d2.Dot(d2);
		const float f = d2.Dot(r);
		float s = 0.0f;
		float t = 0.0f;
		if (a <= 1e-12f && e <= 1e-12f)
		{
			return r.Length();
		}
		if (a <= 1e-12f)
		{
			t = std::clamp(f / e, 0.0f, 1.0f);
		}
		else
		{
			const float c = d1.Dot(r);
			if (e <= 1e-12f)
			{
				s = std::clamp(-c / a, 0.0f, 1.0f);
			}
			else
			{
				const float b = d1.Dot(d2);
				const float denominator = a * e - b * b;
				s = denominator > 1e-12f ? std::clamp((b * f - c * e) / denominator, 0.0f, 1.0f) : 0.0f;
				t = (b * s + f) / e;
				if (t < 0.0f)
				{
					t = 0.0f;
					s = std::clamp(-c / a, 0.0f, 1.0f);
				}
				else if (t > 1.0f)
				{
					t = 1.0f;
					s = std::clamp((b - c) / a, 0.0f, 1.0f);
				}
			}
		}
		return ((p0 + d1 * s) - (q0 + d2 * t)).Length();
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

	// "mixamorig:LeftArm2" -> "leftarm", for checks on how a name ends
	std::string CoreName(const std::string& lowerName)
	{
		std::string core = lowerName.substr(lowerName.find_last_of(':') == std::string::npos ? 0 : lowerName.find_last_of(':') + 1);
		while (!core.empty() && (std::isdigit(static_cast<unsigned char>(core.back())) || core.back() == '_' || core.back() == ' ' || core.back() == '.'))
		{
			core.pop_back();
		}
		return core;
	}

	bool EndsWith(const std::string& text, const char* end)
	{
		const size_t length = std::strlen(end);
		return text.size() >= length && text.compare(text.size() - length, length, end) == 0;
	}
}

RagdollComponent::RagdollComponent(GameObject* owner)
	: Component(owner)
	, m_id(s_nextRagdollId++)
{
}

RagdollComponent::RagdollComponent(GameObject* owner, RagdollComponent* other)
	: Component(owner)
	, m_bodies(other->m_bodies)
	, m_mass(other->m_mass)
	, m_id(s_nextRagdollId++)
{
}

RagdollComponent::~RagdollComponent()
{
	if (!PhysXManager::IsShutDown())
	{
		ReleaseBodies();
	}
}

std::shared_ptr<Model> RagdollComponent::GetModel() const
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	return mesh ? mesh->GetMesh() : nullptr;
}

float RagdollComponent::GetOwnerScale() const
{
	const Math::Vector3 scale = m_owner->GetWorldMatrix().GetScale();
	return (std::abs(scale.x) + std::abs(scale.y) + std::abs(scale.z)) / 3.0f;
}

std::vector<RagdollComponent::BodySettings> RagdollComponent::AutoSetup(const Model& model)
{
	enum Category { Pelvis, Spine, Head, UpperArm, Forearm, Thigh, Calf, None };
	const auto& nodes = model.m_skeleton.Nodes;
	std::vector<Category> categories(nodes.size(), None);
	for (size_t i = 0; i < nodes.size(); i++)
	{
		const std::string name = ToLower(nodes[i].Name);
		const std::string core = CoreName(name);
		const bool forearm = Contains(name, "forearm") || Contains(name, "lowerarm") || Contains(name, "lower_arm") || Contains(name, "lower arm");
		const bool thigh = Contains(name, "thigh") || Contains(name, "upleg") || Contains(name, "upperleg") || Contains(name, "legupper") || Contains(name, "upper_leg") || Contains(name, "upper leg");
		if (Contains(name, "pelvis") || Contains(name, "hips"))
			categories[i] = Pelvis;
		else if (Contains(name, "spine") || Contains(name, "chest"))
			categories[i] = Spine;
		else if (Contains(name, "head") && !Contains(name, "top") && !Contains(name, "end"))
			categories[i] = Head;
		else if (forearm)
			categories[i] = Forearm;
		else if (!Contains(name, "armature") && (Contains(name, "upperarm") || Contains(name, "armupper") || Contains(name, "upper_arm") || Contains(name, "upper arm") || EndsWith(core, "arm")))
			categories[i] = UpperArm;
		else if (thigh)
			categories[i] = Thigh;
		else if (Contains(name, "calf") || Contains(name, "shin") || Contains(name, "lowerleg") || Contains(name, "leglower") || Contains(name, "lower_leg") || Contains(name, "lower leg") || (EndsWith(core, "leg") && !Contains(core, "up")))
			categories[i] = Calf;
	}

	// Twist and helper bones below a bone of the same kind (UpperArm1 > UpperArm2) are covered by the first one.
	// The spine keeps up to three bones, the pelvis and the head one
	std::vector<BodySettings> result;
	int spineCount = 0;
	bool hasPelvis = false;
	bool hasHead = false;
	for (size_t i = 0; i < nodes.size(); i++)
	{
		const Category category = categories[i];
		if (category == None)
		{
			continue;
		}
		bool belowSameKind = false;
		for (int32_t parent = nodes[i].Parent; parent >= 0; parent = nodes[parent].Parent)
		{
			belowSameKind |= categories[parent] == category;
		}
		if ((belowSameKind && category != Spine) || (category == Pelvis && hasPelvis) || (category == Head && hasHead) || (category == Spine && spineCount >= 3))
		{
			continue;
		}
		hasPelvis |= category == Pelvis;
		hasHead |= category == Head;
		spineCount += category == Spine ? 1 : 0;

		BodySettings body;
		body.Bone = nodes[i].Name;
		switch (category)
		{
		case Pelvis:   body.Swing = 0.0f;  body.Twist = 0.0f; break;
		case Spine:    body.Swing = 20.0f; body.Twist = 15.0f; break;
		case Head:     body.Swing = 40.0f; body.Twist = 35.0f; break;
		case UpperArm: body.Swing = 70.0f; body.Twist = 40.0f; break;
		case Forearm:  body.Swing = 70.0f; body.Twist = 15.0f; break;
		case Thigh:    body.Swing = 50.0f; body.Twist = 20.0f; break;
		case Calf:     body.Swing = 70.0f; body.Twist = 10.0f; break;
		default: break;
		}
		result.push_back(body);
	}
	return result;
}

std::vector<RagdollComponent::Shape> RagdollComponent::FitShapes(const Model& model, const std::vector<BodySettings>& bodies)
{
	const Skeleton& skeleton = model.m_skeleton;
	const auto& nodes = skeleton.Nodes;
	std::vector<Shape> shapes;
	if (nodes.empty())
	{
		return shapes;
	}

	// Listed bones in skeleton order, so parent bodies come first
	std::vector<int32_t> bodyOfNode(nodes.size(), -1);
	std::vector<std::pair<int32_t, size_t>> listed;
	for (size_t i = 0; i < bodies.size(); i++)
	{
		const int32_t node = skeleton.FindNode(bodies[i].Bone);
		if (node >= 0 && std::none_of(listed.begin(), listed.end(), [node](const auto& entry) { return entry.first == node; }))
		{
			listed.emplace_back(node, i);
		}
	}
	std::sort(listed.begin(), listed.end());
	for (const auto& [node, settings] : listed)
	{
		Shape shape;
		shape.Node = node;
		shape.Settings = settings;
		bodyOfNode[node] = static_cast<int32_t>(shapes.size());
		shapes.push_back(shape);
	}
	if (shapes.empty())
	{
		return shapes;
	}

	// Nodes that aren't bodies belong to the closest body above them
	std::vector<int32_t> ownerBody(nodes.size(), -1);
	for (size_t i = 0; i < nodes.size(); i++)
	{
		ownerBody[i] = bodyOfNode[i] >= 0 ? bodyOfNode[i] : (nodes[i].Parent >= 0 ? ownerBody[nodes[i].Parent] : -1);
	}
	for (auto& shape : shapes)
	{
		const int32_t parent = nodes[shape.Node].Parent;
		shape.ParentBody = parent >= 0 ? ownerBody[parent] : -1;
	}

	std::vector<Math::Matrix> bindLocals(nodes.size());
	for (size_t i = 0; i < nodes.size(); i++)
	{
		bindLocals[i] = nodes[i].LocalBind;
	}
	SkeletonPose bind;
	skeleton.EvaluatePose(bindLocals, bind);

	std::vector<int32_t> nodeOfBone(skeleton.BoneOffsets.size(), -1);
	for (size_t i = 0; i < nodes.size(); i++)
	{
		if (nodes[i].BoneIndex >= 0 && nodes[i].BoneIndex < static_cast<int32_t>(nodeOfBone.size()))
		{
			nodeOfBone[nodes[i].BoneIndex] = static_cast<int32_t>(i);
		}
	}

	// Bind pose vertices in model space, each given to the body of its strongest bone. Rigid meshes hanging from a node
	// count only on a body's own bone (a helmet on the head): a rifle under the hand would stretch the forearm and make
	// the arm the spine's heaviest child, which turned the top spine capsule toward that shoulder
	std::vector<std::vector<Math::Vector3>> points(shapes.size());
	std::vector<std::pair<int32_t, Math::Vector3>> rigidPoints;
	size_t skinnedVertices = 0;
	std::vector<size_t> nodeVertices(nodes.size(), 0);
	Math::Vector3 boundsMin(FLT_MAX, FLT_MAX, FLT_MAX);
	Math::Vector3 boundsMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);
	const auto addPoint = [&](int32_t node, const Math::Vector3& point)
	{
		boundsMin = Math::Vector3(std::min(boundsMin.x, point.x), std::min(boundsMin.y, point.y), std::min(boundsMin.z, point.z));
		boundsMax = Math::Vector3(std::max(boundsMax.x, point.x), std::max(boundsMax.y, point.y), std::max(boundsMax.z, point.z));
		nodeVertices[node]++;
		if (ownerBody[node] >= 0)
		{
			points[ownerBody[node]].push_back(point);
		}
	};
	std::function<void(const SubMesh&)> gather = [&](const SubMesh& subMesh)
	{
		if (const Mesh* mesh = subMesh.m_mesh.get())
		{
			if (mesh->IsSkinned() && mesh->skinWeights.size() == mesh->vertexes.size())
			{
				for (size_t v = 0; v < mesh->vertexes.size(); v++)
				{
					const Mesh::SkinWeight& weight = mesh->skinWeights[v];
					int strongest = 0;
					for (int k = 1; k < 4; k++)
					{
						strongest = weight.weights[k] > weight.weights[strongest] ? k : strongest;
					}
					const uint32_t bone = weight.boneIndices[strongest];
					if (weight.weights[strongest] <= 0.0f || bone >= nodeOfBone.size() || nodeOfBone[bone] < 0)
					{
						continue;
					}
					addPoint(nodeOfBone[bone], mesh->vertexes[v].position.Transform(bind.SkinMatrices[bone]));
					skinnedVertices++;
				}
			}
			else if (subMesh.m_nodeIndex >= 0 && subMesh.m_nodeIndex < static_cast<int32_t>(nodes.size()))
			{
				for (const auto& vertex : mesh->vertexes)
				{
					rigidPoints.emplace_back(subMesh.m_nodeIndex, vertex.position.Transform(subMesh.m_localMatrix));
				}
			}
		}
		for (const auto& child : subMesh.m_submeshes)
		{
			gather(child);
		}
	};
	gather(model.m_root);
	// A model made only of rigid parts uses all of them
	for (const auto& [node, point] : rigidPoints)
	{
		if (skinnedVertices == 0 || bodyOfNode[node] >= 0)
		{
			addPoint(node, point);
		}
	}

	// Vertices of every node and the nodes below it, to find the child a limb points to
	std::vector<size_t> subtreeVertices = nodeVertices;
	for (size_t i = nodes.size(); i-- > 0;)
	{
		if (nodes[i].Parent >= 0)
		{
			subtreeVertices[nodes[i].Parent] += subtreeVertices[i];
		}
	}
	// Without vertices, the size of the skeleton
	if (boundsMin.x > boundsMax.x)
	{
		for (const auto& transform : bind.NodeTransforms)
		{
			const Math::Vector3 position = transform.GetPosition();
			boundsMin = Math::Vector3(std::min(boundsMin.x, position.x), std::min(boundsMin.y, position.y), std::min(boundsMin.z, position.z));
			boundsMax = Math::Vector3(std::max(boundsMax.x, position.x), std::max(boundsMax.y, position.y), std::max(boundsMax.z, position.z));
		}
	}
	const Math::Vector3 extent = boundsMax - boundsMin;
	const float size = std::max(std::max(extent.x, extent.y), std::max(extent.z, 1e-3f));

	// The fitted line of each body, for keeping capsules that aren't joined from overlapping
	struct Fitted
	{
		Math::Vector3 Start;
		Math::Vector3 End;
		bool FromJoint = false;
		bool RadiusSet = false;
	};
	std::vector<Fitted> fitted(shapes.size());

	for (size_t b = 0; b < shapes.size(); b++)
	{
		Shape& shape = shapes[b];
		const int32_t node = shape.Node;
		const Math::Matrix& boneBind = bind.NodeTransforms[node];
		const Math::Vector3 origin = boneBind.GetPosition();
		const std::vector<Math::Vector3>& own = points[b];

		// A limb points to the child with the most vertices below it (calf -> foot, upper arm -> forearm)
		int32_t mainChild = -1;
		for (size_t i = node + 1; i < nodes.size(); i++)
		{
			if (nodes[i].Parent == node && (mainChild < 0 || subtreeVertices[i] > subtreeVertices[mainChild]))
			{
				mainChild = static_cast<int32_t>(i);
			}
		}
		// The first body below that child, where the limb's joint is
		int32_t endBody = -1;
		for (size_t i = mainChild >= 0 ? mainChild : nodes.size(); i < nodes.size() && endBody < 0; i++)
		{
			bool inSubtree = false;
			for (int32_t parent = static_cast<int32_t>(i); parent >= 0 && !inSubtree; parent = nodes[parent].Parent)
			{
				inSubtree = parent == mainChild;
			}
			if (inSubtree && bodyOfNode[i] >= 0)
			{
				endBody = static_cast<int32_t>(i);
			}
		}
		// The joint the capsule runs to. With a body below, its joint. At the end of a chain the first joint down the
		// heaviest children that is a real distance away: past twist bones (forearm -> hand) and, for a head whose
		// children are eye and mouth bones close to it, none, then the capsule follows the vertices
		const float minimumLength = size * 0.08f;
		int32_t target = endBody;
		if (endBody >= 0 && (bind.NodeTransforms[endBody].GetPosition() - origin).Length() < minimumLength)
		{
			// The next body starts where this one does (pelvis and first spine bone): fitted to the vertices
			target = -1;
		}
		else if (target < 0)
		{
			for (int32_t child = mainChild; child >= 0 && target < 0;)
			{
				if ((bind.NodeTransforms[child].GetPosition() - origin).Length() >= minimumLength)
				{
					target = child;
					break;
				}
				int32_t next = -1;
				for (size_t i = child + 1; i < nodes.size(); i++)
				{
					if (nodes[i].Parent == child && (next < 0 || subtreeVertices[i] > subtreeVertices[next]))
					{
						next = static_cast<int32_t>(i);
					}
				}
				child = next;
			}
		}
		const bool segment = target >= 0;

		Math::Vector3 lineOrigin = origin;
		Math::Vector3 axis;
		float t0 = 0.0f;
		float t1 = 0.0f;
		if (segment)
		{
			axis = (bind.NodeTransforms[target].GetPosition() - origin).GetNormal();
			const float jointDistance = (bind.NodeTransforms[target].GetPosition() - origin).Dot(axis);
			if (target == endBody)
			{
				t1 = jointDistance;
			}
			else
			{
				// Over the hand or foot, but not much further: a rifle skinned to the hand would stretch it
				std::vector<float> along;
				for (const auto& point : own)
				{
					along.push_back((point - origin).Dot(axis));
				}
				t1 = std::clamp(Percentile(along, 0.9f), jointDistance, jointDistance * 1.5f);
			}
		}
		else if (own.size() >= 8)
		{
			Math::Vector3 centroid;
			for (const auto& point : own)
			{
				centroid += point;
			}
			centroid /= static_cast<float>(own.size());
			lineOrigin = centroid;
			axis = PrincipalAxis(own, centroid).GetNormal();
			std::vector<float> along;
			for (const auto& point : own)
			{
				along.push_back((point - centroid).Dot(axis));
			}
			t0 = Percentile(along, 0.05f);
			t1 = Percentile(along, 0.95f);
		}
		else
		{
			// Nothing to fit: a small sphere at the bone
			axis = Row(boneBind, 1).GetNormal();
			t1 = size * 0.06f;
		}

		std::vector<float> distances;
		for (const auto& point : own)
		{
			const Math::Vector3 offset = point - lineOrigin;
			const float t = offset.Dot(axis);
			if (t >= t0 && t <= t1)
			{
				distances.push_back((offset - axis * t).Length());
			}
		}
		float length = std::max(t1 - t0, 0.0f);
		float radius = distances.size() >= 4 ? Percentile(distances, 0.65f) : std::max(length * 0.2f, size * 0.03f);
		radius = std::clamp(radius, size * 0.015f, size * 0.12f);

		// Sizes set in the component replace the fitted ones. A limb keeps its start at the joint
		const BodySettings& settings = bodies[shape.Settings];
		if (settings.Radius > 0.0f)
		{
			radius = settings.Radius;
		}
		if (settings.Length > 0.0f)
		{
			if (segment)
			{
				t1 = t0 + settings.Length;
			}
			else
			{
				const float middle = (t0 + t1) * 0.5f;
				t0 = middle - settings.Length * 0.5f;
				t1 = middle + settings.Length * 0.5f;
			}
			length = settings.Length;
		}

		shape.Radius = radius;
		shape.Length = length;
		const Math::Vector3 center = lineOrigin + axis * ((t0 + t1) * 0.5f);
		shape.BodyBind = MakeFrame(axis, Row(boneBind, 1), center);
		shape.BodyToBone = shape.BodyBind * boneBind.GetInverse();
		shape.BoneToBody = shape.BodyToBone.GetInverse();
		fitted[b] = { lineOrigin + axis * t0, lineOrigin + axis * t1, segment, settings.Radius > 0.0f };
	}

	// Fitted radii include the vertices where limbs meet the body (hips, buttocks), so the two thighs crossed each
	// other. Bodies that aren't within two joints of each other (siblings like the legs, an arm and a leg) are made
	// thinner until they only touch. Overlap near a shared joint is fine (thigh and lower spine both start at the
	// pelvis), so the test skips one radius from the joint end of each line
	const auto isClose = [&shapes](size_t a, size_t b)
	{
		const auto within = [&shapes](size_t child, size_t ancestor)
		{
			const int32_t parent = shapes[child].ParentBody;
			return parent == static_cast<int32_t>(ancestor) || (parent >= 0 && shapes[parent].ParentBody == static_cast<int32_t>(ancestor));
		};
		return within(a, b) || within(b, a);
	};
	const auto trimmedStart = [&](size_t b)
	{
		const Fitted& line = fitted[b];
		const Math::Vector3 along = line.End - line.Start;
		const float length = along.Length();
		return line.FromJoint && length > 1e-6f ? line.Start + along * (std::min(shapes[b].Radius, length) / length) : line.Start;
	};
	for (size_t a = 0; a < shapes.size(); a++)
	{
		for (size_t b = a + 1; b < shapes.size(); b++)
		{
			if (isClose(a, b) || (fitted[a].RadiusSet && fitted[b].RadiusSet))
			{
				continue;
			}
			const float sum = shapes[a].Radius + shapes[b].Radius;
			if (SegmentSegmentDistance(trimmedStart(a), fitted[a].End, trimmedStart(b), fitted[b].End) >= sum)
			{
				continue;
			}
			// Down to touching along the whole lines, at most to half the fitted size
			const float distance = SegmentSegmentDistance(fitted[a].Start, fitted[a].End, fitted[b].Start, fitted[b].End);
			if (fitted[a].RadiusSet || fitted[b].RadiusSet)
			{
				const size_t shrink = fitted[a].RadiusSet ? b : a;
				const float other = fitted[a].RadiusSet ? shapes[a].Radius : shapes[b].Radius;
				shapes[shrink].Radius = std::max(distance - other, shapes[shrink].Radius * 0.5f);
			}
			else
			{
				const float factor = std::clamp(distance / sum, 0.5f, 1.0f);
				shapes[a].Radius *= factor;
				shapes[b].Radius *= factor;
			}
		}
	}

	for (Shape& shape : shapes)
	{
		shape.HalfHeight = std::max(0.0f, shape.Length * 0.5f - shape.Radius);
		shape.Volume = 3.14159265f * shape.Radius * shape.Radius * (2.0f * shape.HalfHeight + shape.Radius * 4.0f / 3.0f);
	}
	return shapes;
}

void RagdollComponent::FillFittedSizes(const Model& model, std::vector<BodySettings>& bodies)
{
	// Fitted without the sizes that are set, so each body gets what the fit alone gives it
	std::vector<BodySettings> unset = bodies;
	for (auto& body : unset)
	{
		body.Radius = 0.0f;
		body.Length = 0.0f;
	}
	for (const Shape& shape : FitShapes(model, unset))
	{
		BodySettings& body = bodies[shape.Settings];
		// Rounded to what the inspector shows
		if (body.Radius <= 0.0f)
		{
			body.Radius = std::round(shape.Radius * 1000.0f) / 1000.0f;
		}
		if (body.Length <= 0.0f)
		{
			body.Length = std::round(shape.Length * 1000.0f) / 1000.0f;
		}
	}
}

const std::vector<RagdollComponent::Shape>& RagdollComponent::GetShapes(const Model& model)
{
	std::string key;
	for (const auto& body : m_bodies)
	{
		key += std::format("{}|{}|{}|", body.Bone, body.Radius, body.Length);
	}
	if (m_shapesModel != &model || m_shapesKey != key)
	{
		m_shapes = FitShapes(model, m_bodies);
		m_shapesModel = &model;
		m_shapesKey = key;
	}
	return m_shapes;
}

bool RagdollComponent::GetBodyWorld(const Shape& shape, Math::Matrix& world) const
{
	auto mesh = m_owner->GetComponentOfType<MeshComponent>();
	Math::Matrix bone;
	if (!mesh || !mesh->GetBoneModelMatrix(shape.Node, bone))
	{
		return false;
	}
	// Strips the scale, bodies are rigid
	const PxTransform transform = PhysXManager::MatrixToPxTransform(shape.BodyToBone * bone * m_owner->GetWorldMatrix());
	if (!transform.isValid())
	{
		return false;
	}
	world = ToMatrix(transform);
	return true;
}

void RagdollComponent::Start()
{
	ReleaseBodies();
	m_active = false;
	CreateBodies();
}

void RagdollComponent::Reset()
{
	ReleaseBodies();
	m_active = false;
	m_lastDeltaTime = 0.0f;
	if (m_autoSetupAtStart)
	{
		m_bodies.clear();
		m_autoSetupAtStart = false;
	}
}

void RagdollComponent::OnActiveChanged(bool active)
{
	if (!active)
	{
		ReleaseBodies();
		m_active = false;
	}
}

void RagdollComponent::CreateBodies()
{
	auto model = GetModel();
	if (!model || !model->HasSkeleton())
	{
		Logger::Warning("Ragdoll on {} needs a mesh component with a skinned model, it does nothing", m_owner->GetName());
		return;
	}
	if (m_bodies.empty())
	{
		// Put back on reset, the saved component stays empty
		m_bodies = AutoSetup(*model);
		m_autoSetupAtStart = true;
		if (m_bodies.size() < 3)
		{
			Logger::Warning("Ragdoll on {}: found only {} bones by name ({}), add the bones in the component", m_owner->GetName(), m_bodies.size(), model->GetFilename());
		}
	}
	const auto& shapes = GetShapes(*model);
	if (shapes.empty())
	{
		return;
	}

	float totalVolume = 0.0f;
	std::string summary;
	for (const auto& shape : shapes)
	{
		totalVolume += shape.Volume;
		summary += std::format(" {} (r {:.3f}, length {:.3f})", shape.Settings < m_bodies.size() ? m_bodies[shape.Settings].Bone : "?", shape.Radius, shape.Length);
	}
	Logger::Info("Ragdoll {}: {} bodies,{}", m_owner->GetName(), shapes.size(), summary);

	PhysXManager* physX = PhysXManager::GetInstance();
	const float scale = GetOwnerScale();
	m_currentWorld.assign(shapes.size(), Math::Matrix());
	m_previousWorld.assign(shapes.size(), Math::Matrix());
	for (size_t i = 0; i < shapes.size(); i++)
	{
		const Shape& shape = shapes[i];
		Math::Matrix world;
		if (!GetBodyWorld(shape, world))
		{
			world = ToMatrix(PhysXManager::MatrixToPxTransform(shape.BodyBind * m_owner->GetWorldMatrix()));
		}
		m_currentWorld[i] = world;
		m_previousWorld[i] = world;

		PxRigidDynamic* actor = physX->GetPhysics()->createRigidDynamic(PhysXManager::MatrixToPxTransform(world));
		actor->userData = m_owner;
		// Hitboxes until the ragdoll is activated: raycasts hit them, nothing collides with them
		PxShape* pxShape = physX->GetPhysics()->createShape(
			PxCapsuleGeometry(std::max(shape.Radius * scale, 0.005f), std::max(shape.HalfHeight * scale, 0.001f)),
			*physX->GetDefaultMaterial(), true, PxShapeFlag::eSCENE_QUERY_SHAPE);
		PxFilterData query;
		query.word0 = 1;
		pxShape->setQueryFilterData(query);
		// Bodies of one ragdoll only collide with each other once active, Activate picks the pairs (CustomFilterShader)
		PxFilterData simulation;
		simulation.word2 = m_id;
		pxShape->setSimulationFilterData(simulation);
		actor->attachShape(*pxShape);
		pxShape->release();

		const float mass = totalVolume > 0.0f ? m_mass * shape.Volume / totalVolume : m_mass / shapes.size();
		PxRigidBodyExt::setMassAndUpdateInertia(*actor, std::max(mass, 0.1f));
		actor->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, true);
		actor->setSolverIterationCounts(16, 4);
		actor->setLinearDamping(0.05f);
		actor->setAngularDamping(0.6f);
		actor->setMaxDepenetrationVelocity(3.0f);
		actor->setSleepThreshold(0.1f);
		physX->GetScene()->addActor(*actor);
		m_actors.push_back(actor);
	}
}

void RagdollComponent::ReleaseBodies()
{
	for (PxJoint* joint : m_joints)
	{
		joint->release();
	}
	m_joints.clear();
	for (PxRigidDynamic* actor : m_actors)
	{
		actor->release();
	}
	m_actors.clear();
}

void RagdollComponent::Update(float deltaTime)
{
	if (m_active || m_actors.empty() || m_actors.size() != m_shapes.size())
	{
		return;
	}
	// The hitboxes follow the animation
	m_lastDeltaTime = deltaTime;
	for (size_t i = 0; i < m_shapes.size(); i++)
	{
		Math::Matrix world;
		if (GetBodyWorld(m_shapes[i], world))
		{
			m_previousWorld[i] = m_currentWorld[i];
			m_currentWorld[i] = world;
			m_actors[i]->setGlobalPose(PhysXManager::MatrixToPxTransform(world));
		}
	}
}

void RagdollComponent::Activate(const Math::Vector3& impulse, const Math::Vector3& position)
{
	if (m_active || m_actors.empty() || m_actors.size() != m_shapes.size())
	{
		return;
	}
	m_active = true;
	PxPhysics* physics = PhysXManager::GetInstance()->GetPhysics();

	for (size_t i = 0; i < m_actors.size(); i++)
	{
		PxRigidDynamic* actor = m_actors[i];
		// Start from this frame's pose (Update may not have run yet this frame)
		Math::Matrix world;
		if (GetBodyWorld(m_shapes[i], world))
		{
			if (m_lastDeltaTime <= 0.0f)
			{
				m_previousWorld[i] = world;
			}
			m_currentWorld[i] = world;
		}
		const PxTransform current = PhysXManager::MatrixToPxTransform(m_currentWorld[i]);
		const PxTransform previous = PhysXManager::MatrixToPxTransform(m_previousWorld[i]);
		actor->setGlobalPose(current);
		actor->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, false);

		// The velocity the animation had
		if (m_lastDeltaTime > 0.0f)
		{
			PxVec3 velocity = (current.p - previous.p) / m_lastDeltaTime;
			PxQuat delta = current.q * previous.q.getConjugate();
			if (delta.w < 0.0f)
			{
				delta = -delta;
			}
			float angle = 0.0f;
			PxVec3 axis(1.0f, 0.0f, 0.0f);
			delta.toRadiansAndUnitAxis(angle, axis);
			PxVec3 angular = axis * (angle / m_lastDeltaTime);
			const auto clampLength = [](PxVec3 vector, float maxLength) { const float length = vector.magnitude(); return length > maxLength ? vector * (maxLength / length) : vector; };
			actor->setLinearVelocity(clampLength(velocity, 15.0f));
			actor->setAngularVelocity(clampLength(angular, 20.0f));
		}
	}

	// Bodies of the ragdoll collide with each other (legs don't pass through each other, arms not through the
	// torso), except the ones within two joints and the ones that overlap in the bind pose or in this pose: those
	// would push each other apart. CustomFilterShader: word1 = the body's bit, word3 = the bits it ignores. Bodies
	// past 32 have no bit and collide with nothing of the ragdoll
	const float scale = GetOwnerScale();
	const auto capsule = [this](size_t i, const Math::Matrix& world, float scale, Math::Vector3& a, Math::Vector3& b)
	{
		const Math::Vector3 axis = Row(world, 0).GetNormal() * (m_shapes[i].HalfHeight * scale);
		a = world.GetPosition() - axis;
		b = world.GetPosition() + axis;
	};
	const auto overlaps = [&](size_t i, size_t j, const Math::Matrix& worldI, const Math::Matrix& worldJ, float scale)
	{
		Math::Vector3 a0, a1, b0, b1;
		capsule(i, worldI, scale, a0, a1);
		capsule(j, worldJ, scale, b0, b1);
		return SegmentSegmentDistance(a0, a1, b0, b1) < (m_shapes[i].Radius + m_shapes[j].Radius) * scale * 1.05f;
	};
	const auto withinTwoJoints = [this](size_t child, size_t ancestor)
	{
		const int32_t parent = m_shapes[child].ParentBody;
		return parent == static_cast<int32_t>(ancestor) || (parent >= 0 && m_shapes[parent].ParentBody == static_cast<int32_t>(ancestor));
	};
	const size_t bitCount = std::min<size_t>(m_actors.size(), 32);
	std::vector<uint32_t> ignored(m_actors.size(), 0);
	for (size_t i = 0; i < bitCount; i++)
	{
		for (size_t j = i + 1; j < bitCount; j++)
		{
			if (withinTwoJoints(i, j) || withinTwoJoints(j, i)
				|| overlaps(i, j, m_shapes[i].BodyBind, m_shapes[j].BodyBind, 1.0f)
				|| overlaps(i, j, m_currentWorld[i], m_currentWorld[j], scale))
			{
				ignored[i] |= 1u << j;
				ignored[j] |= 1u << i;
			}
		}
	}
	for (size_t i = 0; i < m_actors.size(); i++)
	{
		PxShape* shape = nullptr;
		m_actors[i]->getShapes(&shape, 1);
		if (shape)
		{
			PxFilterData simulation = shape->getSimulationFilterData();
			simulation.word1 = i < bitCount ? 1u << i : 0u;
			simulation.word3 = ignored[i];
			shape->setSimulationFilterData(simulation);
			shape->setFlag(PxShapeFlag::eSIMULATION_SHAPE, true);
		}
	}

	// Joints at the child bone, with this pose as the middle of the limits
	for (size_t i = 0; i < m_shapes.size(); i++)
	{
		const Shape& shape = m_shapes[i];
		if (shape.ParentBody < 0)
		{
			continue;
		}
		const BodySettings& settings = shape.Settings < m_bodies.size() ? m_bodies[shape.Settings] : BodySettings();
		PxRigidDynamic* child = m_actors[i];
		PxRigidDynamic* parent = m_actors[shape.ParentBody];

		auto mesh = m_owner->GetComponentOfType<MeshComponent>();
		Math::Matrix bone;
		Math::Vector3 anchor = PhysXManager::PxVector3ToVector3(child->getGlobalPose().p);
		if (mesh && mesh->GetBoneModelMatrix(shape.Node, bone))
		{
			anchor = (bone * m_owner->GetWorldMatrix()).GetPosition();
		}
		// The twist axis is the child body's length
		const PxTransform jointWorld(PhysXManager::Vector3ToPxVector3(anchor), child->getGlobalPose().q);
		PxD6Joint* joint = PxD6JointCreate(*physics,
			parent, parent->getGlobalPose().getInverse() * jointWorld,
			child, child->getGlobalPose().getInverse() * jointWorld);
		if (!joint)
		{
			continue;
		}
		const float swing = std::clamp(settings.Swing, 0.0f, 170.0f) * 3.14159265f / 180.0f;
		const float twist = std::clamp(settings.Twist, 0.0f, 170.0f) * 3.14159265f / 180.0f;
		joint->setMotion(PxD6Axis::eTWIST, twist > 0.001f ? PxD6Motion::eLIMITED : PxD6Motion::eLOCKED);
		joint->setMotion(PxD6Axis::eSWING1, swing > 0.001f ? PxD6Motion::eLIMITED : PxD6Motion::eLOCKED);
		joint->setMotion(PxD6Axis::eSWING2, swing > 0.001f ? PxD6Motion::eLIMITED : PxD6Motion::eLOCKED);
		if (twist > 0.001f)
		{
			joint->setTwistLimit(PxJointAngularLimitPair(-twist, twist));
		}
		if (swing > 0.001f)
		{
			joint->setSwingLimit(PxJointLimitCone(swing, swing));
		}
		m_joints.push_back(joint);
	}

	if (impulse.LengthSquared() > 0.0f)
	{
		AddImpulse(impulse, position);
	}
}

int RagdollComponent::FindClosestBody(const Math::Vector3& position) const
{
	int closest = -1;
	float closestDistance = FLT_MAX;
	for (size_t i = 0; i < m_shapes.size() && i < m_actors.size(); i++)
	{
		const PxTransform pose = m_actors[i]->getGlobalPose();
		const Math::Matrix world = ToMatrix(pose);
		const float halfHeight = m_shapes[i].HalfHeight * GetOwnerScale();
		const Math::Vector3 axis = Row(world, 0);
		const Math::Vector3 center = world.GetPosition();
		const float distance = SegmentDistance(position, center - axis * halfHeight, center + axis * halfHeight) - m_shapes[i].Radius * GetOwnerScale();
		if (distance < closestDistance)
		{
			closestDistance = distance;
			closest = static_cast<int>(i);
		}
	}
	return closest;
}

void RagdollComponent::AddImpulse(const Math::Vector3& impulse, const Math::Vector3& position)
{
	if (!m_active)
	{
		return;
	}
	const int body = FindClosestBody(position);
	if (body >= 0)
	{
		PxRigidBodyExt::addForceAtPos(*m_actors[body], PhysXManager::Vector3ToPxVector3(impulse), PhysXManager::Vector3ToPxVector3(position), PxForceMode::eIMPULSE);
	}
}

std::string RagdollComponent::GetClosestBone(const Math::Vector3& position) const
{
	const int body = FindClosestBody(position);
	return body >= 0 && m_shapes[body].Settings < m_bodies.size() ? m_bodies[m_shapes[body].Settings].Bone : std::string();
}

void RagdollComponent::ApplyPose(const Model& model, std::vector<Math::Matrix>& localPose) const
{
	if (!m_active || &model != m_shapesModel || m_actors.size() != m_shapes.size())
	{
		return;
	}
	const auto& nodes = model.m_skeleton.Nodes;
	if (localPose.size() != nodes.size())
	{
		return;
	}

	std::vector<int32_t> bodyOfNode(nodes.size(), -1);
	for (size_t i = 0; i < m_shapes.size(); i++)
	{
		bodyOfNode[m_shapes[i].Node] = static_cast<int32_t>(i);
	}

	// Model space = scale * rigid world * inverse owner, the owner stays where the character died
	const Math::Matrix& ownerWorld = m_owner->GetWorldMatrix();
	const Math::Matrix toModel = ownerWorld.GetInverse();
	const Math::Matrix scale = Math::Matrix::MakeScale(ownerWorld.GetScale());

	std::vector<Math::Matrix> model_(nodes.size());
	for (size_t i = 0; i < nodes.size(); i++)
	{
		const int32_t parent = nodes[i].Parent;
		const int32_t body = bodyOfNode[i];
		if (body >= 0)
		{
			const Math::Matrix bodyModel = scale * ToMatrix(m_actors[body]->getGlobalPose()) * toModel;
			model_[i] = m_shapes[body].BoneToBody * bodyModel;
			localPose[i] = parent >= 0 ? model_[i] * model_[parent].GetInverse() : model_[i];
		}
		else
		{
			model_[i] = parent >= 0 ? localPose[i] * model_[parent] : localPose[i];
		}
	}
}

Json::Object RagdollComponent::SaveComponent()
{
	Json::Object object;
	object.emplace("Mass", m_mass);
	Json::Array bodies;
	for (const auto& body : m_bodies)
	{
		Json::Object entry;
		entry.emplace("Bone", body.Bone);
		entry.emplace("Swing", body.Swing);
		entry.emplace("Twist", body.Twist);
		entry.emplace("Radius", body.Radius);
		entry.emplace("Length", body.Length);
		bodies.push_back(entry);
	}
	object.emplace("Bodies", bodies);
	return object;
}

void RagdollComponent::LoadComponent(const rapidjson::Value& object)
{
	if (object.HasMember("Mass") && object["Mass"].IsNumber())
	{
		m_mass = object["Mass"].GetFloat();
	}
	m_bodies.clear();
	if (object.HasMember("Bodies") && object["Bodies"].IsArray())
	{
		for (const auto& entry : object["Bodies"].GetArray())
		{
			if (!entry.IsObject() || !entry.HasMember("Bone") || !entry["Bone"].IsString())
			{
				continue;
			}
			BodySettings body;
			body.Bone = entry["Bone"].GetString();
			if (entry.HasMember("Swing") && entry["Swing"].IsNumber())
			{
				body.Swing = entry["Swing"].GetFloat();
			}
			if (entry.HasMember("Twist") && entry["Twist"].IsNumber())
			{
				body.Twist = entry["Twist"].GetFloat();
			}
			if (entry.HasMember("Radius") && entry["Radius"].IsNumber())
			{
				body.Radius = entry["Radius"].GetFloat();
			}
			if (entry.HasMember("Length") && entry["Length"].IsNumber())
			{
				body.Length = entry["Length"].GetFloat();
			}
			m_bodies.push_back(body);
		}
	}
}

#ifdef EDITOR
void RagdollComponent::ComponentEditor()
{
	auto model = GetModel();
	if (!model || !model->HasSkeleton())
	{
		ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Needs a mesh component with a skinned model");
		return;
	}
	const auto& nodes = model->m_skeleton.Nodes;

	ImGui::PushItemWidth(104.0f);
	ImGui::DragFloat("Mass (kg)", &m_mass, 0.5f, 1.0f, 500.0f, "%.1f");
	ImGui::PopItemWidth();

	// A new or empty component starts from Auto Setup, so there is something to tweak (one undo step)
	if (m_bodies.empty() && !Editor::GetInstance()->IsStarted())
	{
		m_bodies = AutoSetup(*model);
		FillFittedSizes(*model, m_bodies);
	}

	if (ImGui::Button("Auto Setup"))
	{
		m_bodies = AutoSetup(*model);
		FillFittedSizes(*model, m_bodies);
	}
	if (ImGui::IsItemHovered())
	{
		ImGui::SetTooltip("Replaces the list: pelvis, spine, head, arms and legs found by their bone names, capsules fitted to the mesh");
	}
	ImGui::SameLine();
	if (ImGui::Button("Fit Sizes"))
	{
		for (auto& body : m_bodies)
		{
			body.Radius = 0.0f;
			body.Length = 0.0f;
		}
		FillFittedSizes(*model, m_bodies);
	}
	if (ImGui::IsItemHovered())
	{
		ImGui::SetTooltip("Fits every capsule's radius and length to the mesh again, keeps the bones and limits");
	}
	ImGui::SameLine();
	if (ImGui::Button("Add Bone"))
	{
		BodySettings body;
		body.Bone = nodes.empty() ? "" : nodes.front().Name;
		m_bodies.push_back(body);
		FillFittedSizes(*model, m_bodies);
	}
	if (m_bodies.empty())
	{
		ImGui::TextDisabled("No bones found by name, add them with Add Bone");
	}

	int remove = -1;
	if (!m_bodies.empty() && ImGui::BeginTable("RagdollBodies", 6, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
	{
		ImGui::TableSetupColumn("Bone", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Radius", ImGuiTableColumnFlags_WidthFixed, 44.0f);
		ImGui::TableSetupColumn("Length", ImGuiTableColumnFlags_WidthFixed, 44.0f);
		ImGui::TableSetupColumn("Swing", ImGuiTableColumnFlags_WidthFixed, 38.0f);
		ImGui::TableSetupColumn("Twist", ImGuiTableColumnFlags_WidthFixed, 38.0f);
		ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 20.0f);
		ImGui::TableHeadersRow();
		for (size_t i = 0; i < m_bodies.size(); i++)
		{
			BodySettings& body = m_bodies[i];
			ImGui::PushID(static_cast<int>(i));
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::BeginCombo("##Bone", body.Bone.c_str()))
			{
				for (const auto& node : nodes)
				{
					if (ImGui::Selectable(node.Name.c_str(), node.Name == body.Bone) && node.Name != body.Bone)
					{
						// Another bone gets its own fitted capsule
						body.Bone = node.Name;
						body.Radius = 0.0f;
						body.Length = 0.0f;
						FillFittedSizes(*model, m_bodies);
					}
				}
				ImGui::EndCombo();
			}
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##Radius", &body.Radius, 0.002f, 0.0f, 10.0f, "%.3f");
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Capsule radius (model units), 0 = fitted to the mesh");
			}
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##Length", &body.Length, 0.002f, 0.0f, 10.0f, "%.3f");
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Length along the bone from its joint (model units), 0 = fitted. Shorter than the diameter makes a sphere");
			}
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##Swing", &body.Swing, 0.5f, 0.0f, 170.0f, "%.0f");
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Degrees the bone can bend away from the pose it died in, relative to its parent body");
			}
			ImGui::TableNextColumn();
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##Twist", &body.Twist, 0.5f, 0.0f, 170.0f, "%.0f");
			if (ImGui::IsItemHovered())
			{
				ImGui::SetTooltip("Degrees the bone can turn around its length");
			}
			ImGui::TableNextColumn();
			if (ImGui::SmallButton("X"))
			{
				remove = static_cast<int>(i);
			}
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	if (remove >= 0)
	{
		m_bodies.erase(m_bodies.begin() + remove);
	}
	ImGui::TextDisabled("Capsules are fitted to the skinned vertices, select the object to see them");
}

void RagdollComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	auto model = GetModel();
	if (!model || !model->HasSkeleton())
	{
		return;
	}
	// An empty list shows what Auto Setup will make when the game starts (the shapes are cached by bone names)
	const bool preview = m_bodies.empty();
	if (preview)
	{
		m_bodies = AutoSetup(*model);
	}
	const std::vector<Shape> shapes = GetShapes(*model);
	if (preview)
	{
		m_bodies.clear();
	}
	const float scale = GetOwnerScale();
	const Math::Vector4 color = m_active ? Math::Vector4(1.0f, 0.45f, 0.3f, 1.0f) : Math::Vector4(0.4f, 0.85f, 1.0f, 1.0f);
	for (size_t i = 0; i < shapes.size(); i++)
	{
		Math::Matrix world;
		if (i < m_actors.size())
		{
			world = ToMatrix(m_actors[i]->getGlobalPose());
		}
		else if (!GetBodyWorld(shapes[i], world))
		{
			continue;
		}
		const float radius = shapes[i].Radius * scale;
		const float halfHeight = shapes[i].HalfHeight * scale;
		const Math::Vector3 x = Row(world, 0);
		const Math::Vector3 y = Row(world, 1);
		const Math::Vector3 z = Row(world, 2);
		const Math::Vector3 center = world.GetPosition();
		const Math::Vector3 a = center - x * halfHeight;
		const Math::Vector3 b = center + x * halfHeight;
		Render::DrawWireCircle(a, y, z, radius, color);
		Render::DrawWireCircle(b, y, z, radius, color);
		Render::DrawWireCircle(a, x, y, radius, color);
		Render::DrawWireCircle(b, x, y, radius, color);
		Render::DrawWireCircle(a, x, z, radius, color);
		Render::DrawWireCircle(b, x, z, radius, color);
		Render::DrawLine(a + y * radius, b + y * radius, color);
		Render::DrawLine(a - y * radius, b - y * radius, color);
		Render::DrawLine(a + z * radius, b + z * radius, color);
		Render::DrawLine(a - z * radius, b - z * radius, color);
	}
}
#endif // EDITOR
