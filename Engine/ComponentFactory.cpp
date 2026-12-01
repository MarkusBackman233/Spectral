#include "ComponentFactory.h"
#include "LightComponent.h"
#include "MeshComponent.h"
#include "EffectComponent.h"
#include "TerrainComponent.h"
#include "RigidbodyComponent.h"
#include "PhysicsShapeComponent.h"
#include "CameraComponent.h"
#include "ScriptComponent.h"
#include "CharacterControllerComponent.h"
#include "JointComponent.h"
#include "AudioSourceComponent.h"
#include "NavmeshActorComponent.h"
#include "ObjectManager.h"
#include "VegetationComponent.h"
#include "AnimatorComponent.h"
#include "BrushComponent.h"
#include "ReflectionProbeComponent.h"
#include "GIVolumeComponent.h"
#include "NavMeshBoundsComponent.h"
#include "VehicleComponent.h"
#include "GrabbableComponent.h"
#include "GrabberComponent.h"
#include "RagdollComponent.h"
#include "ArmIKComponent.h"
#include "CompoundBodyComponent.h"
#include "RopeComponent.h"

// Macros to create components
#define CREATE_OR_DUPLICATE_COMPONENT(component, componentType, componentClass) \
    case componentType:                                                         \
        component = duplicateComponent ? std::make_shared<componentClass>(gameObject, static_cast<componentClass*>(duplicateComponent.get())) \
                                        : std::make_shared<componentClass>(gameObject); \
        break;

#define CREATE_COMPONENT_NO_DUPLICATE(component, componentType, componentClass) \
    case componentType:                                                         \
        component = std::make_shared<componentClass>(gameObject);               \
        break;

// Dispatch macro selector
#define COMPONENT_1(componentClass, componentEnum, str) \
    CREATE_OR_DUPLICATE_COMPONENT(component, componentEnum, componentClass)

#define COMPONENT_0(componentClass, componentEnum, str) \
    CREATE_COMPONENT_NO_DUPLICATE(component, componentEnum, componentClass)

#define COMPONENT_SELECT(canDuplicate) COMPONENT_##canDuplicate

#define COMPONENT(componentClass, componentEnum, str, canDuplicate) \
    COMPONENT_SELECT(canDuplicate)(componentClass, componentEnum, str)
#undef COMPONENT
// Component list
//COMPONENT(RigidbodyComponent,           Component::Type::Rigidbody,             "Rigidbody Component",              1) 
//COMPONENT(PhysicsShapeComponent,        Component::Type::PhysicsShape,          "Physics Shape Component",          1) 

#define COMPONENT_LIST \
    COMPONENT(LightComponent,               Component::Type::Light,                 "Light Component",                  1) \
    COMPONENT(MeshComponent,                Component::Type::Mesh,                  "Mesh Component",                   1) \
    COMPONENT(EffectComponent,              Component::Type::Particle,              "Effect Component",                 1) \
    COMPONENT(TerrainComponent,             Component::Type::Terrain,               "Terrain Component",                0) \
    COMPONENT(VegetationComponent,          Component::Type::Vegetation,            "Vegetation Component",             1) \
    COMPONENT(CameraComponent,              Component::Type::Camera,                "Camera Component",                 1) \
    COMPONENT(ScriptComponent,              Component::Type::Script,                "Script Component",                 1) \
    COMPONENT(CharacterControllerComponent, Component::Type::CharacterController,   "Character Controller Component",   1) \
    COMPONENT(JointComponent,               Component::Type::Joint,                 "Joint Component",                  1) \
    COMPONENT(AudioSourceComponent,         Component::Type::AudioSource,           "Audio Source Component",           1) \
    COMPONENT(NavmeshActorComponent,        Component::Type::NavmeshActor,          "Navmesh Actor Component",          1) \
    COMPONENT(AnimatorComponent,            Component::Type::Animator,              "Animator Component",               1) \
    COMPONENT(BrushComponent,               Component::Type::Brush,                 "Brush Component",                  1) \
    COMPONENT(ReflectionProbeComponent,     Component::Type::ReflectionProbe,       "Reflection Probe Component",       1) \
    COMPONENT(GIVolumeComponent,            Component::Type::GIVolume,              "GI Volume Component",              1) \
    COMPONENT(RagdollComponent,             Component::Type::Ragdoll,               "Ragdoll Component",                1)     COMPONENT(ArmIKComponent,               Component::Type::ArmIK,                 "Arm IK Component",                 1) \
    COMPONENT(NavMeshBoundsComponent,       Component::Type::NavMeshBounds,         "Navigation Bounds Component",      1) \
    COMPONENT(VehicleComponent,             Component::Type::Vehicle,               "Vehicle Component",                1) \
    COMPONENT(GrabbableComponent,           Component::Type::Grabbable,             "Grabbable Component",              1) \
    COMPONENT(GrabberComponent,             Component::Type::Grabber,               "Grabber Component",                1) \
    COMPONENT(CompoundBodyComponent,        Component::Type::CompoundBody,          "Compound Body Component",          1) \
    COMPONENT(RopeComponent,                Component::Type::Rope,                  "Rope Component",                   1)

// Map Type to Name
const std::unordered_map<Component::Type, std::string> ComponentFactory::ComponentTypes = {
#define COMPONENT(componentClass, componentEnum, str, canDuplicate) {componentEnum, str},
    COMPONENT_LIST
#undef COMPONENT
};

// Map Name to Type
const std::unordered_map<std::string, Component::Type> ComponentFactory::ComponentNames = {
#define COMPONENT(componentClass, componentEnum, str, canDuplicate) {str, componentEnum},
    COMPONENT_LIST
#undef COMPONENT
};

// Component creation function
std::shared_ptr<Component> ComponentFactory::CreateComponent(GameObject* gameObject, Component::Type type, const std::shared_ptr<Component>& duplicateComponent, bool registerComponent /*= true*/)
{
    std::shared_ptr<Component> component = nullptr;

    switch (type)
    {
#define COMPONENT(componentClass, componentEnum, str, canDuplicate) \
        COMPONENT_SELECT(canDuplicate)(componentClass, componentEnum, str);
        COMPONENT_LIST
#undef COMPONENT
    }
    if (component == nullptr)
    {
        Logger::Error("ComponentFactory could not create component of type {}", static_cast<int>(type));
        return nullptr;
    }
    if (registerComponent)
    {
        ObjectManager::GetInstance()->RegisterComponent(component);
    }
    return component;
}