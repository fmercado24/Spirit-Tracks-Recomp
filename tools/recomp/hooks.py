"""Gameplay hooks: C code that the generated code runs just before an instruction of the game.

Each hook names the module, the address of the instruction and what that instruction
must be (here, a BL and its target), so a ROM with different code fails the build
instead of being patched in the wrong place. The C code sees the CPU state that the
original instruction sees (R(n), flags) and calls into the runtime
(runtime/gameplay.cpp, declared in runtime/recomp.h).

The addresses here (and in WRAPS) are the European version's; for another version the
recompiler moves them with its address map (tools/recomp/regions.py).
"""
from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class Hook:
    module: str
    addr: int
    bl_target: int     # the instruction at addr is "bl bl_target"
    code: str
    why: str


HOOKS = [
    # Link's running speed, while the player moves him. f_ov000_02094d5c (Link's
    # movement under the player's control) passes the speed for this frame
    #   r2 = max run speed (0x2b8 at 0x020ace60) x stick or stylus tilt (x 0.3 in some state)
    # to f_ov000_0208fab0, which turns speed and heading into the movement Link wants
    # this frame (0x027e05f0). The velocity follows it (halved every frame, plus that),
    # so a faster speed here is a faster Link, with the walk / run animation picked
    # from it. Walks that the game makes on its own (cutscenes, f_ov000_0208fdd4) read
    # 0x020ace60 elsewhere and are left alone.
    Hook("ov000", 0x020953e0, 0x0208fab0, "R(2) = rt_link_speed(R(2));",
         "Link's speed under the player's control"),
    # The game's main loop, Game::Run (0x02013394), once a frame: just before it asks
    # CARD_IsPulledOut (no arguments; r0-r3 and r12 are free), with the game mode's
    # update and drawing for the frame still to come. The cheats (runtime/cheats.cpp)
    # make the calls into the game's code they need here, so the HUD learns about new
    # hearts or a new item the way the game itself tells it.
    Hook("main", 0x02013450, 0x02031e58, "rt_main_loop(cpu);",
         "the game's main loop, each frame"),
]


# Functions the runtime wraps: the generated function is named f_<module>_<addr>_orig and
# f_<module>_<addr> (what every call reaches, direct or through the dispatch tables) calls
# the runtime's wrapper, which calls the original.
WRAPS = {
    # NNS_G3dDraw (NitroSDK G3D: one model's render object, r0, drawn through the geometry
    # FIFO): the co-op mode records what Link's models draw and draws the other player's
    # Link next to them (runtime/coop.cpp)
    ("main", 0x0200cb10): "rt_g3d_draw",
    # MIi_CheckAnotherAutoDMA (NitroSDK MI: r0 = the DMA channel about to start, r1 = its
    # start timing), which stops the game for good when another auto-start DMA is on: the
    # runtime only logs that (runtime/machine.cpp)
    ("main", 0x02028918): "rt_dma_check",
}

