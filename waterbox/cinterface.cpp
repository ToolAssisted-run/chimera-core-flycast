/* cinterface.cpp - Flycast behind the chimera guest ABI.
 *
 * Unlike every other core here, this one does not drive an upstream libretro
 * shell. Flycast's shell/libretro exists to serve RetroArch: GPU contexts,
 * option menus, threaded rendering, a UI. What a frontend actually needs is
 * underneath it, in core/emulator.h, and it is already the right shape:
 *
 *     init() -> loadGame(path) -> start() -> run() [one frame] -> term()
 *
 * So this file drives Emulator directly. The parts a sandbox cannot have -
 * a GPU, threads, sockets, a clock - are absent from the build rather than
 * disabled at runtime (see waterbox/sources.sh), and the few places upstream
 * insists on them are answered by patches/.
 *
 * M1 SCOPE: the machine runs and is identical native and sandboxed. It draws
 * NOTHING: Flycast has no software renderer, and porting one is its own
 * milestone (docs/PLAN.md). GetVideoBgra therefore hands back a blank frame of
 * the right size, and the gate compares memory and audio, not pixels.
 *
 * This file compiles IDENTICALLY for the guest (miniBox emulibc) and for the
 * native reference build (native-shim/emulibc.h), which is what makes the
 * equivalence gate a real proof.
 */
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <emulibc.h>
#include <waterbox_settings.h>
#include <waterbox_slots.h>

#include "types.h"
#include "emulator.h"
#include "cfg/option.h"
#include "cfg/cfg.h"
#include "hw/maple/maple_devs.h"

/* this core's windows in Chimera's Emulator menu: miniBox's ready-made Export
 * Save Data, built on its exports (Chimera has no tool of its own for a core,
 * Chimera issue 610) */
#define WBX_WINDOWS_IMPLEMENTATION
#include <waterbox_windows.h>
#if defined(CHIMERA_GUEST_GL)
#include "hw/pvr/Renderer_if.h"
/* At FILE scope on purpose: a declaration inside an ECL_EXPORT function body
 * inherits that function's C linkage, and these are defined as C++ in
 * waterbox/gl-osmesa.cpp. That mismatch has cost this project an afternoon
 * twice now. */
bool chimera_gl_start_osmesa();
bool chimera_gl_start_bridged();
void chimera_gl_bridge_offer(uint64_t (*bridge)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t));
bool chimera_gl_bridge_offered();

/* Whether an OpenGL renderer came up, either way. Asked by Renderer_if.cpp
 * when it picks a renderer and by the ABI when it goes looking for the
 * picture. Lives here rather than beside either context because only this file
 * knows which one was asked for. */
static bool g_glUp;
bool chimera_gl_available() { return g_glUp; }
/* g_video holds this frame's picture, read out at the end of the frame
 * (FrameAdvance), on the OpenGL and Vulkan renderers. In a state, as g_video
 * is: after a load it says g_video is the picture the state brought. */
static bool g_glFetched;

/* The Renderer setting's "vulkan-hw" (chimera issue 248): Flycast's Vulkan
 * renderer on the Vulkan device Chimera hands the core. waterbox/vk-frontend.cpp
 * has the device, the context and the rebuild after a load; this file decides
 * when. g_vkDevice is the device the renderer's objects were made on - in
 * emulated memory, so that a load brings back the value the state was made
 * under - and g_vkStateLoaded is set after every load and read at the head of
 * the next frame. */
static bool g_vkUp;
bool chimera_vk_renderer() { return g_vkUp; }
#if defined(CHIMERA_GUEST_VK)
extern "C" {
void chimera_vk_bridge_offer(uint64_t addr);
int chimera_vk_bridge_offered(void);
int chimera_vk_start(void);
uint64_t chimera_vk_device_now(void);
int chimera_vk_rebuild(void);
void chimera_vk_frame_taken(void);
}
/* g_vkDevice is in no state (ECL_INVISIBLE). Chimera names a new device after
 * every load, so a state holding it was different after each load of the same
 * state, and Chimera's turbo states check could not pass on vulkan-hw. After
 * a load it still names the device from before the load, never the new one;
 * in a fresh process it is 0 and g_vkStateLoaded is set: the renderer is made
 * again either way. */
ECL_INVISIBLE static uint64_t g_vkDevice;
static bool g_vkStateLoaded;
/* The picture across a load (StateSaving, GetVideoBgra): g_vkFetched says
 * g_video already holds this frame's picture. Both are in emulated memory, so
 * a load brings them back. */
bool chimera_vk_show_pending_frame();
static bool g_vkFetched;

static void ChimeraCheckVulkanDevice()
{
	if (!g_vkUp)
		return;
	const bool afterLoad = g_vkStateLoaded;
	g_vkStateLoaded = false;
	const uint64_t live = chimera_vk_device_now();
	/* 0 is "cannot tell", and a renderer that cannot tell assumes nothing moved */
	if (live == 0)
		return;
	if (live != g_vkDevice && (g_vkDevice != 0 || afterLoad))
	{
		if (!chimera_vk_rebuild())
			fprintf(stderr, "chimera: the Vulkan renderer could not be made again after a load\n");
	}
	g_vkDevice = live;
}
#endif
#endif
#include "hw/maple/maple_cfg.h"
#include "hw/maple/maple_if.h"
#include "imgread/common.h"   /* gdr::openLid, gdr::insertDisk - the lid */
#include "hw/mem/addrspace.h"
#include "hw/sh4/sh4_mem.h"
#include "hw/aica/aica_if.h"
#include "hw/pvr/pvr_mem.h"
#include "hw/flashrom/nvmem.h"
#include "hw/pvr/Renderer_if.h"
#include "hw/naomi/naomi_cart.h"
#include "hw/naomi/naomi_roms.h"
#include "log/LogManager.h"
#include "stdclass.h"

/* ---------------------------------------------------------------------------
 * What the frontend sees. A Dreamcast frame is 640x480 at 59.94Hz; M1 hands
 * back a blank one of that size so the frontend has something coherent to show
 * and the gate has a stable shape to hash.
 */
#define DC_WIDTH 640
#define DC_HEIGHT 480
/* How far above the machine's own 640x480 the OpenGL renderers may be asked to
 * draw (the internalResolution setting). The buffer is declared for the largest
 * of those, and costs a project that draws at 1x nothing: a savestate carries
 * only the pages that were WRITTEN (miniBox docs/MACHINE-SPEC.md), and the rows
 * beyond the frame are never touched. waterbox.config's video.width/height must
 * match DC_WIDTH * MAX_SCALE, because the host clamps the live size to them. */
#define MAX_SCALE 3
/* the buffer holds a frame either way up: a vertical arcade game is turned in
 * GetVideoBgra and comes out 480x640 (3x: 1440x1920) */
#define VIDEO_CAPACITY (DC_WIDTH * MAX_SCALE * DC_WIDTH * MAX_SCALE)
#define MAX_SAMPLES 8192

/* A text a person reads is a key of languages/en.json, each of its
 * arguments after a TEXT_ARG (chimera docs/translations.md). TEXT_ARG is a
 * string of its own so the byte after it is never read as more of its hex. */
#define TEXT_ARG "\x1f"

static char g_loadError[512];
static uint32_t g_video[VIDEO_CAPACITY];
/* The rows a vertical arcade game's picture is turned through
 * (RotateForCabinet): scratch, in no savestate. It was a vector made on the
 * first frame read out, so a Turbo seek, which reads none, left the heap
 * another shape than playing did. */
ECL_INVISIBLE static uint32_t g_turned[VIDEO_CAPACITY];
/* the internalResolution setting, as a multiplier: 1 unless a GL renderer came
 * up and the project asked for more. The software rasteriser cannot draw above
 * native, so it leaves this at 1 whatever the setting says. */
static int g_videoScale = 1;

/* The translucent list sorted per pixel by the reference rasteriser rather
 * than per triangle on the CPU (transparentSorting perPixel; patch 0019 reads
 * it in ta_vtx.cpp). */
int chimera_per_pixel_sort = 0;
/* the rotation setting: turn a vertical arcade game's frame (see RotateForCabinet) */
static bool g_rotateForCabinet;
/* waterbox/zip-archive.cpp: why the last archive would not open */
extern "C" const char *chimera_archive_last_error(void);
static void RegisterArcadeSaves();
static int g_videoWidth = DC_WIDTH;
static int g_videoHeight = DC_HEIGHT;
static int16_t g_soundOut[MAX_SAMPLES * 2];
static int g_nsamples;
static int g_inputRead;
static bool g_loaded;

/* Turbo. Both renderers read this: the software one (waterbox/refsw-renderer.cpp)
 * leaves its tiles unrasterised, and Flycast's own OpenGL one (patches/0010)
 * skips the pass that would have reached a screen. A render-to-texture pass is
 * never skipped by either, because that one writes back into video memory and
 * the game reads it.
 *
 * extern "C" and not static because the patched upstream file names it.
 * ECL_INVISIBLE because it is the frontend's policy for the moment, not part of
 * the machine: a state saved while fast-forwarding must not put the machine
 * back into it when it is loaded to be looked at. */
extern "C" { ECL_INVISIBLE int chimera_render_enabled = 1; }

/* Set by StateLoaded below and read by the GL renderer's context check
 * (patches/0015, core/rend/gles/gles.cpp). It is the host's word that the
 * machine's memory has just been replaced, which is the one thing the stored
 * context id cannot tell that renderer for itself - see the comment there.
 *
 * ECL_INVISIBLE for the same reason as the flag above: this is a fact about
 * what the HOST did a moment ago, not about the machine, so a savestate must
 * neither carry it nor put a stale one back. */
extern "C" { ECL_INVISIBLE int chimera_gl_state_loaded = 0; }

/* The GL context the OpenGL renderer's objects came from (patches/0015,
 * gles.cpp, chimera_check_gl_context); 0 before there is one. In no state: the
 * bridge gives a new context, with a new id, after every load, so a state
 * holding it was different after each load of the same state, and Chimera's
 * turbo states check could not pass on opengl-hw. After a load it still holds
 * the id from before the load, which is never the new one; in a fresh process
 * it is 0, with the flag above set: the renderer is made again either way. */
