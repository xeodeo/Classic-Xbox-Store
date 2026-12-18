#pragma once

#include "store/DownloadQueue.h"
#include "store/SettingsFile.h"
#include "ui/Lang.h"

#include <optional>
#include <string>
#include <variant>

// What a browser asks of the console's web server (net/WebServer.h).
namespace WebRequest
{
struct ShowCatalog
{
    std::optional<int> letter;           // index for Catalog::letterLabel
    std::optional<std::string> search;   // not empty
    std::optional<char> drive;           // 'E', 'F' or 'G'
};
struct ShowQueue {};
struct ShowInstalled {};
struct ShowSettings {};

struct AddToQueue
{
    int letter;
    std::string file;   // the ZIP, as in Catalog::Game::file
    char drive;
    std::string back;   // local path of the page to show next
};

struct ChangeEntry
{
    DownloadQueue::EntryId id;
    DownloadQueue::Action action;
};

struct ChangeSettings
{
    Lang::Language language;
    SettingsFile::InstallFormat format;
    std::optional<bool> proxyOn;   // absent when no proxies are saved
};

// Credentials stay in the body, which the server wipes after use.
struct Login {};

using Request =
    std::variant<ShowCatalog, ShowQueue, ShowInstalled, ShowSettings, AddToQueue, ChangeEntry, ChangeSettings, Login>;

enum class Error { NotFound, Invalid };

// `path` with its query, as in the request line. `body`: form fields of a POST.
std::variant<Request, Error> parse(const std::string& method, const std::string& path, const std::string& body);
}
