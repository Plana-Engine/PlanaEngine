#include "plana/gameplay/UiScreen.h"

#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& OpenScreenRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<OpenScreenRequest>("Opens a UI screen over the open ones")
            .Field("Path", &OpenScreenRequest::Path)
            .Describe("The screen file (.ui.json)")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CloseScreenRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<CloseScreenRequest>("Closes an open UI screen")
                                                       .Field("Path", &CloseScreenRequest::Path)
                                                       .Describe("The screen file (.ui.json)")
                                                       .Build();
    return Descriptor;
}

void RegisterUiScreenTypes(world::World& TargetWorld) {
    TargetWorld.RegisterRequest<OpenScreenRequest>();
    TargetWorld.RegisterRequest<CloseScreenRequest>();
}

}  // namespace plana::gameplay
