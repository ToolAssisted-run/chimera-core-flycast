# Flycast as a Chimera core: plan and log

## What this is

A Dreamcast, NAOMI, NAOMI 2 and Atomiswave core for Chimera, built from
upstream `flyinghead/flycast` in miniBox's sandbox.

It is the first core here with **no precedent to copy**. Every core so far was
either a port of something BizHawk already ran, or something the author had
already built by hand; both meant the hard questions - what the machine is,
which sources it needs, how it renders headless, what makes it deterministic -
were answered before the porting started. None of them are answered here.

## The five questions, answered before writing code

**1. How does it draw a frame without a GPU?** This is the crux, and the answer
is unlike every other core in the bundle.

Flycast renders through OpenGL, Vulkan or DirectX. There is no software
rasteriser: the old `softrend` was deleted upstream in Feb 2020
(`99f04ec75 nuke softrend`), and the copy the libretro fork still carries is,
by its own header comment, "a rather weird very basic pvr softrend... does
depth and color, but no alpha, texture, or pixel processing". It is not wired
into any build, needs OpenMP and SSE intrinsics, and would not draw a playable
picture if it were. A sandbox has no GPU, and a software OpenGL that can run
Flycast's shaders means llvmpipe, which a waterbox guest cannot host.

So a PVR2 rasteriser has to come from somewhere. It exists:
**skmp's `refsw`**, the *reference* software renderer written for libswirl -
tiles, depth, textures, alpha, the pixel pipeline - about 80KB of C++ across
nine files, still maintained in `skmp/minicast`, and **BSD-3-Clause**
("Copyright 2003-2020 (c) the Reicast Team"), which is redistributable and
compatible with Flycast's GPL-2.0. Flycast IS a reicast descendant, so refsw
was written against ancestors of the same TA structures, but they have diverged
for five years and the port is real work, not a copy.

That makes the renderer a milestone of its own, and it is deliberately NOT
first: everything else about the machine can be brought up and gated against a
`norend` build before a single pixel is drawn.

**2. Can it build headless at all?** Almost. Upstream's own CMake has
`-DLIBRETRO=ON` with `USE_OPENGL=OFF USE_VULKAN=OFF USE_DX9=OFF USE_DX11=OFF
USE_OPENMP=OFF USE_ALSA=OFF`, which configures cleanly and describes 478
translation units - a smaller surface than PPSSPP's 675. Networking (picotcp,
miniupnpc), libzip and tinygettext are in that set and are candidates for the
curated list to drop.

Building it that way was tried, and it fails in exactly two ways, both
informative:

- three files (`core/network/dcnet.cpp`, `picoppp.cpp`,
  `core/input/dreampotato.cpp`) want `asio.hpp`. They are networking and a
  network gamepad; the curated list drops them.
- `core/hw/pvr/Renderer_if.cpp:447` does not compile: with every renderer
  disabled its factory `switch` has an EMPTY body. Upstream has no supported
  rendererless configuration, which is worth knowing before depending on one -
  so patch 0001 is the one that makes a software renderer a legal choice, and
  M1 uses it to select a stub.

**3. Does it need a real address space?** No. `addrspace::virtmemEnabled()` is
`ram_base != nullptr`, and Flycast falls back to software address translation
when the host cannot reserve the SH4's address space. That is the same escape
PPSSPP needed (`MASKED_PSP_MEMORY`, `NO_MMAP`) and the sandbox requires it.

**4. Threads?** The emulation loop itself is single-threaded
(`Emulator::runInternal` drives `getSh4Executor()->Run()`), and everything
threaded is optional: threaded rendering (a libretro option), the network
stack, the game scanner, audio. All are excluded or disabled.

**5. Does it need a BIOS?** Not to start: `core/reios` is an HLE BIOS. A real
`dc_boot.bin`/`dc_flash.bin` is better for accuracy and travels through
Chimera's firmware channel once the machine runs.

## What is uncertain, and will decide the schedule

- **Determinism.** Untested. A Dreamcast has a battery-backed clock, the AICA
  ARM runs alongside the SH4, and the GD-ROM has timing the game can observe.
  Stella taught the lesson that matters here: the native reference is where
  clock- and thread-dependence shows up, so the equivalence gate comes early,
  not late.
- **The SH4 dynarec.** Not needed at first - Flycast has an interpreter, which
  is what the gate should compare - but PPSSPP proved a JIT CAN live in the
  sandbox, so `rec-x64` is a later question rather than a closed one.
- **Savestates.** Flycast has `serialize.cpp`; whether its state is complete
  enough for per-frame round-tripping is what the gate will say.
- **refsw's fidelity.** It is a reference renderer: correct-ish and slow. How
  slow, and how much of the PVR2 it actually covers, is unknown until it runs.

## Milestones

- **M1 DONE** (2026-08-27): the machine runs headless, in the sandbox, and is
  identical to the native reference. `waterbox/run-gate.sh`: 7/7 - equivalence
  over 60 and 300 frames, proof the SH4 actually executed (a half-length run
  must differ), lossless per-frame savestate round-trips, and two native runs
  agreeing with each other.
  - 115 curated sources + 60 vendored, from `waterbox/sources.sh`.
  - It runs THIS repository's own program: `tests/make-testprog.py` hand-
    assembles eight SH4 instructions into an ELF, which the HLE bios boots at
    0x8C010000 with no bios, no disc and no SH4 toolchain. In 300 frames the
    machine executes about 564 million instructions.
- **M2 DONE** (2026-08-27): input reaches the machine, and three memory
  domains are exposed. `waterbox/run-gate.sh`: 13/13.
  - `tests/sh4asm.py` is a small SH4 assembler, because the second test program
    does something a list of hex opcodes cannot document: `padread.elf` builds
    a maple command frame, points the DMA at it, starts it, spins for the
    answer, and sums the controller's condition word into RAM - a real maple
    transaction, roughly 200 of them per frame.
  - That is what makes the input leg a proof rather than an assumption: with a
    different input schedule the machine MUST end up in a different state, and
    it does, identically native and sandboxed.
  - Lag detection through patches/0002: the pad reader reports 0 lag frames,
    the counter (which never asks) reports every frame.
  - Domains: System RAM (16MB), VRAM (16MB), Sound RAM (8MB).
- **M3 DONE** (2026-08-27): the Dreamcast draws. `waterbox/run-gate.sh`: 18/18,
  including a rendered triangle that is checked by SHAPE (a red span of
  100..499 at its base, narrowing below) rather than only by hash - because a
  renderer that draws nothing passes an equivalence test perfectly.
  - `waterbox/refsw/` is skmp's reference rasteriser, vendored BSD-3 and
    otherwise unmodified: the ISP's depth and stencil, the TSP's texturing and
    shading, the tile buffers.
  - What had to change is WHERE TRIANGLES COME FROM. refsw reads the CORE
    structures out of video memory, because that is what the hardware reads and
    libswirl fed it with a low-level TA. Flycast's TA is high level: it parses
    the TA FIFO into its own vertex lists and never writes CORE parameter
    blocks to VRAM. So refsw's VRAM walker is unused, `waterbox/refsw-renderer.cpp`
    walks Flycast's parsed lists instead, and ONE hook in refsw
    (`chimera_fpu_entry`, weakly declared) answers its "decode this tag from
    memory" with the triangle the host already has.
  - The two projects agree on the structures that matter - refsw's Vertex and
    Flycast's are the same fields in the same order, both descended from
    reicast - so a triangle crosses the seam without conversion. Their headers
    still cannot meet, since each defines all of them; `waterbox/refsw/bridge.h`
    is that seam, with the layouts static_asserted on both sides.
  - `tests/roms/triangle.elf` submits a polygon the way a game does: parameters
    staged in a store queue and flushed to the TA's FIFO with `pref`, then
    STARTRENDER. It also sets up the BACKGROUND PLANE (parameters in video
    memory, which is where the PVR reads them from) and the video clock, so the
    gate checks a 640x480 picture of a red triangle of exactly 60000 pixels on
    blue - every number one the program asked for.
  - WHAT triangle.elf DOES NOT STAND IN FOR (chimera docs/gates.md, mode E).
    It submits one untextured, flat-shaded polygon and nothing else, so the
    renderer legs that use it - `render:drew`, `render:shape` and
    `picture:onlyThePicture` - never put a texture in the cache, never hold a
    cache section over a render target, and never run a second render pass.
    The state-load crash of chimera issue #110 is precisely that condition:
    no amount of running these legs could have found it. Until a program here
    draws a texture (Textures, under What remains), the renderer's claim in
    this gate is "it rasterises a flat polygon correctly, at the sizes asked
    for, identically in both flavors", and no more than that.
- **M4 DONE** (2026-08-27): discs, memory cards and firmware.
  `waterbox/run-gate.sh`: 21/21.
  - `tests/make-testdisc.py` builds a GD-ROM from scratch - three tracks, an
    ISO9660 filesystem at LBA 45000, an IP.BIN bootstrap naming 1ST_READ.BIN -
    so the gate boots the way a game does (disc reader, drive, HLE bios
    locating the bootfile) without anyone's copyrighted disc.
  - The VMU's 128KB of flash leaves through the save-data channel, formatted:
    two cards, in the two slots of the controller in port A.
  - Firmware: the core looks for `dc_boot.bin` where the frontend mounts it and
    falls back to the HLE bios when a project has none. UNTESTED in the
    positive direction - a real bios is copyrighted and this repository has
    none - so what is proven is that its absence is handled.
- **M5 DONE** (2026-08-27): the package runs inside Chimera.
  `waterbox/tests/run-frontend.sh`: 3/3 - the frontend's machine reaches the
  same System RAM as the native reference over 300 frames, the region setting
  changes the machine's flash, and the package's bindings (9 buttons and 4
  analog) become the frontend's defaults.
  - `waterbox.config` declares the machine: one Dreamcast controller with its
    stick and two ANALOG triggers, four settings that shape the machine (bios,
    clock, region, language, broadcast), and a fourth memory domain - the flash,
    which is where a Dreamcast keeps what KIND of machine it is.
  - Firmware is conditioned on the `bios` setting rather than declared
    optional, because this frontend has no such thing as optional firmware:
    every declared entry that applies is required, and variants are separate
    entries selected by a setting. "hle" and "real" are different machines and
    do not share movies.
