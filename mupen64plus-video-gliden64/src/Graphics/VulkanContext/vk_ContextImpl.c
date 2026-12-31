/* GLideN64's context on the C89 Vulkan renderer: the table gli_context.h
 * calls (gli_vk_context_ops), its parameters mapped to vk_renderer.h, and
 * the combiner and special programs as gli_cprog. C89. */
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_dirent.h>

#include <Config.h>
#include <gDP.h>
#include <gSP.h>
#include <N64.h>
#include <NoiseTexture.h>
#include <PaletteTexture.h>
#include <FrameBuffer.h>
#include <DisplayWindow.h>
#include <CombinerKey.h>
#include <CombinerKeyJournal.h>
#include <CombinerMux.h>
#include <PluginAPI.h>
#include <gli_combiner.h>
#include <gli_textures.h>
#include <gli_tex.h>
#include <gli_drawer.h>
#include <Graphics/gli_context.h>
#include <Graphics/gli_params.h>
#include <Graphics/CombinerValues.h>
#include <Graphics/CombinerStages.h>

#include "vk_ColorBufferReader.h"
#include "vk_renderer.h"
#include "vk_cache.h"
#include "vk_device.h"
#include "vk_upscaler.h"
#include "vk_ContextImpl.h"

static vkr_renderer *g_r;

/* GL's numbers, which GLideN64's parameters carry */
enum {
	GLV_R8 = 0x8229, GLV_R16F = 0x822D, GLV_R32F = 0x822E, GLV_R32UI = 0x8236, GLV_R16UI = 0x8234,
	GLV_RGBA8 = 0x8058, GLV_RGB8 = 0x8051, GLV_RGBA4 = 0x8056, GLV_RGB5_A1 = 0x8057,
	GLV_DEPTH = 0x81A6
};

/* the context's own state */
typedef struct vk_context
{
	u32 clampMode;
	s32 unpack;
	u32 optionsBits;
} vk_context;

enum { VK_CLAMP_CLIPPING, VK_CLAMP_NO_NEAR_PLANE, VK_CLAMP_NONE };

#define CTX(_p) ((vk_context *)(_p))
#define CCTX(_p) ((const vk_context *)(_p))

static int to_format(u32 _internal)
{
	switch (_internal) {
	case GLV_RGBA8: return VKR_FMT_RGBA8;
	case GLV_RGB8: return VKR_FMT_RGB8;
	case GLV_RGBA4: return VKR_FMT_RGBA4;
	case GLV_RGB5_A1: return VKR_FMT_RGB5A1;
	case GLV_R8: return VKR_FMT_R8;
	case GLV_R16F: return VKR_FMT_R16F;
	case GLV_R32F: return VKR_FMT_R32F;
	case GLV_R32UI: return VKR_FMT_R32UI;
	case GLV_R16UI: return VKR_FMT_R16UI;
	case GLV_DEPTH: return VKR_FMT_DEPTH;
	}
	return VKR_FMT_NONE;
}

static u32 format_bytes(int _fmt)
{
	switch (_fmt) {
	case VKR_FMT_RGBA4: case VKR_FMT_RGB5A1: case VKR_FMT_R16F: case VKR_FMT_R16UI: return 2;
	case VKR_FMT_R8: return 1;
	}
	return 4;
}

static int to_unit(u32 _unit)
{
	static const int units[8] = { VKR_BIND_TEX0, VKR_BIND_TEX1, VKR_BIND_NOISE, VKR_BIND_DEPTH,
		VKR_BIND_ZLUT, VKR_BIND_TLUT, VKR_BIND_MS0, VKR_BIND_MS1 };
	return _unit < 8 ? units[_unit] : VKR_BIND_COUNT;
}

static int to_blend(u32 _b)
{
	switch (_b) {
	case GLI_BLEND_ZERO: return VKR_BLEND_ZERO;
	case GLI_BLEND_ONE: return VKR_BLEND_ONE;
	case GLI_BLEND_SRC_ALPHA: return VKR_BLEND_SRC_ALPHA;
	case GLI_BLEND_DST_ALPHA: return VKR_BLEND_DST_ALPHA;
	case GLI_BLEND_ONE_MINUS_SRC_ALPHA: return VKR_BLEND_INV_SRC_ALPHA;
	case GLI_BLEND_CONSTANT_ALPHA: return VKR_BLEND_CONST_ALPHA;
	case GLI_BLEND_ONE_MINUS_CONSTANT_ALPHA: return VKR_BLEND_INV_CONST_ALPHA;
	case GLI_BLEND_SRC1_COLOR: return VKR_BLEND_SRC1_COLOR;
	case GLI_BLEND_ONE_MINUS_SRC1_COLOR: return VKR_BLEND_INV_SRC1_COLOR;
	case GLI_BLEND_SRC1_ALPHA: return VKR_BLEND_SRC1_ALPHA;
	case GLI_BLEND_ONE_MINUS_SRC1_ALPHA: return VKR_BLEND_INV_SRC1_ALPHA;
	}
	return VKR_BLEND_ONE;
}

static int to_wrap(u32 _w)
{
	if (_w == GLI_TP_WRAP_REPEAT) return VKR_WRAP_REPEAT;
	if (_w == GLI_TP_WRAP_MIRRORED_REPEAT) return VKR_WRAP_MIRROR;
	return VKR_WRAP_CLAMP;
}

static int to_topology(u32 _m)
{
	if (_m == GLI_DM_TRIANGLE_STRIP) return VKR_TOPO_STRIP;
	if (_m == GLI_DM_LINES) return VKR_TOPO_LINES;
	return VKR_TOPO_TRIANGLES;
}

/*---------------Combiner-------------*/

typedef struct vk_cprog
{
	gli_cprog base;   /* first: the program is its C face */
	vkr_program *p;
	u32 inputs;       /* CombinerStages.h's bits */
	unsigned groups;
	CombinerValues values;
} vk_cprog;

#define CPROG(_p) ((vk_cprog *)(_p))
#define CCPROG(_p) ((const vk_cprog *)(_p))

/* as many as the renderer has programs: a miss allocates nothing; past
 * them (no game comes near) from the heap */
#define VK_CPROG_POOL 4096
typedef union vk_cprog_cell
{
	union vk_cprog_cell *next;
	vk_cprog program;
} vk_cprog_cell;
static vk_cprog_cell s_cprogs[VK_CPROG_POOL];
static vk_cprog_cell *s_cprogFree;
static u32 s_cprogUsed;

static vk_cprog *cprog_take(void)
{
	vk_cprog_cell *c = s_cprogFree;
	if (c != NULL) {
		s_cprogFree = c->next;
		return &c->program;
	}
	if (s_cprogUsed < VK_CPROG_POOL)
		return &s_cprogs[s_cprogUsed++].program;
	return (vk_cprog *)malloc(sizeof(vk_cprog));
}

static void cprog_give(vk_cprog *_p)
{
	vk_cprog_cell *c = (vk_cprog_cell *)_p;
	if (c >= s_cprogs && c < s_cprogs + VK_CPROG_POOL) {
		c->next = s_cprogFree;
		s_cprogFree = c;
	} else
		free(_p);
}

/* The cache file every game shares (vk_cache.h): open from the
 * renderer's start until its keys are read, then appended to by the key
 * journal; written at the end where the pipeline cache changed or a key
 * missed the journal. The N64's combiners are fixed function: a key is
 * the same whatever the game. */
static struct {
	char path[PLUGIN_PATH_SIZE + 64];
	vk_cache file;
	int dirty;
	combiner_journal_t *journal;
	/* the keys at the end, as records */
	unsigned char *records;
	size_t recordsSize;
	int haveRecords;
	/* where the file is not there: the files of before's keys, each once,
	 * and the largest pipeline cache of theirs; they go once it is
	 * written */
	unsigned char *before;
	size_t beforeSize, beforeRoom;
	void *beforePipelines;
	size_t beforePipelinesSize;
	int migrating;
	/* shape records: the file's, every game's, then this session's,
	 * room for SESSION_SHAPES of them made at load */
	unsigned char *shapes;
	size_t shapesSize, shapesRoom, fileShapesSize;
	/* the game's CRC its shape records carry, and that mixed with its
	 * frame buffer settings: a larger shape's records carry that */
	u32 game, frameBuffers;
} s_cache;

static void cprog_activate(void *_p)
{
	vkr_use(g_r, CPROG(_p)->p);
}

static void cprog_update(void *_p, bool _force)
{
	vk_cprog *c = CPROG(_p);
	/* forced as it is built (Combiner.c's program_keep): made current,
	 * it is updated before its first draw, so nothing is sent now */
	if (_force)
		return;
	vkr_use(g_r, c->p);
	updateCombinerValues(&c->values, c->groups);
	vkr_values(g_r, c->p, &c->values);
}

static bool cprog_uses_lod(const void *_p) { return gli_inputs_lod(CCPROG(_p)->inputs); }

static void cprog_free(void *_p)
{
	vkr_program_delete(g_r, CPROG(_p)->p);
	cprog_give(CPROG(_p));
}

static bool cprog_uses_texture(const void *_p) { return gli_inputs_texture(CCPROG(_p)->inputs); }
static bool cprog_uses_tile(const void *_p, u32 _t) { return gli_inputs_tile(CCPROG(_p)->inputs, _t); }
static bool cprog_uses_shade(const void *_p) { return gli_inputs_shade(CCPROG(_p)->inputs); }
static bool cprog_uses_hw_lighting(const void *_p) { return gli_inputs_hw_lighting(CCPROG(_p)->inputs); }

static const gli_cprog_ops cprog_ops = {
	cprog_activate, cprog_update, cprog_uses_lod, cprog_free,
	cprog_uses_texture, cprog_uses_tile, cprog_uses_shade, cprog_uses_hw_lighting, NULL, NULL
};

