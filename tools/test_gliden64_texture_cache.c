/* test_gliden64_texture_cache -- GLideN64's texture cache, against a backend
 * that records what it is asked.
 *
 * The cache was a C++ singleton (Textures.cpp); it is C now (Textures.c).
 * Its frame buffer textures come from fixed slots, last freed first taken,
 * each made of no state but its GPU texture; destroying the cache deletes
 * the GPU texture of every slot in use and no other. A tile's texture is
 * found by its key: the same key twice makes one texture, and a key again
 * after another finds its own, with no new GPU texture. Sampling hands the
 * backend the tile's unit and the sampler's filters and wraps in GL's
 * numbers, anisotropy only on triangles, and a multisampled frame buffer
 * texture on its own units with no sampler state. A background past the
 * decode scratch goes up in strips through it, even with its image read back
 * for a dump, and is not dumped: nothing is allocated for it. With the
 * cache full, a texture of the shape the evicted one had is uploaded into
 * its storage, not given new storage; one of another shape is.
 *
 *   ./test_gliden64_texture_cache
 */
#include <stdio.h>
#include <string.h>

#include "gli_textures.h"
#include "gli_tex.h"
#include "gli_texdecode.h"
#include "Graphics/gli_context.h"
#include "Config.h"
#include "N64.h"
#include "gDP.h"
#include "gSP.h"
#include "GLideNHQ/Ext_TxFilter.h"

static int failures;

static void check(int _ok, const char *_what)
{
	if (!_ok) {
		printf("FAIL: %s\n", _what);
		failures++;
	}
}

/* ---- what the cache reads ---- */

Config gliden64Config;
gDPInfo gDP;
gSPInfo gSP;
u8 *RDRAM;
gli_context gli_ctx;

static int triangles;
static u64 tileCrc;
static gli_tex_sampler sampler;
static u32 activatedFb;
static u32 tileWidth = 8;
static u32 tileHeight = 4;

void CRC_Init(void) {}
bool gli_TFH_is_inited(void) { return 0; }
bool gli_combiner_uses_lod(void) { return 0; }
bool gli_drawer_is_triangle(void) { return triangles != 0; }
void gli_fb_activate_texture(u32 _t, u32 _address) { (void)_t; (void)_address; activatedFb++; }
void gli_fb_activate_texture_bg(u32 _t, u32 _address) { (void)_t; (void)_address; activatedFb++; }
int gli_tex_filter_skips(void) { return 0; }

static const gli_tex_format format16 = { NULL, NULL, GLI_TEXT_5551, GLI_TEXF_RGB5A1, GLI_TEXT_U8, GLI_TEXF_RGBA8, GLI_TEXF_RGB5A1, 0, 0 };
const gli_tex_format *gli_tex_format_get(u32 tlut, u32 size, u32 format) { (void)tlut; (void)size; (void)format; return &format16; }
void gli_tex_decode_tmem(const struct gli_tex *t, const gli_tex_format *f, int out32, u32 tlut, u16 line, int yuv_raw, void *dst)
{ (void)t; (void)f; (void)out32; (void)tlut; (void)line; (void)dst; }
void gli_tex_decode_bg(const struct gli_tex *t, const gli_tex_format *f, int out32, u32 address, u32 bpl, void *dst)
{ (void)t; (void)f; (void)out32; (void)address; (void)bpl; (void)dst; }
void gli_tex_decode_bg_rows(const struct gli_tex *t, const gli_tex_format *f, int out32, u32 address, u32 bpl, u32 y, u32 rows, void *dst)
{ (void)t; (void)f; (void)out32; (void)address; (void)bpl; (void)y; (void)rows; (void)dst; }
u16 *gli_tex_depth_to_half(u16 *buf, u32 n) { (void)n; return buf; }
void gli_tex_tile_sizes(u32 _t, gli_tile_sizes *_s, struct gDPTile *_l)
{
	(void)_t; (void)_l;
	memset(_s, 0, sizeof(*_s));
	_s->width = _s->realWidth = tileWidth;
	_s->height = _s->realHeight = tileHeight;
}
void gli_tex_from_tile(struct gli_tex *_tex, const struct gDPTile *_tile, const gli_tile_sizes *_s)
{
	(void)_tile;
	_tex->width = _tex->realWidth = (u16)_s->width;
	_tex->height = _tex->realHeight = (u16)_s->height;
}
u8 gli_tex_max_level(const struct gli_tex *_tex, u32 _tile) { (void)_tex; (void)_tile; return 0; }
u32 gli_tex_mip_step(struct gli_tex *_tex, u32 _l, u16 *_line, u32 _s) { (void)_tex; (void)_l; (void)_line; (void)_s; return 0; }
u64 gli_tex_crc(u32 _t, const gli_tile_sizes *_s) { (void)_t; (void)_s; return tileCrc; }
static u64 bgCrc;
static u32 dumps, hashes;
u64 gli_tex_bg_crc(void) { ++hashes; return bgCrc; }
void gli_tex_from_bg(struct gli_tex *_tex)
{
	_tex->width = _tex->realWidth = gSP.bgImage.width;
	_tex->height = _tex->realHeight = gSP.bgImage.height;
	_tex->format = gSP.bgImage.format;
	_tex->size = gSP.bgImage.size;
}
void gli_tex_sampler_get(const struct gli_tex *_tex, int _lod, gli_tex_sampler *_s) { (void)_tex; (void)_lod; *_s = sampler; }
u32 gli_tex_reverse_dxt(u32 val, u32 lrs, u32 width, u32 size) { (void)lrs; (void)width; (void)size; return val; }

