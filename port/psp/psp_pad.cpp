#include "psp_pad.h"

#include <pspctrl.h>

#include "platform_paths.h"

namespace {

constexpr unsigned kAnalogCentre = 128;
constexpr unsigned kAnalogDeadzone = 32;

float analog(int value) {
    int v = value - static_cast<int>(kAnalogCentre);
    if (v < -128) {
        v = -128;
    } else if (v > 127) {
        v = 127;
    }
    if (v > -static_cast<int>(kAnalogDeadzone) &&
        v < static_cast<int>(kAnalogDeadzone)) {
        return 0.0f;
    }
    return static_cast<float>(v) / 128.0f;
}

}  // namespace

bool psp_pad_init() {
    const int cycle_rc = sceCtrlSetSamplingCycle(0);
    const int mode_rc = sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    jill_paths::trace("pad: sceCtrl cycle=%d mode=%d", cycle_rc, mode_rc);
    return mode_rc >= 0;
}

void psp_pad_poll(PspPadState& out) {
    SceCtrlData pad{};
    if (sceCtrlPeekBufferPositive(&pad, 1) < 1) {
        return;
    }
    const unsigned buttons = pad.Buttons;
    static unsigned last_buttons = 0;
    if (buttons != last_buttons) {
        jill_paths::trace("pad: raw=%08x lx=%u ly=%u", buttons, pad.Lx, pad.Ly);
        last_buttons = buttons;
    }
    out.up = (buttons & PSP_CTRL_UP) != 0;
    out.down = (buttons & PSP_CTRL_DOWN) != 0;
    out.left = (buttons & PSP_CTRL_LEFT) != 0;
    out.right = (buttons & PSP_CTRL_RIGHT) != 0;
    out.cross = (buttons & PSP_CTRL_CROSS) != 0;
    out.circle = (buttons & PSP_CTRL_CIRCLE) != 0;
    out.square = (buttons & PSP_CTRL_SQUARE) != 0;
    out.triangle = (buttons & PSP_CTRL_TRIANGLE) != 0;
    out.l1 = (buttons & PSP_CTRL_L1) != 0;
    out.r1 = (buttons & PSP_CTRL_R1) != 0;
    out.start = (buttons & PSP_CTRL_START) != 0;
    out.select = (buttons & PSP_CTRL_SELECT) != 0;
    out.home = (buttons & PSP_CTRL_HOME) != 0;
    out.stick_x = analog(static_cast<int>(pad.Lx));
    out.stick_y = analog(static_cast<int>(pad.Ly));
}
