#pragma once

#include <string>
#include <vector>

#include "store/ArtIndex.h"

// archive.org catalog by letter (the same collections as Classic Xbox Loader,
// core/catalog.py). Each list is stored in T:\cache\lists, so it shows at
// once and stays available while archive.org is down.
namespace Catalog
{
struct Game
{
    std::string file;          // "Halo 2 (USA, Europe) (En,Ja,...).zip"
    std::string title;         // "Halo 2"
    std::string region;        // "USA, Europe"
    std::string collection;    // "microsoft_xbox_h"
    long long size = 0;        // ZIP bytes
    const ArtIndex::Entry* art = nullptr;
};

const int kLetterCount = 27;
// "#", "A" ... "Z"
inline const char* letterLabel(int index)
{
    static const char* const kLabels[kLetterCount] = {"#", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
                                                      "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"};
    return index >= 0 && index < kLetterCount ? kLabels[index] : "?";
}

enum class State { Empty, Loading, Ready, Failed };

// Requests a letter; it loads on a worker thread (cache first, then network).
void request(int letter);

// Increments on any change to any letter: the UI copies a snapshot only when
// it changes.
long version();

// Safe copy of what is loaded. `message` is the load status for display.
State snapshot(int letter, std::vector<Game>& games, std::string& message);

// Download URL of the ZIP (encoded).
std::string downloadUrl(const Game& game);
// Encodes a name for a URL ("Halo 2 (USA)" -> "Halo%202%20%28USA%29").
std::string urlEncode(const std::string& text);
}