extern "C" { ECL_INVISIBLE uint64_t s_chimera_gl_context = 0; }

/* The wire: FOUR Dreamcast ports, each with the same superset of controls.
 * Order is the frontend's button order and must match waterbox.config - player
 * by player, and within a player exactly this list. */
#define DC_PORTS 4
enum {
	BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT,
	BTN_A, BTN_B, BTN_C, BTN_X, BTN_Y, BTN_Z, BTN_D, BTN_START,
	BTN_UP2, BTN_DOWN2, BTN_LEFT2, BTN_RIGHT2,
	BTN_RELOAD,
	BTN_MOUSE_LEFT, BTN_MOUSE_MIDDLE, BTN_MOUSE_RIGHT,
	BTN_PER_PORT
};
#define BTN_COUNT (BTN_PER_PORT * DC_PORTS)

/* One more button that belongs to no port: the GD-ROM lid.
 *
 * A game on several discs asks for the next one, and the machine has a way to
 * answer - the lid. Flycast exposes it as gdr::openLid() and
 * gdr::insertDisk(), the second leaving the drive GD_BUSY for a second of SH4
 * time while it spins up, which is what the game watches for.
 *
 * It is a BUTTON and not a frontend menu action because which disc is in the
 * drive is part of the machine: a movie that swaps at frame 40,000 has to swap
 * there on replay, and only an input is recorded. Held = lid open. Releasing
 * it closes the lid on the NEXT disc in the slot, which is the same gesture as
 * the hardware: you hold the lid up while you change the disc, and the machine
 * notices when it shuts.
 *
 * It sits after the four ports so every controller index a movie already
 * recorded keeps its number.
 *
 * WHICH disc it closes on is a SELECTOR, not a sequence. The lid alone could
 * only ever go forward one at a time, so reaching disc three of four meant
 * opening and shutting the lid twice, and a game that wants disc three sees
 * disc two go in and come out again on the way. Previous and Next move the
 * selector without touching the drive; the lid puts the selected disc in. That
 * is the arrangement DOSBox-X and Opera already use, and it is the one issue
 * #47 arrived at the hard way - a selector that only counted up walked off the
 * end of the list and silently came back to the first disc forever.
 *
 * These two also go AFTER the lid, for the same reason the lid went after the
 * ports: a movie that already recorded Disc Swap keeps its index. */
#define BTN_DISC_SWAP (BTN_PER_PORT * DC_PORTS)
#define BTN_DISC_PREV (BTN_DISC_SWAP + 1)
#define BTN_DISC_NEXT (BTN_DISC_SWAP + 2)
#define BTN_TOTAL (BTN_DISC_SWAP + 3)
static uint8_t g_setButtons[BTN_TOTAL];
static uint8_t g_buttons[BTN_TOTAL];
static uint8_t g_prevButtons[BTN_TOTAL];
static void ServiceDiscSwap();

/* Every disc the project gave, in the order it gave them. The first is the one
 * the machine booted. g_discIndex is what is IN the drive; g_discSelected is
 * what the next close of the lid will put there. */
static std::vector<std::string> g_discs;
static size_t g_discIndex = 0;
static size_t g_discSelected = 0;
static uint8_t g_lidWasOpen = 0;

/* the analog wire, per port. Started at the NEUTRAL each axis declares in
 * waterbox.config, not at zero: a trigger's neutral is -32768 (released) and
 * its zero is half pressed. Chimera sends every axis every frame, so it never
 * sees the difference - but a core that reads "both triggers half held" until
 * somebody tells it otherwise is wrong on its own terms, and the gate drives
 * set_axis only when asked to. */
enum {
	AXIS_X, AXIS_Y, AXIS_LTRIG, AXIS_RTRIG,
	AXIS_X2, AXIS_Y2,
	AXIS_MOUSE_X, AXIS_MOUSE_Y, AXIS_MOUSE_WHEEL,
	AXIS_GUN_X, AXIS_GUN_Y,
	AXIS_PER_PORT
};
#define AXIS_COUNT (AXIS_PER_PORT * DC_PORTS)
static int16_t g_axes[AXIS_COUNT];

/* WHICH MACHINE. One core.wbx is four (waterbox.config's machines): the
 * Dreamcast, and the arcade boards Sega built from its parts. The machine
 * setting says which, once, at Init - it decides the wire, the files and the
 * bios, and a movie cites it. */
enum Machine { MACHINE_DC, MACHINE_NAOMI, MACHINE_NAOMI2, MACHINE_AW };
static Machine g_machine = MACHINE_DC;
static bool IsArcade() { return g_machine != MACHINE_DC; }

/* The ARCADE wire: the JVS panel, per player, in the order waterbox.config's
 * arcade machines declare it. A different list from the Dreamcast's - the
 * frontend indexes SetButton by the machine's own declaration - so it has its
 * own enum and its own mapping onto mapleInputState, whose kcode bits the JVS
 * board (maple_jvs.cpp, naomi_button_mapping) turns into arcade keys:
 * A=Button 1 .. Z=Button 6, D=Coin, the second d-pad's Up/Down=Service/Test
 * and Left/Right=Button 7/8. */
#define ARC_PLAYERS 4
enum {
	ARC_UP, ARC_DOWN, ARC_LEFT, ARC_RIGHT, ARC_START,
	ARC_COIN,   /* beside Start (chimera#337) */
	ARC_BTN1, ARC_BTN2, ARC_BTN3, ARC_BTN4, ARC_BTN5, ARC_BTN6, ARC_BTN7, ARC_BTN8,
	ARC_SERVICE, ARC_TEST, ARC_RELOAD,
	ARC_BTN_PER_PLAYER
};
enum {
	ARC_AXIS_X, ARC_AXIS_Y, ARC_AXIS_X2, ARC_AXIS_Y2,
	ARC_AXIS_LTRIG, ARC_AXIS_RTRIG,
	ARC_AXIS_GUN_X, ARC_AXIS_GUN_Y,
	ARC_AXIS_ROT_X, ARC_AXIS_ROT_Y,
	ARC_AXIS_PER_PLAYER
};
#define ARC_BTN_COUNT (ARC_BTN_PER_PLAYER * ARC_PLAYERS)
#define ARC_AXIS_COUNT (ARC_AXIS_PER_PLAYER * ARC_PLAYERS)
static_assert(ARC_BTN_COUNT <= BTN_COUNT, "the button arrays are sized for the wider wire");
static_assert(ARC_AXIS_COUNT <= AXIS_COUNT, "the axis arrays are sized for the wider wire");

static void ResetAxesToNeutral()
{
	for (int p = 0; p < DC_PORTS; p++)
	{
		int16_t *a = &g_axes[p * AXIS_PER_PORT];
		for (int i = 0; i < AXIS_PER_PORT; i++) a[i] = 0;
		a[AXIS_LTRIG] = -32768;
		a[AXIS_RTRIG] = -32768;
	}
	if (IsArcade())
		for (int p = 0; p < ARC_PLAYERS; p++)
		{
			int16_t *a = &g_axes[p * ARC_AXIS_PER_PLAYER];
			for (int i = 0; i < ARC_AXIS_PER_PLAYER; i++) a[i] = 0;
			a[ARC_AXIS_LTRIG] = -32768;
			a[ARC_AXIS_RTRIG] = -32768;
		}
}

/* What each port is: MDT_None, or one of the devices waterbox.config offers.
 * Read from the settings once, at Init - a port's device is part of the
 * machine, not something that changes under a running movie. */
static MapleDeviceType g_portDevice[DC_PORTS];

/* Where a frontend's input actually enters the machine.
 *
 * There is a `kcode[4]` global in gamepad_device.h that looks like the answer
 * and is not: that one belongs to the desktop input layer, which reads
 * keyboards and joysticks and then FILLS mapleInputState. Writing to it links,
 * runs, and does nothing at all - the first sandboxed pad test read a
 * perfectly identical machine whether buttons were held or not. What the
 * controller reads is mapleInputState[player], so that is what a frontend
 * driving this core must write. */

/* ---------------------------------------------------------------------------
 * Lag detection: the machine looking at its input is what a lag frame IS.
 * patches/ adds a call to this where maple answers a controller read.
 */
extern "C" void chimera_input_was_read(void) { g_inputRead = 1; }

/* The arcade board's EEPROM (the JVS board's 128 bytes: coin settings, the
 * game's own options) and NVRAM (the bios's battery-backed RAM) are the
 * host's. Upstream reads them from files beside the rom at power-on and
 * writes them back on every change, which makes the machine a function of
 * what an earlier run left on disk - the native reference read its own
 * previous run's .eeprom and disagreed with the sandbox until this. Here
 * nothing is written: they are the machine's state, the savestate carries
 * them, and they leave through the save-data channel (RegisterArcadeSaves)
 * under the very names upstream reads at power-on - so a project that
 * mounts them back starts from a board somebody has set up. (patches/0016) */
extern "C" bool chimera_arcade_nvram_in_memory(void) { return true; }

/* Where the AICA's output leaves the machine. Flycast calls this once per
 * sample pair from the sound chip's mixer (sgc_if.cpp), and upstream's own
 * version stages 512 of them and hands the block to an AudioBackend - the shape
 * a sound card wants, and the wrong one here: it would deliver 512 samples on
 * one frame and 1024 on the next while the machine made 735, holding the
 * remainder back across the frame boundary. A frame-stepped core wants exactly
 * the samples of the frame it just ran.
 *
 * Note the argument order, which is upstream's: RIGHT first. The buffer is
 * interleaved left-right, as the ABI's audio channel is.
 *
 * g_nsamples is reset at the top of every FrameAdvance, so what is here is this
 * frame's sound and nothing else. A frame that somehow produced more than the
 * declared buffer holds keeps the first of them rather than running off the
 * end. The AICA runs at 44.1kHz, so a frame that took a sixtieth of a second
 * carries about 735 pairs - but a frame here ends when the machine PRESENTS,
 * and a game that renders slowly makes longer frames with proportionally more
 * sound in them. The buffer holds 8192, a fifth of a second. */
