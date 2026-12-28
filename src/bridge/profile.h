#pragma once
// Settings files in the format of the Meshtastic app (a DeviceProfile message, *.cfg), so that a file
// saved on the device opens in the app and the other way round. Loop task only, except describe().
#include "bridge/core.h"
#include "mesh/generated/meshtastic/admin.pb.h"
#include <string>

namespace Orchid::Core::Profile {

std::string save(bool withIdentity);

// Loading hands the official code one change at a time: its queue is short.
bool load(const std::string& data, bool withIdentity);
// The next change to make, false when there is none left.
bool next(meshtastic_AdminMessage& message);

} // namespace Orchid::Core::Profile
