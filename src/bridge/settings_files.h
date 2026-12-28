#pragma once
// Settings files on the SD card, shared by all interfaces. Plain stdio: the same code runs in the tests.
// Files are only ever added, never changed or deleted.
#include <string>
#include <vector>

namespace Orchid::SettingsFiles {

// Our own folder first, then the top of the card, where people put files from their phone.
std::vector<std::string> list(const std::string& card, size_t max = 40); // full paths
std::string add(const std::string& card, const std::string& name, const std::string& data); // the path, empty on failure
std::string read(const std::string& path);

} // namespace Orchid::SettingsFiles