static gli_cprog *build_combiner(void *_impl, struct Combiner *_color, struct Combiner *_alpha, u64 _key)
{
	gDPCombine combine;
	const u32 cycle = gli_combiner_key_cycle_type(_key);
	const bool isRect = gli_combiner_key_is_rect(_key);
	const u32 bilerp = gli_combiner_key_bilerp(_key);
	vkr_combiner_desc desc;
	CombinerNeeds needs;
	vkr_program *p;
	vk_cprog *c;
	u32 inputs;
	bool hwLight;
	int flags = 0;
	int i;
	(void)_impl;

	combine.mux = _key;
	memset(&desc, 0, sizeof(desc));

	if (cycle != G_CYC_2CYCLE) {
		gli_stage_correct_first(&_alpha->stage[0]);
		gli_stage_correct_first(&_color->stage[0]);
	}
	inputs = gli_inputs_add_stage(gli_inputs_add_stage(0, &_alpha->stage[0]), &_color->stage[0]);

	if (gli_combined_alpha_c(cycle, &combine)) flags |= VKR_CF_ALPHA_C;
	else if (gli_combined_alpha_abd(cycle, &combine)) flags |= VKR_CF_ALPHA_ABD;
	if (gli_combined_color_c(cycle, &combine)) flags |= VKR_CF_COLOR_C;
	else if (gli_combined_color_abd(cycle, &combine)) flags |= VKR_CF_COLOR_ABD;

	gli_stage_encode(&_alpha->stage[0], &desc.ops[0]);
	gli_stage_encode(&_color->stage[0], &desc.ops[4]);
	for (i = 8; i < 16; ++i)
		desc.ops[i] = -1;

	if (cycle == G_CYC_2CYCLE && _alpha->numStages == 2) {
		gli_stage_correct_second(&_alpha->stage[1]);
		gli_stage_correct_second(&_color->stage[1]);
		inputs = gli_inputs_add_stage(gli_inputs_add_stage(inputs, &_alpha->stage[1]), &_color->stage[1]);
		gli_stage_encode(&_alpha->stage[1], &desc.ops[8]);
		gli_stage_encode(&_color->stage[1], &desc.ops[12]);
		flags |= VKR_CF_TWO_STAGES;
	}

	hwLight = !isRect && gli_isHWLightingAllowed() && gli_inputs_shade_color(inputs);
	if (hwLight)
		inputs |= 1u << G_GCI_HW_LIGHT;

	if (gli_inputs_texture(inputs)) flags |= VKR_CF_TEXTURED;
	if (gli_inputs_tile(inputs, 0)) flags |= VKR_CF_TILE0;
	if (gli_inputs_tile(inputs, 1)) flags |= VKR_CF_TILE1;
	if (gli_inputs_lod(inputs)) flags |= VKR_CF_LOD;
	if (hwLight) flags |= VKR_CF_HWLIGHT;
	if (bilerp & 2) flags |= VKR_CF_BILERP0;
	if (bilerp & 1) flags |= VKR_CF_BILERP1;
	desc.flags = flags | ((int)cycle << VKR_CF_CYCLE_SHIFT);

	memset(&needs, 0, sizeof(needs));
	needs.usesTexture = gli_inputs_texture(inputs);
	needs.usesLOD = gli_inputs_lod(inputs);
	needs.usesNoise = gli_inputs_noise(inputs);
	needs.usesTile0 = gli_inputs_tile(inputs, 0);
	needs.usesTile1 = gli_inputs_tile(inputs, 1);
	needs.usesHwLighting = gli_inputs_hw_lighting(inputs);
	needs.depthScale = 1;
	needs.cycleType = (int)cycle;
	needs.isRect = isRect;

	p = vkr_combiner_new(g_r, &desc, isRect ? 1 : 0);
	if (p == NULL)
		return NULL;
	c = cprog_take();
	if (c == NULL) {
		vkr_program_delete(g_r, p);
		return NULL;
	}
	memset(c, 0, sizeof(*c));
	c->base.ops = &cprog_ops;
	c->base.key = _key;
	c->p = p;
	c->inputs = inputs;
	c->groups = combinerValueGroups(&needs);
	return &c->base;
}

/*---------------Special shaders-------------*/

enum { VK_SPECIAL_PLAIN, VK_SPECIAL_SHADOW_MAP, VK_SPECIAL_FXAA, VK_SPECIAL_TEXRECT_DRAW };

typedef struct vk_special
{
	gli_cprog base;   /* first: the program is its C face */
	vkr_program *p;
	int kind;
	u16 width, height; /* FXAA: the shown buffer's, kept when it is gone */
	int alpha;         /* the texrect drawer's alpha test */
} vk_special;

#define SPECIAL(_p) ((vk_special *)(_p))

static void special_activate(void *_p)
{
	vk_special *s = SPECIAL(_p);
	vkr_use(g_r, s->p);
	switch (s->kind) {
	case VK_SPECIAL_SHADOW_MAP:
		gDP.changed |= CHANGED_COMBINE;
		vkr_blend(g_r, VKR_BLEND_SRC_ALPHA, VKR_BLEND_INV_SRC_ALPHA, VKR_BLEND_SRC_ALPHA, VKR_BLEND_INV_SRC_ALPHA);
		vkr_special_params(g_r, s->p, gDP.fogColor.r, gDP.fogColor.g, gDP.fogColor.b, gDP.fogColor.a);
		gli_palette_update();
		break;
	case VK_SPECIAL_FXAA:
		{
			const FrameBuffer *pBuffer;
			gDP.changed |= CHANGED_COMBINE;
			pBuffer = gli_fb_find(*REG.VI_ORIGIN);
			if (pBuffer != NULL && pBuffer->fb.m_pTexture != NULL) {
				s->width = pBuffer->fb.m_pTexture->realWidth;
				s->height = pBuffer->fb.m_pTexture->realHeight;
			}
			vkr_special_params(g_r, s->p, (f32)s->width, (f32)s->height, 0.f, 0.f);
		}
		break;
	case VK_SPECIAL_TEXRECT_DRAW:
		{
			const f32 depth = gli_rect_depth_buffer();
			vkr_special_params(g_r, s->p, (f32)s->alpha, depth, 0.f, 0.f);
			gDP.changed |= CHANGED_COMBINE;
		}
		break;
	default:
		gDP.changed |= CHANGED_COMBINE;
		break;
	}
}

static void special_update(void *_p, bool _force) { (void)_p; (void)_force; }
static bool special_uses_lod(const void *_p) { (void)_p; return 0; }

static void special_free(void *_p)
{
	vkr_program_delete(g_r, SPECIAL(_p)->p);
	free(_p);
}

static bool special_uses_texture(const void *_p) { (void)_p; return 1; }
static bool special_uses_tile(const void *_p, u32 _t) { (void)_p; return _t == 0; }
static bool special_uses_shade(const void *_p) { (void)_p; return 0; }
static bool special_uses_hw_lighting(const void *_p) { (void)_p; return 0; }
static void special_texture_size(void *_p, u32 _w, u32 _h) { (void)_p; (void)_w; (void)_h; }

static void special_alpha_test(void *_p, int _enable)
{
	SPECIAL(_p)->alpha = _enable;
	gDP.changed |= CHANGED_COMBINE;
}

static const gli_cprog_ops special_ops = {
	special_activate, special_update, special_uses_lod, special_free,
	special_uses_texture, special_uses_tile, special_uses_shade, special_uses_hw_lighting, NULL, NULL
};

static const gli_cprog_ops texrect_draw_ops = {
	special_activate, special_update, special_uses_lod, special_free,
	special_uses_texture, special_uses_tile, special_uses_shade, special_uses_hw_lighting,
	special_texture_size, special_alpha_test
};

/* made at load, with the context */
static gli_cprog *special_new(int _kind, int _vs, int _fs)
{
	vk_special *s = (vk_special *)calloc(1, sizeof(*s));
	if (s == NULL)
		return NULL;
	s->base.ops = _kind == VK_SPECIAL_TEXRECT_DRAW ? &texrect_draw_ops : &special_ops;
	s->p = vkr_special_new(g_r, _vs, _fs);
	s->kind = _kind;
	return &s->base;
}

static gli_cprog *depth_fog_shader(void *_impl)
{
	(void)_impl;
	return special_new(VK_SPECIAL_SHADOW_MAP, VKR_VS_SPECIAL, VKR_FS_SHADOW_MAP);
}

static gli_cprog *texrect_draw_shader(void *_impl)
{
	(void)_impl;
	return special_new(VK_SPECIAL_TEXRECT_DRAW, VKR_VS_SPECIAL, VKR_FS_TEXRECT_DRAW);
}

static gli_cprog *texrect_clear_shader(void *_impl)
{
	(void)_impl;
	return special_new(VK_SPECIAL_PLAIN, VKR_VS_SPECIAL, VKR_FS_TEXRECT_CLEAR);
}

static gli_cprog *texrect_copy_shader(void *_impl)
{
	(void)_impl;
	return special_new(VK_SPECIAL_PLAIN, VKR_VS_SPECIAL, VKR_FS_TEXRECT_COPY);
}

static gli_cprog *gamma_correction_shader(void *_impl)
{
	gli_cprog *s;
	(void)_impl;
	s = special_new(VK_SPECIAL_PLAIN, VKR_VS_SPECIAL, VKR_FS_GAMMA);
	if (s != NULL) {
		const f32 level = (config.gammaCorrection.force != 0) ? config.gammaCorrection.level : 2.0f;
		vkr_special_params(g_r, SPECIAL(s)->p, level, 0.f, 0.f, 0.f);
	}
	return s;
}

static gli_cprog *fxaa_shader(void *_impl)
{
	(void)_impl;
	return special_new(VK_SPECIAL_FXAA, VKR_VS_FXAA, VKR_FS_FXAA);
}

/*---------------Context-------------*/

static void window_size(void)
{
	vkr_set_window(g_r, g_window.screenWidth, g_window.screenHeight);
}

/* The textures' share made at load where no texture pack is on: a game's
 * own textures are small; a pack's may take the cache's whole budget */
#define TEXTURES_RESERVED ((u64)128 * 1024 * 1024)
/* colour and depth buffers of the screen's size alive at once: the main
 * one, an aux one and copies */
