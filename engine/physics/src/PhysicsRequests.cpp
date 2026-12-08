#include "plana/physics/PhysicsRequests.h"

namespace plana::physics {

const core::TypeDescriptor& CharacterJumpRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterJumpRequest>("CharacterJumpRequest", "Starts a character jump")
            .Field(
                "Target",
                &CharacterJumpRequest::Target,
                core::FieldFlags::Default,
                "Entity with a CharacterController"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterRootMotionRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterRootMotionRequest>(
            "CharacterRootMotionRequest",
            "Moves a character by animation root motion this step"
        )
            .Field("Target", &CharacterRootMotionRequest::Target, core::FieldFlags::Default, "Character entity")
            .Field("WorldDeltaM", &CharacterRootMotionRequest::WorldDeltaM, core::FieldFlags::Default, "World move")
            .Field("YawDeltaRad", &CharacterRootMotionRequest::YawDeltaRad, core::FieldFlags::Default, "Yaw turn")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterAnimationTurnRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterAnimationTurnRequest>(
            "CharacterAnimationTurnRequest",
            "The animation's own turn this step, which the character's facing follows"
        )
            .Field("Target", &CharacterAnimationTurnRequest::Target, core::FieldFlags::Default, "Character entity")
            .Field("YawDeltaRad", &CharacterAnimationTurnRequest::YawDeltaRad, core::FieldFlags::Default, "Yaw turn")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollActivateRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollActivateRequest>(
            "RagdollActivateRequest",
            "Turns a Ragdoll on with an impulse, or pushes an active one"
        )
            .Field("Target", &RagdollActivateRequest::Target, core::FieldFlags::Default, "Entity with a Ragdoll")
            .Field("ImpulseNs", &RagdollActivateRequest::ImpulseNs, core::FieldFlags::Default, "Impulse")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& RagdollRecoverRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<RagdollRecoverRequest>("RagdollRecoverRequest", "Ends an active ragdoll and gets up")
            .Field("Target", &RagdollRecoverRequest::Target, core::FieldFlags::Default, "Entity with a Ragdoll")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& BodyImpulseRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<BodyImpulseRequest>("BodyImpulseRequest", "An impulse on a dynamic body or active ragdoll")
            .Field("Target", &BodyImpulseRequest::Target, core::FieldFlags::Default, "Body entity")
            .Field("ImpulseNs", &BodyImpulseRequest::ImpulseNs, core::FieldFlags::Default, "Impulse")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& TeleportRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<TeleportRequest>("TeleportRequest", "Puts an entity physics moves at a new place, stopped")
            .Field("Target", &TeleportRequest::Target, core::FieldFlags::Default, "Body or character entity")
            .Field("Position", &TeleportRequest::Position, core::FieldFlags::Default, "New world position")
            .Field("Rotation", &TeleportRequest::Rotation, core::FieldFlags::Default, "New world rotation")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SetVelocityRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SetVelocityRequest>("SetVelocityRequest", "Sets the velocity of a dynamic body")
            .Field("Target", &SetVelocityRequest::Target, core::FieldFlags::Default, "Body entity")
            .Field(
                "LinearVelocityMps",
                &SetVelocityRequest::LinearVelocityMps,
                core::FieldFlags::Default,
                "World-space linear velocity"
            )
            .Field(
                "AngularVelocityRadPerSec",
                &SetVelocityRequest::AngularVelocityRadPerSec,
                core::FieldFlags::Default,
                "World-space angular velocity"
            )
            .Build();
    return Descriptor;
}

}  // namespace plana::physics
