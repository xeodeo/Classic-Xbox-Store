#pragma once

#include <string>

// On-screen keyboard for the controller: D-pad moves, A types, X deletes,
// Y toggles shift, Back shows or hides the password, Start accepts, B cancels.
class Keyboard
{
public:
    enum Button : unsigned
    {
        kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kA = 16, kB = 32, kX = 64, kY = 128, kStart = 256, kBack = 512
    };
    enum class Result { Editing, Accepted, Cancelled };

    void open(const char* title, const char* initial, bool secret);
    Result handle(unsigned pressed);
    void draw() const;
    const std::string& text() const { return m_text; }

private:
    std::string m_title;
    std::string m_text;
    bool m_secret = false;
    bool m_show = false;
    bool m_shift = false;
    int m_row = 1;
    int m_column = 0;
};
