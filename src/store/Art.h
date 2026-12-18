#pragma once

#include "store/ArtIndex.h"

// Covers and backgrounds of the selected game. A thread fetches them from
// GitHub once (they stay in T:\cache\art) and decodes them; the UI collects them
// with take() and creates the textures (D3D only from its own thread).
namespace Art
{
enum Kind { kCover, kBackground };

struct Pixels
{
    unsigned char* rgba = nullptr;   // release with ImageDecode::release
    int width = 0, height = 0;
    Kind kind = kCover;
    const ArtIndex::Entry* entry = nullptr;
};

// The game whose art is wanted now (nullptr: none). Unfinished work for an
// earlier game is abandoned.
void want(const ArtIndex::Entry* entry);

// Takes a finished image, if any. It may belong to an earlier game: compare `entry`.
bool take(Pixels& out);
}
