#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <libretro.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include "system_folder.h"
#include <retro_dirent.h>
#include <retro_miscellaneous.h>

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
#include <glsm/glsmsym.h>
#else
/* Targets built without a GL renderer - iOS, for one - still need a glsm_ctl
 * for the callers below. glsmsym.h cannot be included for it: its prototypes
 * are desktop-GL typed (GLclampd, GLdouble), and glsm.h only supplies those
 * typedefs when one of the HAVE_OPENGLES* defines is set, while the headers
 * rglgen pulls in on iOS are ES ones that do not carry them. glsm.h alone is
 * enough here - the stub needs the enum and nothing else. */
#include <glsm/glsm.h>
bool glsm_ctl(enum glsm_state_ctl state, void *data) { return false; }
#endif

#include <mupen64plus-next_common.h>
#include "api/m64p_frontend.h"
#include "api/config.h"
#include "plugin/plugin.h"
#include "plugin/dummy_video.h"
#include "api/m64p_types.h"
/* region 14 / Phase 2d (increment 9): mupencorestop is aliased to
 * g_dev.r4300.new_dynarec_hot_state.stop on x64 (see r4300.h); this TU uses it,
 * so it needs the complete struct device (main.h alone only forward-declares
 * g_dev). */
#include "device/device.h"
#include "device/r4300/r4300.h"
#if defined(HAVE_LIBNX) && defined(NEW_DYNAREC)
#include "device/r4300/new_dynarec/arm64/switch_jit.h"
#endif
#include "device/memory/m64p_memory.h"
#include "main/main.h"
#include "backends/libretro_clock.h"
#include "main/cheat.h"
#include "main/version.h"
#include "main/savestates.h"
#include "device/dd/disk.h"
#include "device/rcp/pi/pi_controller.h"
#include "device/pif/pif.h"
#include "device/pif/cic.h"
#include "main/rom.h"
#include "libretro_memory.h"
#include "libretro_core_options.h"
#include "patch_manager/patch_manager.h"

/* Cxd4 RSP */
#include "../mupen64plus-rsp-cxd4/config.h"
#include "plugin/audio_libretro/audio_plugin.h"
#include "device/rcp/ai/ai_controller.h"
#include "device/rcp/vi/vi_pace.h"
#include "../mupen64plus-rsp-hle/src/resample_hq.h"
#include "../Graphics/plugin.h"

#ifdef HAVE_THR_AL
#include "../mupen64plus-video-angrylion/vdac.h"
#endif

/* libretro-fork compat: legacy CONT_* controller-presence + M64CMD_DDROM_OPEN +
 * mempak format defaults, retained for the fork's libretro glue (next dropped
 * these names but the underlying values are unchanged). */
#ifndef CONT_NONE
#define CONT_NONE     0
#define CONT_JOYPAD   1
#define CONT_MOUSE    2
#define CONT_GCN      4
#endif
#ifndef M64CMD_DDROM_OPEN
#define M64CMD_DDROM_OPEN 25
#endif
#ifndef DEFAULT_MEMPAK_DEVICEID
#define DEFAULT_MEMPAK_DEVICEID 0x0500
#define DEFAULT_MEMPAK_BANKS    1
#define DEFAULT_MEMPAK_VERSION  0
#endif

#ifndef PRESCALE_WIDTH
#define PRESCALE_WIDTH  640
#endif

#ifndef PRESCALE_HEIGHT
#define PRESCALE_HEIGHT 625
#endif


/* forward declarations */
int InitGfx(void);
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
int glide64InitGfx(void);
void gles2n64_reset(void);
#endif
#if defined(HAVE_RICE)
extern int  riceRomOpen(void);
extern void riceRomClosed(void);
#endif

#ifdef HAVE_GLIDEN64
#include "../mupen64plus-video-gliden64/src/Graphics/VulkanContext/vk_device.h"
#include "../mupen64plus-video-gliden64/src/Graphics/VulkanContext/vk_ContextImpl.h"
#endif
#ifdef HAVE_GLIDE64
#include "../mupen64plus-video-glide64/src/Glitch64/glide.h"
#include "../mupen64plus-video-glide64/src/Glitch64/glitch64_vk.h"
#endif
#ifdef HAVE_RICE
#include "../mupen64plus-video-rice/src/RiceVk.h"
#endif
#ifdef HAVE_GLN64
#include "../mupen64plus-video-gln64/src/gln64Vk.h"
#endif

#if defined(HAVE_PARALLEL)
#include "../mupen64plus-video-paraLLEl/parallel.h"
#endif

#if defined(HAVE_PARALLEL) || defined(HAVE_GLIDEN64)
static struct retro_hw_render_callback hw_render;
static struct retro_hw_render_context_negotiation_interface_vulkan hw_context_negotiation;
#endif

#if defined(HAVE_GLIDEN64) && defined(HAVE_VKR_D3D)
#include <libretro_d3d11.h>
/* GLideN64's renderer (and Glide64's, Rice's and glN64's through it) on the
 * frontend's D3D11 device rather than a Vulkan one */
static bool vkr_on_d3d11 = false;
static struct retro_hw_render_context_negotiation_interface_d3d11 d3d11_negotiation;
#include <libretro_d3d12.h>
/* or on its D3D12 device and queue */
static bool vkr_on_d3d12 = false;
static struct retro_hw_render_context_negotiation_interface_d3d12 d3d12_negotiation;
#include <libretro_d3d9.h>
/* or on its Direct3D 9 device */
static bool vkr_on_d3d9 = false;
#endif

#if defined(HAVE_GLIDEN64) && defined(HAVE_DEKO3D)
/* or, on the Switch, on its deko3d device, the only one the build has a
 * renderer of that kind for there; the Switch 2's has Vulkan's as well */
#include <libretro_deko3d.h>
#ifndef HAVE_DEKO3D_VULKAN
#define HAVE_DEKO3D_ALONE
#endif
/* and whether it is on that */
static bool vkr_on_deko3d = false;
#endif

#if defined(HAVE_GLIDEN64) && defined(HAVE_VKR_METAL)
/* or on its Metal device and queue, and whether it is */
#include <libretro_metal.h>
static bool vkr_on_metal = false;
/* the option names Metal: asked for whatever the frontend's driver is */
static bool vkr_metal_asked = false;
#endif

#if defined(HAVE_PARALLEL)
static const struct retro_hw_render_interface_vulkan *vulkan;
static void reset_upscaler_options(void);
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
/* aleck64_e90_gl.c: composites the E90 sprite overlay on the GPU */
void aleck64_e90_gl_draw(unsigned out_width, unsigned out_height);
void aleck64_e90_gl_context_reset(void);
void aleck64_e90_gl_destroy(void);
#else
#define aleck64_e90_gl_draw(w, h) ((void)0)
#define aleck64_e90_gl_context_reset() ((void)0)
#define aleck64_e90_gl_destroy() ((void)0)
#endif

#define ISHEXDEC ((codeLine[cursor]>='0') && (codeLine[cursor]<='9')) || ((codeLine[cursor]>='a') && (codeLine[cursor]<='f')) || ((codeLine[cursor]>='A') && (codeLine[cursor]<='F'))

/* Forward declarations.
 * inputGetKeys_default_descriptor lives in
 * mupen64plus-core/src/plugin/emulate_game_controller_via_libretro.c
 * and re-publishes the libretro input descriptors based on the current
 * value of alternate_mapping. Called from update_variables() so a flip
 * of the alt-map core option takes effect without restarting the core.
 */
extern void inputGetKeys_default_descriptor(void);

struct retro_perf_callback perf_cb;
retro_get_cpu_features_t perf_get_cpu_features_cb = NULL;

retro_log_printf_t log_cb                         = NULL;
retro_video_refresh_t video_cb                    = NULL;
retro_input_poll_t poll_cb                        = NULL;
retro_input_state_t input_cb                      = NULL;
retro_audio_sample_batch_t audio_batch_cb         = NULL;
uint32_t CountPerScanlineOverride = 0;
retro_environment_t environ_cb                    = NULL;
/* mupen64plus-next core globals consumed by the adopted main.c/rom.c */
uint32_t CountPerOp = 0;
/* ari64: alias GoldenEye's demand-paged segment onto the ROM (see
 * tlb_speed_hacks). Read at startup; applied at dynarec init and on
 * savestate load. */
int goldeneye_tlb_hack = 1;
uint32_t CountPerOpDenomPot = 0;
uint32_t ForceDisableExtraMem = 0;
uint32_t EnableThreadedRenderer = 0;
char* retro_dd_path_img = NULL;
char* retro_dd_path_rom = NULL;
/* fork-specific frame/sync globals (declared extern above; defined here) */
int frame_break = 0;
int g_count_per_scanline = 0;
int g_force_parallel_sync = 0;
/* controller c-button state + transferpak paths (next libretro globals) */
int r_cbutton, l_cbutton, d_cbutton, u_cbutton;
char* retro_transferpak_rom_path = NULL;
char* retro_transferpak_ram_path = NULL;

uint32_t IgnoreTLBExceptions = 0;

/* Implemented in mupen64plus-core/src/plugin/audio_libretro/
 * audio_backend_libretro.c. flush_audio_libretro drains the per-frame
 * accumulator into a single audio_batch_cb at end-of-retro_run;
 * get_audio_sample_rate_libretro returns the most recent rate the N64
 * game requested via MTC0 of AI_DACRATE_REG, or a sane default before
 * the game's first AI write. */
extern void     init_audio_libretro(void);
extern void     deinit_audio_libretro(void);
extern void     flush_audio_libretro(void);
extern double   get_audio_sample_rate_libretro(void);

struct retro_rumble_interface rumble;

#define SUBSYSTEM_CART_DISK 0x0101
#define SUBSYSTEM_TRANSFER_PAK 0x0102

/* a subsystem's saves are only kept for the slots that declare them */
static const struct retro_subsystem_memory_info n64_cart_memory[] = {
   { "srm", RETRO_MEMORY_SAVE_RAM }
};

static const struct retro_subsystem_rom_info n64_cart_disk[] = {
   { "Cartridge", "n64|z64|v64|bin", false, false, false, n64_cart_memory, 1 },
   /* by its path: the drive's image is read into its own memory */
   { "Disk",      "ndd|bin",         true,  false, false, NULL, 0 },
   { NULL }
};

/* the Game Boy cart in every port set to the Transfer Pak */
static const struct retro_subsystem_rom_info n64_transfer_pak[] = {
   { "Game Boy Save", "sav|srm",         true,  false, false, NULL, 0 },
   { "Game Boy ROM",  "gb|gbc",          true,  false, true,  NULL, 0 },
   { "Cartridge",     "n64|z64|v64|bin", false, false, true,  n64_cart_memory, 1 },
   { NULL }
};

static const struct retro_subsystem_info subsystems[] = {
   { "Cartridge and Disk", "n64_cart_disk", n64_cart_disk, 2, SUBSYSTEM_CART_DISK},
   { "Transfer Pak", "n64_transfer_pak", n64_transfer_pak, 3, SUBSYSTEM_TRANSFER_PAK},
   { NULL }
};

static bool transfer_pak_from_subsystem;

static void set_transfer_pak_path(char** dst, const char* path)
{
   free(*dst);
   *dst = (path && path[0]) ? strdup(path) : NULL;
}

/* without the subsystem, a <content>.gb / .gbc next to the cartridge is the
 * Game Boy cart and a <content>.sav its save */
static void find_transfer_pak_sidecars(const char* content)
{
   static const char* const rom_exts[] = { ".gb", ".gbc", ".GB", ".GBC" };
   char path[PATH_MAX_LENGTH];
   const char* ext;
   size_t base, i;

   set_transfer_pak_path(&retro_transferpak_rom_path, NULL);
   set_transfer_pak_path(&retro_transferpak_ram_path, NULL);
   if (!content || !content[0])
      return;

   ext = path_get_extension(content);
   base = strlen(content) - ((ext && ext[0]) ? strlen(ext) + 1 : 0);
   if (base + 5 >= sizeof(path))
      return;
   memcpy(path, content, base);

   for (i = 0; i < sizeof(rom_exts) / sizeof(rom_exts[0]); i++)
   {
      strcpy(path + base, rom_exts[i]);
      if (path_is_valid(path))
      {
         set_transfer_pak_path(&retro_transferpak_rom_path, path);
         break;
      }
   }
   if (!retro_transferpak_rom_path)
      return;

   strcpy(path + base, ".sav");
   if (path_is_valid(path))
      set_transfer_pak_path(&retro_transferpak_ram_path, path);
}

save_memory_data saved_memory;

static bool stop_stepping;
extern unsigned int r4300_emumode;
extern unsigned int r4300_jit_backend;
int g_real_stop = 0; /* genuine emulation stop, vs per-frame mupencorestop yield */
/* Set while content is being torn down (retro_unload_game), cleared on the
 * next load (retro_load_game). Unlike g_real_stop it has a per-content
 * lifecycle, and unlike mupencorestop it is not toggled every frame. The RSP
 * plugin's run loop polls it so a stale task cannot spin forever in the
 * close-content EmuThreadStep(): parallel-rsp's DoRspCycles otherwise loops
 * until SP_STATUS_HALT, which a torn-down task never reaches. */
int g_rsp_force_halt = 0;
extern int frame_break; /* r4300: unwinds the CPU cores at the frame boundary */

float polygonOffsetFactor           = 0.0f;
float polygonOffsetUnits            = 0.0f;

static bool vulkan_inited           = false;
static bool gliden64_on_vulkan      = false;
/* Glide64 drawing through Glitch64's Vulkan backend */
static bool glide64_on_vulkan       = false;
/* Rice drawing through GLideN64's Vulkan renderer (RiceVk.h) */
static bool rice_on_vulkan          = false;
/* glN64 drawing through GLideN64's Vulkan renderer (gln64Vk.h) */
static bool gln64_on_vulkan         = false;
static bool gl_inited               = false;

int astick_deadzone                       = 0;
int astick_snap_active                    = 0;
int astick_snap_max_angle                 = 15;
int astick_snap_min_displacement_percent  = 70;
int astick_sensitivity                    = 100;
int first_time                            = 1;
static bool frame_latched                 = false; /* a renderer finished a frame this slice */

static uint8_t* cart_data           = NULL; /* in the cartridge's own memory, the frontend's, or: */
static bool     cart_owned          = false; /* malloc'd here */
static uint32_t cart_size           = 0;
static uint8_t* disk_data           = NULL;
static uint32_t disk_size           = 0;
/* Set from the 64DD Hardware core option, read at content load. */
static bool     dd_hardware         = false;

static unsigned retro_filtering     = 0;
static unsigned retro_dithering     = 0;
static bool     reinit_screen       = false;
static bool     first_context_reset = false;
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
/* what context_reset drew, up to the first VI, has yet to be shown */
static bool     first_field_kept    = false;
#endif
static bool     context_setup_first_init = false;
static bool     emu_initialized     = false;

/* The video plugin's drawing parked while the frontend has no context
 * for it: RetroArch closing content destroys the context first, then
 * unloads the game, and retro_unload_game() runs the CPU on to a stop,
 * which can hand the RDP another list. A renderer drawing then wrote
 * through what the context had held (Glide64 on Vulkan, GLideN64 on GL
 * without buffer storage) and the frontend crashed at exit. Parked, the
 * dummy plugin takes the lists and the screen updates; the real ones
 * come back with the next context. The software renderer needs none. */
static gfx_plugin_functions gfx_live;
static bool     gfx_parked          = false;

static void gfx_park(void)
{
   if (gfx_parked || gfx_plugin == GFX_ANGRYLION)
      return;
   gfx_live            = gfx;
   gfx.processDList    = dummyvideo_ProcessDList;
   gfx.processRDPList  = dummyvideo_ProcessRDPList;
   gfx.showCFB         = dummyvideo_ShowCFB;
   gfx.updateScreen    = dummyvideo_UpdateScreen;
   gfx.viStatusChanged = dummyvideo_ViStatusChanged;
   gfx.viWidthChanged  = dummyvideo_ViWidthChanged;
   gfx.fBRead          = dummyvideo_FBRead;
   gfx.fBWrite         = dummyvideo_FBWrite;
   gfx_parked          = true;
}

static void gfx_unpark(void)
{
   if (!gfx_parked)
      return;
   gfx        = gfx_live;
   gfx_parked = false;
}

/* Set per retro_run from RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: nonzero
 * means the frontend will discard this frame's video (a run-ahead "future"
 * frame or a rewind re-simulation).  Consulted only in emu_step_render to
 * withhold the final video_cb on such frames; the renderers themselves run
 * unchanged so no display state desyncs and save/load stays correct. */
int frame_hidden                    = 0;
/* and whether one was since the last state loaded */
static bool frame_was_hidden        = false;

uint32_t gfx_plugin_accuracy        = 2;
static enum fork_rsp_plugin_type
                 rsp_plugin;
uint32_t screen_width               = 640;
uint32_t screen_height              = 480;
float    screen_aspect_ratio        = 4.0 / 3.0;
uint32_t screen_pitch               = 0;
/* the buffer angrylion last presented: its fixed one at 1x, its upscaled one otherwise */
const void *screen_pixels           = NULL;
uint32_t screen_aspectmodehint;

#ifdef HAVE_GLIDEN64
/* VR (GLideN64): both eyes are drawn side by side, each eye_width wide */
enum { VR_MODE_OFF = 0, VR_MODE_STEREOSCOPIC, VR_MODE_IMMERSIVE };
uint32_t VRMode                     = VR_MODE_OFF;
float    VRSeparation               = 0.03f;
float    VRDepthBoost               = 0.0f;
float    VRImmersiveDistance        = 0.0f;
float    VRImmersiveWorldScale      = 1.0f;
float    VRImmersiveHudScale        = 1.0f;
static uint32_t vr_eye_width        = 0;
static unsigned vr_views_status     = 0;
static bool     vr_views_sent       = false;
static bool     vr_pose_valid       = false;
static int      vr_pose_id          = 0;
static float    vr_pose_rotation[2][9];
static float    vr_pose_tangents[2][4];
static bool     vr_reference_set    = false;
static float    vr_reference_yaw    = 0.0f;
static int      vr_presented_pose   = 0;
static bool vr_present_as_dupe(void);
static void vr_set_views(void);
/* VR laser aim: the chosen hand's ray, cast onto a plane in front of the
 * head, drives the thumbstick */
static int   vr_aim_hand  = -1;    /* -1 off, else enum retro_vr_hand */
static bool  vr_aim_valid = false;
static float vr_aim_x     = 0.0f;  /* -1..1, +x right */
static float vr_aim_y     = 0.0f;  /* -1..1, +y up    */
#define VR_AIM_DISTANCE 2.0f                  /* meters to the virtual screen */
#define VR_AIM_RANGE    (30.0f * 0.01745329252f) /* radians for full deflection */
static bool  vr_aim_invert_y = false;
static bool     vr_aim_buttons_mode = false;
static int      vr_aim_port         = 0;   /* 0 = N64 pad 1, 1 = pad 2 */
static float    vr_aim_threshold    = 0.5f;
static unsigned vr_aim_dirs         = 0;   /* bit0 up, bit1 down, bit2 left, bit3 right */
#define VR_AIM_DIR_UP    1u
#define VR_AIM_DIR_DOWN  2u
#define VR_AIM_DIR_LEFT  4u
#define VR_AIM_DIR_RIGHT 8u
#define VR_AIM_RELEASE_FRACTION 0.8f
#endif
enum audio_rsp_mode_t audio_rsp_mode = AUDIO_RSP_FOLLOW;
/* Set from the ROM header for titles whose audio microcode use cannot be
 * HLE'd faithfully; consulted by plugin_rsp_init (plugin.c). */
unsigned int FAKE_SDL_TICKS         = 0;

bool alternate_mapping;
bool mouse_mode;
int mouse_sensitivity_x;
int mouse_sensitivity_y;
int mouse_boost;  /* 0-10, used as k/10 for boost blend */
int mouse_left_btn;
int mouse_right_btn;
int mouse_middle_btn;
int mouse_wheel_up_btn;
int mouse_wheel_down_btn;

int vr_aim_btn_up;
int vr_aim_btn_down;
int vr_aim_btn_left;
int vr_aim_btn_right;

extern int g_count_per_scanline;

static char rdp_plugin_last[32] = {0};

uint32_t CoreOptionCategoriesSupported = 0;
uint32_t CoreOptionUpdateDisplayCbSupported = 0;

uint32_t bilinearMode = 0;
uint32_t EnableHWLighting = 0;
uint32_t CorrectTexrectCoords = 0;
uint32_t enableNativeResTexrects = 0;
uint32_t enableLegacyBlending = 0;
uint32_t EnableCopyColorToRDRAM = 0;
uint32_t EnableCopyColorFromRDRAM = 0;
uint32_t EnableCopyDepthToRDRAM = 0;
uint32_t AspectRatio = 0;
uint32_t txFilterMode = 0;
uint32_t txEnhancementMode = 0;
uint32_t txHiresEnable = 0;
uint32_t txHiresFullAlphaChannel = 0;
uint32_t txFilterIgnoreBG = 0;
uint32_t EnableFXAA = 0;
uint32_t MultiSampling = 0;
uint32_t EnableFragmentDepthWrite = 0;
uint32_t EnableShadersStorage = 0;
uint32_t EnableTextureCache = 0;
uint32_t EnableFBEmulation = 0;
uint32_t EnableLODEmulation = 0;
uint32_t BackgroundMode = 0; // 0 is bgOnePiece
uint32_t EnableHiResAltCRC = 0;
uint32_t EnableTxCacheCompression = 0;
uint32_t EnableNativeResFactor = 0;
uint32_t EnableN64DepthCompare = 0;
uint32_t EnableCopyAuxToRDRAM = 0;
uint32_t GLideN64IniBehaviour = 0;

uint32_t EnableOverscan = 0;
uint32_t OverscanTop = 0;
uint32_t OverscanLeft = 0;
uint32_t OverscanRight = 0;
uint32_t OverscanBottom = 0;

uint32_t AllowUnalignedDMA = 1;
uint32_t AllowLargeRoms = 1;
uint32_t LegacySm64ToolsHacks = 0;
uint32_t RemoveFBBlackBars = 0;
uint32_t OverrideSaveType = 0;
uint32_t SdCardEmulationEnabled = 0;
uint32_t RollbackRtcOnLoadState = 0;

/* after the controller's CONTROL* member has been assigned we can update
 * them straight from here... */
extern struct
{
    CONTROL *control;
    BUTTONS buttons;
} controller[4];

