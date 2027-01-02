// The console's settings carried into a release's ini files at a Live Update install (spec/oxos_internal/54 §13.3).
#pragma once
#include <xodk/runtime/files/ini.hpp>

#include <string>

namespace boot_manager::settings_merge {

// What an install does with the release's file at path (in C:\OXOS, '\' between folders) when the console has that file already.
enum class Action {
    REPLACE, // the release's file
    KEEP,    // the console's file, untouched
    MERGE,   // the release's file with the console's settings (MergeSettings)
};
[[nodiscard]] Action ChooseAction(const std::string &path);

// Puts console's settings into release, the release's file at path: its comments and new keys stay, every key the console has takes the console's value,
// and keys and sections only the console has are added. A section that is a list (the dashboards, the launch redirects, an in-game shortcut) becomes the
// console's as a whole.
[[nodiscard]] xodk::runtime::files::ini::Result MergeSettings(const std::string &path, const xodk::runtime::files::ini::Document &console,
                                                              xodk::runtime::files::ini::Document *release);

} // namespace boot_manager::settings_merge
