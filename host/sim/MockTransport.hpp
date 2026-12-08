#pragma once

#include <memory>

#include "DeviceModel.hpp"
#include "kc705/Transport.hpp"

namespace kc705 {

sim::ModelOptions mockOptionsFromArgs(const Args &args);
// Mock transport sharing an existing model (tests use this to reach the model's hooks).
std::unique_ptr<Transport> makeMockTransport(std::shared_ptr<sim::DeviceModel> model, const Args &args = {});

} // namespace kc705