/* ...but it won't be at least the first time we're called, in that case set
 * these instead for input_plugin to read. */
int pad_pak_types[4];
int pad_present[4] = {CONT_JOYPAD, CONT_JOYPAD, CONT_JOYPAD, CONT_JOYPAD};

static void n64DebugCallback(void* aContext, int aLevel, const char* aMessage)
{
    char buffer[1024];
    if (!log_cb)
       return;

    sprintf(buffer, "mupen64plus: %s\n", aMessage);

    switch (aLevel)
    {
       case M64MSG_ERROR:
          log_cb(RETRO_LOG_ERROR, buffer);
          break;
       case M64MSG_INFO:
          log_cb(RETRO_LOG_INFO, buffer);
          break;
       case M64MSG_WARNING:
          log_cb(RETRO_LOG_WARN, buffer);
          break;
       case M64MSG_VERBOSE:
       case M64MSG_STATUS:
          log_cb(RETRO_LOG_DEBUG, buffer);
          break;
       default:
          break;
    }
}

extern m64p_rom_header ROM_HEADER;
extern int g_force_parallel_sync;

static void core_settings_autoselect_gfx_plugin(void)
{
   struct retro_variable gfx_var = { "parallel-n64-gfxplugin", 0 };

   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &gfx_var);

   if (gfx_var.value && strcmp(gfx_var.value, "auto") != 0)
      return;

#if defined(HAVE_PARALLEL)
   /* The E90 sprite overlay is composited by the software and GL renderers
    * only, so an E90 board would lose its playfield under parallel-RDP. */
   if (vulkan_inited && !g_aleck64_e90)
   {
      gfx_plugin = GFX_PARALLEL;
      return;
   }
#endif

#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)) && defined(HAVE_GLIDE64)
   if (gl_inited)
   {
      gfx_plugin = GFX_GLIDE64;
      return;
   }
#endif

#ifdef HAVE_THR_AL
   gfx_plugin = GFX_ANGRYLION;
#endif
}

static void core_settings_autoselect_rsp_plugin(void);

static void core_settings_set_defaults(void)
{
   /* Load GFX plugin core option */
   struct retro_variable gfx_var = { "parallel-n64-gfxplugin", 0 };
   struct retro_variable rsp_var = { "parallel-n64-rspplugin", 0 };
   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &gfx_var);
   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &rsp_var);

   if (gfx_var.value)
   {
      if (gfx_var.value && !strcmp(gfx_var.value, "auto"))
         core_settings_autoselect_gfx_plugin();
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
#ifdef HAVE_GLN64
      if (gfx_var.value && !strcmp(gfx_var.value, "gln64") && (gl_inited || gln64_on_vulkan))
         gfx_plugin = GFX_GLN64;
#endif

#ifdef HAVE_GLIDEN64
      if (gfx_var.value && !strcmp(gfx_var.value, "gliden64") && (gl_inited || gliden64_on_vulkan))
         gfx_plugin = GFX_GLIDEN64;
#endif

#ifdef HAVE_RICE
      if (gfx_var.value && !strcmp(gfx_var.value, "rice") && (gl_inited || rice_on_vulkan))
         gfx_plugin = GFX_RICE;
#endif
#ifdef HAVE_GLIDE64
      if(gfx_var.value && !strcmp(gfx_var.value, "glide64") && (gl_inited || glide64_on_vulkan))
         gfx_plugin = GFX_GLIDE64;
#endif
#endif
#ifdef HAVE_THR_AL
	  if(gfx_var.value && !strcmp(gfx_var.value, "angrylion"))
         gfx_plugin = GFX_ANGRYLION;
#endif
#ifdef HAVE_PARALLEL
	  if(gfx_var.value && !strcmp(gfx_var.value, "parallel") && vulkan_inited)
         gfx_plugin = GFX_PARALLEL;
#endif
   }

   gfx_var.key = "parallel-n64-gfxplugin-accuracy";
   gfx_var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &gfx_var) && gfx_var.value)
   {
       if (gfx_var.value && !strcmp(gfx_var.value, "veryhigh"))
          gfx_plugin_accuracy = 3;
       else if (gfx_var.value && !strcmp(gfx_var.value, "high"))
          gfx_plugin_accuracy = 2;
       else if (gfx_var.value && !strcmp(gfx_var.value, "medium"))
          gfx_plugin_accuracy = 1;
       else if (gfx_var.value && !strcmp(gfx_var.value, "low"))
          gfx_plugin_accuracy = 0;
   }

   /* Load RSP plugin core option */

   if (rsp_var.value)
   {
      if (rsp_var.value && !strcmp(rsp_var.value, "auto"))
         core_settings_autoselect_rsp_plugin();
      /* Honor an explicit HLE request on any backend.  The HLE RSP feeds the
       * graphics plugin a display list; both angrylion and parallel-rdp can
       * rasterize it (the latter via the shared HLE command emitter), so HLE
       * is no longer OpenGL-only and is never overridden under Vulkan. */
      if (rsp_var.value && !strcmp(rsp_var.value, "hle"))
         rsp_plugin = RSP_HLE;
      if (rsp_var.value && !strcmp(rsp_var.value, "cxd4"))
         rsp_plugin = RSP_CXD4;
      if (rsp_var.value && !strcmp(rsp_var.value, "parallel"))
         rsp_plugin = RSP_PARALLEL;
   }
}



static void core_settings_autoselect_rsp_plugin(void)
{
   struct retro_variable rsp_var = { "parallel-n64-rspplugin", 0 };

   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &rsp_var);

   if (rsp_var.value && strcmp(rsp_var.value, "auto") != 0)
      return;

   rsp_plugin = RSP_HLE;

   /* No hardcoded RSP routing for Gauntlet Legends: rsp-hle detects its
    * streaming microcode and serves it (angrylion), or declares itself
    * unable and the task falls back to the LLE plugin (GLideN64). The old
    * RSP_CXD4 override predated the streaming support and forced the one
    * path that cannot work under either renderer. */

   if (!strcmp((const char*)ROM_HEADER.Name, "CONKER BFD"))
      rsp_plugin = RSP_HLE;

   /* HLE only recognizes the SGI-toolchain microcodes that shipped with
    * retail bootcode.  A cartridge whose IPL3 checksum is not in the CIC
    * table is homebrew (libdragon's open-source IPL3 lands here), and its
    * microcode - rspq, tiny3d - is guaranteed foreign to the HLE walker:
    * under "auto" such content reset-looped without ever configuring the
    * VI.  Route unknown-IPL3 carts to the LLE core; the Vulkan branch
    * below upgrades that to the parallel RSP when available. */
   {
      const uint8_t* cart = (const uint8_t*)mem_base_u32(g_mem_base, MM_CART_ROM);
      if (cart && g_rom_size >= 0x1000)
      {
         /* Autoselect runs from emu_step_initialize(), which is before
          * main_run() byte-swaps the cartridge into host word order, so
          * mem_base still holds the file's own order here.  cic_ipl3_known
          * reads native uint32, and on a little-endian host that yields
          * transposed words summing to a value no retail CIC matches: every
          * cartridge looked like homebrew and went to the LLE core.  Sum a
          * corrected copy instead of the live buffer. */
         uint32_t ipl3[0xfc0/4];
         memcpy(ipl3, cart + 0x40, sizeof(ipl3));
#if !defined(MSB_FIRST)
         if (!g_RomWordsLittleEndian)
         {
            size_t i;
            for (i = 0; i < sizeof(ipl3)/sizeof(ipl3[0]); ++i)
               ipl3[i] = ((ipl3[i] & UINT32_C(0x000000ff)) << 24)
                       | ((ipl3[i] & UINT32_C(0x0000ff00)) <<  8)
                       | ((ipl3[i] & UINT32_C(0x00ff0000)) >>  8)
                       | ((ipl3[i] & UINT32_C(0xff000000)) >> 24);
         }
#endif
         if (!cic_ipl3_known(ipl3))
            rsp_plugin = RSP_CXD4;
      }
   }

   /* Auto mode only: with Vulkan up the best default is the parallel RSP.
    * This is the autoselect default; it does NOT override an explicit user
    * choice (handled in the caller), so "hle" + parallel/Vulkan still works. */
   if (vulkan_inited)
   {
#if defined(HAVE_PARALLEL_RSP)
      rsp_plugin = RSP_PARALLEL;
#else
      rsp_plugin = RSP_CXD4;
#endif
   }

}

static bool set_variable_visibility(void);

/* The core's options with the loaded game's patches after them, in a
 * Patch Manager category of their own: made when a game that has patches
 * is loaded, so the category is there for such a game only. */
static struct retro_core_option_v2_definition *patch_option_defs;
static struct retro_core_option_v2_category   *patch_option_cats;
/* The vertical blank's rate changed with a patch: the frontend is to hear */
static bool patch_manager_timing_dirty;
static unsigned patch_manager_rate_told = 60;

static void patch_manager_register_options(void)
{
   bool categories = false;

   libretro_set_core_options(environ_cb, &categories);
   CoreOptionCategoriesSupported = categories ? 1 : 0;
   /* Setting the options made every one visible again */
   set_variable_visibility();
}

static void patch_manager_free_options(void)
{
   if (!patch_option_defs && !patch_option_cats)
      return;
   options_us.categories  = option_cats_us;
   options_us.definitions = option_defs_us;
   free(patch_option_defs);
   free(patch_option_cats);
   patch_option_defs = NULL;
   patch_option_cats = NULL;
   /* The frontend holds pointers into the tables just freed */
   patch_manager_register_options();
}

static void patch_manager_set_options(void)
{
   const patch_manager_game_t *game = patch_manager_game();
   size_t num_defs = 0;
   size_t num_cats = 0;
   unsigned i, j;

   patch_manager_free_options();
   if (!game || !game->pmg_num_patches)
      return;
   while (option_defs_us[num_defs].key)
      num_defs++;
   while (option_cats_us[num_cats].key)
      num_cats++;
   patch_option_defs = (struct retro_core_option_v2_definition*)calloc(
         num_defs + game->pmg_num_patches + 1, sizeof(*patch_option_defs));
   patch_option_cats = (struct retro_core_option_v2_category*)calloc(
         num_cats + 2, sizeof(*patch_option_cats));
   if (!patch_option_defs || !patch_option_cats)
   {
      free(patch_option_defs);
      free(patch_option_cats);
      patch_option_defs = NULL;
      patch_option_cats = NULL;
      return;
   }
   memcpy(patch_option_defs, option_defs_us, num_defs * sizeof(*patch_option_defs));
   memcpy(patch_option_cats, option_cats_us, num_cats * sizeof(*patch_option_cats));
   patch_option_cats[num_cats].key  = "patch_manager";
   patch_option_cats[num_cats].desc = "Patch Manager";
   patch_option_cats[num_cats].info =
      "Built-in enhancement patches for the loaded game.";
   for (i = 0; i < game->pmg_num_patches; i++)
   {
      const patch_manager_patch_t *patch = &game->pmg_patches[i];
      struct retro_core_option_v2_definition *def =
         &patch_option_defs[num_defs + i];

      def->key             = patch->pmp_key;
      def->desc            = patch->pmp_label;
      def->info            = patch->pmp_info;
      def->category_key    = "patch_manager";
      def->values[0].value = "disabled";
      def->values[0].label = "OFF";
      for (j = 0; j < patch->pmp_num_values
            && j + 2 < RETRO_NUM_CORE_OPTION_VALUES_MAX; j++)
      {
         def->values[j + 1].value = patch->pmp_values[j].pmv_value;
         def->values[j + 1].label = patch->pmp_values[j].pmv_label;
      }
      def->default_value   = patch->pmp_default ? patch->pmp_default : "disabled";
   }
   options_us.categories  = patch_option_cats;
   options_us.definitions = patch_option_defs;
   patch_manager_register_options();
}

/* Reads the loaded game's Patch Manager options */
static void patch_manager_check_variables(void)
{
   const patch_manager_game_t *game = patch_manager_game();
   unsigned i;

   if (!game)
      return;
   for (i = 0; i < game->pmg_num_patches; i++)
   {
      struct retro_variable var;

      var.key   = game->pmg_patches[i].pmp_key;
      var.value = NULL;
      if (!environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var))
         var.value = NULL;
      patch_manager_select(i, var.value);
   }
}

static void patch_manager_code_written(uint32_t address, uint32_t words)
{
   invalidate_r4300_cached_code(&g_dev.r4300, address, (size_t)words * 4);
}

/* Brings the game's memory to the patches turned on, and the console's
 * pace to what those in it ask for. A patch's pace counts from when it is
 * in that memory: until then the console's own */
static void patch_manager_sync(void)
{
   if (!patch_manager_game())
      return;
   patch_manager_frame(g_dev.rdram.dram, g_dev.rdram.dram_size / 4,
         patch_manager_code_written);
   vi_set_pace(&g_dev.vi, patch_manager_rate(), patch_manager_cpu_percent());
   ai_keep_pace(&g_dev.ai);
   /* (the CPU's time alone changes nothing the frontend goes by) */
   if (patch_manager_rate() != patch_manager_rate_told)
   {
      patch_manager_rate_told    = patch_manager_rate();
      patch_manager_timing_dirty = true;
   }
}

static bool set_variable_visibility(void)
{
    struct retro_variable var;
    struct retro_core_option_display option_display;
    size_t i;
    size_t num_options = 0;
    const char *rdp_plugin_current = "__NULL__";
    const char *rdp_plugin_prefix = NULL;

    // If option categories are supported but
    // the option update display callback is not,
    // then all options should be shown,
    // i.e. do nothing
    if (CoreOptionCategoriesSupported && !CoreOptionUpdateDisplayCbSupported)
        return false;

    // Get current plugin
    var.key = CORE_NAME "-gfxplugin";
    var.value = NULL;
    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
        rdp_plugin_current = var.value;

    // Check if plugin has changed since last
    // call of this function
    if (!strcmp(rdp_plugin_last, rdp_plugin_current))
        return false;

    strncpy(rdp_plugin_last, rdp_plugin_current, sizeof(rdp_plugin_last));

    // Define gfx plugin specific option description prefix
    if (rdp_plugin_current)
    {
        if (!strcmp(rdp_plugin_current, "angrylion"))
           rdp_plugin_prefix = "Angrylion: ";
        else if (!strcmp(rdp_plugin_current, "parallel"))
           rdp_plugin_prefix = "ParaLLEl: ";
        else if (!strcmp(rdp_plugin_current, "glide64"))
           rdp_plugin_prefix = "Glide64: ";
        else if (!strcmp(rdp_plugin_current, "gliden64"))
           rdp_plugin_prefix = "GLideN64: ";
    }

    // Determine number of options
    for (;;)
    {
        if (!option_defs_us[num_options].key)
            break;
        num_options++;
    }

    for (i = 0; i < num_options; i++)
    {
        const char *key  = option_defs_us[i].key;
        const char *desc = option_defs_us[i].desc;

        // Show video options depending on selected plugin
        if (desc && !(strcmp(option_defs_us[i].category_key, "video")))
        {
            bool gfx_plugin_specific = strstr(desc, ": ");

            option_display.key     = key;
            option_display.visible = true;

            if (gfx_plugin_specific && !strcmp(rdp_plugin_current, "parallel") && !strstr(desc, rdp_plugin_prefix))
                option_display.visible = false;
            else if (gfx_plugin_specific && !strcmp(rdp_plugin_current, "angrylion") && !strstr(desc, rdp_plugin_prefix))
                option_display.visible = false;
            else if (gfx_plugin_specific && !strcmp(rdp_plugin_current, "glide64") && !strstr(desc, rdp_plugin_prefix))
                option_display.visible = false;
            else if (gfx_plugin_specific && !strcmp(rdp_plugin_current, "gliden64") && !strstr(desc, rdp_plugin_prefix))
                option_display.visible = false;
            else if (gfx_plugin_specific && !rdp_plugin_prefix)
                option_display.visible = false;
            
            // ParaLLEl and Angrylion use "upscaling" and "native-texture-lod", others only "screensize"
            if (!strcmp(rdp_plugin_current, "parallel") || !strcmp(rdp_plugin_current, "angrylion"))
            {
                if (!strcmp(key, "parallel-n64-screensize"))
                    option_display.visible = false;
            }
            else
            {
                if (       !strcmp(key, "parallel-n64-upscaling")
                        || !strcmp(key, "parallel-n64-parallel-rdp-native-texture-lod"))
                    option_display.visible = false;
            }

            environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
        }
        // Show VR options only for GLideN64
        else if (desc && !(strcmp(option_defs_us[i].category_key, "vr")))
        {
            option_display.key     = key;
            option_display.visible = !strcmp(rdp_plugin_current, "gliden64");

            environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
        }
    }

#ifdef HAVE_PARALLEL
    // Reset temporal upscaling options for hiding them again
    reset_upscaler_options();
#endif
    return true;
}

static void setup_variables(void)
{
   bool categoriesSupported = false;
   bool updateDisplayCbSupported = false;
   struct retro_core_options_update_display_callback updateDisplayCb;

   static const struct retro_controller_description port[] = {
      { "Controller", RETRO_DEVICE_JOYPAD },
      { "Gamecube Controller", RETRO_DEVICE_ANALOG },
      { "Mouse", RETRO_DEVICE_MOUSE },
   };

   static const struct retro_controller_info ports[] = {
      { port, sizeof(port) / sizeof(port[0]) },
      { port, sizeof(port) / sizeof(port[0]) },
      { port, sizeof(port) / sizeof(port[0]) },
      { port, sizeof(port) / sizeof(port[0]) },
      { NULL, 0 }
   };

    libretro_set_core_options(environ_cb, &categoriesSupported);
    if (categoriesSupported)
        CoreOptionCategoriesSupported = 1;

    updateDisplayCb.callback = set_variable_visibility;
    updateDisplayCbSupported = environ_cb(
            RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK,
            &updateDisplayCb);
    if (updateDisplayCbSupported)
    {
        CoreOptionUpdateDisplayCbSupported = 1;
        /* FIXME: Enforce initial trigger since playlist launch does not
         * call the callback, but CLI launch does.. */
        set_variable_visibility();
    }

   environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports);
   environ_cb(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO, (void*)subsystems);
}

bool is_cartridge_rom(const uint8_t* data)
{
   uint32_t magic;

   if (data == NULL)
      return false;

   magic = *((uint32_t *)data);

   /* A recognised D64 region marker (JP, US) is a disk regardless of any
    * option. */
   if (magic == 0x16D348E8 || magic == 0x56EE6322)
      return false;

   /* A recognised cartridge header (z64, v64 and n64 byte orders) is a
    * cartridge regardless of any option: the 64DD Hardware option must never
    * reroute positively identified content, or enabling it would send every
    * cartridge game to the disk drive. */
   if (magic == 0x40123780 || magic == 0x12408037 || magic == 0x80371240)
      return true;

   /* Neither marker matched. With the 64DD Hardware option on, unidentified
    * content is a disk: a development disk carries DD_REGION_DV, four zero
    * bytes, and a MAME or SDK dump is identified by its size rather than by
    * anything at offset zero. When a disk is already mounted through the
    * cartridge+disk subsystem, the slot being classified here is the
    * cartridge by construction, so the cartridge default stands there. */
   if (dd_hardware && disk_data == NULL)
      return false;

   return true;
}


/* The core names a disk's save after this, ".disk_save" appended, and
 * prefers that save over the disk: each disk has a name of its own. */
static void dd_save_name(char* out, size_t out_len, const char* dir,
      char slash, const uint8_t* image, size_t image_size)
{
   /* FNV-1a over the head of the image plus its length: the system area
    * that leads a disk differs between titles, and the length separates
    * the dump formats. */
   uint64_t h = 1469598103934665603ULL;
   size_t   n = (image_size < 0x10000u) ? image_size : 0x10000u;
   size_t   i;

   for (i = 0; i < n; ++i)
   {
      h ^= image[i];
      h *= 1099511628211ULL;
   }
   h ^= (uint64_t)image_size;
   h *= 1099511628211ULL;

   snprintf(out, out_len, "%s%cparallel_n64_dd_%016llx.ndd",
            dir, slash, (unsigned long long)h);
}

static bool cart_open;
static bool disk_open;

static void close_game_media(void)
{
   if (disk_open)
      CoreDoCommand(M64CMD_DISK_CLOSE, 0, NULL);
   if (cart_open)
      CoreDoCommand(M64CMD_ROM_CLOSE, 0, NULL);
   disk_open = false;
   cart_open = false;

   free(retro_dd_path_img);
   retro_dd_path_img = NULL;
   free(retro_dd_path_rom);
   retro_dd_path_rom = NULL;
}

static void release_cart_data(void)
{
   if (cart_owned)
      free(cart_data);
   cart_data  = NULL;
   cart_owned = false;
}

/* The core's memory is up from the first load on */
static bool start_core(void)
{
   if (!g_mem_base
         && CoreStartup(FRONTEND_API_VERSION, ".", ".", "Core", n64DebugCallback, 0, 0) != M64ERR_SUCCESS)
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "mupen64plus: Failed to initialize core\n");
      return false;
   }
   return true;
}

static bool emu_step_load_data(void)
{
   const char *dir;
   char slash;

   #if defined(_WIN32)
      slash = '\\';
   #else
      slash = '/';
   #endif

   if (cart_data != NULL && cart_size != 0)
   {
      /* N64 Cartridge loading */
      if (log_cb)
         log_cb(RETRO_LOG_INFO, "EmuThread: M64CMD_ROM_OPEN\n");

      if(CoreDoCommand(M64CMD_ROM_OPEN, cart_size, (void*)cart_data))
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "mupen64plus: Failed to load ROM\n");
         goto load_fail;
      }
      cart_open = true;

#if defined(HAVE_PARALLEL)
      /* The per-game override is only known once the ROM header has been
       * parsed, which happens after the initial update_variables(). */
      if (g_force_parallel_sync)
      {
         if (log_cb)
            log_cb(RETRO_LOG_INFO, "mupen64plus: forcing synchronous RDP for this game.\n");
         parallel_set_synchronous_rdp(true);
      }
