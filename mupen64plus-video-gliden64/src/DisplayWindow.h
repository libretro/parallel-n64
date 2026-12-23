#ifndef DISPLAYWINDOW_H
#define DISPLAYWINDOW_H

#include <boolean.h>
#include "Types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The output window: its size, the image's size in it and the scales */
typedef struct gli_window
{
	bool resizeWindow;
	bool adjustScreen;
	/* made again mid-game: what it showed stays until there is more to show */
	bool holdsFrame;

	u32 buffersSwapCount;
	u32 width;
	u32 height;
	u32 heightOffset;
	u32 screenWidth;
	u32 screenHeight;
	u32 resizeWidth;
	u32 resizeHeight;
	f32 scaleX;
	f32 scaleY;
	f32 adjustScale;
} gli_window;

extern gli_window g_window;

void gli_window_swap_buffers(void);
void gli_window_set_size_now(u32 _width, u32 _height);
/* Whether the frame shown before the window was made again is kept: until
 * @_drawn, a buffer the RDP drew since is where the VI reads, or the CPU
 * draws the screen itself */
bool gli_window_holds_frame(bool _drawn);

/* DisplayWindowGpu.c; the drawer's in GraphicsDrawer.c */
bool gli_window_gpu_start(void);
void gli_window_gpu_stop(void);
void gli_drawer_init_data(void);
void gli_drawer_destroy_data(void);
bool gli_drawer_is_drawing(void);
/* whether the drawer draws triangles (not rects or lines) */
bool gli_drawer_is_triangle(void);
void gli_gl_reset_error(void);

#ifdef __cplusplus
}

#include "GraphicsDrawer.h"
#endif

#endif /* DISPLAYWINDOW_H */
