// Frame interpolation: the 3D drawn smoother than the game draws it, and frames shown in
// between the DS's 60 (fps_limit over 60). See interp.cpp.
#pragma once

#include <cstdint>

namespace rt {

class Machine;

// At the end of every emulated frame: takes in the 3D scene the game has just sent, if new.
void interp_frame(Machine &m);

// Prepares the image shown at frac (0 to 1) of the way from this emulated frame to the next.
// Afterwards interp_extra_output() says whether that image is the compositor's extra output
// (melonDS's BindOutputTexture(2)) or the frame's own: the frame's own too while the new
// scene is still being paired, unless wait.
void interp_prepare(Machine &m, double frac, bool draw_t0 = false, bool wait = false);   // debug: draw_t0, wait
bool interp_extra_output();
// How long the last new scene took to pair, from the end of its emulated frame (ns).
uint64_t interp_pair_ns();

// The renderer can draw the frames in between (the compute renderer, with interpolation on).
bool interp_available(Machine &m);
// Frames in between can be shown now: a usable pair of scenes, the current one recent
bool interp_active(Machine &m);

// Forgets the scenes (renderer recreated, menu, fast forward...): the frame's own image until
// two new scenes come.
void interp_reset();

struct InterpStats {   // since the last call
    unsigned scenes, usable, polygons, paired, moved, exact, gone, drawn;   // exact: worked out anew (reproject)
    unsigned unpaired;   // frames in between shown as the frame came: the new scene still being paired
    double pair_ms, draw_ms;   // CPU time: taking in and pairing scenes, drawing frames in between
};
InterpStats interp_stats();

}  // namespace rt