void WriteSample(s16 r, s16 l)
{
	if (g_nsamples >= MAX_SAMPLES)
		return;
	g_soundOut[g_nsamples * 2] = l;
	g_soundOut[g_nsamples * 2 + 1] = r;
	g_nsamples++;
}


static void ApplyInputPort(int port)
{
	MapleInputState& pad = mapleInputState[port];
	const uint8_t *btn = &g_buttons[port * BTN_PER_PORT];
	const int16_t *ax = &g_axes[port * AXIS_PER_PORT];
	const MapleDeviceType device = g_portDevice[port];

	u32 code = ~0u; /* Dreamcast buttons are ACTIVE LOW */
	static const struct { int wire; u32 mask; } map[] = {
		{ BTN_A, DC_BTN_A }, { BTN_B, DC_BTN_B }, { BTN_C, DC_BTN_C },
		{ BTN_X, DC_BTN_X }, { BTN_Y, DC_BTN_Y }, { BTN_Z, DC_BTN_Z },
		{ BTN_D, DC_BTN_D }, { BTN_START, DC_BTN_START },
		{ BTN_UP, DC_DPAD_UP }, { BTN_DOWN, DC_DPAD_DOWN },
		{ BTN_LEFT, DC_DPAD_LEFT }, { BTN_RIGHT, DC_DPAD_RIGHT },
		{ BTN_UP2, DC_DPAD2_UP }, { BTN_DOWN2, DC_DPAD2_DOWN },
		{ BTN_LEFT2, DC_DPAD2_LEFT }, { BTN_RIGHT2, DC_DPAD2_RIGHT },
		{ BTN_RELOAD, DC_BTN_RELOAD },
	};
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (btn[map[i].wire]) code &= ~map[i].mask;
	pad.kcode = code;

	/* The mouse: three buttons of its own (ACTIVE LOW again) and RELATIVE
	 * motion, which is why it does not share the stick's axes. Flycast reads
	 * these as a delta accumulated since the last frame and clamps them itself
	 * (maple_mouse::mo_cvt, +-512), so what a frontend sends is the movement of
	 * this frame and not a position. */
	if (device == MDT_Mouse)
	{
		u8 buttons = ~0u;
		if (btn[BTN_MOUSE_LEFT]) buttons &= ~(1 << 2);
		if (btn[BTN_MOUSE_RIGHT]) buttons &= ~(1 << 1);
		if (btn[BTN_MOUSE_MIDDLE]) buttons &= ~(1 << 3);
		pad.mouseButtons = buttons;
		pad.relPos.x += ax[AXIS_MOUSE_X];
		pad.relPos.y += ax[AXIS_MOUSE_Y];
		pad.relPos.wheel += ax[AXIS_MOUSE_WHEEL];
	}

	/* The light gun: an absolute position on the screen, which the PVR turns
	 * into the scanline the gun was pointed at (spg.cpp). -32768..32767 is the
	 * frontend's range for every axis, so it is mapped onto the display here. */
	if (device == MDT_LightGun)
	{
		pad.absPos.x = (int)(((int32_t)ax[AXIS_GUN_X] + 32768) * 640 / 65536);
		pad.absPos.y = (int)(((int32_t)ax[AXIS_GUN_Y] + 32768) * 480 / 65536);
	}

	/* The sticks are full axes and the triggers are half axes: the frontend
	 * sends both as signed 16-bit, and a trigger's range is folded to unsigned
	 * here - released at -32768, fully pressed at 32767.
	 *
	 * UNSIGNED 16-BIT, not the 0..255 a controller reports. halfAxes is the
	 * whole 16-bit range and maple_cfg.cpp does the `>> 8` itself on the way to
	 * PlainJoystickState; handing it a value already reduced to 0..255 meant
	 * every trigger this machine has ever read was 0, fully pressed included.
	 * Nothing pointed at the triggers until Unreal Tournament, which fires with
	 * one (github #10) - the gate exercises buttons, and the fullAxes beside
	 * this line take the range the field actually wants, so the two lines
	 * looked like each other and were not. */
	pad.halfAxes[PJTI_L] = (u16)(ax[AXIS_LTRIG] + 32768);
	pad.halfAxes[PJTI_R] = (u16)(ax[AXIS_RTRIG] + 32768);
	pad.fullAxes[PJAI_X1] = ax[AXIS_X];
	pad.fullAxes[PJAI_Y1] = ax[AXIS_Y];
	/* The second stick, which only the PantherDC reports (FullController reads
	 * PJAI_X2/Y2 for its axes 4 and 5). Written for every device because the
	 * ones without it never look. */
	pad.fullAxes[PJAI_X2] = ax[AXIS_X2];
	pad.fullAxes[PJAI_Y2] = ax[AXIS_Y2];
}

/* Every port, every frame. A port set to 'none' has no device to read it, so
 * what is written there is never looked at - but it is written anyway, because
 * "the state of a port nobody asked about" is not something a movie should have
 * to think about. */
/* The arcade panel into the same mapleInputState, player by player. The JVS
 * board reads kcode through naomi_button_mapping (Atomiswave through
 * awave_button_mapping, the same shape), so the panel's buttons go in as the
 * Dreamcast buttons those tables translate. The analog side is what
 * jvs_io_board::read_analog_axis and read_lightgun look at: fullAxes 0..3 are
 * JVS analog channels 0..3, the triggers are what the driving boards read as
 * gas and brake, absPos is the gun, relPos the rotary encoders. */
static void ApplyArcadeInputPlayer(int player)
{
	MapleInputState& pad = mapleInputState[player];
	const uint8_t *btn = &g_buttons[player * ARC_BTN_PER_PLAYER];
	const int16_t *ax = &g_axes[player * ARC_AXIS_PER_PLAYER];

	u32 code = ~0u; /* ACTIVE LOW, as the Dreamcast's */
	static const struct { int wire; u32 mask; } map[] = {
		{ ARC_UP, DC_DPAD_UP }, { ARC_DOWN, DC_DPAD_DOWN },
		{ ARC_LEFT, DC_DPAD_LEFT }, { ARC_RIGHT, DC_DPAD_RIGHT },
		{ ARC_START, DC_BTN_START },
		{ ARC_BTN1, DC_BTN_A }, { ARC_BTN2, DC_BTN_B }, { ARC_BTN3, DC_BTN_C },
		{ ARC_BTN4, DC_BTN_X }, { ARC_BTN5, DC_BTN_Y }, { ARC_BTN6, DC_BTN_Z },
		{ ARC_BTN7, DC_DPAD2_LEFT }, { ARC_BTN8, DC_DPAD2_RIGHT },
		{ ARC_COIN, DC_BTN_D }, { ARC_SERVICE, DC_DPAD2_UP }, { ARC_TEST, DC_DPAD2_DOWN },
		{ ARC_RELOAD, DC_BTN_RELOAD },
	};
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (btn[map[i].wire]) code &= ~map[i].mask;
	pad.kcode = code;

	pad.fullAxes[PJAI_X1] = ax[ARC_AXIS_X];
	pad.fullAxes[PJAI_Y1] = ax[ARC_AXIS_Y];
	pad.fullAxes[PJAI_X2] = ax[ARC_AXIS_X2];
	pad.fullAxes[PJAI_Y2] = ax[ARC_AXIS_Y2];
	pad.halfAxes[PJTI_L] = (u16)(ax[ARC_AXIS_LTRIG] + 32768);
	pad.halfAxes[PJTI_R] = (u16)(ax[ARC_AXIS_RTRIG] + 32768);
	pad.absPos.x = (int)(((int32_t)ax[ARC_AXIS_GUN_X] + 32768) * 640 / 65536);
	pad.absPos.y = (int)(((int32_t)ax[ARC_AXIS_GUN_Y] + 32768) * 480 / 65536);
	pad.relPos.x += ax[ARC_AXIS_ROT_X];
	pad.relPos.y += ax[ARC_AXIS_ROT_Y];
}

static void ApplyInput()
{
	if (IsArcade())
	{
		for (int player = 0; player < ARC_PLAYERS; player++)
			ApplyArcadeInputPlayer(player);
		return;
	}
	for (int port = 0; port < DC_PORTS; port++)
		ApplyInputPort(port);
}

/* ---------------------------------------------------------------------------
 * THE MACHINE IS A FUNCTION OF THE PROJECT, not of the moment.
 *
 * A Dreamcast has a battery-backed clock, and Flycast reads the host's: the
 * time goes into RAM at boot, where the bios and games read it. Two runs of the
 * same movie would then start from two different machines - which the
 * equivalence gate saw immediately as twelve bytes of RAM differing between
 * native and sandbox while every other byte, and the program's own counter,
 * matched exactly.
 *
 * So the clock comes from the project. The default is the Dreamcast's own
 * epoch (1 January 1950), because a machine that always wakes at the same
 * moment is the point; a project that wants a particular date sets one.
 */
static uint32_t g_rtc;

extern "C" int chimera_pinned_rtc(uint32_t *rtc)
{
	if (rtc) *rtc = g_rtc;
	return 1;
}

/* The console's own identity, which some games read (and one of them, ChuChu
 * Rocket, uses on a network). Upstream generates it with the C library's rand()
 * seeded from the clock - and glibc and musl do not agree on rand(), so the
 * sandboxed machine came up with a different console than the native one. It
 * is derived from the pinned clock instead, by arithmetic this core does
 * itself, so both flavors reach the same six bytes. */
extern "C" int chimera_pinned_console_id(uint8_t id[6])
{
	uint32_t x = g_rtc ^ 0x5DEECE66u;
	for (int i = 0; i < 6; i++)
	{
		x = x * 1103515245u + 12345u;
		id[i] = (uint8_t)(x >> 16);
	}
	return 1;
}

/* A setting whose value is one of a list, as an index into that list. The
 * package declares the names (see waterbox.config); Flycast wants the numbers.
 */
