#pragma once

#include "ui/Lang.h"

#include <optional>
#include <string>
#include <vector>

// The settings file: "key=value" lines.
namespace SettingsFile
{
// How a game is stored: its files in a folder, or one XISO image.
enum class InstallFormat { Files, Xiso };

struct Values
{
    std::vector<std::string> proxies;   // "ip:port", best first
    bool proxyOn = false;
    std::optional<Lang::Language> language;
    std::optional<unsigned long long> lastSearch;   // FILETIME of the last proxy search
    std::optional<InstallFormat> installFormat;
};

// Unknown keys are ignored; unreadable optional values are left unset.
Values parse(const std::string& text);
std::string format(const Values& values);
}