- **M6 DONE** (2026-09-19): NAOMI, NAOMI 2 and Atomiswave, as three more
  machines in the package (issue chimera#70). What stood in the way was
  content and a container, and both were answered:
  - **Rom sets are zips**, and the zip reader is this repository's own
    (`waterbox/zipfile.cpp`, 300 lines over the zlib already compiled in for
    CHDs): the central directory, a member by name or by CRC, stored and
    deflated, zip64. It replaces the stub that answered "not an archive" and
    brings back none of libzip or the 7z sdk. `tests/zip/` proves it on zips
    the test writes itself, including a hand-written zip64 directory, and
    that is the gate's first leg. A 7z is refused by name (rezip it).
  - **The machine is the project's.** A `machine` setting selects Dreamcast,
    NAOMI, NAOMI 2 or Atomiswave (`machineSetting`, the way gpgx and ares do
    it); each arcade machine has the JVS panel as its controller, a `romset`
    slot (the MAME zip, a clone's parent beside it, the .chd of a GD-ROM game,
    or a decrypted .dat/.bin/.lst of the nullDC era) and its bios set on the
    firmware page (`naomi.zip`, `naomi2.zip`, `awbios.zip`; the four cabinets
    with a bios of their own - HOD2, the two F355s, Airline Pilots - through
    the `naomiBios` setting). A set for another board is refused with a
    message naming both boards. A decrypted dump says which board it is for
    in its own boot header, and patch 0016 reads that where upstream assumed
    NAOMI.
  - **The board's memory is the host's.** Upstream reads the JVS EEPROM and
    the bios NVRAM from files beside the rom at power-on and writes them on
    every change; the native reference read its own previous run's `.eeprom`
    and disagreed with the sandbox. Now nothing is written, the savestate
    carries them, and they leave through the save-data channel as
    `<set>.eeprom` / `<set>.nvmem` - the names upstream reads - so a project
    that mounts them back (the `boardmemory` slot) seeds a board somebody set
    up in the test menu.
  - **Off the record, on this machine**: Street Fighter Zero 3 Upper (a
    decrypted .dat, NAOMI, naomi.zip) boots through the NAOMI bios, forces
    its own region (Japan; the USA bios refused it with "THIS GAME IS NOT
    ACCEPTABLE BY MAIN BOARD" until patch 0016 reloaded the bios for a
    dump too), reaches its attract mode at frame ~3600, and the Test button
    opens the system menu. Native == sandbox over 1800 frames, a savestate
    round-trip every frame is lossless, and the frontend's session has the
    same RAM as the native reference. `run-gate.sh` and `run-frontend.sh`
    run these legs when `FLYCAST_ARCADE_ROMS` names a folder with naomi.zip
    and a game, and SKIP them otherwise - which is what CI does, because a
    NAOMI has no HLE bios and a synthetic cartridge is not a game to
    Flycast's table. What the gate cannot prove without content is
    recorded here instead, as the ares README does for its machines.
  - **NAOMI 2, same day** (Virtua Fighter 4, `vf4cart.zip`, naomi2.zip):
    sound and a black screen, and two things behind it. One: the netplay
    "output" stub was a one-byte bool where upstream expects a 32-byte
    object, and every NAOMI reset wrote that object over its neighbour in
    BSS - `ggpo::inRollback` - so the Elan parsed every command as a
    rollback replay and added no vertex (the decrypted VF4 Evolution .bin
    was the same black quad for the same reason, not its format). Two:
    skmp's rasteriser takes screen-space vertices and the Elan's arrive in
    model space with the matrices beside them; `TransformNaomi2` in the
    software renderer now does what the GPU vertex shader does - projection
    times modelview, x/w, y/w, 1/w - and clips each triangle at the near
    plane in clip space, because a rasteriser fed pixels cannot (the first
    try without it drew a blue sheet across the arena). Per-vertex lighting
    is not done yet; the game's base colours are what is drawn, and VF4
    looks right without it. `vf4cart.zip` is a cartridge set, one zip, and
    passes the same six legs as SFZ3 (`FLYCAST_NAOMI2_ROMS`).
  - **Not proven yet**: an Atomiswave game (`FLYCAST_AW_ROMS`), a GD-ROM set
    with its .chd, a clone with its parent, a vertical game's rotation, a
    light gun, NAOMI 2 lighting against a GPU picture. Each is a rom set
    away, and the gate legs take whatever set the folder holds.

## Sharp edges hit

- **Every decoder must agree where blue is, and one did not** (2026-09-19,
  chimera#90). The frontend is handed the framebuffer's bytes as they are -
  blue, green, red, alpha - and refsw's direct decoders all put blue in the
  low byte (`ARGB1555_32` shifts its blue bits to 3 and its red to 19). Its
  `packRGB`, which nothing but the YUV path uses, put RED there instead, so a
  YUV texture came out with red and blue exchanged: a yellow sky turned blue.
  YUV is what a Dreamcast's video decoder writes, so only cutscenes showed it
  and no ordinary geometry did - which is why every gate so far was green.
  `tests/refsw/test-texfmt.cpp` now decodes one known colour through every
  format and checks which byte each channel lands in; it needs no machine and
  runs as the gate's second leg. TRAP while writing it: these decoders are
  MACROS whose argument is not parenthesised, so `ARGB4444_32(0xF000 | (15 << 8))`
  shifts the wrong half of the expression and reads an opaque texel as
  transparent. Put the word in a variable first.
- **A paletted texture was already right, and "fixing" it broke it**
  (2026-09-19 broken, 2026-09-20 undone; chimera#105). The reasoning that
  went in alongside the YUV fix was: refsw returns `PALETTE_RAM[idx]` - the
  palette REGISTER - as the texel, and in three of the four palette formats
  that register holds a 16-bit 1555/565/4444 word, not a colour; so the
  driver unpacked the palette into `chimera_refsw_palette` each frame and
  `refsw-host.h` pointed refsw at that. It was written when no disc here used
  a paletted texture, so it shipped as "fixed by construction". It was wrong.
  The word refsw hands back never goes to the screen as it stands:
  `TextureFetch` passes it through `ExpandToARGB8888` with `GetExpandFormat`,
  which for a paletted texture returns `PAL_RAM_CTRL & 3` - the expansion is
  already there, once, in the right place. Unpacking on the way in expanded
  it TWICE, and the second pass read the first pass's high bytes as
  channels. Street Fighter Zero 3 (Tentou Taikenban, a 4-bit paletted sprite
  game: `pal4` up to 12 polygons a frame, 985 of 1024 palette entries set,
  `PAL_RAM_CTRL` 0) drew Dan's white gi as magenta and blue. With the
  indirection removed the picture is byte-identical to the one before the
  "fix" ever landed.
  THE LESSON, and why the entry is kept rather than deleted: "fixed by
  construction" is not fixed. Two plausible readings of the same code - the
  raw word is a colour, the raw word is expanded later - cannot both be right,
  and nothing but running it decides which. `tests/refsw/test-texfmt.cpp` now
  walks the whole paletted path with no machine and no disc: it provides the
  register file, eight megabytes of VRAM and one index, calls
  `chimera_refsw_decode`, and checks the colour is the palette entry expanded
  EXACTLY once. Against the broken build seven of its checks fail.

- **A sandbox has `naomi.zip` and not `./naomi.zip`.** Flycast joins its data
  directory onto a file name with a separator between, and the data
  directory was `"./"`, so every bios lookup asked for `./naomi.zip` - which a
  real file system shrugs off and miniBox's memfs, serving exactly the names
  it was given, does not. The core gate never saw it because run-native and
  run-wbx work in a real directory. The frontend gate did. Patch 0016 lets an
  empty data directory stay empty (patch 0004's rule for `getParentPath`),
  and the core now says `""`.
- **The native reference read its own leftovers.** Two native runs of the same
  arcade game disagreed with each other and with the sandbox - the first had
  written `<set>.eeprom` beside the rom on every EEPROM write, and the second
  read it at power-on. The sandbox could not write and stayed honest. The
  board's memory is the host's now (M6), and `arcade:nvram` fails the gate if
  a run leaves such a file behind.
- **A decrypted dump is a NAOMI to upstream whatever it says.** `getGamePlatform`
  returns NAOMI for every `.bin`/`.dat`, so a NAOMI 2 dump would boot without
  its Elan; and `naomi_cart_LoadBios` skips a dump entirely when it is called
  back after the game's boot header forced a region, so a Japan-only game kept
  the USA bios it was refused by. Both in patch 0016.
- **A stub of the wrong TYPE corrupts its neighbours, and only on the machine
  that uses it.** `bool networkOutput` stood in for a `NetworkOutput` object
  for a month, and the Dreamcast never touched it. The NAOMI's reset calls
  `networkOutput.reset()`, whose `term()` writes a 4-byte socket handle (-1)
  and a 24-byte vector into a 1-byte variable; the linker had put
  `ggpo::inRollback` in the next byte, so `rollbacking()` returned 255 and
  the Elan ran its parse-only path. Found by printing `Active` inside
  `executeCommand` after the histogram showed 37,000 plain-TA commands and
  not one `ta_add_ta_data` call; `nm -n` on the binary put the two symbols
  side by side. A stub must be the type upstream declares.
- **The frontend's slot for a plain rom is the first REQUIRED one**, whatever
  the machine: a `.dat` opened without a project went into the Dreamcast's
  `disc` slot and the firmware conditions written over `romset` read false,
  so naomi.zip was never asked for. Chimera now picks among the slots the
  machine exposes.

- **Two windows onto video memory, and only one of them is the PVR's.** The
  32-bit window (0xA5xxxxxx from the SH4) is what everything the PVR reads for
  ITSELF is addressed in - the region array, the object pointer blocks, the
  background parameters - and the emulator maps it into video memory the same
  way on both sides (`pvr_map32`). The linear-looking 0xA4 window puts data
  where the PVR does not look, and the picture simply does not appear.
- **Flycast's TA writes no object lists.** A render is found by following the
  region array to an object pointer block and reading the parameter address
  from its first word; real hardware's TA writes that word while it builds the
  lists, and a high-level TA builds no lists at all - so nothing writes it and
  the render is never identified. The gate's own program writes it, because on
  hardware it would be there.
- **ISP_BACKGND_D is at 0x88 and ISP_BACKGND_T at 0x8C.** Swapping them costs
  an afternoon: the background reads its parameters from a strip_base computed
  out of a depth value, finds zeros, and draws black - which looks exactly like
  "the background is not implemented yet".

- **A frontend mounts ONE file, under a name of its choosing.** Flycast decides
  what a file is from its extension, and the plain-rom path hands the core its
  content as `disc` with no extension at all - so nothing matched and every
  disc was "an unknown format". patches/0007 makes an UNKNOWN extension mean
  "look at the file" (every driver validates its own content anyway) and lets a
  driver decline while sniffing rather than ending the load. A named file still
  fails loudly: a corrupt .chd is a corrupt .chd.
  It also means a multi-track `.gdi` is a project with a directory behind it,
  not something the command line can express - so the frontend gate boots the
  single-file ELF and the core gate keeps the GD-ROM.
- **A patch that touches two files is a patch that can vanish.** `git apply
  --check` refuses a patch whose hunks are already applied, and refuses the
  WHOLE patch - so reverting one file by hand silently dropped the console-id
  pin from a two-file patch, and only the equivalence gate noticed. Patches
  were one file each for a while after that; now apply-patches.sh judges the
  series as a whole - all applied, none applied, or it stops and says how to
  reset - which closes the hole for a patch of any size.
- **A frame that ends when the GAME says so.** Upstream stops the SH4 in
  `present()` - the moment the renderer puts a picture up - because a desktop
  wants the picture as soon as there is one. A frame-stepped core needs the
  opposite: frames of equal length, because the frontend shows them at a fixed
  rate and plays their sound at a fixed rate. Presenting is the game's
  business. Street Fighter Zero 3 produced 737 sample pairs on some frames,
  1474 on others and 2212 on the rest, all in one fight, and the machine was
  heard to change pitch and speed as the game got busier; a program that never
  renders at all (the gate's own `counter.elf`) ran three video frames to the
  frontend's one, for its entire life. Nothing NOTICED, because the run was
  self-consistent: it matched the native reference exactly, savestates
  round-tripped, and turbo agreed with normal execution. Only audio, once
  there was any, made it audible.
  patches/0011 moves the boundary to `rend_vblank`, the video hardware's own
  tick, which happens once per displayed field whether the game drew anything
  or not. `<name>:audioSteady` in the gate holds it there: within one run every
  frame must carry the same number of sample pairs, give or take the one that
  44100 not dividing evenly into a field costs.
- **Two fields that look alike and are not.** `mapleInputState` carries the
  sticks in `fullAxes` and the triggers in `halfAxes`, side by side, and they
  do NOT take the same range: `maple_cfg.cpp` converts `fullAxes` with
  `GetBtFromSgn` but shifts `halfAxes` down by 8 itself, so the field wants the
  whole 16-bit range. This core handed it a value already reduced to 0..255,
  which the shift then turned into 0 - every trigger this machine ever read was
  released, fully pressed included. Unreal Tournament fires with one and could
  not (github #10). Two adjacent lines, one right and one wrong, and the wrong
  one is the one that reads like it is being careful.
- **A port assigned after the machine was built.** The four ports looked like
  the region setting - read it, write `config::MapleMainDevices[port]` - and
  are not: `emu.loadGame()` calls `mcfg_CreateDevices()` itself, so a port set
  afterwards is a value nothing will read again. Four ports were set to
  `gamepad`, the 240p Test Suite was asked what was connected, and it answered
  one controller and three empty sockets. `config::setTransient("input",
  "device<N>", ...)` is the mechanism, the same one the region uses, and for a
  harder reason. The defaults are worth knowing too: `device1.1` AND `device1.2`
  both default to a VMU, which is why a one-player machine always exported
  vmu_A1 and vmu_A2 - two cards per player is the emulator's habit, not the
  machine's.
- **Settings that arrive too late.** `loadGame()` RESETS every Flycast option
  and reloads them immediately before building the machine's flash, so a value
  assigned beforehand is thrown away and one assigned afterwards is too late
  for the region and language that live in that flash. `config::setTransient`
  is the mechanism for a front end with no config file - and the section is
  "config" with the key "Dreamcast.Region", not the section "Dreamcast", which
  the dotted name suggests.

- **The machine took its identity from the host.** Two of them, both caught by
  the gate as a handful of RAM bytes differing while the program's own counter
  matched exactly:
  - the real-time clock. A Dreamcast writes the time into RAM at boot and the
    bios and games read it, so a machine seeded from the wall clock is a
    different machine every run. patches/0005 lets the project pin it.
  - the CONSOLE ID, six bytes in flash that some games read. Upstream fills
    them with the C library's `rand()`, seeded from that same clock - and glibc
    and musl do not agree on `rand()`, so the same seed gave one console
    outside the sandbox and another inside it. The core derives those bytes
    itself now, with arithmetic it owns, so both flavors reach the same
    machine.
- **A path that every desktop shrugs off.** `getParentPath` returns `"./"` for a
  bare filename and `getSubPath` glued a separator onto it, so a `.gdi` in the
  working directory asked for `.//track01.bin`. A real file system normalises
  that away; a sandbox serving exactly the files it was given does not.

- **A region array that says "no object lists".** Flycast finds the display
  list a render belongs to by reading the OPB pointer out of the region array
  in VRAM and looking up the TA context stored under that address. A test
  program whose region array marks every list empty submits geometry the TA
  happily accepts, triggers a render, and gets nothing at all - no context, no
  Process, no picture.
- **Nobody starts the renderer.** `rend_init_renderer()` is called by whoever
  owns the graphics context - the window, the D3D device, the GL surface. With
  no window, nothing calls it, the renderer pointer stays null, and the first
  render segfaults inside Flycast. A software renderer needs no device, so the
  core starts it itself.
- **The input global that does nothing.** `kcode[4]` in gamepad_device.h looks
  like where a frontend writes button state. It is not: it belongs to the
  desktop input layer, which reads real joysticks and then fills
  `mapleInputState[]`, and that is what the controller actually reads. Writing
  the wrong one links, runs, and leaves the machine byte-identical whether
  buttons are held or not - which is exactly what the gate's input leg exists
  to catch.
- **A second thread stepping the same SH4.** `config::ThreadedRendering`
  decides, despite its name, whether `Emulator::start()` launches an emulation
  THREAD - and settings assigned before `init()`/`loadGame()` are overwritten
  by both. The symptom was an instruction trace that interleaved two executions
  of the same three-instruction loop, with registers from the wrong one. The
  settings are now pinned immediately before `start()`.
- **A Dreamcast is big.** 16MB of RAM, 16MB of VRAM, 8MB for the AICA, 32MB for
  the Elan: about 72MB of machine before Flycast allocates anything of its own,
  and with no virtual memory those are ordinary allocations in the guest heap.
  Sized like an 8-bit core, an allocation failed quietly and the machine wrote
  through a null base; the sandbox caught it ("OUTSIDE every registered block")
  rather than letting it corrupt anything.
- **No virtual memory.** Upstream reserves 512MB with shm and mmap so the host
  MMU can do SH4 translation. `waterbox/stubs/vmem-stub.cpp` refuses, and
  Flycast's supported fallback (software translation, plain allocations) is
  what the sandbox runs.
- **`access()` is not a syscall here.** The guest has mounted files and no
  kernel, so the call stopped the machine outright. It is answered in terms of
  what the sandbox has: a file that opens is readable, one that does not is
  absent, and nothing is writable.
- **Thread-local storage.** stb_image keeps its error string in `thread_local`,
  and the sandbox refuses any core with TLS. `STBI_NO_THREAD_LOCALS` and one
  three-line shim for the flag setter it drops.
- **The test program needed to mask interrupts.** The HLE bios boots an ELF
  with interrupts enabled and no handlers installed, so the first vblank
  vectored through VBR into empty RAM and died on an illegal instruction.
  Real homebrew installs handlers; this program refuses the interrupts.
- **zlib's CMake renames a tracked header.** Running Flycast's own CMake in the
  same checkout moves `zconf.h` to `zconf.h.included`, and every later build
  fails to find it. Restore it with git if a stray configure has been run.

## What remains

- **The arcade boards against more games** (M6): an Atomiswave set, a
  GD-ROM set with its disc, a clone beside its parent, a vertical game, a
  gun game; NAOMI 2 per-vertex lighting in the software renderer (the
  shader's computeColors, not yet done on the CPU) held against a GPU
  picture. The System SP (card readers) is out by
  decision. The JVS panel is declared whole; a per-game panel (Flycast
  knows each game's button names) would be a nicer movie header but a
  different wire per game, which is not what a declaration is.
- **Textures.** refsw decodes them (TexUtils.cpp is vendored and compiled), and
  nothing in the gate draws a textured polygon yet - the test program submits
  flat-shaded geometry. A real game is the test that matters here.
- **The recompilers.** The ARM7 and the AICA's DSP interpret. The SH4 has both
  and the `cpu` setting chooses. The recompiler's own fault is fixed (patch
  0017, 2026-09-20) and two legs now run it, but it is still not the default:
  the two are different machines, so moving the default re-records every movie,
  and that is a decision rather than a fix. What would support the decision is
  a measurement nobody has made - how much faster jit actually is across a
  range of discs. On Prince of Persia it is 1.3x, not the 4x this setting's
  description used to claim.
- **Speed.** A reference rasteriser and three interpreters is the slowest
  possible arrangement, and now that a frame is one video field the cost per
  frame is finally a comparable number: Street Fighter Zero 3's attract mode
  runs at about 55 fps sandboxed and about 40 fps in the native reference on
  this machine, which is at or just under real time before a fight has even
  started. The SH4 recompiler is the obvious answer and the one that would
  have to be shown deterministic first.
- **The devices declared but barely exercised.** A port can be set to
  `arcadeStick`, `xl`, `mouse` or `lightGun`, and the gate proves the machine
  BUILDS each of them (the suite's Maple Device List names them, and only the
  controller family gets a memory card). What no test here does is play a game
  with one: the mouse's relative motion and the gun's screen position reach the
  machine, and whether they FEEL right is a question only a game that uses them
  can answer.
- **The keyboard.** Flycast implements the Dreamcast keyboard and this core
  does not offer it. Roughly 104 keys on each of four ports would add ~400
  columns to a controller that has 80, and the declared control list is static -
  there is no way to show only the selected device's controls - so every
  Dreamcast movie would carry them whether or not a keyboard was plugged in.
  Worth doing if somebody wants to TAS Typing of the Dead; not worth it before.
- **A rate the machine chooses.** `GetVsyncNumerator`/`Denominator` answer a
  fixed 59.94Hz, and the engine asks once, right after Init - before the game
  has booted and programmed the SPG. A PAL disc displays 50 fields a second
  and would be played back as if it displayed 59.94. Nothing here is PAL yet,
  so this is written down rather than fixed.
- **A movie.** Every gate in this repository replays inputs; none of them is a
  recorded run through the frontend, because the frontend's movie support wants
  a game worth recording.

## Log

- **2026-10-14** The default bindings name keys Chimera sends. Start, Coin and
  Service were on D1, D2, D5, D6 and D9; they are on Number1 and so on.
  Chimera hands a key to the bindings under one name: the name Chimera gives it ("Number1", "Enter", "Backtick",
  "KeypadAdd") or else its own name ("Up"); and unless told otherwise
  it reads the left and right Shift, Ctrl and Alt as one key each, "Shift",
  "Ctrl" and "Alt". A default
  binding to another name never fired, so those controls shipped unbound on
  the keyboard. Checked on a virtual X display: with 1, Return, left Shift and Up held,
  Chimera reports Number1, Enter, Shift and Up. Left and right names stay
  beside the merged one, for a setup with the merging off.
- **2026-10-12** The Vulkan renderer (chimera issue 248; patches/0021,
  `waterbox/vk-frontend.cpp`). The Renderer setting has a fourth value,
  `vulkan-hw`: Flycast's own Vulkan renderer on the Vulkan device Chimera hands
  a core (miniBox `source/vk`, Chimera 4ca6e30 or later). The default is still
  `software`.
  - *How it is put together.* Flycast has two Vulkan contexts: one built
    around a window, one for a libretro frontend that owns the device. This
    core uses the second and plays the frontend itself
    (`waterbox/vk-frontend.cpp`): it makes the instance and the device through
    the bridge and hands them over. The finished frame is copied into a buffer
    and read back as the OpenGL one is. Shaders are compiled by glslang, built
    into the core. No pipeline cache file is read or written.
  - *Memory.* Through the bridge no memory is coherent: what the core writes
    into mapped memory reaches the card only when it is flushed. Upstream
    flushes only cached, non-coherent memory, and passed the allocation's
    offset in its block as the offset in the allocation - wrong, and unseen on
    a desktop where that branch is never taken. Here it drew a black picture.
  - *After a load.* Every load is a new Vulkan device. The core lets go of the
    renderer, the context, the device and the instance with the bridge made
    silent (the handles are another device's), makes them again and goes on.
    The picture the frontend is handed lives in the machine's own memory, so
    a state carries it; the core fetches it when Chimera says a state is about
    to be taken (`StateSaving`).
  - *Two faults only games showed, both on a GTX 1060.* (1) Re-Volt's demo race
    was one drawn frame late against OpenGL (frame N with Vulkan was frame N-2
    with OpenGL, the memory identical). Upstream hands a frame over when the
    game points the display at it; the OpenGL and software renderers of this
    core hand it over in the field it was drawn. The Vulkan one now does the
    same (`ScreenDrawer::ChimeraShowPending`), because a movie's picture must
    not depend on the renderer. The 240p suite draws and shows in the same
    field and could not show it. (2) Marvel vs. Capcom 2's memory card screen
    had no blue background. It is one polygon with an 8x8 texture, and a
    texture of up to 32 rows is written straight into the image's memory,
    which stays mapped and was therefore never flushed. `vmallocator.h` now
    flushes it. Found by printing the polygon list and the texture uploads of
    both renderers side by side.
  - *Measured on a GTX 1060 (Windows, chimera-run, no input, every frame
    drawn).* Six games for 4000 frames, Vulkan against OpenGL: Re-Volt 18.3 s
    against 17.6 s, Marvel vs. Capcom 2 9.0 against 8.6, Sonic Shuffle 18.6
    against 17.9, Unreal Tournament 12.8 against 12.5, Donald Duck: Goin'
    Quackers 13.0 against 12.7, Prince of Persia: Arabian Nights 15.2 against
    14.9. System RAM is identical in all six. Four pictures a game were
    compared: identical in four games, and within 0.9% of pixels (edges) in
    Re-Volt and Donald Duck. At 2x Re-Volt takes 18.3 s against 17.7 s, with
    the same memory. Thirty-six frames drawn right after a load are exactly
    the frames first drawn (Re-Volt at two places, at 2x, and from states
    nobody had looked at; Marvel vs. Capcom 2; Donald Duck), and with the core
    left untold the first frame is wrong, as it should be. Eight rewinds of 250
    frames end on the same picture and memory as an unbroken run.
  - *Counted once with a debugger.* chimera-run does not say when the bridge
    refuses a command (one sent with a handle of a device a load destroyed).
    Over 120 loads on the software driver: none refused, the renderer made
    121 times.
  - *Not done.* No arcade board was run with Vulkan (no board's files were on
    the test machine). The per-pixel sorting renderer (Vulkan OIT) is compiled
    and not offered. A picture a game draws into a texture is on the card
    only and is not carried across a load. No game was played with input.
  - The test script: 54 pass, 0 fail, 9 skipped. Six checks are new (`vk:`),
    each broken once and seen to fail; two of them need a game and were run
    with Re-Volt and Marvel vs. Capcom 2.
- **2026-10-09** The picture after a load, on a real card (chimera issue 190;
  patches/0020). Measured on a GTX 1060 with Re-Volt's demo race, which draws
  thirty times a second: the first frame after a load was the picture of the
  moment the load was made FROM, the next two were black, and the fourth was
  right. Two causes, neither of them the card's.
  - *The black frames.* `Process()` parses a frame and finds its textures in
    the texture cache; `Render()` draws from them. The context check of patch
    0015 ran at the head of `Render()`, so after a load the rebuild - a
    `Term()` and an `Init()`, the texture cache thrown away with the rest -
    came between the two, and the frame was drawn from textures that had just
    been freed. It stayed on screen until the game drew again, two frames at
    thirty a second. The check runs at the head of `Process()` now, as well.
  - *The first frame.* The picture of a frame the game draws nothing in is
    the last frame the renderer drew, kept in a framebuffer of its own
    (`gl.ofbo`, or `gl.ofbo2` for a framebuffer the game wrote itself) and
    read through `GetLastFrame`, which asked nothing about the context: it
    read the old names, and the card still had the picture they named. That
    frame is not in the machine's memory and a rebuild cannot make it. So the
    core answers the engine's `StateSaving` (told before every state is
    taken): the frame's pixels are copied into the core's own memory, which a
    state carries, and the rebuild puts them back into a framebuffer of the
    same size. `GetLastFrame` asks about the context too.
  - *What the copy costs, and when it is not made.* A frame that has been
    READ needs none: the picture is in `g_video`, which a state carries, and
    after a load a read that finds no framebuffer leaves it standing. So the
    copy is made only of frames nobody looked at - what a seek that still
    draws leaves in a greenzone - and a frame read throws an older copy out.
    On the card, a state on every frame over 4300 frames: with every frame
    read, the same 4059 states of the same size told and untold, 43 s both;
    with frames drawn and not read, a state grows by the frame (1.2 MB at 1x)
    and the history spaces itself out, 1829 states against 4269.
  - *Not in video memory.* The game can read that, and would read one thing in
    a run that took a state and another in one that did not.
  - *Proved on the card:* every one of twelve frames after a load bit for bit
    the picture it was - a greenzone restore, a whole state, a load landing on
    the frame before a drawn one and on the frame before an undrawn one, at 1x
    and at 3x, and from states taken of frames nobody read. With the core left
    untold (`CHIMERA_NO_STATE_SAVING=1`) the first frame after a load onto an
    unread state is wrong, which is the control. Eight rewinds of 250 frames
    end on the picture, the system RAM, the video RAM and the sound RAM of a
    run that never took a state.
  - *The gate:* `gl:picture-after-load`, both halves, through llvmpipe - the
    240p Test Suite's menu for the frame drawn first (97.29% of its pixels
    were wrong on the build before this), `triangle.elf` for the frame drawn
    once, with the untold control.
  - *Not carried:* a render-to-texture pass. With `RenderToTextureBuffer` off,
    which is how this core runs every game but the dozen upstream forces it on
    for, the result is a texture on the card and nowhere else, and a load
    loses it until the game draws it again. Nearly every game does, every
    frame; one that draws such a texture once and keeps using it would show
    what the video memory under it holds instead. Not measured: nothing here
    is known to do it.
- **2026-09-21** Per-pixel transparent sorting is NOT BUILT, and this is what
  it would take (chimera issue #122, reopened by DmytroM1998: "Why not
  perPixel also? It's the most accurate of the options").

  He is right that it is the most accurate, and the answer is not "no" - it is
  "not compiled, for three reasons, and one of them is a design choice this
  core made on purpose". Read out of THIS build rather than out of upstream's
  UI:

  **1. The sources are not in the build.** `waterbox/sources.sh` compiles
  `gles.cpp gldraw.cpp gltex.cpp quad.cpp postprocess.cpp naomi2.cpp` from
  `core/rend/gles/` and nothing from `core/rend/gl4/`, which is where
  upstream's per-pixel OpenGL renderer lives (`abuffer.cpp`, its own
  `gles.cpp`/`gldraw.cpp`, `gl4naomi2.cpp`). Per-pixel is not a value of the
  same knob: `RenderType::OpenGL_OIT` selects a DIFFERENT renderer through
  `rend_GL4()`. That symbol is declared in `Renderer_if.cpp` and never called,
  because patch 0003 replaces the whole selection switch with this core's own
  software/GL choice - which is why the guest links today without gl4 being
  compiled at all.

  **2. The in-sandbox OpenGL cannot run it.** The gl4 path is `#version 430`
  (gl4.h:225) and uses shader storage buffers, image load/store, atomic
  counters and `glMemoryBarrier` (abuffer.cpp). This core's guest GL is
  created with the legacy `OSMesaCreateContextExt` (waterbox/gl-osmesa.cpp:84)
  and reports, at runtime, `3.3 (Compatibility Profile) Mesa 24.0.9
  (softpipe)` - both from our own line and from Flycast's renderer log
  ("OpenGL version 3.3"). A 3.3 context rejects a 430 shader. And softpipe is
  not an accident: setup-mesa.sh picks it because it is "plain C - no JIT",
  which is what makes `renderer: opengl` deterministic. llvmpipe would
  advertise GLSL 450 (lp_screen.c:210 against softpipe's sp_screen.c:198) but
  it is a JIT, so buying per-pixel for the deterministic renderer means
  spending the reason that renderer exists.

  **3. The GPU bridge does not carry the calls.** This core asks for 87 of
  miniBox's 761 entry points (`waterbox/gl-entry-points.txt`) and none of
  `glBindImageTexture`, `glMemoryBarrier`, `glBindBufferBase`,
  `glBufferStorage`, `glGetProgramResourceIndex`,
  `glShaderStorageBlockBinding` is among them. This is the CHEAP blocker:
  every one of those names is already in miniBox's master list, so it is
  adding names to a subset and regenerating, not a miniBox change.

  **So, sized for a decision.** For `opengl-hw` (a real GPU through the
  bridge) it is plausibly a short job: add four files to sources.sh, let the
  renderer selection reach `rend_GL4()`, add about eight entry points to this
  core's list, then measure it the way the other two were measured. The gl4
  dependency surface is clean - it includes only `rend/gles/*` headers,
  `rend/transform_matrix.h` and `hw/pvr/elan_struct.h`, and touches no imgui -
  though note `rend/gl4` and `rend/gles` have same-named `gles.cpp` and
  `gldraw.cpp`, which a flat object directory would collide on. For
  `renderer: opengl` (the deterministic in-sandbox path) it is effectively
  out, because it means llvmpipe and a JIT inside the sandbox. That is the
  decision to take, and it is Sergio's, not this document's.

  **What is already per-pixel, today.** The default `software` renderer.
  skmp's reference rasteriser depth-peels with a tag buffer the way CORE does,
  coplanar sorting included (`waterbox/refsw/refsw_lists.cpp`, and
  `refsw_set_sorted` in refsw/bridge.h for the pre-sorted case). So the most
  accurate translucency in this core is not missing - it is the default - and
  `transparentSorting` correctly does nothing there. The setting's description
  now says all of this instead of the sentence it used to carry, "a GL
  renderer cannot", which the reporter was right to query: a GL 4.3 renderer
  can, we just do not build one.

  **A reading discarded on the way** (docs/gates.md, H). `nm -D` on the built
  guest `libOSMesa.so` found none of the OIT entry points, which looked like a
  fourth, independent blocker. The control killed it: the same command finds
  no `glDrawArrays` or `glCompileShader` either, functions the renderer
  demonstrably calls every frame. The symbols are not reached that way, so the
  instrument was measuring nothing and the reading is not evidence. The
  version report from the live context is, and it is what the finding rests
  on.

- **2026-09-21** Transparent sorting is the third renderer-only setting
  (chimera issue #122), classified by measurement before it was declared.

  `transparentSorting` (perTriangle / perStrip) is `config::PerStripSorting`:
  how Flycast's OpenGL renderer orders translucent polygons before blending,
  triangle by triangle (upstream's default) or strip by strip. The reference
  rasteriser sorts per pixel like the PVR and ignores it (ta_vtx.cpp,
  `parseRenderPass`: the per-pixel path never consults it).

  The measurement, Re-Volt (USA).chd, the OpenGL renderer in the sandbox (the
  guest Mesa softpipe; this run-wbx has no bridge host half), `cpu: jit`:

  | run | frames | System RAM | VRAM | Sound RAM | Flash | audio | lag | videoHash |
  | --- | --- | --- | --- | --- | --- | --- | --- | --- |
  | perTriangle A | 1800 | 7d576e50469984be | 9d5180e88fa16c94 | e91624c21e3419d0 | a27918a3b14bed79 | 9c83f52e7dffa9d5 | 138 | 76091079cb647c9e |
  | perTriangle B | 1800 | same | same | same | same | same | 138 | same |
  | perStrip | 1800 | same | same | same | same | same | 138 | 8ab8b7f8c72d103f |
  | perTriangle | 600 | - | - | - | - | - | - | 2213032f4c5801cf |
  | perStrip | 600 | identical to perTriangle in every line | | | | | | 2213032f4c5801cf |

  Two identical runs agree (docs/gates.md, H: the instrument against itself
  before the two configurations), the order changes the whole-run picture hash
  and the last frame's, and every memory domain, the audio and the lag count
  are byte for byte the same. At 600 frames the disc is still on its licence
  screens and blends nothing, which is why the leg below runs 1800.

  So it is a picture setting in the same sense as `internalResolution` and
  `textureFiltering`: the frontend cannot do it (it is a decision inside
  Flycast's renderer), a value reaches a core only as a declared setting, so
  the project pins it and the movie cites it; and the same caveat applies -
  on a game whose render-to-texture pass is copied back into video memory the
  reordered pixels are pixels the game reads. The declaration says all of
  that.

  The gate leg `picture:transparentSorting` runs a disc named by
  `FLYCAST_GFX_DISC` at both orders (1800 frames, `FLYCAST_GFX_FRAMES`), at 2x
  so a rasteriser fallback is told apart by its 640x480 frame, and requires the
  machine identical and the pictures different. It SKIPs without a disc (CI),
  which is the arcade legs' pattern. Watched red with the assignment in
  cinterface.cpp removed: both orders drew 76091079cb647c9e. What it does NOT
  stand in for (docs/gates.md, E): a test program that blends. triangle.elf
  draws one opaque polygon, so this is the one setting here whose picture half
  needs somebody's disc.

- **2026-09-21** A stored context id of ZERO was read as "nothing to rebuild",
  and the frame-0 anchor is the one state that carries it (chimera issue #126).

  Found on PCSX2 and fixed there first; the same code was in this core, to the
  line, because it was copied between every bridged core.

  `chimera_check_gl_context` (patches/0015) compares the context id stored
  beside this renderer's GL objects with the one the calls are landing on, and
  rebuilds when they differ. The stored id is a file static that starts at 0 and
  is first written when the renderer is about to draw. The greenzone's frame-0
  anchor is taken right after Init - which is where `OpenGLRenderer::Init()`
  runs, all 322 GL calls of it - and before the first frame advance, so it is
  the only state in a session that carries that initial 0 while the objects
  already exist. The guard `if (s_chimera_gl_context != 0)` read the 0 as "this
  machine has never held any GL objects". It means "this state was taken before
  the renderer looked", and the objects in the driver were whatever the frames
  after the anchor had left there.

  Why a user meets it: TAStudio reaches a frame by loading the state BEFORE it
  and emulating one frame forward (`PriorStateForFramebuffer` is
  `Nearest(frame - 1)`), so frames 0 and 1 both reach for the anchor and frame 2
  is the first that does not. That is the fingerprint the reporter of #126
  described on PCSX2 - corrupt from frame 0 or 1, clean from frame 2.

  The fix keeps the host's word instead of inferring it from the number. The
  engine already tells every core when the machine's memory has been replaced
  (the optional `StateLoaded` export), and after one of those the stored 0
  cannot be trusted: `if (s_chimera_gl_context != 0 || afterLoad)`. The flag is
  `chimera_gl_state_loaded`, defined in cinterface.cpp next to
  `chimera_render_enabled` and ECL_INVISIBLE for the same reason - it is a fact
  about what the HOST just did, not about the machine, so no state may carry it
  or put a stale one back. PCSX2 used an ordinary static and relies on the flag
  being set AFTER the load; invisible memory gets there by construction.

  Two alternatives are wrong and were not tried again here: recording the id
  during Init puts it in the SEALED baseline, where no state carries it as a
  delta, which breaks the cross-session rebuild this function exists for; and a
  non-zero "never seen" sentinel fails identically, because the anchor carries
  whatever the static's initial value is.

  **Measured, not reasoned.** `chimera-run --gpu --greenzone 4096 --rewind-loop
  0,1` on triangle.elf under `CHIMERA_GL_TRACE=1 CHIMERA_GL_STATEAUDIT=1`,
  counting the calls that cross the bridge on the drawing frame:

  | | before | after |
  |---|---|---|
  | the drawing frame after restoring the frame-0 anchor | **203 - no rebuild** | 537 |
  | the same frame in a run with no restore at all | 203 | 203 |
  | the renderer's own "rebuilding" line after the restore | absent | present |

  The leg is `gl:rebuild-at-zero`. NEGATIVE CONTROL: run against the package
  built before this change it FAILS - "restoring the frame-0 anchor made 203 GL
  calls on the drawing frame, against 203 with no restore at all, and the
  renderer never said it was rebuilding" - and passes after. Gate 46 ok, 0
  failed, 4 skipped (the three arcade legs and triangle's turbo).

  **WHAT THE LEG DOES NOT STAND IN FOR** (docs/gates.md, E). PCSX2's leg asserts
  that a restore to frame 0 AND a restore to frame 2 both rebuild, because the
  difference between them was the bug. That half cannot be measured here:
  triangle.elf renders on exactly ONE frame of its life and then spins, so a
  restore to frame 1 or 2 replays without ever drawing again, this core's check
  runs only when the renderer is about to draw, and the count is 35 calls with
  the bug and without it. Only a restore whose replay reaches the drawing frame
  - the anchor - says anything at all. The control used instead is the same
  drawing frame with no restore in front of it, which is also the assertion that
  a fresh boot must not rebuild. What would settle the other half is a test
  program that renders every frame, which this repository does not have.

  And llvmpipe is not a driver: what is established is that the rebuild RUNS,
  not that a real game's picture is right on real hardware. No wrong picture was
  ever seen here - what connects the fix to the report is that it is the one
  thing that differs between the frames the reporter says are broken and the
  frame they say is not.

- **2026-09-20** The SH4 recompiler: what `cpu=jit` actually does, and what it
  does not. The setting has said since the machine ran that jit "on Windows
  corrupts guest memory and takes the machine down after a couple of hundred
  frames". That sentence was written when nothing was understood, and four of
  its five claims are wrong. Measured, on Prince of Persia: The Sands of Time
  (a disc, not in this repository) with no input at all from power-on:

  - **Not Windows'.** Linux and Windows agree byte for byte - video, audio,
    audio frame count, lag count and all four memory domains - at 600 frames,
    and agree again at 6,000, by which point both have been dead for nearly
    two thousand frames - the Windows death confirmed on its own by the new
    check below, which stops the Windows runner before frame 4,500 with the
    same words. (Windows was reached by
    cross-building `run-wbx` with mingw-w64 against miniBox's Windows host DLL
    and running the PE through WSL interop, from a copy under %TEMP%.)
  - **Not the sandbox's.** `run-native` - the same sources compiled for this
    machine, with no miniBox anywhere - dies identically: same exception code,
    same `epc`, same `pr`, same sixteen general registers.
  - **Not "a couple of hundred frames".** Bisected to the frame with the new
    death check (below): 4,282 frames from power-on run clean and 4,283 does
    not. That is 71.5 seconds of play at 59.94 fields a second. The place is
    the same run to run, process to process and host to host: separate runs
    printed the same exception, the same `epc`, the same `pr` and the same
    sixteen registers.
  - **Not "corrupts guest memory"** in the sense of a wild write. The machine
    takes an SH4 ILLEGAL INSTRUCTION exception (`evn=180`) at `0xAC000010` -
    the uncached window on system RAM offset 0x10, inside the 64KB the HLE bios
    keeps for itself, and a healthy run at the same frame has
    `ff ff ff ff ff ff ff ff` there - while `SR.BL` is set, which upstream
    treats as fatal (`sh4_interrupts.cpp`, "Fatal: SH4 exception when
    blocked"). Twelve bytes of RAM are wrong by then and one of them matters,
    but the fatal act is a BRANCH: the game's exception handler `rts`es to a
    return address it popped four bytes off, lands in a pointer table, takes an
    illegal instruction, and its handler's own exit jumps to a bios routine
    reios does not implement. Nothing scribbled over anything.
  - **Not every game.** Re-Volt and Street Fighter Zero 3 run 6,000 frames
    under jit without a scratch. Only Prince of Persia is known to die.
  - It **is** the recompiler: `cpu=interpreter` runs the identical 6,000 frames
    of the identical disc and never notices.

  **Not code the game rewrote UNDER ITSELF** - which was the first suspicion,
  and the reason patch 0012 exists, and it sent the investigation the wrong way
  for an afternoon. Upstream compiles a block that sits on an unprotected page
  with a check on its own source bytes at entry (`CheckBlock`'s `force_checks`)
  and relies on page protection for the rest. A build that forces that check on
  for EVERY block ran the whole failing run with ZERO check failures: every
  block the SH4 entered was compiled from the bytes that were still there.
  Negative-controlled twice, because a check nobody has seen fail is not a check
  (chimera docs/gates.md, B): poisoning the comparison made it fire 23 times in
  5 frames, and deleting patch 0012's hook moved the machine's digest, so the
  hook is load-bearing.
  The reading that survives all of that is narrower and is what the cause turned
  out to be: the bytes that change are DATA sitting on a page that also holds
  code, so no block's own instructions ever differ and the source check is
  blind to it by construction. What upstream relies on there is not the check;
  it is the page being protected at PAGE granularity, so that writing the data
  discards the code.

  **What the trace says.** A ring of the last 256 block entries, printed where
  the exception is raised, ends: ... `8c04b880 8c04b888 8c04b892 8c04b8a2
  8c056bb8 8c056bd6 8c056bdc 8c056be2 8c056ddc 8c04b8c6 8c04b8c8 8c04b920
  8c04b952` and then `ac000010`. Ordinary game code throughout, `pr` and `r13`
  both `8c15ab08` - an address that holds a pointer table, not code - and
  `sr=700000f1`, which is MD/RB/BL set: the machine was already inside an
  exception or interrupt prologue when it jumped into nothing.

  **The cause, and it is one store.** `rec-x64/rec_x64.cpp`'s
  `GenWriteMemImmediate` emits a store whose ADDRESS is a compile-time constant
  as a bare `mov [imm], reg`. It is the only write in that recompiler that
  reaches guest memory without passing `addrspace::writet`, and therefore the
  only one patch 0012's hook never hears about. Upstream does not need to hear
  about it: the page is write-protected, the store faults, and
  `bm_RamWriteAccess` discards the blocks compiled from that page. A sandbox can
  neither protect the page nor take the fault, so a block compiled from a page
  such a store writes is never discarded and goes on being re-entered.
  The instruction that does it here is the SH4's `mova` - "put this label's
  ADDRESS in r0" - followed by `mov.l r15,@r0`, at `0x8C04BDBA`: the game's
  exception handler saving its stack pointer into a word that sits beside its
  own code, in the same 4KB page. From then on the recompiler and the machine
  disagree about that page.

  **Three ways to fix it, and all three produce the same machine to the byte.**
  Measured over 6,000 frames of that disc, System RAM `0347c828ecdc0191` every
  time: refuse the optimisation (the store goes through the handlers, which end
  in writet, which tells the block manager); keep it and emit a call to
  `bm_RamWriteAccess` after the store; or give the recompiler a real address
  space (upstream's `posix_vmem` plus the `addrspace::reserve()` and fault
  handler this core does not call), where the fault does the telling. The first
  is what patch 0017 does, because it is also the cheapest: refusing costs
  nothing measurable (1,500 frames: 48.72s against 48.79s), emitting the
  guarded call costs 4.4% (46.94s against 49.01s).

  **How it was narrowed.** Disabling only the immediate WRITE path made the
  machine survive; disabling only the immediate READ path did not (reads bake a
  POINTER and dereference it every time, so they are never stale). With the
  write path off, the per-frame whole-machine digest first differs from the
  broken run at frame 1,422 - twelve bytes of System RAM, none of VRAM or sound
  RAM - and those twelve bytes are a saved SH4 context whose T bit differs and
  a saved stack pointer four bytes out. Two thousand eight hundred frames later
  the handler pops that stack four bytes wrong, `rts` to a pointer table, and
  the machine is gone.

  **The gate now runs the recompiler.** `tests/roms/smc.elf` is the invariant in
  eight instructions: call a subroutine that returns 1, overwrite it through a
  `mova`'d constant address so it returns 2, call it again. Before patch 0017 the
  recompiler answers 1 twice, natively and sandboxed; after it, 1 then 2, and
  the interpreter answers 1 then 2 either way, which is the control that says
  the program is right rather than merely unexercised. A second leg holds 300
  recompiled frames of counter.elf to native == sandboxed. What the pair does
  NOT stand in for is written beside it (docs/gates.md, E): eight instructions
  and a counting loop never fill the code cache, never reset it, and never
  reach a state load.

  **And cpu=jit is not usable on Windows, for a reason that is not flycast's.**
  Reported from the frontend: Prince of Persia sits on the SEGA splash screen
  under jit and advances normally under the interpreter. It does not reproduce
  in any headless path. Measured, all on the same disc and the same core:
  - `run-wbx`, software renderer, 2,500 frames: the whole machine AND the
    picture are byte-identical on Linux and Windows on every frame except for
    28 bytes of system RAM from frame 1,550 (below), and the picture is
    identical for all 2,500.
  - `run-wbx`, the guest Mesa OpenGL renderer, 500 frames: identical.
  - `chimera-run`, the packaged core, 1,000 frames: identical, and the
    screenshots at frames 400 and 900 are identical files.
  - `chimera-run --gpu`, the hardware OpenGL renderer on the real GPU, 500
    frames: jit and the interpreter draw the same frame 400.
  - jit and the interpreter make the same progress: 98 distinct pictures each
    over 1,000 frames of that disc.

  **What DOES reproduce it is the greenzone**, which every one of those runs had
  switched off and the frontend always has on. `chimera-run --greenzone-bytes`:

  | | greenzone off | greenzone on |
  | --- | --- | --- |
  | Linux, jit | A | A, identical at frames 400 and 900 |
  | Windows, jit | A, same as Linux | **B, different at 400 and at 900** |
  | Windows, interpreter | C | C, identical |

  So the machine that changes is Windows + jit + the greenzone, and nothing
  else. The interpreter on the same host with the same history is untouched,
  and 3,000 frames of it are byte-identical between hosts. The wrong machine is
  DETERMINISTIC - two Windows runs of it produce the same frame 400 to the byte
  - so it is a systematic difference rather than a race, and whoever picks it
  up will get it on the first try.

  **This is miniBox's, not this core's.** It was raised in miniBox and fixed
  there (guest code carries no red zone, 2026-09-21); `cpu=jit` is no longer a
  Linux-only setting. The paragraphs below are the investigation as it stood
  before the cause was known, kept because the ruled-out list is what makes the
  answer believable - read them as history, not as current advice.

  **Reproduce it in ten seconds, with no greenzone storage at all**
  (2026-09-21). `run-wbx --epoch` opens an epoch before every frame and takes
  its forward delta after it - the greenzone's epoch machinery and nothing
  else: no savestate, no history file, no frontend. Cross-build run-wbx with
  mingw against miniBox's Windows host DLL and run the PE through interop from
  a copy under `%TEMP%`:

      run-wbx core.wbx <workdir with the disc and {"cpu":"jit"}> \
              --frames 1000 --epoch --machine-trace mt.txt

  Linux epochs off and on agree; Windows epochs off agrees with Linux byte for
  byte; **Windows with epochs on parts from both at frame 137** of Prince of
  Persia and stays wrong. Deterministic: three runs give the same trace.

  **The RWX code cache is NOT the carrier, and the paragraph that used to stand
  here was wrong.** Measured on the real Windows box, against that
  reproduction:

  - The code cache goes HOT within three frames (`page_heat`), and a hot page
    is never held. Suppressing the epoch hold on `MB_ST_RWX` pages changes the
    fault count by ZERO and still diverges at 137.
  - Suppressing it on plain `MB_ST_RW` pages makes Windows agree with Linux.
  - Bisecting by region, the hold must be dropped on the BRK HEAP, pages
    22883-22947 of the block - 256 KB written by `LzmaDec_DecodeReal2`,
    `LzmaDec_DecodeToDic` and `memcpy`, which is the CHD decompressor. The
    first visible symptom is the guest printing
    `imgread/common.cpp:343 W[GDROM]: Sector Read miss FAD: 45166`.
  - Holding ONE page (22914) for ONE epoch - four extra faults in a run of
    120,078 - is enough. The same hold on Linux changes nothing.
  - The divergence lands on the next "event frame" at or after the hold, not a
    fixed number of frames later: a hold anywhere in frames 1-137 diverges at
    137, one in frames 144-169 diverges at 173, one at frame 179 diverges at
    179. A hold at frame 1 and a hold at frame 137 produce identical traces, so
    the damage is one-time, idempotent and latent.

  **What is ruled out**, each by direct measurement on both hosts rather than
  by reading: the guest's own fault handler (never called - `trip` handles
  every write fault and refuses none); hot pages; the Windows-only stack-shadow
  epoch code; the delta save itself (the hold alone, with no `save_delta`,
  still diverges); lost or non-restartable stores (`rep stosb/stosq/movsb` over
  held pages, unaligned 8-byte and `movups` stores straddling held page
  boundaries, and the host C library's own `memcpy`/`memmove` into held pages
  at 19 lengths by 13 offsets are all byte-exact); the whole register file
  (14 GPRs, ymm0-ymm15, MXCSR, the x87 control word, the direction flag all
  survive a fault on both hosts); `VirtualProtect` failing silently (its return
  is ignored in `refresh_range`, but it never fails here - instrumented, zero
  in 140 epoch frames); and VAD splitting (protecting one page in the middle of
  a region splits the reported region into three runs on BOTH hosts and
  coalesces back to one when the protection is restored, with the extent
  returning to its exact original value; `MEM_RELEASE` and `UnmapViewOfFile`
  still work on a split region).

  One new Windows fact came out of it, and it is NOT the cause: delivering an
  access violation writes the exception frame onto the faulting thread's own
  stack, where Linux on its alternate signal stack writes nothing. That was
  first measured with a probe, which is a synthetic stand-in (docs/gates.md,
  E), so it was measured again ON THE REAL RUN and bounded from both sides:

  - `EXCEPTION_POINTERS` hands the handler the addresses of the
    `EXCEPTION_RECORD` and `CONTEXT` the kernel placed on that stack, so their
    extent IS the measurement, with no pre-image needed and at every stack
    depth and alignment the real run produces. Over more than 160,000 faults in
    the real run the frame NEVER comes closer than **376 bytes** to the trap
    `%rsp` (typical 376-424) and reaches at most 1,840 bytes below it. The SysV
    red zone is 128 bytes, so the margin is at least 248 bytes and is never
    crossed.
  - The Linux control that emulates the damage originally stopped 313 bytes
    short of `%rsp`, which excluded the red zone BY CONSTRUCTION and so could
    not have caught a red-zone clobber. Re-run with the exclusion removed it
    has a demonstrated failure mode: filling `[rsp-3376, rsp-128)` with zeros
    leaves the machine byte-identical, while filling to `rsp-64`, `rsp-16` or
    `rsp` KILLS the guest. So the red zone is load-bearing, Windows does not
    touch it, and if it ever did the symptom would be a dead guest rather than
    a wandering one.
  - Register state across a REAL fault, captured on entry to the handler and
    again on the way out: in 160,000 faults, the upper halves of ymm0-ymm15 are
    clobbered in ZERO of them, and the CONTEXT record (every GPR, rip, eflags,
    MXCSR) is modified in ZERO of them. The handler does clobber the low halves
    of xmm - it is C code that calls memcpy - and the OS restores those from the
    CONTEXT, which the end-to-end probe confirms independently.

  A warning for whoever instruments this next: heavy instrumentation PERTURBS
  the run. Hashing the whole arena from inside the fault handler after every
  fault produced a confident, wrong lead (a heap page appearing to diverge)
  that did not reproduce once the hashing was made cheap. Every finding here
  was re-run with light instrumentation before being believed, and two earlier
  readings had to be thrown away for exactly this reason.

  What is left unexplained is the carrier, and it is worth stating at its
  sharpest because that is what the next person has to break. Take the minimal
  perturbation - one page held for one epoch - and compare it against the same
  run with no hold at all, on the same Windows box:

  - Every byte of VISIBLE guest memory is identical, checked after every one of
    the guest's syscalls, right up to and including syscall 1653. Syscall 1654
    is the first thing the guest does differently.
  - Every byte the host delivered to every guest read is identical (368 reads,
    hashed at the point of delivery) until the guest itself changes course.
  - miniBox's whole per-page tracker - status, dirty, hot, heat, seen, snapshot
    kind, shadow, committed, invisible - is identical at every frame boundary.
  - The ONLY difference anywhere in the address space is five pages of the
    guest's main stack BELOW %rsp, which is where Windows builds its exception
    frame - and that comparison now includes INVISIBLE pages and FREE pages,
    whose contents a guest gets back on its next mmap. Nothing else differs, at
    any fault boundary inside the diverging frame.
  - Narrowed from syscalls to faults: the visible arena is identical after
    every one of the ~1,000 faults of the diverging frame up to the point where
    the guest changes course, so the haystack is a single frame's worth of
    guest execution with no host event in it.

  So a guest with identical memory, identical inputs and identical registers
  behaves differently, deterministically. One of those four statements must be
  wrong, or there is a channel nobody has enumerated. Nobody should write a fix
  or a gate leg until something measured explains it.

  **Two more channels enumerated and closed, and one symptom retracted**
  (2026-09-21, second pass):

  - The epoch path never writes guest-visible memory and never remaps
    anything. Its only effect on the address space is `VirtualProtect` on the
    guest view; the only writes to guest memory in memblock.c are munmap's
    zeroing, the pre-seal ELF load, and a state load, none of which an epoch
    touches.
  - A block's section IS mapped through two views - the guest view, whose
    protection is managed, and the always-RW mirror the host reads through - and
    protection on Windows is per-view, so this was worth checking. Measured on
    both hosts: the two views agree in every combination, including the one that
    matters (a host write through the mirror to a page the guest view is holding
    read-only is visible immediately, does not fault, and the guest's own next
    write still faults and is still counted). Inside the guest there is no
    aliasing at all: `waterbox/stubs/vmem-stub.cpp` makes `virtmem::init()`
    return false and `create_mappings()` a no-op, so the Dreamcast's RAM mirrors
    are address masking in software. The same stub makes `region_lock` and
    friends no-ops, which independently confirms the census finding that this
    core never asks the sandbox to watch a page.
  - Host addresses DO sit in the guest's callee-saved registers at guest rips -
    heap, stack and image-base values in rbx, rbp and r12-r15, on both hosts.
    They are PROVEN INERT: a 32 MB host allocation before the guest is created
    demonstrably moves them (827 of 116,534 fault records differ) and leaves the
    machine byte-identical. They also differ between any two processes by ASLR
    while the machine does not, which means a register comparison between two
    PROCESSES can never isolate an epoch effect in those registers - worth
    knowing before anyone repeats it.

  **RETRACTED: the sector-read miss is a symptom, not the cause.** Diffing the
  two runs' whole guest log gives one difference and one only - ten
  `Sector Read miss` lines - and following it is satisfying: `Disc::readSector`
  fails only when `chd_read` fails, `chd_read` fails only because the CD-LZMA
  codec returns `CHDERR_DECOMPRESSION_ERROR`, and that happens ten times with
  epochs on and never without. Then add an unrelated probe elsewhere in the
  LZMA path and rebuild the guest: the misses vanish completely and frame 137
  still diverges. So the decompression failure is where the damage SURFACED in
  one particular guest binary, and the brk-page region bisect that implicated
  LZMA is about the same thing. The divergence frame is stable across guest
  builds; the symptom is not. (One probed build also died outright on Windows
  with `mov %rsi,0x30(%r10)` and r10 = 0, which is the register-leak family of
  `d9de49d`; it is a probed-build artefact and is recorded here only so nobody
  mistakes it for the bug.)

  **What frame 137 IS, and why it is stable** (2026-09-21, third pass). Nobody
  had asked. Counting the guest's syscalls and the host's faults per frame:
  186 of the first 200 frames make exactly ONE syscall each. Frame 137 makes
  **599, with 1,795 faults** - by a wide margin the busiest frame in the run,
  the game's big load burst, with 136 and 138 (231 and 224 syscalls) its
  shoulders. So frame 137 is not a mysterious index: it is where the emulated
  machine does the most host-visible work, and it does not move when the guest
  binary moves because the DREAMCAST's timeline does not move. The stability of
  the frame is therefore a weak constraint, not a strong one - it does not imply
  the bug is indexed by anything address-independent.

  **And the implicated page DOES move with the build, by exactly the right
  amount.** A guest rebuilt with 64 KB of extra .bss puts its brk base 16 pages
  higher (the ELF's last PT_LOAD moves by 0x10000; sbrk sits 512 pages past the
  aligned ELF end). On that binary:

  - Windows epochs off still equals Linux epochs off, so the padded machine is
    self-consistent.
  - Windows with the full epoch machinery still diverges at frame 137.
  - Holding ONLY the old page 22914 now changes NOTHING.
  - Holding ONLY page 22930 - 22914 plus the 16-page shift - diverges at 137.

  Both are 95 pages (389,120 bytes) into the brk heap, the same offset in the
  same allocation sequence. So the page is identified by the OBJECT living
  there, not by its index, and the region bisect was pointing at a heap
  allocation that the load burst uses - consistent with the retracted LZMA
  reading being a surfacing rather than a cause.

  **It is not a race, in this reproduction.** Worth stating because the
  signature invited it. miniBox creates no threads of its own; `run-wbx` never
  calls `wbx_state_plan`, so the background state copier - the one thing in the
  epoch design that deliberately overlaps with the guest - never runs here. And
  the Windows handler was instrumented to answer directly rather than by
  argument: over a 200-frame run, the maximum number of handlers active at once
  was ONE, entries while another was active were ZERO, and exactly ONE thread
  ever entered it. That closes it for `run-wbx --epoch`. It does NOT close it
  for the frontend, which has GPU driver threads, the greenzone helper threads
  and the background copier that this reproduction has none of - and the Windows
  VEH has no re-entrancy guard where the Linux handler blocks SIGSEGV and counts
  depth, which is a real asymmetry waiting for a subject with threads.

  **THE SHARPEST FACT, and where to start** (2026-09-21, final pass). Every
  perturbation up to here held a page, which does TWO things: it calls
  `VirtualProtect`, and it causes a fault to be taken. Separating them settles
  which one matters. Protect a page read-only and put it straight back in the
  same epoch, through the same `mb_pal_protect` a hold uses, so the guest never
  faults on it:

  | perturbation | protect pairs | extra faults | machine |
  |---|---|---|---|
  | nothing | 0 | 0 | matches Linux |
  | HOLD page 22914, one epoch | 0 | **4** | **diverges at 137** |
  | PROTECT-ONLY page 22914, one epoch | 1 | 0 | matches Linux |
  | PROTECT-ONLY pages 22883-22947, every epoch | 12,800 | 0 | matches Linux |
  | PROTECT-ONLY every page, every epoch | **12,266,611** | 0 | matches Linux |

  Twenty-four and a half million `VirtualProtect` calls change nothing. Four
  extra FAULTS change the machine. **`VirtualProtect` is exonerated and the
  fault delivery is necessary** - so the channel is something the FAULT does,
  and the search space is that and nothing else. (The counts are printed by the
  instrument: an earlier timing-based check of the same thing wrongly said the
  knob was inert, because the timing run was missing `--epoch`. Hazard H again,
  caught by its own rule.)

  x87 is closed too, on the real subject: across 160,000 real faults the
  control/status/tag words changed in ZERO, ST0-ST7 in ZERO, FIP/FDP in ZERO.

  **The open question, in one sentence: on Windows, what does the DELIVERY of
  an access violation to guest code change, that Linux's signal delivery does
  not, given that guest memory (visible, invisible, free, freshly committed),
  the whole register file including ymm/x87/MXCSR/eflags, the guest's syscall
  results and the bytes delivered to its reads are all identical across the
  perturbation?**

  **The JIT-stack hypothesis, tested and dead** (2026-09-21, fifth pass). If
  Windows builds its exception frame on the guest's stack and the RECOMPILER's
  emitted code keeps live data below its own %rsp - which no ABI forbids a JIT,
  and which is safe on Linux only because sigaltstack puts the signal frame in
  host memory - that would explain every fact at once. It is wrong. Aligning the
  two runs' fault streams BY CONTENT, the extra fault is at
  `rip = LzmaDec_DecodeReal2`: statically compiled GCC code, SysV-ABI-bound,
  whose only claim below %rsp is the 128-byte red zone against a measured
  376-byte minimum margin. Over the whole run 120,789 faults are in static guest
  code, 63 in host code, and EXACTLY ONE is in the JIT code cache
  (`_ZL7SH4_TCB`, 0x36f00176000 + 0xb00000). The recompiler is downstream of
  this, not upstream.

  **How the perturbation actually works, which nothing had established.** A page
  held for an epoch but never written that epoch keeps `epoch_hold` set FOREVER:
  `epoch_forget` clears the flag only for pages in `epoch_bits`, and a page
  nobody wrote is not in it. So holding page 22914 at epoch 2 does not cost a
  fault at epoch 2 - it holds the page read-only for 136 frames until the load
  burst finally writes it, at fault 119,611. That is why a hold at frame 1 and a
  hold at frame 137 give identical traces, and why the divergence lands on "the
  next event frame": the event frame is simply the next frame that WRITES THAT
  PAGE. Worth raising in miniBox on its own account - a dirty page reading as
  `clean` indefinitely is a correctness smell even where it is currently benign.

  **The best instrument found, and the negative it withdrew.** Diffing the two
  runs' fault streams - (rip, fault address), two numbers a fault, no hashing -
  and aligning them with a sequence matcher rather than by ordinal is the
  cheapest useful sampling of guest execution here. It shows the streams
  IDENTICAL for 119,611 faults, the first difference being the extra fault
  itself, and guest execution genuinely parting six faults later (malloc walking
  a different address). It also invalidated an earlier claim: the "visible arena
  is identical after every fault of the diverging frame" comparison walked FAULT
  ORDINALS, and the two runs differ by three faults inside that very epoch, so
  from the first inserted fault it was comparing different points in the two
  executions. WITHDRAWN. Re-done with content alignment, what stands is
  narrower and sound: memory is identical (outside the dead stack) at every
  aligned checkpoint up to and including fault 119,610, the last common fault
  before the extra one.

  Beyond that point this instrument cannot speak, and a reading that it could
  is also withdrawn: at fault ordinals past the extra fault, two runs of the
  SAME perturbed configuration differ in 38 pages, so the ordinal is not a
  stable execution coordinate there. The reason is visible in the census - 63
  of the faults are taken by HOST code, whose page crossings depend on host
  buffer addresses and therefore on ASLR. Anyone continuing should count only
  faults whose rip is inside the guest.

  **RETRACTED: the "one page, one epoch" minimal perturbation, and everything
  built on it** (2026-09-21, sixth pass). The knob used for it suppressed
  `epoch_hold`, but `mb_block_epoch_begin` builds its protection runs and calls
  `refresh_range` OUTSIDE that gate. Checked directly: with the knob suppressing
  EVERY hold, the machine still diverges at frame 137, and the held and unheld
  runs are byte-identical to each other. So the holds were never the
  perturbation being measured. Withdrawn with it: "holding one page for one
  epoch is enough", the hold-epoch-to-divergence-frame table (137/173/179), and
  the reading that a stuck `epoch_hold` explained that table. The sticky-flag
  observation itself stands as code reading - `epoch_forget` clears the flag
  only for pages in `epoch_bits`, so a page held and never written keeps it -
  and is still worth raising in miniBox; what is withdrawn is the claim that it
  explained this bug.

  What that leaves is narrower but sound, because it compares the full epoch
  machinery against no epochs at all:

  - `wbx_epoch_begin` ALONE - no page held, no `wbx_save_delta`, no shadow
    copies - still diverges at frame 137.
  - Every hunk that BOTH runs decompress produces byte-identical output, hashed
    at the decompress call boundary. The decompressor is exonerated at a
    guest-defined coordinate; the epoch run simply stops asking for some hunks.
  - Using the guest's own disc requests as coordinates, with a noise floor of
    ZERO pages, memory is identical at the entry to guest syscall 664 and
    differs in FIVE pages at the entry to syscall 665 - and syscalls 664 and 665
    are `clock_gettime` and `brk`, identical in both runs. The enclosing window
    of 1,107 syscalls is identical throughout, in order, arguments and results.
  - The first differing bytes are EIGHT: the epoch run writes
    `(0x0000c0b0, 0x00000300)` where the clean run leaves zeros, while both
    runs write the neighbouring fields identically. The shape matches the head
    of a `shil_opcode` (`{shilop op; u32 size;}`), though that identification is
    by layout only and is not proved. The pages carrying it are written by
    musl's `malloc`, `__bin_chunk` and `alloc_rev`, and by `bm_ResetCache()`.

  Two mechanisms were tested and closed this round. An overlapping,
  page-straddling copy that faults in the middle - what LZ77 does for a short
  match distance, and the one shape a restart is NOT idempotent under if a store
  can partially commit - is byte-exact on both hosts across six copy shapes,
  eleven overlap deltas and five lengths, with 396 mid-copy faults counted to
  prove the probe fires. And both hosts' handlers RESTART the faulting
  instruction identically: neither emulates the store, advances rip or
  single-steps, and the only six places either handler touches the interrupted
  context are the guest-death escape.

  **Pinned to one guest execution interval** (2026-09-21, seventh pass). Using
  the guest's own disc-read calls as a coordinate (`Disc::ReadSectors`, reliable
  because both runs issue the same reads until they part), with the recompiler's
  reset and block-compile counters printed alongside:

  | read # | ON | OFF |
  |---|---|---|
  | 6 | resets=2 compiles=1 fad=549149 | identical |
  | 7 | resets=4 compiles=2084 fad=45166 | **identical** |
  | 8 | resets=4 compiles=2101 fad=45166 | resets=4 compiles=2105 fad=**45170** |

  At read 7 the two machines are identical to the byte - same guest RAM (the
  earlier zero-noise page compare), same recompiler state, same reset count.
  Between read 7 and read 8, running JIT code, ON asks the GD-ROM for FAD 45166
  again while OFF advances to 45170, and ON then spirals (22 reads in 200 frames
  where OFF makes 423). So a single recompiled SH4 computation returns a
  different result in that one interval, epoch-on only, from identical inputs.
  This is the whole bug, localised to one step of guest execution.

  **The cache-reset hypothesis is dead.** The reset count is identical (4 = 4)
  at read 7, at read 8, and through the divergence. `bm_ResetCache` is not
  involved; the differing compile counts (2101 vs 2105) are a CONSEQUENCE of the
  machines executing different code after they part, not a cause.

  **The non-memory-read instruction class is closed.** The guest ELF has one
  `rdrand`, four `rdseed` and eighty `cpuid`, all in startup / CPU-detection /
  `std::random_device` paths. They cannot be the channel: two CLEAN runs, which
  would draw different entropy and read the same cpuid, are byte-identical (the
  zero noise floor), so nothing those instructions return reaches the
  deterministic machine.

  **Where the corrupted bytes live is downstream, not the cause.** The pages
  that differ just after the divergence are written by the recompiler and block
  manager - `X64Dynarec::compile`, `std::vector<shil_opcode>::_M_realloc_append`,
  the `blkmap` red-black tree - and include one page inside the RWX code cache
  (`SH4_TCB`). They are the products of the diverged execution.

  **RETRACTED (hazard H): the "first divergent store at rip 0xceef54".** A
  watchpoint on the divergent heap page seemed to show that store parting the
  runs, but the disassembly shows it stores a constant immediate
  (`movl $0x80041e, ...`) and the raw log shows it executing identically in both
  runs; the apparent divergence was a whole-run count artifact of the machines
  diverging (total compile counts differ once they part). A recycled heap page
  plus constant-initialiser stores made the write-stream alignment unreliable;
  withdrawn.

  So the open question is now at its sharpest: BETWEEN GD-ROM READ 7 AND READ 8,
  ONE RECOMPILED SH4 BLOCK COMPUTES A DIFFERENT RESULT, with byte-identical guest
  RAM and identical recompiler state going in, no cache reset, epoch-on only -
  and every enumerable host-visible input (memory of every class, the full
  register file including x87/ymm/MXCSR/eflags, syscall results, delivered bytes)
  is identical across the perturbation. Naming the exact SH4 instruction needs an
  architectural-state trace inside that one interval, which is the next step and
  the first that would require it.

  **Item C, and what fell out of it** (2026-09-21, eighth pass). The full
  register file - GPRs, rflags, fs, the whole FXSAVE area (FCW 0x37f, MXCSR
  0x9fa0, every xmm) and all sixteen ymm including upper halves - taken at the
  SAME architectural point in both runs (a hardware data breakpoint on the byte
  the causal store writes, which traps after the store whether or not the page
  was held) is BYTE-IDENTICAL. The register file is exonerated outright.

  The breakpoint itself then said more than the registers: OFF with ONE debug
  trap at that store - a run that never protects the page, never calls
  `VirtualProtect`, never touches the tracker; the handler only clears DR6 -
  diverges at 137 too (reproducible; the wrong machine differs by perturbation
  but the frame does not). So any exception delivered to that instruction is
  enough. Nothing miniBox does in the handler is the cause.

  **The bytes that carry it, named and repaired.** At the causal fault the
  guest's red zone [rsp-0x80, rsp-0x30) reads as zeros on Windows where Linux
  holds `LzmaDec_DecodeReal2`'s spills (`limit2` at -0x68, `bufLimit` at
  -0x50, ...). Restoring Linux's 128 red-zone bytes from inside the handler,
  once, at that trap, gives a machine BYTE-IDENTICAL to Linux for 200 frames
  (twice). Replaying those same 128 Windows bytes into the LINUX guest at the
  same fault makes Linux diverge at 137 with the same first symptom
  (`Sector Read miss FAD: 45166` - a failed hunk decode). Slices: the kernel's
  own records ([rsp-1832, rsp-416)) replayed alone change nothing; the red
  zone alone is the whole effect. The earlier Linux constant-fill controls
  filled from rsp-313 (later rsp-128) DOWN and so never touched this range;
  they were not wrong, they were aimed 128 bytes too low.

  **How the bytes get there, measured from three sides.** (1) Single-stepping
  the prologue: `mov %rdx,-0x50(%rsp)`, `mov %rdx,-0x68(%rsp)` and
  `mov %eax,-0x58(%rsp)` leave memory unchanged one instruction later, while
  `mov %r10,-0x10(%rsp)` and `mov %esi,-0x18(%rsp)` land - same rsp, same
  form, eight bytes apart across 0x36f05822140 = rsp-0x28. (2) A second
  thread spinning on the slots SEES each store land (0x4980 appears, cross-
  core) and then sees it put back to the value it had when the previous
  exception returned - before any vectored handler runs (an extra handler
  registered CALL_FIRST already reads the reverted value). (3) A marker written
  from the handler survives; the guest's later stores into the same lines do
  not. So: at every exception delivered while `rsp` = R, the bytes below R-0x28
  are overwritten with their content as of the previous exception's return, by
  the kernel or by ntdll's dispatch prologue - in this process. It does not
  happen in plain Windows programs (int3, data breakpoint, guard-page and
  restarted access violations; own stack, VirtualAlloc, section views; distinct
  values per leg), nor in a miniBox block with `rsp` inside it, nor with the
  TEB stack bounds pointed at that block, nor with the TEB bounds the blob
  installs (`StackBase = -1`, `StackLimit = 0` - noted here as a fact worth
  its own look), nor in the conformance guest under the real interop path.
  Removing the blob's gs:0x18 pointer or giving the guest a sane TEB range for
  the twenty instructions between two stores changes nothing.

  **Closed on the way**: not the JIT (the fault is in static LZMA code); not
  cross-core (pinned to one P-core or one E-core it diverges identically); not
  a mapping change (the window holds 409 `brk` calls and nothing else); not a
  stale cache line (`clflush` reveals nothing); not an interposed page (host
  stores to the line cost 1.6 cycles); not user-mode CET (off); no injected
  module (ntdll, kernel32, kernelbase, msvcrt, libminiboxhost only). Two of my
  own instruments lied and are recorded as such: nested exceptions taken with
  `rsp` = R put their context record exactly where the outer one sits and
  corrupt it (the "rule map" crash), so every nested-exception reading was
  void; and marker censuses that write at one exception's exit and read at the
  next's entry cannot see a restore-to-last-exit - that blindness hid the
  effect for two rounds and is worth a line in docs/gates.md.

  **What is still open**: WHICH component writes the old bytes back, and
  WHICH condition of this process (not reproduced by any probe so far)
  enables it. The instruments - data breakpoints, the sampler thread, the
  CALL_FIRST observer, single-step, red-zone repair/mark, TEB/fs knobs - are
  saved as one patch (`redzone-hunt-instruments.patch` in the session
  scratchpad) and were reverted; miniBox is clean and the gate is green.
  The repair is a proof, not a fix: a handler cannot know the 128 bytes the
  guest wanted. The candidate fixes are outside miniBox's handler - a guest
  toolchain built with `-mno-red-zone` (leaf functions stop keeping state
  below rsp, which is what the Windows ABI already assumes), or a change to
  how the guest is presented to Windows once the enabling condition is named.
  Neither ships without the condition.

  **The fix candidate, proved on this core alone** (2026-09-21, ninth pass,
  miniBox at 823639c - the reproduction is unchanged on it: same frame, same
  first symptom, same wrong machine). A second guest build of this core with
  `-mno-red-zone` added to `c_args` and `cpp_args` - a copy of the cross file
  (`build/guest-cross.ini` -> `build/guest-cross-nrz.ini`) and a second build
  directory (`meson setup build/meson-guest-nrz --cross-file
  build/guest-cross-nrz.ini -Dminibox_dir=... -Dmesa_guest_dir=...`), the
  shared toolchain untouched - is, over the full 1000 frames on Windows,
  BYTE-IDENTICAL to Linux with epochs on, byte-identical with epochs off, and
  the same guest on Linux is byte-identical to the original guest's Linux
  reference (so the flag changed the code, not the machine). The unflagged
  guest still parts at 137 on the same host build. `LzmaDec_DecodeReal2` now
  opens with `sub $0x78,%rsp` and keeps nothing below rsp; the binary's
  negative-rsp instructions fell from 3746 to 2312.

  What took the flag: every object meson-guest compiles - the core, its deps,
  libchdr and its `lzma-24.05` (the known victim), zstd (`HUF_decompress*`,
  gone from the census). What did not, because it is linked from archives:
  musl (`libc.a`), `libstdc++.a`, `libgcc`/`libgcc_eh`, miniBox's prebuilt
  `emulibc.c.o`, and the mesa guest archives (`libmesa_util.a`,
  `libgallium.a`, `libsoftpipe.a`, ...) - those own the 2312 that remain
  (`encodedxtcolorblockfaster`, `util_format_*`, `SHA1Transform`, Granite's
  ASTC tables). Any of them can still meet the same fault in a leaf; the
  1000-frame result says this game does not reach one in that window, not
  that none exists.

  The recompiler needs no change: `rec_x64.cpp` touches rsp only to reserve
  `STACK_ALIGN` around calls and to park it in `jmp_rsp`; nothing generated
  lives below rsp, and `xbyak_base.h`/`x64_regalloc.h` do not use rsp at all.

  **The enabling condition: two leads, both negative, measured, and stopped
  here as agreed.** (1) The interop blob presents the guest thread to Windows
  with `StackBase = -1`, `StackLimit = 0` for the whole guest run (its entry
  path, at blob offset 0x23b). Patched at runtime to install the guest stack's
  real bounds (`0x36f05723000..0x36f05823000`; verified from inside the first
  guest fault, where the TEB then reads exactly that), the original guest runs
  1000 frames healthy and still parts at 137. (2) A plain Windows process
  carrying the guest's FS base (`wrfsbase 0x36f01dc0a38`) across each
  exception, distinct value per leg, keeps every byte below rsp. Whatever
  enables the rewrite in this process is neither of those two things on their
  own; the knob for (1) is saved with the instruments (`teb-real-stack-knob.patch`).

  Still worth knowing, for whoever picks this up: the blob's `-1/0` TEB bounds
  are a fact about how every guest thread is presented to Windows, and
  ntdll's dispatch demonstrably reads them (setting them to a range that
  excludes the live rsp made ntdll walk pages toward it and fall off the
  block). It did not explain this bug; it may explain something else.

  **SHIPPED (2026-09-21, tenth pass): cpu=jit is no longer Linux-only.** Sergio
  took the toolchain fix rather than the per-core one, so it lands in miniBox's
  shared guest toolchain and sysroot, not in this repository: `-mno-red-zone`
  in the `*cc1` entry of the musl-gcc specs that every core's guest compile
  passes through, in musl's own CFLAGS and the libstdc++ build flags, and in
  the exported guest cflags and cross-file template. Two hand-written waterbox
  routines that used the red zone on purpose were changed to push a scratch
  word (`fenv.s`, `exp2l.s`). miniBox `check-wbx.sh` - which this repository's
  `build-package.sh` already runs on `core.wbx` - now refuses any guest image
  that keeps something below rsp. See miniBox `docs/RED-ZONE.md`.

  On the fully flagged guest (core, sysroot and the mesa archives), 1000
  frames of Prince of Persia: Arabian Nights with `cpu=jit`:

  | run | result |
  |---|---|
  | Windows, greenzone ON | byte-identical to Linux |
  | Windows, greenzone off | byte-identical to Linux |
  | Linux, flagged vs unflagged reference | byte-identical - the machine does not depend on frame layout |
  | Windows, UNFLAGGED guest, greenzone ON (control) | still parts at frame 137 |

  The cost is not measurable here: 1000 frames three times each, unflagged
  55.64 / 55.67 / 55.50 s against flagged 55.59 / 55.33 / 55.91 s, means 0.01 s
  apart and inside either spread. The image grew 92 KB on 94 MB.

  **What this does and does not license.** It is proved on ONE game for 1000
  frames, on this machine, with the software renderer. The arcade legs, the
  disc collection and the GPU renderer have NOT been re-run on the flagged
  build - that is the gate's job on the next full run, and until then "jit
  works on Windows" is a claim about Prince of Persia and not about the core.
  The mechanism itself is unchanged and still only half explained: the flag
  removes the exposure (guest code no longer keeps anything below rsp), it
  does not name the component that rewrites those bytes or the condition that
  enables it. Anyone resuming that hunt starts from the two instrument patches
  named above.

  Also repaired on the way, because rebuilding the guest exposed it: the mesa
  guest archives could not be built from a clean configure at all - musl ships
  no kernel uapi headers, and mesa's pkg-config was finding the host's libdrm.
  Both are fixed in `waterbox/setup-mesa.sh`; neither is related to the red
  zone, and both were latent for as long as the old archives were reused.

  Still unexplained, and deliberately not smoothed over: frames 173 and 179 are
  NOT busy frames - they sit in a region making one syscall each - so "the next
  busy frame" explains 137 and does not explain the rest of the event table.

  **Do not read "the interpreter is fine" as "the interpreter is safe."** The
  caveat as it stands: it may only mean the interpreter's Dreamcast never
  reaches the fragile moment in the frames tested. The implicated code - the
  CHD/LZMA decompressor in the brk heap - is shared by both settings, so the
  recompiler may be a trigger rather than the subject.

  **A smaller host difference, separately.** Under jit with the greenzone off,
  Linux and Windows part at frame 1,550 in 28 bytes at `0x8C2B3AE2`: a fragment
  of MPEG program-stream data read off the disc (`00 00 01 BA` pack header,
  `00 00 01 E0` video PES), present on Linux and zero on Windows. The picture
  is unaffected for the whole 2,500-frame run, so it is a savestate-identity
  problem rather than a visible one, and it has not been explained.

  **The %fs hypothesis is ruled down, not out.** miniBox warns on every Windows
  run that the OS does not keep the guest's `%fs`. It cannot be a source of
  SILENT wrong reads here: the guest's entire TLS block is 0x30 bytes and every
  variable in it sits at a negative offset from the thread pointer, so a read
  with `%fs` at 0 lands within 0x30 bytes of address zero and FAULTS, which
  miniBox catches, repairs and retries. A silent wrong read would need a
  valid-but-wrong base, and the base it loses to is 0. The bytes that actually
  differ are disc data, which is not TLS-shaped.

  **The other hole in patch 0012 is still open**, and has no witness:
  `WriteMemBlock_nommu_sq` writes 32 bytes through a raw `GetMemPtr` for every
  store-queue flush to system RAM, and tells the block manager nothing either.
  It is the same defect and the same one-line shape of fix; what is missing is a
  program or a disc that shows it, and shipping a fix nothing has been seen to
  need is how docs/gates.md's last entry was written.

  **And the harness was lying.** `run-wbx` called `FrameAdvance` 20,000 times
  into a machine that had died at 4,200 - a dead guest returns 0 from every
  call and runs nothing (miniBox `wbx_get_death`) - then printed a full set of
  digests as though the run had happened. That is docs/gates.md C exactly, and
  every leg in this gate stands on that loop. It now asks after every frame and
  stops with "the machine died: <why>" and exit 3. Proved by running it against
  the disc that dies: before, `frames=20000` and a digest block; after, no
  digests at all and exit 3.

- **2026-09-19** Internal resolution and texture filtering, for the OpenGL
  renderers (chimera#102). Both are picture settings and the gate says so:
  `picture:onlyThePicture` runs triangle.elf at 1x, 2x and 3x and at both
  forced filters, and requires System RAM, VRAM, sound RAM, the flash, the
  audio and the lag count to come back byte for byte identical while the three
  scales draw three different frames at exactly 640x480, 1280x960 and
  1920x1440. That is not a courtesy of the renderer; upstream refuses to
  upscale a frame the machine will read. `getScaledFramebufferSize`
  (transform_matrix.cpp) upscales a render-to-texture pass only while
  `RenderToTextureBuffer` is off - the case where the result never reaches
  video memory - and `EmulateFramebuffer`, which writes every frame back to
  video memory, disables upscaling outright. Flycast turns both of those on by
  product id for the games that read their own picture (Silent Scope, Cosmic
  Smash, Densha de Go! 2 and the rest), so those games draw at 1x whatever the
  setting says. The filter is a sampler state and reaches video memory only
  through that same copy, so on those titles alone it is part of the machine,
  and the declaration says so rather than pretending otherwise.
  The declared buffer grew from 640x640 to 1920x1920 and the guest's frame
  buffer with it, because the readback used to CROP anything above 640x480 to
  640x480. That capacity is what the host reserves; a savestate carries only
  the pages that were written, so a project at 1x costs what it always did.
  Neither setting does anything under the reference rasteriser, which draws the
  machine's own 640x480 and samples the way the PVR does - the first sentence
  of each description says so. What the leg does not witness is the filter
  changing a picture, because nothing here draws a texture yet (see What
  remains); its half of the leg is the machine half. Sandbox only: the OpenGL
  renderer needs the guest Mesa, so the native reference would draw 640x480
  whatever it was told.

- **2026-09-20** Colours in the software renderer, settled on real discs.
  The YUV packer (above) is RIGHT and now proven: Donald Duck - Goin'
  Quackers opens on a full-screen YUV movie (one textured quad a frame,
  renders 19 to 1435), and frame 1500 is a warm orange scene with the fix and
  a blue-cyan one without it - chimera#90's "a yellow sky turned blue", on a
  disc. The paletted lookup (above) is the opposite: it was never broken and
  the fix broke it, which Street Fighter Zero 3's sprites showed at once. Both
  halves now have a machine-free leg in `test-texfmt` (20 checks), and
  Re-Volt - which uses neither format - stays byte-identical throughout.

- **2026-09-19** M6: the arcade boards. See the milestone for what shipped;
  the numbers: SFZ3 Upper 3600 frames in 148 s natively (interpreter, software
  renderer - 24 fps, a third of real time; `cpu=jit` is the setting for
  speed), 1800 frames native == sandbox, 44 gate legs green with the arcade
  ones on, 5 frontend legs. The bios sets in hand: naomi.zip, naomi2.zip,
  awbios.zip. Games in hand that are NOT in a form Flycast takes: a TOSEC
  GD-ROM cue/bin without its security-PIC zip (Shikigami no Shiro II), and a
  Dreamcast conversion of an Atomiswave game (Ranger Mission .chd) - the
  first needs `shikgam2.zip`, the second is a Dreamcast disc.

- **2026-09-20** The three boards, on games, at last. Everything the arcade
  work had to take on trust ran:
  - **Atomiswave**: Dolphin Blue (`dolphin.zip` + `awbios.zip`) boots to its
    attract mode in colour by frame 5400. First game the third board has ever
    run. Its bios is slower than the NAOMI's - still on its own logo at 600
    frames, 2% lit - and does not read the panel switches until around 2000,
    so the gate's Test leg gets 3200 frames for this board instead of the
    600 the others need. That is the whole reason `arcade_legs` takes a panel
    frame count.
  - **GD-ROM, and rotation**: Ikaruga (`ikaruga.zip`, 16 KB of security PIC,
    plus `gdl-0010.chd` flat beside it) reaches its own brightness-adjustment
    screen. The board reads `vertical 2` out of the game's header, writes
    "EEPROM: vertical monitor orientation", and the readback comes out
    480x640 the right way up. The flat disc lookup (patch 0016) is what makes
    it work: Flycast first asks for `ikaruga/gdl-0010.chd`, a folder a
    project does not have, and the fallback finds the disc beside the zip.
  - **A clone resolves to its parent**: the merged set in hand carries
    `epr-23524.ic22`, which belongs to `deathcoxo`, not to `deathcox` (whose
    own rom is `dcox_us.ic22`). Named `deathcox.zip` nothing boots; named
    `deathcoxo.zip` Death Crimson OX reaches "PRESS START BUTTON / FREE PLAY".
    A merged zip is named for the SET inside it, not for the parent.
  - Gate with all three folders set: see the milestone line below.

- **2026-09-11** The software renderer is the default. Asked for: the hardware
  path has been unstable in use, and a Dreamcast does not need it. skmp's
  rasteriser runs entirely inside the sandbox, so the picture is the machine's
  rather than a driver's - Re-Volt at frame 1500 is byte-identical run to run
  in both the picture and System RAM, and the RAM is the same digest the GPU
  runs produced, so the machine does not notice which renderer drew. The cost
  is about half the speed: 1500 frames drawing every one of them is 28s here
  against 15s on a GTX 1060, which is still comfortably faster than real time.
  `opengl-hw` is still there for anyone who wants it.

- **2026-09-11** Turbo was skipping the wrong half, and it cost a whole screen.
  Patch 0010 returns from `OpenGLRenderer::Render` before the pass that reaches
  a screen, which is right for a renderer that composes each frame out of the
  machine - and wrong for this one, whose picture lives on the far side of the
  GPU bridge and stays there. Re-Volt paints its title screen once around frame
  1350 and then leaves it alone; a seek to frame 1500 showed the SEGA licence
  screen, 72.60% of the picture different, and drawing the last 1, 2, 4, 8, 30,
  60 or 120 frames first changed nothing - only 300, far enough back to include
  the frame that painted it. System RAM, VRAM and sound RAM were byte-identical
  throughout: the machine was never wrong, only the picture. The package now
  declares `video.drawEveryFrame`, so Chimera's engine never sends
  `SetRenderingEnabled(0)` and turbo skips the readback alone. It costs
  essentially nothing - 1500 frames on a GTX 1060: 14.8s turbo, 15.0s drawing,
  17.5s drawing AND reading back, because the 1.2 MB `glReadPixels` across the
  bridge was always the expensive part. Three rewinds now land byte-identical.
  Also measured, on the same hardware: Re-Volt and the 240p Suite are
  deterministic run to run and across a rewind in every memory domain.

- **2026-08-30** Four ports, and a device setting for each. `port1`..`port4`
  take none, gamepad, arcadeStick, twinStick, xl, mouse or lightGun; the
  declared controls are the union of all of them, per player, because the
  control list is static and cannot follow the settings. The 240p Suite reports
  all four ports and names each device, a twin stick's second d-pad exists
  where a controller's does not, and every connected controller gets one memory
  card. THE MOVIE FORMAT CHANGED: every column is now `P1 A` rather than `A`.
  The Dreamcast keyboard is the one thing left out - ~104 keys on each of four
  ports would more than triple every Dreamcast movie's input log for a device a
  handful of games use.
- **2026-08-30** The analog triggers reach the machine (github #10). The 240p
  Test Suite joined the repository (tests/own, GPLv2, addendum in LICENSE) and
  is now a gate leg: the suite's own Controller Test prints the value each
  trigger carries, which is a witness this repository did not write. Unreal
  Tournament starts its match on the right trigger, from a savestate, through
  the engine. The suite also caught a 320x240 picture being copied 640 wide -
  that one was Chimera's engine, not this core.
- **2026-08-30** A frame is one video field. The boundary moved from the game
  presenting to the hardware's vblank (patches/0011), which is what the pitch
  and speed were wandering with; `<name>:audioSteady` holds it, and the gate is
  33 green. Street Fighter Zero 3 is byte-identical native and sandboxed over
  900 frames, which is the first time a real game has been compared here.
- **2026-08-27** Feasibility settled (this document). Repo created, upstream
  pinned at `c3763d8`. Headless CMake configure proven; the headless BUILD gets
  as far as the two findings above, which is the M1 starting line.
- **2026-08-27** M5 done: the package loads in Chimera, its settings reach the
  machine, and its bindings become the frontend's defaults.
- **2026-08-27** M4 done: a GD-ROM this repository builds from scratch boots
  through the HLE bios, memory cards leave through the save-data channel, and
  the machine stopped taking its identity from the host.
- **2026-08-27** M3 done: a red triangle, drawn by software, identical in the
  sandbox and out. Flycast can draw without a GPU for the first time.
- **2026-08-27** M2 done: the machine reads its controller over the maple bus,
  lag detection works, and VRAM and sound RAM joined system RAM as domains.
- **2026-08-27** M1 done: a Dreamcast runs inside the sandbox, byte-identical
  to the native reference, savestates included. No patch was needed for the
  renderer after all - upstream's own `NO_REND` selects the renderer that draws
  nothing - so the patch set is one file: the log listener that opens a socket.

## 2026-10-21: the arcade panel's Coin beside Start (chimera#337)

The arcade boards' panel listed Coin after the eight buttons; it is now right
after Start, in waterbox.config and in the core's ARC_ enum, which is the
order the wire goes by. A project made before keeps its own column order.
The gate's new `package:arcade-order` (`waterbox/tests/check-arcade-order.py`)
holds the two lists to each other for every arcade machine and player; with
the old enum it failed. The gate's `disc:columns` read the recorded movie's
first line, which is now its `[Input]` header, and failed though the drive's
controls were there; it reads the first entry now.

Measured: the gate passes, 66 of 66 run, with the NAOMI (SFZ3) and NAOMI 2
(Virtua Fighter 4) content from the owner's folder, 7 skipped (Dreamcast
discs); the frontend tests pass but for `arcade:frontend`, which fails the
same way on the commit before this one (System RAM after 600 idle frames
differs from the native run's), so it is older than this change and is
followed up on its own. A coin pressed during the attract changed the
machine but showed nothing on screen by frame 4600.

## The GL names a state holds (chimera#367, 2026-10-24)

Built against miniBox 96762cf and later, whose generated GL wrappers keep
the highest name of each kind the driver has given the guest in the guest's
own memory, so every state holds it. After a load Chimera keeps every number
up to those marks from new objects, which covers a state taken by another
process too, such as a project opened again with its greenzone read back
from disk. Before, a rebuild deleting an object by its old number could
delete one it had just made (Dolphin's vertex arrays drew a grey screen
black). Nothing in this core's own code changed: its build generates the
wrappers from miniBox, so this note is the commit that rebuilds it. A test
runner's host half answers the new opcode with nothing (miniBox b7bc1a2).

## 2026-12-11: a state stored during a Turbo seek holds the frame's picture (Chimera's turbo states check)

Chimera's Turbo seek runs frames without reading the picture out and stores
states on the way. Such a state must be the same bytes as one stored after
the same frames read out, or TAStudio's state history check reports it as
bad. The picture handed out (`g_video`) is in a state and was written only
when Chimera read it, so with the software renderer a state stored during
a seek held an older picture than one stored while playing: 1,232,896
bytes apart at every frame.

`g_video` stays in the state: under opengl-hw and vulkan-hw it is the
picture a load hands out, and the gate's `gl:picture-after-load` and
`vk:picture-after-load` control runs rely on it (made `ECL_INVISIBLE` on a
first try, both failed). Instead `StateSaving` copies the reference
rasteriser's frame into it, as it already did for Vulkan, so a state holds
its own frame's picture whether the frame was shown or not. The rows a
vertical arcade game is turned through are scratch now in no state
(`g_turned`); they were a vector made on the first frame read out.

The owner decided that every core's test script runs Chimera's check for
this (user-decided, 2026-12-10). `run-frontend.sh` (`turbo-states`)
records 300 frames of `triangle.elf` with nothing pressed and runs
`chimera-run --check-turbo-states 100,200,300` on them with the default
software renderer: the same at all three frames, about 4 s for the check's
four runs. Before the change it named `g_video`; with the copy in
`StateSaving` taken out again, broken on purpose, it named `g_video` again.
A state at frame 299 with every frame drawn is 3,962,764 bytes either way.

Not fixed, and not in the test: with the OpenGL renderers (opengl,
opengl-hw) and vulkan-hw, reading the picture out changes more than
`g_video`. In new processes, one drawing every frame and one drawing none,
the states at frame 200 differ in 509,513 bytes (opengl), 416,985
(opengl-hw) and 384,150 (vulkan-hw), where two drawing runs differ in 0, 8
and 15: the heap and Mesa's state change when a picture is read back
(`GetVideoBgra`'s `rgb`, `glcache`, `mal`), and so does patch 0020's kept
frame (`s_chimera_frame_pixels`). Those renderers need the picture read
out on every frame, or read out without touching the heap; that is left
for a decision. The check itself also fails under `--gpu` for a reason
that is not the picture: each of its runs starts from a load, and after a
load the GPU bridge hands out new GL object numbers (`g_name_marks`).

## 2026-12-12: the OpenGL and Vulkan renderers read the picture out on every frame

What the section above left for a decision was decided by Chimera's owner on
2026-12-11 for the cores that draw on the GPU: draw always, and let Turbo
skip only the copy out. Under opengl, opengl-hw and vulkan-hw the core now
reads the picture out of the renderer (`GetVideoBgra`) at the end of every
frame, and when the frontend asks for it on that frame it gets that one
(`g_glFetched`, in the state, cleared at the start of each frame). A Turbo
seek skips only the frontend's own copy of `g_video`. `g_video` stays in
the state and `StateSaving` still fills it.

That changes what the gate's `gl:picture-after-load` and
`vk:picture-after-load` controls see. Their control run leaves the core
untold that a state is coming (`CHIMERA_NO_STATE_SAVING=1`) on frames
nobody asked a picture of, and the frame drawn once used to NOT come back
from a load. Now the core has read that frame itself, so it is in every
state and comes back told or untold. Both legs now require the untold run
to come back exactly too: that is what proves the read on every frame,
and with main's package it does not come back (0 of 6).

These kept a state different after each load of the same state,
whatever was drawn:

- the GL context's number (`s_chimera_gl_context`, patch 0015) and the
  Vulkan device's handle (`g_vkDevice`) are now `ECL_INVISIBLE`: Chimera
  gives a new one after every load. Out of the state they still hold the
  one from before the load, which is never the new one, so the renderer is
  made again as before.
- patch 0015's log line when it rebuilds the renderer printed both context
  numbers; the text stayed behind on the stack, which a state holds. It no
  longer prints them.

**Measured** with Chimera's check (`chimera-run --gpu
--check-turbo-states 100,200,300`) on 300 recorded frames of `triangle.elf`
with nothing pressed, on jaffanator01 (chimera-dev, Chimera 99aae0d5,
llvmpipe and lavapipe from Mesa 25.2.8: software GL and Vulkan, no real
card).

| Renderer | main (77dbf41) | this change |
|---|---|---|
| opengl | differs: 3,425,338 bytes in 642 places (`glcache`, `GetVideoBgra::rgb`, `g_video`, `mal`, ...) | the same (states of 13,109,132 bytes) |
| opengl-hw | differs: 3,387,912 bytes in 12 places (`g_name_marks`, `glcache`, `s_chimera_frame_pixels`, `s_chimera_gl_context`, ...) | the same (3,667,852 bytes) |
| vulkan-hw | differs: 8,689,609 bytes in 82,398 places (`g_vkDevice`, `mal`, ...) | differs: 36 bytes in 9 places, as two drawn runs do (below) |
| software | the same (3,962,764 bytes) | the same |

Time for the 300 frames (a whole `chimera-run`, `--gpu`), main's package
and this one run one after the other, three rounds, on a machine shared
with other jobs:

| Renderer | Turbo, main | Turbo, this change | drawn, main | drawn, this change |
|---|---|---|---|---|
| opengl | 3.23 to 3.27 s | 13.7 to 14.0 s | 13.9 to 14.1 s | 13.7 to 14.2 s |
| opengl-hw | 2.93 to 3.03 s | 3.16 to 3.42 s | 3.20 to 3.36 s | 3.18 to 3.19 s |
| vulkan-hw | 6.53 to 6.66 s | 7.41 to 7.92 s | 7.20 to 8.07 s | 7.47 to 8.04 s |

The cost is under opengl: Mesa inside the sandbox reads a picture back in
about 35 ms, and that is now paid on every frame, so a Turbo seek there
runs at the speed of playing, about four times slower than before. On the
bridge the read costs about 1 ms a frame under opengl-hw and 3 to 4 ms
under vulkan-hw.

Not fixed: under vulkan-hw two runs that BOTH draw every frame, each after a
load of the same state, still differ in 36 bytes, nine 4-byte values about
0x140 bytes apart in the heap, with values such as 0x15ca631fcd against
0x15c9af476e. They look like a time on the host (about 94 seconds in
nanoseconds) reaching the guest through the Vulkan bridge; where was not
found. It is not caused by Turbo, so `run-frontend.sh` does not run the
check under vulkan-hw.

`run-frontend.sh` runs the check under opengl (no `--gpu`, Mesa is inside
the sandbox) and opengl-hw (`--gpu`; SKIP where the computer gives the
bridge no GL context). With main's package installed, broken on purpose,
both failed, naming `glcache` and `g_name_marks`.

With this change, RAM and the last picture after 300 frames are the same
straight, with a state history every 100 frames and after one rewind to
frame 150, under opengl, opengl-hw and vulkan-hw. After a load of frame
150's state in a new process the picture is the same. (This said that
System RAM then differed in 3 bytes. That run played one frame too many:
see the next section.)

## 2026-12-12: an allocation record holds no stack bytes (vulkan-hw's turbo states)

What the section above left under vulkan-hw: two runs that both draw every
frame, each after a load of the same state, differed in 36 bytes, nine
4-byte values. They looked like a time on the host. Chimera 414da0c9
(Chimera #810 and #811, miniBox #24 and #25) now keeps the host's values out
of guest memory: the padding the Vulkan driver wrote, the memory budget,
the fault trampoline's frame. With this core built again against it, the
check still found the same 36 bytes in 9 places, at frames 100, 200 and
300. A copy of `chimera-run` with more ways to compare showed that two runs
from power-on in two processes, with no load, store the same state (0 bytes
apart at frames 100 and 300), and that two drawn runs after a load differ in
the same 36 bytes as a drawn and an undrawn one. So the bytes are not
Turbo's and not the host's: they depend on what ran before the load.

What they are: each is the 4 bytes after `memoryType` in a
`VmaAllocationInfo`, the padding before the 8-byte `deviceMemory`, in an
`Allocation` (`core/rend/vulkan/vmallocator.h`) that the renderer makes
again after a load, one for each of nine buffers. VMA fills that struct
member by member and never writes those 4 bytes, and the struct is copied
onto the heap, so the 4 bytes held whatever a stack held there before. The
guest's stacks are in no state, so after a load they hold what ran before
it. (The low half of `deviceMemory` beside them, `0x15`, made the pair read
as one number of about 90 GB.)

Patch 0022: `Allocation` writes its copy member by member over zeros every
time it is written (made, moved, or swapped in a move assignment). Zeroing
the struct before VMA fills it was tried first and was not enough: the
bytes still differed, because the constructor takes the struct by value and
a copy on the way can leave the padding out.

Measured on jaffanator01 (chimera-dev, Chimera 414da0c9, llvmpipe and
lavapipe from Mesa 25.2.8; no real card), `chimera-run --check-turbo-states
100,200,300` on 300 recorded frames of `triangle.elf` with nothing pressed:

| Renderer | before (928d9b0) | with 0022 |
|---|---|---|
| vulkan-hw (`--gpu`) | differs: 36 bytes in 9 places | the same (states of 25,888,654 bytes) |
| opengl-hw (`--gpu`) | the same | the same (3,667,854 bytes) |
| opengl | the same | the same (13,076,366 bytes) |
| software | the same | the same (3,962,766 bytes) |

The vulkan-hw check: 4 runs of 300 frames in 7.7 s.

`run-frontend.sh` now runs the check under vulkan-hw too
(`turbo-states:vulkan-hw`, `--gpu`). It says SKIP on a computer with no
Vulkan, and fails when the core was not handed a Vulkan device, since a
check of a renderer that never ran proves nothing. The workflow's frontend
job now installs Mesa's software OpenGL and Vulkan (`libegl-mesa0
libgl1-mesa-dri libvulkan1 mesa-vulkan-drivers`), as chimera-core-rpcs3's
does, so the test runs there on lavapipe.

Also tested with patch 0022:

- The new test broken on purpose: `run-frontend.sh` with the package built
  without 0022 failed `turbo-states:vulkan-hw` ("frame 100: differs: 36
  bytes of memory in 9 places") and passed the other three.
- RAM and the picture after 300 frames under vulkan-hw are the same
  straight and after one rewind to frame 150 in the same process.
- `run-gate.sh` with `CHIMERA_ROOT` set (its `vk:` tests ran): 55 ok,
  0 failed, 9 skipped (discs and arcade content). `run-frontend.sh`: 7 ok,
  0 failed, 2 skipped (arcade content). Chimera's test-packages: 0 failed.

A state loaded in a new process: `chimera-run --save-state-file
150=<file>` stores the state after frame 150 counted from 0, that is after
151 frames, so a run from it plays 149 frames to reach the straight run's
300. Played that way, System RAM and the picture are the same as the
straight run's, under software and under vulkan-hw. Played 150 frames, one
too many, System RAM differs in 3 bytes (0x11000 to 0x11002), which is what
the section above reported.

Not proved: a real graphics card, and any game; only `triangle.elf` was
checked.

## Dead-name reclamation verified against miniBox live-name bitsets (2026-12-16)

Built against miniBox `c655054` and Chimera `fc46f70d` (PR #845), which
keeps live OpenGL name bitsets in guest memory and returns deleted names up
to each kind's mark. No changes to Flycast's own code were needed because its
context rebuild (`Term()` and `glcache.Reset()`) already deletes its live
OpenGL objects before creating new ones; the +32 textures, +1 framebuffer,
+1 renderbuffer, and +2 programs per load seen before were reclaimed holes
from temporary test and shader names.

**Tested** on Linux x86-64:

- **NVIDIA GeForce GTX 1060 6GB, 100 chained savestate loads (30 drawn
  frames each) after frame 900 on a Dreamcast test disc (`240pSuite.cdi`):**
  all six active OpenGL name kinds stayed completely flat from load 2 to
  load 100 (`texture=30`, `buffer=7`, `framebuffer=1` after 2 on load 1,
  `renderbuffer=1`, `vertexarray=2`, `program=8`; `reserveNames` mean
  0.023 ms, max 0.027 ms).
- **Pixel check (post-load settle probe):** 0.00% of pixels differed across
  20 drawn frames after load, and frames 1..4 matched the prior published
  package bit-for-bit.
- **Test scripts:** `test-packages` passed 28/28 (0 failed);
  `waterbox/tests/run-frontend.sh` passed 7 ok, 0 failed, 2 skipped (arcade
  content); `waterbox/run-gate.sh` passed 55 ok, 0 failed, 9 skipped
  (commercial disc and arcade tests skipped without external content).

**Not proved.** External commercial Dreamcast discs and arcade boards were
not run, and Windows and macOS were not run.
