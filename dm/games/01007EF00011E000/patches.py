# The Legend of Zelda: Breath of the Wild (01007EF00011E000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
import struct
from nso_asm import ADDI, ADRP, B, BEQ, BL, CBNZW, LDRX
CUTS = {
  # The Legend of Zelda: Breath of the Wild 1.9.0 (v1114112) main: 60 fps. The main loop of sead::GameFrameworkNx (main+0x112660c) runs a dynamic interval (framework +0x267 = 1):
  # every frame it computes how many vsyncs the last frame needed (rounded up), clamped to [2, max 3] (the max comes from the interval controller +0xc, constructed at main+0x1126c04); it steps up after 3 overrunning frames in a row,
  # steps down one level every 6 frames until 2, and hands the result through setWaitVsyncInterval (vtable +0x130, main+0x11269b8) to presentation (nvnWindowSetPresentInterval).
  # The game logic time step follows it: ksys::VFR is initialized with a base interval of 2 (constant 2 at main+0x127e740 → VFR::init main+0x151d2d0), and every frame VFR::updateInterval (main+0x151d3d0,
  # called at main+0xcf9ad4 / main+0x1281044) takes the framework's current interval (vtable +0x138); the frame ratio = current interval / 2 -- at interval 1 each frame advances half a 30 fps tick and the game speed stays the same;
  # when it struggles and steps back to 2 / 3 the ratio is 1 / 1.5, again at the same speed. So only the floor changes from 2 to 1: the lower bound of the candidate interval (two places), the step-down target recorded when stepping up, max(candidate, 3) - 1 → max(candidate, 2) - 1,
  # and stepping down stops at < 3 → < 2. On hardware the same logic starting from 1 would also be 60 fps; it falls back to 30 by itself only when its input shows a slow frame (the last two cuts make that input include the GPU time).
  # With the frame step (FRAME_STEP below) the host's step replaces the controller's interval, except while the game's own VFR override is set (and at fps_target 0): the framework then keeps the controller's
  'cd57b23fa4bbad65803d9788c01821ee': [
    (0x112670c, '6041201e', '4041201e', 'lower bound of the candidate interval: fmov s0,s11 (2.0) → fmov s0,s10 (1.0)'),
    (0x1126710, '7f0b0071', '7f070071', 'lower bound of the candidate interval: cmp w27,#2 → cmp w27,#1'),
    (0x112665c, '78008052', '58008052', 'step-down target recorded when stepping up, max(candidate, w24) − 1: mov w24,#3 → mov w24,#2'),
    (0x1126748, '1f0d0071', '1f090071', 'step-down target recorded when stepping up: cmp w8,#3 → cmp w8,#2'),
    (0x1126794, '3f0d0071', '3f090071', 'stepping down stops at < 3 → at < 2: cmp w9,#3 → cmp w9,#2'),
    # The controller's input (framework +0x250, controller main+0x1126cec..) is the main thread's CPU span up to the draw step (about 2.7 ms in the first shrine), so GPU-bound frames stayed at interval 1 and the game ran slow
    # (iPhone 16 Pro Max: 25 ms frames, two thirds of the speed). The game has a GPU-time path that uses max(CPU span, GPU time between the frame's two timestamp reports, framework +0x220, read after the fence wait)
    # but takes it only while [main+0x1e3a638]+0x1d2b8 is set (64 of 6,046 shrine frames); both of its checks become branches into it. The GPU time needs the profile's gpu_timestamps segment
    (0x112691c, 'c00000b4', '03000014', 'interval controller always takes the GPU time path (CPU span timing): cbz x0,#0x1126934 → b #0x1126928'),
    (0x1126974, 'c00000b4', '03000014', 'interval controller always takes the GPU time path (takes max(CPU span, GPU time)): cbz x0,#0x112698c → b #0x1126980'),
  ],
}