boolean txfilter_filter(uint8 *src, int w, int h, uint16 f, uint64 c, GHQTexInfo *i)
{ (void)src; (void)w; (void)h; (void)f; (void)c; (void)i; return 0; }
boolean txfilter_hirestex(uint64 c, uint64 r, uint16 *p, GHQTexInfo *i) { (void)c; (void)r; (void)p; (void)i; return 0; }
uint64 txfilter_checksum(uint8 *s, int w, int h, int z, int r, uint8 *p) { (void)s; (void)w; (void)h; (void)z; (void)r; (void)p; return 0; }
boolean txfilter_dmptx(uint8 *s, int w, int h, int r, uint16 g, uint16 n, uint64 c)
{ (void)s; (void)w; (void)h; (void)r; (void)g; (void)n; (void)c; dumps++; return 0; }

/* ---- the backend ---- */

static u32 nextName = 1;
static u32 created, deleted, inits, updates;
static u32 deletedNames[4096];
static gli_tex_parameters lastParams;
static gli_init_texture_params lastInit;
static u32 setParams;
static u8 scratch[64];

static u32 fake_create(void *_i, u32 _target) { (void)_i; (void)_target; created++; return nextName++; }
static void fake_delete(void *_i, u32 _name) { (void)_i; deletedNames[deleted & 4095] = _name; deleted++; }
static void fake_init(void *_i, const gli_init_texture_params *_p) { (void)_i; lastInit = *_p; inits++; }
static void fake_update(void *_i, const gli_update_texture_params *_p) { (void)_i; (void)_p; updates++; }
static void *fake_lend(void *_i, size_t _bytes) { (void)_i; return _bytes <= sizeof(scratch) ? scratch : NULL; }
static void fake_set(void *_i, const gli_tex_parameters *_p) { (void)_i; lastParams = *_p; setParams++; }
static void fake_bind(void *_i, const gli_bind_texture_params *_p) { (void)_i; (void)_p; }
static void fake_unpack(void *_i, s32 _a) { (void)_i; (void)_a; }
static s32 fake_get_unpack(const void *_i) { (void)_i; return 4; }
static u32 fake_convert(const void *_i, u32 _f) { (void)_i; return _f; }
static bool fake_error(const void *_i) { (void)_i; return 0; }
static u64 budgetHave;
static u64 fake_budget(const void *_i) { (void)_i; return budgetHave; }

static gli_context_ops ops;

static void reset_backend(void)
{
	memset(&ops, 0, sizeof(ops));
	ops.createTexture = fake_create;
	ops.deleteTexture = fake_delete;
	ops.init2DTexture = fake_init;
	ops.update2DTexture = fake_update;
	ops.lendTextureData = fake_lend;
	ops.setTextureParameters = fake_set;
	ops.bindTexture = fake_bind;
	ops.setTextureUnpackAlignment = fake_unpack;
	ops.getTextureUnpackAlignment = fake_get_unpack;
	ops.convertInternalTextureFormat = fake_convert;
	ops.isError = fake_error;
	ops.getTextureMemoryBudget = fake_budget;
	gli_ctx.ops = &ops;
	{
		static const gli_fb_formats unset = GLI_FB_FORMATS_DEFAULT;
		gli_ctx.formats = unset;
	}
	gli_fb_formats_gl(&gli_ctx.formats, GLI_FB_GL, 0);
}