static int SettingIndex(const char *name, const char *const *options, int count, int fallback)
{
	char value[32];
	strncpy(value, options[fallback], sizeof(value) - 1);
	value[sizeof(value) - 1] = '\0';
	wbx_setting_str(name, value, sizeof(value));
	for (int i = 0; i < count; i++)
		if (!strcmp(value, options[i]))
			return i;
	return fallback;
}

/* What kind of Dreamcast this is. All three live in the machine's flash, all
 * three are things a game can read and act on, and none of them is a display
 * preference - so they are part of the project.
 *
 * This is applied TWICE, and has to be. The flash is built during init(), so
 * the region and language must be set before then or the machine is stamped
 * with defaults; and init() and loadGame() both load settings of their own,
 * which would overwrite anything set before them. Setting them on both sides
 * is the honest way to be sure, given Flycast expects a front end that owns a
 * config file and this core has none.
 */
static void ApplyMachineSettings()
{
	static const char *const regions[] = { "japan", "usa", "europe" };
	static const char *const languages[] = { "japanese", "english", "german",
		"french", "spanish", "italian" };
	static const char *const broadcasts[] = { "ntsc", "pal", "palM", "palN" };

	/* Through Flycast's own config, not by assigning to the options.
	 * loadGame() RESETS every option and reloads them from the config
	 * immediately before it builds the machine's flash, so an assignment made
	 * beforehand is thrown away and one made afterwards is too late for the
	 * flash - which is where the region and language actually live. A
	 * TRANSIENT config entry is the mechanism for a front end that has no
	 * config file: the reload reads it, and nothing ever writes it out. */
	/* section "config", key "Dreamcast.Region": an Option's section defaults to
	 * "config" and its name is the whole dotted string, which is not what the
	 * dot suggests. */
	config::setTransient("config", "Dreamcast.Region",
		std::to_string(SettingIndex("region", regions, 3, 1)));
	config::setTransient("config", "Dreamcast.Language",
		std::to_string(SettingIndex("language", languages, 6, 1)));
	config::setTransient("config", "Dreamcast.Broadcast",
		std::to_string(SettingIndex("broadcast", broadcasts, 4, 0)));

	/* The arcade boards' coin setting. Flycast writes it into the game's
	 * EEPROM as it configures the machine (naomi_flashrom.cpp), which happens
	 * inside loadGame after the options were reloaded - so, transient. */
	{
		static const char *const coinage[] = { "freePlay", "coins" };
		config::setTransient("config", "ForceFreePlay",
			SettingIndex("coinage", coinage, 2, 0) == 0 ? "yes" : "no");
	}

	/* What is plugged into each of the four ports.
	 *
	 * TRANSIENT, and for a harder reason than the region's. The maple devices
	 * are BUILT inside loadGame (emulator.cpp calls mcfg_CreateDevices there),
	 * so a port assigned afterwards is a value nothing will ever read again -
	 * the machine already has whatever the defaults said. Which is exactly what
	 * happened while this was written the obvious way: four ports were set to
	 * 'gamepad', the 240p Suite was asked what was connected, and it answered
	 * one controller and three empty sockets.
	 *
	 * The defaults are worth knowing too: device1 is a controller and BOTH of
	 * its expansion slots are memory cards, which is why a one-player machine
	 * has always exported vmu_A1 and vmu_A2. A card goes in the first slot of
	 * anything that has one, and the second slot is left empty, because two
	 * cards per player is the emulator's habit and not the machine's. Which
	 * devices have a slot is maple_getPortCount's answer, as it is the bus's
	 * when it routes a frame: the controllers, the sticks AND the light gun,
	 * whose one slot on the real thing takes a VMU or a Jump Pack - The House
	 * of the Dead 2 saves to it (chimera#181, where this said otherwise and a
	 * gun game found no card). A mouse has none. */
	static const char *const devices[] = {
		"none", "gamepad", "arcadeStick", "twinStick", "xl", "mouse", "lightGun"
	};
	static const MapleDeviceType types[] = {
		MDT_None, MDT_SegaController, MDT_AsciiStick, MDT_TwinStick,
		MDT_SegaControllerXL, MDT_Mouse, MDT_LightGun
	};
	for (int port = 0; port < DC_PORTS; port++)
	{
		char key[16];
		snprintf(key, sizeof(key), "port%d", port + 1);
		g_portDevice[port] = types[SettingIndex(key, devices, 7, port == 0 ? 1 : 0)];

		const MapleDeviceType slot0 =
			maple_getPortCount(g_portDevice[port]) >= 1 ? MDT_SegaVMU : MDT_None;

		snprintf(key, sizeof(key), "device%d", port + 1);
		config::setTransient("input", key, std::to_string((int)g_portDevice[port]));
		snprintf(key, sizeof(key), "device%d.1", port + 1);
		config::setTransient("input", key, std::to_string((int)slot0));
		snprintf(key, sizeof(key), "device%d.2", port + 1);
		config::setTransient("input", key, std::to_string((int)MDT_None));
	}
}

/* ---------------------------------------------------------------------------
 * THE ARCADE GAME among the rom-set slot's files.
 *
 * A project puts up to three files there: the game's zip, the parent zip a
 * clone leans on, and the disc of a GD-ROM game. Flycast identifies a set by
 * its NAME against its own table (FindGame over naomi_roms.cpp), so the game
 * is the zip the table knows; when two are known, the one whose parent is the
 * other. A decrypted dump (.bin/.dat/.lst, the nullDC form) is taken as it is.
 * The disc is found by Flycast itself, beside the zip (patch 0016).
 */
static const Game *KnownGame(const std::string &fileName)
{
	std::string stem = fileName;
	const size_t slash = stem.find_last_of('/');
	if (slash != std::string::npos) stem.erase(0, slash + 1);
	const size_t dot = stem.find_last_of('.');
	if (dot != std::string::npos) stem.erase(dot);
	for (int i = 0; Games[i].name != nullptr; i++)
		if (stem == Games[i].name) return &Games[i];
	return nullptr;
}

static bool HasSuffix(const std::string &name, const char *suffix)
{
	const size_t n = strlen(suffix);
	if (name.size() < n) return false;
	std::string tail = name.substr(name.size() - n);
	for (char &c : tail) c = (char)tolower((unsigned char)c);
	return tail == suffix;
}

static bool PickArcadeRom(std::string &chosen)
{
	std::vector<std::string> files;
	{
		char entry[512];
		const int32_t n = wbx_slot_count("romset");
		for (int32_t i = 0; i < n; i++)
			if (wbx_slot_name("romset", i, entry, sizeof(entry)) != nullptr)
				files.emplace_back(entry);
	}
	/* a rom opened directly, with no project: the engine mounts it under its
	 * own name too and says which in rom.name (a leading slash and all), and
	 * the basename is what Flycast recognises a set by */
	if (files.empty())
	{
		FILE *f = fopen("rom.name", "rb");
		if (f != nullptr)
		{
			char buf[512];
			size_t n = fread(buf, 1, sizeof(buf) - 1, f);
			fclose(f);
			buf[n] = '\0';
			/* verbatim: the alias is mounted with its slash, and that is the
			 * name that finds it */
			if (buf[0] != '\0') files.emplace_back(buf);
		}
	}
	if (files.empty())
	{
		snprintf(g_loadError, sizeof(g_loadError), "error.no_set");
		return false;
	}

	std::vector<const Game *> known(files.size(), nullptr);
	for (size_t i = 0; i < files.size(); i++)
		if (HasSuffix(files[i], ".zip")) known[i] = KnownGame(files[i]);

	/* a clone beside its parent: the clone is the game */
	for (size_t i = 0; i < files.size(); i++)
	{
		if (known[i] == nullptr || known[i]->parent_name == nullptr) continue;
		for (size_t j = 0; j < files.size(); j++)
			if (j != i && known[j] != nullptr && !strcmp(known[j]->name, known[i]->parent_name))
			{
				chosen = files[i];
				return true;
			}
	}
	for (size_t i = 0; i < files.size(); i++)
		if (known[i] != nullptr) { chosen = files[i]; return true; }
	for (size_t i = 0; i < files.size(); i++)
		if (HasSuffix(files[i], ".bin") || HasSuffix(files[i], ".dat") || HasSuffix(files[i], ".lst"))
		{
			chosen = files[i];
			return true;
		}

	std::string list;
	for (const std::string &f : files) list += (list.empty() ? "" : ", ") + f;
	snprintf(g_loadError, sizeof(g_loadError),
		"error.unknown_set" TEXT_ARG "%s", list.c_str());
	return false;
}

static const char *BoardName(int platform)
{
	switch (platform)
	{
		case DC_PLATFORM_NAOMI: return "NAOMI";
		case DC_PLATFORM_NAOMI2: return "NAOMI 2";
		case DC_PLATFORM_ATOMISWAVE: return "Atomiswave";
		case DC_PLATFORM_SYSTEMSP: return "System SP";
		default: return "Dreamcast";
	}
}

static int MachinePlatform(Machine m)
{
	switch (m)
	{
		case MACHINE_NAOMI: return DC_PLATFORM_NAOMI;
		case MACHINE_NAOMI2: return DC_PLATFORM_NAOMI2;
		case MACHINE_AW: return DC_PLATFORM_ATOMISWAVE;
		default: return DC_PLATFORM_DREAMCAST;
	}
}

/* Which bios this machine runs, which is a PROJECT decision rather than a
 * question about what files happen to be lying around: a machine with its own
 * bios and one with an HLE reimplementation are different machines and do not
 * share movies. The setting says which; the frontend guarantees the files are
 * mounted when it says "real" (see waterbox.config's firmware conditions). */
static bool UseRealBios()
{
	static const char *const options[] = { "hle", "real" };
	return SettingIndex("bios", options, 2, 0) == 1;
}

/* ---------------------------------------------------------------------------
 * the chimera guest ABI is a C ABI: the adapter looks these up by name
 */
