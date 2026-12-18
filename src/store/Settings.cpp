#include "store/Settings.h"

#include "XboxXtl.h"
#include "store/SettingsFile.h"
#include "system/Files.h"
#include "system/Log.h"

#include <stdio.h>
#include <string.h>

#include <optional>
#include <string>
#include <vector>

namespace
{
const char kPath[] = "T:\\cxs_config.txt";
const unsigned long long kSearchEvery = 3ULL * 3600 * 10000000;   // 3 hours in FILETIME units

// Fixed buffers: the proxy search thread replaces the list while the UI reads it.
char s_proxies[Settings::kMaxProxies][32];
int s_proxyCount;
bool s_proxyOn;
std::optional<unsigned long long> s_lastSearch;   // FILETIME
std::optional<Settings::InstallFormat> s_installFormat;

unsigned long long nowFileTime()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

void save()
{
    SettingsFile::Values values;
    values.proxies.assign(s_proxies, s_proxies + s_proxyCount);
    values.proxyOn = s_proxyOn;
    values.language = Lang::current();
    values.lastSearch = s_lastSearch;
    values.installFormat = s_installFormat;
    const std::string text = SettingsFile::format(values);
    Files::writeDurable(kPath, text.data(), text.size());
}

void setProxyList(const char* const* list, int count)
{
    s_proxyCount = 0;
    for (int i = 0; i < count && s_proxyCount < Settings::kMaxProxies; ++i) {
        const size_t length = strlen(list[i]);
        if (length == 0 || length >= sizeof(s_proxies[0])) continue;
        _snprintf(s_proxies[s_proxyCount++], sizeof(s_proxies[0]), "%s", list[i]);
    }
}
} // namespace

namespace Settings
{
void load()
{
    std::vector<unsigned char> bytes;
    if (!Files::readAll(kPath, bytes)) return;
    const SettingsFile::Values values = SettingsFile::parse(std::string(bytes.begin(), bytes.end()));
    std::vector<const char*> list;
    for (const std::string& hostPort : values.proxies) list.push_back(hostPort.c_str());
    setProxyList(list.data(), static_cast<int>(list.size()));
    s_proxyOn = values.proxyOn;
    s_lastSearch = values.lastSearch;
    s_installFormat = values.installFormat;
    // Without a stored language the default, English, stays.
    if (values.language) Lang::set(*values.language);
    Log::write("settings: %d proxies (%s)", proxyCount(), proxyOn() ? "on" : "off");
}

int proxyCount()
{
    return s_proxyCount;
}

const char* proxyAt(int index)
{
    return index >= 0 && index < s_proxyCount ? s_proxies[index] : "";
}

bool proxyOn()
{
    return s_proxyOn && s_proxyCount > 0;
}

void setProxies(const char* const* list, int count, bool on)
{
    setProxyList(list, count);
    s_proxyOn = on && s_proxyCount > 0;
    save();
}

void setProxyOn(bool on)
{
    s_proxyOn = on && s_proxyCount > 0;
    save();
}

void setLanguage(Lang::Language language)
{
    Lang::set(language);
    save();
}

InstallFormat installFormat()
{
    // Without a stored choice games are installed as files, which the store can open.
    return s_installFormat.value_or(InstallFormat::Files);
}

void setInstallFormat(InstallFormat format)
{
    s_installFormat = format;
    save();
}

bool proxySearchDue()
{
    if (!proxyOn()) return false;
    if (!s_lastSearch) return true;
    const unsigned long long now = nowFileTime(), last = *s_lastSearch;
    return now < last || now - last >= kSearchEvery;   // a clock set back also counts as due
}

void markProxySearched()
{
    s_lastSearch = nowFileTime();
    save();
}
} // namespace Settings
