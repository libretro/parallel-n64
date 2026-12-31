#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_samplerless_texture_functions : require
/* The upscaler's mask, by each of the primitives that are blended over
 * what is behind them, drawn with the largest kept. One motion is all a
 * pixel has, and what is seen there through or over another thing is only
 * where that says if the two move alike: a glass and the wall behind it
 * do while the view turns. So how much of the pixel is mixed counts by how
 * far apart they moved, and all of it where the frame before has nothing
 * of the one that is drawn, or, of a pixel's writer, had what hid it, or did
 * not have it in view: a floor's alpha may be dithered, and is not all. */
layout(location = 0) in vec2 vMotion;
layout(location = 1) flat in vec3 vPlaneA0;
layout(location = 2) flat in vec3 vPlaneA1;
layout(location = 3) flat in vec3 vPlaneAW;
layout(location = 4) flat in vec3 vPlaneD0;
layout(location = 5) flat in vec3 vPlaneD1;
layout(location = 6) flat in vec3 vPlaneDW;
/* as upscaler_writer.frag has them */
layout(location = 7) flat in vec2 vWriter;
layout(location = 0) out float FragSeen;

layout(push_constant, std430) uniform Registers
{
	vec2 inv_resolution;
	/* 1: there is a frame before; 2: a frame shown again, whose mask is kept: uBehind is that instead
	 * (upscaler_writer.frag) */
	layout(offset = 12) float before;
	layout(offset = 16) vec2 origin;
	layout(offset = 24) float farthest;
	layout(offset = 32) ivec2 image;
	layout(offset = 40) uint writer_offset;
	layout(offset = 44) uint writer_stride;
	layout(offset = 48) vec4 view;
} registers;

layout(set = 0, binding = 0, std430) readonly buffer Writers
{
	uint data[];
} writers;
/* of what writes its pixels whole */
layout(set = 0, binding = 1) uniform texture2D uBehind;

/* the mask of the frame before */
layout(set = 0, binding = 3) uniform texture2D uBefore;

#include "upscaler_motion.h"
#include "upscaler_uncovered.h"

void main()
{
	upscaler_slope = fwidth(gl_FragCoord.z);
	ivec2 pixel = ivec2(gl_FragCoord.xy);
	if (registers.before > 1.5)
	{
		FragSeen = texelFetch(uBehind, pixel, 0).x;
		return;
	}
	ivec2 at = pixel + registers.image;
	uint word = writers.data[registers.writer_offset + uint(at.y) * registers.writer_stride + uint(at.x)];
	uint mine = (uint(vWriter.x) | (uint(vWriter.y) << 16u)) & 0xffffffu;
	float seen = float(word >> 24u) / 255.0;
	/* (its pixel's writer, new: all of it is) */
	bool fresh = ((uint(vWriter.y) >> 8u) & 1u) != 0u;
	bool own = mine == (word & 0xffffffu);
	if (fresh && own)
		seen = 1.0;
	/* what fades is another colour than its history, as much as it is seen */
	float fade = float(uint(vWriter.y) >> 10u) * (UPSCALER_FADE / 255.0) * (own ? 1.0 : seen);
	bool hidden = false;
	if (registers.before > 0.5 && mine == (word & 0xffffffu))
	{
		vec2 motion = upscaler_motion();
		vec2 was = gl_FragCoord.xy + motion;
		if ((upscaler_in_view(gl_FragCoord.xy) && !upscaler_in_view(was)) || upscaler_uncovered(was, motion))
			hidden = true;
	}
	/* most are hidden, or whole */
	if (seen == 0.0 && fade == 0.0 && !hidden)
		discard;
	if (!fresh)
	{
		/* (a twentieth of a pixel is nothing, a quarter is all) */
		vec2 apart = abs(upscaler_motion() - texelFetch(uBehind, pixel, 0).xy);
		seen *= clamp(max(apart.x, apart.y) * 5.0 - 0.25, 0.0, 1.0);
	}
	seen = max(seen, fade);
	/* (even, and not 2: upscaler_writer.frag) */
	uint level = min(uint(seen * 127.0 + 0.5), uint(UPSCALER_NEW * 0.5));
	level = level < 2u ? 0u : level * 2u;
	if (registers.before > 0.5 && level >= UPSCALER_MIXED)
	{
		vec2 was = gl_FragCoord.xy + (own ? upscaler_motion() : texelFetch(uBehind, pixel, 0).xy);
		if (all(greaterThanEqual(was, vec2(0.0))) && all(lessThan(was * registers.inv_resolution, vec2(1.0))))
		{
			/* (but where it is far more than is mixed here, for that
			 * alone is what the next frame has of it) */
			uint less = upscaler_less(uint(texelFetch(uBefore, ivec2(was), 0).x * 255.0 + 0.5));
			if (less <= level * 2u)
				level = max(level, less);
		}
	}
	FragSeen = float(level) / 255.0;
	/* (for this one frame: odd, but for what is mixed with it, which is told
	 * of in the next) */
	if (hidden)
		FragSeen = (level >= UPSCALER_MIXED ? UPSCALER_NEW : UPSCALER_NO_HISTORY) / 255.0;
}
