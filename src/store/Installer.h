#pragma once

#include "store/Catalog.h"

// Downloads and installs a game on its own thread:
//   - fetches the ZIP and inflates the ISO inside it locally;
//   - skips the video partition at the start (redump: 0x18300000) and stores
//     the game partition in parts under 4 GB (the FATX limit) in
//     <drive>:\Games\_cxs_tmp;
//   - once the directory tree (XDVDFS) arrives, knows where the last file ends
//     and stops the download there: trailing padding is not fetched;
//   - copies the files to <drive>:\Games\<game> and deletes the parts.
namespace Installer
{
enum class Phase { Idle, Starting, Downloading, Installing, Done, Failed, Cancelled };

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

// Starts installing on drive `drive` ('E', 'F', 'G'). False if one is already running.
bool start(const Catalog::Game& game, char drive);
void cancel();
Progress progress();
// Back to Idle after Done/Failed/Cancelled.
void dismiss();

// Unfinished download that can be resumed (a checkpoint was left when the store
// closed, the console was switched off, or the network failed).
struct Pending
{
    char title[96] = "";
    char folder[96] = "";
    long long written = 0;       // bytes saved on disk
    long long isoPosition = 0;   // ISO position reached
    bool installing = false;     // already downloaded: only the copy is left
    const ArtIndex::Entry* art = nullptr;
};
bool pending(Pending& out);
bool resume();            // continues the unfinished download
void discardPending();    // deletes the download and the checkpoint

// Deletes the parts an interrupted download left behind (for example after
// quitting with the button combination): <drive>:\Games\_cxs_tmp. Run at startup.
void cleanupLeftovers();
}