#define BUFFERS_RESERVED 4

/* The texture cache's images of the shapes games load most, made at load:
 * a texture of one takes it rather than an image made mid-game. Each of
 * the formats the cache decodes into; a few kilobytes apiece. */
static void stock_textures(void)
{
	static const u16 shapes[][3] = {
		{ 32, 32, 64 }, { 16, 16, 16 }, { 32, 64, 16 }, { 64, 32, 16 }, { 64, 64, 16 },
		{ 16, 32, 8 }, { 32, 16, 8 }, { 64, 16, 8 }, { 16, 64, 8 }, { 8, 8, 8 }
	};
	static const int formats[] = { VKR_FMT_RGBA8, VKR_FMT_RGB5A1, VKR_FMT_RGBA4 };
	u32 f, k;
	for (f = 0; f < sizeof(formats) / sizeof(formats[0]); ++f)
		for (k = 0; k < sizeof(shapes) / sizeof(shapes[0]); ++k)
			vkr_texture_stock(g_r, formats[f], 1, shapes[k][0], shapes[k][1], shapes[k][2]);
}

/* the shape records a session can add */
#define SESSION_SHAPES 4096
/* the device memory the images stocked for a game's shape records may
 * take, of the budget; where the budget is unknown, this much */
#define SHAPE_BUDGET_SHARE 4
#define SHAPE_BYTES_UNKNOWN ((u64)256 * 1024 * 1024)

/* the game's CRC mixed with what its frame buffers' sizes and samples
 * depend on */
static u32 frame_buffers_of(u32 _game)
{
	u32 v = (u32)g_window.screenWidth * 0x9E3779B1u;
	v ^= (u32)g_window.screenHeight * 0x85EBCA77u;
	v ^= (config.frameBufferEmulation.nativeResFactor + 1u) * 0xC2B2AE3Du;
	v ^= (config.video.multisampling + 1u) * 0x27D4EB2Fu;
	return _game ^ v ^ (v >> 15);
}

/* What a shape's records carry for the game: a small single-sampled
 * colour shape's the game's CRC, as the texture cache's are the same at
 * any size of the screen; another's that mixed with the frame buffer
 * settings, as frame buffers' are not */
static u32 shape_game(unsigned _bits, unsigned _w, unsigned _h)
{
	const int small = VK_CACHE_SHAPE_FORMAT(_bits) != VKR_FMT_DEPTH
		&& !(_bits & VK_CACHE_SHAPE_MULTISAMPLED) && _w * _h <= 64u * 64u;
	return small ? s_cache.game : s_cache.frameBuffers;
}

/* the bytes a texel of a format takes, about */
static u32 texel_bytes(unsigned _fmt)
{
	switch (_fmt) {
	case VKR_FMT_R8: case VKR_FMT_L8: case VKR_FMT_I8:
		return 1;
	case VKR_FMT_RGBA4: case VKR_FMT_RGB5A1: case VKR_FMT_R16F: case VKR_FMT_R16UI: case VKR_FMT_LA8:
	case VKR_FMT_RGB565: case VKR_FMT_ARGB1555: case VKR_FMT_ARGB4444:
		return 2;
	default:
		return 4;
	}
}

/* a shape of the game's and how many records it has */
typedef struct
{
	u64 key;
	u32 count;
	unsigned char bits, used;
} shape_count;

/* The images of the shapes the game made mid-game before (shape records,
 * vk_cache.h), made at load: as many of each as it made, in the order
 * first met, while the share of the device memory they may take holds.
 * Counted in a table made for it now and let go. */
static void stock_game_shapes(void)
{
	size_t a, size = 1, k;
	const size_t n = s_cache.shapesSize / COMBINER_JOURNAL_RECORD_SIZE;
	const unsigned char *rec = s_cache.shapes;
	const u64 budget = vkr_get_caps(g_r)->memory_budget;
	u64 room = budget != 0 ? budget / SHAPE_BUDGET_SHARE : SHAPE_BYTES_UNKNOWN;
	shape_count *table;
	u32 *order;
	size_t shapes = 0;
	s_cache.frameBuffers = frame_buffers_of(s_cache.game);
	if (n == 0)
		return;
	while (size < 2 * n)
		size <<= 1;
	table = (shape_count *)calloc(size, sizeof(*table));
	order = (u32 *)malloc(n * sizeof(*order));
	if (table == NULL || order == NULL) {
		free(table);
		free(order);
		return;
	}
	for (a = 0; a < n; ++a) {
		u64 key;
		const unsigned bits = rec[a * COMBINER_JOURNAL_RECORD_SIZE + 1];
		memcpy(&key, rec + a * COMBINER_JOURNAL_RECORD_SIZE + 2, sizeof(key));
		if (VK_CACHE_SHAPE_FORMAT(bits) == VKR_FMT_NONE || VK_CACHE_SHAPE_FORMAT(bits) >= VKR_FMT_COUNT
				|| (u32)(key >> 32) != shape_game(bits, (u32)(key >> 16) & 0xFFFFu, (u32)key & 0xFFFFu))
			continue;
		k = (size_t)((key ^ (key >> 29) ^ ((u64)bits << 41)) * ((((u64)0x9E3779B9u) << 32) | 0x7F4A7C15u) >> 40) & (size - 1);
		while (table[k].used && (table[k].key != key || table[k].bits != bits))
			k = (k + 1) & (size - 1);
		if (!table[k].used) {
			table[k].used = 1;
			table[k].key = key;
			table[k].bits = (unsigned char)bits;
			order[shapes++] = (u32)k;
		}
		table[k].count++;
	}
	for (a = 0; a < shapes; ++a) {
		const shape_count *c = &table[order[a]];
		const unsigned fmt = VK_CACHE_SHAPE_FORMAT(c->bits);
		const u32 w = (u32)(c->key >> 16) & 0xFFFFu, h = (u32)c->key & 0xFFFFu;
		const u64 one = (u64)w * h * texel_bytes(fmt)
			* (c->bits & VK_CACHE_SHAPE_MULTISAMPLED && config.video.multisampling > 1 ? config.video.multisampling : 1);
		u32 count = c->count;
		if (one == 0)
			continue;
		if ((u64)count * one > room)
			count = (u32)(room / one);
		room -= (u64)count * one;
		/* multisampled: as many samples as configured */
		if (count != 0)
			vkr_texture_stock(g_r, (int)fmt, c->bits & VK_CACHE_SHAPE_MULTISAMPLED ? 2 : 1, w, h, count);
	}
	free(order);
	free(table);
}

/* An image of a shape made mid-game: a shape record, appended by the
 * journal where it is open, else written at the end */
static void shape_made(void *_ctx, int _fmt, unsigned _samples, unsigned _w, unsigned _h)
{
	const unsigned bits = VK_CACHE_SHAPE_FORMAT((unsigned)_fmt) | (_samples > 1 ? VK_CACHE_SHAPE_MULTISAMPLED : 0u);
	const u64 key = VK_CACHE_SHAPE(shape_game(bits, _w, _h), _w, _h);
	unsigned char *r;
	(void)_ctx;
	if (s_cache.shapesSize + COMBINER_JOURNAL_RECORD_SIZE > s_cache.shapesRoom)
		return;
	r = s_cache.shapes + s_cache.shapesSize;
	r[0] = VK_CACHE_RECORD_SHAPE;
	r[1] = (unsigned char)bits;
	memcpy(r + 2, &key, sizeof(key));
	s_cache.shapesSize += COMBINER_JOURNAL_RECORD_SIZE;
	if (!combiner_journal_push_record(s_cache.journal, VK_CACHE_RECORD_SHAPE, key, bits))
		s_cache.dirty = 1;
}

/* The main frame buffer's colour and depth images, of the screen's size, made
 * at load: the frame buffer the game first draws to takes them rather than
 * images made mid-game; with multisampling, the single-sampled ones it is
 * resolved and its depth copied into too. From the buffers' memory reserved.
 * The framebuffers it draws with are built for them now too. */
static void stock_frame_buffer(void)
{
	const u32 samples = config.video.multisampling > 1 ? config.video.multisampling : 1;
	vkr_texture_stock(g_r, VKR_FMT_RGBA8, samples, g_window.screenWidth, g_window.screenHeight, 1);
	vkr_texture_stock(g_r, VKR_FMT_DEPTH, samples, g_window.screenWidth, g_window.screenHeight, 1);
	if (samples > 1)
	{
		vkr_texture_stock(g_r, VKR_FMT_RGBA8, 1, g_window.screenWidth, g_window.screenHeight, 1);
		vkr_texture_stock(g_r, VKR_FMT_DEPTH, 1, g_window.screenWidth, g_window.screenHeight, 1);
	}
	vkr_framebuffer_stock(g_r, g_window.screenWidth, g_window.screenHeight);
}

/* the device memory the game will hold, made now rather than mid-game */
static void reserve_memory(void)
{
	const u64 budget = vkr_get_caps(g_r)->memory_budget;
	const u64 pixels = (u64)g_window.screenWidth * g_window.screenHeight;
	const u64 samples = config.video.multisampling > 1 ? config.video.multisampling : 1;
	/* four bytes a sample, and one resolved with multisampling */
	const u64 buffers = pixels * 4 * (samples + (samples > 1 ? 1 : 0)) * BUFFERS_RESERVED;
	u64 textures = budget / 2;
	if (config.textureFilter.txHiresEnable == 0 && textures > TEXTURES_RESERVED)
		textures = TEXTURES_RESERVED;
	vkr_reserve(g_r, textures, buffers, buffers);
	stock_textures();
	stock_game_shapes();
	stock_frame_buffer();
}

/* before: every game's keys in a journal, its pipeline cache beside it;
 * then a file a game, GLideN64.<name>.Vulkan.cache */
#define OLD_JOURNAL "/GLideN64.vulkan.keys.journal"
#define OLD_JOURNAL_VERSION 1u
#define CACHE_NAME "GLideN64.Vulkan.cache"
#define GAME_PREFIX "GLideN64."
#define GAME_SUFFIX ".Vulkan.cache"

