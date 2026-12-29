// Gamepad-style controls: buttons and the sticks become the stylus gestures the game
// expects on foot (aimed from where Link stands) and on the train (padtouch.cpp).
#pragma once

namespace rt {

class Machine;

struct PadInput {
    float move_x = 0, move_y = 0;   // -1..1, screen directions (y down): left stick / move keys
    float look_x = 0, look_y = 0;   // right stick (the train: look around)
    bool talk = false, sword = false, roll = false;   // buttons held this frame
    bool sword_target = true;   // the sword goes for the nearest enemy (setting)
};

// What the gamepad-style controls do this frame.
enum PadMode : int {
    kPadOff,     // the buttons are the DS ones, the stick the +Control Pad
    kPadFoot,    // Link on foot: talk, sword, roll and the stick are gestures
    kPadTrain,   // driving the train: the stick is the levers, roll the whistle, sword the
                 // cannon, the right stick looks around (see padtouch_camera); talk stays
                 // the DS A (messages)
};

// Once per frame. Returns true with the point to touch (DS pixels) this frame, and the
// mode for the next frame's buttons. stylus_busy: the mouse or the gamepad cursor is
// touching this frame (gestures wait).
bool padtouch_frame(Machine &m, const PadInput &in, bool stylus_busy, int &x, int &y, PadMode &mode);

// Last frame: the right stick looks around (driving the train, no message on the screen;
// with one it is the cursor again, to answer questions).
bool padtouch_camera();

// Link on foot under the player's control, the world on the touch screen (the same test
// as kPadFoot; video.cpp's hybrid layout keeps the minimap then).
bool padtouch_on_foot(Machine &m);

}  // namespace rt
