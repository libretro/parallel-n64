#include <assert.h>
#include <string.h>
#include "Config.h"
#include "RSP.h"
#include "VI.h"
#include "gDP.h"
#include "mupenplus/GLideN64_mupenplus.h"
#include "N64.h"
#include "FrameBuffer.h"
#include "gli_framebuffer.h"
#include "DisplayWindow.h"
#include "Graphics/VulkanContext/vk_device.h"

extern u32 screen_width;
extern u32 screen_height;
/* libretro.c: hands the frame to the frontend */
int retro_return(bool just_flipping);

gli_window g_window;

static void _setBufferSize(void)
{
	g_window.adjustScreen = false;
	switch (config.frameBufferEmulation.aspect) {
	case aStretch:
		g_window.width = g_window.screenWidth;
		g_window.height = g_window.screenHeight;
		break;
	case a43:
		if (g_window.screenWidth * 3 / 4 > g_window.screenHeight) {
			g_window.height = g_window.screenHeight;
			g_window.width = g_window.screenHeight * 4 / 3;
		} else if (g_window.screenHeight * 4 / 3 > g_window.screenWidth) {
			g_window.width = g_window.screenWidth;
			g_window.height = g_window.screenWidth * 3 / 4;
		} else {
			g_window.width = g_window.screenWidth;
			g_window.height = g_window.screenHeight;
		}
		break;
	case a169:
		if (g_window.screenWidth * 9 / 16 > g_window.screenHeight) {
			g_window.height = g_window.screenHeight;
			g_window.width = g_window.screenHeight * 16 / 9;
		} else if (g_window.screenHeight * 16 / 9 > g_window.screenWidth) {
			g_window.width = g_window.screenWidth;
			g_window.height = g_window.screenWidth * 9 / 16;
		} else {
			g_window.width = g_window.screenWidth;
			g_window.height = g_window.screenHeight;
		}
		break;
	case aAdjust:
		g_window.width = g_window.screenWidth;
		g_window.height = g_window.screenHeight;
		if (g_window.screenWidth * 3 / 4 > g_window.screenHeight) {
			const f32 width43 = g_window.screenHeight * 4.0f / 3.0f;
			g_window.adjustScale = width43 / g_window.screenWidth;
			g_window.adjustScreen = true;
		}
		break;
	default:
		assert(false && "Unknown aspect ratio");
		g_window.width = g_window.screenWidth;
		g_window.height = g_window.screenHeight;
	}
}

/* A window a whole number of times the N64's size is drawn at exactly
 * that: the quotient of the floats, which a build with -ffast-math takes
 * as a product with the reciprocal, comes out a hair under it, and a
 * buffer of 320 pixels drawn at 1.9999999 is 639 wide, stretched over
 * the 640 of the window. */
static f32 _scaleOf(u32 _window, u32 _native)
{
	if (_window % _native == 0)
		return (f32)(_window / _native);
	return _window / (float)_native;
}

static void _updateScale(void)
{
	if (VI.width == 0 || VI.height == 0)
		return;
	g_window.scaleX = _scaleOf(g_window.width, VI.width);
	g_window.scaleY = _scaleOf(g_window.height, VI.height);
}

bool gli_window_start(void)
{
	/* Both eyes side by side: GLideN64 draws for one eye's half */
	g_window.screenWidth = config.stereo.mode == stereoBothEyes ? screen_width / 2 : screen_width;
	g_window.screenHeight = screen_height;
	_setBufferSize();

	if (!gli_window_gpu_start())
		return false;
	g_window.buffersSwapCount = 0;
	g_window.holdsFrame = false;
	return true;
}

void gli_window_stop(void)
{
	gli_window_gpu_stop();
}

