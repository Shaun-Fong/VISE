#pragma once

#include <filesystem>

namespace vise::offline::detail {

enum class PluginBinary { unreadable, invalid, plain, sdk };

// Inspect only the file's own exports, without running loader entry points.
PluginBinary inspect_plugin_binary(const std::filesystem::path& path);

} // namespace vise::offline::detail
