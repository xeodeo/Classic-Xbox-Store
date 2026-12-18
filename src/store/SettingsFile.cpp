#include "store/SettingsFile.h"

#include <errno.h>
#include <stdlib.h>

namespace
{
std::vector<std::string> splitList(const std::string& value)
{
    std::vector<std::string> items;
    size_t from = 0;
    while (from <= value.size()) {
        size_t comma = value.find(',', from);
        if (comma == std::string::npos) comma = value.size();
        if (comma > from) items.push_back(value.substr(from, comma - from));
        from = comma + 1;
    }
    return items;
}

std::optional<unsigned long long> parseNumber(const std::string& value)
{
    // strtoull alone would accept leading blanks and a minus sign.
    if (value.empty() || value[0] < '0' || value[0] > '9') return std::nullopt;
    char* end = nullptr;
    errno = 0;
    const unsigned long long number = strtoull(value.c_str(), &end, 10);
    if (*end != '\0' || errno == ERANGE) return std::nullopt;
    return number;
}

} // namespace

namespace SettingsFile
{
const char* formatCode(InstallFormat format)
{
    return format == InstallFormat::Xiso ? "xiso" : "files";
}

std::optional<InstallFormat> parseFormat(const std::string& code)
{
    if (code == formatCode(InstallFormat::Files)) return InstallFormat::Files;
    if (code == formatCode(InstallFormat::Xiso)) return InstallFormat::Xiso;
    return std::nullopt;
}

Values parse(const std::string& text)
{
    Values values;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find_first_of("\r\n", at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        const size_t equals = line.find('=');
        if (equals != std::string::npos) {
            const std::string key = line.substr(0, equals), value = line.substr(equals + 1);
            if (key == "proxies") values.proxies = splitList(value);
            if (key == "proxy_enabled") values.proxyOn = value == "1";
            if (key == "language") values.language = Lang::fromCode(value.c_str());
            if (key == "proxy_searched") values.lastSearch = parseNumber(value);
            if (key == "install_format") values.installFormat = parseFormat(value);
        }
        at = end + 1;
    }
    return values;
}

std::string format(const Values& values)
{
    std::string text = "proxies=";
    for (size_t i = 0; i < values.proxies.size(); ++i) {
        if (i) text += ",";
        text += values.proxies[i];
    }
    text += "\r\nproxy_enabled=";
    text += values.proxyOn ? "1" : "0";
    text += "\r\n";
    if (values.language) text += std::string("language=") + Lang::code(*values.language) + "\r\n";
    if (values.lastSearch) text += "proxy_searched=" + std::to_string(*values.lastSearch) + "\r\n";
    if (values.installFormat)
        text += std::string("install_format=") + formatCode(*values.installFormat) + "\r\n";
    return text;
}
} // namespace SettingsFile
