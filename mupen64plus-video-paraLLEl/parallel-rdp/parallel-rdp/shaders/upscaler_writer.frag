#version 450
#extension GL_GOOGLE_include_directive : require
/* The motion vector pass again, for the pixels each primitive wrote:
 * a primitive covers pixels it did not write (texels its alpha cut out,
 * pixels that failed a test), and those keep the motion and depth of
 * the primitive that did write them. A fragment is drawn only where the
 * renderer has its primitive as the pixel's writer.
 *
 * One that may be seen through is a pixel's writer where it is most of it,
 * and is drawn too where it is a good part of what is seen and none is the
 * writer: a cloud over a cleared sky has its own motion. */
layout(location = 0) in vec2 vMotion;
layout(location = 1) flat in vec3 vPlaneA0;
layout(location = 2) flat in vec3 vPlaneA1;
layout(location = 3) flat in vec3 vPlaneAW;
layout(location = 4) flat in vec3 vPlaneD0;
layout(location = 5) flat in vec3 vPlaneD1;
layout(location = 6) flat in vec3 vPlaneDW;
/* the low 16 bits of the primitive's name as a writer, and the high 8, with
 * 256 more for one that shows what was not in the frame before */
layout(location = 7) flat in vec2 vWriter;
layout(location = 0) out vec2 FragMotion;
/* 1 where the frame before has nothing of what is seen: an upscaler goes by
 * this frame there (upscaler_seen.frag has the rest of its mask) */
layout(location = 1) out float FragTranslucent;

layout(push_constant, std430) uniform Registers
{
	layout(offset = 8) float translucent;
	/* the pixel the planes are from: the centre, jittered */
	layout(offset = 16) vec2 origin;
	/* farther than this, in pixels, nothing is the same thing */
	layout(offset = 24) float farthest;
	/* where the frame's first pixel is in its colour image, in render
	 * pixels, and the image's plane of writers: where it begins in the
	 * buffer, in words, and the pixels of a line */
	layout(offset = 32) ivec2 image;
	layout(offset = 40) uint writer_offset;
	layout(offset = 44) uint writer_stride;
} registers;

/* The renderer's upscaled RDRAM buffer, which has, after RDRAM, a word
 * for each pixel of the image: the low 24 bits of the name of the
 * primitive that last wrote its colour, and how much is seen there of
 * translucent ones that did not (memory_interfacing.h) */
layout(set = 0, binding = 0, std430) readonly buffer Writers
{
	uint data[];
} writers;

#include "upscaler_motion.h"

void main()
{
	ivec2 at = ivec2(gl_FragCoord.xy) + registers.image;
	uint word = writers.data[registers.writer_offset + uint(at.y) * registers.writer_stride + uint(at.x)];
	uint writer = word & 0xffffffu;
	uint mine = (uint(vWriter.x) | (uint(vWriter.y) << 16u)) & 0xffffffu;
	if (registers.translucent > 0.5)
	{
		/* one that may be seen through, over what none wrote */
		if (mine != writer && (writer != 0u || (word >> 24u) < 128u))
			discard;
	}
	else if (mine != writer)
		discard;
	FragMotion = upscaler_motion();
	FragTranslucent = vWriter.y >= 256.0 ? 1.0 : 0.0;
}
