#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_samplerless_texture_functions : require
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
 * 256 more for one that shows what was not in the frame before, 512 for
 * one in front of the scene and 1024 for each level of its fading */
layout(location = 7) flat in vec2 vWriter;
layout(location = 0) out vec2 FragMotion;
/* The mask, but what upscaler_seen.frag has of it, in even levels up to
 * 230 (upscaler_motion.h): that where the frame before has nothing of what
 * is seen, and an upscaler goes by this frame. Where the pixel was, the frame before may have
 * had something mixed over it that is gone now, smoke or a flame, or a
 * letter's shadow: that went into the history too, and what the mask was
 * there it is here, for this one frame: one level more, which makes it odd,
 * says that it is from there and goes no further. A level of 2, too little to
 * be one, is what is in front of the scene: the history of what comes out from
 * behind a score or a map is the score's. */
layout(location = 1) out float FragTranslucent;

layout(push_constant, std430) uniform Registers
{
	vec2 inv_resolution;
	float translucent;
	/* 1: uBefore is the mask of the frame before; 2: and that is this one,
	 * shown again, whose mask it keeps */
	float before;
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
	/* what the frame before had its scene in: left, top, right, bottom */
	layout(offset = 48) vec4 view;
} registers;

/* The renderer's upscaled RDRAM buffer, which has, after RDRAM, a word
 * for each pixel of the image: the low 24 bits of the name of the
 * primitive that last wrote its colour, and how much is seen there of
 * translucent ones that did not (memory_interfacing.h) */
layout(set = 0, binding = 0, std430) readonly buffer Writers
{
	uint data[];
} writers;

layout(set = 0, binding = 1) uniform texture2D uBefore;

#include "upscaler_motion.h"
#include "upscaler_uncovered.h"

void main()
{
	upscaler_slope = fwidth(gl_FragCoord.z);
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
	/* less than 0: what is under all of them, drawn before them and
	 * whoever wrote the pixel. Those nothing else is drawn on, of a flat
	 * rectangle, have its motion, none, and its mask. */
	else if (registers.translucent > -0.5 && mine != writer)
		discard;
	vec2 motion = upscaler_motion();
	uint novelty = uint(vWriter.y) >> 8u;
	bool front = (novelty & 2u) != 0u;
	bool mixed = (word >> 24u) >= UPSCALER_MIXED;
	/* (what fades is another colour than its history) */
	float mask = max(front ? 2.0 : 0.0, float(novelty >> 2u) * UPSCALER_FADE);
	if (registers.before > 1.5)
		mask = texelFetch(uBefore, ivec2(gl_FragCoord.xy), 0).x * 255.0;
	else if ((novelty & 1u) != 0u)
		mask = UPSCALER_NEW;
	else if (registers.before > 0.5 && registers.translucent < 0.5
			&& ((word >> 24u) == 0u || registers.translucent > -0.5))
	{
		/* (something faint over the writer does not give it a history) */
		vec2 was = gl_FragCoord.xy + motion;
		/* What comes out from under a black bar was not in the frame
		 * before, and the bar goes no further than this one: it is odd. */
		if (upscaler_in_view(gl_FragCoord.xy) && !upscaler_in_view(was))
			mask = UPSCALER_NO_HISTORY;
		else
		{
			vec2 part = was * registers.inv_resolution;
			if (part.x >= 0.0 && part.y >= 0.0 && part.x < 1.0 && part.y < 1.0)
			{
				uint level = uint(texelFetch(uBefore, ivec2(was), 0).x * 255.0 + 0.5);
				if (level == 2u)
				{
					/* (what stands still by its edge is behind it and
					 * beside it in turns, as the frames are jittered) */
					if (!front && max(abs(motion.x), abs(motion.y)) >= 0.5)
						mask = UPSCALER_NO_HISTORY;
				}
				else if (level != 0u && (level & 1u) == 0u)
					mask = max(mask, mixed ? max(float(upscaler_less(level)) - 1.0, 0.0) : float(level + 1u));
				/* what comes out from behind anything else has none either */
				if (!front && upscaler_uncovered(was, motion))
					mask = UPSCALER_NO_HISTORY;
			}
		}
	}
	if (mixed)
		mask = min(mask, UPSCALER_NEW);
	FragMotion = motion;
	FragTranslucent = mask / 255.0;
}
