#pragma once

#include <string>

#include "anicli/fg/types.h"

namespace anicli::fg {

// Cached for the process lifetime unless refresh is explicitly requested.
DeviceCapabilities probeCapabilities(bool refresh = false);
std::string capabilitiesSummary(const DeviceCapabilities& caps);

}  // namespace anicli::fg
