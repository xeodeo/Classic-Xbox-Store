#include "store/WebPages.h"

#include "net/WebForm.h"

#include <stdarg.h>
#include <stdio.h>

namespace WebPages
{
namespace
{
const char* const kStyle =
    "body{font-family:sans-serif;max-width:60em;margin:1em auto;padding:0 1em;background:#111;color:#eee}"
    "a{color:#7c7}nav a{margin-right:1em}nav a.on{color:#fff;font-weight:bold}"
    "table{border-collapse:collapse;width:100%}td{padding:.3em .5em;border-bottom:1px solid #333}"
    "input,select,button{font-size:1em;padding:.3em}.dim{color:#8a8}.bad{color:#f66}"
    ".letters a{display:inline-block;min-width:1.4em;text-align:center}.letters b{color:#fff}"
    ".login input{display:block;width:100%;max-width:26em;box-sizing:border-box;margin:.3em 0 1em}";

std::string escape(const std::string& text)
{
    return WebForm::htmlEscape(text);
}

std::string format(const char* pattern, ...)
{
    char buffer[512];
    va_list args;
    va_start(args, pattern);
    vsnprintf(buffer, sizeof(buffer), pattern, args);
    va_end(args);
    return buffer;
}

std::string option(const std::string& value, const std::string& label, bool selected)
{
    return "<option value=\"" + escape(value) + "\"" + (selected ? " selected" : "") + ">" + escape(label) +
           "</option>";
}

std::string hidden(const char* name, const std::string& value)
{
    return std::string("<input type=\"hidden\" name=\"") + name + "\" value=\"" + escape(value) + "\">";
}

std::string catalogLink(int letter, char drive)
{
    return format("/?letter=%d&amp;drive=%c", letter, drive);
}

std::string letters(const CatalogView& view)
{
    std::string html = "<p class=\"letters\">";
    for (int i = 0; i < Catalog::kLetterCount; ++i) {
        const std::string label = escape(Catalog::letterLabel(i));
        if (i == view.letter && std::holds_alternative<LetterList>(view.list)) html += "<b>" + label + "</b>";
        else html += "<a href=\"" + catalogLink(i, view.drive) + "\">" + label + "</a>";
    }
    return html + "</p>";
}

// One GET form: a search, or a new target drive for the page shown.
std::string searchForm(const CatalogView& view)
{
    const SearchResult* search = std::get_if<SearchResult>(&view.list);
    std::string html = "<form method=\"get\" action=\"/\">" + hidden("letter", std::to_string(view.letter)) +
                       "<input name=\"q\" value=\"" + escape(search ? search->text : std::string()) + "\"> <button>" +
                       escape(tr(Msg::WebSearch)) + "</button> " + escape(tr(Msg::WebInstallTo)) +
                       " <select name=\"drive\" onchange=\"this.form.submit()\">";
    for (const DriveSpace& d : view.drives)
        html += option(std::string(1, d.letter), format(tr(Msg::WebDriveFree), d.letter, size(d.freeBytes).c_str()),
                       d.letter == view.drive);
    return html + "</select></form>";
}

std::string catalogRows(const CatalogView& view)
{
    std::string html = "<form method=\"post\" action=\"/queue/add\">" + hidden("drive", std::string(1, view.drive)) +
                       hidden("back", view.self) + "<table>";
    for (const CatalogRow& row : view.rows) {
        html += "<tr><td>" + escape(row.game.title) + "</td><td class=\"dim\">" + escape(row.game.region) +
                "</td><td class=\"dim\">" + size(static_cast<unsigned long long>(row.game.size)) + "</td><td>";
        if (row.queued)
            html += "<span class=\"dim\">" + escape(tr(Msg::WebInQueue)) + "</span>";
        else
            html += "<button name=\"add\" value=\"" + escape(std::to_string(row.letter) + ":" + row.game.file) +
                    "\">" + escape(tr(Msg::WebAdd)) + "</button>";
        html += "</td></tr>";
    }
    return html + "</table></form>";
}

const char* actionCode(DownloadQueue::Action action)
{
    switch (action) {
    case DownloadQueue::Action::Pause: return "pause";
    case DownloadQueue::Action::Resume: return "resume";
    case DownloadQueue::Action::DownloadNow: return "now";
    case DownloadQueue::Action::Remove: return "remove";
    }
    return "";
}

std::string driveList(const std::vector<DriveSpace>& drives)
{
    std::string html = "<p class=\"dim\">";
    for (size_t i = 0; i < drives.size(); ++i)
        html += (i ? "  " : "") + escape(format(tr(Msg::WebDriveFree), drives[i].letter, size(drives[i].freeBytes).c_str()));
    return html + "</p>";
}

std::string installedSection(const std::vector<InstalledGame>& games, bool apps, Msg heading)
{
    int count = 0;
    std::string rows;
    for (const InstalledGame& g : games) {
        if (g.app != apps) continue;
        ++count;
        rows += format("<tr><td class=\"dim\">%c:</td><td>", g.drive) + escape(g.name) + "</td><td class=\"dim\">" +
                (g.image ? "XISO" : "") + "</td></tr>";
    }
    if (count == 0) return "";
    return "<h2>" + escape(format("%s (%d)", tr(heading), count)) + "</h2><table>" + rows + "</table>";
}
} // namespace

std::string size(unsigned long long bytes)
{
    const double kMiB = 1024.0 * 1024.0;
    if (bytes >= 1024ULL * 1024 * 1024) return format("%.1f GB", double(bytes) / (kMiB * 1024.0));
    return format("%.0f MB", double(bytes) / kMiB);
}

std::string paragraph(const std::string& text)
{
    return "<p>" + escape(text) + "</p>";
}

std::string document(const Page& page)
{
    struct Link
    {
        Section section;
        const char* path;
        Msg label;
    };
    const Link links[] = {
        {Section::Catalog, "/", Msg::SectionStore},
        {Section::Queue, "/queue", Msg::SectionQueue},
        {Section::Installed, "/installed", Msg::SectionInstalled},
        {Section::Settings, "/settings", Msg::SectionSettings},
        {Section::Log, "/log", Msg::WebLog},
    };
    std::string html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                       "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">";
    if (page.refreshSeconds) html += format("<meta http-equiv=\"refresh\" content=\"%d\">", *page.refreshSeconds);
    html += std::string("<title>Classic Xbox Store</title><style>") + kStyle + "</style></head><body><nav>";
    for (const Link& link : links)
        html += std::string("<a href=\"") + link.path + "\"" + (page.section == link.section ? " class=\"on\"" : "") +
                ">" + escape(tr(link.label)) + "</a>";
    html += "</nav>";
    if (!page.status.empty()) html += "<p class=\"dim\">" + escape(page.status) + "</p>";
    return html + page.content + "</body></html>";
}

std::string catalog(const CatalogView& view)
{
    std::string html = letters(view) + searchForm(view);
    if (const SearchResult* search = std::get_if<SearchResult>(&view.list)) {
        html += "<p class=\"dim\">" +
                escape(format(tr(Msg::WebSearchedLetters), search->lettersSearched, Catalog::kLetterCount)) + "</p>";
        if (view.rows.empty()) return html + paragraph(tr(Msg::WebNoMatches));
        if (search->cut) html += paragraph(format(tr(Msg::WebFirstMatches), static_cast<int>(view.rows.size())));
    } else if (view.rows.empty()) {
        const LetterList& letter = std::get<LetterList>(view.list);
        return html + paragraph(letter.state == Catalog::State::Failed ? letter.message : tr(Msg::LoadingList));
    }
    return html + catalogRows(view);
}

std::string queue(const QueueView& view)
{
    if (view.rows.empty()) return paragraph(tr(Msg::WebQueueEmpty));
    std::string html = "<table>";
    for (const QueueRow& row : view.rows) {
        html += "<tr><td>" + escape(row.title) + " <span class=\"dim\">" + escape(std::string(1, row.drive)) +
                ":</span><br><span class=\"" +
                (row.failed ? "bad" : "dim") + "\">" + escape(row.status) + "</span>";
        if (row.fraction) html += format("<br><progress value=\"%.3f\"></progress>", *row.fraction);
        html += "</td><td><form method=\"post\" action=\"/queue/change\">" + hidden("id", std::to_string(row.id.value));
        for (const QueueAction& a : row.actions)
            html += std::string("<button name=\"action\" value=\"") + actionCode(a.action) + "\">" + escape(a.label) +
                    "</button> ";
        html += "</form></td></tr>";
    }
    html += "</table>";
    for (const std::string& line : view.details) html += "<p class=\"dim\">" + escape(line) + "</p>";
    return html;
}

std::string installed(const InstalledView& view)
{
    std::string html = driveList(view.drives);
    if (view.scanning) return html + paragraph(tr(Msg::LookingForGames));
    if (view.games.empty()) return html + paragraph(tr(Msg::NoGamesFound));
    return html + installedSection(view.games, false, Msg::GamesHeader) +
           installedSection(view.games, true, Msg::ApplicationsHeader);
}

std::string loginForm(const std::optional<std::string>& notice)
{
    return (notice ? paragraph(*notice) : std::string()) +
           "<form class=\"login\" method=\"post\" action=\"/login\"><label>" + escape(tr(Msg::WebEmail)) +
           "<input name=\"email\" type=\"email\" autocomplete=\"username\" required></label><label>" +
           escape(tr(Msg::WebPassword)) +
           "<input name=\"password\" type=\"password\" autocomplete=\"current-password\" required></label>"
           "<button type=\"submit\">" + escape(tr(Msg::WebSignIn)) + "</button></form>" +
           paragraph(tr(Msg::WebPasswordNotStored));
}

std::string settings(const SettingsView& view)
{
    std::string html = "<h2>" + escape(tr(Msg::AccountTitle)) + "</h2>";
    if (view.user) html += paragraph(format(tr(Msg::SignedInAs), view.user->empty() ? tr(Msg::NoUserName) : view.user->c_str()));
    else html += paragraph(tr(Msg::NotSignedIn));
    if (view.loginMessage) html += "<p class=\"dim\">" + escape(*view.loginMessage) + "</p>";
    html += view.acceptingLogin ? loginForm(std::nullopt) : paragraph(tr(Msg::WebOpenSettingsScreen));

    html += "<h2>" + escape(tr(Msg::SectionSettings)) + "</h2><form method=\"post\" action=\"/settings\"><p>" +
            escape(tr(Msg::WebLanguage)) + " <select name=\"language\">";
    Lang::Language l = Lang::Language::English;
    do {
        html += option(Lang::code(l), Lang::name(l), l == view.language);
        l = Lang::next(l);
    } while (l != Lang::Language::English);
    html += "</select></p><p>" + escape(tr(Msg::WebInstallFormat)) + " <select name=\"format\">";
    const SettingsFile::InstallFormat formats[] = {SettingsFile::InstallFormat::Files, SettingsFile::InstallFormat::Xiso};
    for (SettingsFile::InstallFormat f : formats)
        html += option(SettingsFile::formatCode(f),
                       tr(f == SettingsFile::InstallFormat::Xiso ? Msg::FormatXiso : Msg::FormatFiles),
                       f == view.format);
    html += "</select></p><p>";
    if (view.proxyCount > 0) {
        html += escape(format(tr(Msg::WebProxies), view.proxyCount)) + " <select name=\"proxies\">" +
                option("on", tr(Msg::ProxiesStateOn), view.proxyOn) + option("off", tr(Msg::ProxiesStateOff), !view.proxyOn) +
                "</select>";
    } else {
        html += escape(tr(Msg::ProxiesNone));
    }
    return html + "</p><button>" + escape(tr(Msg::WebSave)) + "</button></form>" +
           "<h2>" + escape(tr(Msg::WebDashboardTitle)) + "</h2>" + paragraph(tr(Msg::WebExitHelp)) +
           "<form method=\"post\" action=\"/exit\"><button>" + escape(tr(Msg::WebExit)) + "</button></form>";
}

std::string log(const LogView& view)
{
    if (const LogProblem* problem = std::get_if<LogProblem>(&view))
        return paragraph(tr(*problem == LogProblem::Missing ? Msg::WebLogMissing : Msg::WebLogUnreadable));
    const LogText& log = std::get<LogText>(view);
    std::string text = log.text;
    if (log.cut) {
        const size_t newline = text.find('\n');
        text = newline == std::string::npos ? std::string() : text.substr(newline + 1);
    }
    return (log.cut ? paragraph(tr(Msg::WebLogEnd)) : std::string()) + "<pre>" + escape(text) + "</pre>";
}

std::string exiting()
{
    return paragraph(tr(Msg::WebExiting));
}
} // namespace WebPages
