#pragma once

// Native PSP pad state.  SDL's PSP joystick driver does not supply a game
// controller mapping, so the pad is polled through sceCtrl and converted into
// SDL controller events by app.cpp (the same approach as the PS4 port).
struct PspPadState {
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool cross = false;
    bool circle = false;
    bool square = false;
    bool triangle = false;
    bool l1 = false;
    bool r1 = false;
    bool start = false;
    bool select = false;
    bool home = false;
    float stick_x = 0.0f;   // -1..1
    float stick_y = 0.0f;   // -1..1
};

bool psp_pad_init();
void psp_pad_poll(PspPadState& out);