#endif

      release_cart_data();

      if (log_cb)
         log_cb(RETRO_LOG_INFO, "EmuThread: M64CMD_ROM_GET_HEADER\n");

      if(CoreDoCommand(M64CMD_ROM_GET_HEADER, sizeof(ROM_HEADER), &ROM_HEADER))
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "mupen64plus; Failed to query ROM header information\n");
         goto load_fail;
      }

   }
   if (disk_data != NULL && disk_size != 0)
   {
      /* 64DD Disk loading */

      if (!environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) || !dir || !*dir)
         goto load_fail;

      /* The disk's saves go by this name, in the system directory, where the
       * IPL is read from as well (load_dd_rom()). */
      {
         char path[512];

         dd_save_name(path, sizeof(path), dir, slash, disk_data, disk_size);
         retro_dd_path_img = strdup(path);
         snprintf(path, sizeof(path), "%s%c64DD_IPL.bin", dir, slash);
         retro_dd_path_rom = strdup(path);
         if (!retro_dd_path_img || !retro_dd_path_rom)
            goto load_fail;
      }

      if (log_cb)
         log_cb(RETRO_LOG_INFO, "EmuThread: M64CMD_DISK_OPEN\n");

      if (disk_size > INT_MAX || CoreDoCommand(M64CMD_DISK_OPEN, (int)disk_size, disk_data))
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "mupen64plus: Failed to load DISK\n");
         goto load_fail;
      }
      disk_data = NULL; /* the core's now */
      disk_open = true;

      if (log_cb)
         log_cb(RETRO_LOG_INFO, "EmuThread: M64CMD_ROM_GET_HEADER\n");

      if(CoreDoCommand(M64CMD_ROM_GET_HEADER, sizeof(ROM_HEADER), &ROM_HEADER))
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "mupen64plus; Failed to query ROM header information\n");
         goto load_fail;
      }
   }
   if (cart_open || disk_open)
      return true;

load_fail:
   close_game_media();
   release_cart_data();
   free(disk_data);
   disk_data = NULL;
   mupencorestop = 1;

   return false;
}

#ifdef HAVE_THR_AL
extern struct rgba prescale[PRESCALE_WIDTH * PRESCALE_HEIGHT];
#endif

/* The size of the angrylion frame last declared to the frontend. */
static unsigned al_declared_w, al_declared_h;

/* RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER for angrylion: a
 * buffer of the frontend's own that the VI can render the frame into, so
 * that video_cb hands back the frontend's pointer and nothing is copied.
 * Returns NULL - and the VI renders into its own buffer as before - when
 * the frontend has no such buffer, when this is a hidden run-ahead frame,
 * when the size is one the frontend has not been told about yet, or when
 * the caller has to read its own output back (need_read) and the memory
 * is not cached. pitch is in pixels. */
void *angrylion_acquire_sw_framebuffer(unsigned width, unsigned height,
      unsigned *pitch, bool need_read)
{
   struct retro_framebuffer fb;

   if (frame_hidden || !width || !height
         || width != al_declared_w || height != al_declared_h)
      return NULL;

   memset(&fb, 0, sizeof(fb));
   fb.width        = width;
   fb.height       = height;
   fb.access_flags = RETRO_MEMORY_ACCESS_WRITE
                   | (need_read ? RETRO_MEMORY_ACCESS_READ : 0);

   if (!environ_cb(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &fb)
         || !fb.data
         || fb.format != RETRO_PIXEL_FORMAT_XRGB8888
         || (fb.pitch % 4) != 0 || fb.pitch < width * 4)
      return NULL;
   if (need_read && !(fb.memory_flags & RETRO_MEMORY_TYPE_CACHED))
      return NULL;

   *pitch = (unsigned)(fb.pitch / 4);
   return fb.data;
}

static void present_frame(void)
{
   switch (gfx_plugin)
   {
         case GFX_ANGRYLION:
#ifdef HAVE_THR_AL
            {
               if (screen_width != al_declared_w || screen_height != al_declared_h)
               {
                  /* the size of the presented frame changed: declare it,
                   * as the upscaled output is larger than the console's */
                  al_declared_w = screen_width; al_declared_h = screen_height;
                  reinit_screen = true;
               }
            }
            video_cb(screen_pixels ? screen_pixels : prescale, screen_width, screen_height, screen_pitch);
#endif
            break;

         case GFX_PARALLEL:
#if defined(HAVE_PARALLEL)
            video_cb(parallel_frame_is_valid() ? RETRO_HW_FRAME_BUFFER_VALID : NULL,
                    parallel_frame_width(), parallel_frame_height(), 0);
            parallel_frame_presented();
#endif
            break;

         default:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
            /* the E90 sprite chip draws mtetrisc's playfield; the hardware
             * renderers leave the frame on the GPU, so it is composited there */
#ifdef HAVE_GLIDEN64
            if (gfx_plugin == GFX_GLIDEN64 && VRMode != VR_MODE_OFF)
            {
               if (vr_present_as_dupe())
               {
                  video_cb(NULL, screen_width, screen_height, 0);
                  break;
               }
               vr_set_views();
            }
#endif
#ifdef HAVE_GLIDE64
            if (glide64_on_vulkan)
               glitch64_vk_present();
            else
#endif
#ifdef HAVE_RICE
            if (rice_on_vulkan)
               rice_vk_present();
            else
#endif
#ifdef HAVE_GLN64
            if (gln64_on_vulkan)
               gln64_vk_present();
            else
#endif
#ifdef HAVE_GLIDEN64
            if (gliden64_on_vulkan)
            {
               if (!gliden64_vulkan_present())
               {
                  /* the picture it has: its upscaler has done it */
                  video_cb(NULL, screen_width, screen_height, 0);
                  break;
               }
               /* drawn for the frontend's temporal upscaler: at its size */
               if (gliden64_upscaler_active())
               {
                  unsigned width, height;
                  gliden64_vulkan_presented_size(&width, &height);
                  if (width && height)
                  {
                     video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
                     break;
                  }
               }
            }
            else
#endif
               aleck64_e90_gl_draw(screen_width, screen_height);
            video_cb(RETRO_HW_FRAME_BUFFER_VALID, screen_width, screen_height, 0);
#elif defined(HAVE_THR_AL)
            video_cb((screen_pitch == 0) ? NULL : (screen_pixels ? screen_pixels : prescale), screen_width, screen_height, screen_pitch);
#else
            video_cb(NULL, screen_width, screen_height, screen_pitch);
#endif
            break;
   }
}

/* The frontend's D3D11 context, or its D3D9 device, given back: the core has
 * it only while it draws. With threaded video the frontend waits for the
 * D3D9 device wherever it needs it, the main thread with it: to return with
 * it held, or to call the frontend for what its video takes part in, is to
 * stop both for good. */
void libretro_renderer_end_turn(void)
{
#if defined(HAVE_GLIDEN64) && defined(HAVE_VKR_D3D)
   if (vkr_on_d3d11 || vkr_on_d3d9)
      gliden64_renderer_end_turn();
#endif
}

/* End of the frame slice, and the only place a video frame leaves the
 * core: exactly one video_cb per retro_run. Every renderer latches its
 * finished frame through retro_return(true); this presents it, or
 * presents the previous frame again (video_cb with NULL data) when the
 * game did not finish one during this VI - a 30 fps title on its off
 * VI, a frozen RDP, a blanked VI - so the frontend's pacing, fast-
 * forward, run-ahead and netplay always get their pulse. */
void emu_step_render(void)
{
   /* (not across video_refresh) */
   libretro_renderer_end_turn();
   /* Hidden run-ahead / rewind frame: the frontend has video disabled and
    * will throw this frame away, so issue no video_cb at all.  Presenting
    * here -- above all a RETRO_HW_FRAME_BUFFER_VALID parallel-RDP frame --
    * while the frontend's video path is torn down for run-ahead is what
    * crashed single-instance run-ahead.  Skipping the duplicate too keeps
    * us from feeding the frontend a stale buffer on the hidden frame. */
   if (frame_hidden)
   {
      frame_latched = false;
      return;
   }

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
   /* Glide64, glN64 and Rice: the frame they last finished, put in the
    * frontend's framebuffer for this slice, every slice, as GLideN64
    * hands one over every VI. Handed none, a frontend that rotates its
    * framebuffers presents the one it last had again; under threaded
    * video that was not always the frame last finished. */
   if ((gfx_plugin == GFX_GLIDE64 || gfx_plugin == GFX_GLN64 || gfx_plugin == GFX_RICE || first_field_kept)
         && !gliden64_on_vulkan && !glide64_on_vulkan && !rice_on_vulkan && !gln64_on_vulkan
         && glsm_draw_target_show())
   {
      first_field_kept = false;
      frame_latched = false;
      present_frame();
      return;
   }
#endif
   if (frame_latched)
   {
      frame_latched = false;
      present_frame();
   }
   else
      video_cb(NULL, screen_width, screen_height, screen_pitch);
}

#if defined(HAVE_PARALLEL) || defined(HAVE_GLIDEN64)
/* The frontend's temporal upscaler for the context there is, or NULL */
static const struct retro_hw_render_upscaler_interface *frontend_upscaler(void)
{
   const struct retro_hw_render_upscaler_interface *upscaler = NULL;
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, &upscaler)
         || !upscaler
         || upscaler->interface_version != RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION)
      upscaler = NULL;
   return upscaler;
}

#endif

#ifdef HAVE_GLIDEN64
/* The options the temporal upscaler overrides while GLideN64 draws for
 * it: the size follows what it asks for, and it takes the frame without
 * anti-aliasing or a border of the core's own */
static bool gliden64_upscaler_options_hidden = false;

static void update_gliden64_upscaler_options(bool hide)
{
   static const char *const keys[] = {
      CORE_NAME "-screensize",
      CORE_NAME "-gliden64-EnableNativeResFactor",
      CORE_NAME "-gliden64-MultiSampling",
      CORE_NAME "-gliden64-FXAA",
      CORE_NAME "-gliden64-EnableOverscan",
      NULL
   };
   struct retro_core_option_display display;
   unsigned i;

   if (hide == gliden64_upscaler_options_hidden)
      return;
   gliden64_upscaler_options_hidden = hide;
   display.visible                  = !hide;
   for (i = 0; keys[i]; i++)
   {
      display.key = keys[i];
      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
   }
}
#endif

#ifdef HAVE_PARALLEL
static bool parallel_initialized = false;
#ifdef HAVE_RDP_D3D12
#include "../mupen64plus-video-paraLLEl/parallel_d3d12.h"
/* ParaLLEl on the frontend's D3D12 device, where its driver is that and
 * gives no Vulkan */
static bool parallel_on_d3d12 = false;
#endif
#ifdef HAVE_RDP_METAL
#include "../mupen64plus-video-paraLLEl/parallel_metal.h"
/* and on its Metal device, where that is its driver */
static bool parallel_on_metal = false;
#endif

/* Brings parallel-RDP up once per Vulkan context. It has to be running
 * before the guest executes a single instruction: an RDP list submitted
 * while it is down is dropped, and a program that draws once at boot
 * (krom's RDP tests, homebrew) would then show nothing but black. */
static void init_parallel_plugin(void)
{
   if (parallel_initialized)
      return;
#ifdef HAVE_RDP_D3D12
   if (parallel_on_d3d12)
   {
      const struct retro_hw_render_interface_d3d12 *d3d = NULL;
      parallel_offer_upscaler_interface(frontend_upscaler());
      if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &d3d) || !d3d
            || d3d->interface_type != RETRO_HW_RENDER_INTERFACE_D3D12)
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "Failed to obtain the D3D12 interface.\n");
      }
      else if (!parallel_d3d12_init(d3d))
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "parallel-RDP init failed on D3D12; nothing will be rendered.\n");
      }
      else
      {
         parallel_set_upscaler_interface(frontend_upscaler());
         parallel_initialized = true;
      }
      return;
   }
#endif
#ifdef HAVE_RDP_METAL
   if (parallel_on_metal)
   {
      const struct retro_hw_render_interface_metal *metal = NULL;
      if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &metal) || !metal
            || metal->interface_type != RETRO_HW_RENDER_INTERFACE_METAL
            || metal->interface_version < RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "Failed to obtain the Metal interface.\n");
      }
      else if (!parallel_metal_init(metal))
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "parallel-RDP init failed on Metal; nothing will be rendered.\n");
      }
      else
         parallel_initialized = true;
      return;
   }
#endif
   parallel_offer_upscaler_interface(frontend_upscaler());
   if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &vulkan) || !vulkan)
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "Failed to obtain Vulkan interface.\n");
   }
   else if (!parallel_init(vulkan))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "parallel-RDP init failed (device unsupported); nothing will be rendered.\n");
   }
   else
   {
      parallel_set_upscaler_interface(frontend_upscaler());
      parallel_initialized = true;
   }
}

/* The options the temporal upscaler overrides while it draws: the
 * factor follows the size it asks for, and it takes the framebuffer
 * without the VI's filters, scaling or crop */
static bool upscaler_options_hidden = false;

static void update_upscaler_options(void)
{
   static const char *const keys[] = {
      CORE_NAME "-upscaling",
      CORE_NAME "-parallel-rdp-overscan",
      CORE_NAME "-parallel-rdp-divot-filter",
      CORE_NAME "-parallel-rdp-gamma-dither",
      CORE_NAME "-parallel-rdp-vi-aa",
      CORE_NAME "-parallel-rdp-vi-bilinear",
      CORE_NAME "-parallel-rdp-dither-filter",
      CORE_NAME "-parallel-rdp-downscaling",
      CORE_NAME "-parallel-rdp-super-sampled-read-back",
      CORE_NAME "-parallel-rdp-super-sampled-read-back-dither",
      NULL
   };
   struct retro_core_option_display display;
   unsigned i;
   bool hide = parallel_initialized && parallel_upscaler_active();

   if (hide == upscaler_options_hidden)
      return;
   upscaler_options_hidden = hide;
   display.visible         = !hide;
   for (i = 0; keys[i]; i++)
   {
      display.key = keys[i];
      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
   }
}

static void reset_upscaler_options(void)
{
    upscaler_options_hidden = false;
    update_upscaler_options();
}
#endif

/* Set up the machine and execute the first slice, opening the plugins. */
static void emu_step_initialize(void)
{
   if (emu_initialized)
      return;

   emu_initialized = true;

   core_settings_set_defaults();
   core_settings_autoselect_gfx_plugin();
   core_settings_autoselect_rsp_plugin();

   /* Bridge fork gfx_plugin/rsp_plugin enums -> next current_rdp_type/
    * current_rsp_type, which next's plugin_connect_all() dispatches on. */
   switch (gfx_plugin)
   {
      case GFX_ANGRYLION: current_rdp_type = RDP_PLUGIN_ANGRYLION; break;
      case GFX_PARALLEL:  current_rdp_type = RDP_PLUGIN_PARALLEL;  break;
      case GFX_GLIDEN64:  current_rdp_type = RDP_PLUGIN_GLIDEN64;  break;
      case GFX_RICE:      current_rdp_type = RDP_PLUGIN_RICE;      break;
      case GFX_GLN64:     current_rdp_type = RDP_PLUGIN_GLN64;     break;
      case GFX_GLIDE64:   current_rdp_type = RDP_PLUGIN_GLIDE64;   break;
      default:            current_rdp_type = RDP_PLUGIN_GLIDEN64;  break;
   }
   switch (rsp_plugin)
   {
      case RSP_HLE:      current_rsp_type = RSP_PLUGIN_HLE;      break;
      case RSP_CXD4:     current_rsp_type = RSP_PLUGIN_CXD4;     break;
      case RSP_PARALLEL: current_rsp_type = RSP_PLUGIN_PARALLEL; break;
      default:           current_rsp_type = RSP_PLUGIN_HLE;      break;
   }
   gfx_parked = false;
   plugin_connect_all();

#ifdef HAVE_PARALLEL
   /* plugin_connect_all handed the plugin its RDRAM and register
    * pointers; start parallel-RDP before EXECUTE runs the first frame. */
   if (gfx_plugin == GFX_PARALLEL)
      init_parallel_plugin();
#endif

   if (log_cb)
      log_cb(RETRO_LOG_INFO, "EmuThread: M64CMD_EXECUTE.\n");

   if (CoreDoCommand(M64CMD_EXECUTE, 0, NULL) != M64ERR_SUCCESS || !g_EmulatorRunning)
      g_real_stop = 1;
}

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
static bool glsm_enter(void);
#endif

extern void gliden64RomOpen();
static void reinit_gfx_plugin(void)
{
    if (first_context_reset)
    {
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
        /* This runs the machine up to its first VI interrupt. What is drawn
         * until then goes into the target the frames after it use, to be
         * shown by the first retro_run: a program may draw once and stop. */
        bool bound;
#ifdef HAVE_GLIDEN64
        first_field_kept = VRMode == VR_MODE_OFF;
#else
        first_field_kept = true;
#endif
        bound            = (gfx_plugin == GFX_GLIDE64 || gfx_plugin == GFX_GLN64
              || gfx_plugin == GFX_RICE || (gfx_plugin == GFX_GLIDEN64 && first_field_kept)) && glsm_enter();
#endif
        first_context_reset = false;
        emu_step_initialize();
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
        if (bound)
           glsm_ctl(GLSM_CTL_STATE_UNBIND, NULL);
#endif
        return;
    }
    if (!g_EmulatorRunning)
        return;

    switch (gfx_plugin)
    {
       case GFX_GLIDE64:
#ifdef HAVE_GLIDE64
          glide64InitGfx();
#endif
          break;
       case GFX_GLN64:
#ifdef HAVE_GLN64
          gles2n64_reset();
#endif
          break;
       case GFX_GLIDEN64:
#ifdef HAVE_GLIDEN64
          /* A reset without a destroy already rebuilt the GL context. */
          gliden64RomOpen();
#endif
          break;
       case GFX_RICE:
#ifdef HAVE_RICE
          riceRomClosed();
          riceRomOpen();
#endif
          break;
       case GFX_ANGRYLION:
          /* Stub */
          break;
       case GFX_PARALLEL:
#ifdef HAVE_PARALLEL
          init_parallel_plugin();
#endif
          break;
    }
}

void deinit_gfx_plugin(void)
{
    switch (gfx_plugin)
    {
       case GFX_PARALLEL:
#if defined(HAVE_PARALLEL)
#ifdef HAVE_RDP_D3D12
          if (parallel_on_d3d12)
             parallel_d3d12_deinit();
          else
#endif
#ifdef HAVE_RDP_METAL
          if (parallel_on_metal)
             parallel_metal_deinit();
          else
#endif
          parallel_deinit();
          parallel_initialized = false;
#endif
          break;
       case GFX_ANGRYLION:
          break;
       default:
          /* All GL renderers (gln64 / gliden64 / glide64 / rice) bring up the
           * glsm context via the default case in context_reset(); tear it down
           * symmetrically here.  parallel (Vulkan) and angrylion (software)
           * never touch glsm, so they must not fall into this path -- doing so
           * drove GLSM_CTL_STATE_CONTEXT_DESTROY on a context glsm never set up,
           * which hung content-close on the parallel back-end. */
          if (!gliden64_on_vulkan && !glide64_on_vulkan && !rice_on_vulkan && !gln64_on_vulkan)
             glsm_ctl(GLSM_CTL_STATE_CONTEXT_DESTROY, NULL);
          break;
    }
}

static void EmuThreadStep(void)
{
    /* Once the core has genuinely stopped (CoreDoCommand STOP, fatal
     * condition in the emulated CPU, ...), r4300_execute has already torn
     * the dynarec down -- never re-enter it.  This mirrors the libco
     * behaviour of switching into a dead emulator thread. */
    if (g_real_stop)
        return;

    stop_stepping = false;
    frame_break = 0;
    if (main_run() != M64ERR_SUCCESS || !g_EmulatorRunning)
        g_real_stop = 1;
}

const char* retro_get_system_directory(void)
{
    const char* dir;
    environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir);

    return dir ? dir : ".";
}


void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb)   { }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_cb = cb; }


void retro_set_environment(retro_environment_t cb)
{
   struct retro_vfs_interface_info vfs;

   environ_cb = cb;

   /* Every file through the frontend's VFS where it has one: the content
    * (the core reads it itself, need_fullpath) may be at a path only the
    * frontend can open, as Android's saf:// ones, and so may the system
    * and save folders. Files and folders (v3), or files alone (v2). */
   vfs.required_interface_version = DIRENT_REQUIRED_VFS_VERSION;
   vfs.iface                      = NULL;
   if (!cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs))
   {
      vfs.required_interface_version = FILESTREAM_REQUIRED_VFS_VERSION;
      vfs.iface                      = NULL;
      if (!cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs))
         vfs.iface = NULL;
   }
   if (vfs.iface)
   {
      filestream_vfs_init(&vfs);
      path_vfs_init(&vfs);
      dirent_vfs_init(&vfs);
   }

   setup_variables();
}

void retro_get_system_info(struct retro_system_info *info)
{
   info->library_name = "ParaLLEl N64";
   info->library_version = "1.0" GIT_VERSION;
   info->valid_extensions = "n64|v64|z64|bin|u1|ndd|zip|7z";
   /* fullpath + block_extract: the frontend hands us the file untouched, so
    * zips and 7zs (MAME Aleck64 sets or archived roms) are opened in place
    * by the core itself rather than extracted to disk first */
   info->need_fullpath = true;
   info->block_extract = true;
}

/* Get the system type associated to a ROM country code. */
static m64p_system_type rom_country_code_to_system_type(char country_code)
{
    switch (country_code)
    {
        /* PAL codes */
        case 0x44:
        case 0x46:
        case 0x49:
        case 0x50:
        case 0x53:
        case 0x55:
        case 0x58:
        case 0x59:
            return SYSTEM_PAL;

        /* NTSC codes */
        case 0x37:
        case 0x41:
        case 0x45:
        case 0x4a:
        default: /* Fallback for unknown codes */
            return SYSTEM_NTSC;
    }
}

/* The largest frame size declared to the frontend so far. */
static unsigned declared_max_width;
static unsigned declared_max_height;

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   m64p_system_type region = rom_country_code_to_system_type(ROM_HEADER.Country_code);

   info->geometry.base_width   = screen_width;
   info->geometry.base_height  = screen_height;
   /* The maximum only ever grows: a frame may not exceed it, and the
    * frontend sizes its buffers from it. */
   if (screen_width > declared_max_width)
      declared_max_width       = screen_width;
   if (screen_height > declared_max_height)
      declared_max_height      = screen_height;
   info->geometry.max_width    = declared_max_width;
   info->geometry.max_height   = declared_max_height;
   info->geometry.aspect_ratio = screen_aspect_ratio;
#ifdef HAVE_GLIDEN64
   if (VRMode != VR_MODE_OFF)
      info->geometry.aspect_ratio *= 2.0f; /* both eyes side by side */
