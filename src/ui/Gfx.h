#pragma once

// 2D drawing on D3D8: gradients, rounded corners, glows and Open Sans text
// (UTF-8, ASCII + Latin-1 for accented letters). Colors are 0xAARRGGBB.
namespace Gfx
{
const int kWidth = 640;
const int kHeight = 480;

enum Font
{
    kSmall,      // 14 px
    kBody,       // 16 px
    kLabel,      // 16 px semibold
    kTitle,      // 22 px semibold
    kHuge,       // 32 px semibold
    kFontCount
};

void init();
void beginFrame(unsigned long clearColor);
void endFrame();
// Keeps the last frame on screen while another XBE starts.
void persist();

// Rectangle with a vertical gradient (top to bottom).
void rect(float x, float y, float w, float h, unsigned long top, unsigned long bottom);
void roundRect(float x, float y, float w, float h, float radius, unsigned long top, unsigned long bottom);
// Radial glow: `color` at the center, transparent at the edge.
void glow(float cx, float cy, float rx, float ry, unsigned long color);

// `y` is the top of the line. Return the width drawn.
float text(Font font, const char* utf8, float x, float y, unsigned long color);
float textRight(Font font, const char* utf8, float right, float y, unsigned long color);
float textCenter(Font font, const char* utf8, float cx, float y, unsigned long color);
float textWidth(Font font, const char* utf8);
float lineHeight(Font font);

// Images (covers, backgrounds, icons). Create and draw them ONLY from the UI
// thread: D3D cannot be used from two threads.
struct Image
{
    void* texture = nullptr;
    int width = 0, height = 0;          // the image
    int texWidth = 0, texHeight = 0;    // its texture (powers of 2)
};
// 8-bit RGBA. Above `maxSide`, halved as many times as needed.
bool createImage(const unsigned char* rgba, int width, int height, Image* out, int maxSide = 1024);
void freeImage(Image* image);
// u0..v1: the part of the image drawn (0..1), for cropping.
void image(const Image& image, float x, float y, float w, float h, unsigned long color = 0xFFFFFFFF,
           float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1);

// Blends two colors (t = 0 -> a, t = 1 -> b) and sets the opacity.
unsigned long mix(unsigned long a, unsigned long b, float t);
unsigned long alpha(unsigned long color, float opacity);
}