/* the shaders folder, made, or the cache folder where it cannot be */
static void cache_folder(char *_path, size_t _size)
{
	size_t len;
	gli_api_user_cache_path(_path, _size);
	len = strlen(_path);
	strlcat(_path, "/shaders", _size);
	if (!path_mkdir(_path))
		_path[len] = '\0';
}

/* a game's file of before */
static int game_file(const char *_name)
{
	const size_t n = strlen(_name), p = sizeof(GAME_PREFIX) - 1, x = sizeof(GAME_SUFFIX) - 1;
	return n > p + x && strncmp(_name, GAME_PREFIX, p) == 0 && strcmp(_name + n - x, GAME_SUFFIX) == 0;
}

static void before_key(void *_ctx, uint64_t _key, unsigned _hwl)
{
	unsigned char *r;
	(void)_ctx;
	if (s_cache.beforeSize + COMBINER_JOURNAL_RECORD_SIZE > s_cache.beforeRoom) {
		const size_t room = s_cache.beforeRoom * 2 + 64 * COMBINER_JOURNAL_RECORD_SIZE;
		unsigned char *more = (unsigned char *)realloc(s_cache.before, room);
		if (more == NULL)
			return;
		s_cache.before = more;
		s_cache.beforeRoom = room;
	}
	r = s_cache.before + s_cache.beforeSize;
	r[0] = COMBINER_JOURNAL_RECORD_KEY;
	r[1] = (unsigned char)_hwl;
	memcpy(r + 2, &_key, sizeof(_key));
	s_cache.beforeSize += COMBINER_JOURNAL_RECORD_SIZE;
}

static int by_key(const void *_a, const void *_b)
{
	u64 a, b;
	memcpy(&a, (const unsigned char *)_a + 2, sizeof(a));
	memcpy(&b, (const unsigned char *)_b + 2, sizeof(b));
	return a < b ? -1 : a > b ? 1 : 0;
}

/* The files of before: each game's file's keys and the old journal's,
 * each key once, and the largest pipeline cache; read once, at the load
 * the file is first made */
static void gather_before(const char *_folder)
{
	char path[PLUGIN_PATH_SIZE + 64];
	struct RDIR *d = retro_opendir(_folder);
	size_t i, n = 0;

	if (d != NULL) {
		while (retro_readdir(d)) {
			const char *name = retro_dirent_get_name(d);
			vk_cache c;
			if (name == NULL || !game_file(name))
				continue;
			fill_pathname_join_special(path, _folder, name, sizeof(path));
			vk_cache_open(&c, path);
			s_cache.migrating = 1;
			vk_cache_keys(&c, before_key, NULL);
			if (c.pipelines_size > s_cache.beforePipelinesSize) {
				void *copy = malloc(c.pipelines_size);
				if (copy != NULL) {
					memcpy(copy, c.pipelines, c.pipelines_size);
					free(s_cache.beforePipelines);
					s_cache.beforePipelines = copy;
					s_cache.beforePipelinesSize = c.pipelines_size;
				}
			}
			vk_cache_close(&c, NULL);
		}
		retro_closedir(d);
	}
	gli_api_user_cache_path(path, sizeof(path));
	strlcat(path, OLD_JOURNAL, sizeof(path));
	if (filestream_exists(path)) {
		s_cache.migrating = 1;
		combiner_journal_read(path, OLD_JOURNAL_VERSION, before_key, NULL);
	}
	if (s_cache.beforeSize == 0)
		return;
	qsort(s_cache.before, s_cache.beforeSize / COMBINER_JOURNAL_RECORD_SIZE, COMBINER_JOURNAL_RECORD_SIZE, by_key);
	for (i = 0; i < s_cache.beforeSize; i += COMBINER_JOURNAL_RECORD_SIZE)
		if (n == 0 || by_key(s_cache.before + n - COMBINER_JOURNAL_RECORD_SIZE, s_cache.before + i) != 0) {
			memmove(s_cache.before + n, s_cache.before + i, COMBINER_JOURNAL_RECORD_SIZE);
			n += COMBINER_JOURNAL_RECORD_SIZE;
		}
	s_cache.beforeSize = n;
}

/* the files of before removed, the file holding what they did */
static void remove_before(const char *_folder)
{
	char path[PLUGIN_PATH_SIZE + 64];
	struct RDIR *d = retro_opendir(_folder);
	if (d != NULL) {
		while (retro_readdir(d)) {
			const char *name = retro_dirent_get_name(d);
			if (name == NULL || !game_file(name))
				continue;
			fill_pathname_join_special(path, _folder, name, sizeof(path));
			filestream_delete(path);
		}
		retro_closedir(d);
	}
	gli_api_user_cache_path(path, sizeof(path));
	strlcat(path, OLD_JOURNAL, sizeof(path));
	if (filestream_exists(path))
		filestream_delete(path);
}

/* The picture last handed over, and the one drawn for the frame to come: of
 * which texture, where in the window, and how it looks (the VI's gamma).
 * @whole while nothing has been written to the texture since. */
typedef struct shown_picture
{
	unsigned texture, look;
	int dst[4];
	bool whole;
} shown_picture;
static shown_picture s_handed, s_next;
static bool s_again;
/* the colour texture framebuffer @s_drawn, the one drawn to, has */
static u16 s_colorOf[4096];
static u32 s_drawn;

static void create(vk_context *_c, const void *_pipelines, size_t _size)
{
	vkr_shader_config cfg;

	_c->optionsBits = gli_combiner_options_bits();
	memset(&cfg, 0, sizeof(cfg));
	cfg.legacy_blending = config.generalEmulation.enableLegacyBlending != 0;
	cfg.noise = config.generalEmulation.enableNoise != 0;
	cfg.fragment_depth_write = config.generalEmulation.enableFragmentDepthWrite != 0;
	cfg.n64_depth_compare = config.frameBufferEmulation.N64DepthCompare != 0;
	cfg.enable_lod = config.generalEmulation.enableLOD != 0;
	cfg.filter_mode = (int)(config.texture.bilinearMode + config.texture.enableHalosRemoval * 2);
	cfg.three_point = config.texture.bilinearMode == BILINEAR_3POINT;
	cfg.msaa = (int)config.video.multisampling;
	cfg.noise_width = NOISE_TEX_WIDTH;
	cfg.noise_height = NOISE_TEX_HEIGHT;
	cfg.interlock = cfg.n64_depth_compare && gliden64_vulkan_has_interlock();
	cfg.writers = gliden64_upscaler_offered();
	g_r = gliden64_renderer_create(&cfg, _pipelines, _size);
	if (g_r != NULL) {
		/* a device that cannot has the plain depth test, which GLideN64
		 * leaves off for the shader's */
		if (cfg.n64_depth_compare && !vkr_get_caps(g_r)->n64_depth_compare) {
			config.frameBufferEmulation.N64DepthCompare = 0;
			_c->optionsBits = gli_combiner_options_bits();
		}
		/* nor are frame buffers multisampled that would be read as such */
		if (cfg.msaa > 0 && vkr_get_caps(g_r)->max_samples <= 1) {
			config.video.multisampling = 0;
			_c->optionsBits = gli_combiner_options_bits();
		}
		window_size();
		/* its pipelines at load, with the rest; a device that cannot
		 * make them draws as without one */
		if (gliden64_upscaler_offered() && !vkr_upscaler_init(g_r))
			gliden64_upscaler_set_interface(NULL);
		reserve_memory();
		vkr_on_shape_made(g_r, shape_made, NULL);
	}
}

static void free_impl(void *_p)
{
	free(_p);
}

static void shape_record(void *_ctx, uint64_t _key, unsigned _fmt)
{
	unsigned char *r = s_cache.shapes + s_cache.shapesSize;
	(void)_ctx;
	r[0] = VK_CACHE_RECORD_SHAPE;
	r[1] = (unsigned char)_fmt;
	memcpy(r + 2, &_key, sizeof(_key));
	s_cache.shapesSize += COMBINER_JOURNAL_RECORD_SIZE;
}

static void no_shape(void *_ctx, uint64_t _key, unsigned _fmt)
{
	(void)_ctx;
	(void)_key;
	(void)_fmt;
}

/* The file's shape records, every game's, with room for the session's,
 * and the game's CRC */
static void read_shapes(void)
{
	const size_t n = (size_t)vk_cache_shapes(&s_cache.file, no_shape, NULL);
	s_cache.game = 0;
	if (HEADER != NULL)
		memcpy(&s_cache.game, HEADER + 0x10, sizeof(s_cache.game));
	s_cache.shapesRoom = (n + SESSION_SHAPES) * COMBINER_JOURNAL_RECORD_SIZE;
	if ((s_cache.shapes = (unsigned char *)malloc(s_cache.shapesRoom)) == NULL) {
		s_cache.shapesRoom = 0;
		return;
	}
	vk_cache_shapes(&s_cache.file, shape_record, NULL);
	s_cache.fileShapesSize = s_cache.shapesSize;
}

/* The file opened, its pipeline cache lent to the renderer. Where it is
 * not there, what the files of before held is gathered for it, and it is
 * to be written; the pipeline cache of the old journal goes, read by
 * nothing now. */
static void init(void *_p)
{
	char folder[PLUGIN_PATH_SIZE + 64];
	memset(&s_cache, 0, sizeof(s_cache));
	cache_folder(folder, sizeof(folder));
	fill_pathname_join_special(s_cache.path, folder, CACHE_NAME, sizeof(s_cache.path));
	vk_cache_open(&s_cache.file, s_cache.path);
	read_shapes();
	if (!s_cache.file.found) {
		char old[PLUGIN_PATH_SIZE + 64];
		s_cache.dirty = 1;
		gather_before(folder);
		gli_api_user_cache_path(old, sizeof(old));
		strlcat(old, OLD_JOURNAL ".pipelines", sizeof(old));
		if (filestream_exists(old))
			filestream_delete(old);
		create(CTX(_p), s_cache.beforePipelines, s_cache.beforePipelinesSize);
	} else
		create(CTX(_p), s_cache.file.pipelines, s_cache.file.pipelines_size);
	free(s_cache.beforePipelines);
	s_cache.beforePipelines = NULL;
	s_cache.beforePipelinesSize = 0;
}