#endif
   /* The rate the VI is emulated at is no round 60 or 50, and depends a
    * little on V_SYNC: 60.0201 Hz for a field of 526 half lines, 60.0176
    * for one of 525. The usual field's is declared, before the game has
    * set V_SYNC too, and the rest goes into the sample rate, so that
    * video need not start over when sound does (see vi_pace.h). */
   {
      const unsigned int clock = vi_clock_from_tv_standard(region);
      const unsigned int rr    = vi_expected_refresh_rate_from_tv_standard(region);
      const double standard    = vi_pace_standard_rate(clock, rr,
            (region == SYSTEM_PAL) ? 0x271 : 0x20D,
            g_dev.vi.pace_rate, g_dev.vi.pace_cpu);
      const double actual      = g_dev.vi.regs[VI_V_SYNC_REG]
            ? vi_actual_refresh_rate(&g_dev.vi) : 0.0;

      info->timing.fps         = vi_pace_declared_rate(actual, standard);
      info->timing.sample_rate = get_audio_sample_rate_libretro();
      if (actual > 0.0)
         info->timing.sample_rate *= info->timing.fps / actual;
   }
}

unsigned retro_get_region (void)
{
   m64p_system_type region = rom_country_code_to_system_type(ROM_HEADER.Country_code);
   return ((region == SYSTEM_PAL) ? RETRO_REGION_PAL : RETRO_REGION_NTSC);
}

#if defined(HAVE_PARALLEL) || defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
#ifdef HAVE_GLIDEN64
/* gliden64's BufferedDrawer / ColorBufferReaderWithBufferStorage use
 * GL_MAP_PERSISTENT_BIT mappings that become invalid when the GL context
 * is destroyed and recreated (e.g. RetroArch fullscreen toggle). RetroArch
 * does not call context_destroy() before recreating the context, so we
 * detect the second-and-subsequent context_reset() by checking
 * 'first_context_reset' and tear down + re-init the gliden64 graphics state
 * around it. Forward-declared here rather than via a header to keep the
 * dependency in one place; the C linkage matches the gliden64 EXPORT.
 */
extern void gliden64DestroyGfxContext(void);
extern void gliden64ReinitGfxContext(void);
#endif

static void context_reset_renderer(void)
{
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
   bool was_parked = gfx_parked;
#endif
   /* A halted game won't reopen the renderer after context destruction. */
   if (gfx_parked && g_real_stop)
      return;
   gfx_unpark();
#if defined(HAVE_GLIDEN64)
#ifdef HAVE_DEKO3D
   if (vkr_on_deko3d && (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan))
   {
      const struct retro_hw_render_interface_deko3d *dk = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &dk) && dk
            && dk->interface_type == RETRO_HW_RENDER_INTERFACE_DEKO3D)
         gliden64_deko3d_set_interface(dk);
      if (gliden64_on_vulkan)
         gliden64_upscaler_set_interface(NULL);
      reinit_gfx_plugin();
      return;
   }
#endif
#ifdef HAVE_VKR_METAL
   if (vkr_on_metal && (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan))
   {
      const struct retro_hw_render_interface_metal *metal = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &metal) && metal
            && metal->interface_type == RETRO_HW_RENDER_INTERFACE_METAL
            && metal->interface_version >= RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
         gliden64_metal_set_interface(metal);
      if (gliden64_on_vulkan)
         gliden64_upscaler_set_interface(NULL);
      reinit_gfx_plugin();
      return;
   }
#endif
#ifdef HAVE_VKR_D3D
   if (vkr_on_d3d11 && (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan))
   {
      const struct retro_hw_render_interface_d3d11 *d3d = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &d3d) && d3d
            && d3d->interface_type == RETRO_HW_RENDER_INTERFACE_D3D11)
         gliden64_d3d11_set_interface(d3d);
      if (gliden64_on_vulkan)
         gliden64_upscaler_set_interface(NULL);
      reinit_gfx_plugin();
      return;
   }
   if (vkr_on_d3d9 && (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan))
   {
      const struct retro_hw_render_interface_d3d9 *d3d = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &d3d) && d3d
            && d3d->interface_type == RETRO_HW_RENDER_INTERFACE_D3D9)
         gliden64_d3d9_set_interface(d3d);
      if (gliden64_on_vulkan)
         gliden64_upscaler_set_interface(NULL);
      reinit_gfx_plugin();
      return;
   }
   if (vkr_on_d3d12 && (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan))
   {
      const struct retro_hw_render_interface_d3d12 *d3d = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &d3d) && d3d
            && d3d->interface_type == RETRO_HW_RENDER_INTERFACE_D3D12)
         gliden64_d3d12_set_interface(d3d);
      if (gliden64_on_vulkan)
         /* before the renderer comes up: it makes the upscaler's
          * pipeline states with its own */
         gliden64_upscaler_set_interface(frontend_upscaler());
      reinit_gfx_plugin();
      return;
   }
#endif
   if (glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan)
   {
      const struct retro_hw_render_interface_vulkan *vk = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &vk) && vk)
         gliden64_vulkan_set_interface(vk);
      reinit_gfx_plugin();
      return;
   }
#endif
#ifdef HAVE_GLIDEN64
   if (gliden64_on_vulkan)
   {
      const struct retro_hw_render_interface_vulkan *vk = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &vk) && vk)
         gliden64_vulkan_set_interface(vk);
      /* before the renderer comes up: it builds the upscaler's pipelines
       * with its own */
      gliden64_upscaler_set_interface(frontend_upscaler());
      /* closed in context_destroy, on the device it was drawing with:
       * opened here on this one */
      reinit_gfx_plugin();
      return;
   }
#endif
   switch (gfx_plugin)
   {
      case GFX_ANGRYLION:
      case GFX_PARALLEL:
         break;
      default:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
         {
            printf("context_reset.\n");
            glsm_ctl(GLSM_CTL_STATE_CONTEXT_RESET, NULL);

            if (!context_setup_first_init)
            {
               glsm_ctl(GLSM_CTL_STATE_SETUP, NULL);
               context_setup_first_init = true;
            }
         }
#ifdef HAVE_GLIDEN64
         /* Only from the second context_reset on: on the first there is
          * nothing to tear down.  'first_context_reset' says that directly,
          * where 'emu_initialized' only says the machine has been set up --
          * which is not the same thing the moment anything initialises it
          * before a context exists. */
         if (gfx_plugin == GFX_GLIDEN64 && !first_context_reset &&
             !was_parked)
         {
            /* its objects were the lost context's: forgotten, not deleted */
            glsm_abandon_objects(true);
            if (g_EmulatorRunning)
               gliden64DestroyGfxContext();
            else
               gfx.romClosed();
            glsm_abandon_objects(false);
            if (g_EmulatorRunning)
               gliden64ReinitGfxContext();
         }
#endif
         /* Retire the caches; their GL names belong to the lost context. */
         if (emu_initialized && !was_parked)
         {
            glsm_abandon_objects(true);
            if (gfx_plugin == GFX_GLN64 || gfx_plugin == GFX_RICE)
               gfx.romClosed();
#ifdef HAVE_GLIDE64
            /* its RDP buffers stay: only the window is closed */
            if (gfx_plugin == GFX_GLIDE64)
               grSstWinClose();
#endif
            glsm_abandon_objects(false);
         }
#endif
         break;
   }

   aleck64_e90_gl_context_reset();
   reinit_gfx_plugin();
}

static void context_reset(void)
{
   context_reset_renderer();
   /* the machine ran up to its first VI in there, and drew */
   libretro_renderer_end_turn();
}

static void context_destroy(void)
{
   if (gfx_parked)
      return;
   gfx_park();

   /* Release these renderers' textures and pipelines on the old context.
    * A stopped CPU can still own a renderer until unload. */
   if (emu_initialized &&
       (gfx_plugin == GFX_GLIDEN64 || gfx_plugin == GFX_RICE || gfx_plugin == GFX_GLN64))
   {
      gfx.romClosed();
      gfx.romClosed = dummyvideo_RomClosed;
   }
#ifdef HAVE_GLIDE64
   /* Glide64's RDP buffers survive a context reset. Only close its window. */
   if (gfx_plugin == GFX_GLIDE64)
      grSstWinClose();
#endif

   if (!gliden64_on_vulkan && !glide64_on_vulkan && !rice_on_vulkan && !gln64_on_vulkan)
      aleck64_e90_gl_destroy();
   deinit_gfx_plugin();
#ifdef HAVE_GLIDEN64
   if (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan)
   {
      gliden64_vulkan_set_interface(NULL);
      gliden64_d3d11_set_interface(NULL);
      gliden64_d3d12_set_interface(NULL);
      gliden64_d3d9_set_interface(NULL);
      gliden64_deko3d_set_interface(NULL);
      gliden64_metal_set_interface(NULL);
   }
#endif
}
#endif

#ifdef HAVE_GLIDEN64
/* The context type of the frontend's video driver, RETRO_HW_CONTEXT_NONE
 * where it does not say. What the call returns is not gone by: RetroArch
 * with driver switching off names its driver and returns false, meaning
 * only that it will not change driver for the core, and its driver is the
 * one context it then gives. */
static unsigned frontend_video_context(void)
{
   unsigned preferred = RETRO_HW_CONTEXT_NONE;
   environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
   return preferred;
}

/* A frontend whose driver is D3D9, D3D11 or D3D12 gets the Vulkan renderer on
 * its device */
#ifdef HAVE_VKR_D3D
#define VKR_D3D_PREFERRED(preferred) ((preferred) == RETRO_HW_CONTEXT_D3D11 || (preferred) == RETRO_HW_CONTEXT_D3D12 \
      || (preferred) == RETRO_HW_CONTEXT_D3D9)
#elif defined(HAVE_DEKO3D)
/* (or deko3d) */
#define VKR_D3D_PREFERRED(preferred) ((preferred) == RETRO_HW_CONTEXT_DEKO3D)
#elif defined(HAVE_VKR_METAL)
/* (or Metal) */
#define VKR_D3D_PREFERRED(preferred) ((preferred) == RETRO_HW_CONTEXT_METAL)
#else
#define VKR_D3D_PREFERRED(preferred) 0
#endif

/* whether a plugin's API option has Metal in it */
static bool api_is_metal(const char *value)
{
#ifdef HAVE_VKR_METAL
   vkr_metal_asked = value && !strcmp(value, "metal");
   return vkr_metal_asked;
#else
   (void)value;
   return false;
#endif
}

/* GLideN64 on Vulkan: the frontend's own preference unless the option says. */
static bool gliden64_wants_vulkan(void)
{
   struct retro_variable var;
   unsigned preferred = RETRO_HW_CONTEXT_NONE;

   var.key = CORE_NAME "-gliden64-API";
   var.value = NULL;
   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
   if (var.value && !strcmp(var.value, "opengl"))
      return false;
   if (api_is_metal(var.value) || (var.value && !strcmp(var.value, "vulkan")))
      return true;
   preferred = frontend_video_context();
   return preferred == RETRO_HW_CONTEXT_VULKAN || VKR_D3D_PREFERRED(preferred);
}

/* Glide64 on Vulkan: when the option asks, or (automatic) when the
 * frontend's driver is Vulkan */
static bool glide64_wants_vulkan(void)
{
   struct retro_variable var;
   unsigned preferred = RETRO_HW_CONTEXT_NONE;

   var.key = CORE_NAME "-glide64-API";
   var.value = NULL;
   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
   if (var.value && !strcmp(var.value, "opengl"))
      return false;
   if (!var.value)
      var.value = "auto";
   if (api_is_metal(var.value) || !strcmp(var.value, "vulkan"))
      return true;
   preferred = frontend_video_context();
   return preferred == RETRO_HW_CONTEXT_VULKAN || VKR_D3D_PREFERRED(preferred);
}

#if defined(HAVE_RICE) || defined(HAVE_GLN64)
/* Rice or glN64 on Vulkan: when its option @key asks, or (automatic) when
 * the frontend's driver is Vulkan */
static bool plugin_wants_vulkan(const char *key)
{
   struct retro_variable var;
   unsigned preferred = RETRO_HW_CONTEXT_NONE;

   var.key = key;
   var.value = NULL;
   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);
   if (var.value && !strcmp(var.value, "opengl"))
      return false;
   if (api_is_metal(var.value) || (var.value && !strcmp(var.value, "vulkan")))
      return true;
   preferred = frontend_video_context();
   return preferred == RETRO_HW_CONTEXT_VULKAN || VKR_D3D_PREFERRED(preferred);
}
#endif

#ifdef HAVE_VKR_D3D
/* The renderer on D3D11 where that is the frontend's driver: version 2 of
 * the interface asked for, which shares the context with a frontend that
 * presents from another thread */
static bool retro_init_vkr_d3d11(void)
{
   struct retro_hw_render_context_negotiation_interface probe;
   unsigned preferred = RETRO_HW_CONTEXT_NONE;

   preferred = frontend_video_context();
   if (preferred != RETRO_HW_CONTEXT_D3D11)
      return false;
   hw_render.context_type    = RETRO_HW_CONTEXT_D3D11;
   hw_render.version_major   = 11;
   hw_render.version_minor   = 0;
   hw_render.context_reset   = context_reset;
   hw_render.context_destroy = context_destroy;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
      return false;
   probe.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
   probe.interface_version = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
         && probe.interface_version >= 1)
   {
      d3d11_negotiation.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
      d3d11_negotiation.interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11_VERSION;
      d3d11_negotiation.max_render_interface_version = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
      environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &d3d11_negotiation);
   }
   return true;
}

/* And on D3D12 where the driver is that: version 2 asked for, where the
 * frame is handed over with the fence its commands signal and nothing is
 * copied or waited for to make that safe */
static bool retro_init_vkr_d3d12(void)
{
   struct retro_hw_render_context_negotiation_interface probe;
   unsigned preferred = RETRO_HW_CONTEXT_NONE;

   preferred = frontend_video_context();
   if (preferred != RETRO_HW_CONTEXT_D3D12)
      return false;
   hw_render.context_type    = RETRO_HW_CONTEXT_D3D12;
   hw_render.version_major   = 12;
   hw_render.version_minor   = 0;
   hw_render.context_reset   = context_reset;
   hw_render.context_destroy = context_destroy;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
      return false;
   probe.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
   probe.interface_version = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
         && probe.interface_version >= 1)
   {
      d3d12_negotiation.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
      d3d12_negotiation.interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION;
      d3d12_negotiation.max_render_interface_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
      environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &d3d12_negotiation);
   }
   return true;
}

/* And on Direct3D 9, whose interface has one version, nothing to ask for */
static bool retro_init_vkr_d3d9(void)
{
   if (frontend_video_context() != RETRO_HW_CONTEXT_D3D9)
      return false;
   hw_render.context_type    = RETRO_HW_CONTEXT_D3D9;
   hw_render.version_major   = 9;
   hw_render.version_minor   = 0;
   hw_render.context_reset   = context_reset;
   hw_render.context_destroy = context_destroy;
   return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render);
}
#endif

#ifdef HAVE_DEKO3D
/* The context that renderer draws with on deko3d, where the frontend's
 * driver is that. Its rows are GL's, the bottom one first (dk_renderer.h). */
static bool retro_init_vkr_deko3d(void)
{
   gliden64_deko3d_set_interface(NULL);
   hw_render.bottom_left_origin = false;
   if (!gliden64_deko3d_have_library() || frontend_video_context() != RETRO_HW_CONTEXT_DEKO3D)
      return false;
   hw_render.context_type       = RETRO_HW_CONTEXT_DEKO3D;
   hw_render.version_major      = 1;
   hw_render.version_minor      = 0;
   hw_render.bottom_left_origin = true;
   hw_render.context_reset      = context_reset;
   hw_render.context_destroy    = context_destroy;
   if (environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
      return true;
   hw_render.bottom_left_origin = false;
   return false;
}
#endif

#ifdef HAVE_VKR_METAL
/* And on Metal, where the frontend's driver is that or the option asks for
 * it. (Rows come from the top: bottom_left_origin is not looked at there.) */
static bool retro_init_vkr_metal(void)
{
   gliden64_metal_set_interface(NULL);
   if (!vkr_metal_asked && frontend_video_context() != RETRO_HW_CONTEXT_METAL)
      return false;
   hw_render.context_type    = RETRO_HW_CONTEXT_METAL;
   hw_render.version_major   = 1;
   hw_render.version_minor   = 1;
   hw_render.context_reset   = context_reset;
   hw_render.context_destroy = context_destroy;
   return environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render);
}
#endif

#ifdef HAVE_DEKO3D_ALONE
static bool retro_init_gliden64_vulkan(void)
{
   vkr_on_deko3d = retro_init_vkr_deko3d();
   return vkr_on_deko3d;
}
#else
/* The context GLideN64's renderer draws with, which Glide64, Rice and glN64
 * share: Vulkan, or D3D9, D3D11, D3D12, deko3d or Metal where the frontend's
 * driver is that */
static bool retro_init_gliden64_vulkan(void)
{
   struct retro_hw_render_context_negotiation_interface support;
#ifdef HAVE_DEKO3D
   vkr_on_deko3d = retro_init_vkr_deko3d();
   if (vkr_on_deko3d)
      return true;
#endif
#ifdef HAVE_VKR_METAL
   vkr_on_metal = retro_init_vkr_metal();
   if (vkr_on_metal)
      return true;
#endif
#ifdef HAVE_VKR_D3D
   vkr_on_d3d12 = vkr_on_d3d9 = false;
   vkr_on_d3d11 = retro_init_vkr_d3d11();
   if (vkr_on_d3d11)
      return true;
   gliden64_d3d11_set_interface(NULL);
   vkr_on_d3d12 = retro_init_vkr_d3d12();
   if (vkr_on_d3d12)
      return true;
   gliden64_d3d12_set_interface(NULL);
   vkr_on_d3d9 = retro_init_vkr_d3d9();
   if (vkr_on_d3d9)
      return true;
   gliden64_d3d9_set_interface(NULL);
#endif
   hw_render.context_type    = RETRO_HW_CONTEXT_VULKAN;
   hw_render.version_major   = VK_API_VERSION_1_1;
   hw_render.context_reset   = context_reset;
   hw_render.context_destroy = context_destroy;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
      return false;

   memset(&hw_context_negotiation, 0, sizeof(hw_context_negotiation));
   hw_context_negotiation.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
   /* v2 where the frontend has it: it can add what it needs */
   support.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
   support.interface_version = 0;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support))
      support.interface_version = 0;
   hw_context_negotiation.interface_version = support.interface_version >= 2 ? 2 : 1;
   hw_context_negotiation.get_application_info = gliden64_vulkan_get_application_info;
   hw_context_negotiation.create_device = gliden64_vulkan_create_device;
   hw_context_negotiation.create_device2 = support.interface_version >= 2 ? gliden64_vulkan_create_device2 : NULL;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &hw_context_negotiation))
      return false;
   return true;
}
#endif
#endif

static bool retro_init_vulkan(void)
{
#if defined(HAVE_PARALLEL)
   struct retro_hw_render_context_negotiation_interface support;
   hw_render.context_type    = RETRO_HW_CONTEXT_VULKAN;
   hw_render.version_major   = VK_MAKE_VERSION(1, 0, 12);
   hw_render.context_reset   = context_reset;
   hw_render.context_destroy = context_destroy;

   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "mupen64plus: libretro frontend doesn't have Vulkan support.\n");
      return false;
   }

   /* v2 where the frontend has it: the device is then made through the
    * frontend, which can add what it needs (e.g. for low-latency modes).
    * A frontend that predates v2 rejects a v2 interface outright. */
   support.interface_type    = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
   support.interface_version = 0;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support))
      support.interface_version = 0;

   hw_context_negotiation.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
   hw_context_negotiation.interface_version = support.interface_version >= 2 ? 2 : 1;
   hw_context_negotiation.get_application_info = parallel_get_application_info;
   hw_context_negotiation.create_device = parallel_create_device;
   hw_context_negotiation.destroy_device = NULL;
   hw_context_negotiation.create_instance = NULL;
   hw_context_negotiation.create_device2 = support.interface_version >= 2 ? parallel_create_device2 : NULL;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &hw_context_negotiation))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "mupen64plus: libretro frontend doesn't have context negotiation support.\n");
   }

   return true;
#else
   return false;
#endif
}

static bool context_framebuffer_lock(void *data)
{
   if (!mupencorestop)
      return false;
   return true;
}

static bool retro_init_gl(bool core)
{
#ifdef HAVE_VKR_ALONE
   /* a build for Metal alone: none of its GL functions is there to load */
   (void)core;
   return false;
#elif defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
   glsm_ctx_params_t params     = {0};

   params.context_reset         = context_reset;
   params.context_destroy       = context_destroy;
   params.environ_cb            = environ_cb;
   params.stencil               = false;
#if !defined(HAVE_OPENGLES)
   if (core)
   {
      params.core               = core;
      if (EnableFBEmulation)
      {
         params.major = 4;
         params.minor = 3;
      }
      else
      {
         params.major = 3;
         params.minor = 3;
      }
   }
#else
   /* GLideN64 runs on GLES 2, and better on GLES 3 where the frontend has
    * it: glsm asks for that first */
   if (core)
      params.major              = 3;
#endif

   params.framebuffer_lock      = context_framebuffer_lock;

   if (!glsm_ctl(GLSM_CTL_STATE_CONTEXT_INIT, &params))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "mupen64plus: libretro frontend doesn't have OpenGL support.\n");
      return false;
   }

   return true;
#else
   return false;
#endif
}



/* mupen64plus config subsystem (mupen64plus-core/src/api/config.c). The rice
 * video plugin reads its settings -- including the output resolution -- through
 * ConfigOpenSection()/ConfigGetParam*(), all of which return M64ERR_NOT_INIT
 * until ConfigInit() flips the subsystem on. */
extern m64p_error ConfigInit(const char *ConfigDirOverride, const char *DataDirOverride);

void retro_init(void)
{
   struct retro_log_callback log;
   unsigned colorMode = RETRO_PIXEL_FORMAT_XRGB8888;
   uint64_t serialization_quirks = RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE;

   /* Bring up the config subsystem before any plugin tries to open its config
    * section.  Without this, rice's LoadConfiguration() bails early (sections
    * never open), windowSetting.uDisplayWidth/Height stay 0, and the renderer
    * draws into a 0x0 viewport -- a black screen with working audio. */
   ConfigInit(NULL, NULL);

   screen_pitch = 0;

   if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
      log_cb = log.log;
   else
      log_cb = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &perf_cb))
      perf_get_cpu_features_cb = perf_cb.get_cpu_features;
   else
      perf_get_cpu_features_cb = NULL;

   clock_libretro_query(environ_cb);
   environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &colorMode);
   environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble);

   environ_cb(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &serialization_quirks);

   /* hacky stuff for Glide64 */
   polygonOffsetUnits = -3.0f;
   polygonOffsetFactor =  -3.0f;

}