extern "C" {

ECL_EXPORT const char *GetLoadError(void) { return g_loadError; }

ECL_EXPORT int Init(void)
{
	g_loadError[0] = '\0';
	{
		static const char *const machines[] = { "dreamcast", "naomi", "naomi2", "atomiswave" };
		g_machine = (Machine)SettingIndex("machine", machines, 4, 0);
	}
	ResetAxesToNeutral();

	/* Save data the project brought is mounted under its own name and the
	 * machine picks it up as it builds each card (chimera_register_vmu). What
	 * happens here is a REFUSAL: a card named something the machine never opens
	 * would be carried by the project, pinned by the movie, and silently
	 * ignored, which is worse than not booting. */
	{
		char entry[512];
		const char *slot = IsArcade() ? "boardmemory" : "savedata";
		const int32_t saves = wbx_slot_count(slot);
		for (int32_t i = 0; i < saves; i++)
		{
			if (wbx_slot_name(slot, i, entry, sizeof(entry)) == nullptr)
				continue;
			const bool card = strncmp(entry, "vmu_", 4) == 0;
			const bool board = HasSuffix(entry, ".eeprom") || HasSuffix(entry, ".nvmem") || HasSuffix(entry, ".nvmem2");
			if (IsArcade() ? !(board || card) : !card)
			{
				if (IsArcade())
					snprintf(g_loadError, sizeof(g_loadError),
						"error.save_name_arcade" TEXT_ARG "%s", entry);
				else
					snprintf(g_loadError, sizeof(g_loadError),
						"error.save_name" TEXT_ARG "%s", entry);
				return 0;
			}
		}
	}

	/* the disc: the project slot's file, else the plain mount. An arcade
	 * machine's game is the rom set instead, and the set must be for THIS
	 * board: the machine is the project's, and a set for another is refused
	 * rather than run as something it is not. */
	char name[512];
	const char *file = "disc";
	std::string arcadeRom;
	if (IsArcade())
	{
		if (!PickArcadeRom(arcadeRom))
			return 0;
		file = arcadeRom.c_str();
		const int board = naomi_cart_GetPlatform(file);
		if (board != MachinePlatform(g_machine))
		{
			snprintf(g_loadError, sizeof(g_loadError),
				"error.wrong_board" TEXT_ARG "%s" TEXT_ARG "%s" TEXT_ARG "%s" TEXT_ARG "%s",
				file, BoardName(board), BoardName(MachinePlatform(g_machine)), BoardName(board));
			return 0;
		}
	}
	else if (wbx_slot_count("disc") > 0 && wbx_slot_name("disc", 0, name, sizeof(name)) != nullptr)
	{
		file = name;
		/* the rest of them, for the lid: a game on several discs gave them
		 * all, in order, and the first is the one that boots */
		g_discs.clear();
		g_discIndex = 0;
		g_discSelected = 0;
		const int discCount = wbx_slot_count("disc");
		for (int i = 0; i < discCount; i++)
		{
			char each[512];
			if (wbx_slot_name("disc", i, each, sizeof(each)) != nullptr)
				g_discs.push_back(each);
		}
	}

	/* Where Flycast looks for the things a machine is made of. The sandbox
	 * mounts whatever the project supplies at the root of the guest's file
	 * system, so that is the only place to look - and the only place that
	 * exists. A real bios (dc_boot.bin, dc_flash.bin) arrives through
	 * Chimera's firmware channel; when the project has none, the HLE bios in
	 * core/reios runs instead, which is what every gate here uses. */
	g_rtc = (uint32_t)wbx_setting_long("rtc", 0);

	/* Flycast's own log, to stderr, at warning level: what the machine says
	 * about a rom set it refuses or a bios it cannot find is worth having
	 * in the frontend's log (miniBox delivers a guest's stderr there). The
	 * console listener is the only one; patch 0001 removed the network one. */
	if (LogManager::GetInstance() == nullptr)
	{
		/* CHIMERA_FLYCAST_LOG=<1..5> raises it (5 = debug) in the native
		 * reference, where there is an environment to ask */
		int verbosity = (int)LogTypes::LWARNING;
		if (const char *env = getenv("CHIMERA_FLYCAST_LOG"))
			verbosity = atoi(env);
		config::setTransient("log", "Verbosity", std::to_string(verbosity));
		config::setTransient("log", "LogToConsole", "yes");
		LogManager::Init();
	}

	/* "" and not "./": the sandbox serves exactly the files it was given, by
	 * the names it was given them under, and "./naomi.zip" is not one of
	 * them. Flycast joins a data dir onto a name with a separator between;
	 * patch 0016 lets an empty dir stay empty, so the join IS the name. */
	set_user_data_dir("");
	add_system_data_dir("");
	config::UseReios = !UseRealBios();

	ApplyMachineSettings();

	try
	{
		emu.init();
		emu.loadGame(file);

		/* What a machine is must be a function of the project, so everything
		 * that would otherwise vary is pinned - and pinned HERE, after
		 * init() and loadGame(), because both of those load settings and
		 * would overwrite anything set before them.
		 *
		 * ThreadedRendering is the one that matters most: despite the name it
		 * decides whether start() launches an emulation THREAD, and a second
		 * thread stepping the same SH4 is not something a sandbox (or a
		 * movie) can survive. It cost an afternoon to find, because the
		 * symptom was an instruction trace that interleaved two executions of
		 * the same loop.
		 *
		 * How the SH4 runs is a SETTING, because it is a different Dreamcast
		 * either way and which one a movie was made on has to travel with it.
		 *
		 * jit is the default and the reference: upstream Flycast recompiles on
		 * every desktop host, so it is the machine its users run, and it is
		 * about four times faster here. The interpreter is the same CLOCK
		 * (patch 0014 gives it the recompiler's cycle ratio) but NOT the same
		 * machine - one charges cycles per instruction and the other per
		 * compiled block, so interrupts land in different places and a movie
		 * does not carry across.
		 *
		 * Both executors are compiled in; this only chooses between them. The
		 * ARM7 and the DSP interpret either way. */
		config::ThreadedRendering = false;
		{
			/* the fallback index must be the declared default, or a run given no
			 * settings is a different Dreamcast from the one the package promises */
			static const char *const cpus[] = { "jit", "interpreter" };
			config::DynarecEnabled = SettingIndex("cpu", cpus, 2, 0) == 0;
		}
		config::AutoLoadState = false;
		config::AutoSaveState = false;
		{
			static const char *const rotations[] = { "cabinet", "none" };
			g_rotateForCabinet = IsArcade() && SettingIndex("rotation", rotations, 2, 0) == 0;
		}

		ApplyMachineSettings();

#if defined(CHIMERA_GUEST_GL)
		/* Which renderer draws. Both are software - one is skmp's reference
		 * rasteriser, the other is Flycast's own OpenGL renderer running
		 * against a Mesa softpipe compiled into this guest
		 * (waterbox/gl-osmesa.cpp). The OpenGL one is what upstream tests and
		 * what gets a game's picture right. Neither leaves the sandbox and
		 * neither asks the machine it runs on anything, so a movie made under
		 * one replays under the other.
		 *
		 * It goes HERE, after init() and loadGame(), and not before them:
		 * bringing Mesa up first moves every allocation Flycast then makes,
		 * and addrspace::initMappings wrote off the end of the guest. */
		{
			static const char *const renderers[] = { "software", "opengl", "opengl-hw", "vulkan-hw" };
			const int choice = SettingIndex("renderer", renderers, 4, 0);
			if (choice == 3)
			{
				/* "vulkan-hw": Flycast's Vulkan renderer on the graphics card.
				 * It has nothing to fall back on that the project agreed to. */
#if defined(CHIMERA_GUEST_VK)
				if (!chimera_vk_bridge_offered())
				{
					snprintf(g_loadError, sizeof(g_loadError),
						"error.no_vulkan_bridge");
					return 0;
				}
				g_vkUp = chimera_vk_start() != 0;
				if (!g_vkUp)
				{
					snprintf(g_loadError, sizeof(g_loadError), "error.vulkan_not_started");
					return 0;
				}
				config::RendererType = RenderType::Vulkan;
#else
				snprintf(g_loadError, sizeof(g_loadError), "error.no_vulkan_build");
				return 0;
#endif
			}
			if (choice == 2 && chimera_gl_bridge_offered())
			{
				/* "opengl-hw": the same renderer, drawing on a GPU outside the
				 * sandbox. Not deterministic, and asked for explicitly. */
				g_glUp = chimera_gl_start_bridged();
				if (!g_glUp)
					fprintf(stderr, "chimera: the GPU bridge would not start, falling back\n");
			}
			if (!g_glUp && (choice == 1 || choice == 2))
			{
				/* Either "opengl", or "opengl-hw" on a Chimera that offered no
				 * bridge - which is any build without one, and any machine
				 * whose driver would not give a context. The softpipe draws,
				 * the picture is right, and the run stays deterministic. */
				g_glUp = chimera_gl_start_osmesa();
				if (!g_glUp)
					fprintf(stderr, "chimera: OpenGL would not start, drawing in software\n");
			}
		}

		/* THE PICTURE, AND ONLY THE PICTURE.
		 *
		 * Both of these change how Flycast's own renderer draws and nothing
		 * else, which is a claim this repository's gate makes good on rather
		 * than asserts: picture:resolution and picture:filter run the same
		 * program twice and require all four memory domains to come out
		 * identical while the frame differs.
		 *
		 * That is not a courtesy of the renderer, it is upstream's design.
		 * getScaledFramebufferSize (core/rend/transform_matrix.cpp) upscales
		 * the frame on its way to a SCREEN, and upscales a render-to-texture
		 * pass only while config::RenderToTextureBuffer is off - the case where
		 * the result stays on the far side of the renderer and the SH4 never
		 * sees it. The moment that pass is copied back into video memory,
		 * upstream draws it at the machine's own size; and EmulateFramebuffer,
		 * which writes every frame back into video memory, turns upscaling off
		 * altogether. Flycast forces both of those on for the dozen or so games
		 * that read their own picture (core/emulator.cpp), so those games draw
		 * at 1x whatever this says, which is the right answer.
		 *
		 * The filter is a sampler state and cannot reach video memory at all
		 * EXCEPT through that same render-to-texture copy, so for those same
		 * games it is part of the machine and this says so in the package.
		 *
		 * Neither applies without one of the OpenGL renderers: the reference
		 * rasteriser beside them draws the machine's own 640x480 and samples
		 * the way the PVR does, and has no knob for either. */
		if (g_glUp || g_vkUp)
		{
			static const char *const scales[] = { "1x", "2x", "3x" };
			g_videoScale = SettingIndex("internalResolution", scales, MAX_SCALE, 0) + 1;
			config::RenderResolution = DC_HEIGHT * g_videoScale;

			/* 0 default, 1 force nearest, 2 force linear - the order upstream
			 * reads them in (core/cfg/option.h), and the order declared */
			static const char *const filters[] = { "machine", "nearest", "linear" };
			config::TextureFiltering = SettingIndex("textureFiltering", filters, 3, 0);
		}
#endif

		/* How translucent polygons are ordered before they are blended. The PVR
		 * sorts them per PIXEL, in hardware. Flycast's OpenGL renderers here
		 * cannot, so it sorts either every triangle (upstream's default) or
		 * whole strips (cheaper, and what a few games look right under) - and
		 * the reference rasteriser used to draw that same CPU order too, so
		 * the software picture was the per-triangle one (chimera#163).
		 * perPixel lets it sort as the PVR does instead: the translucent list
		 * is depth-peeled per pixel (refsw/bridge.cpp), which is what the
		 * hardware does. With an OpenGL renderer it is per-triangle: a per-
		 * pixel GL renderer needs OpenGL 4.3. A sorting decision reaches video
		 * memory only through a render-to-texture pass copied back, the same
		 * caveat as the filter's. */
		{
			static const char *const sorting[] = { "perTriangle", "perStrip", "perPixel" };
			const int sort = SettingIndex("transparentSorting", sorting, 3, 0);
			config::PerStripSorting = sort == 1;
#if defined(CHIMERA_GUEST_GL)
			chimera_per_pixel_sort = sort == 2 && !g_glUp && !g_vkUp;
#else
			chimera_per_pixel_sort = sort == 2;
#endif
		}

		/* Bring the renderer up. On a desktop this is the graphics context's
		 * job - whoever owns the window creates the device and then calls
		 * this - and with no window nobody does, which leaves the renderer
		 * pointer null and the first render a segfault inside Flycast. The
		 * software renderer needs no device, so it is simply started here. */
		if (!rend_init_renderer())
		{
			snprintf(g_loadError, sizeof(g_loadError), "error.software_not_started");
			return 0;
		}

		emu.start();
		if (IsArcade())
			RegisterArcadeSaves();
	}
	catch (const std::exception &e)
	{
		/* the archive layer's own reason, when it had one: Flycast's message
		 * stops at "Cannot open X" */
		const char *why = IsArcade() ? chimera_archive_last_error() : "";
		if (why != nullptr && why[0] != '\0')
			snprintf(g_loadError, sizeof(g_loadError), "error.with_reason" TEXT_ARG "%s" TEXT_ARG "%s", e.what(), why);
		else
			snprintf(g_loadError, sizeof(g_loadError), "%s", e.what());
		return 0;
	}
	catch (...)
	{
		snprintf(g_loadError, sizeof(g_loadError), "error.not_loaded" TEXT_ARG "%s", file);
		return 0;
	}

	g_loaded = true;
	return 1;
}

ECL_EXPORT void SetButton(int index, int value)
{
	if (index >= 0 && index < BTN_TOTAL) g_setButtons[index] = value ? 1 : 0;
}

/* WHICH DECLARED CONTROLS THIS MACHINE HAS.
 *
 * waterbox.config declares the union of every device the four ports can hold,
 * because a declaration is static and cannot know what a project plugged in.
 * The port settings are read here, so here is where the question is answered.
 *
 * Every answer below is READ OFF THE DEVICE rather than remembered: a maple
 * controller masks the buttons it does not have to "not pressed" in its own
 * getButtonState (maple_devs.cpp), so that mask IS the list of what it has, and
 * the analog side comes from getAnalogAxis the same way. A retail pad masks
 * 0xF901 - C, Z, D and the second d-pad - which is exactly the four things it
 * does not have.
 *
 * The wire is untouched: a port's block is twenty controls whatever is in it,
 * so every index in ApplyInputPort stays where it was. */
static u32 DeviceButtonMask(MapleDeviceType type)
{
	switch (type)
	{
		/* the bits each device forces high (= not pressed) in getButtonState */
		case MDT_SegaController:   return 0xF901; /* no C, Z, D, second d-pad */
		case MDT_AsciiStick:       return 0xF800; /* no D, no second d-pad */
		case MDT_TwinStick:        return 0x0101; /* no C, no Z */
		case MDT_SegaControllerXL: return 0x0000; /* the PantherDC has all of them */
		case MDT_LightGun:         return 0xFF01; /* a trigger, a B, Start and a d-pad */
		default:                   return 0xFFFF; /* a mouse has no kcode at all */
	}
}

ECL_EXPORT int IsButtonActive(int index)
{
	/* the arcade panel is the JVS board's whole wire; which of it a game
	 * reads is the game's business, not something the machine can say */
	if (IsArcade()) return index >= 0 && index < ARC_BTN_COUNT ? 1 : 0;

	/* THE DRIVE'S CONTROLS BELONG TO NO PORT, and this is where they were lost:
	 * the bound below was BTN_COUNT, which is the last PORT button, so
	 * Disc Swap - declared, wired, serviced - answered "not on this machine"
	 * for every machine and never appeared in a movie at all. The buttons
	 * existed everywhere except where a person could press them.
	 *
	 * They are active exactly when there is something to swap. One disc is a
	 * machine with no disc controls, which is most of them, and offering a
	 * changer for a single disc would be three columns of nothing in every
	 * movie ever recorded here. */
	if (index == BTN_DISC_SWAP || index == BTN_DISC_PREV || index == BTN_DISC_NEXT)
		return g_machine == MACHINE_DC && g_discs.size() >= 2 ? 1 : 0;

	if (index < 0 || index >= BTN_COUNT) return 0;
	const int port = index / BTN_PER_PORT;
	const int wire = index % BTN_PER_PORT;
	const MapleDeviceType device = g_portDevice[port];

	if (wire == BTN_MOUSE_LEFT || wire == BTN_MOUSE_MIDDLE || wire == BTN_MOUSE_RIGHT)
		return device == MDT_Mouse ? 1 : 0;
	/* RELOAD is not a button on any controller: it is the gun's second action,
	 * and maple_lightgun is the only thing that reads it. */
	if (wire == BTN_RELOAD)
		return device == MDT_LightGun ? 1 : 0;

	static const u32 bit[] = {
		DC_DPAD_UP, DC_DPAD_DOWN, DC_DPAD_LEFT, DC_DPAD_RIGHT,
		DC_BTN_A, DC_BTN_B, DC_BTN_C, DC_BTN_X, DC_BTN_Y, DC_BTN_Z,
		DC_BTN_D, DC_BTN_START,
		DC_DPAD2_UP, DC_DPAD2_DOWN, DC_DPAD2_LEFT, DC_DPAD2_RIGHT,
	};
	if (wire >= (int)(sizeof(bit) / sizeof(bit[0]))) return 0;
	return (DeviceButtonMask(device) & bit[wire]) == 0 ? 1 : 0;
}

ECL_EXPORT int IsAxisActive(int index)
{
	if (IsArcade()) return index >= 0 && index < ARC_AXIS_COUNT ? 1 : 0;
	if (index < 0 || index >= AXIS_COUNT) return 0;
	const int wire = index % AXIS_PER_PORT;
	const MapleDeviceType device = g_portDevice[index / AXIS_PER_PORT];

	switch (wire)
	{
		/* the stick and the triggers: the controller family's analog half,
		 * which the two STICKS do not have (both answer 0x80 to every axis) */
		case AXIS_X: case AXIS_Y: case AXIS_LTRIG: case AXIS_RTRIG:
			return device == MDT_SegaController || device == MDT_SegaControllerXL ? 1 : 0;
		/* the second stick is the PantherDC's alone */
		case AXIS_X2: case AXIS_Y2:
			return device == MDT_SegaControllerXL ? 1 : 0;
		case AXIS_MOUSE_X: case AXIS_MOUSE_Y: case AXIS_MOUSE_WHEEL:
			return device == MDT_Mouse ? 1 : 0;
		case AXIS_GUN_X: case AXIS_GUN_Y:
			return device == MDT_LightGun ? 1 : 0;
		default:
			return 0;
	}
}

ECL_EXPORT void SetAxis(int index, int value)
{
	if (index >= 0 && index < AXIS_COUNT) g_axes[index] = (int16_t)value;
}

ECL_EXPORT uint32_t *GetVideoBgra(void);

ECL_EXPORT void FrameAdvance(uint64_t packed)
{
#if defined(CHIMERA_GUEST_VK)
	/* before the machine steps: has a load left the Vulkan renderer's objects
	 * on a device that is gone? And the frame about to be drawn goes into the
	 * context's other image. */
	ChimeraCheckVulkanDevice();
	if (g_vkUp)
		chimera_vk_frame_taken();
	g_vkFetched = false;
#endif
#if defined(CHIMERA_GUEST_GL)
	g_glFetched = false;
#endif
	/* Two input channels, and a frame is the UNION of them: the first 64
	 * buttons arrive packed in this call, while the gate harness (and any
	 * controller wider than 64) drives SetButton.
	 *
	 * FOUR PORTS IS WIDER THAN 64. Shifting a uint64_t by 64 or more is
	 * undefined, not zero, so the packed channel stops where it runs out and
	 * the rest of the wire is SetButton's alone - which is what Chimera uses
	 * for a controller this wide anyway. */
	for (int i = 0; i < BTN_TOTAL; i++)
		g_buttons[i] = g_setButtons[i] || (i < 64 && ((packed >> i) & 1));

	ServiceDiscSwap();
	/* the edges the selector reads are against the PREVIOUS frame's levels */
	memcpy(g_prevButtons, g_buttons, sizeof g_prevButtons);

	g_inputRead = 0;
	g_nsamples = 0;
	ApplyInput();

	if (g_loaded)
		emu.run();

#if defined(CHIMERA_GUEST_GL)
	/* The OpenGL and Vulkan renderers: the picture is read out of the renderer
	 * on every frame, whether the frontend asks for it or not. Reading it
	 * changes more than g_video: the heap, the driver's state (Mesa's own, in
	 * this memory, under opengl) and the last frame patch 0020 keeps. So a
	 * frame not read out, as a Turbo seek runs them, left a state megabytes
	 * apart from one stored on the same frame played (Chimera's turbo states
	 * check). Chimera's owner chose this for the cores that draw on the GPU on
	 * 2026-12-11: draw always, and Turbo skips only what is copied out; here
	 * the frontend's own copy of g_video. */
	if (g_loaded && (chimera_gl_available() || g_vkUp))
	{
		GetVideoBgra();
		g_glFetched = true;
	}
#endif
}

/* ---- the GD-ROM lid (BTN_DISC_SWAP) ----------------------------------- */
/* Out of the extern "C" block the exports live in: this one is ours, it throws
 * (insertDisk does), and C linkage on a function that catches is a lie. */
}  /* extern "C" */


