# Mario Kart World, Switch 2 (0400C3F00006E000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's
# NSO build ID ("Registered patches" there). The observation gates make the 3D cameras and the 2D layer follow the picture's shape.

# 1.8.0 and 1.9.0 main: the 3D cameras and the 2D layer follow the picture's shape (Game settings > Aspect ratio; dm/host/android/mkw_wide.c, GPL-3.0-or-later). Five observation gates, the kind in the
# parameter's bits from 5 up (0 camera aspect store, register in bits 0-4; 1 draw setup; 2 text setup; 3 projection rows). The callback does nothing unless the launcher set
# DM_VK_PICTURE_ASPECT to a shape other than 16:9. Every original word is position independent and checked by the rewriter. Sites and idea: adriadam10's mkw-recomp (MIT),
# recomp/patches-mkw-180.txt `aspect` set, found again by disassembly of this build (its bl / ldp sites move to the instruction before or after, a gate cannot relocate a branch)
_MKW_WIDE = 33   # OBS_MKW_WIDE in dm/host/dm.h
OBS = {
  'd00e4f399e411d0613aa8d26b1c02fef': [
    (0x8a6d8, _MKW_WIDE | 8 << 8, 'bd00b100', 'layer camera aspect store (str s0,[x8,#0xb0], the viewport width over height); x8 the sead::PerspectiveProjection, s0 widened before the store'),
    (0x8a788, _MKW_WIDE | 11 << 8, 'bd00b160', 'the same store in the second copy of the loop (str s0,[x11,#0xb0]); x11 the projection'),
    (0x17f3c1c, _MKW_WIDE | 1 << 13, 'bd00df20', 'nn::ui2d draw constant-buffer setup, before its bl to DrawInfo\'s projection getter (main+0x17ed900); x0 pointed at a scaled copy of the 16:9 projection'),
    (0x1805f18, _MKW_WIDE | 2 << 13, 'a90d22c8', 'nn::ui2d text setup, before its bl to the same getter; x0 pointed at a scaled copy, pane in x21'),
    (0x17f5088, _MKW_WIDE | 3 << 13, '4f809027', 'view-projection product made on the CPU, after ldp q0,q4,[x21,#0x10]; q0 (x row) or q4 (y row) scaled'),
  ],
  'f5d2aabbe31e639e38132f8d23aa5e3d': [
    (0x7c928, _MKW_WIDE | 8 << 8, 'bd00b100', 'layout-layer camera aspect store, str s0,[x8,#0xb0]'),
    (0x7c9d8, _MKW_WIDE | 11 << 8, 'bd00b160', 'world-layer camera aspect store, str s0,[x11,#0xb0]'),
    (0x183511c, _MKW_WIDE | 1 << 13, 'bd00df20', 'nn::ui2d draw setup before DrawInfo\'s projection getter at 0x182ee00'),
    (0x1847418, _MKW_WIDE | 2 << 13, 'a90d22c8', 'nn::ui2d text setup before the same getter'),
    (0x1836588, _MKW_WIDE | 3 << 13, '4f809027', 'view-projection product after ldp q0,q4,[x21,#0x10]'),
  ],
}

# 1.8.0 and 1.9.0 main: the haze over distant scenery flickered, thick for one picture in four to eight. The game's parallel draw job (1.9.0 main+0x1b8a70) starts each worker on a task of its
# own, with no order between them. Core 0's first task fills the view's environment constants (c15, 0x2960 bytes) and sets the view's bit in a mask (manager +0x4ac, main+0x33b5b8). Core 1's
# binds that block for the weather map (main+0x16f290), and binds zeros while the bit is clear. Each frame clears the mask and keeps the last frame's at +0x4a8 (main+0xb4ea4). The first task
# is ahead by about 1 ms, which a phone's unequal cores do not keep; a map drawn with zeros gives the fog, through a GPU readback, the density and colour of another weather state. The host
# cannot order two tasks that the game leaves unordered. The cut reads both masks with one load and takes zeros only for a view ready in neither frame. A reader that comes first then binds the
# last frame's block, as the game itself does between setting the bit and storing the new block's address (main+0x33c2e0); it is whole, since the frames alternate between two arenas.
#   before: ldr w10,[x9,#0x4ac]; ldr x21,[...]; lsr w10,w10,w8; tbz w10,#0,zeros;                      ldr w10,[x9,#0x70]; ldr x9,[x9,#0x78]
#   after:  ldr x10,[x9,#0x4a8]; ldr x21,[...]; lsr x10,x10,x8; tst x10,#0x100000001; b.eq zeros; ldp x10,x9,[x9,#0x70]   (no branch enters the site)
_ENV_READY = "a view's draw job that runs before this frame's environment constants are filled binds the last frame's, not zeros (haze flicker)"
CUTS = {
  'd00e4f399e411d0613aa8d26b1c02fef': [
    (0x13a480, '2aad44b9b52a41f94a25c81aea1901362a7140b9293d40f9',
     '2a5542f9b52a41f94a25c89a5f0100f2c01901542a2547a9', _ENV_READY),
  ],
  'f5d2aabbe31e639e38132f8d23aa5e3d': [
    (0x16f2e0, '2aad44b9b52641f94a25c81a4a1a01362a7140b9293d40f9',
     '2a5542f9b52641f94a25c89a5f0100f2201a01542a2547a9', _ENV_READY),
  ],
}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md)
BINDING = [
    {'what': 'camera aspect and 2D layer: the 3D cameras and the UI follow the picture shape (Game settings > Aspect ratio)', 'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': 'the five sites are fixed addresses for each build of sead and nn::ui2d',
     'blocked': 'the aspect stores and the projection getter calls could be found by function fingerprint'},
    {'what': "environment constants of a view drawn before this frame's are filled: the last frame's, not zeros (haze flicker)", 'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': "a race between two tasks of the game's own parallel draw job, at a fixed address in each build",
     'blocked': "MATCH_CUTS could carry it with the function that keeps the last frame's mask as its second function; 1.8.0's original module was not on hand for its fingerprints",
     'checked': 'the read, the clear, the set and the zero path in the 1.8.0 and 1.9.0 modules, 2026-12-25'},
]
