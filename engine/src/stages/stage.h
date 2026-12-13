// stage.h: what a stage of the graphics core is. A stage owns its state and its passes, stands in a unit of its own and is given what
// it works on (a device, the settings, a picture), never the core. Its row in the one stage table (StageCost.h kStages: name, queue) is
// kStage. The core opens it, asks whether it is ready, writes why() into the graph's description when it is not, and closes it.
#pragma once
#include "engine/src/core_device.h"
#include "pushmpc/src/StageCost.h"
#include <concepts>
#include <string>

namespace pushmpc::core {

template <class S>
concept Stage = requires(S s, const S c, Device11& device) {
    { S::kStage } -> std::convertible_to<stagecost::Stage>;
    { s.open(device) } -> std::same_as<bool>;
    { c.ready() } -> std::same_as<bool>;
    { c.why() } -> std::same_as<const std::string&>;
    { s.close() } -> std::same_as<void>;
};

}  // namespace pushmpc::core