/* Every disc the project gave, in the order it gave them. The first is the one
 * the machine booted; the lid moves through the rest and wraps. */

/* Act on the EDGES of the lid button, once a frame.
 *
 * Pressing opens the lid: the drive reports no disc, which is what a game
 * waiting for the next one is looking for. Releasing closes it on the next
 * disc, and insertDisk leaves the drive busy for a second of SH4 time while it
 * spins up - the game sees a real swap, not bytes that changed underneath it.
 *
 * Doing both in one frame would be wrong: the guest polls the drive, and a lid
 * that opened and shut between two polls never opened at all. Holding the
 * button is how long the lid is up, which is the player's decision and so
 * belongs in the movie. */
static void ServiceDiscSwap()
{
	if (g_machine != MACHINE_DC || g_discs.size() < 2) return;

	/* The selector moves on the PRESS and wraps in both directions. It touches
	 * no hardware: choosing a disc is not putting one in, and a machine whose
	 * drive reacted to the selector would be swapping discs nobody asked for.
	 *
	 * It wraps because the changer it stands for does - and because a selector
	 * that runs off the end is exactly the bug issue #47 was: past the last
	 * disc it read as "put the first one in", so on a two-disc machine a second
	 * Next silently reinserted disc one and no arrangement of presses could
	 * reach disc two again. */
	const size_t count = g_discs.size();
	const bool prev = g_buttons[BTN_DISC_PREV] && !g_prevButtons[BTN_DISC_PREV];
	const bool next = g_buttons[BTN_DISC_NEXT] && !g_prevButtons[BTN_DISC_NEXT];
	if (prev) g_discSelected = (g_discSelected + count - 1) % count;
	if (next) g_discSelected = (g_discSelected + 1) % count;
	/* Which disc is selected is otherwise invisible, and somebody who cannot
	 * see it cannot tell a selector that moved from one that did not. */
	if (prev || next)
		NOTICE_LOG(GDROM, "disc selector: %u of %u (%s)",
			(unsigned)(g_discSelected + 1), (unsigned)count,
			g_discs[g_discSelected].c_str());

	const uint8_t open = g_buttons[BTN_DISC_SWAP];
	if (open == g_lidWasOpen) return;
	g_lidWasOpen = open;

	if (open)
	{
		gdr::openLid();
		return;
	}

	/* Closing the lid puts the SELECTED disc in. With the selector untouched
	 * that is still the next one, so the lid on its own behaves as it always
	 * did and a movie that only ever pressed Disc Swap replays unchanged. */
	if (g_discSelected == g_discIndex) g_discSelected = (g_discIndex + 1) % count;
	g_discIndex = g_discSelected;
	try
	{
		gdr::insertDisk(g_discs[g_discIndex]);
	}
	catch (const FlycastException &e)
	{
		/* The disc the project supplied will not load. Say so and leave the
		 * lid open rather than pretending a disc went in: a machine that
		 * believes it has one it cannot read is worse than one that knows it
		 * is empty. */
		WARN_LOG(GDROM, "disc %u (%s) will not load: %s",
			(unsigned)g_discIndex, g_discs[g_discIndex].c_str(), e.what());
		gdr::openLid();
	}
}

