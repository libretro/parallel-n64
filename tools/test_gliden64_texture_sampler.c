/* GLideN64's sampler for a texture (src/TextureSizes.c,
 * gli_tex_sampler_get). Built by `make check-core`. C89. Exit status 0 on
 * pass.
 *
 * Who filters: the combiner's shader, which reads the texture as it is, or,
 * for one drawn with levels of detail, the GPU by its sampler. With 3-point
 * filtering the shader does that too, but only where it goes by the levels:
 * with LOD emulation off it reads the texture once, and nobody filtered it.
 * GoldenEye's textures were then squares.
 */
#include <stdio.h>
#include <string.h>

#include "Types.h"
#include "N64.h"
#include "GBI.h"
#include "RDP.h"
#include "RSP.h"
#include "gDP.h"
#include "gSP.h"
#include "CRC.h"
#include "Config.h"
#include "gli_texdecode.h"
#include "gli_tex.h"

/* ---- what the file links to and this test does not go through ---- */
u8 *RDRAM;
u64 TMEM[512];
u32 RDRAMSize;
RDPInfo RDP;
RSPInfo RSP;
gDPInfo gDP;
gSPInfo gSP;
const MicrocodeInfo *gli_GBI;
Config gliden64Config;
u64 CRC_Calculate(u64 crc, const void *buffer, u32 count) { (void)buffer; (void)count; return crc; }
const gli_tex_format *gli_tex_format_get(u32 tlut, u32 size, u32 format)
{ (void)tlut; (void)size; (void)format; return NULL; }

static unsigned failures;

static void sampler(u32 bilinear, u32 lod, u32 filter, int by_lod, u8 levels, u32 want_min, u32 want_mag)
{
	struct gli_tex tex;
	gli_tex_sampler s;
	memset(&tex, 0, sizeof(tex));
	memset(&s, 0xff, sizeof(s));
	tex.max_level = levels;
	config.texture.bilinearMode = bilinear;
	config.generalEmulation.enableLOD = lod;
	gDP.otherMode.textureFilter = filter;
	gli_tex_sampler_get(&tex, by_lod, &s);
	if ((u32)s.minFilter != want_min || (u32)s.magFilter != want_mag) {
		printf("FAIL: %s, LOD %s, filter %u, %s: %u %u, not %u %u\n",
			bilinear == BILINEAR_3POINT ? "3-point" : "standard", lod ? "on" : "off", (unsigned)filter,
			by_lod ? "with levels" : "without", (unsigned)s.minFilter, (unsigned)s.magFilter,
			(unsigned)want_min, (unsigned)want_mag);
		++failures;
	}
}

int main(void)
{
	/* the shader filters */
	sampler(BILINEAR_STANDARD, 1, G_TF_BILERP, 0, 0, GLI_TF_NEAREST, GLI_TF_NEAREST);
	sampler(BILINEAR_3POINT, 1, G_TF_BILERP, 0, 0, GLI_TF_NEAREST, GLI_TF_NEAREST);
	/* the sampler does */
	sampler(BILINEAR_STANDARD, 1, G_TF_BILERP, 1, 3, GLI_TF_LINEAR_MIP_NEAREST, GLI_TF_LINEAR);
	sampler(BILINEAR_STANDARD, 0, G_TF_BILERP, 1, 0, GLI_TF_LINEAR, GLI_TF_LINEAR);
	/* the shader does by three points, at each level it reads */
	sampler(BILINEAR_3POINT, 1, G_TF_BILERP, 1, 3, GLI_TF_NEAREST_MIP_NEAREST, GLI_TF_NEAREST);
	/* and where it goes by none, the sampler */
	sampler(BILINEAR_3POINT, 0, G_TF_BILERP, 1, 0, GLI_TF_LINEAR, GLI_TF_LINEAR);
	/* the game wants none */
	sampler(BILINEAR_STANDARD, 1, G_TF_POINT, 1, 3, GLI_TF_NEAREST_MIP_NEAREST, GLI_TF_NEAREST);
	sampler(BILINEAR_3POINT, 0, G_TF_POINT, 1, 0, GLI_TF_NEAREST, GLI_TF_NEAREST);
	if (failures) {
		printf("test_gliden64_texture_sampler: %u failure(s)\n", failures);
		return 1;
	}
	printf("test_gliden64_texture_sampler: ok\n");
	return 0;
}