static int is_clean(const gli_tex *_tex)
{
	gli_tex blank;
	memset(&blank, 0, sizeof(blank));
	blank.name = _tex->name;
	return memcmp(&blank, _tex, sizeof(blank)) == 0;
}

static void test_fb_slots(void)
{
	gli_tex *a, *b, *c, *again;
	u32 i, liveBefore, names[3];
	int found;

	gli_textures_init();
	check(created == 1 && inits == 1, "init makes the dummy texture");
	check(lastInit.width == 2 && lastInit.height == 2 && lastInit.data != NULL &&
		lastInit.format == GLI_CF_RGBA && lastInit.internalFormat == GLI_ICF_RGBA8, "the dummy is 2x2 RGBA8 with data");
	check(setParams == 2 && lastParams.textureUnitIndex == GLI_TU_TEX1 &&
		lastParams.minFilter == GLI_TP_FILTER_NEAREST && lastParams.magFilter == GLI_TP_FILTER_NEAREST,
		"init samples the dummy on both units, nearest");
	check(gli_texture_current[0] == NULL && gli_texture_current[1] == NULL, "init leaves no current texture");

	a = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	b = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	check(a != NULL && b != NULL && a != b && a->name != b->name, "frame buffer textures are distinct");
	check(is_clean(a) && a->name != 0, "a frame buffer texture is its GPU texture and no state");
	a->width = 320;
	a->frameBufferTexture = GLI_TEX_FB_ONE_SAMPLE;
	gli_textures_remove_fb(a);
	check(deleted == 1 && deletedNames[0] != 0, "removing deletes its GPU texture");
	again = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	check(again == a, "the slot freed last is taken first");
	check(is_clean(again), "a slot taken again keeps no state");

	c = gli_textures_add_fb(GLI_TT_TEXTURE_2D_MULTISAMPLE);
	names[0] = b->name;
	names[1] = c->name;
	names[2] = again->name;
	liveBefore = deleted;
	gli_textures_destroy();
	/* the dummy, again, b and c */
	check(deleted - liveBefore == 4, "destroying deletes every slot in use, once");
	found = 0;
	for (i = liveBefore; i < deleted; ++i)
		found += deletedNames[i] == names[0] || deletedNames[i] == names[1] || deletedNames[i] == names[2];
	check(found == 3, "destroying deletes the slots' own GPU textures");
}

