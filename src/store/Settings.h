#pragma once

#include "store/SettingsFile.h"
#include "ui/Lang.h"

// Settings stored in T:\cxs_config.txt.
namespace Settings
{
const int kMaxProxies = 6;

void load();

// Download proxies ("ip:port", best first) and whether they are on.
int proxyCount();
const char* proxyAt(int index);
bool proxyOn();
void setProxies(const char* const* list, int count, bool on);
void setProxyOn(bool on);

// The free proxy list changes daily: a new search runs by itself (when they
// are on) once the last one is a few hours old. Uses the Xbox clock.
bool proxySearchDue();
void markProxySearched();

// UI language: English until changed, then stored.
void setLanguage(Lang::Language language);

using InstallFormat = SettingsFile::InstallFormat;
// Files until changed, then stored.
InstallFormat installFormat();
void setInstallFormat(InstallFormat format);
}
