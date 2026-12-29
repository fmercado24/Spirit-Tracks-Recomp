// Local network: copies of the game on the same network share their progress (items,
// quiver and bomb bag, heart containers, the story's marks). netsync.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rt {

// Once per frame, between frames (the game is stopped): sends, receives and applies.
// While the game is paused (F1 menu, window in the background) also, with game_runs
// false: then it only talks, and what comes is applied once the game runs again (some
// changes are calls into the game, made by its next frame).
void netsync_frame(bool game_runs = true);

// To the other copies (those heard from lately, and the IP in F1 > Red local): one
// datagram of the co-op mode (coop.cpp); its group and sender are filled in here.
void netsync_send_ghost(std::vector<uint8_t> &packet);

struct NetsyncStatus {
    bool on = false;          // F1 > Red local: sharing
    bool in_game = false;     // this copy is in the adventure (nothing to share before)
    std::string error;        // the network could not be used (why), or the other IP is not valid
    struct Peer {
        std::string name, address;
        float seconds = 0;    // since its last message
        bool in_game = false;
    };
    std::vector<Peer> peers;  // the copies heard from in the last minute
    std::vector<std::string> log;   // what came from them, the newest last
};
void netsync_status(NetsyncStatus &s);

}  // namespace rt