extern "C" {

/* The picture, from the software renderer (waterbox/refsw-renderer.cpp). A
 * frame the machine never rendered leaves the last one standing, which is what
 * the hardware does too: the video hardware keeps scanning out whatever is in
 * the framebuffer. */
extern "C" const uint32_t *chimera_refsw_frame(int *width, int *height);

/* A vertical arcade game, turned the way its cabinet's monitor was mounted.
 * Flycast marks such a set in its table (ROT270) and raises Rotate90 for it,
 * which its own renderers honour on the way to the screen; this core reads the
 * frame back before that, so the turn is made here, once, on the readback -
 * and only when the project asks (the rotation setting), because either way
 * the machine ran the same. A 640x480 frame becomes 480x640; the buffer has
 * room for it. */
static void RotateForCabinet()
{
	if (!g_rotateForCabinet || !config::Rotate90) return;
	const int w = g_videoWidth, h = g_videoHeight;
	if (w <= 0 || h <= 0 || (size_t)w * h > VIDEO_CAPACITY) return;
	uint32_t *turned = g_turned;
	/* 270 degrees: the frame's left edge becomes the bottom, so a shooter
	 * whose scroll ran right-to-left in the sideways frame reads upwards */
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			turned[(size_t)(w - 1 - x) * h + y] = g_video[(size_t)y * w + x];
	memcpy(g_video, turned, (size_t)w * h * sizeof(uint32_t));
	g_videoWidth = h;
	g_videoHeight = w;
}

ECL_EXPORT uint32_t *GetVideoBgra(void)
{
#if defined(CHIMERA_GUEST_GL)
	if (chimera_gl_available() || g_vkUp)
	{
		/* read out already, at the end of this frame (FrameAdvance) */
		if (g_glFetched)
			return g_video;
		/* Flycast already knows how to get its own picture back: the renderer
		 * keeps it in a framebuffer of its own and hands it over through
		 * GetLastFrame, which is what a screenshot takes. Reading framebuffer
		 * 0 instead reads whatever was left lying there. It arrives as RGB
		 * rows; the frontend wants BGRA. */
		static std::vector<u8> rgb;
		int w = 0, h = 0;
		bool have = false;
#if defined(CHIMERA_GUEST_VK)
		/* (Vulkan) already fetched for this frame, by StateSaving below: what
		 * the renderer would hand out now may be a frame not yet shown */
		if (g_vkUp && g_vkFetched)
			return g_video;
		/* (Vulkan) between a load and the next frame the renderer's objects
		 * are a device's that is gone: the picture is the one the state
		 * brought */
		if (g_vkUp && chimera_vk_device_now() != g_vkDevice)
			return g_video;
#endif
#if defined(CHIMERA_GUEST_VK)
		/* (Vulkan) upstream shows a frame when the game points the display at
		 * it, a field or two after drawing it. The OpenGL and software
		 * renderers of this core hand a frame out in the field it was drawn,
		 * so the Vulkan one is made to: the same movie shows the same picture
		 * on the same frame whichever draws it. */
		if (g_vkUp && renderer != nullptr)
			chimera_vk_show_pending_frame();
#endif
		have = renderer != nullptr && renderer->GetLastFrame(rgb, w, h) && w > 0 && h > 0;
		if (have)
		{
			/* the frame the renderer drew, at whatever internalResolution
			 * asked for - never larger than the buffer declared for the
			 * largest scale, because the host clamps to that too */
			if (w > DC_WIDTH * g_videoScale) w = DC_WIDTH * g_videoScale;
			if (h > DC_HEIGHT * g_videoScale) h = DC_HEIGHT * g_videoScale;
			if ((size_t)w * h > VIDEO_CAPACITY) { h = VIDEO_CAPACITY / w; }
			g_videoWidth = w;
			g_videoHeight = h;

			for (int y = 0; y < h; y++)
			{
				const uint8_t *src = &rgb[(size_t)y * w * 3];
				uint32_t *dst = &g_video[(size_t)y * w];
				for (int x = 0; x < w; x++, src += 3)
					dst[x] = 0xFF000000u | (src[0] << 16) | (src[1] << 8) | src[2];
			}
			RotateForCabinet();
		}
		return g_video;
	}
#endif

	int w = 0, h = 0;
	const uint32_t *frame = chimera_refsw_frame(&w, &h);
	g_videoWidth = w;
	g_videoHeight = h;
	memcpy(g_video, frame, (size_t)w * h * sizeof(uint32_t));
	RotateForCabinet();
	return g_video;
}

/* Turbo (optional guest ABI group): while off the core must produce no picture
 * and must otherwise be exactly the machine it would have been. run-gate.sh's
 * turbo leg is the proof - N undrawn frames plus one drawn one come out byte for
 * byte the same machine, and the same picture, as N+1 drawn ones. */
ECL_EXPORT void SetRenderingEnabled(int on) { chimera_render_enabled = on != 0; }

/* Told after every load of the machine - a savestate, a branch file, a
 * greenzone restore - with the machine stopped and before it runs again. The
 * only thing this core keeps that a load invalidates is the GL renderer's
 * claim about which context its objects came from, and the claim a state made
 * BEFORE the renderer ever looked is the one that was believed and should not
 * have been (chimera issue 126). Set after the load, so the load cannot wipe
 * it - and this flag is invisible memory, so it could not anyway. */
ECL_EXPORT void StateLoaded(void)
{
	chimera_gl_state_loaded = 1;
#if defined(CHIMERA_GUEST_VK)
	g_vkStateLoaded = true;
#endif
}

/* Told before every state the engine takes, the machine stopped between two
 * frames. The GL renderer keeps one thing a state does not hold and a load
 * cannot make again: the last frame it drew, which is the picture of every
 * frame the game draws nothing in. When nobody read that frame - GetVideoBgra
 * above was not asked, so g_video is an older picture - it is copied into the
 * core's own memory here, and the rebuild after a load puts it back (patch
 * 0020, chimera issue 190). Nothing to do for the reference rasteriser, whose
 * frame is memory already, nor for Mesa inside the sandbox, which is too. */
#if defined(CHIMERA_GUEST_GL)
void chimera_gl_state_saving(void);
#endif
ECL_EXPORT void StateSaving(void)
{
	/* The reference rasteriser: the picture handed out (g_video) is in a
	 * state, because the card renderers below hand it out after a load, but
	 * it is written only when the frontend reads the picture, which a Turbo
	 * seek does not. So the rasteriser's frame is copied into it here too,
	 * and a state holds this frame's picture whether the frame was shown or
	 * not (Chimera's turbo states check). */
#if defined(CHIMERA_GUEST_GL)
	if (!chimera_gl_available() && !g_vkUp)
#endif
		GetVideoBgra();
#if defined(CHIMERA_GUEST_GL)
	if (chimera_gl_available() && renderer != nullptr)
		chimera_gl_state_saving();
#endif
#if defined(CHIMERA_GUEST_VK)
	/* The Vulkan renderer's last frame is an image on the card, and a load
	 * leaves the renderer on a new device with no frame at all. The picture
	 * the frontend is handed lives in g_video, which IS in a state: so the
	 * frame is fetched into it now, and after a load GetVideoBgra goes on
	 * handing out that picture until the game draws another. Not when the
	 * renderer's objects are another device's - a state taken after a load
	 * and before the next frame, where g_video is already what the load
	 * brought. */
	if (g_vkUp && renderer != nullptr)
	{
		const uint64_t live = chimera_vk_device_now();
		if (live != 0 && live == g_vkDevice)
		{
			GetVideoBgra();   /* shows a frame drawn and not yet handed out, too */
			g_vkFetched = true;
		}
	}
#endif
}

ECL_EXPORT int GetVideoWidth(void) { return g_videoWidth; }
ECL_EXPORT int GetVideoHeight(void) { return g_videoHeight; }

/* The AICA's samples reach the frame buffer through WriteSample, which is
 * defined above the export block (C++ linkage - Flycast declares it). */
ECL_EXPORT int16_t *GetAudio(void) { return g_soundOut; }
ECL_EXPORT int GetAudioSampleCount(void) { return g_nsamples; }

/* 59.94Hz, the NTSC Dreamcast's rate, as the exact ratio rather than a float */
ECL_EXPORT int GetVsyncNumerator(void) { return 60000; }
ECL_EXPORT int GetVsyncDenominator(void) { return 1001; }

ECL_EXPORT int InputWasRead(void) { return g_inputRead; }

/* ---------------------------------------------------------------------------
 * Memory domains. M1 exposes the one that matters for a movie: the 16MB of
 * system RAM. VRAM, the AICA's own RAM and the flash follow once the gate is
 * green on this one.
 */
/* The domains a movie and a watch window need. System RAM is the machine's
 * memory; VRAM is what the PVR draws from and where a renderer's output will
 * land (M3); the AICA's sound RAM is where samples and the sound CPU's own
 * program live. Each is a plain pointer into the guest's heap, because with no
 * virtual memory (see vmem-stub.cpp) that is exactly what Flycast allocated. */
struct Domain { const char *name; u8 *(*ptr)(); int64_t (*size)(); };

static u8 *RamPtr() { return &mem_b[0]; }
static int64_t RamSize() { return settings.platform.ram_size; }
static u8 *VramPtr() { return &vram[0]; }
static int64_t VramSize() { return settings.platform.vram_size; }
static u8 *AramPtr() { return &aica::aica_ram[0]; }
static int64_t AramSize() { return settings.platform.aram_size; }

static u8 *FlashPtr() { return nvmem::getFlashData(); }
static int64_t FlashSize() { return settings.platform.flash_size; }

static const Domain g_domains[] = {
	{ "System RAM", RamPtr, RamSize },
	{ "VRAM", VramPtr, VramSize },
	{ "Sound RAM", AramPtr, AramSize },
	/* The flash is where the machine keeps what it is: region, language, the
	 * date, the console id, and whatever a game wrote to the system area. A
	 * watch window that cannot see it cannot see why two machines differ. */
	{ "Flash", FlashPtr, FlashSize },
};
#define DOMAIN_COUNT ((int)(sizeof(g_domains) / sizeof(g_domains[0])))

ECL_EXPORT int GetMemoryDomainCount(void) { return DOMAIN_COUNT; }

ECL_EXPORT const char *GetMemoryDomainName(int which)
{
	return (which >= 0 && which < DOMAIN_COUNT) ? g_domains[which].name : nullptr;
}

ECL_EXPORT uint8_t *GetMemoryDomainPtr(int which)
{
	return (which >= 0 && which < DOMAIN_COUNT) ? g_domains[which].ptr() : nullptr;
}

ECL_EXPORT int64_t GetMemoryDomainSize(int which)
{
	return (which >= 0 && which < DOMAIN_COUNT) ? g_domains[which].size() : 0;
}

ECL_EXPORT int GetMemoryDomainWritable(int which)
{
	return (which >= 0 && which < DOMAIN_COUNT) ? 1 : 0;
}

/* ---------------------------------------------------------------------------
 * Save data: the memory cards.
 *
 * A Dreamcast keeps saves on a VMU, which is a 128KB flash chip inside the
 * controller - and on a desktop Flycast keeps that in a file next to the
 * emulator. A sandboxed core has nowhere to put a file, and a movie that
 * depends on a save nobody can see is not reproducible, so patches/0002 hands
 * the flash over here instead and it travels through Chimera's save-data
 * channel like any other persistent data.
 */
#define MAX_VMUS 4

static struct {
	char name[300]; /* a card's name, or a rom set's file name plus a suffix */
	uint8_t *flash;
	unsigned size;
} g_vmus[MAX_VMUS];
static int g_vmuCount;

} /* extern "C" */

