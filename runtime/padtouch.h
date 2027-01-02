// Gamepad-style controls: buttons and the sticks become the stylus gestures the game
// expects on foot (aimed from where Link stands), with an item, on the train and for the
// answers to a question (padtouch.cpp).
#pragma once

namespace rt {

class Machine;

struct PadInput {
    float move_x = 0, move_y = 0;   // -1..1, screen directions (y down): left stick / move keys
    float look_x = 0, look_y = 0;   // right stick (the train: look around)
    bool talk = false, sword = false, roll = false;   // buttons held this frame
    bool item = false;              // the item button: held, aim with the stick; let go, use it
    bool up = false, down = false;  // the +Control Pad (or the stick) up / down: choose an answer
    bool sword_target = true;       // the sword goes for the nearest enemy (setting)
};

// What the gamepad-style controls do this frame.
enum PadMode : int {
    kPadOff,     // the buttons are the DS ones, the stick the +Control Pad
    kPadFoot,    // Link on foot: talk, sword, roll and the stick are gestures
    kPadTrain,   // driving the train: the stick is the levers, roll the whistle, sword the
                 // cannon, the right stick looks around (see padtouch_camera); talk stays
                 // the DS A (messages)
    kPadItem,    // Link with an item out: the stick aims it, the buttons use it
    kPadAnswer,  // a question on the touch screen: up / down choose the answer, talk picks it
};

struct PadOutput {
    bool touch = false;   // the stylus is down this frame, at x, y (DS pixels)
    int x = 0, y = 0;
    PadMode mode = kPadOff;   // for this frame's buttons
    bool hold_r = false;      // the DS R held: the item out
    bool blow = false;        // blow into the microphone (the Whirlwind, let go)
    bool talk_used = false;   // the talk button picked an answer: it is not the DS A
    // where to show the pointer: the item's aim (with the path it will take from Link,
    // path_n points) or the answer chosen
    bool marker = false;
    float mx = 0, my = 0;
    int path_n = 0;
    float path[2 * 48];
};

// Once per frame, before the buttons are read. stylus_busy: the mouse or the gamepad
// cursor is touching this frame (gestures wait).
void padtouch_frame(Machine &m, const PadInput &in, bool stylus_busy, PadOutput &out);

// Last frame: the right stick looks around (driving the train, no message on the screen;
// with one it is the cursor again, to answer questions).
bool padtouch_camera();

// Link on foot under the player's control, the world on the touch screen (the same test
// as kPadFoot; video.cpp's hybrid layout keeps the minimap then).
bool padtouch_on_foot(Machine &m);

}  // namespace rt