static void test_tiles(void)
{
	static gDPTile tile, other;
	gli_tex *first, *second;
	u32 createdBefore;

	gli_textures_init();
	memset(&tile, 0, sizeof(tile));
	memset(&other, 0, sizeof(other));
	gSP.textureTile[0] = &tile;
	gSP.textureTile[1] = &other;
	gDP.loadTile = &other;
	sampler.minFilter = GLI_TF_LINEAR_MIP_NEAREST;
	sampler.magFilter = GLI_TF_LINEAR;
	sampler.wrapS = GLI_WRAP_MIRRORED_REPEAT;
	sampler.wrapT = GLI_WRAP_CLAMP_TO_EDGE;
	sampler.maxLevel = 3;
	config.texture.maxAnisotropyF = 8.0f;

	createdBefore = created;
	tileCrc = 0x1234;
	triangles = 1;
	gli_textures_update(0);
	first = gli_texture_current[0];
	check(first != NULL && first->crc == 0x1234 && created == createdBefore + 1, "a new key makes one texture");
	check(lastInit.handle == first->name && lastInit.width == 8 && lastInit.height == 4 &&
		lastInit.textureUnitIndex == GLI_TU_TEX0 && lastInit.mutableStorage, "the texture is loaded on its tile's unit");
	check(lastParams.handle == first->name && lastParams.target == GLI_TT_TEXTURE_2D &&
		lastParams.textureUnitIndex == GLI_TU_TEX0, "it is sampled on its tile's unit");
	check(lastParams.minFilter == GLI_TP_FILTER_LINEAR_MIPMAP_NEAREST && lastParams.magFilter == GLI_TP_FILTER_LINEAR,
		"the sampler's filters, in GL's numbers");
	check(lastParams.wrapS == GLI_TP_WRAP_MIRRORED_REPEAT && lastParams.wrapT == GLI_TP_WRAP_CLAMP_TO_EDGE,
		"the sampler's wraps, in GL's numbers");
	check(lastParams.maxMipmapLevel == 3, "the sampler's last level");
	check(lastParams.maxAnisotropy == 8.0f, "anisotropy on triangles");

	gli_textures_update(0);
	check(created == createdBefore + 1 && gli_texture_current[0] == first, "the same key again makes nothing");

	tileCrc = 0x5678;
	triangles = 0;
	gli_textures_update(0);
	second = gli_texture_current[0];
	check(second != first && second->crc == 0x5678 && created == createdBefore + 2, "another key makes another");
	check(!(lastParams.maxAnisotropy > 0.0f), "no anisotropy off triangles");

	tileCrc = 0x1234;
	gli_textures_update(0);
	check(gli_texture_current[0] == first && created == createdBefore + 2, "the first key again finds its own");

	/* the same key at another size is dropped; its slot is taken again
	 * with the GPU texture it had */
	{
		const u32 name = first->name;
		gli_textures_activate(0, second);
		tileWidth = 16;
		gli_textures_update(0);
		check(gli_texture_current[0]->width == 16 && gli_texture_current[0]->name == name &&
			created == createdBefore + 2, "a dropped texture's GPU texture is used again");
		tileWidth = 8;
	}

	tileCrc = 0x9abc;
	gli_textures_update(1);
	check(gli_texture_current[1] != NULL && gli_texture_current[1]->crc == 0x9abc &&
		lastParams.textureUnitIndex == GLI_TU_TEX1 && lastInit.textureUnitIndex == GLI_TU_TEX1,
		"tile 1's texture is loaded and sampled on its unit");

	tile.textureMode = TEXTUREMODE_FRAMEBUFFER;
	gli_textures_update(0);
	check(activatedFb == 1, "a frame buffer tile goes to the frame buffer");
	tile.textureMode = 0;

	{
		gli_tex *ms = gli_textures_add_fb(GLI_TT_TEXTURE_2D_MULTISAMPLE);
		ms->frameBufferTexture = GLI_TEX_FB_MULTI_SAMPLE;
		config.video.multisampling = 4;
		gli_textures_activate(1, ms);
		check(lastParams.target == GLI_TT_TEXTURE_2D_MULTISAMPLE && lastParams.textureUnitIndex == GLI_TU_MSTEX1 &&
			lastParams.minFilter == GLI_PARAM_INVALID && lastParams.wrapS == GLI_PARAM_INVALID,
			"a multisampled texture: its own units, no sampler state");
		check(gli_texture_current[1] == ms, "the texture activated is the tile's");
		config.video.multisampling = 0;
	}

	{
		static const u16 zlut[4] = { 0 };
		gli_tex *lut = gli_tex_lut_create(2, 2, GLI_TEX_UNIT_ZLUT, zlut);
		check(lastInit.internalFormat == GLI_ICF_R16UI && lastInit.format == GLI_CF_RED_INTEGER &&
			lastInit.dataType == GLI_DT_UNSIGNED_SHORT, "a LUT takes the backend's LUT format");
		check(lastParams.textureUnitIndex == GLI_TU_ZLUTTex && lastParams.wrapS == GLI_TP_WRAP_CLAMP_TO_EDGE,
			"the depth LUT on its unit, clamped");
		check(lut->textureBytes == 2 * 2 * 2 && lut->frameBufferTexture == GLI_TEX_FB_ONE_SAMPLE, "a LUT's size and kind");
	}

	gli_textures_destroy();
	check(gli_texture_current[0] == NULL && gli_texture_current[1] == NULL, "destroying leaves no current texture");
}