/* The renderer gone, the file written where the pipeline cache changed,
 * a key missed it or it was not there: a session that met nothing new
 * writes nothing. Its keys from the end; from the file still open, or
 * the files of before's, where the storage was off. The files of before
 * go once it is written. */
static void destroy(void *_p)
{
	size_t size = 0;
	int changed = 0, written = 0;
	const int made = g_r != NULL;
	void *pipelines = vkr_destroy_taking_cache(g_r, &size, &changed);
	(void)_p;
	g_r = NULL;
	memset(&s_handed, 0, sizeof(s_handed));
	memset(&s_next, 0, sizeof(s_next));
	memset(s_colorOf, 0, sizeof(s_colorOf));
	s_drawn = 0;
	s_again = false;
	if (changed)
		s_cache.dirty = 1;
	/* no renderer was made: it has nothing to write over the file */
	if (!made)
		s_cache.dirty = 0;
	if (s_cache.dirty && s_cache.haveRecords)
		written = vk_cache_write(s_cache.path, pipelines, size, s_cache.records, s_cache.recordsSize,
			s_cache.shapes, s_cache.shapesSize);
	else if (s_cache.dirty && s_cache.file.found) {
		/* read once, the file let go before it is written */
		unsigned char *records = (unsigned char *)malloc(s_cache.file.records_size + 1);
		const size_t n = s_cache.file.records_size;
		if (records != NULL)
			memcpy(records, s_cache.file.records, n);
		vk_cache_close(&s_cache.file, NULL);
		/* the file's shape records among its own: the session's after */
		if (records != NULL)
			written = vk_cache_write(s_cache.path, pipelines, size, records, n,
				s_cache.shapes + s_cache.fileShapesSize, s_cache.shapesSize - s_cache.fileShapesSize);
		free(records);
	} else if (s_cache.dirty && config.generalEmulation.enableShadersStorage == 0)
		/* none there: the keys of before kept */
		written = vk_cache_write(s_cache.path, pipelines, size, s_cache.before, s_cache.beforeSize,
			s_cache.shapes, s_cache.shapesSize);
	if (written && s_cache.migrating) {
		char folder[PLUGIN_PATH_SIZE + 64];
		cache_folder(folder, sizeof(folder));
		remove_before(folder);
	}
	vk_cache_close(&s_cache.file, NULL);
	free(pipelines);
	free(s_cache.records);
	free(s_cache.before);
	free(s_cache.shapes);
	memset(&s_cache, 0, sizeof(s_cache));
}

static void set_clamp_mode(void *_p, u32 _mode)
{
	CTX(_p)->clampMode = _mode;
	switch (_mode) {
	case VK_CLAMP_CLIPPING: vkr_set_clamp(g_r, 0, 0); break;
	case VK_CLAMP_NO_NEAR_PLANE: vkr_set_clamp(g_r, 1, 1); break;
	case VK_CLAMP_NONE: vkr_set_clamp(g_r, 1, 0); break;
	}
}

static u32 get_clamp_mode(void *_p)
{
	return CTX(_p)->clampMode;
}

static int to_cap(u32 _p)
{
	switch (_p) {
	case GLI_EN_BLEND: return VKR_CAP_BLEND;
	case GLI_EN_CULL_FACE: return VKR_CAP_CULL;
	case GLI_EN_DEPTH_TEST: return VKR_CAP_DEPTH_TEST;
	case GLI_EN_POLYGON_OFFSET_FILL: return VKR_CAP_POLY_OFFSET;
	case GLI_EN_SCISSOR_TEST: return VKR_CAP_SCISSOR;
	}
	return -1;
}

static void enable(void *_p, u32 _parameter, bool _enable)
{
	const int cap = to_cap(_parameter);
	(void)_p;
	if (cap >= 0)
		vkr_enable(g_r, cap, _enable);
}

static u32 is_enabled(void *_p, u32 _parameter)
{
	const int cap = to_cap(_parameter);
	(void)_p;
	return cap >= 0 ? (u32)vkr_is_enabled(g_r, cap) : 0;
}

static void cull_face(void *_p, u32 _mode)
{
	(void)_p;
	vkr_cull(g_r, _mode == GLI_CULLMODE_FRONT ? VKR_CULL_FRONT : (_mode == GLI_CULLMODE_BACK ? VKR_CULL_BACK : VKR_CULL_BOTH));
}

static void enable_depth_write(void *_p, bool _enable) { (void)_p; vkr_depth_write(g_r, _enable); }

static void set_depth_compare(void *_p, u32 _mode)
{
	(void)_p;
	vkr_depth_compare(g_r, _mode == GLI_COMPARE_LESS ? VKR_CMP_LESS : (_mode == GLI_COMPARE_ALWAYS ? VKR_CMP_ALWAYS : VKR_CMP_LEQUAL));
}

static void set_viewport(void *_p, s32 _x, s32 _y, s32 _w, s32 _h) { (void)_p; vkr_viewport(g_r, _x, _y, _w, _h); }
static void set_scissor(void *_p, s32 _x, s32 _y, s32 _w, s32 _h) { (void)_p; vkr_scissor(g_r, _x, _y, _w, _h); }

static void set_blending(void *_p, u32 _s, u32 _d)
{
	const int s = to_blend(_s), d = to_blend(_d);
	(void)_p;
	vkr_blend(g_r, s, d, s, d);
}

static void set_blending_separate(void *_p, u32 _s, u32 _d, u32 _sa, u32 _da)
{
	(void)_p;
	vkr_blend(g_r, to_blend(_s), to_blend(_d), to_blend(_sa), to_blend(_da));
}

static void set_blend_color(void *_p, f32 _r, f32 _g, f32 _b, f32 _a) { (void)_p; vkr_blend_color(g_r, _r, _g, _b, _a); }
static void texture_written(unsigned _texture)
{
	if (_texture == s_handed.texture)
		s_handed.whole = false;
	if (_texture == s_next.texture)
		s_next.whole = false;
}

static void target_written(u32 _framebuffer)
{
	if (_framebuffer != 0 && _framebuffer < sizeof(s_colorOf) / sizeof(s_colorOf[0]))
		texture_written(s_colorOf[_framebuffer]);
}

static void clear_color_buffer(void *_p, f32 _r, f32 _g, f32 _b, f32 _a) { (void)_p; target_written(s_drawn); vkr_clear_color(g_r, _r, _g, _b, _a); }
static void clear_depth_buffer(void *_p, f32 _depth) { (void)_p; vkr_clear_depth(g_r, _depth); }
static void set_polygon_offset(void *_p, f32 _f, f32 _u) { (void)_p; vkr_polygon_offset(g_r, _f, _u); }

static void bind_unit(u32 _unit, u32 _h)
{
	const int u = to_unit(_unit);
	if (u < VKR_BIND_COUNT)
		vkr_bind(g_r, u, _h);
}

static u32 create_texture(void *_p, u32 _target) { (void)_p; (void)_target; return vkr_texture_new(g_r); }
static void delete_texture(void *_p, u32 _name) { (void)_p; texture_written(_name); vkr_texture_delete(g_r, _name); }

static void init_2d_texture(void *_p, const gli_init_texture_params *_params)
{
	const int fmt = to_format(_params->internalFormat);
	const u32 samples = _params->msaaLevel > 0 ? _params->msaaLevel : 1;
	(void)_p;
	texture_written(_params->handle);
	vkr_texture_init(g_r, _params->handle, fmt, samples, _params->width, _params->height, _params->mipMapLevel,
		_params->mipMapLevels, _params->data,
		_params->data != NULL ? (size_t)_params->width * _params->height * format_bytes(fmt) : 0);
	if (_params->textureUnitIndex != GLI_PARAM_INVALID)
		bind_unit(_params->textureUnitIndex, _params->handle);
}

static void update_2d_texture(void *_p, const gli_update_texture_params *_params)
{
	const int fmt = to_format(_params->internalFormat);
	(void)_p;
	texture_written(_params->handle);
	vkr_texture_update(g_r, _params->handle, _params->mipMapLevel, _params->x, _params->y, _params->width,
		_params->height, _params->data, (size_t)_params->width * _params->height * format_bytes(fmt));
}

static void *lend_texture_data(void *_p, size_t _bytes) { (void)_p; return vkr_texture_lend(g_r, _bytes); }

static void set_texture_parameters(void *_p, const gli_tex_parameters *_params)
{
	const int mag = _params->magFilter != GLI_PARAM_INVALID ? (_params->magFilter == GLI_TP_FILTER_LINEAR ? 1 : 0) : VKR_KEEP;
	const int wrapS = _params->wrapS != GLI_PARAM_INVALID ? to_wrap(_params->wrapS) : VKR_KEEP;
	const int wrapT = _params->wrapT != GLI_PARAM_INVALID ? to_wrap(_params->wrapT) : VKR_KEEP;
	const f32 maxLod = _params->maxMipmapLevel != GLI_PARAM_INVALID ? (f32)(s32)_params->maxMipmapLevel : -1.f;
	const f32 aniso = _params->maxAnisotropy > 0.0f ? _params->maxAnisotropy : -1.f;
	int min = VKR_KEEP;
	(void)_p;
	if (_params->minFilter != GLI_PARAM_INVALID)
		min = (_params->minFilter == GLI_TP_FILTER_LINEAR || _params->minFilter == GLI_TP_FILTER_LINEAR_MIPMAP_NEAREST) ? 1 : 0;
	vkr_texture_params(g_r, _params->handle, mag, min, VKR_KEEP, wrapS, wrapT, maxLod, aniso);
	if (_params->textureUnitIndex != GLI_PARAM_INVALID)
		bind_unit(_params->textureUnitIndex, _params->handle);
}