#ifdef HAVE_GLIDEN64
extern void gli_TFH_shutdown(void);
#endif

static void reset_render_selection(void)
{
   vulkan_inited     = false;
   gl_inited         = false;
   gliden64_on_vulkan = false;
   glide64_on_vulkan = false;
   rice_on_vulkan = false;
   gln64_on_vulkan = false;
#ifdef HAVE_GLIDE64
   glitch64_vulkan = 0;
#endif
#ifdef HAVE_RICE
   rice_vulkan = 0;
#endif
#ifdef HAVE_GLN64
   gln64_vulkan = 0;
#endif
#ifdef HAVE_GLIDEN64
   gliden64_vulkan_enable(0);
#endif
}

void retro_deinit(void)
{
   if (cart_open || disk_open)
      retro_unload_game();

   set_transfer_pak_path(&retro_transferpak_rom_path, NULL);
   set_transfer_pak_path(&retro_transferpak_ram_path, NULL);

   deinit_audio_libretro();

   if (perf_cb.perf_log)
      perf_cb.perf_log();

   reset_render_selection();
#ifdef HAVE_GLIDEN64
   gliden64_upscaler_close();
   update_gliden64_upscaler_options(false);
   /* GLideNHQ's filter, its caches and buffers, freed with the core */
   gli_TFH_shutdown();
#endif

#ifdef HAVE_PARALLEL
   /* its device reads the console's memory until context_destroy */
   if (!parallel_initialized)
#endif
   {
      if (CoreShutdown() != M64ERR_SUCCESS)
         ConfigShutdown(); /* nothing was loaded: only retro_init's */
      memset(&g_dev.mem, 0, sizeof(g_dev.mem));
      memset(&g_dev.rdram, 0, sizeof(g_dev.rdram));
   }

   CoreOptionCategoriesSupported = 0;
   CoreOptionUpdateDisplayCbSupported = 0;
}


#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
extern void glide_set_filtering(unsigned value);
#endif
extern void angrylion_set_vi(unsigned value);
extern void n64video_finish(void);
extern void angrylion_set_filtering(unsigned value);
extern void angrylion_set_dithering(unsigned value);
extern void  angrylion_set_threads(unsigned value);
extern void  angrylion_set_synchronous(unsigned value);
extern void  angrylion_set_overscan(unsigned value);
extern void  angrylion_set_vi_dedither(unsigned value);
extern void  angrylion_set_vi_blur(unsigned value);
extern void  angrylion_set_deinterlace(unsigned value);

extern void angrylion_set_synclevel(unsigned value);
extern void angrylion_set_upscaling(unsigned value);
extern void angrylion_set_native_texture_lod(unsigned value);
extern void ChangeSize();

static void gfx_set_filtering(void)
{
     if (log_cb)
        log_cb(RETRO_LOG_DEBUG, "Set filtering mode...\n");
     switch (gfx_plugin)
     {
        case GFX_GLIDE64:
#ifdef HAVE_GLIDE64
           glide_set_filtering(retro_filtering);
#endif
           break;
        case GFX_ANGRYLION:
#ifdef HAVE_THR_AL
           angrylion_set_filtering(retro_filtering);
#endif
           break;
        case GFX_RICE:
#ifdef HAVE_RICE
           /* TODO/FIXME */
#endif
           break;
        case GFX_PARALLEL:
#ifdef HAVE_PARALLEL
           /* Stub */
#endif
           break;
        case GFX_GLN64:
#ifdef HAVE_GLN64
           /* Stub */
#endif
        case GFX_GLIDEN64:
#ifdef HAVE_GLIDEN64
           /* Stub */
#endif
           break;
     }
}

unsigned setting_get_dithering(void)
{
   return retro_dithering;
}

static void gfx_set_dithering(void)
{
   if (log_cb)
      log_cb(RETRO_LOG_DEBUG, "Set dithering mode...\n");

   switch (gfx_plugin)
   {
      case GFX_GLIDE64:
#ifdef HAVE_GLIDE64
         /* Stub */
#endif
         break;
      case GFX_ANGRYLION:
#ifdef HAVE_THR_AL
         angrylion_set_vi_dedither(!retro_dithering);
         angrylion_set_dithering(retro_dithering);
#endif
         break;
      case GFX_RICE:
#ifdef HAVE_RICE
         /* Stub */
#endif
         break;
      case GFX_PARALLEL:
         break;
      case GFX_GLN64:
#ifdef HAVE_GLN64
         /* Stub */
#endif
      case GFX_GLIDEN64:
#ifdef HAVE_GLIDEN64
         /* Stub */
#endif
         break;
     }
}

/* Maps a mouse-button option value to the button codes consumed by
 * apply_mouse_button() in emulate_game_controller_via_libretro.c */
static int parse_mouse_button(const char* value)
{
   static const char* const names[] = {
      "Z", "A", "B", "L", "R", "Start",
      "C-Up", "C-Down", "C-Left", "C-Right",
      "D-Pad Up", "D-Pad Down", "D-Pad Left", "D-Pad Right"
   };
   int i;
   for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
   {
      if (!strcmp(value, names[i]))
         return i + 1;
   }
   return 0; /* "None" or unrecognized */
}

#ifdef HAVE_GLIDEN64
extern void gln64_vr_update_config(void);

/* Yaw of an orientation's forward direction (-Z), around +Y */
static float vr_forward_yaw(const float q[4])
{
   const float fx = -2.0f * (q[0] * q[2] + q[1] * q[3]);
   const float fz = -(1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]));
   return atan2f(-fx, -fz);
}

/* Reads the eye poses for immersive mode. The frontend shows its next frame
 * with the poses read last, so they are read only when GLideN64 starts a
 * picture with them. */
static void vr_read_pose(void)
{
   struct retro_vr_frame_state frame;
   bool valid = false;

   if (VRMode == VR_MODE_IMMERSIVE && (vr_views_status & RETRO_VIDEO_VIEWS_STATUS_HMD) &&
         environ_cb(RETRO_ENVIRONMENT_GET_VR_FRAME_STATE, &frame))
   {
      int eye;
      if (frame.flags & RETRO_VR_FRAME_RECENTERED)
         vr_reference_set = false;
      if (!vr_reference_set)
      {
         vr_reference_yaw = vr_forward_yaw(frame.eyes[RETRO_VR_EYE_LEFT].orientation);
         vr_reference_set = true;
      }

      for (eye = 0; eye < 2; ++eye)
      {
         const float *o   = frame.eyes[eye].orientation;
         const float half = -0.5f * vr_reference_yaw;
         const float ry   = sinf(half), rw = cosf(half);
         int row, column;
         /* The eye's orientation relative to the reference: yaw(-reference) * eye */
         const float x = rw * o[0] + ry * o[2];
         const float y = rw * o[1] + ry * o[3];
         const float z = rw * o[2] - ry * o[0];
         const float w = rw * o[3] - ry * o[1];
         /* Maps the eye's directions to the reference; GLideN64 wants the transpose */
         float r[3][3];
         r[0][0] = 1 - 2 * (y * y + z * z);
         r[0][1] = 2 * (x * y - z * w);
         r[0][2] = 2 * (x * z + y * w);
         r[1][0] = 2 * (x * y + z * w);
         r[1][1] = 1 - 2 * (x * x + z * z);
         r[1][2] = 2 * (y * z - x * w);
         r[2][0] = 2 * (x * z - y * w);
         r[2][1] = 2 * (y * z + x * w);
         r[2][2] = 1 - 2 * (x * x + y * y);
         for (row = 0; row < 3; ++row)
            for (column = 0; column < 3; ++column)
               vr_pose_rotation[eye][row * 3 + column] = r[column][row];
         memcpy(vr_pose_tangents[eye], frame.eyes[eye].fov_tan, sizeof(vr_pose_tangents[eye]));
      }
      if (++vr_pose_id <= 0)
         vr_pose_id = 1;
      valid = true;
   }
   vr_pose_valid = valid;
}

static void vr_begin_frame(void)
{
   unsigned status = 0;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status))
      status = 0;
   vr_views_status = status;
}

/* A picture drawn for older poses than those read last, such as the front
 * buffer still shown while the next is drawn, goes out as a dupe: the
 * frontend keeps the last frame with the poses it was shown with. */
static bool vr_present_as_dupe(void)
{
   return VRMode == VR_MODE_IMMERSIVE
      && (vr_views_status & RETRO_VIDEO_VIEWS_STATUS_HMD)
      && vr_presented_pose > 0 && vr_presented_pose != vr_pose_id;
}

/* The side by side frame as a left/right pair, head tracked when the picture
 * was drawn for this frame's eye poses. Menus and cut scenes go on a screen. */
static void vr_set_views(void)
{
   struct retro_video_view views[2];
   struct retro_video_views map;
   const bool tracked = VRMode == VR_MODE_IMMERSIVE &&
      (vr_views_status & RETRO_VIDEO_VIEWS_STATUS_HMD) && vr_presented_pose > 0;

   memset(&map, 0, sizeof(map));
   map.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;

   if (!(vr_views_status & RETRO_VIDEO_VIEWS_STATUS_PRESENTS))
   {
      /* No views: the packed side by side frame is shown as it is */
      if (vr_views_sent)
         environ_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map);
      vr_views_sent = false;
      return;
   }

   memset(views, 0, sizeof(views));
   views[0].x      = 0;
   views[0].eye    = RETRO_VIDEO_VIEW_EYE_LEFT;
   views[1].x      = vr_eye_width;
   views[1].eye    = RETRO_VIDEO_VIEW_EYE_RIGHT;
   views[0].width  = views[1].width  = vr_eye_width;
   views[0].height = views[1].height = screen_height;
   views[0].aspect_ratio = views[1].aspect_ratio = tracked ? 0.0f : screen_aspect_ratio;

   map.views     = views;
   map.num_views = 2;
   map.flags     = tracked ? RETRO_VIDEO_VIEWS_FLAG_TRACKED : 0;
   vr_views_sent = environ_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map);
}

/* The mode for this content: only with GLideN64, and not on a GLES 2 context,
 * which cannot blit the left eye aside. Restart required. */
static void vr_read_mode(void)
{
   VRMode = VR_MODE_OFF;
   if (gfx_plugin == GFX_GLIDEN64 && !(gl_inited && glsm_context_is_gles2()))
   {
      struct retro_variable var = { CORE_NAME "-vr-mode", NULL };
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      {
         if (!strcmp(var.value, "stereoscopic"))
            VRMode = VR_MODE_STEREOSCOPIC;
         else if (!strcmp(var.value, "immersive"))
            VRMode = VR_MODE_IMMERSIVE;
      }
   }
}

/* The depth settings, live; and the frame, both eyes side by side */
static void vr_update_variables(bool startup)
{
   struct retro_variable var;

   var.key = CORE_NAME "-vr-separation";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      VRSeparation = atoi(var.value) / 1000.0f;

   var.key = CORE_NAME "-vr-depth-boost";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      VRDepthBoost = atoi(var.value) / 100.0f;

   var.key = CORE_NAME "-vr-immersive-world-scale";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      VRImmersiveWorldScale = atoi(var.value) / 100.0f;

   var.key = CORE_NAME "-vr-immersive-hud-scale";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      VRImmersiveHudScale = atoi(var.value) / 100.0f;

   var.key = CORE_NAME "-vr-immersive-distance";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      VRImmersiveDistance = atoi(var.value) / 100.0f;

   var.key = CORE_NAME "-vr-aim-controller";
   var.value = NULL;
   vr_aim_hand = -1;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "left"))
         vr_aim_hand = RETRO_VR_HAND_LEFT;
      else if (!strcmp(var.value, "right"))
         vr_aim_hand = RETRO_VR_HAND_RIGHT;
   }

   var.key = CORE_NAME "-vr-aim-invert-y";
   var.value = NULL;
   vr_aim_invert_y = false;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      vr_aim_invert_y = !strcmp(var.value, "on");

   var.key = CORE_NAME "-vr-aim-output";
   var.value = NULL;
   vr_aim_buttons_mode = false;
   vr_aim_port = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      vr_aim_buttons_mode = !strncmp(var.value, "buttons", 7);
      vr_aim_port         = strstr(var.value, "-p2") ? 1 : 0;
   }

   var.key = CORE_NAME "-vr-aim-button-threshold";
   var.value = NULL;
   vr_aim_threshold = 0.5f;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      int pct = atoi(var.value);
      if (pct < 5)  pct = 5;
      if (pct > 95) pct = 95;
      vr_aim_threshold = pct / 100.0f;
   }

   var.key = CORE_NAME "-vr-aim-button-up";
   var.value = NULL;
   vr_aim_btn_up = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      vr_aim_btn_up = parse_mouse_button(var.value);

   var.key = CORE_NAME "-vr-aim-button-down";
   var.value = NULL;
   vr_aim_btn_down = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      vr_aim_btn_down = parse_mouse_button(var.value);

   var.key = CORE_NAME "-vr-aim-button-left";
   var.value = NULL;
   vr_aim_btn_left = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      vr_aim_btn_left = parse_mouse_button(var.value);

   var.key = CORE_NAME "-vr-aim-button-right";
   var.value = NULL;
   vr_aim_btn_right = 0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      vr_aim_btn_right = parse_mouse_button(var.value);

   if (!startup && gfx_plugin == GFX_GLIDEN64)
      gln64_vr_update_config();

   vr_eye_width = screen_width;
   if (VRMode != VR_MODE_OFF)
      screen_width *= 2;
}

/* Called by GLideN64 when it starts a picture in immersive mode */
int libretro_vr_immersive_pose(float rotation[2][9], float tangents[2][4])
{
   vr_read_pose();
   if (!vr_pose_valid)
      return 0;
   memcpy(rotation, vr_pose_rotation, sizeof(vr_pose_rotation));
   memcpy(tangents, vr_pose_tangents, sizeof(vr_pose_tangents));
   return vr_pose_id;
}

/* Called by GLideN64 before each swap: the poses the picture was drawn for,
 * negative when drawn for a screen, 0 when not drawn for a head pose */
void libretro_vr_immersive_present(int pose)
{
   vr_presented_pose = pose;
}

static bool vr_aim_dir(bool was, float v, float on)
{
   return v > (was ? on * VR_AIM_RELEASE_FRACTION : on);
}

/* The hand's ray is cast onto a plane VR_AIM_DISTANCE in front of the head
 * and the dot's angles */
static void vr_aim_update(void)
{
   static struct retro_vr_controller_poses poses;
   struct retro_vr_head_pose head;
   const struct retro_vr_hand_state *hand;
   const float *q, *p;
   float dx, dy, dz, t, x, y;
   const unsigned prev_dirs = vr_aim_dirs;

   /* Any early return below leaves both cleared, which releases every
    * button when tracking is lost. */
   vr_aim_valid = false;
   vr_aim_dirs  = 0;

   if (vr_aim_hand < 0 ||
       !environ_cb(RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES, &poses))
      return;

   hand = &poses.hands[vr_aim_hand];
   if (!(hand->flags & RETRO_VR_HAND_ACTIVE) ||
       !(hand->aim.flags & RETRO_VR_POSE_ORIENTATION_VALID) ||
       !(hand->aim.flags & RETRO_VR_POSE_POSITION_VALID))
      return;

   if (!environ_cb(RETRO_ENVIRONMENT_GET_VR_HEAD_POSE, &head) ||
       !(head.flags & RETRO_VR_HEAD_POSE_POSITION_VALID))
      return;

   /* ray direction: -Z rotated by the aim orientation (x, y, z, w) */
   q  = hand->aim.orientation;
   p  = hand->aim.position;
   dx = -2.0f * (q[0] * q[2] + q[1] * q[3]);
   dy = -2.0f * (q[1] * q[2] - q[0] * q[3]);
   dz = -(1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]));

   if (dz > -0.05f)   /* pointing sideways or backwards */
      return;

   /* the plane is z = head.z - distance */
   t = (head.position[2] - VR_AIM_DISTANCE - p[2]) / dz;
   if (t <= 0.0f)
      return;

   x = atan2f(p[0] + t * dx - head.position[0], VR_AIM_DISTANCE) / VR_AIM_RANGE;
   y = atan2f(p[1] + t * dy - head.position[1], VR_AIM_DISTANCE) / VR_AIM_RANGE;

   if (vr_aim_invert_y)
      y = -y;

   vr_aim_x = (x >  1.0f) ?  1.0f : (x < -1.0f) ? -1.0f : x;
   vr_aim_y = (y >  1.0f) ?  1.0f : (y < -1.0f) ? -1.0f : y;
   vr_aim_valid = true;

   if (vr_aim_buttons_mode)
   {
      if (vr_aim_dir((prev_dirs & VR_AIM_DIR_UP)    != 0,  vr_aim_y, vr_aim_threshold))
         vr_aim_dirs |= VR_AIM_DIR_UP;
      if (vr_aim_dir((prev_dirs & VR_AIM_DIR_DOWN)  != 0, -vr_aim_y, vr_aim_threshold))
         vr_aim_dirs |= VR_AIM_DIR_DOWN;
      if (vr_aim_dir((prev_dirs & VR_AIM_DIR_LEFT)  != 0, -vr_aim_x, vr_aim_threshold))
         vr_aim_dirs |= VR_AIM_DIR_LEFT;
      if (vr_aim_dir((prev_dirs & VR_AIM_DIR_RIGHT) != 0,  vr_aim_x, vr_aim_threshold))
         vr_aim_dirs |= VR_AIM_DIR_RIGHT;
   }
}

/* For the input plugin: true when a laser aim sample exists this frame and
 * the pointer is set to drive the stick of this port */
bool libretro_vr_aim_stick(int port, float *x, float *y)
{
   if (!vr_aim_valid || vr_aim_buttons_mode || port != vr_aim_port)
      return false;
   *x = vr_aim_x;
   *y = vr_aim_y;
   return true;
}

/* For the input plugin: held directions (VR_AIM_DIR_*) for this port,
 * 0 unless the pointer is in Four Buttons mode on that port */
unsigned libretro_vr_aim_dirs(int port)
{
   return (vr_aim_buttons_mode && port == vr_aim_port) ? vr_aim_dirs : 0;
}
#else
bool libretro_vr_aim_stick(int port, float *x, float *y) { return false; }
unsigned libretro_vr_aim_dirs(int port) { return 0; }
#endif /* HAVE_GLIDEN64 */

/* The renderers whose window is opened at the size the options give */
static bool renderer_has_window(void)
{
   return gfx_plugin == GFX_GLIDEN64 || gfx_plugin == GFX_GLIDE64
       || gfx_plugin == GFX_RICE     || gfx_plugin == GFX_GLN64;
}

void update_variables(bool startup)
{
   struct retro_variable var;
   const uint32_t opened_width = screen_width, opened_height = screen_height;

   /* CPU core selection: pure interpreter (0), cached interpreter (1),
    * or dynamic recompiler (2+). next reads r4300_emumode at init_device;
    * the fork exposes it via the parallel-n64-cpucore core option. When both
    * dynarecs are compiled in, the dropdown also distinguishes the JIT backend
    * (dynamic_recompiler -> Hacktarux, dynamic_recompiler_ari64 -> ari64), which
    * sets r4300_jit_backend. */
   if (startup)
   {
      struct retro_variable cpuvar;
      cpuvar.key = "parallel-n64-cpucore";
      cpuvar.value = NULL;
#if !defined(NEW_DYNAREC) && defined(HAVE_DYNAREC_HACKTARUX)
      r4300_jit_backend = 1; /* R4300_JIT_HACKTARUX: ari64 is not compiled in */
#else
      r4300_jit_backend = 0; /* default: ari64 */
#endif
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &cpuvar) && cpuvar.value)
      {
         if (!strcmp(cpuvar.value, "pure_interpreter"))   r4300_emumode = 0;
         else if (!strcmp(cpuvar.value, "cached_interpreter")) r4300_emumode = 1;
         else
         {
            r4300_emumode = 2; /* dynarec */
#if defined(HAVE_DYNAREC_HACKTARUX) && defined(NEW_DYNAREC)
            /* With both backends built, "dynamic_recompiler" selects Hacktarux
             * and "dynamic_recompiler_ari64" selects ari64. */
            if (!strcmp(cpuvar.value, "dynamic_recompiler_ari64"))
               r4300_jit_backend = 0; /* R4300_JIT_ARI64 */
            else
               r4300_jit_backend = 1; /* R4300_JIT_HACKTARUX */
#endif
         }
      }
      else
         r4300_emumode = 2; /* default: dynamic recompiler */
#ifndef DYNAREC
      /* None is built in: a value kept from a build that had one, or no
       * value at all, is the cached interpreter */
      if (r4300_emumode > 1)
         r4300_emumode = 1;
#endif
   }
   /* NOTE: the CPU core / JIT backend is applied at startup only. Changing it in
    * the Quick Menu while content is running must NOT switch dynarecs on the fly
    * -- the live backend's recompiled blocks and register state are not valid for
    * the other backend, so a mid-run flip would crash. The new selection takes
    * effect on the next core restart, matching upstream behaviour. */

  if (startup)
  {
	  struct retro_variable expvar;
	  struct retro_variable ddvar;

	  /* Expansion Pak. main.c derives rdram_size from ForceDisableExtraMem, but
	   * nothing ever assigned it, so the option was inert and every game got the
	   * full 8MB whatever the user picked -- titles that require the Pak booted
	   * with it "off", and titles meant to be tested without it could not be.
	   * Startup only, since rdram_size is fixed when the device is built. */
	  expvar.key = "parallel-n64-disable_expmem";
	  expvar.value = NULL;
	  ForceDisableExtraMem = 0;
	  if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &expvar) && expvar.value)
		  ForceDisableExtraMem = !strcmp(expvar.value, "disabled") ? 1 : 0;

	  /* 64DD Hardware. Decides how content that carries neither a cartridge
	   * header nor a D64 region marker is classified: with the option on, such
	   * content goes to the disk drive. Positively identified content is
	   * routed by its header either way. Startup only, before retro_load_game
	   * classifies anything. */
	  ddvar.key = "parallel-n64-64dd-hardware";
	  ddvar.value = NULL;
	  dd_hardware = false;
	  if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &ddvar) && ddvar.value)
		  dd_hardware = !strcmp(ddvar.value, "enabled");

	  /* Startup only: the value is consumed when the ari64 dynarec builds
	   * its memory map, and a mid-game toggle would leave stale mappings. */
	  ddvar.key = "parallel-n64-goldeneye-tlb-hack";
	  ddvar.value = NULL;
	  goldeneye_tlb_hack = 1;
	  if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &ddvar) && ddvar.value)
		  goldeneye_tlb_hack = !strcmp(ddvar.value, "enabled");
  }

