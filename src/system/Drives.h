#pragma once

// Hard disk drives (E, F, G) and the games installed on them.
namespace Drives
{
struct Drive
{
    char letter;                    // 'E', 'F', 'G'
    bool present;
    unsigned long long freeBytes;
    unsigned long long totalBytes;
};

struct GameFolder
{
    char path[64];                  // "F:\Games"
    int count;                      // games (subfolders with default.xbe or an XISO image)
};

struct Game
{
    char name[48];
    char drive;
    bool app;                       // in an applications folder (Apps...)
    bool image;                     // an XISO image, no default.xbe: the dashboard opens it
    char folder[64];                // containing folder: "F:\Games"
};

const int kDriveCount = 3;
const int kMaxFolders = 16;
const int kMaxGames = 512;

// XAPI mounts only D:, T:, U: and Z:. This links E:, F: and G: to their partitions.
void mount();

// Maps D: to a folder ("F:\\Games\\Halo 2") to launch its default.xbe:
// XLaunchNewImage accepts only paths on D:. False if the drive is not E, F or G.
bool mapDTo(const char* folder);

// Reads free space of each drive and finds games. Takes a while (walks FATX).
void scan();

const Drive* drives();              // kDriveCount entries
const GameFolder* folders(int* count);
const Game* games(int* count);
}
