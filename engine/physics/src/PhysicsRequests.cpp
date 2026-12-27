#include "plana/physics/PhysicsRequests.h"

namespace plana::physics {

const core::TypeDescriptor& CharacterJumpRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CharacterJumpRequest>("Starts a character jump")
                                                       .Field("Target", &CharacterJumpRequest::Target)
                                                       .Describe("Entity with a CharacterController")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterLaunchRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterLaunchRequest>(
            "Throws a character off the ground or through the air (jump pad, stomp bounce, knockback). The last one in "
            "a tick wins; a ragdoll, an externally controlled and a disabled character ignore it"
        )
            .Field("Target", &CharacterLaunchRequest::Target)
            .Describe("Entity with a CharacterController")
            .Field("VelocityMps", &CharacterLaunchRequest::VelocityMps)
            .Describe(
                "World velocity the character gets; its old velocity is gone. Root motion does not move it until it "
                "lands; without an upward part it stays on the ground, where braking or root motion stops the push"
            )
            .Field("KeepHorizontal", &CharacterLaunchRequest::KeepHorizontal)
            .Describe("Adds the character's own horizontal velocity, so a runner keeps running through a jump pad")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterRootMotionRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterRootMotionRequest>("Moves a character by animation root motion this step")
            .Field("Target", &CharacterRootMotionRequest::Target)
            .Describe("Character entity")
            .Field("WorldDeltaM", &CharacterRootMotionRequest::WorldDeltaM)
            .Describe("World move")
            .Field("YawDeltaRad", &CharacterRootMotionRequest::YawDeltaRad)
            .Describe("Yaw turn")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterAnimationTurnRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterAnimationTurnRequest>(
            "The animation's own turn this step, which the character's facing follows"
        )
            .Field("Target", &CharacterAnimationTurnRequest::Target)
            .Describe("Character entity")
            .Field("YawDeltaRad", &CharacterAnimationTurnRequest::YawDeltaRad)
            .Describe("Yaw turn")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollActivateRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollActivateRequest>("Turns a Ragdoll on with an impulse, or pushes an active one")
            .Field("Target", &RagdollActivateRequest::Target)
            .Describe("Entity with a Ragdoll")
            .Field("ImpulseNs", &RagdollActivateRequest::ImpulseNs)
            .Describe("Impulse")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollRecoverRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollRecoverRequest>("Ends an active ragdoll and gets up")
            .Field("Target", &RagdollRecoverRequest::Target)
            .Describe("Entity with a Ragdoll")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BodyImpulseRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BodyImpulseRequest>("An impulse on a dynamic body or active ragdoll")
            .Field("Target", &BodyImpulseRequest::Target)
            .Describe("Body entity")
            .Field("ImpulseNs", &BodyImpulseRequest::ImpulseNs)
            .Describe("Impulse")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BodyBuoyancyRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BodyBuoyancyRequest>(
            "Lifts and drags a dynamic body or active ragdoll by the water it is in, for one step"
        )
            .Field("Target", &BodyBuoyancyRequest::Target)
            .Describe("Body entity")
            .Field("WaterSurface", &BodyBuoyancyRequest::WaterSurface)
            .Describe("A point of the water surface; the body is in the water below it")
            .Field("WaterNormal", &BodyBuoyancyRequest::WaterNormal)
            .Describe("World-space direction out of the water at that point")
            .Field("WaterVelocityMps", &BodyBuoyancyRequest::WaterVelocityMps)
            .Describe("World-space velocity of the water")
            .Field("WaterHasWaves", &BodyBuoyancyRequest::WaterHasWaves)
            .Describe("The surface goes up and down, so a body in it never comes to rest")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& TeleportRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<TeleportRequest>("Puts an entity physics moves at a new place, stopped")
            .Field("Target", &TeleportRequest::Target)
            .Describe("Body or character entity")
            .Field("Position", &TeleportRequest::Position)
            .Describe("New world position")
            .Field("Rotation", &TeleportRequest::Rotation)
            .Describe("New world rotation")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SetBodyVelocityRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SetBodyVelocityRequest>("Sets the velocity of a dynamic body")
            .Field("Target", &SetBodyVelocityRequest::Target)
            .Describe("Body entity")
            .Field("LinearVelocityMps", &SetBodyVelocityRequest::LinearVelocityMps)
            .Describe("World-space linear velocity; left out, the body keeps its own")
            .Field("AngularVelocityRadPerSec", &SetBodyVelocityRequest::AngularVelocityRadPerSec)
            .Describe("World-space angular velocity; left out, the body keeps its own")
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
