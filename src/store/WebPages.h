#pragma once

#include "store/Catalog.h"
#include "store/DownloadQueue.h"
#include "store/SettingsFile.h"
#include "ui/Lang.h"

#include <optional>
#include <string>
#include <variant>
#include <vector>

// HTML of the console's web pages, from plain values: it has no state of its own.
namespace WebPages
{
enum class Section { Catalog, Queue, Installed, Settings, Log };

struct Page
{
    std::optional<Section> section;   // highlighted in the navigation
    std::string status;   // the queue status line of the console header; empty when idle
    std::string content;
    std::optional<int> refreshSeconds;   // while something changes by itself
};

// The whole document: navigation, status line and content.
std::string document(const Page& page);

struct DriveSpace
{
    char letter;
    unsigned long long freeBytes;
};

struct CatalogRow
{
    int letter;
    Catalog::Game game;
    bool queued;
};

struct LetterList
{
    Catalog::State state;
    std::string message;   // load status
};

struct SearchResult
{
    std::string text;
    int lettersSearched;   // letters loaded so far
    bool cut;              // more matches than `rows` holds
};

struct CatalogView
{
    int letter;                          // the letter shown, and the one links keep
    std::variant<LetterList, SearchResult> list;
    std::vector<CatalogRow> rows;
    std::vector<DriveSpace> drives;      // present drives
    char drive;                          // target of "Add"
    std::string self;                    // this page's path and query: the form returns here
};
std::string catalog(const CatalogView& view);

struct QueueAction
{
    DownloadQueue::Action action;
    std::string label;
};

struct QueueRow
{
    DownloadQueue::EntryId id;
    std::string title;
    char drive;
    std::string status;
    bool failed;
    std::optional<double> fraction;   // the running entry, once its size is known
    std::vector<QueueAction> actions;
};

struct QueueView
{
    std::vector<QueueRow> rows;
    std::vector<std::string> details;   // where the time of the running download goes
};
std::string queue(const QueueView& view);

struct InstalledGame
{
    char drive;
    std::string name;
    bool app;
    bool image;
};

struct InstalledView
{
    bool scanning;
    std::vector<InstalledGame> games;   // games first, then applications
    std::vector<DriveSpace> drives;
};
std::string installed(const InstalledView& view);

struct SettingsView
{
    std::optional<std::string> user;    // signed in as; empty name allowed
    bool acceptingLogin;
    std::optional<std::string> loginMessage;   // since the last sign-in started
    Lang::Language language;
    SettingsFile::InstallFormat format;
    int proxyCount;
    bool proxyOn;
};
std::string settings(const SettingsView& view);

struct LogText
{
    std::string text;
    bool cut;   // `text` is the end of the log: its first line is partial
};
enum class LogProblem { Missing, Unreadable };
using LogView = std::variant<LogText, LogProblem>;
std::string log(const LogView& view);

// Shown while the console exits to the dashboard.
std::string exiting();

// The sign-in form, with a notice above it.
std::string loginForm(const std::optional<std::string>& notice);
std::string paragraph(const std::string& text);

// "1.4 GB", "512 MB".
std::string size(unsigned long long bytes);
}
