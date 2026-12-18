#pragma once

// JPEG and PNG to RGBA (stb_image). Safe to call from any thread.
namespace ImageDecode
{
// Returns RGBA (4 bytes per pixel) or nullptr; release with release().
unsigned char* decode(const unsigned char* data, int length, int* width, int* height);
void release(unsigned char* pixels);
}