#if defined(HAVE_PARALLEL)
   var.key = "parallel-n64-parallel-rdp-synchronous";
   var.value = NULL;
   if (g_force_parallel_sync)
   {
      /* This game reads rendered frames back from RDRAM and soft-locks
       * with asynchronous RDP; ignore the core option. */
      parallel_set_synchronous_rdp(true);
   }
   else if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      parallel_set_synchronous_rdp(!strcmp(var.value, "enabled"));
   else
      parallel_set_synchronous_rdp(true);

   var.key = "parallel-n64-parallel-rdp-overscan";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	   parallel_set_overscan_crop(strtol(var.value, NULL, 0));
   else
	   parallel_set_overscan_crop(0);
   
   var.key = "parallel-n64-parallel-rdp-divot-filter";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	   parallel_set_divot_filter(!strcmp(var.value, "enabled"));
   else
	   parallel_set_divot_filter(true);

   var.key = "parallel-n64-parallel-rdp-gamma-dither";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	   parallel_set_gamma_dither(!strcmp(var.value, "enabled"));
   else
	   parallel_set_gamma_dither(true);

   var.key = "parallel-n64-parallel-rdp-vi-aa";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	   parallel_set_vi_aa(!strcmp(var.value, "enabled"));
   else
	   parallel_set_vi_aa(true);

   var.key = "parallel-n64-parallel-rdp-vi-bilinear";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	   parallel_set_vi_scale(!strcmp(var.value, "enabled"));
   else
	   parallel_set_vi_scale(true);

   var.key = "parallel-n64-parallel-rdp-dither-filter";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
	   parallel_set_dither_filter(!strcmp(var.value, "enabled"));
   else
	   parallel_set_dither_filter(true);

   var.key = "parallel-n64-upscaling";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
       parallel_set_upscaling(strtol(var.value, NULL, 0));
   else
       parallel_set_upscaling(1);

   var.key = "parallel-n64-parallel-rdp-super-sampled-read-back";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
       parallel_set_super_sampled_read_back(!strcmp(var.value, "enabled"));
   else
       parallel_set_super_sampled_read_back(false);

   var.key = "parallel-n64-parallel-rdp-super-sampled-read-back-dither";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
       parallel_set_super_sampled_dither(!strcmp(var.value, "enabled"));
   else
       parallel_set_super_sampled_dither(true);

   var.key = "parallel-n64-parallel-rdp-downscaling";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
       if (!strcmp(var.value, "disable"))
           parallel_set_downscaling_steps(0);
       else if (!strcmp(var.value, "1/2"))
           parallel_set_downscaling_steps(1);
       else if (!strcmp(var.value, "1/4"))
           parallel_set_downscaling_steps(2);
       else if (!strcmp(var.value, "1/8"))
           parallel_set_downscaling_steps(3);
   }
   else
       parallel_set_downscaling_steps(0);

   var.key = "parallel-n64-parallel-rdp-native-texture-lod";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
       parallel_set_native_texture_lod(!strcmp(var.value, "enabled"));
   else
       parallel_set_native_texture_lod(false);

   var.key = "parallel-n64-parallel-rdp-native-tex-rect";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
       parallel_set_native_tex_rect(!strcmp(var.value, "enabled"));
   else
       parallel_set_native_tex_rect(true);
#endif

   var.key   = "parallel-n64-send_allist_to_hle_rsp";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      /* "enabled"/"disabled" are the values this option had when it was a
       * boolean; keep accepting them so existing configs keep their meaning. */
      if (!strcmp(var.value, "hle") || !strcmp(var.value, "enabled"))
         audio_rsp_mode = AUDIO_RSP_HLE;
      else if (!strcmp(var.value, "accurate"))
         audio_rsp_mode = AUDIO_RSP_ACCURATE;
      else
         audio_rsp_mode = AUDIO_RSP_FOLLOW;
   }
   else
      audio_rsp_mode = AUDIO_RSP_FOLLOW;

   /* Enhanced HLE voice interpolation.  The quality value is the tap
    * count; zero turns the enhancement off and restores the microcode's
    * own four-tap kernel, which is the bit-accurate path. */
   {
      int enhanced_taps = 0;

      var.key   = "parallel-n64-enhanced-hle-audio";
      var.value = NULL;

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
            && !strcmp(var.value, "enabled"))
      {
         enhanced_taps = 32;              /* matches the option default */

         var.key   = "parallel-n64-enhanced-hle-audio-quality";
         var.value = NULL;

         if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
            enhanced_taps = atoi(var.value);
      }

      resample_hq_set_quality(enhanced_taps);
   }

   var.key   = "parallel-n64-screensize";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      /* TODO/FIXME - hack - force screen width and height back to 640x480 in case
       * we change it with Angrylion. If we ever want to support variable resolution sizes in Angrylion
       * then we need to drop this. */
      if (
#ifdef HAVE_THR_AL
            gfx_plugin == GFX_ANGRYLION || 
#endif
            sscanf(var.value ? var.value : "640x480", "%dx%d", &screen_width, &screen_height) != 2)
      {
         screen_width  = 640;
         screen_height = 480;
      }
   }
   else
   {
      screen_width  = 640;
      screen_height = 480;
   }

#ifdef HAVE_GLIDE64
   /* read at Glide64's window opening: a restart applies it */
   var.key = CORE_NAME "-glide64-shared-shader";
   var.value = NULL;
   glitch64_shared_shader = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
      ? !strcmp(var.value, "enabled") : SHARED_SHADER_ON;
#endif
#ifdef HAVE_RICE
   /* read at Rice's window opening: a restart applies it */
   var.key = CORE_NAME "-rice-shared-shader";
   var.value = NULL;
   rice_shared_shader = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
      ? !strcmp(var.value, "enabled") : SHARED_SHADER_ON;
#endif
#ifdef HAVE_GLN64
   /* read at glN64's window opening: a restart applies it */
   var.key = CORE_NAME "-gln64-shared-shader";
   var.value = NULL;
   gln64_shared_shader = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
      ? !strcmp(var.value, "enabled") : SHARED_SHADER_ON;
   var.key = CORE_NAME "-gln64-BilinearMode";
   var.value = NULL;
   gln64_three_point = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
      && !strcmp(var.value, "3point");
#endif

   if (startup)
   {
      var.key = "parallel-n64-gfxplugin";
      var.value = NULL;

      environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);

      if (var.value)
      {
#if defined(HAVE_GLN64) || defined(HAVE_GLIDEN64) || defined(HAVE_RICE) || defined(HAVE_GLIDE64) || defined(HAVE_THR_AL) || defined(HAVE_PARALLEL)
#ifdef HAVE_GLN64
         if (!strcmp(var.value, "gln64"))
            gfx_plugin = GFX_GLN64;
#endif
#ifdef HAVE_GLIDEN64
         if (!strcmp(var.value, "gliden64"))
            gfx_plugin = GFX_GLIDEN64;
#endif
#ifdef HAVE_RICE
         if (!strcmp(var.value, "rice"))
            gfx_plugin = GFX_RICE;
#endif
#ifdef HAVE_GLIDE64
         if(!strcmp(var.value, "glide64"))
            gfx_plugin = GFX_GLIDE64;
#endif
#ifdef HAVE_THR_AL
         if(!strcmp(var.value, "angrylion"))
            gfx_plugin = GFX_ANGRYLION;
#endif
#ifdef HAVE_PARALLEL
         if(!strcmp(var.value, "parallel"))
            gfx_plugin = GFX_PARALLEL;
#endif
#endif
      }
      else
         core_settings_autoselect_gfx_plugin();
   }

   
#ifdef HAVE_THR_AL
   var.key = "parallel-n64-angrylion-vioverlay";
   var.value = NULL;

   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);

   if (var.value)
   {
      if(!strcmp(var.value, "Filtered"))
      {
         angrylion_set_vi(0);
         angrylion_set_vi_dedither(1);
         angrylion_set_vi_blur(1);
      }
      else if(!strcmp(var.value, "AA+Blur"))
      {
         angrylion_set_vi(0);
         angrylion_set_vi_dedither(0);
         angrylion_set_vi_blur(1);
      }
      else if(!strcmp(var.value, "AA+Dedither"))
      {
         angrylion_set_vi(0);
         angrylion_set_vi_dedither(1);
         angrylion_set_vi_blur(0);
      }
      else if(!strcmp(var.value, "AA only"))
      {
         angrylion_set_vi(0);
         angrylion_set_vi_dedither(0);
         angrylion_set_vi_blur(0);
      }
      else if(!strcmp(var.value, "Unfiltered"))
      {
         angrylion_set_vi(1);
         angrylion_set_vi_dedither(1);
         angrylion_set_vi_blur(1);
      }
      else if(!strcmp(var.value, "Depth"))
      {
         angrylion_set_vi(2);
         angrylion_set_vi_dedither(1);
         angrylion_set_vi_blur(1);
      }
      else if(!strcmp(var.value, "Coverage"))
      {
         angrylion_set_vi(3);
         angrylion_set_vi_dedither(1);
         angrylion_set_vi_blur(1);
      }
   }
   else
   {
      angrylion_set_vi(0);
      angrylion_set_vi_dedither(1);
      angrylion_set_vi_blur(1);
   }

   var.key = "parallel-n64-angrylion-deinterlace";
   var.value = NULL;
   angrylion_set_deinterlace(
      environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
      && !strcmp(var.value, "bob"));

#ifdef HAVE_THR_AL
   /* the upscaling factor is shared with ParaLLEl-RDP, which reads it in
    * its own block above when it is built; angrylion reads it here so
    * the setting works in builds without it */
   var.key = "parallel-n64-upscaling";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      angrylion_set_upscaling(strtol(var.value, NULL, 0));
   else
      angrylion_set_upscaling(1);

   /* shared with ParaLLEl-RDP in the same way */
   var.key = "parallel-n64-parallel-rdp-native-texture-lod";
   var.value = NULL;
   angrylion_set_native_texture_lod(
      environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
      && !strcmp(var.value, "enabled"));
#endif

   var.key = "parallel-n64-angrylion-sync";
   var.value = NULL;

   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);

   if (var.value)
   {
      if(!strcmp(var.value, "High"))
         angrylion_set_synclevel(2);
      else if(!strcmp(var.value, "Medium"))
         angrylion_set_synclevel(1);
      else if(!strcmp(var.value, "Low"))
         angrylion_set_synclevel(0);
   }
   else
      angrylion_set_synclevel(0);

   var.key = "parallel-n64-angrylion-multithread";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if(!strcmp(var.value, "off"))
         angrylion_set_synchronous(1);
      else
      {
         angrylion_set_synchronous(0);
         if(!strcmp(var.value, "all threads"))
            angrylion_set_threads(0);
         else
            angrylion_set_threads(atoi(var.value));
      }
   }
   else
   {
      angrylion_set_synchronous(0);
      angrylion_set_threads(0);
   }

   var.key = "parallel-n64-angrylion-overscan";
   var.value = NULL;

   environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var);

   if (var.value)
   {
      if(!strcmp(var.value, "enabled"))
         angrylion_set_overscan(1);
      else if(!strcmp(var.value, "disabled"))
         angrylion_set_overscan(0);
   }
   else
      angrylion_set_overscan(0);
#endif


   /* Whether to translate the GFX task to HLE rather than running the LLE
    * microcode is, in general, the user's choice via the RSP plugin option.
    * Historically the core force-enabled HLE GFX whenever the active video
    * plugin was not the one paired with the build's native LLE path
    * (angrylion for the threaded software build, parallel for the Vulkan
    * build). That silently overrode an explicit "cxd4" selection, making a
    * requested LLE run secretly execute the HLE emitter. Only apply that
    * fallback when the RSP plugin is left on "auto"; an explicit choice is
    * honoured as-is.
    *
    * This decision is latched at load (startup): the live RSP plugin is
    * connected once, in emu_step_initialize(), and is never reconnected on
    * a mid-run option change. Re-deriving CFG_HLE_GFX from a changed
    * -rspplugin while the old RSP plugin keeps running desynced the GFX
    * path from the live RSP and left parallel-rsp spinning at close-content
    * (its DoRspCycles loop never reaching SP_STATUS_HALT). Honour the RSP
    * plugin choice on the next content load instead. */
   if (startup)
   {
      CFG_HLE_GFX = 0;
      {
         struct retro_variable rsp_var = { CORE_NAME "-rspplugin", 0 };
         int rsp_is_auto = 1;
         environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &rsp_var);
         if (rsp_var.value && strcmp(rsp_var.value, "auto") != 0)
            rsp_is_auto = 0;

         if (rsp_is_auto)
         {
#ifdef HAVE_THR_AL
            if (gfx_plugin != GFX_ANGRYLION)
               CFG_HLE_GFX = 1;
#endif

#ifdef HAVE_PARALLEL
            if (gfx_plugin != GFX_PARALLEL)
               CFG_HLE_GFX = 1;
#endif
         }
      }
   }
   CFG_HLE_AUD = 0; /* There is no HLE audio code in libretro audio plugin. */

   var.key = "parallel-n64-filtering";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      static signed old_filtering = -1;
      if (!strcmp(var.value, "automatic"))
         retro_filtering = 0;
      else if (!strcmp(var.value, "N64 3-point"))
         retro_filtering = 1;
      else if (!strcmp(var.value, "nearest"))
         retro_filtering = 2;
      else if (!strcmp(var.value, "bilinear"))
         retro_filtering = 3;

      if (retro_filtering != old_filtering)
	gfx_set_filtering();

      old_filtering      = retro_filtering;
   }

   var.key = "parallel-n64-dithering";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      static signed old_dithering = -1;

      if (!strcmp(var.value, "enabled"))
         retro_dithering = 1;
      else if (!strcmp(var.value, "disabled"))
         retro_dithering = 0;

      gfx_set_dithering();

      old_dithering      = retro_dithering;
   }
   else
   {
      retro_dithering = 1;
      gfx_set_dithering();
   }

   var.key = "parallel-n64-polyoffset-factor";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      float new_val = (float)atoi(var.value);
      polygonOffsetFactor = new_val;
   }

   var.key = "parallel-n64-polyoffset-units";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      float new_val = (float)atoi(var.value);
      polygonOffsetUnits = new_val;
   }

   var.key = "parallel-n64-astick-deadzone";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      astick_deadzone = ( atoi(var.value) * 0x8000 ) / 100;

   var.key = "parallel-n64-astick-snap-angle-active";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "enabled"))
         astick_snap_active = 1;
      else if (!strcmp(var.value, "disabled"))
         astick_snap_active = 0;
   }

   var.key = "parallel-n64-astick-snap-max-angle";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      astick_snap_max_angle = (int)(atoi(var.value));
   }

   var.key = "parallel-n64-astick-snap-min-displacement-percent";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      astick_snap_min_displacement_percent = (int)(atoi(var.value));
   }

   var.key = "parallel-n64-astick-sensitivity";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      astick_sensitivity = atoi(var.value);

   var.key = "parallel-n64-mouse-mode";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      mouse_mode = !strcmp(var.value, "True");

   var.key = "parallel-n64-mouse-sensitivity-x";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      int val = atoi(var.value);
      mouse_sensitivity_x = (val < -500) ? -500 : (val > 500) ? 500 : val;
   }

   var.key = "parallel-n64-mouse-sensitivity-y";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      int val = atoi(var.value);
      mouse_sensitivity_y = (val < -500) ? -500 : (val > 500) ? 500 : val;
   }

   var.key = "parallel-n64-mouse-boost";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      int val = atoi(var.value);
      mouse_boost = (val < 0) ? 0 : (val > 10) ? 10 : val;
   }

   var.key = "parallel-n64-mouse-left";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      mouse_left_btn = parse_mouse_button(var.value);

   var.key = "parallel-n64-mouse-right";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      mouse_right_btn = parse_mouse_button(var.value);

   var.key = "parallel-n64-mouse-middle";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      mouse_middle_btn = parse_mouse_button(var.value);

   var.key = "parallel-n64-mouse-wheel-up";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      mouse_wheel_up_btn = parse_mouse_button(var.value);

   var.key = "parallel-n64-mouse-wheel-down";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      mouse_wheel_down_btn = parse_mouse_button(var.value);

   var.key = "parallel-n64-gfxplugin-accuracy";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
       if (var.value && !strcmp(var.value, "veryhigh"))
          gfx_plugin_accuracy = 3;
       else if (var.value && !strcmp(var.value, "high"))
          gfx_plugin_accuracy = 2;
       else if (var.value && !strcmp(var.value, "medium"))
          gfx_plugin_accuracy = 1;
       else if (var.value && !strcmp(var.value, "low"))
          gfx_plugin_accuracy = 0;
   }

   var.key = "parallel-n64-virefresh";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "auto")) { }
      else if (!strcmp(var.value, "1500"))
         g_count_per_scanline = 1500;
      else if (!strcmp(var.value, "2200"))
         g_count_per_scanline = 2200;
   }

   var.key = "parallel-n64-alt-map";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      bool prev_alternate_mapping = alternate_mapping;
      if (!strcmp(var.value, "disabled"))
         alternate_mapping = false;
      else if (!strcmp(var.value, "enabled"))
         alternate_mapping = true;
      /* Re-publish the input descriptors immediately if the user
       * flipped the option mid-run. inputGetKeys_default_descriptor()
       * picks the alt-map vs standard layout based on the current
       * 'alternate_mapping' value and pushes a fresh
       * RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS array. Skip the
       * resubmit when nothing changed - including on the startup
       * pass, where inputInitiateControllers() sets the descriptors
       * when the ROM opens. */
      if (!startup && alternate_mapping != prev_alternate_mapping)
         inputGetKeys_default_descriptor();
   }


   {
      struct retro_variable pk1var = { "parallel-n64-pak1" };
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &pk1var) && pk1var.value)
      {
         int p1_pak = PLUGIN_NONE;
         if (!strcmp(pk1var.value, "rumble"))
            p1_pak = PLUGIN_RAW;
         else if (!strcmp(pk1var.value, "memory"))
            p1_pak = PLUGIN_MEMPAK;
         else if (!strcmp(pk1var.value, "biosensor"))
            p1_pak = PLUGIN_BIO_PAK;
         else if (!strcmp(pk1var.value, "transfer"))
            p1_pak = PLUGIN_TRANSFER_PAK;

         /* If controller struct is not initialised yet, set pad_pak_types instead
          * which will be looked at when initialising the controllers. */
         if (controller[0].control)
            controller[0].control->Plugin = p1_pak;
         else
            pad_pak_types[0] = p1_pak;

      }
   }

   {
      struct retro_variable pk2var = { "parallel-n64-pak2" };
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &pk2var) && pk2var.value)
      {
         int p2_pak = PLUGIN_NONE;
         if (!strcmp(pk2var.value, "rumble"))
            p2_pak = PLUGIN_RAW;
         else if (!strcmp(pk2var.value, "memory"))
            p2_pak = PLUGIN_MEMPAK;
         else if (!strcmp(pk2var.value, "biosensor"))
            p2_pak = PLUGIN_BIO_PAK;
         else if (!strcmp(pk2var.value, "transfer"))
            p2_pak = PLUGIN_TRANSFER_PAK;

         if (controller[1].control)
            controller[1].control->Plugin = p2_pak;
         else
            pad_pak_types[1] = p2_pak;

      }
   }

   {
      struct retro_variable pk3var = { "parallel-n64-pak3" };
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &pk3var) && pk3var.value)
      {
         int p3_pak = PLUGIN_NONE;
         if (!strcmp(pk3var.value, "rumble"))
            p3_pak = PLUGIN_RAW;
         else if (!strcmp(pk3var.value, "memory"))
            p3_pak = PLUGIN_MEMPAK;
         else if (!strcmp(pk3var.value, "biosensor"))
            p3_pak = PLUGIN_BIO_PAK;
         else if (!strcmp(pk3var.value, "transfer"))
            p3_pak = PLUGIN_TRANSFER_PAK;

         if (controller[2].control)
            controller[2].control->Plugin = p3_pak;
         else
            pad_pak_types[2] = p3_pak;

      }
   }

   {
      struct retro_variable pk4var = { "parallel-n64-pak4" };
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &pk4var) && pk4var.value)
      {
         int p4_pak = PLUGIN_NONE;
         if (!strcmp(pk4var.value, "rumble"))
            p4_pak = PLUGIN_RAW;
         else if (!strcmp(pk4var.value, "memory"))
            p4_pak = PLUGIN_MEMPAK;
         else if (!strcmp(pk4var.value, "biosensor"))
            p4_pak = PLUGIN_BIO_PAK;
         else if (!strcmp(pk4var.value, "transfer"))
            p4_pak = PLUGIN_TRANSFER_PAK;

         if (controller[3].control)
            controller[3].control->Plugin = p4_pak;
         else
            pad_pak_types[3] = p4_pak;
      }
   }
   
   var.key = CORE_NAME "-allow-unaligned-dma";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      AllowUnalignedDMA = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-dma-timing";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      g_dma_bus_timing = !strcmp(var.value, "registers") ? 1 : 0;

   var.key = CORE_NAME "-allow-large-roms";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      AllowLargeRoms = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-BilinearMode";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      bilinearMode = !strcmp(var.value, "3point") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-FXAA";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableFXAA = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-MultiSampling";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      MultiSampling = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-EnableLODEmulation";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableLODEmulation = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableFBEmulation";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableFBEmulation = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableN64DepthCompare";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "Compatible"))
         EnableN64DepthCompare = 2; // dcCompatible
      else if (!strcmp(var.value, "True"))
         EnableN64DepthCompare = 1; // dcFast
      else
         EnableN64DepthCompare = 0; // dcDisable
   }

   var.key = CORE_NAME "-gliden64-EnableCopyColorToRDRAM";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "TripleBuffer"))
         EnableCopyColorToRDRAM = 3;
      else if (!strcmp(var.value, "Async"))
         EnableCopyColorToRDRAM = 2;
      else if (!strcmp(var.value, "Sync"))
         EnableCopyColorToRDRAM = 1;
      else
         EnableCopyColorToRDRAM = 0;
   }

   var.key = CORE_NAME "-gliden64-EnableCopyColorFromRDRAM";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableCopyColorFromRDRAM = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableCopyDepthToRDRAM";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "Software"))
         EnableCopyDepthToRDRAM = 2;
      else if (!strcmp(var.value, "FromMem"))
         EnableCopyDepthToRDRAM = 1;
      else
         EnableCopyDepthToRDRAM = 0;
   }

   var.key = CORE_NAME "-gliden64-EnableHWLighting";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableHWLighting = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-CorrectTexrectCoords";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "Force"))
         CorrectTexrectCoords = 2;
      else if (!strcmp(var.value, "Auto"))
         CorrectTexrectCoords = 1;
      else
         CorrectTexrectCoords = 0;
   }

   var.key = CORE_NAME "-gliden64-BackgroundMode";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      BackgroundMode = !strcmp(var.value, "OnePiece") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableNativeResTexrects";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if(!strcmp(var.value, "False") || !strcmp(var.value, "Disabled"))
      {
         enableNativeResTexrects = 0; // NativeResTexrectsMode::ntDisable
      }
      else if(!strcmp(var.value, "Optimized"))
      {
         enableNativeResTexrects = 1; // NativeResTexrectsMode::ntOptimized
      }
      else if(!strcmp(var.value, "Unoptimized"))
      {
         enableNativeResTexrects = 2; // NativeResTexrectsMode::ntUnptimized (Note: upstream typo)
      }
   }

   var.key = CORE_NAME "-gliden64-txFilterMode";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "Smooth filtering 1"))
         txFilterMode = 1;
      else if (!strcmp(var.value, "Smooth filtering 2"))
         txFilterMode = 2;
      else if (!strcmp(var.value, "Smooth filtering 3"))
         txFilterMode = 3;
      else if (!strcmp(var.value, "Smooth filtering 4"))
         txFilterMode = 4;
      else if (!strcmp(var.value, "Sharp filtering 1"))
         txFilterMode = 5;
      else if (!strcmp(var.value, "Sharp filtering 2"))
         txFilterMode = 6;
      else
         txFilterMode = 0;
   }

   var.key = CORE_NAME "-gliden64-txEnhancementMode";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "As Is"))
         txEnhancementMode = 1;
      else if (!strcmp(var.value, "X2"))
         txEnhancementMode = 2;
      else if (!strcmp(var.value, "X2SAI"))
         txEnhancementMode = 3;
      else if (!strcmp(var.value, "HQ2X"))
         txEnhancementMode = 4;
      else if (!strcmp(var.value, "HQ2XS"))
         txEnhancementMode = 5;
      else if (!strcmp(var.value, "LQ2X"))
         txEnhancementMode = 6;
      else if (!strcmp(var.value, "LQ2XS"))
         txEnhancementMode = 7;
      else if (!strcmp(var.value, "HQ4X"))
         txEnhancementMode = 8;
      else if (!strcmp(var.value, "2xBRZ"))
         txEnhancementMode = 9;
      else if (!strcmp(var.value, "3xBRZ"))
         txEnhancementMode = 10;
      else if (!strcmp(var.value, "4xBRZ"))
         txEnhancementMode = 11;
      else if (!strcmp(var.value, "5xBRZ"))
         txEnhancementMode = 12;
      else if (!strcmp(var.value, "6xBRZ"))
         txEnhancementMode = 13;
      else
         txEnhancementMode = 0;
   }

   var.key = CORE_NAME "-gliden64-txFilterIgnoreBG";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      // "Filter background textures; True|False" (true=filter, false=ignore)
      txFilterIgnoreBG = !strcmp(var.value, "False") ? 1 : 0;
   }

   var.key = CORE_NAME "-gliden64-txHiresEnable";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      txHiresEnable = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-txCacheCompression";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableTxCacheCompression = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-txHiresFullAlphaChannel";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      txHiresFullAlphaChannel = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableLegacyBlending";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      enableLegacyBlending = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableFragmentDepthWrite";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableFragmentDepthWrite = !strcmp(var.value, "False") ? 0 : 1;
   }