static void bind_texture(void *_p, const gli_bind_texture_params *_params)
{
	(void)_p;
	bind_unit(_params->textureUnitIndex, _params->texture);
}

static void set_texture_unpack_alignment(void *_p, s32 _param) { CTX(_p)->unpack = _param; }
static s32 get_texture_unpack_alignment(const void *_p) { return CCTX(_p)->unpack; }
static s32 get_max_texture_size(const void *_p) { (void)_p; return vkr_get_caps(g_r)->max_texture_size; }
static f32 get_max_anisotropy(const void *_p) { (void)_p; return vkr_get_caps(g_r)->max_anisotropy; }

static u64 get_texture_memory_budget(const void *_p) { (void)_p; return vkr_get_caps(g_r)->memory_budget; }

static void bind_image_texture(void *_p, const gli_bind_image_texture_params *_params)
{
	(void)_p;
	vkr_bind_image(g_r, _params->imageUnit == GLI_IU_DepthZ ? VKR_BIND_DEPTH_Z : VKR_BIND_DEPTH_DZ, _params->texture);
}

static u32 convert_internal_texture_format(const void *_p, u32 _format) { (void)_p; return _format; }
static void texture_barrier(void *_p) { (void)_p; }
static void get_framebuffer_texture_formats(void *_p, gli_fb_formats *_formats) { (void)_p; gli_fb_formats_vk(_formats); }

static u32 create_framebuffer(void *_p) { (void)_p; return vkr_fbo_new(g_r); }
static void delete_framebuffer(void *_p, u32 _name)
{
	(void)_p;
	if (_name < sizeof(s_colorOf) / sizeof(s_colorOf[0]))
		s_colorOf[_name] = 0;
	if (s_drawn == _name)
		s_drawn = 0;
	vkr_fbo_delete(g_r, _name);
}

static void bind_framebuffer(void *_p, u32 _target, u32 _name)
{
	(void)_p;
	if (_name == 0)
		window_size();
	if (_target != GLI_BT_READ_FRAMEBUFFER)
		s_drawn = _name;
	if (_target == GLI_BT_READ_FRAMEBUFFER) vkr_fbo_bind(g_r, 1, 0, _name);
	else if (_target == GLI_BT_DRAW_FRAMEBUFFER) vkr_fbo_bind(g_r, 0, 1, _name);
	else vkr_fbo_bind(g_r, 1, 1, _name);
}

static void add_render_target(void *_p, const gli_fb_render_target *_params)
{
	/* attaching binds, as it does in GL: a new buffer is drawn to without another bind */
	bind_framebuffer(_p, _params->bufferTarget, _params->bufferHandle);
	if (_params->attachment == GLI_BA_COLOR_ATTACHMENT0) {
		if (_params->bufferHandle < sizeof(s_colorOf) / sizeof(s_colorOf[0]))
			s_colorOf[_params->bufferHandle] = (u16)_params->textureHandle;
		vkr_fbo_color(g_r, _params->bufferHandle, _params->textureHandle);
	} else if (_params->attachment == GLI_BA_DEPTH_ATTACHMENT)
		vkr_fbo_depth(g_r, _params->bufferHandle, _params->textureHandle);
}

static u32 create_renderbuffer(void *_p) { (void)_p; return vkr_texture_new(g_r); }
static void delete_renderbuffer(void *_p, u32 _name) { (void)_p; vkr_texture_delete(g_r, _name); }

static void init_renderbuffer(void *_p, const gli_init_renderbuffer_params *_params)
{
	(void)_p;
	vkr_texture_init(g_r, _params->handle, to_format(_params->format), 1, _params->width, _params->height, 0, 1, NULL, 0);
}

static bool blit_framebuffers(void *_p, const gli_blit_params *_params)
{
	const int color = (_params->mask & GLI_BM_COLOR_BUFFER) != 0;
	const int depth = (_params->mask & GLI_BM_DEPTH_BUFFER) != 0;
	(void)_p;
	window_size();
	if (color)
		target_written(_params->drawBuffer);
	return vkr_blit(g_r, _params->readBuffer, _params->drawBuffer, _params->srcX0, _params->srcY0, _params->srcX1,
		_params->srcY1, _params->dstX0, _params->dstY0, _params->dstX1, _params->dstY1, color, depth,
		_params->filter == GLI_TP_FILTER_LINEAR ? 1 : 0) != 0;
}

static void set_draw_buffers(void *_p, u32 _num) { (void)_p; (void)_num; }
static struct gli_prb *create_pixel_read_buffer(void *_p, size_t _bytes) { (void)_p; return gli_vk_prb_new(g_r, _bytes); }

static void *create_color_buffer_reader(void *_p, void *_texture)
{
	(void)_p;
	return gli_vk_cbr_new(g_r, (struct gli_tex *)_texture);
}

static bool builder_obsolete(void *_p)
{
	const u32 made = CTX(_p)->optionsBits, now = gli_combiner_options_bits();
	/* One that can multisample draws without too, as it does while a
	 * temporal upscaler takes the frames: it is not made again for that */
	if (gliden64_upscaler_offered() && (made & 1u) != 0)
		return (made | 1u) != (now | 1u);
	return made != now;
}

static void reset_builder(void *_p)
{
	size_t size = 0;
	int changed = 0;
	void *pipelines;
	if (!builder_obsolete(_p))
		return;
	/* the pipeline cache handed to the new renderer */
	pipelines = vkr_destroy_taking_cache(g_r, &size, &changed);
	if (changed)
		s_cache.dirty = 1;
	create(CTX(_p), pipelines, size);
	free(pipelines);
}

static bool load_shaders_storage(void *_p, struct gli_combiner_table *_combiners) { (void)_p; (void)_combiners; return 0; }

/* The keys built, the file let go and appended to. Where it was not
 * there, the files of before's keys are built, and it is written now for
 * the journal to append to. */
static struct combiner_journal *open_combiner_journal(void *_p,
	void (*_known)(void *_ctx, uint64_t _key, unsigned _hwl), void *_ctx)
{
	(void)_p;
	if (s_cache.file.found) {
		vk_cache_keys(&s_cache.file, _known, _ctx);
		vk_cache_close(&s_cache.file, s_cache.path);
	} else {
		vk_cache before;
		memset(&before, 0, sizeof(before));
		before.records = s_cache.before;
		before.records_size = s_cache.beforeSize;
		vk_cache_keys(&before, _known, _ctx);
		if (!vk_cache_write(s_cache.path, NULL, 0, NULL, 0, NULL, 0))
			return NULL;
	}
	s_cache.journal = combiner_journal_append(s_cache.path);
	return s_cache.journal;
}

/* The journal stopped; the keys as records, for a file written at the
 * end */
static bool close_shaders_storage(void *_p, const struct gli_combiner_table *_combiners,
	struct combiner_journal *_journal)
{
	int whole;
	RFILE *f = combiner_journal_detach(_journal, &whole);
	u32 i;
	(void)_p;
	if (f != NULL)
		filestream_close(f);
	s_cache.journal = NULL;
	if (!whole)
		s_cache.dirty = 1;
	free(s_cache.records);
	s_cache.records = NULL;
	s_cache.recordsSize = 0;
	s_cache.haveRecords = 0;
	if (_combiners == NULL)
		return 0;
	s_cache.records = (unsigned char *)malloc((size_t)_combiners->count * COMBINER_JOURNAL_RECORD_SIZE + 1);
	if (s_cache.records == NULL)
		return 0;
	for (i = 0; i < _combiners->count; ++i) {
		const gli_cprog *p = _combiners->slots[_combiners->order[i]].program;
		const u64 key = p->key;
		const u32 cycle = gli_combiner_key_cycle_type(key);
		unsigned char *r = s_cache.records + s_cache.recordsSize;
		/* copy and fill's are built at every start */
		if (p->ops != &cprog_ops || cycle == G_CYC_COPY || cycle == G_CYC_FILL)
			continue;
		r[0] = COMBINER_JOURNAL_RECORD_KEY;
		r[1] = (unsigned char)(gli_combiner_key_hwl(key) ? 1 : 0);
		memcpy(r + 2, &key, sizeof(key));
		s_cache.recordsSize += COMBINER_JOURNAL_RECORD_SIZE;
	}
	s_cache.haveRecords = 1;
	return 1;
}

static bool upscaler_textured(void)
{
	const gli_cprog *current = gli_cmb.current;
	return gli_texture_current[0] != NULL && current != NULL && current->ops->usesTile(current, 0);
}

/* What is drawn alike but for its texture */
static uint64_t upscaler_kind(void)
{
	uint64_t signature = rdp_upscaler_hash_init();
	signature = rdp_upscaler_hash(signature, (u32)gDP.combine.mux);
	signature = rdp_upscaler_hash(signature, (u32)(gDP.combine.mux >> 32));
	signature = rdp_upscaler_hash(signature, (u32)gDP.otherMode._u64);
	return rdp_upscaler_hash(signature, (u32)(gDP.otherMode._u64 >> 32));
}

static void reset_shader_program(void *_p) { (void)_p; vkr_use(g_r, NULL); }

/* The combiner's words, for gliden64_upscaler_colors */
static void upscaler_combine(u32 *_combine)
{
	_combine[0] = _combine[1] = 0;
	if (gDP.otherMode.cycleType <= G_CYC_2CYCLE) {
		_combine[0] = (u32)(gDP.combine.mux >> 32);
		_combine[1] = (u32)gDP.combine.mux;
	}
}

/* For a temporal upscaler: where what is drawn now goes, when that is
 * the N64's color image */
