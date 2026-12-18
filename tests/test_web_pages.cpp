#include "store/WebPages.h"

#include <stdio.h>
#include <stdlib.h>

#include <fstream>
#include <sstream>

static int failures = 0;

// Compares with data/web/<name>.html; UPDATE_SNAPSHOTS=1 writes it instead.
static void snapshot(const char* name, const std::string& actual)
{
    const std::string expectedPath = std::string("data/web/") + name + ".html";
    if (getenv("UPDATE_SNAPSHOTS")) {
        std::ofstream(expectedPath, std::ios::binary) << actual;
        return;
    }
    std::ifstream in(expectedPath, std::ios::binary);
    std::stringstream expected;
    expected << in.rdbuf();
    if (expected.str() == actual) return;
    const std::string actualPath = std::string("out/") + name + ".html";
    std::ofstream(actualPath, std::ios::binary) << actual;
    fprintf(stderr, "%s differs from %s\n", actualPath.c_str(), expectedPath.c_str());
    failures++;
}

static Catalog::Game game(const char* title, const char* region, long long size)
{
    Catalog::Game g;
    g.title = title;
    g.region = region;
    g.file = std::string(title) + " (" + region + ").zip";
    g.collection = "microsoft_xbox_h";
    g.size = size;
    return g;
}

static std::vector<WebPages::DriveSpace> drives()
{
    return {{'E', 4ULL << 30}, {'F', 120ULL << 30}};
}

static void document_with_status_and_refresh()
{
    snapshot("document", WebPages::document({WebPages::Section::Queue, "Downloading 45%  -  2 in the queue",
                                             "<p>content</p>", 5}));
    snapshot("document_plain", WebPages::document({std::nullopt, "", "<p>content</p>", std::nullopt}));
}

static void catalog_letter()
{
    WebPages::CatalogView view;
    view.letter = 8;
    view.list = WebPages::LetterList{Catalog::State::Ready, ""};
    view.rows = {{8, game("Halo 2", "USA, Europe", 4400000000LL), true},
                 {8, game("Hitman <\"Contracts\"> & Co", "Europe", 700LL << 20), false}};
    view.drives = drives();
    view.drive = 'F';
    view.self = "/?letter=8&drive=F";
    snapshot("catalog_letter", WebPages::catalog(view));
}

static void catalog_loading()
{
    WebPages::CatalogView view;
    view.letter = 0;
    view.list = WebPages::LetterList{Catalog::State::Loading, ""};
    view.drives = drives();
    view.drive = 'E';
    view.self = "/";
    snapshot("catalog_loading", WebPages::catalog(view));
    view.list = WebPages::LetterList{Catalog::State::Failed, "archive.org did not answer <503>"};
    snapshot("catalog_failed", WebPages::catalog(view));
}

static void catalog_search()
{
    WebPages::CatalogView view;
    view.letter = 1;
    view.list = WebPages::SearchResult{"halo", 3, true};
    view.rows = {{8, game("Halo 2", "USA", 4400000000LL), false}};
    view.drives = drives();
    view.drive = 'E';
    view.self = "/?letter=1&q=halo&drive=E";
    snapshot("catalog_search", WebPages::catalog(view));
    view.list = WebPages::SearchResult{"zzz", 27, false};
    view.rows.clear();
    snapshot("catalog_search_none", WebPages::catalog(view));
}

static void queue_entries()
{
    WebPages::QueueView view;
    view.rows = {
        {DownloadQueue::EntryId{3}, "Halo 2", 'F', "Downloading 45%  -  2.4 MB/s", false, 0.45,
         {{DownloadQueue::Action::Pause, "Pause"}, {DownloadQueue::Action::Remove, "Remove"}}},
        {DownloadQueue::EntryId{5}, "Fable", 'G', "Pausing", false, 0.5, {{DownloadQueue::Action::Remove, "Remove"}}},
        {DownloadQueue::EntryId{4}, "Blinx", 'E', "<no route>", true, std::nullopt,
         {{DownloadQueue::Action::Resume, "Try again"}, {DownloadQueue::Action::DownloadNow, "Download now"},
          {DownloadQueue::Action::Remove, "Remove"}}},
    };
    view.details = {"Route: direct"};
    snapshot("queue", WebPages::queue(view));
    snapshot("queue_empty", WebPages::queue(WebPages::QueueView()));
}

static void installed_games()
{
    WebPages::InstalledView view;
    view.scanning = false;
    view.games = {{'E', "Halo 2", false, false}, {'F', "Blinx", false, true}, {'E', "XBMC", true, false}};
    view.drives = drives();
    snapshot("installed", WebPages::installed(view));
    view.scanning = true;
    snapshot("installed_scanning", WebPages::installed(view));
}

static void settings_signed_in()
{
    WebPages::SettingsView view;
    view.user = std::string("player");
    view.acceptingLogin = true;
    view.loginMessage = "Signed in: player";
    view.language = Lang::Language::Spanish;
    view.format = SettingsFile::InstallFormat::Xiso;
    view.proxyCount = 4;
    view.proxyOn = true;
    snapshot("settings_signed_in", WebPages::settings(view));
}

static void settings_signing_in_elsewhere()
{
    WebPages::SettingsView view;
    view.user = std::string();
    view.acceptingLogin = false;
    view.loginMessage = "Signing in to archive.org...";
    view.language = Lang::Language::English;
    view.format = SettingsFile::InstallFormat::Files;
    view.proxyCount = 2;
    view.proxyOn = false;
    snapshot("settings_signing_in", WebPages::settings(view));
}

static void settings_signed_out()
{
    WebPages::SettingsView view;
    view.acceptingLogin = false;
    view.language = Lang::Language::English;
    view.format = SettingsFile::InstallFormat::Files;
    view.proxyCount = 0;
    view.proxyOn = false;
    snapshot("settings_signed_out", WebPages::settings(view));
}

static void log_lines()
{
    snapshot("log", WebPages::log(WebPages::LogText{"store: started\r\nqueue: <added> & ok\r\n", false}));
    snapshot("log_cut", WebPages::log(WebPages::LogText{"ed\r\ninstall: image of 3 sectors\r\n", true}));
    snapshot("log_missing", WebPages::log(WebPages::LogProblem::Missing));
    snapshot("log_unreadable", WebPages::log(WebPages::LogProblem::Unreadable));
    snapshot("exiting", WebPages::exiting());
}

int main()
{
    document_with_status_and_refresh();
    catalog_letter();
    catalog_loading();
    catalog_search();
    queue_entries();
    installed_games();
    settings_signed_in();
    settings_signing_in_elsewhere();
    settings_signed_out();
    log_lines();
    if (failures) return 1;
    printf("test_web_pages: ok\n");
    return 0;
}