void gli_window_swap_buffers(void)
{
	if (renderCallback)
		(*renderCallback)(1);
	if (!g_window.holdsFrame)
		retro_return(true);

	/* A display list starts with these. The RDP's own commands go on over an
	 * interrupt, with the modes they had: a picture can take several */
	if (!RSP.LLE && !RSP.fromRdpList) {
		if ((config.generalEmulation.hacks & hack_doNotResetOtherModeL) == 0)
			gDP.otherMode.l = 0;
		if ((config.generalEmulation.hacks & hack_doNotResetOtherModeH) == 0)
			gDP.otherMode.h = 0x0CFF;
	}
	++g_window.buffersSwapCount;
}

void gli_window_set_size(u32 _width, u32 _height)
{
	if (g_window.width != _width || g_window.height != _height) {
		g_window.resizeWidth = _width;
		g_window.resizeHeight = _height;
		g_window.resizeWindow = true;
	}
}

/* The same size again when what is drawn at it changed */
void gli_window_set_size_now(u32 _width, u32 _height)
{
	g_window.resizeWidth = _width;
	g_window.resizeHeight = _height;
	g_window.resizeWindow = true;
}

/* A word in 64 of the screen's memory where the VI reads it, for the last
 * few places it did: a change to one is the CPU drawing there */
#define HELD_SCREENS 4
static struct { u32 origin, sum; } s_heldScreens[HELD_SCREENS];
static u32 s_heldScreen;

static bool _cpuDraws(void)
{
	const u32 origin = *REG.VI_ORIGIN & 0xffffff;
	const u32 bytes = (*REG.VI_WIDTH * 240U) << (*REG.VI_STATUS & 3) >> 1;
	u32 sum = 2166136261U, i;
	for (i = origin & ~3U; i < origin + bytes && i + 4 <= RDRAMSize + 1; i += 256)
		sum = (sum ^ *(const u32 *)(RDRAM + i)) * 16777619U;
	for (i = 0; i < HELD_SCREENS; ++i)
		if (s_heldScreens[i].origin == origin)
			return s_heldScreens[i].sum != sum;
	s_heldScreens[s_heldScreen].origin = origin;
	s_heldScreens[s_heldScreen].sum = sum;
	s_heldScreen = (s_heldScreen + 1) % HELD_SCREENS;
	return false;
}

bool gli_window_holds_frame(bool _drawn)
{
	/* (a blank screen is shown as one) */
	if (g_window.holdsFrame && (_drawn || (*REG.VI_STATUS & 3) == 0 || _cpuDraws()))
		g_window.holdsFrame = false;
	return g_window.holdsFrame;
}

/* What the RDP drew is gone with the frame buffers and is nowhere else:
 * the console's memory has it only where the game had it copied there.
 * The frame shown stays where the frontend keeps one that is not the
 * window itself. */
static bool _holdFrame(void)
{
	const struct FrameBuffer *pShown;
	if (!gliden64_vulkan_enabled() || g_window.buffersSwapCount == 0 || VI.lastOrigin == (u32)-1)
		return false;
	if (g_window.holdsFrame || config.frameBufferEmulation.enable == 0)
		return true;
	pShown = gli_fb_find(VI.lastOrigin);
	return pShown != NULL && !gli_fb_of((struct FrameBuffer *)pShown)->m_cfb;
}

bool gli_window_resize(void)
{
	if (!g_window.resizeWindow)
		return false;
	g_window.holdsFrame = _holdFrame();
	memset(s_heldScreens, 0xff, sizeof(s_heldScreens));
	gli_drawer_destroy_data();
	g_window.width = g_window.screenWidth = g_window.resizeWidth;
	g_window.height = g_window.screenHeight = g_window.resizeHeight;
	gli_gl_reset_error();
	_updateScale();
	gli_drawer_init_data();
	g_window.resizeWindow = false;
	return true;
}

void gli_window_update_scale(void)
{
	_updateScale();
}

u32 gli_window_swap_count(void)
{
	return g_window.buffersSwapCount;
}

u32 gli_window_width(void)
{
	return g_window.width;
}

bool gli_window_is_adjust_screen(void)
{
	return g_window.adjustScreen;
}

f32 gli_window_adjust_scale(void)
{
	return g_window.adjustScale;
}