static bool upscaler_view(gliden64_upscaler_view *_view, unsigned *_state)
{
	const FrameBuffer *pDrawn;
	const gli_fb *pCurrent;
	f32 scaleX, scaleY;
	u32 combine[2];
	if (!gliden64_upscaler_active())
		return 0;
	pDrawn = gli_fb_drawn();
	if (pDrawn == NULL || vkr_draw_fbo(g_r) != pDrawn->fb.m_FBO)
		return 0;
	pCurrent = &pDrawn->fb;
	gliden64_upscaler_color_image(pCurrent->m_startAddress, pCurrent->m_width, (int)pCurrent->m_size - 1);
	gli_fb_coords_scales(pDrawn, &scaleX, &scaleY);
	vkr_get_viewport(g_r, _view->viewport);
	_view->screen_scale[0] = 2.0f * scaleX;
	_view->screen_scale[1] = -2.0f * scaleY;
	_view->scale = pCurrent->m_scale;
	_view->textured = 0;
	_view->flat = 0;
	_view->lit = 0;
	_view->kind = upscaler_textured() ? upscaler_kind() : 0;
	_view->scissor[0] = gDP.scissor.ulx;
	_view->scissor[1] = gDP.scissor.uly;
	_view->scissor[2] = gDP.scissor.lrx;
	_view->scissor[3] = gDP.scissor.lry;
	upscaler_combine(combine);
	gliden64_upscaler_colors(combine, gDP.otherMode.cycleType == G_CYC_2CYCLE, &gDP.primColor.r, &gDP.envColor.r);
	*_state = vkr_draw_state(g_r, &_view->cull);
	return 1;
}

/* What was just kept for the upscaler, by name on the pixels the draw to
 * come writes. It may write less than its outline where its alpha cuts
 * texels out, or, blended, shows what is behind them. Not where the screen
 * cut it: what is on the screen of it is drawn. That is most of the ground,
 * and to be known behind what is seen through. */
static void upscaler_writer(unsigned _state, bool _translucent)
{
	const bool cutOut = gDP.otherMode.alphaCompare != 0 || GLI_CVG_ALPHA_CUTS() || (_state & 4) != 0;
	if (vkr_writers(g_r, 1))
		vkr_writer(g_r, gliden64_upscaler_name(cutOut) | (_translucent ? VKR_WRITER_TRANSLUCENT : 0));
}

/* What is drawn alike: the same combiner, modes and texture */
static uint64_t upscaler_signature(void)
{
	const struct gli_tex *pTexture = gli_texture_current[0];
	uint64_t signature = upscaler_kind();
	if (upscaler_textured()) {
		signature = rdp_upscaler_hash(signature, (u32)pTexture->crc);
		signature = rdp_upscaler_hash(signature, (u32)(pTexture->crc >> 32));
	}
	return signature;
}

/* Whether a rectangle drawn now shows a frame buffer: pixels that have
 * their jitter, and are copied one for one */
static bool upscaler_shows_buffer(void)
{
	const gli_cprog *current = gli_cmb.current;
	u32 t;
	for (t = 0; t < 2; ++t) {
		const struct gli_tex *pTexture = gli_texture_current[t];
		if (pTexture != NULL && current != NULL && current->ops->usesTile(current, t)
				&& pTexture->frameBufferTexture != GLI_TEX_FB_NONE)
			return 1;
	}
	return 0;
}

/* What the triangles show of their texture, as the vertex shader has it */
static float upscaler_texel_scale(u32 _shift)
{
	return _shift > 10 ? (float)(1 << (16 - _shift)) : 1.0f / (float)(1 << _shift);
}

static void upscaler_texture(gliden64_upscaler_view *_view)
{
	const gDPTile *tile = gSP.textureTile[0];
	if (tile == NULL || !upscaler_textured() || tile->textureMode == TEXTUREMODE_BGIMAGE
			|| tile->textureMode == TEXTUREMODE_FRAMEBUFFER_BG)
		return;
	_view->textured = 1;
	/* (not where the second is the same texture smaller) */
	_view->texel_mixed = gli_cmb.current->ops->usesTile(gli_cmb.current, 1) && gDP.otherMode.textureLOD == 0;
	_view->texel_scale[0] = gSP.texture.scales * upscaler_texel_scale(tile->shifts & 15);
	_view->texel_scale[1] = gSP.texture.scalet * upscaler_texel_scale(tile->shiftt & 15);
	_view->texel_start[0] = tile->fuls;
	_view->texel_start[1] = tile->fult;
	_view->texel_period[0] = tile->masks != 0 ? (float)(1 << tile->masks) * (tile->mirrors ? 2.0f : 1.0f) : 0.0f;
	_view->texel_period[1] = tile->maskt != 0 ? (float)(1 << tile->maskt) * (tile->mirrort ? 2.0f : 1.0f) : 0.0f;
	if (gSP.textureTile[1] == NULL)
		_view->texel_mixed = 0;
	if (_view->texel_mixed) {
		/* (in the first's texels) */
		const gDPTile *other = gSP.textureTile[1];
		const float unitS = upscaler_texel_scale(tile->shifts & 15) / upscaler_texel_scale(other->shifts & 15);
		const float unitT = upscaler_texel_scale(tile->shiftt & 15) / upscaler_texel_scale(other->shiftt & 15);
		_view->other_start[0] = other->fuls * unitS;
		_view->other_start[1] = other->fult * unitT;
		_view->other_period[0] = other->masks != 0 ? (float)(1 << other->masks) * (other->mirrors ? 2.0f : 1.0f) * unitS : 0.0f;
		_view->other_period[1] = other->maskt != 0 ? (float)(1 << other->maskt) * (other->mirrort ? 2.0f : 1.0f) * unitT : 0.0f;
	}
}

/* Kept for the motion vectors, and moved by the frame's jitter */
static void upscaler_triangles(const gli_draw_triangles_params *_params, u32 _elementsCount, bool _strip)
{
	gliden64_upscaler_view view;
	unsigned state = 0;
	unsigned flags = 0;
	float jitter[2];
	if (!upscaler_view(&view, &state))
		return;
	/* the N64's own depth compare runs in the shader */
	if (config.frameBufferEmulation.N64DepthCompare != 0)
		state = (state & 4) | (gDP.otherMode.depthCompare != 0 ? 1 : 0) | (gDP.otherMode.depthUpdate != 0 ? 2 : 0);
	if (state & 1)
		flags |= RDP_UPSCALER_DEPTH_TEST;
	if (state & 2)
		flags |= RDP_UPSCALER_DEPTH_WRITE;
	/* (and one that writes its depth: a thing that fades away does) */
	if (state & 4)
		flags |= RDP_UPSCALER_TRANSLUCENT;
	upscaler_texture(&view);
	view.flat = _params->flatColors;
	view.lit = gli_isHWLightingAllowed();
	if (_params->whole != NULL) {
		/* Cut at the edge of the screen a triangle has its corners there,
		 * which stay where they are as it slides past: how far it went is
		 * told by the vertices it had. */
		gliden64_upscaler_triangles(_params->whole, _params->wholeElements != NULL ? 0x10000 : _params->wholeCount,
			_params->wholeElements, _params->wholeCount, 0, &view, upscaler_signature(), flags, jitter);
	} else
		gliden64_upscaler_triangles(_params->vertices, _params->verticesCount, (const u16 *)_params->elements,
			_elementsCount, _strip, &view, upscaler_signature(), flags, jitter);
	vkr_jitter(g_r, jitter[0], jitter[1]);
	upscaler_writer(state, (flags & RDP_UPSCALER_TRANSLUCENT) != 0);
}

static void draw_triangles(void *_p, const gli_draw_triangles_params *_params)
{
	/* converted straight into the ring the GPU reads */
	vkr_tri_vertex *dst = vkr_tri_reserve(g_r, _params->verticesCount);
	const f32 lights = gli_isHWLightingAllowed() ? (f32)_params->vertices[0].HWLight : 0.f;
	const u32 elements = _params->elements != NULL ? _params->elementsCount : 0;
	int topology;
	u32 i;
	(void)_p;
	for (i = 0; i < _params->verticesCount; ++i) {
		const SPVertex *src = &_params->vertices[i];
		vkr_tri_vertex *d = &dst[i];
		d->x = src->x; d->y = src->y; d->z = src->z; d->w = src->w;
		if (_params->flatColors) {
			d->r = src->flat_r; d->g = src->flat_g; d->b = src->flat_b; d->a = src->flat_a;
		} else {
			d->r = src->r; d->g = src->g; d->b = src->b; d->a = src->a;
		}
		d->s = src->s; d->t = src->t;
		d->modify = src->modify;
		d->num_lights = lights;
	}
	if (_params->elements != NULL) {
		uint16_t *idx = vkr_index_reserve(g_r, _params->elementsCount);
		memcpy(idx, _params->elements, _params->elementsCount * sizeof(uint16_t));
	}
	topology = to_topology(_params->mode);
	upscaler_triangles(_params, elements, topology == VKR_TOPO_STRIP);
	target_written(s_drawn);
	vkr_draw_tris(g_r, topology, _params->verticesCount, elements);
	vkr_jitter(g_r, 0.0f, 0.0f);
	vkr_writer(g_r, 0);
}

/* The rectangles put together beside the picture (TexrectDrawer.c). What is
 * drawn into it is one that shows them all, of a texture that is another each
 * time and has them where they are on the screen: by itself, a picture that
 * never moves. So the upscaler is told of each, as if it was drawn there. */
#define UPSCALER_PARTS 512
static struct
{
	vkr_rect_vertex corners[4];
	uint64_t kind, signature;
	float prim[4], env[4];
	u32 combine[2];
	bool twoCycles, textured;
} s_upParts[UPSCALER_PARTS];
static u32 s_numUpParts;    /* one more than there is room for: not all are here */

static void upscaler_part(const gli_draw_rects_params *_params)
{
	const u32 n = s_numUpParts;
	if (!gliden64_upscaler_active() || n > UPSCALER_PARTS)
		return;
	s_numUpParts = n + 1;
	if (n == UPSCALER_PARTS)
		return;
	memcpy(s_upParts[n].corners, _params->vertices, sizeof(s_upParts[n].corners));
	s_upParts[n].textured = upscaler_textured();
	s_upParts[n].kind = s_upParts[n].textured ? upscaler_kind() : 0;
	s_upParts[n].signature = upscaler_signature();
	memcpy(s_upParts[n].prim, &gDP.primColor.r, sizeof(s_upParts[n].prim));
	memcpy(s_upParts[n].env, &gDP.envColor.r, sizeof(s_upParts[n].env));
	upscaler_combine(s_upParts[n].combine);
	s_upParts[n].twoCycles = gDP.otherMode.cycleType == G_CYC_2CYCLE;
}