# The setter is called once per frame. The two VFR updates can land on opposite sides
# of a host present, so neither may take a second sample from the host.
def fractional_clock(ctx):
    here, emit, state = ctx.here, ctx.emit, ctx.state
    def words(site, *values):
        ctx.site(site, struct.pack(f'<{len(values)}I', *values).hex())

    def if_zero(reg, to, wide=False):
        # CBNZW and CBZ have the same immediate encoding. sf selects the X register.
        emit((CBNZW(reg, here(), to) ^ (1 << 24)) | (int(wide) << 31))

    # Both displaced instructions push the same frame. Rejoin the original
    # function with its original arguments when no host step is available.
    def entry(site):
        words(site, 0xa9be7bfd)
        original = here(); emit(0xa9be7bfd); emit(B(here(), site + 4))
        clear = here(); emit(0xb9030e1f); emit(0xb9030a1f); emit(B(here(), original))   # clear the latch and pending sample
        return original, clear

    site = 0x11269b8
    original, clear = entry(site)
    deliver = here(); if_zero(17, clear)
    for w in (0x2a1103e1, 0xf9401a11, 0x8b214231, 0xf9001a11):   # w1 = step; count the whole units at +0x30
        emit(w)
    emit(0xb9030e09); emit(0xb9030a09)   # latch the float bits at +0x30c and mark that sample unconsumed at +0x308
    emit(B(here(), original))
    legacy = here(); emit(0x2a1f03e9); emit(0xb9402211); emit(B(here(), deliver))   # zero ratio; the step at +0x20
    start = here(); emit(ADRP(16, here(), state)); emit(0xb9400211)   # target
    if_zero(17, clear)
    emit(ADRP(17, here(), 0x1e93890)); emit(LDRX(17, 17, 0x890 // 8))
    if_zero(17, clear, wide=True)
    emit(0x3940a631); emit(CBNZW(17, here(), clear))    # the game fixes its interval
    emit(0xb9400611); emit(CBNZW(17, here(), legacy))   # movie already started
    emit(0xf9418209); if_zero(9, legacy, wide=True)      # the aligned ratio/ticks pair is one host publication
    emit(0xd360fd31); emit(B(here(), deliver))           # high word = conserved whole ticks; low word = measured ratio
    ctx.put(site, [B(site, start)], 'setWaitVsyncInterval: latch one clock sample per frame and deliver the whole-vsync interval')

    site = 0x151d3d0
    original, clear = entry(site)
    fixed = here(); emit(0xb9402c11); emit(0xb9002611); emit(B(here(), clear))   # publish VFR +0x2c for the host
    start = here(); emit(ADRP(16, here(), state)); emit(0xb9400211)
    if_zero(17, clear)
    emit(0x3940a411); emit(CBNZW(17, here(), fixed))   # override can start before the next setter call
    emit(0xb900261f)                                   # no game-fixed interval
    emit(0xb9400611); emit(CBNZW(17, here(), clear))   # discard a stale sample on movie entry
    emit(0xb9430211); if_zero(17, clear)               # host returned to whole-vsync timing
    emit(B(here(), original))
    ctx.put(site, [B(site, start)], 'VFR::updateInterval: publish its own fixed step and retire the latched ratio on override or movie entry')

    # The VFR recomputes +0x30 only when its integer interval changes, compares it to
    # the previous frame's +0x3c, and updates +0x3c. Inject the ratio before the
    # comparison so the existing per-core getters and time multipliers all see it.
    # x9 is reloaded at +0x151d4a4 before it is next read.
    words(0x151d484, 0x1e202020, 0x3900a268, 0x54000040, 0xbd003e61)
    compare = here(); emit(0x1e202020); emit(B(here(), 0x151d488))   # original fcmp s1,s0
    start = here(); emit(ADRP(16, here(), state)); emit(0xb9430e09)    # ldr w9,[x16,#0x30c]
    if_zero(9, compare)
    emit(0x1e270121)   # fmov s1,w9
    # Count this sample when it actually reaches the VFR. An override may discard
    # it between setter and update, and either of two updates may consume it first.
    emit(ADDI(17, 16, 0x308))
    for w in (0x885f7e29, 0x880a7e3f, 0x35ffffca):   # ldxr w9,[x17]; stxr w10,wzr,[x17]; retry on contention
        emit(w)
    if_zero(9, compare)
    for w in (0x1e22c030, 0x1e67d011, 0x1e711a10,    # fcvt d16,s1; fmov d17,#30; ratio / 30
              0xfd400e11, 0x1e712a10, 0xfd000e10):   # add the consumed seconds to +0x18
        emit(w)
    emit(B(here(), compare))
    ctx.put(0x151d484, [B(0x151d484, start)], 'VFR::calc: the latched frame duration in 1/30 s ticks')

    # Each site has a caller-saved x16 available (the call sites and surrounding
    # instructions were checked on the registered build). CBZ preserves NZCV.
    def with_ratio(site, original_word, instructions, why):
        words(site, original_word)
        start = here(); emit(original_word); emit(ADRP(16, here(), state)); emit(0xb9430e10)   # w16 = latched float bits
        if_zero(16, here() + (len(instructions) + 1) * 4)
        for w in instructions: emit(w)
        emit(B(here(), site + 4))
        ctx.put(site, [B(site, start)], why)

    # At interval 1 the game alternately updates and skips each active time
    # multiplier according to its counter (+0xc). A variable host interval needs
    # a per-multiplier fraction of a 30 Hz tick. VFR initializes seven 16-byte
    # entries. Their counters start at zero and are reset on each target change.
    # Keep seven separate Q24 remainders (+1 so zero means inactive) on our page
    # and leave the full native counter and its common increment in the game.
    # At one console frame or longer the native path already scales by elapsed s8.
    words(0x127e740, 0x52800041, 0x528000e2, 0xf9400100, 0xaa1703e3, 0x940a7ae0)
    words(0x151d4a4, 0xf9404269, 0x6b14011f, 0x1a9f8288, 0xbd403e60, 0x8b285120, 0x94000018)
    words(0x151dd58, 0xb9000d5f); words(0x151d9b0, 0xb9000d9f); words(0x151dac8, 0xb9000d1f)
    words(0x151d568, 0xd0004ba8, 0xf9444900)                 # same singleton that the interval getter uses
    words(0x151d570, 0x97c196ea, 0x7100041f, 0x54000241, 0xb9400e68, 0x370001a8)
    words(0x151d5b4, 0x11000508, 0xb9000e68)
    original = here(); emit(0x7100041f); emit(B(here(), 0x151d578))     # cmp w0,#1
    clear = here(); emit(0xb900015f); emit(B(here(), original))         # str wzr,[x10]
    slow = here(); emit(B(here(), 0x151d5c0))
    start = here(); emit(ADRP(9, here(), 0x1e93890)); emit(LDRX(9, 9, 0x890 // 8)); if_zero(9, original, wide=True)
    emit(LDRX(9, 9, 0x80 // 8)); emit(0xcb090269)                       # byte offset of this entry = x19 - array
    emit(0xf101c13f); emit(BEQ(here(), original) | 2)                    # cmp x9,#7*16; b.hs original
    emit(0xf2400d3f); emit(BEQ(here(), original) | 1)                    # only whole entries
    emit(ADRP(16, here(), state)); emit(ADDI(10, 16, 0x320)); emit(0x8b49094a)   # x10 = private phase at index*4
    emit(0xb9430e10); if_zero(16, clear)
    for w in (0x1e270210, 0x1e2e1011, 0x1e312200): emit(w)            # fcmp ratio,1.0
    emit(BEQ(here(), slow) | 2)
    for w in (0xb9400e68, 0x1e19a211, 0xb9400149,                      # native counter; ratio in Q24; private phase
              0x34000088, 0x34000069, 0x51000529, 0x14000004,          # re-seed on native reset or no phase, else decode
              0x7200011f, 0x52a01009, 0x1a9f0129,                     # even starts half a tick ahead, odd at zero
              0x0b090231, 0x12005e29, 0x11000529, 0xb9000149,          # add duration, encode and store the remainder
              0x37c00051): emit(w)                                    # bit 24 set: one native step is due
    emit(B(here(), 0x151d5b4)); emit(B(here(), 0x151d584))    # skip / apply a native 30 Hz update
    ctx.put(0x151d574, [B(0x151d574, start)], 'VFR time multipliers: advance each active ramp at its native 30 Hz')

    # Both original readers compute max(interval,1) * 0.5. Use the same fractional
    # time as the VFR, before the fade's 0.2 multiplier and the UI layout store.
    words(0x125f114, 0x97cc9001, 0x1e230000, 0x1e2c1001, 0xd0002208, 0xbd42d662, 0x1e210800, 0xbd417101, 0x1e210801)
    words(0x1280ed8, 0x1e2c1001, 0x2a1f03e0, 0xf9400268, 0x1e210800, 0xbd0b2100)
    for site, why in ((0x125f128, 'screen fade'), (0x1280ee4, 'layout animation')):
        with_ratio(site, 0x1e210800, (0x1e270200,), why + ': take the VFR frame duration')   # fmov s0,w16

    # The sound timer floors a scaled delta at half a console frame during slow
    # motion. Its minimum per update must scale with the frame too. s0 (delta)
    # and the original compare/select are intact. s2 is dead through the next BL.
    words(0x1551000, 0x97c12de2, 0x1e2c1001, 0x1e212000, 0x1e204c28, 0x97e6e0f8)
    with_ratio(0x1551004, 0x1e2c1001, (0x1e270202, 0x1e220821),   # fmov s2,w16; fmul s1,s1,s2
               'sound frame: floor the scaled delta at half of this frame in console ticks')

    # Use the original elapsed-time argument for simulation. Only the subdivision
    # count needs its tested 60 fps minimum (three), to keep ragdolls stable.
    # The ratio is separately stored in the physics system at +0x6c: change only
    # the intermediate round(6 * ratio) at the solver, not the engine's saved ratio.
    words(0x156f920, 0x1e231002, 0x1e3c1004, 0xf9401a68, 0x1e2c1009, 0x1e220822, 0xf9400108, 0x1e202048)
    with_ratio(0x156f930, 0x1e220822, (0x1e211010, 0x1e304842),   # fmov s16,#3.0; fmax s2,s2,s16
               'Havok solver: keep three substeps at high frame rates and preserve the true frame duration')

    # Arrow fall adds a console-frame acceleration to the direction each update.
    # s3 is dead after the preceding add. The body still receives metres/second.
    words(0x5ee730, 0x1e232828, 0xbd410a81, 0x1e212849)
    with_ratio(0x5ee734, 0xbd410a81, (0x1e270203, 0x1e230821),   # fmov s3,w16; fmul s1,s1,s3
               'falling arrows: scale the vertical acceleration by the console frames elapsed')

    # Quaternion calculation adapted from Enzo Ferronha's b87be2a6. The MIT notice is listed in dm/third_party/README.md.
    # A keyframed body turns by 2*acos(abs(w)). Below a milliradian a unit
    # quaternion's w rounds to 1.0f, and the floor of Vah Medoh stops turning until
    # the omitted movement accumulates. Use the vector part as well as w at this
    # call site. The normal entry and the game's atan2f both obey its existing ABI.
    site = 0x12d57fc
    words(site - 4, 0x3c9983a0, 0x97b76bb6, 0x3cd883a6, 0x1e2008c0)
    words(0xb06d4, 0x3dc00000); words(0xb06f8, 0x9453bdf6)
    words(0x159ff10, 0xb0003ed0, 0xf9402a11)
    fallback = here(); emit(B(here(), 0xb06d4))
    start = here(); emit(ADRP(16, here(), state)); emit(0xb9430e10); if_zero(16, fallback)
    for w in (0x3dc00000, 0x6e20dc01, 0x7e30d822, 0x5e140423, 0x1e232842,   # |xyz|²
              0x5e1c0401, 0x1e20c021, 0x1e21c040, 0xa9bf7bfd, 0x910003fd):             # |w|; |xyz|; save LR
        emit(w)
    emit(BL(here(), 0x159ff10))   # atan2f(|xyz|,|w|)
    for w in (0xa8c17bfd, 0x1e202800, 0xd65f03c0): emit(w)   # restore LR; return twice the angle
    ctx.put(site, [BL(site, start)], 'keyframed-body rotation: use the vector part to retain small angles between frames')
    ctx.capabilities.add('FRAME_STEP_VARIABLE')


def frame_step(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    fractional_clock(ctx)
    # Held buttons: sead::ControllerBase::updateDerivativeParams_ (main+0xeb0ef0) adds s8 to each held button's count, a constant 1.0 (main+0xeb0f78..88), and raises the repeat bit
    # when fmod(count - delay, pulse) < s8: delays and pulses are counted in frames, so at 60 fps menus repeated twice as fast as at 30 (MacNativeGames 866beb9). s8 is now the VFR's
    # ratio (+0x3c: interval / base interval 2), 0.5 at a one-vsync step, 1.0 at two as shipped; the constant stays when there is no VFR yet or the ratio is not positive.
    # x8 is loaded again after the site, s0 before its first read
    fs_site(0xeb0f80, '08f144f9'); fs_site(0xeb0f88, '080140bd')
    start = here(); emit(0xbd400108)   # ldr s8,[x8]            the constant 1.0
    emit(ADRP(8, here(), 0x1e93890)); emit(LDRX(8, 8, 0x890 // 8))   # the VFR
    for w in (0xb40000a8,   # cbz x8,back (+5)
              0xbd403d00,   # ldr s0,[x8,#0x3c]      its ratio
              0x1e202008,   # fcmp s0,#0.0
              0x5400004d,   # b.le back (+2)
              0x1e204008):  # fmov s8,s0
        emit(w)
    emit(B(here(), 0xeb0f8c))   # back
    fs_put(0xeb0f88, [B(0xeb0f88, start)], 'held-button counts step by the VFR ratio (menu repeat in game time at any frame step)')
    # Render scale (state +0x10, float written by the loader: DM_RENDER_SCALE, 1.0 by default; independent of the frame step). The dynamic-resolution method (main+0x12666e4) keeps a
    # scale in 0.8–1.0 rounded to 0.05 steps (+0x1218, main+0x1266818), or the game's forced 0.75 / 0.5 (+0x284 & 0x1800), in s8; from main+0x1266880 it applies s8: each view's
    # scale (+0x28a0 / +0x28a4 = s8 × base width (+0x1214: 1600 docked, 1280 handheld) / output width), from which the scene buffers are sized each frame (main+0x106340c), the
    # shader ratio uking_dynamic_resolution_ratio and the other readers (main+0xc3c3f4, an LOD check at main+0x14126b4). Setting s8 there keeps them all consistent (a multiply in the
    # size function, TOTK's way, would leave the ratio and those readers at the old scale). The apply block runs only when the dynamic path has just recomputed the scale (+0x280 bit 4,
    # set at main+0x1266830) or in a forced mode, else main+0x126686c skips it; with a factor it is taken every frame, as in the dynamic mode, so the factor holds with dynamic
    # resolution off too. Factors above 1.0 are refused by the loader: the per-frame texture pool's size is unknown. x8, s0, s1 and the flags are dead at both sites
    fs_site(0x1266880, '88ae40f9'); fs_site(0x126686c, struct.pack('<I', B(0x126686c, 0x1266950)).hex())
    apply = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xbd401100,   # ldr s0,[x8,#0x10]      render scale
              0x1e202008,   # fcmp s0,#0.0
              0x540000ad,   # b.le orig (+5)         not set
              0x1e2e1001,   # fmov s1,#1.0
              0x1e212000,   # fcmp s0,s1
              0x54000040,   # b.eq orig (+2)         1.0: the game's own scale
              0x1e204008,   # fmov s8,s0             the host's scale
              0xf940ae88):  # orig: ldr x8,[x20,#0x158]
        emit(w)
    emit(B(here(), 0x1266884))
    fs_put(0x1266880, [B(0x1266880, apply)], '3D view scale = the host render scale (1.0 = the game\'s dynamic resolution)'); ctx.render_scale = 1
    start = here(); emit(ADRP(8, here(), FS_STATE_OFF))
    for w in (0xb9401108,   # ldr w8,[x8,#0x10]      render scale (float bits)
              0x34000088,   # cbz w8,skip (+4)       not set
              0x52091908,   # eor w8,w8,#0x3f800000
              0x34000048):  # cbz w8,skip (+2)       1.0
        emit(w)
    emit(B(here(), 0x1266880)); emit(B(here(), 0x1266950))   # apply the host's scale; skip: the original branch
    fs_put(0x126686c, [B(0x126686c, start)], 'scale apply block taken every frame when the host render scale is not 1.0')

FRAME_STEP = {'cd57b23fa4bbad65803d9788c01821ee': frame_step}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md): what, its binding now, the loosest it could have (goal),
# purpose, why; blocked or kept: why the gap stays open (cannot close yet, or left open on purpose); checked: what was checked on game files (else a judgement)
BINDING = [
    {'what': 'interval controller: the lower bound and the GPU-time path', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': "sead::GameFrameworkNx's interval controller in this build; Tears of the Kingdom shares sead but not this code"},
    {'what': '60 fps frame step and render scale (ksys::VFR)', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': "the game's own frame code; the frame-step state page is general",
     'blocked': 'frame-step stubs have no function-matched form yet'},
]
