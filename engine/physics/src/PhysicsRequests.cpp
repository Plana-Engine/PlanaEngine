#include "plana/physics/PhysicsRequests.h"

namespace plana::physics {

const core::TypeDescriptor& CharacterJumpRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterJumpRequest>("CharacterJumpRequest", "Starts a character jump")
            .Field("Target", &CharacterJumpRequest::Target)
            .Describe("Entity with a CharacterController")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterRootMotionRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CharacterRootMotionRequest>(
                                                       "CharacterRootMotionRequest",
                                                       "Moves a character by animation root motion this step"
    )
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
            "CharacterAnimationTurnRequest",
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
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<RagdollActivateRequest>(
                                                       "RagdollActivateRequest",
                                                       "Turns a Ragdoll on with an impulse, or pushes an active one"
    )
                                                       .Field("Target", &RagdollActivateRequest::Target)
                                                       .Describe("Entity with a Ragdoll")
                                                       .Field("ImpulseNs", &RagdollActivateRequest::ImpulseNs)
                                                       .Describe("Impulse")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollRecoverRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollRecoverRequest>("RagdollRecoverRequest", "Ends an active ragdoll and gets up")
            .Field("Target", &RagdollRecoverRequest::Target)
            .Describe("Entity with a Ragdoll")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BodyImpulseRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BodyImpulseRequest>("BodyImpulseRequest", "An impulse on a dynamic body or active ragdoll")
            .Field("Target", &BodyImpulseRequest::Target)
            .Describe("Body entity")
            .Field("ImpulseNs", &BodyImpulseRequest::ImpulseNs)
            .Describe("Impulse")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& TeleportRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<TeleportRequest>("TeleportRequest", "Puts an entity physics moves at a new place, stopped")
            .Field("Target", &TeleportRequest::Target)
            .Describe("Body or character entity")
            .Field("Position", &TeleportRequest::Position)
            .Describe("New world position")
            .Field("Rotation", &TeleportRequest::Rotation)
            .Describe("New world rotation")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SetVelocityRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SetVelocityRequest>("SetVelocityRequest", "Sets the velocity of a dynamic body")
            .Field("Target", &SetVelocityRequest::Target)
            .Describe("Body entity")
            .Field("LinearVelocityMps", &SetVelocityRequest::LinearVelocityMps)
            .Describe("World-space linear velocity")
            .Field("AngularVelocityRadPerSec", &SetVelocityRequest::AngularVelocityRadPerSec)
            .Describe("World-space angular velocity")
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