/* Tells of them all. Not when there were too many. */
static bool upscaler_parts(gliden64_upscaler_view *_view, unsigned _state)
{
	u32 i;
	if (s_numUpParts == 0 || s_numUpParts > UPSCALER_PARTS)
		return false;
	for (i = 0; i < s_numUpParts; ++i) {
		_view->kind = s_upParts[i].kind;
		gliden64_upscaler_colors(s_upParts[i].combine, s_upParts[i].twoCycles, s_upParts[i].prim, s_upParts[i].env);
		gliden64_upscaler_rect(s_upParts[i].corners, 4, NULL, _view, s_upParts[i].signature, s_upParts[i].textured, false);
		if (_state & 4)
			gliden64_upscaler_rect_blended(!s_upParts[i].textured);
	}
	return true;
}

static void draw_rects(void *_p, const gli_draw_rects_params *_params)
{
	/* made here and written once: what the GPU reads is slow to read back */
	vkr_rect_vertex made[GLI_TEXRECT_BOUNDS_VERTICES], whole[4];
	vkr_rect_vertex *ring = vkr_rect_reserve(g_r, _params->verticesCount);
	vkr_rect_vertex *dst = _params->verticesCount <= GLI_TEXRECT_BOUNDS_VERTICES ? made : ring;
	gliden64_upscaler_view view;
	unsigned state = 0;
	(void)_p;
	memcpy(dst, _params->vertices, _params->verticesCount * sizeof(RectVertex));
	if (!_params->texrect) {
		/* GL reads the texture coordinates of such a rect as 0 */
		u32 i;
		for (i = 0; i < _params->verticesCount; ++i)
			dst[i].s0 = dst[i].t0 = dst[i].s1 = dst[i].t1 = 0.f;
	}
	if (_params->together == GLI_RECTS_PART)
		upscaler_part(_params);
	else if (upscaler_view(&view, &state)) {
		if (_params->together == GLI_RECTS_WHOLE && upscaler_parts(&view, state))
			gliden64_upscaler_rect_jitter(dst, _params->verticesCount, &view);
		else {
			/* (what was put together has no jitter of its own) */
			const bool jittered = !_params->texrect || _params->together == GLI_RECTS_WHOLE || !upscaler_shows_buffer();
			if (_params->corners != NULL)
				memcpy(whole, _params->corners, sizeof(whole));
			gliden64_upscaler_rect(dst, _params->verticesCount, _params->corners != NULL ? whole : NULL,
				&view, upscaler_signature(), upscaler_textured() && _params->together == GLI_RECTS_ALONE, jittered);
			/* (a logo's glow, a score's soft edge: what is behind is seen through) */
			if (state & 4)
				gliden64_upscaler_rect_blended(!upscaler_textured());
		}
		upscaler_writer(state, (state & 4) != 0);
	}
	if (dst != ring)
		memcpy(ring, dst, _params->verticesCount * sizeof(*ring));
	target_written(s_drawn);
	if (_params->together == GLI_RECTS_WHOLE)
		s_numUpParts = 0;
	vkr_draw_rects(g_r, to_topology(_params->mode), _params->verticesCount);
	vkr_writer(g_r, 0);
}

static void draw_line(void *_p, f32 _width, void *_vertices)
{
	const SPVertex *v = (const SPVertex *)_vertices;
	vkr_tri_vertex *dst = vkr_tri_reserve(g_r, 2);
	u32 i;
	(void)_p;
	for (i = 0; i < 2; ++i) {
		dst[i].x = v[i].x; dst[i].y = v[i].y; dst[i].z = v[i].z; dst[i].w = v[i].w;
		dst[i].r = v[i].r; dst[i].g = v[i].g; dst[i].b = v[i].b; dst[i].a = v[i].a;
		dst[i].s = v[i].s; dst[i].t = v[i].t;
		dst[i].modify = v[i].modify;
		dst[i].num_lights = 0.f;
	}
	target_written(s_drawn);
	vkr_draw_line(g_r, 2, _width);
}

static f32 get_max_line_width(void *_p) { (void)_p; return vkr_get_caps(g_r)->max_line_width; }
static s32 get_max_msaa_level(void *_p) { (void)_p; return vkr_get_caps(g_r)->max_samples; }

static bool is_supported(const void *_p, u32 _feature)
{
	(void)_p;
	switch (_feature) {
	case GLI_FEATURE_MULTISAMPLING:
	case GLI_FEATURE_BLIT_FRAMEBUFFER:
	case GLI_FEATURE_DEPTH_FRAMEBUFFER_TEXTURES:
	case GLI_FEATURE_INTEGER_TEXTURES:
	case GLI_FEATURE_CLIP_CONTROL:
		return 1;
	case GLI_FEATURE_IMAGE_TEXTURES:
		/* (GLideN64 has them for its depth compare alone) */
		return vkr_get_caps(g_r)->storage_images != 0 || vkr_get_caps(g_r)->n64_depth_compare != 0;
	}
	return 0;
}

static bool is_error(const void *_p) { (void)_p; return 0; }
static bool is_framebuffer_error(const void *_p) { (void)_p; return 0; }

/* in gli_context_ops's order */
static const gli_context_ops vk_ops = {
	free_impl, init, destroy, set_clamp_mode, get_clamp_mode, enable, is_enabled, cull_face,
	enable_depth_write, set_depth_compare, set_viewport, set_scissor, set_blending, set_blending_separate,
	set_blend_color, clear_color_buffer, clear_depth_buffer, set_polygon_offset,
	create_texture, delete_texture, init_2d_texture, update_2d_texture, lend_texture_data,
	set_texture_parameters, bind_texture, set_texture_unpack_alignment, get_texture_unpack_alignment,
	get_max_texture_size, get_max_anisotropy, get_texture_memory_budget, bind_image_texture, convert_internal_texture_format, texture_barrier,
	get_framebuffer_texture_formats, create_framebuffer, delete_framebuffer, bind_framebuffer,
	add_render_target, create_renderbuffer, delete_renderbuffer, init_renderbuffer, blit_framebuffers, set_draw_buffers,
	create_pixel_read_buffer, create_color_buffer_reader,
	builder_obsolete, reset_builder,
	build_combiner, build_combiner, load_shaders_storage,
	open_combiner_journal, close_shaders_storage, depth_fog_shader, texrect_draw_shader,
	texrect_clear_shader, texrect_copy_shader, gamma_correction_shader,
	fxaa_shader,
	reset_shader_program,
	draw_triangles, draw_rects, draw_line, get_max_line_width, get_max_msaa_level, is_supported, is_error,
	is_framebuffer_error
};

const gli_context_ops *gli_vk_context_ops(void)
{
	return &vk_ops;
}

bool gli_vk_context_made(void)
{
	return g_r != NULL;
}

void *gli_vk_context_new(void)
{
	vk_context *c = (vk_context *)calloc(1, sizeof(*c));
	if (c != NULL) {
		c->clampMode = VK_CLAMP_CLIPPING;
		c->unpack = 1;
	}
	return c;
}

/* What framebuffer 0 holds goes to the frontend, as this frame's image. */
bool gliden64_vulkan_present(void)
{
	vkr_upscaler_frame frame;
	if (g_r == NULL)
		return true;
	/* (drawn on since or not: the window was not drawn, and the picture is of
	 * before) */
	if (s_again) {
		s_again = false;
		memset(&frame, 0, sizeof(frame));
		frame.again = 1;
		vkr_present_upscaled(g_r, &frame);
		return false;
	}
	/* (what is drawn by any other way is not told apart) */
	s_again = false;
	s_handed = s_next;
	memset(&s_next, 0, sizeof(s_next));
	if (gliden64_upscaler_frame(&frame))
		vkr_present_upscaled(g_r, &frame);
	else
		vkr_present(g_r);
	if (!gliden64_upscaler_active())
		vkr_writers(g_r, 0);
	return true;
}

bool gliden64_vulkan_shown_again(unsigned _texture, const int *_dst, unsigned _look, bool _drawn, bool _same)
{
	s_again = g_r != NULL && _texture != 0 && gliden64_upscaler_active()
		&& (_same || (!_drawn && s_handed.whole && s_handed.texture == _texture))
		&& s_handed.look == _look && memcmp(s_handed.dst, _dst, sizeof(s_handed.dst)) == 0;
	s_next.texture = _texture;
	s_next.look = _look;
	memcpy(s_next.dst, _dst, sizeof(s_next.dst));
	s_next.whole = _texture != 0;
	if (s_again)
		s_handed = s_next;
	return s_again;
}

void gliden64_vulkan_shown_none(void)
{
	s_again = g_r != NULL;
}

void gliden64_vulkan_presented_size(unsigned *_width, unsigned *_height)
{
	*_width = *_height = 0;
	if (g_r != NULL)
		vkr_presented_size(g_r, _width, _height);
}

/* The buffer the VI shows, and where the window has it */
void gliden64_vulkan_shown(unsigned _address, unsigned _width, unsigned _size,
	unsigned _height, float _scale, const int *_src, const int *_dst, unsigned _texture)
{
	float map[4];
	if (!gliden64_upscaler_active() || _src[2] == _src[0] || _src[3] == _src[1])
		return;
	map[0] = (float)(_dst[2] - _dst[0]) / (float)(_src[2] - _src[0]);
	map[1] = (float)(_dst[3] - _dst[1]) / (float)(_src[3] - _src[1]);
	map[2] = (float)_dst[0] - (float)_src[0] * map[0];
	map[3] = (float)_dst[1] - (float)_src[1] * map[1];
	gliden64_upscaler_shown(_address, _width, (int)_size - 1, _width, _height, _scale, map, _texture);
}
