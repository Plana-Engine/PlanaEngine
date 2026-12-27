#include <catch2/catch_test_macros.hpp>

#include "plana/runtime/JobPools.h"

using plana::runtime::ChooseJobPoolSizes;

TEST_CASE("Job pools give asset loading a quarter of the cores, one to four", "[runtime][jobs]") {
    CHECK(ChooseJobPoolSizes(0u, 0u).BackgroundWorkers == 1u);
    CHECK(ChooseJobPoolSizes(4u, 0u).BackgroundWorkers == 1u);
    CHECK(ChooseJobPoolSizes(8u, 0u).BackgroundWorkers == 2u);
    CHECK(ChooseJobPoolSizes(12u, 0u).BackgroundWorkers == 3u);
    CHECK(ChooseJobPoolSizes(32u, 0u).BackgroundWorkers == 4u);
}

TEST_CASE("Job pools leave the main thread and the background workers out of the frame pool", "[runtime][jobs]") {
    CHECK(ChooseJobPoolSizes(1u, 0u).FrameWorkers == 1u);
    CHECK(ChooseJobPoolSizes(2u, 0u).FrameWorkers == 1u);
    CHECK(ChooseJobPoolSizes(3u, 0u).FrameWorkers == 1u);
    CHECK(ChooseJobPoolSizes(4u, 0u).FrameWorkers == 2u);
    CHECK(ChooseJobPoolSizes(8u, 0u).FrameWorkers == 5u);
    CHECK(ChooseJobPoolSizes(32u, 0u).FrameWorkers == 27u);
}

TEST_CASE("Job pools use a given count of frame workers as it is", "[runtime][jobs]") {
    const plana::runtime::JobPoolSizes Sizes = ChooseJobPoolSizes(8u, 3u);
    CHECK(Sizes.FrameWorkers == 3u);
    CHECK(Sizes.BackgroundWorkers == 2u);
    CHECK(ChooseJobPoolSizes(2u, 1u).FrameWorkers == 1u);
}
