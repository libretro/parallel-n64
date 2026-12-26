#pragma once

/* The boundary between GLideN64's C++ and the C89 Vulkan backend: this file
 * maps its calls and its parameters to vk_renderer.h and holds no state of
 * its own beyond what GLideN64 expects back. */
#ifdef __cplusplus
extern "C"
#endif
bool gliden64_vulkan_present(void);
/* For a temporal upscaler: whether the frame about to be drawn from @_texture
 * is the one last handed over, pixel for pixel. The window is then left as it
 * is, gliden64_vulkan_present() hands nothing over and returns false, and the
 * frontend is told to show its last frame again: a game of 30 frames a second
 * has each upscaled once, not twice. @_texture 0 for a frame of nothing, @_drawn
 * where it is known to have been drawn on since. */
#ifdef __cplusplus
extern "C"
#endif
bool gliden64_vulkan_shown_again(unsigned _texture, const int * _dst, unsigned _look, bool _drawn);
/* The size of the image it presented */
#ifdef __cplusplus
extern "C"
#endif
void gliden64_vulkan_presented_size(unsigned * _width, unsigned * _height);
#ifdef __cplusplus
extern "C"
#endif
void gliden64_vulkan_shown(unsigned _address, unsigned _width, unsigned _size,
	unsigned _height, float _scale, const int * _src, const int * _dst, unsigned _texture);
