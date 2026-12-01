#pragma once
#include "Component.h"
#include "Matrix.h"
#include <vector>

namespace physx
{
    class PxRigidActor;
    class PxDistanceJoint;
}

class GameObject;

// A rope between this object (+ Start Offset) and End Object (+ End Offset), or hanging from this object along its down
// axis (local -y, so the object's rotation decides how it starts out).
// Physics: the only thing PhysX simulates is a distance joint between what the two ends are tied to (the tether: the
// rope's length; Elastic: a spring from there and a hard stop at Max Stretch). An end is tied to the object's body, or the
// nearest parent's (an empty object under a vehicle ties to the vehicle), else pinned in the world at the object.
// Looks: a position based rope on the CPU (Verlet points with gravity and damping, pinned to the two ends, kept off
// static geometry with short ray casts) that drapes and lies on the ground but never pushes anything. It is stepped in
// LateUpdate, after physics, from the drawn (interpolated) positions of what it is tied to.
// A PhysX articulation chain carrying the load blew up behind a driving vehicle: a 2000 kg body, joints and 0.74 kg
// segments in one iterated system, whatever was done to its joints, damping or solver.
// While playing each end has its own attachment (m_ends, first taken from the settings): scripts tie an end to an
// object or a world point and let it go with Attach / Detach (Lua AttachStart / AttachEnd...). In the editor the
// inspector's Move Start / Move End hand the viewport gizmo to an end (ObjectSelector::HandleSelectedBone)
class RopeComponent :
    public Component
{
public:
    struct Settings
    {
        float Length = 3.0f;            // m, 0 with an End Object = the distance between the ends
        int Segments = 12;              // points of the drawn rope
        float Radius = 0.02f;           // m, how far the drawn rope stays off the ground
        float Damping = 0.2f;           // how quickly the drawn rope stops swinging
        bool AttachStart = true;        // off: the start isn't held, with no End Object the rope is loose
        // Elastic: the tether is a spring past Length (off = it can't stretch)
        bool Elastic = false;
        float Stiffness = 500.0f;       // N per meter the rope is stretched
        float MaxStretch = 0.3f;        // the most it stretches, share of Length (a hard stop)
        float StretchDamping = 0.5f;    // damping ratio of the spring, 0 = bounces on and on, 1 = no bounce
        std::string EndObject;          // name of the object the far end is tied to, empty = hangs free
        Math::Vector3 StartOffset = Math::Vector3(0.0f, 0.0f, 0.0f);   // local to this object
        Math::Vector3 EndOffset = Math::Vector3(0.0f, 0.0f, 0.0f);     // local to End Object
        Math::Vector4 Color = Math::Vector4(0.67f, 0.51f, 0.31f, 1.0f);
    };

    RopeComponent(GameObject* owner);
    RopeComponent(GameObject* owner, RopeComponent* other);
    ~RopeComponent();
    Component::Type GetComponentType() override { return Component::Type::Rope; };

    void Start() override;
    void Reset() override;
    void Update(float deltaTime) override;
    void LateUpdate(float deltaTime) override;
    void OnActiveChanged(bool active) override;
    void Render() override;
    Json::Object SaveComponent() override;
    void LoadComponent(const rapidjson::Value& object) override;
#ifdef EDITOR
    void DrawGizmos(bool selected) override;
    void ComponentEditor() override;
#endif // EDITOR

    Settings& GetSettings() { return m_settings; }

    // Editor handles: the end whose point the viewport gizmo moves (HandleStart / HandleEnd), -1 = none
    enum { HandleNone = -1, HandleStart = 0, HandleEnd = 1 };
    int GetEditedHandle() const { return m_editedHandle; }
    void SetEditedHandle(int handle) { m_editedHandle = handle; }
    // World position of an end in the editor (the free end: Length along the object's down axis)
    Math::Vector3 GetHandleWorld(int handle) const;
    // Moves an end there: Start / End Offset, or for a free end the Length (along the down axis, the rotation stays)
    void SetHandleWorld(int handle, const Math::Vector3& position);
    // The direction the rope is laid out in without an End Object: the object's local -y in the world
    Math::Vector3 GetLayDirection() const;
    // The drawn rope's points from start to end (Segments + 1), empty while it isn't simulated
    std::vector<Math::Vector3> GetPoints() const { return m_points; }
    bool IsSimulated() const { return m_built; }

    // Runtime attachments (HandleStart / HandleEnd). object null = the world. worldPoint null = where the rope's end is
    // now; otherwise the end goes there (a point of the object, or of the world). Before the rope is built (the first
    // Update of play) the calls are queued and applied right after it
    void Attach(int end, GameObject* object, const Math::Vector3* worldPoint);
    void Detach(int end);
    bool IsAttached(int end) const;
    GameObject* GetAttachedObject(int end) const;  // null when tied to the world or not attached
    Math::Vector3 GetEndPoint(int end) const;      // the drawn end, else where it will be built
    float GetCurrentLength() const;                // the built rope's length, else the Length setting
    float GetStretchedLength() const;              // the length along its points now (more than GetCurrentLength when stretched)
    // Builds the rope again from the settings on the next Update (runtime attachments are dropped)
    void Rebuild();
    // Diagnostics: the fastest point of the drawn rope (m/s); angular is always 0
    void GetSegmentSpeeds(float& linear, float& angular) const;

private:
    // One per end: what it is tied to. Object null = the world (Offset is then the world point), otherwise Offset is
    // local to the object; Body is the actor holding it (null = pinned in the world), BodyOwner the object whose
    // world matrix is Body's frame
    struct End
    {
        bool Attached = false;
        GameObject* Object = nullptr;
        Math::Vector3 Offset = Math::Vector3(0.0f, 0.0f, 0.0f);
        physx::PxRigidActor* Body = nullptr;
        GameObject* BodyOwner = nullptr;
    };
    struct PendingAttachment
    {
        int Which = 0;
        bool Attach = true;
        GameObject* Object = nullptr;
        bool HasPoint = false;
        Math::Vector3 Point = Math::Vector3(0.0f, 0.0f, 0.0f);
    };

    void Build();
    void Release();
    void ApplyAttachment(const PendingAttachment& pending);
    void RefreshBody(int which);
    // The tether between the two ends' bodies: made again when their bodies change, anchors moved every Update
    void UpdateTether();
    void ReleaseTether();
    Math::Vector3 TargetPoint(const End& end) const;
    // The drawn rope: one frame of Verlet steps (LateUpdate)
    void StepVisual(float deltaTime);
    GameObject* FindEndObject() const;
    // The rope's resting shape: Segments + 1 points from start to end, Length long (a V when longer than the gap)
    std::vector<Math::Vector3> ComputePath(const Math::Vector3& start, const Math::Vector3* end) const;
    static Math::Vector3 AttachPoint(GameObject* object, const Math::Vector3& offset);
    static Math::Vector3 LocalOffset(GameObject* object, const Math::Vector3& world);
    // The body holding an object: its own (mesh, rigidbody, compound body, vehicle), else the nearest parent's
    static physx::PxRigidActor* FindBody(GameObject* object, GameObject** bodyOwner = nullptr);
    static bool IsFree(physx::PxRigidActor* actor);     // a dynamic, not kinematic body

    Settings m_settings;
    End m_ends[2];
    std::vector<PendingAttachment> m_pending;
    physx::PxDistanceJoint* m_tether = nullptr;      // the rope's length (elastic: the spring)
    physx::PxDistanceJoint* m_tetherStop = nullptr;  // elastic: Max Stretch
    physx::PxRigidActor* m_tetherBodies[2] = { nullptr, nullptr };
    // The drawn rope
    std::vector<Math::Vector3> m_points;
    std::vector<Math::Vector3> m_previous;           // Verlet: the points one step ago
    // The ground plane each point rests on (kept between steps, so a resting point is held by it every step, not only
    // when a ray happens to catch it)
    struct Contact { bool Valid = false; Math::Vector3 Point; Math::Vector3 Normal; };
    std::vector<Contact> m_contacts;
    Math::Vector3 m_lastTargets[2];                  // the ends' targets last frame (pinned ends move between them)
    bool m_hasLastTargets = false;
    // At rest: nothing moved for a while and the ends stay put, so it isn't stepped (woken when an end moves, is tied or
    // let go). Without it a pile of rope on the ground kept shifting by hundredths of a millimetre
    bool m_resting = false;
    float m_stillTime = 0.0f;
    float m_lastStep = 1.0f / 60.0f;
    float m_length = 0.0f;                           // the built rope's length
    bool m_built = false;
    bool m_started = false;                          // between Start and Reset
    int m_editedHandle = HandleNone;
};
