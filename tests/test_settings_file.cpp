#include "store/SettingsFile.h"

#include <stdio.h>

static int failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                            \
        }                                                                          \
    } while (0)

static void parses_a_saved_file()
{
    const auto values = SettingsFile::parse("proxies=1.2.3.4:80,,5.6.7.8:3128\r\nproxy_enabled=1\r\n"
                                            "language=pt\r\nproxy_searched=133000000000000000\r\n"
                                            "install_format=xiso\r\n");
    CHECK(values.proxies == (std::vector<std::string>{"1.2.3.4:80", "5.6.7.8:3128"}));
    CHECK(values.proxyOn);
    CHECK(values.language == Lang::Language::Portuguese);
    CHECK(values.lastSearch == 133000000000000000ULL);
    CHECK(values.installFormat == SettingsFile::InstallFormat::Xiso);
}

static void formats_the_file()
{
    SettingsFile::Values values;
    values.proxies = {"1.2.3.4:80", "5.6.7.8:3128"};
    values.proxyOn = true;
    values.language = Lang::Language::Spanish;
    values.lastSearch = 42;
    values.installFormat = SettingsFile::InstallFormat::Files;
    CHECK(SettingsFile::format(values) == "proxies=1.2.3.4:80,5.6.7.8:3128\r\nproxy_enabled=1\r\nlanguage=es\r\n"
                                          "proxy_searched=42\r\ninstall_format=files\r\n");
}

static void leaves_absent_values_unset()
{
    SettingsFile::Values values;
    CHECK(SettingsFile::format(values) == "proxies=\r\nproxy_enabled=0\r\n");
}

static void leaves_unreadable_values_unset()
{
    for (const char* searched : {"", "42x", "-1", " 42", "99999999999999999999"}) {
        const auto values = SettingsFile::parse(std::string("proxy_searched=") + searched);
        CHECK(!values.lastSearch.has_value());
    }
    const auto values = SettingsFile::parse("language=xx\nproxies=\ninstall_format=iso\n");
    CHECK(values.proxies.empty());
    CHECK(!values.proxyOn);
    CHECK(!values.language.has_value());
    CHECK(!values.lastSearch.has_value());
    CHECK(!values.installFormat.has_value());
}

int main()
{
    parses_a_saved_file();
    formats_the_file();
    leaves_absent_values_unset();
    leaves_unreadable_values_unset();
    if (failures) fprintf(stderr, "%d failures\n", failures);
    return failures ? 1 : 0;
}