static void test_background(void)
{
	static gDPTile tile;
	gli_textures_init();
	memset(&tile, 0, sizeof(tile));
	tile.textureMode = TEXTUREMODE_BGIMAGE;
	gSP.textureTile[0] = &tile;
	gSP.bgImage.format = 0;
	gSP.bgImage.size = 2;
	/* read back for a dump: the decode is not lent */
	config.textureFilter.txHiresEnable = 1;
	config.textureFilter.txDump = 1;

	/* 320x240 at 16 bits: whole, in the scratch, and dumped */
	gSP.bgImage.hashed = 0;
	gSP.bgImage.width = 320;
	gSP.bgImage.height = 240;
	bgCrc = 0x1111;
	dumps = updates = 0;
	gli_textures_update(0);
	check(gli_texture_current[0] != NULL && gli_texture_current[0]->crc == 0x1111, "a background is cached");
	check(dumps == 1 && updates == 0 && lastInit.data != NULL && lastInit.width == 320,
		"a background in the scratch is loaded whole and dumped");
	/* its next piece: hashed no more, but with its own clamps */
	hashes = dumps = 0;
	gSP.bgImage.clampS = gSP.bgImage.clampT = 1;
	gli_textures_update(0);
	check(hashes == 0 && dumps == 0 && gli_texture_current[0]->crc == 0x1111, "a background's next piece is of the same texture");
	check(gli_texture_current[0]->clampS == 1 && gli_texture_current[0]->clampT == 1, "clamped as this piece is");
	gSP.bgImage.hashed = 0;
	gli_textures_update(0);
	check(hashes == 1 && dumps == 0, "the next background is hashed");

	/* 2048x1024 at 16 bits is 4 MB, the scratch exactly; 2048x2048 is past it */
	gSP.bgImage.hashed = 0;
	gSP.bgImage.width = 2048;
	gSP.bgImage.height = 2048;
	bgCrc = 0x2222;
	dumps = updates = 0;
	gli_textures_update(0);
	check(gli_texture_current[0] != NULL && gli_texture_current[0]->crc == 0x2222, "a big background is cached");
	check(lastInit.data == NULL && lastInit.width == 2048 && lastInit.height == 2048,
		"a background past the scratch: its storage made, no data");
	check(updates == 2 && dumps == 0, "then filled in strips through the scratch, not dumped");

	config.textureFilter.txHiresEnable = 0;
	config.textureFilter.txDump = 0;
	gli_textures_destroy();
}

/* the cache's capacity, as Textures.c has it */
#define CACHE_SLOTS 8000

static void test_eviction(void)
{
	static gDPTile tile, other;
	u32 i, initsBefore, updatesBefore, createdBefore;
	gli_textures_init();
	memset(&tile, 0, sizeof(tile));
	memset(&other, 0, sizeof(other));
	gSP.textureTile[0] = &tile;
	gSP.textureTile[1] = &other;
	gDP.loadTile = &other;
	tileWidth = 8;
	for (i = 0; i < CACHE_SLOTS; ++i) {
		tileCrc = 0x10000 + i;
		gli_textures_update(0);
	}
	initsBefore = inits;
	updatesBefore = updates;
	createdBefore = created;

	tileCrc = 0x10000 + CACHE_SLOTS;
	gli_textures_update(0);
	check(gli_texture_current[0] != NULL && gli_texture_current[0]->crc == tileCrc, "the cache full, a new key evicts");
	check(inits == initsBefore && updates == updatesBefore + 1 && created == createdBefore,
		"of the evicted one's shape: uploaded into its storage, nothing made");

	tileWidth = 16;
	tileCrc = 0x10000 + CACHE_SLOTS + 1;
	gli_textures_update(0);
	check(inits == initsBefore + 1 && updates == updatesBefore + 1 && created == createdBefore &&
		lastInit.width == 16, "of another shape: its storage made again");

	tileWidth = 8;
	tileCrc = 0x10000 + CACHE_SLOTS + 2;
	gli_textures_update(0);
	check(inits == initsBefore + 1 && updates == updatesBefore + 2, "and the next of the old shape uploaded again");
	gli_textures_destroy();
}