extern "C" bool chimera_register_vmu(const char *port, uint8_t *flash, unsigned size)
{
	if (g_vmuCount >= MAX_VMUS)
		return false;
	snprintf(g_vmus[g_vmuCount].name, sizeof(g_vmus[g_vmuCount].name), "vmu_%s.bin", port);
	g_vmus[g_vmuCount].flash = flash;
	g_vmus[g_vmuCount].size = size;
	g_vmuCount++;

	/* What the project starts with already saved on this card.
	 *
	 * A card the frontend mounted under the name this one exports is read
	 * straight into the flash the machine is about to use. It happens HERE
	 * because here is where the machine is being built - during Init, before
	 * seal - so the contents land in the sealed baseline and a savestate
	 * carries only what the game has written since, not the card.
	 *
	 * Upstream would have opened its own file for this; a sandboxed core has
	 * no save directory, and the project is where saves come from. Nothing
	 * mounted means a fresh card, which Flycast formats for itself. */
	if (FILE *f = fopen(g_vmus[g_vmuCount - 1].name, "rb"))
	{
		const size_t got = fread(flash, 1, size, f);
		fclose(f);
		if (got != size)
			fprintf(stderr, "chimera: %s is %zu bytes, not %u; the rest is left blank\n",
				g_vmus[g_vmuCount - 1].name, got, size);
	}
	return true;
}

/* The arcade board's memory, through the same channel as the cards: the JVS
 * board's EEPROM (NAOMI and NAOMI 2; the Atomiswave has none) and the bios's
 * battery-backed RAM. Named as upstream names its own files - the rom set's
 * file name plus .eeprom / .nvmem - because that is the name Flycast reads
 * at power-on, so a project that mounts an export back seeds the board
 * through upstream's own path (the save-data slot; patch 0016 lets the read
 * stand and stops only the write). Registered after loadGame, which is when
 * the board exists; the buffers are the live ones, so an export is what the
 * board holds at that moment. */
static void RegisterArcadeSaves()
{
	const std::string stem = settings.content.fileName;
	if (EEPROM != nullptr && g_vmuCount < MAX_VMUS)
	{
		snprintf(g_vmus[g_vmuCount].name, sizeof(g_vmus[g_vmuCount].name), "%s.eeprom", stem.c_str());
		g_vmus[g_vmuCount].flash = EEPROM;
		g_vmus[g_vmuCount].size = 0x80;
		g_vmuCount++;
	}
	if (nvmem::getFlashData() != nullptr && settings.platform.flash_size > 0 && g_vmuCount < MAX_VMUS)
	{
		snprintf(g_vmus[g_vmuCount].name, sizeof(g_vmus[g_vmuCount].name), "%s.nvmem", stem.c_str());
		g_vmus[g_vmuCount].flash = nvmem::getFlashData();
		g_vmus[g_vmuCount].size = settings.platform.flash_size;
		g_vmuCount++;
	}
}

extern "C" {

ECL_EXPORT int32_t GetSaveDataFileCount(void) { return g_vmuCount; }

ECL_EXPORT const char *GetSaveDataFileName(int32_t i)
{
	return (i >= 0 && i < g_vmuCount) ? g_vmus[i].name : nullptr;
}

ECL_EXPORT int64_t GetSaveDataFileSize(int32_t i)
{
	return (i >= 0 && i < g_vmuCount) ? g_vmus[i].size : 0;
}

ECL_EXPORT const uint8_t *GetSaveDataFileBuffer(int32_t i)
{
	return (i >= 0 && i < g_vmuCount) ? g_vmus[i].flash : nullptr;
}

#if defined(CHIMERA_GUEST_GL)
/* A host with a real GL context offers it here, BEFORE Init, because Init is
 * where the renderer is chosen. Taking the offer is a separate decision made
 * there, from the project's renderer setting: a core handed a GPU that nobody
 * asked for still draws in software. */
ECL_EXPORT void SetGpuBridge(uint64_t addr)
{
	chimera_gl_bridge_offer((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))addr);
}
#endif

#if defined(CHIMERA_GUEST_VK)
/* The Vulkan bridge, offered beside the OpenGL one and before Init; the
 * Renderer setting decides whether it is used ("vulkan-hw"). */
ECL_EXPORT void SetVulkanBridge(uint64_t addr)
{
	chimera_vk_bridge_offer(addr);
}
#endif

} /* extern "C" */
