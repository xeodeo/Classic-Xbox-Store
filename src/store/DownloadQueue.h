#pragma once

#include "store/Catalog.h"

#include <stdint.h>

#include <optional>
#include <string>
#include <vector>

// Games waiting to be downloaded and installed, in order. One entry is active
// at a time; the installer does the work and reports back with finish() or
// fail(). Not thread safe: used from the UI thread only.
namespace DownloadQueue
{
struct EntryId
{
    uint32_t value;
    bool operator==(EntryId other) const { return value == other.value; }
};

// Pausing: asked to pause; the installer is still stopping.
enum class State { Waiting, Active, Pausing, Paused, Failed };

struct Entry
{
    EntryId id;
    Catalog::Game game;   // art is not saved: the caller looks it up again
    char drive;
    State state;
    std::optional<std::string> failure;   // set in State::Failed: why, in the UI language
};

// What the caller must do to the installer or the disk after a change.
enum class Effect {
    None,
    PauseActive,    // stop the running install and keep its data
    CancelActive,   // stop the running install and delete its data
    DeleteData,     // delete the entry's saved part files and checkpoint
};

enum class Outcome { Done, Cancelled, Paused };

// What the user can do to an entry, offered in this order by actions().
enum class Action { Pause, Resume, DownloadNow, Remove };
std::vector<Action> actions(State state);

struct Parsed;

// Work left: the running entry and those waiting, which run one after another.
struct Pending
{
    int games;
    long long waitingZipBytes;   // the waiting entries' whole ZIPs
};

class Queue
{
public:
    // None when the same ZIP is already queued.
    std::optional<EntryId> add(const Catalog::Game& game, char drive);
    Effect pause(EntryId id);
    // Puts a paused or failed entry back in line. False if there is nothing to resume.
    bool resume(EntryId id);
    Effect remove(EntryId id);
    // Moves the entry right behind the running one and wakes it if paused or failed.
    bool downloadNow(EntryId id);
    // Marks the first waiting entry active, unless one is running.
    std::optional<EntryId> startNext();
    // The installer stopped. For an entry removed meanwhile, the kept data must go.
    Effect finish(EntryId id, Outcome outcome);
    Effect fail(EntryId id, const std::string& reason);

    const std::vector<Entry>& entries() const { return m_entries; }
    const Entry* find(EntryId id) const;
    Pending pending() const;

    // The running entry is saved first, as waiting (paused if pausing): it continues
    // first after a restart.
    std::string format() const;
    // None for an unknown format.
    static std::optional<Parsed> parse(const std::string& text);

private:
    Entry* lookup(EntryId id);
    std::vector<Entry>::iterator position(EntryId id);

    std::vector<Entry> m_entries;
    uint32_t m_nextId = 1;
};

struct Parsed
{
    Queue queue;
    int droppedLines;   // damaged lines: their entries are lost
};
}
