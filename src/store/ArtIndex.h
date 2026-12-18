#pragma once

// Art of each game in the MobCat repository, by redump name
// (assets/data/artindex.tsv, embedded in the XBE; made by scripts/make_art_index.py).
namespace ArtIndex
{
struct Entry
{
    const char* name;        // redump name = ZIP name without .zip
    const char* xmid;
    const char* titleId;
    const char* thumbnail;   // paths relative to thumbnail/, background/, icon/; "" if absent
    const char* background;
    const char* icon;
};

// nullptr if the game is not in the index.
const Entry* find(const char* redumpName);

// Full URL of an art kind ("thumbnail", "background" or "icon"), or "" if absent.
void url(const char* folder, const char* path, char* out, int size);
}