/* storage of @_w x @_h, @_msaa samples, for frame buffer texture @_tex */
static bool fb_storage(gli_tex *_tex, u32 _w, u32 _h, u32 _msaa)
{
	gli_init_texture_params params = GLI_INIT_TEXTURE_PARAMS_DEFAULT;
	params.width = _w;
	params.height = _h;
	params.msaaLevel = _msaa;
	params.internalFormat = GLI_ICF_RGBA8;
	params.format = GLI_CF_RGBA;
	params.dataType = GLI_DT_UNSIGNED_BYTE;
	return gli_textures_fb_storage(_tex, &params);
}

static int was_deleted(u32 _from, u32 _name)
{
	u32 i;
	for (i = _from; i < deleted; ++i)
		if (deletedNames[i & 4095] == _name)
			return 1;
	return 0;
}

static void test_fb_reuse(void)
{
	gli_tex *a, *b, *c, *t[20];
	u32 aName, fresh, cName, i, initsBefore, deletedBefore;
	gli_init_texture_params withData = GLI_INIT_TEXTURE_PARAMS_DEFAULT;
	static const u32 pixels[4] = { 0 };

	gli_textures_init();
	a = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	initsBefore = inits;
	check(!fb_storage(a, 640, 480, 0) && inits == initsBefore + 1 && lastInit.handle == a->name,
		"a fresh texture with nothing let go: storage made");
	aName = a->name;
	deletedBefore = deleted;
	gli_textures_activate(1, a);
	gli_textures_remove_fb(a);
	check(deleted == deletedBefore, "let go: its texture kept, not deleted");
	check(gli_texture_current[1] == NULL && lastParams.textureUnitIndex == GLI_TU_TEX1 && lastParams.handle != aName,
		"and no longer sampled: its unit given the dummy");

	b = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	fresh = b->name;
	initsBefore = inits;
	check(fb_storage(b, 640, 480, 0) && inits == initsBefore && b->name == aName &&
		deleted == deletedBefore + 1 && deletedNames[deletedBefore & 4095] == fresh,
		"the next of its shape takes it, no storage made; the fresh name deleted");

	c = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	check(!fb_storage(c, 320, 240, 0) && inits == initsBefore + 1, "another size: storage made");
	cName = c->name;
	gli_textures_remove_fb(c);
	c = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	check(!fb_storage(c, 320, 240, 4) && inits == initsBefore + 2 && c->name != cName,
		"the same size multisampled is another shape");
	gli_textures_remove_fb(c);
	c = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	check(fb_storage(c, 320, 240, 4) && inits == initsBefore + 2, "and is kept as its own");

	/* storage made again for a texture that has some: recorded anew */
	check(!fb_storage(c, 128, 128, 0) && inits == initsBefore + 3, "storage given again: made");
	gli_textures_remove_fb(c);
	gli_textures_remove_fb(b);
	deletedBefore = deleted;
	gli_textures_fb_flush();
	check(deleted == deletedBefore + 3 && was_deleted(deletedBefore, aName) && was_deleted(deletedBefore, cName),
		"flushed: every kept texture deleted");
	a = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	initsBefore = inits;
	check(!fb_storage(a, 640, 480, 0) && inits == initsBefore + 1, "nothing kept after");
	gli_textures_remove_fb(a);
	gli_textures_fb_flush();

	/* a texture given data is not a render target: deleted when let go */
	a = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	withData.width = 2;
	withData.height = 2;
	withData.data = pixels;
	check(!gli_textures_fb_storage(a, &withData) && lastInit.data == pixels, "with data: made");
	deletedBefore = deleted;
	aName = a->name;
	gli_textures_remove_fb(a);
	check(deleted == deletedBefore + 1 && deletedNames[deletedBefore & 4095] == aName, "and deleted when let go");
	a = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	aName = a->name;
	deletedBefore = deleted;
	gli_textures_remove_fb(a);
	check(deleted == deletedBefore + 1, "one never given storage: deleted");

	/* only so many kept: the oldest goes */
	for (i = 0; i < 17; ++i) {
		t[i] = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
		(void)fb_storage(t[i], 16 + i, 16, 0);
	}
	aName = t[0]->name;
	deletedBefore = deleted;
	for (i = 0; i < 17; ++i)
		gli_textures_remove_fb(t[i]);
	check(deleted == deletedBefore + 1 && deletedNames[deletedBefore & 4095] == aName, "16 kept: the oldest deleted for the 17th");
	gli_textures_fb_flush();

	/* and so many bytes */
	a = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	(void)fb_storage(a, 4096, 4096, 0);
	aName = a->name;
	b = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	(void)fb_storage(b, 4096, 4097, 0);
	cName = b->name;
	c = gli_textures_add_fb(GLI_TT_TEXTURE_2D);
	(void)fb_storage(c, 8, 8, 0);
	fresh = c->name;
	deletedBefore = deleted;
	gli_textures_remove_fb(a);
	check(deleted == deletedBefore, "64 MB kept");
	gli_textures_remove_fb(b);
	check(deleted == deletedBefore + 1 && deletedNames[deletedBefore & 4095] == cName, "one past 64 MB: deleted");
	gli_textures_remove_fb(c);
	check(deleted == deletedBefore + 2 && deletedNames[(deletedBefore + 1) & 4095] == aName, "the oldest goes for what is past the bytes");

	/* destroyed with the cache */
	deletedBefore = deleted;
	gli_textures_destroy();
	check(was_deleted(deletedBefore, fresh), "destroying deletes what is kept");
}

