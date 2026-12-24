/* maxwell_run.h for deko3d/dk_software.c: a quad's four pixels side by
 * side, what they read given by its functions. */
static uint32_t sw_const(unsigned slot, uint32_t offset);
static float sw_attr(unsigned lane, unsigned address, unsigned mode);
static void sw_sample(unsigned mask, unsigned unit, float uv[4][2], unsigned mode, const float *lod, float rgba[4][4]);
static void sw_fetch(unsigned unit, int x, int y, int level, void *out);
static void sw_size(unsigned unit, int level, int32_t *out);
static float sw_image_load(unsigned image, int x, int y);
static void sw_image_store(unsigned lane, unsigned image, int x, int y, const float *rgba);

#define MXR_LANES 4
#define MXR_CONST(slot, offset) sw_const(slot, offset)
#define MXR_ATTR(lane, address, mode) sw_attr(lane, address, mode)
#define MXR_SAMPLE(mask, unit, uv, mode, lod, rgba) sw_sample(mask, unit, uv, mode, lod, rgba)
#define MXR_FETCH(unit, x, y, level, out) sw_fetch(unit, x, y, level, out)
#define MXR_SIZE(unit, level, out) sw_size(unit, level, out)
#define MXR_LOAD(image, x, y) sw_image_load(image, x, y)
#define MXR_STORE(lane, image, x, y, rgba) sw_image_store(lane, image, x, y, rgba)
#define MXR_SLOPE(value, along_y) 0.0f
#define MXR_SINE(x) ((float)sin(x))
#include "../maxwell_run.h"