#if !defined(VC)
   var.key = CORE_NAME "-gliden64-EnableShadersStorage";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableShadersStorage = !strcmp(var.value, "False") ? 0 : 1;
   }
#endif

   var.key = CORE_NAME "-gliden64-EnableTextureCache";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableTextureCache = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableHiResAltCRC";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableHiResAltCRC = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableCopyAuxToRDRAM";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableCopyAuxToRDRAM = !strcmp(var.value, "False") ? 0 : 1;
   }

   var.key = CORE_NAME "-gliden64-EnableOverscan";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableOverscan = !strcmp(var.value, "Enabled") ? 1 : 0;
   }

   var.key = CORE_NAME "-gliden64-OverscanTop";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      OverscanTop = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-OverscanLeft";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      OverscanLeft = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-OverscanRight";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      OverscanRight = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-OverscanBottom";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      OverscanBottom = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-GLideN64IniBehaviour";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "late"))
         GLideN64IniBehaviour = 0;
      else if (!strcmp(var.value, "early"))
         GLideN64IniBehaviour = 1;
      else if (!strcmp(var.value, "disabled"))
         GLideN64IniBehaviour = -1;
   }

   var.key = "parallel-n64-aspectratiohint";
   var.value = NULL;

   bool stretch = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value && 0 == strcmp(var.value, "widescreen");

   if (gfx_plugin == GFX_GLIDEN64)
   {
      var.key = CORE_NAME "-gliden64-viewport-hack";
      var.value = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      {
         if (!strcmp(var.value, "enabled")) {
            screen_aspect_ratio = 16.0 / 9.0;
            screen_width = screen_height * screen_aspect_ratio;
            AspectRatio = 3; // Aspect::aAdjust
         }
         else if (!strcmp(var.value, "steamdeck")) {
            screen_aspect_ratio = 16.0 / 10.0;
            screen_width = screen_height * screen_aspect_ratio;
            AspectRatio = 3; // Aspect::aAdjust
         }
         else if (stretch)
         {
            screen_aspect_ratio = 16.0 / 9.0;
            screen_width = screen_height * screen_aspect_ratio;
            AspectRatio = 2; // Aspect::a169
         }
         else
         {
            screen_aspect_ratio = 4.0 / 3.0;
            AspectRatio = 1; // Aspect::a43
         }
      }
   }

   var.key = CORE_NAME "-gliden64-EnableNativeResFactor";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      EnableNativeResFactor = atoi(var.value);
   }

   var.key = CORE_NAME "-gliden64-LegacySm64ToolsHacks";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      LegacySm64ToolsHacks = !strcmp(var.value, "enabled");
   }
   else
   {
      LegacySm64ToolsHacks = 1;
   }

   var.key = CORE_NAME "-gliden64-RemoveFBBlackBars";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      RemoveFBBlackBars = !strcmp(var.value, "enabled");
   }
   else
   {
      RemoveFBBlackBars = 1;
   }
   
   var.key = CORE_NAME "-OverrideSaveType";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if( !strcmp(var.value, "EEPROM_4KB") ) {
         OverrideSaveType = 1;
      } else if( !strcmp(var.value, "EEPROM_16KB") ) {
         OverrideSaveType = 2;
      } else if( !strcmp(var.value, "SRAM") ) {
         OverrideSaveType = 3;
      } else if( !strcmp(var.value, "FLASH_RAM") ) {
         OverrideSaveType = 4;
      } else if( !strcmp(var.value, "CONTROLLER_PACK") ) {
         OverrideSaveType = 5;
      } else if( !strcmp(var.value, "NONE") ) {
         OverrideSaveType = 6;
      } else {
         OverrideSaveType = 0;
      }
   }
   else
   {
      OverrideSaveType = 5;
   }
   
   
   var.key = CORE_NAME "-sdcard";
   var.value = NULL;
   if( environ_cb( RETRO_ENVIRONMENT_GET_VARIABLE, &var ) && var.value ) {
      if( !strcmp(var.value, "SummerCart64") ) {
         SdCardEmulationEnabled = 1;
      }
   }
   
    var.key = CORE_NAME "-rtc-savestate";
    var.value = NULL;
    RollbackRtcOnLoadState = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
       && var.value && !strcmp(var.value, "enabled");

   /* Aleck64 dipswitches follow the core options live */
   aleck64_apply_dips();

   patch_manager_check_variables();

#ifdef HAVE_GLIDEN64
   vr_update_variables(startup);
#endif

   /* That window is as large as it was opened until the content is started
    * again, whatever was selected since: a frame of any other size is not the
    * one that is drawn. */
   if (!startup && renderer_has_window())
   {
      screen_width  = opened_width;
      screen_height = opened_height;
#ifdef HAVE_GLIDEN64
      vr_eye_width  = VRMode != VR_MODE_OFF ? opened_width / 2 : opened_width;
#endif
   }
}

static void format_saved_memory(void)
{
   format_sram(saved_memory.sram);
   format_eeprom(saved_memory.eeprom, sizeof(saved_memory.eeprom));
   format_flashram(saved_memory.flashram);
   {
      int mp_i, mp_k;
      for (mp_i = 0; mp_i < 4; ++mp_i)
      {
         uint32_t serial[6];
         for (mp_k = 0; mp_k < 6; ++mp_k) serial[mp_k] = rand();
         format_mempak(saved_memory.mempack[mp_i], serial,
                       DEFAULT_MEMPAK_DEVICEID, DEFAULT_MEMPAK_BANKS,
                       DEFAULT_MEMPAK_VERSION);
      }
   }
}

/* Reads the content at 'path' into one malloc'd buffer, or a cartridge that
 * fits into 'lend' (*out is then 'lend'): a zip or 7z is
 * opened where it lies and only the rom is pulled out of it, anything else
 * is read whole through the handle that sniffed it.  When the user picks a
 * rom inside an archive, a block_extract core is handed
 * "archive#member"; that is split only when the whole path does not open,
 * since '#' is legal in a filename. */
static bool load_content_path(const char* path, uint8_t* lend, size_t lend_size,
      uint8_t** out, size_t* out_size)
{
   uint8_t     head[8];
   char*       arc_path = NULL;
   const char* member   = NULL;
   uint8_t*    buf      = NULL;
   bool        ret      = false;
   int64_t     size, got;
   int         kind;
   RFILE*      fp       = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!fp)
   {
      const char* hash = strrchr(path, '#');

      if (!hash || hash == path
            || !(arc_path = (char*)malloc((size_t)(hash - path) + 1)))
         return false;
      memcpy(arc_path, path, (size_t)(hash - path));
      arc_path[hash - path] = '\0';
      member = hash + 1;
      if (!(fp = filestream_open(arc_path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         goto done;
   }

   if ((size = filestream_get_size(fp)) <= 0 || (uint64_t)size != (uint64_t)(size_t)size)
      goto done;
   got = filestream_read(fp, head,
         (size < (int64_t)sizeof(head)) ? size : (int64_t)sizeof(head));
   if (got <= 0)
      goto done;

   kind = aleck64_archive_kind(head, (size_t)got);
   if (kind != A64_ARCHIVE_NONE)
   {
      ret = aleck64_load_archive_file(fp, (uint64_t)size, kind, member,
            lend, lend_size, out, out_size) > 0;
      goto done;
   }

   if ((size_t)size <= lend_size && got >= 4 && is_cartridge_rom(head))
      buf = lend;
   else if (!(buf = (uint8_t*)malloc((size_t)size)))
      goto done;
   memcpy(buf, head, (size_t)got);
   if (got < size && filestream_read(fp, buf + got, size - got) != size - got)
   {
      if (buf != lend)
         free(buf);
      goto done;
   }
   *out      = buf;
   *out_size = (size_t)size;
   ret       = true;

done:
   if (fp)
      filestream_close(fp);
   free(arc_path);
   return ret;
}

/* The core's folder goes by its new name, with the caches, settings and
 * texture packs that are in it. Where both are there each is left alone. */
static void rename_system_folder(void)
{
   char folder[PATH_MAX_LENGTH];
   char before[PATH_MAX_LENGTH];
   const char *dir = NULL;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) || !dir || !*dir)
      return;
   fill_pathname_join_special(folder, dir, PARALLEL_N64_SYSTEM_FOLDER, sizeof(folder));
   if (path_is_directory(folder))
      return;
   fill_pathname_join_special(before, dir, PARALLEL_N64_SYSTEM_FOLDER_BEFORE, sizeof(before));
   if (path_is_directory(before) && filestream_rename(before, folder) != 0 && log_cb)
      log_cb(RETRO_LOG_WARN, "Could not rename %s to %s\n", before, folder);
}

bool retro_load_game(const struct retro_game_info *game)
{
#ifdef HAVE_GLIDEN64
   bool tried_vulkan = false;
#endif
#ifdef HAVE_GLIDE64
   bool glide64_tried_vulkan = false;
#endif
#ifdef HAVE_RICE
   bool rice_tried_vulkan = false;
#endif
#ifdef HAVE_GLN64
   bool gln64_tried_vulkan = false;
#endif
   /* ParaLLEl was asked for and the video driver has no Vulkan: GLideN64
    * draws in its place */
   bool parallel_replaced = false;
   if (!game || cart_open || disk_open)
      return false;

   /* These describe the context negotiated for this content. The previous
    * context's destroy callback can still use them after retro_unload_game. */
   reset_render_selection();
   rename_system_folder();
   format_saved_memory();

   if (!transfer_pak_from_subsystem)
      find_transfer_pak_sidecars(game ? game->path : NULL);

#ifdef HAVE_GLIDEN64
   VRMode = VR_MODE_OFF;
#endif
   update_variables(true);
   init_audio_libretro();

#ifdef HAVE_THR_AL
   if (gfx_plugin != GFX_ANGRYLION)
#endif
   {
      if (gfx_plugin == GFX_PARALLEL)
      {
         vulkan_inited = retro_init_vulkan();
#if defined(HAVE_RDP_D3D12) && defined(HAVE_GLIDEN64) && defined(HAVE_VKR_D3D)
         /* A frontend whose driver is D3D12 and gives no Vulkan: ParaLLEl
          * on its device, parallel-RDP's Vulkan calls answered by D3D12.
          * PARALLEL_N64_NO_RDP_D3D12 leaves it to GLideN64 as before. */
         parallel_on_d3d12 = false;
         if (!vulkan_inited && !getenv("PARALLEL_N64_NO_RDP_D3D12")
               && frontend_video_context() == RETRO_HW_CONTEXT_D3D12 && retro_init_vkr_d3d12())
         {
            vkr_on_d3d12      = false;
            parallel_on_d3d12 = true;
            vulkan_inited     = true;
         }
#endif
#if defined(HAVE_RDP_METAL) && defined(HAVE_GLIDEN64)
         /* And one whose driver is Metal. PARALLEL_N64_NO_RDP_METAL leaves
          * it to GLideN64 as before. */
         parallel_on_metal = false;
         if (!vulkan_inited && !getenv("PARALLEL_N64_NO_RDP_METAL")
               && frontend_video_context() == RETRO_HW_CONTEXT_METAL && retro_init_vkr_metal())
         {
            parallel_on_metal = true;
            vulkan_inited     = true;
         }
#endif
#if defined(HAVE_PARALLEL)
         /* tells the frontend to ready its temporal upscaler for the
          * context; the interface comes after context_reset */
         if (vulkan_inited)
         {
            const struct retro_hw_render_upscaler_interface *upscaler = NULL;
            environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, &upscaler);
         }
#endif
      }
      else
      {
         vulkan_inited = false;
#ifdef HAVE_GLIDEN64
         if (gfx_plugin == GFX_GLIDEN64 && gliden64_wants_vulkan())
         {
            tried_vulkan = true;
            if (retro_init_gliden64_vulkan())
            {
               gliden64_on_vulkan = true;
               gliden64_vulkan_enable(1);
            }
         }
#ifdef HAVE_GLIDE64
         if (gfx_plugin == GFX_GLIDE64 && glide64_wants_vulkan())
         {
            glide64_tried_vulkan = true;
            if (retro_init_gliden64_vulkan())
            {
               glide64_on_vulkan = true;
               glitch64_vulkan = 1;
            }
         }
#endif
#ifdef HAVE_RICE
         if (gfx_plugin == GFX_RICE && plugin_wants_vulkan(CORE_NAME "-rice-API"))
         {
            rice_tried_vulkan = true;
            if (retro_init_gliden64_vulkan())
            {
               rice_on_vulkan = true;
               rice_vulkan = 1;
            }
         }
#endif
#ifdef HAVE_GLN64
         if (gfx_plugin == GFX_GLN64 && plugin_wants_vulkan(CORE_NAME "-gln64-API"))
         {
            gln64_tried_vulkan = true;
            if (retro_init_gliden64_vulkan())
            {
               gln64_on_vulkan = true;
               gln64_vulkan = 1;
            }
         }
#endif
#endif
      }

      if (!vulkan_inited && !gliden64_on_vulkan && !glide64_on_vulkan && !rice_on_vulkan && !gln64_on_vulkan)
      {
         if (retro_init_gl(/*core*/ (gfx_plugin == GFX_GLIDEN64)
                             || (gfx_plugin == GFX_PARALLEL)))
            gl_inited = true;
#ifdef HAVE_GLIDEN64
         else if (gfx_plugin == GFX_GLIDEN64 && !tried_vulkan && retro_init_gliden64_vulkan())
         {
            gliden64_on_vulkan = true;
            gliden64_vulkan_enable(1);
         }
#ifdef HAVE_VKR_D3D
         /* ParaLLEl, which is the default, on a frontend whose driver is
          * D3D9, D3D11 or D3D12: it has neither Vulkan nor OpenGL to give, and
          * GLideN64 draws on its device instead, as it does in ParaLLEl's
          * place on an OpenGL driver. (Vulkan was refused just above: this
          * asks for the D3D context alone.) */
         else if (gfx_plugin == GFX_PARALLEL
               && ((vkr_on_d3d11 = retro_init_vkr_d3d11()) || (vkr_on_d3d12 = retro_init_vkr_d3d12())
                  || (vkr_on_d3d9 = retro_init_vkr_d3d9())))
         {
            parallel_replaced  = true;
            gliden64_on_vulkan = true;
            gliden64_vulkan_enable(1);
         }
#endif
#ifdef HAVE_VKR_METAL
         /* and so on one whose driver is Metal */
         else if (gfx_plugin == GFX_PARALLEL && (vkr_on_metal = retro_init_vkr_metal()))
         {
            parallel_replaced  = true;
            gliden64_on_vulkan = true;
            gliden64_vulkan_enable(1);
         }
#endif
#ifdef HAVE_GLIDE64
         /* a frontend refusing OpenGL (its driver Vulkan): Glide64 on Vulkan */
         else if (gfx_plugin == GFX_GLIDE64 && !glide64_tried_vulkan && retro_init_gliden64_vulkan())
         {
            glide64_on_vulkan = true;
            glitch64_vulkan = 1;
         }
#endif
#ifdef HAVE_RICE
         /* a frontend refusing OpenGL (its driver Vulkan): Rice on Vulkan */
         else if (gfx_plugin == GFX_RICE && !rice_tried_vulkan && retro_init_gliden64_vulkan())
         {
            rice_on_vulkan = true;
            rice_vulkan = 1;
         }
#endif
#ifdef HAVE_GLN64
         /* a frontend refusing OpenGL (its driver Vulkan): glN64 on Vulkan */
         else if (gfx_plugin == GFX_GLN64 && !gln64_tried_vulkan && retro_init_gliden64_vulkan())
         {
            gln64_on_vulkan = true;
            gln64_vulkan = 1;
         }
#endif
#endif
#ifdef HAVE_VKR_ALONE
         /* A build for Metal alone (iOS, tvOS) on another driver: the software
          * renderer needs no context, and was all such a build had */
         else
         {
            if (log_cb)
               log_cb(RETRO_LOG_WARN, "parallel-n64: the video driver is not Metal: Angrylion in this renderer's place.\n");
            gfx_plugin = GFX_ANGRYLION;
         }
#else
         else
         {
            /* The frontend gave no context: running on would call into a
             * frontend callback nobody filled in. */
            struct retro_message msg;
            msg.msg    = "parallel-n64: the video driver gave this renderer no context (OpenGL, Vulkan, Metal, Direct3D 9, 11 or 12).";
            msg.frames = 360;
            environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
            if (log_cb)
               log_cb(RETRO_LOG_ERROR, "%s\n", msg.msg);
            return false;
         }
#endif
      }
   }

#ifdef HAVE_GLIDEN64
   /* tells the frontend to ready its temporal upscaler for the context;
    * the interface comes after context_reset */
   if (gliden64_on_vulkan)
   {
      const struct retro_hw_render_upscaler_interface *upscaler = NULL;
      environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, &upscaler);
   }
#endif

   if (gl_inited || parallel_replaced)
   {
      // we are not vulkan, defer to opengl - it is assumed it always exists, otherwise fail
      switch (gfx_plugin)
      {
         case GFX_PARALLEL:
            gfx_plugin = GFX_GLIDEN64;
            break;
         default:
            break;
      }

      switch (rsp_plugin)
      {
         case RSP_PARALLEL:
            rsp_plugin = RSP_HLE;
         default:
            break;
      }
   }

#ifdef HAVE_GLIDEN64
   /* The renderer is settled now: VR needs GLideN64 */
   vr_read_mode();
   if (VRMode != VR_MODE_OFF)
      screen_width = vr_eye_width * 2;
