// SPDX-License-Identifier: GPL-2.0-or-later
#include "machine/ip19/window.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace sg::ip19 {

namespace {

constexpr u8 kNoKey = 0xFF;

// SGI key codes (keyboard(7)) by the key's place on the host's keyboard.
u8 key_code(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        static constexpr u8 kLetters[26] = {10, 35, 27, 17, 16, 18, 25, 26, 39, 33, 34, 41, 43, 36, 40, 47, 9, 23, 11, 24, 32, 28, 15, 20, 31, 19};
        return kLetters[sc - SDL_SCANCODE_A];
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) {
        static constexpr u8 kDigits[10] = {7, 13, 14, 21, 22, 29, 30, 37, 38, 45};
        return kDigits[sc - SDL_SCANCODE_1];
    }
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return static_cast<u8>(86 + sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_0) {
        static constexpr u8 kPad[10] = {57, 63, 64, 62, 68, 69, 66, 67, 74, 58};
        return kPad[sc - SDL_SCANCODE_KP_1];
    }
    switch (sc) {
        case SDL_SCANCODE_RETURN: return 50;
        case SDL_SCANCODE_ESCAPE: return 6;
        case SDL_SCANCODE_BACKSPACE: return 60;
        case SDL_SCANCODE_TAB: return 8;
        case SDL_SCANCODE_SPACE: return 82;
        case SDL_SCANCODE_MINUS: return 46;
        case SDL_SCANCODE_EQUALS: return 53;
        case SDL_SCANCODE_LEFTBRACKET: return 48;
        case SDL_SCANCODE_RIGHTBRACKET: return 55;
        case SDL_SCANCODE_BACKSLASH: case SDL_SCANCODE_NONUSHASH: return 56;
        case SDL_SCANCODE_SEMICOLON: return 42;
        case SDL_SCANCODE_APOSTROPHE: return 49;
        case SDL_SCANCODE_GRAVE: return 54;
        case SDL_SCANCODE_COMMA: return 44;
        case SDL_SCANCODE_PERIOD: return 51;
        case SDL_SCANCODE_SLASH: return 52;
        case SDL_SCANCODE_NONUSBACKSLASH: return 111;
        case SDL_SCANCODE_CAPSLOCK: return 3;
        case SDL_SCANCODE_LSHIFT: return 5;
        case SDL_SCANCODE_RSHIFT: return 4;
        case SDL_SCANCODE_LCTRL: return 2;
        case SDL_SCANCODE_RCTRL: return 85;
        case SDL_SCANCODE_LALT: return 83;
        case SDL_SCANCODE_RALT: return 84;
        case SDL_SCANCODE_UP: return 80;
        case SDL_SCANCODE_DOWN: return 73;
        case SDL_SCANCODE_LEFT: return 72;
        case SDL_SCANCODE_RIGHT: return 79;
        case SDL_SCANCODE_INSERT: return 101;
        case SDL_SCANCODE_DELETE: return 61;
        case SDL_SCANCODE_HOME: return 102;
        case SDL_SCANCODE_END: return 104;
        case SDL_SCANCODE_PAGEUP: return 103;
        case SDL_SCANCODE_PAGEDOWN: return 105;
        case SDL_SCANCODE_PRINTSCREEN: return 98;
        case SDL_SCANCODE_SCROLLLOCK: return 99;
        case SDL_SCANCODE_PAUSE: return 100;
        case SDL_SCANCODE_NUMLOCKCLEAR: return 106;
        case SDL_SCANCODE_KP_DIVIDE: return 107;
        case SDL_SCANCODE_KP_MULTIPLY: return 108;
        case SDL_SCANCODE_KP_MINUS: return 75;
        case SDL_SCANCODE_KP_PLUS: return 109;
        case SDL_SCANCODE_KP_ENTER: return 81;
        case SDL_SCANCODE_KP_PERIOD: return 65;
        default: return kNoKey;
    }
}

class SdlWindow final : public Window {
public:
    explicit SdlWindow(Machine& machine) : machine_(machine) {
        constexpr int w = VeniceRaster::kWidth, h = VeniceRaster::kHeight;
        if (!SDL_Init(SDL_INIT_VIDEO) || !SDL_CreateWindowAndRenderer("Onyx", w, h, SDL_WINDOW_RESIZABLE, &window_, &renderer_) ||
            !(texture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, w, h)))
            throw std::runtime_error(std::string("no window: ") + SDL_GetError());
        SDL_SetRenderLogicalPresentation(renderer_, w, h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        capture(false);
    }
    ~SdlWindow() override {
        SDL_DestroyTexture(texture_);
        SDL_DestroyRenderer(renderer_);
        SDL_DestroyWindow(window_);
        SDL_Quit();
    }
    SdlWindow(const SdlWindow&) = delete;
    SdlWindow& operator=(const SdlWindow&) = delete;

    bool update() override {
        const u64 now = SDL_GetTicks();
        if (now - shown_ < 16) return true;
        shown_ = now;
        for (SDL_Event e; SDL_PollEvent(&e);)
            if (!handle(e)) return false;
        const int right = static_cast<int>(right_), down = static_cast<int>(down_);
        if (right || down) {
            right_ -= static_cast<float>(right);
            down_ -= static_cast<float>(down);
            machine_.keyboard().move(right, -down);
        }
        if (machine_.raster().changes() != changes_) {
            changes_ = machine_.raster().changes();
            machine_.raster().compose(picture_);
            SDL_UpdateTexture(texture_, nullptr, picture_.data(), VeniceRaster::kWidth * 4);
        }
        SDL_RenderClear(renderer_);
        SDL_RenderTexture(renderer_, texture_, nullptr, nullptr);
        SDL_RenderPresent(renderer_);
        return true;
    }

private:
    void capture(bool on) {
        captured_ = on;
        SDL_SetWindowRelativeMouseMode(window_, on);
        SDL_SetWindowTitle(window_, on ? "Onyx - Ctrl+Alt+G releases the mouse" : "Onyx - click the screen to capture the mouse");
    }
    bool handle(const SDL_Event& e) {
        Keyboard& kb = machine_.keyboard();
        switch (e.type) {
            case SDL_EVENT_QUIT: return false;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                capture(false);
                for (u8 c = 0; c < 128; ++c)
                    if (held_[c]) kb.key(c, held_[c] = false);
                break;
            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
                const bool down = e.type == SDL_EVENT_KEY_DOWN;
                if (down && e.key.scancode == SDL_SCANCODE_G && (e.key.mod & SDL_KMOD_CTRL) && (e.key.mod & SDL_KMOD_ALT)) {
                    capture(false);
                    break;
                }
                const u8 code = key_code(e.key.scancode);
                if (code == kNoKey) break;
                if (e.key.repeat) kb.repeat(code);
                else if (held_[code] != down) kb.key(code, held_[code] = down);
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
                if (captured_) right_ += e.motion.xrel, down_ += e.motion.yrel;
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
                const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (!captured_) {
                    if (down) capture(true);
                } else if (e.button.button >= 1 && e.button.button <= 3) {
                    kb.button(e.button.button - 1u, down);
                }
                break;
            }
            default: break;
        }
        return true;
    }

    Machine& machine_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* texture_ = nullptr;
    std::vector<u32> picture_;
    u64 shown_ = 0, changes_ = ~u64{0};
    float right_ = 0, down_ = 0;
    bool captured_ = false, held_[128] = {};
};

}  // namespace

std::unique_ptr<Window> open_window(Machine& machine) { return std::make_unique<SdlWindow>(machine); }

}  // namespace sg::ip19
