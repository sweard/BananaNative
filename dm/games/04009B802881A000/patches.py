# Mewgenics, Switch 2 (04009B802881A000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's
# NSO build ID ("Registered patches" there).

# main 2b5b50dd: game time at real speed at every frame limit, 60 included (dm/host/android/mewg_clock.c). The frame-time function main+0xaf13e0 (called once a frame from the main
# loop at 0xa41508; its result, through 0xaf14d0, feeds the update accumulator +0xc28) snaps each frame to whole periods of its vsync clock's rate (main+0x140b510: +0 now, +8 rate
# 60.0, +0x10 snap flag 1, both set by its init at 0xaf1540..0xaf154c), and nothing ever writes the clock's "now": every frame is 1/60 s of game time, so the game runs at
# fps / 60 of real speed. One observation gate on the function's first read of the clock (ldrb w10,[x9,#0x10], x9 the clock just loaded from its GOT slot main+0x137fb18), before
# any of its fields is read: the host writes the rate there (1 / the real time since the last frame), so the game's own path gives that frame its real length. The original word
# is position independent and checked by the rewriter
_MEWG_CLOCK = 44   # OBS_MEWG_CLOCK in dm/host/dm.h
OBS = {
  '2b5b50dd34e74ff21c7488a7507523bd': [
    (0xaf13ec, _MEWG_CLOCK, '3940412a', "frame-time function main+0xaf13e0: the snap flag's load (ldrb w10,[x9,#0x10]); x9 the vsync clock (+0 now, +8 rate, +0x10 flag), "
     "the timer (+0 output, +8 frequency, +0x10 prev, +0x18 error) at x9 - 0x38"),
  ],
}
BINDING = [
    {'what': "game clock: the frame-time function's vsync rate written from real time each frame, so the game runs at real speed at every frame limit", 'now': 'build',
     'goal': 'game', 'purpose': 'frame rate',
     'why': "the clock, the timer and the frame-time function are the game's own code and data at fixed addresses of this build; the game takes no setting that feeds the clock real time",
     'blocked': 'one build on hand; the function could be found by fingerprint (the 208 bytes 0xaf13f8..0xaf14c8: fmov d1,#0.75, scvtf d1,x14,#2 and the unsigned csinc after fcvtas)'},
]