/* @_count tile textures of keys from @_key loaded on unit 0 */
static void load_tiles(u64 _key, u32 _count)
{
	u32 i;
	for (i = 0; i < _count; ++i) {
		tileCrc = _key + i;
		gli_textures_update(0);
	}
}

static void test_budget(void)
{
	static gDPTile tile, other;
	const u64 mb = 1024 * 1024;
	u32 per, fit, deletedBefore, createdBefore, firstName, secondName;
	gli_tex *first;

	memset(&tile, 0, sizeof(tile));
	memset(&other, 0, sizeof(other));
	gSP.textureTile[0] = &tile;
	gSP.textureTile[1] = &other;
	gDP.loadTile = &other;
	tileWidth = 1024;
	tileHeight = 1024;

	/* half of what is free: 64 MB */
	budgetHave = 128 * mb;
	gli_textures_init();
	deletedBefore = deleted;
	load_tiles(0x20000, 1);
	first = gli_texture_current[0];
	firstName = first->name;
	per = lastInit.width * lastInit.height *
		(lastInit.internalFormat == GLI_ICF_RGB5_A1 || lastInit.internalFormat == GLI_ICF_RGBA4 ? 2 : 4);
	fit = (u32)(64 * mb / per);
	load_tiles(0x20001, 1);
	secondName = gli_texture_current[0]->name;
	load_tiles(0x20002, fit - 2);
	check(deleted == deletedBefore, "textures up to the budget all kept");

	/* the oldest is bound on the other unit: kept, the next oldest goes */
	gli_texture_current[1] = first;
	load_tiles(0x20000 + fit, 1);
	check(deleted == deletedBefore + 1 && was_deleted(deletedBefore, secondName) && first->name == firstName,
		"past the budget the oldest not bound has its storage deleted");
	gli_texture_current[1] = NULL;

	createdBefore = created;
	load_tiles(0x20001, 1);
	check(created == createdBefore + 1, "and coming back it is made again");
	gli_textures_destroy();

	/* a budget unknown: 512 MB */
	budgetHave = 0;
	gli_textures_init();
	deletedBefore = deleted;
	load_tiles(0x30000, fit + 1);
	check(deleted == deletedBefore, "no budget said: a fixed one, past this");
	gli_textures_destroy();

	/* a budget too small: 64 MB still */
	budgetHave = 16 * mb;
	gli_textures_init();
	deletedBefore = deleted;
	load_tiles(0x40000, fit);
	check(deleted == deletedBefore, "a small budget raised to the least");
	load_tiles(0x40000 + fit, 1);
	check(deleted == deletedBefore + 1, "and kept to it");
	gli_textures_destroy();

	/* destroy forgets the bytes */
	budgetHave = 128 * mb;
	gli_textures_init();
	deletedBefore = deleted;
	load_tiles(0x50000, fit);
	check(deleted == deletedBefore, "the bytes start again after destroy");
	gli_textures_destroy();

	budgetHave = 0;
	tileWidth = 8;
	tileHeight = 4;
}

int main(void)
{
	reset_backend();
	test_fb_slots();
	test_tiles();
	test_background();
	test_eviction();
	test_fb_reuse();
	test_budget();
	if (failures) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("texture cache: ok\n");
	return 0;
}