#endif

   g_aleck64_enabled = 0;
   {
      uint8_t* rom      = NULL;
      size_t   rom_size = 0;
      uint8_t* window;
      bool     owned    = true;

      if (!start_core())
         return false;
      window = (uint8_t*)mem_base_u32(g_mem_base, MM_CART_ROM);

      if (game->data)
      {
         int st = aleck64_load_archive((const uint8_t*)game->data, game->size,
               NULL, &rom, &rom_size);
         /* read from where the frontend has it, until this load returns */
         if (st == 0)
         {
            rom      = (uint8_t*)game->data;
            rom_size = game->size;
            owned    = false;
         }
      }
      else if (game->path)
      {
         load_content_path(game->path, window, CART_ROM_MAX_SIZE, &rom, &rom_size);
         owned = rom != window;
      }

      if (!rom || rom_size < 4 || rom_size > 0xFFFFFFFFu)
      {
         if (log_cb)
            log_cb(RETRO_LOG_ERROR, "Failed to load content: %s\n",
                  game->path ? game->path : "(in memory)");
         if (owned)
            free(rom);
         return false;
      }

      /* an archive member can be a 64DD disk as easily as a cartridge */
      if (is_cartridge_rom(rom))
      {
         cart_data  = rom;
         cart_owned = owned;
         cart_size  = (uint32_t)rom_size;
      }
      else
      {
         if (disk_data)
         {
            if (owned)
               free(rom);
            return false;
         }
         /* the drive keeps its image */
         if (!owned)
         {
            uint8_t* image = (uint8_t*)malloc(rom_size);
            if (!image)
               return false;
            memcpy(image, rom, rom_size);
            rom = image;
         }
         disk_data = rom;
         disk_size = (uint32_t)rom_size;
      }
   }


   /* A MAME set is recognised by its chip names while it is unpacked; a
    * single-file dump, zipped or not, only by its header. */
   if (aleck64_identify_rom(cart_data, cart_size))
   {
      /* ari64 knows the aleck64 SDRAM (tlb_page_host_map); the Hacktarux
       * dynarec does not, cap it at the cached interp */
      if (r4300_emumode > 1 && r4300_jit_backend != 0)
         r4300_emumode = 1;
   }

   mupencorestop      = false;
   g_rsp_force_halt   = 0;
   g_real_stop        = 0;
   /* Finish ROM load before doing anything funny,
    * so we can return failure if needed. */
   if (!emu_step_load_data())
      return false;

   /* The loaded game's patches, as options of its own */
   patch_manager_set_game(patch_manager_find(tohl(ROM_HEADER.CRC1),
            tohl(ROM_HEADER.CRC2)));
#ifdef HAVE_PARALLEL
   parallel_set_async_frame_fence(patch_manager_game()
         && (patch_manager_game()->pmg_flags & PATCH_MANAGER_GAME_RDP_FENCE));
#endif
   patch_manager_timing_dirty = false;
   patch_manager_rate_told    = 60;
   if (patch_manager_game())
   {
      patch_manager_set_options();
      patch_manager_check_variables();
   }

#if defined(HAVE_LIBNX) && defined(NEW_DYNAREC)
   if (r4300_emumode >= 2 && !new_dynarec_prepare())
   {
      log_cb(RETRO_LOG_WARN, "No memory for recompiled code: using the cached interpreter.\n");
      r4300_emumode = 1;
   }
#endif
   first_context_reset = true;

   return true;
}

bool retro_load_game_special(unsigned game_type, const struct retro_game_info *info, size_t num_info)
{
   if (!info || cart_open || disk_open)
      return false;

   if (game_type == SUBSYSTEM_TRANSFER_PAK)
   {
      bool ok;
      if (num_info < 3 || !info[1].path || !info[2].data)
         return false;
      set_transfer_pak_path(&retro_transferpak_ram_path, info[0].path);
      set_transfer_pak_path(&retro_transferpak_rom_path, info[1].path);
      transfer_pak_from_subsystem = true;
      ok = retro_load_game(&info[2]);
      transfer_pak_from_subsystem = false;
      if (!ok)
      {
         set_transfer_pak_path(&retro_transferpak_rom_path, NULL);
         set_transfer_pak_path(&retro_transferpak_ram_path, NULL);
      }
      return ok;
   }

   if (game_type == SUBSYSTEM_CART_DISK && num_info == 2)
   {
      size_t size = info[1].size;

      if (info[1].data)
      {
         if (size == 0 || size > UINT32_MAX || !(disk_data = malloc(size)))
            return false;
         memcpy(disk_data, info[1].data, size);
      }
      else if (!info[1].path || !load_content_path(info[1].path, NULL, 0, &disk_data, &size))
         return false;
      else if (size > UINT32_MAX)
      {
         free(disk_data);
         disk_data = NULL;
         return false;
      }
      disk_size = (uint32_t)size;

      if (retro_load_game(&info[0]))
         return true;
      free(disk_data);
      disk_data = NULL;
   }
 
   return false;
}

void retro_unload_game(void)
{
    if (!cart_open && !disk_open)
        return;

    /* Force the RSP plugin's run loop to bail: the EmuThreadStep() below
     * drives one more emulation step, and parallel-rsp's DoRspCycles spins
     * until SP_STATUS_HALT, which a half-finished task may never reach.
     * Cleared again in retro_load_game(). */
    g_rsp_force_halt = 1;
    mupencorestop = 1;
    first_time = 1;

    if (g_EmulatorRunning)
        EmuThreadStep();
    g_real_stop = 1;

    if (emu_initialized)
    {
        main_close_content();
        gfx.romClosed();
    }
    close_game_media();
    set_transfer_pak_path(&retro_transferpak_rom_path, NULL);
    set_transfer_pak_path(&retro_transferpak_ram_path, NULL);
#if defined(HAVE_LIBNX) && defined(NEW_DYNAREC)
    switch_jit_close();
#endif
    memset(&g_clock_libretro, 0, sizeof(g_clock_libretro));
    emu_initialized = false;
    context_setup_first_init = false;
    first_context_reset = false;
    frame_latched = false;

    if (patch_manager_game())
    {
       patch_manager_set_game(NULL);
#ifdef HAVE_PARALLEL
       parallel_set_async_frame_fence(false);
#endif
       patch_manager_free_options();
    }
    patch_manager_timing_dirty = false;

    /* The next game's timing is asked for before it powers these on */
    poweron_vi(&g_dev.vi);
    g_dev.vi.pace_rate = 60;
    g_dev.vi.pace_cpu  = 100;
    init_audio_libretro();

#ifdef HAVE_GLIDEN64
    /* The frontend clears the views map when content unloads */
    vr_views_sent     = false;
    vr_reference_set  = false;
    vr_presented_pose = 0;
    vr_pose_valid     = false;
    vr_aim_valid      = false;
#endif
}

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
static bool glsm_enter(void)
{
#ifndef HAVE_SHARED_CONTEXT
   if (gliden64_on_vulkan || glide64_on_vulkan || rice_on_vulkan || gln64_on_vulkan)
      return false;
   /* Glide64, glN64 and Rice draw on into the next frame after a swap,
    * before the VI ends the slice: they draw into a target of the core's
    * own, retro_return(true) keeps each frame they finish, and
    * emu_step_render puts it in the frontend's. GLideN64 draws into its own
    * framebuffers and blits the finished frame to the frontend itself,
    * but for the first field, for which there is none yet. */
   if (gfx_plugin == GFX_GLIDEN64 && !first_field_kept)
      glsm_draw_target(0, 0);
   else
      glsm_draw_target(screen_width, screen_height);
   return glsm_ctl(GLSM_CTL_STATE_BIND, NULL);
#else
   return false;
#endif
}
#endif

/* RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE flag bits.  The libretro.h
 * bundled in this tree defines the environment call number (47) but not
 * the enum of returned flag values, so define the two bits we consult. */
#ifndef RETRO_AV_ENABLE_VIDEO
#define RETRO_AV_ENABLE_VIDEO (1 << 0)
#endif
#ifndef RETRO_AV_ENABLE_AUDIO
#define RETRO_AV_ENABLE_AUDIO (1 << 1)
#endif

void retro_run (void)
{
   static bool updated = false;

   /* Per-frame run-ahead / rewind hidden-frame detection.  The frontend
    * toggles RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE around every
    * retro_run: when the video bit is clear, the frame this call produces
    * is discarded (a run-ahead future frame, or a rewind re-simulation).
    * Latch it before stepping the device so the VI scan-out and the
    * presentation path can both skip the work. */
   {
      int av_enable = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
      if (environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av_enable))
         frame_hidden = (av_enable & RETRO_AV_ENABLE_VIDEO) ? 0 : 1;
      else
         frame_hidden = 0;
      if (frame_hidden)
         frame_was_hidden = true;
#if defined(HAVE_PARALLEL)
      parallel_upscaler_hide(frame_hidden != 0);
#endif
#ifdef HAVE_GLIDEN64
      gliden64_upscaler_hide(frame_hidden != 0);
#endif
   }

   if (g_real_stop)
   {
      /* no game to ask for the input: the frontend's hotkeys still need it */
      if (poll_cb)
         poll_cb();
      goto stopped;
   }

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
   {
      static float last_aspect = 4.0 / 3.0;
      struct retro_variable var;

      update_variables(false);

      var.key = "parallel-n64-aspectratiohint";
      var.value = NULL;

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      {
         float aspect_val = 4.0 / 3.0;
         float aspectmode = 0;

         if (!strcmp(var.value, "widescreen"))
         {
            aspect_val = 16.0 / 9.0;
            aspectmode = 1;
         }
         else if (!strcmp(var.value, "normal"))
         {
            aspect_val = 4.0 / 3.0;
            aspectmode = 0;
         }

         if (aspect_val != last_aspect)
         {
            screen_aspectmodehint = aspectmode;

            switch (gfx_plugin)
            {
               case GFX_GLIDE64:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
                  ChangeSize();
#endif
                  break;
               case GFX_RICE:
#ifdef HAVE_RICE
                  /* Stub */
#endif
                  break;
               case GFX_GLN64:
#ifdef HAVE_GLN64
                  /* Stub */
#endif
                  break;
               case GFX_GLIDEN64:
#ifdef HAVE_GLIDEN64
                  /* Stub */
#endif
                  break;
               case GFX_PARALLEL:
#ifdef HAVE_PARALLEL
                  /* Stub */
#endif
                  break;
               case GFX_ANGRYLION:
                  /* Stub */
                  break;
            }

            last_aspect = aspect_val;
            reinit_screen = true;
         }
      }
   }

   FAKE_SDL_TICKS += 16;

   if (reinit_screen)
   {
      bool ret;
      struct retro_system_av_info info;
      /* SET_GEOMETRY cannot raise max_width/max_height, and a frame larger
       * than the declared maximum is outside the libretro contract: the
       * frontend sizes its frame buffers from the maximum, so an upscaled
       * angrylion frame (2560 wide at 4x against a declared 640x480) comes
       * out stretched and cut off. When the frame has outgrown what was
       * declared, renegotiate with SET_SYSTEM_AV_INFO instead. */
      bool outgrown = screen_width  > declared_max_width
                   || screen_height > declared_max_height;
      retro_get_system_av_info(&info);
      switch (screen_aspectmodehint)
      {
         case 0:
            info.geometry.aspect_ratio = 4.0 / 3.0;
            break;
         case 1:
            info.geometry.aspect_ratio = 16.0 / 9.0;
            break;
      }
#ifdef HAVE_GLIDEN64
      if (VRMode != VR_MODE_OFF)
         info.geometry.aspect_ratio *= 2.0f;
#endif
      if (outgrown)
         ret = environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      else
         ret = environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
      reinit_screen = false;
   }

   {
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
      bool glsm_bound = false;
#endif
      switch (gfx_plugin)
      {
         case GFX_GLIDE64:
         case GFX_GLN64:
         case GFX_GLIDEN64:
         case GFX_RICE:
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
            glsm_bound = glsm_enter();
#endif
#ifdef HAVE_GLIDEN64
            if (gliden64_on_vulkan)
               update_gliden64_upscaler_options(gliden64_upscaler_poll());
#endif
            break;
         case GFX_PARALLEL:
#if defined(HAVE_PARALLEL)
            parallel_begin_frame();
            update_upscaler_options();
#endif
            break;
         case GFX_ANGRYLION:
            break;
      }

#ifdef HAVE_GLIDEN64
      if (VRMode != VR_MODE_OFF && !frame_hidden)
         vr_begin_frame();
#endif

      if (first_time)
      {
         first_time = 0;
         emu_step_initialize();
         /* Additional check for vioverlay not set at start */
         update_variables(false);
         gfx_set_filtering();
      }
      
#ifdef HAVE_GLIDEN64
      vr_aim_update();
#endif

      patch_manager_sync();
      /* The vertical blank's rate of the patches turned on */
      if (patch_manager_timing_dirty)
      {
         struct retro_system_av_info info;
         retro_get_system_av_info(&info);
         if (environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info))
            patch_manager_timing_dirty = false;
      }

      EmuThreadStep();

#ifdef HAVE_THR_AL
      if (gfx_plugin == GFX_ANGRYLION)
         n64video_finish();
#endif

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
      /* Match this slice's bind even if it stopped emulation. */
      if (glsm_bound)
         glsm_ctl(GLSM_CTL_STATE_UNBIND, NULL);
#endif
   }

   if (!g_EmulatorRunning)
      goto stopped;

   emu_step_render();

   /* Hand over the audio the DAC clocked out during this frame, then
    * emit it as a single batch.  Asking the AI here rather than waiting
    * for the game to read AI_LEN is what makes the amount depend on how
    * far the machine ran instead of on the game's polling pattern. */
   ai_deliver_frame(&g_dev.ai);

   /* Exactly one audio batch per retro_run iteration. */
   flush_audio_libretro();
   libretro_renderer_end_turn();
   return;

stopped:
   /* a slice that stopped may still hold it */
   libretro_renderer_end_turn();
   frame_latched = false;
   if (!frame_hidden)
      video_cb(NULL, screen_width, screen_height, screen_pitch);
   flush_audio_libretro();
}

void retro_reset (void)
{
    /* A held frontend clock keeps its phase across reset. */
    clock_libretro_resync(&g_clock_libretro);

    /* Soft reset (console RESET button): raises the pre-NMI interrupt
     * immediately and the NMI half a second later, giving the game's
     * libultra reset handler its grace window to finish in-flight work
     * such as EEPROM writes before the reboot.  The previous hard reset
     * (power cycle) instead re-ran poweron_device() from inside
     * gen_interrupt(), tearing down live device state mid-transaction. */
    CoreDoCommand(M64CMD_RESET, 0, (void*)0);
#if defined(HAVE_PARALLEL)
    if (parallel_initialized)
        parallel_upscaler_reset();
#endif
#ifdef HAVE_GLIDEN64
    gliden64_upscaler_reset();
#endif
}

void *retro_get_memory_data(unsigned type)
{
   switch (type)
   {
   case RETRO_MEMORY_SYSTEM_RAM: return g_dev.rdram.dram;
   case RETRO_MEMORY_SAVE_RAM:   return &saved_memory;
   }

   return NULL;
}

size_t retro_get_memory_size(unsigned type)
{
   switch (type)
   {
   case RETRO_MEMORY_SYSTEM_RAM:
      return RDRAM_MAX_SIZE;

   case RETRO_MEMORY_SAVE_RAM:
      if (type != RETRO_MEMORY_SAVE_RAM)
            return 0;

      return sizeof(saved_memory);
   }

   return 0;
}

size_t retro_serialize_size (void)
{
    return savestates_m64p_buffer_size();
}

bool retro_serialize(void *data, size_t size)
{
    bool saved;
    if (!g_EmulatorRunning)
       return false;

    saved = savestates_save_m64p(data, size) != 0;
    if (saved)
    {
#if defined(HAVE_PARALLEL)
        if (parallel_initialized)
            parallel_upscaler_state_saved(data);
#endif
#ifdef HAVE_GLIDEN64
        gliden64_upscaler_state_saved(data);
#endif
    }
    libretro_renderer_end_turn();
    return saved;
}

#ifdef HAVE_GLIDEN64
extern void gliden64_state_loaded(void);

/* the console's clock, for GLideN64 */
uint32_t core_cp0_count(void)
{
    return r4300_cp0_regs(&g_dev.r4300.cp0)[CP0_COUNT_REG];
}
#endif

/* Whether a state is loaded to go on from where the game is, a frame or a
 * few back, as run-ahead does in every frame: the picture shown next goes on
 * from the one shown last, and what is drawn for a temporal upscaler has that
 * as its history. The frontend says so; from one that cannot, by its having
 * run a frame since the last that it did not show. */
static bool state_goes_on(void)
{
   int context        = RETRO_SAVESTATE_CONTEXT_NORMAL;
   const bool hidden  = frame_was_hidden;
   frame_was_hidden   = false;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context))
      return hidden;
   return context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
      || context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY
      || context == RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
}

bool retro_unserialize(const void * data, size_t size)
{
    if (!g_EmulatorRunning)
       return false;

    if (savestates_load_m64p(data, size))
    {
        const bool goes_on = state_goes_on();
#if defined(HAVE_PARALLEL)
        if (parallel_initialized && goes_on)
            parallel_upscaler_state_loaded(data);
        else if (parallel_initialized)
            parallel_upscaler_reset();
#endif
#ifdef HAVE_GLIDEN64
        if (goes_on)
            gliden64_upscaler_state_loaded(data);
        else
            gliden64_upscaler_reset();
        gliden64_state_loaded();
#endif
        libretro_renderer_end_turn();
        /* The rumble motor is a latched on/off state driven by the game
         * writing to PAK_IO_RUMBLE; it is transient PIF/controller state and
         * is not part of the savestate. Loading a state while the motor is
         * latched on leaves the frontend rumbling indefinitely, since the
         * matching "off" write from the game is never replayed. Force both
         * motors off on all ports after a load; if the game still wants
         * rumble, its next PAK_IO_RUMBLE write re-enables it within a frame. */
        if (rumble.set_rumble_state)
        {
            unsigned port;
            for (port = 0; port < 4; port++)
            {
                rumble.set_rumble_state(port, RETRO_RUMBLE_WEAK, 0);
                rumble.set_rumble_state(port, RETRO_RUMBLE_STRONG, 0);
            }
        }
        return true;
    }

    libretro_renderer_end_turn();
    return false;
}

/*Needed to be able to detach controllers
 * for Lylat Wars multiplayer
 *
 * Only sets if controller struct is
 * initialised as addon paks do.
 */
void retro_set_controller_port_device(unsigned in_port, unsigned device)
{
   if (in_port < 4)
   {
      switch(device)
      {
         case RETRO_DEVICE_NONE:
            if (controller[in_port].control){
               controller[in_port].control->Present = CONT_NONE;
               break;
            } else {
               pad_present[in_port] = CONT_NONE;
               break;
            }

         case RETRO_DEVICE_MOUSE:
            if (controller[in_port].control){
               controller[in_port].control->Present = CONT_MOUSE;
               break;
            } else {
               pad_present[in_port] = CONT_MOUSE;
               break;
            }

         case RETRO_DEVICE_ANALOG:
            if (controller[in_port].control){
               controller[in_port].control->Present = CONT_GCN;
               break;
            } else {
               pad_present[in_port] = CONT_GCN;
               break;
            }

         case RETRO_DEVICE_JOYPAD:
         default:
            if (controller[in_port].control){
               controller[in_port].control->Present = CONT_JOYPAD;
               break;
            } else {
               pad_present[in_port] = CONT_JOYPAD;
               break;
            }
      }
   }
}

/* Stubs */
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_cheat_reset(void)
{
	cheat_delete_all(&g_cheat_ctx);
}

void retro_cheat_set(unsigned index, bool enabled, const char* codeLine)
{
	char name[256];
	m64p_cheat_code mupenCode[256];
	int matchLength=0,partCount=0;
	uint32_t codeParts[256];
	int cursor;

	//Generate a name
	sprintf(name, "cheat_%u",index);

	//Break the code into Parts
	for (cursor=0;;cursor++)
   {
      if (ISHEXDEC)
         matchLength++;
      else
      {
         if (matchLength)
         {
            char *codePartS = (char*)calloc(matchLength, sizeof(*codePartS));

            strncpy(codePartS,codeLine+cursor-matchLength,matchLength);
            codePartS[matchLength]=0;
            codeParts[partCount++]=strtoul(codePartS,NULL,16);
            matchLength=0;

            free(codePartS);
         }
      }
      if (!codeLine[cursor])
         break;
   }

	//Assign the parts to mupenCode
	for (cursor=0;2*cursor+1<partCount;cursor++)
   {
      mupenCode[cursor].address=codeParts[2*cursor];
      mupenCode[cursor].value=codeParts[2*cursor+1];
   }

	//Assign to mupenCode
	cheat_add_new(&g_cheat_ctx, name,mupenCode,partCount/2);
	cheat_set_enabled(&g_cheat_ctx, name, enabled);
}


void vbo_disable(void);

int retro_stop_stepping(void)
{
    return stop_stepping;
}

/* retro_return(true): a renderer finished a frame.  It only latches the
 * frame for presentation at the end of the current slice; it neither
 * presents nor ends the slice, and a second latch in the same slice
 * simply replaces the first, so the frame shown is the last one done.
 *
 * retro_return(false): the VI interrupt - the one and only frame
 * boundary.  Ends the slice; emu_step_render() then presents the
 * latched frame, or the previous one again if nothing was latched. */
int retro_return(bool just_flipping)
{
   if (mupencorestop)
      return 0;

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
   /* Flush Glitch64's buffered vertices on every return - including
    * the VI frame break, which can land mid-draw: the VBO state must
    * not span GLSM unbind/bind across the slice boundary. */
   vbo_disable();
#endif

   if (just_flipping)
   {
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
      /* The renderer goes straight on to the next frame: the one it
       * finished is kept now, for emu_step_render to show. */
      if (gfx_plugin == GFX_GLIDE64 || gfx_plugin == GFX_GLN64 || gfx_plugin == GFX_RICE || first_field_kept)
         glsm_draw_target_present();
#endif
      /* Latch the frame for presentation after the glsm state is unbound.
       * video_cb must not run while glsm still has the core's GL state bound
       * (FBO, program, textures): the frontend composites the hardware frame
       * inside video_cb and needs its own restored state, exactly as upstream
       * presents these renderers only after GLSM_CTL_STATE_UNBIND. Presenting
       * from here -- inside the bind window, as OGL_SwapBuffers does -- left the
       * screen black and corrupted the frontend on the compatibility gl driver
       * (the glcore path tolerated the dirty state and so masked it). */
      frame_latched = true;
      return 0;
   }

   stop_stepping = true;
   /* Unload ends at this VI, but must let the CPU tear down its execution
    * state so the next content starts from its own boot PC. */
   frame_break = !g_rsp_force_halt;
   /* Break the device-execution loop for this frame. main_run() clears this
    * and re-enters run_device() on the next slice; EmuThreadStep distinguishes
    * a real stop (mupencorestop latched by CoreDoCommand STOP) from this
    * per-frame yield via stop_stepping. */
   mupencorestop = 1;
   /* mupencorestop aliases ari64's hot-state stop; also set the active backend's
    * stop via the accessor so the Hacktarux dynarec (which checks r4300->stop in
    * gen_interrupt) actually yields at the VI frame boundary. */
   *r4300_stop(&g_dev.r4300) = 1;

   return 0;
}
