// The console's settings carried into a release's ini files (settings_merge.hpp, spec/oxos_internal/54 §13.3).
#include "settings_merge.hpp"

#include <strings.h>

#include <map>
#include <vector>

namespace boot_manager::settings_merge {

namespace {

namespace ini = xodk::runtime::files::ini;

constexpr char SETTINGS_FILE[] = "C:\\OXOS\\oxos_settings.ini";
constexpr char SHORTCUTS_FILE[] = "C:\\OXOS\\extensions\\oxos_igs.ini";
constexpr char TRAINERS_FILE[] = "C:\\OXOS\\extensions\\oxos_trainers.ini"; // lists the console's own trainers, which an install leaves alone
constexpr char TITLE_PATCHES_FILE[] = "C:\\OXOS\\oxos_title_patches.ini";   // the release's fixes, not settings: an old one must not come back

bool IsSameName(const std::string &a, const char *b)
{
    return strcasecmp(a.c_str(), b) == 0;
}

// A section whose lines belong together: merged line by line, a dashboard or a button the console's owner removed would come back.
bool IsListSection(const std::string &path, const std::string &section)
{
    if (IsSameName(path, SETTINGS_FILE))
        return IsSameName(section, "dashboard") || IsSameName(section, "launch_redirect");
    return IsSameName(path, SHORTCUTS_FILE) && !section.empty();
}

// The section's key lines in order, a key that appears twice twice.
std::vector<ini::Setting> ListSettings(const ini::Document &document, const std::string &section)
{
    std::vector<ini::Setting> settings;
    std::map<std::string, size_t> seen; // how many lines of each key are listed, by its lower-case name
    for (const std::string &key : document.ListKeyNames(section)) {
        std::string name = key;
        for (char &c : name) {
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        }
        std::vector<std::string> values = document.GetAllValues(section, key);
        size_t index = seen[name]++;
        if (index < values.size())
            settings.push_back({key, values[index]});
    }
    return settings;
}

// The console's lines of one section into the release's, key by key.
ini::Result MergeSection(const std::string &section, const ini::Document &console, ini::Document *release)
{
    for (const ini::Setting &setting : ListSettings(console, section)) {
        std::vector<std::string> values = console.GetAllValues(section, setting.key);
        std::vector<std::string> current = release->GetAllValues(section, setting.key);
        if (values == current)
            continue; // the same already, or a repeated key whose lines are all in
        if (values.size() == 1 && current.size() <= 1) {
            ini::Result set = release->SetValue(section, setting.key, setting.value);
            if (set != ini::Result::SUCCESS)
                return set;
            continue;
        }
        static_cast<void>(release->RemoveKey(section, setting.key));
        for (const std::string &value : values) {
            ini::Result added = release->AddKey(section, setting.key, value);
            if (added != ini::Result::SUCCESS)
                return added;
        }
    }
    return ini::Result::SUCCESS;
}

} // namespace

Action ChooseAction(const std::string &path)
{
    if (path.size() < 4 || !IsSameName(path.substr(path.size() - 4), ".ini") || IsSameName(path, TITLE_PATCHES_FILE))
        return Action::REPLACE;
    return IsSameName(path, TRAINERS_FILE) ? Action::KEEP : Action::MERGE;
}

ini::Result MergeSettings(const std::string &path, const ini::Document &console, ini::Document *release)
{
    std::vector<std::string> sections = console.ListSectionNames();
    sections.insert(sections.begin(), ""); // the keys before the first section
    for (const std::string &section : sections) {
        ini::Result merged = IsListSection(path, section) ? release->ReplaceSectionKeys(section, ListSettings(console, section))
                                                          : MergeSection(section, console, release);
        if (merged != ini::Result::SUCCESS)
            return merged;
    }
    return ini::Result::SUCCESS;
}

} // namespace boot_manager::settings_merge
