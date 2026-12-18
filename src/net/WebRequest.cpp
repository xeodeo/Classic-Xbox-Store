#include "net/WebRequest.h"

#include "net/WebForm.h"
#include "store/Catalog.h"

#include <stdint.h>

namespace WebRequest
{
namespace
{
std::optional<uint32_t> parseNumber(const std::string& text)
{
    if (text.empty() || text.size() > 9) return std::nullopt;   // 9 digits fit in 32 bits
    uint32_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    return value;
}

std::optional<int> parseLetter(const std::optional<std::string>& text)
{
    const std::optional<uint32_t> n = text ? parseNumber(*text) : std::nullopt;
    if (!n || *n >= static_cast<uint32_t>(Catalog::kLetterCount)) return std::nullopt;
    return static_cast<int>(*n);
}

std::optional<char> parseDrive(const std::optional<std::string>& text)
{
    if (!text || text->size() != 1) return std::nullopt;
    const char c = (*text)[0];
    if (c == 'E' || c == 'F' || c == 'G') return c;
    return std::nullopt;
}

// A path on this server: it goes back to the browser in a Location header.
bool isLocalPath(const std::string& path)
{
    if (path.size() < 1 || path[0] != '/' || (path.size() > 1 && (path[1] == '/' || path[1] == '\\'))) return false;
    for (char c : path)
        if (c < 0x21 || c > 0x7E) return false;
    return true;
}

std::optional<DownloadQueue::Action> parseAction(const std::optional<std::string>& text)
{
    if (!text) return std::nullopt;
    if (*text == "pause") return DownloadQueue::Action::Pause;
    if (*text == "resume") return DownloadQueue::Action::Resume;
    if (*text == "now") return DownloadQueue::Action::DownloadNow;
    if (*text == "remove") return DownloadQueue::Action::Remove;
    return std::nullopt;
}

ShowCatalog catalog(const std::string& query)
{
    ShowCatalog page;
    page.letter = parseLetter(WebForm::field(query, "letter"));
    page.search = WebForm::field(query, "q");
    if (page.search && page.search->empty()) page.search.reset();
    page.drive = parseDrive(WebForm::field(query, "drive"));
    return page;
}

// "add" is "<letter>:<file>": the button pressed in the catalog form.
std::variant<Request, Error> add(const std::string& body)
{
    const std::optional<std::string> game = WebForm::field(body, "add");
    const std::optional<char> drive = parseDrive(WebForm::field(body, "drive"));
    const std::optional<std::string> back = WebForm::field(body, "back");
    const size_t colon = game ? game->find(':') : std::string::npos;
    if (colon == std::string::npos || colon + 1 == game->size() || !drive || !back || !isLocalPath(*back))
        return Error::Invalid;
    const std::optional<int> letter = parseLetter(game->substr(0, colon));
    if (!letter) return Error::Invalid;
    return Request(AddToQueue{*letter, game->substr(colon + 1), *drive, *back});
}

std::variant<Request, Error> change(const std::string& body)
{
    const std::optional<std::string> idText = WebForm::field(body, "id");
    const std::optional<uint32_t> id = idText ? parseNumber(*idText) : std::nullopt;
    const std::optional<DownloadQueue::Action> action = parseAction(WebForm::field(body, "action"));
    if (!id || !action) return Error::Invalid;
    return Request(ChangeEntry{DownloadQueue::EntryId{*id}, *action});
}

std::variant<Request, Error> settings(const std::string& body)
{
    const std::optional<std::string> code = WebForm::field(body, "language");
    const std::optional<Lang::Language> language = code ? Lang::fromCode(code->c_str()) : std::nullopt;
    const std::optional<std::string> formatCode = WebForm::field(body, "format");
    const std::optional<SettingsFile::InstallFormat> format =
        formatCode ? SettingsFile::parseFormat(*formatCode) : std::nullopt;
    const std::optional<std::string> proxies = WebForm::field(body, "proxies");
    if (!language || !format || (proxies && *proxies != "on" && *proxies != "off")) return Error::Invalid;
    ChangeSettings change{*language, *format, std::nullopt};
    if (proxies) change.proxyOn = *proxies == "on";
    return Request(change);
}
} // namespace

std::variant<Request, Error> parse(const std::string& method, const std::string& path, const std::string& body)
{
    const size_t mark = path.find('?');
    const std::string file = path.substr(0, mark);
    const std::string query = mark == std::string::npos ? std::string() : path.substr(mark + 1);
    if (method == "GET") {
        if (WebForm::isIndex(file)) return Request(catalog(query));
        if (file == "/queue") return Request(ShowQueue{});
        if (file == "/installed") return Request(ShowInstalled{});
        if (file == "/settings") return Request(ShowSettings{});
        if (file == "/log") return Request(ShowLog{});
    } else if (method == "POST") {
        if (file == "/queue/add") return add(body);
        if (file == "/queue/change") return change(body);
        if (file == "/settings") return settings(body);
        if (file == "/exit") return Request(ExitToDashboard{});
        if (file == "/login") return Request(Login{});
    }
    return Error::NotFound;
}
} // namespace WebRequest
