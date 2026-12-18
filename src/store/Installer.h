#pragma once

#include "store/Catalog.h"
#include "store/DownloadQueue.h"

#include <optional>
#include <vector>

// Downloads and installs a game on its own thread:
//   - fetches the ZIP and inflates the ISO inside it locally;
//   - skips the video partition at the start (redump: 0x18300000) and stores
//     the game partition in parts under 4 GB (the FATX limit) in
//     <drive>:\Games\_cxs_tmp\<entry>;
//   - once the directory tree (XDVDFS) arrives, knows where the last file ends
//     and stops the download there: trailing padding is not fetched;
//   - copies the files to <drive>:\Games\<game> and deletes the parts.
// Each queue entry keeps its own parts and checkpoint, so a paused or failed
// download continues where it stopped.
namespace Installer
{
enum class Phase { Idle, Starting, Downloading, Installing, Done, Paused, Failed, Cancelled };

struct Progress
{
    Phase phase = Phase::Idle;
    long long done = 0;        // bytes of the current phase
    long long total = 0;       // -1 while unknown
    float speed = 0;           // bytes/s (download)
    char text[160] = "";       // current activity, in the UI language
    char folder[96] = "";      // final folder, e.g. "F:\Games\Halo 2"
    const ArtIndex::Entry* art = nullptr;
    char title[96] = "";
    char detail[96] = "";      // where the time goes
    char route[64] = "";       // download route: "direct" or "proxy ip:port + direct"
};

// Installs the entry on drive `drive` ('E', 'F', 'G'), continuing from its
// checkpoint if one was saved. False if an install is already running.
bool start(DownloadQueue::EntryId id, const Catalog::Game& game, char drive);
// Stops at the next safe point and keeps the data: the phase becomes Paused.
void pause();
// Stops and deletes the data: the phase becomes Cancelled.
void cancel();
Progress progress();
// Back to Idle after Done, Paused, Failed or Cancelled; gives the final progress.
// None while the install thread is still finishing.
std::optional<Progress> dismiss();
// Deletes the parts, checkpoint and partly copied files of an entry that is not running.
void discard(DownloadQueue::EntryId id, char drive);
struct Owner
{
    DownloadQueue::EntryId id;
    char drive;
};
// At startup: deletes parts and checkpoints that no entry in `keep` owns.
void cleanupLeftovers(const std::vector<Owner>& keep);
}
