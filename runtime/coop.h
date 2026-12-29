// Co-op mode: the other player's Link, drawn in this copy's world (coop.cpp).
#pragma once

#include <cstdint>
#include <string>

namespace rt {

class Machine;

// Between frames (frontend_frame): what this copy's Link drew is sent to the others, and
// what the others sent is kept for drawing.
void coop_frame(Machine &m);

// A ghost datagram from another copy (netsync.cpp hands them over).
void coop_receive(const uint8_t *data, int size, const std::string &from);
constexpr uint32_t kCoopMagic = 0x68675453;   // "STgh"

struct CoopStatus {
    bool on = false;
    bool in_place = false;   // this copy's Link is in a scene and room
    int scene = -1, room = -1;
    struct Other {
        std::string name;
        int scene = -1, room = -1;
        float seconds = 0;   // since its last ghost
        bool here = false;   // drawn here now
    };
    Other other;             // the last one heard from (seconds < 0: none)
};
void coop_status(CoopStatus &s);

}  // namespace rt
