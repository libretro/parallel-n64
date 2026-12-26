#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_samplerless_texture_functions : require
/* The mask of what stands beside something nearer. An upscaler takes the
 * motion of the nearest of the pixels around, for the edges of things: beside
 * a score, or under a black bar, the scene goes with what stands still. What
 * the frame before had there is then not this pixel's history, unless it was
 * as far away. Drawn over the image after all else, the largest kept.
 * (upscaler_outline.vert, told that it is what is under all of them) */
layout(location = 0) out float FragTranslucent;
/* how far it is, as it is handed over (upscaler_steps.frag); the motion; and
 * the depth of the frame before */
layout(set = 0, binding = 1) uniform texture2D uSteps;
layout(set = 0, binding = 2) uniform texture2D uDepthBefore;
layout(set = 0, binding = 3) uniform texture2D uMotion;

layout(push_constant, std430) uniform Registers
{
	vec2 inv_resolution;
} registers;

/* the same level as the header's others (upscaler_motion.h) */
#define UPSCALER_NO_HISTORY 231.0

/* over a step, and what the view goes on in a frame */
#define UPSCALER_AS_FAR 1.1

float nearest;
ivec2 whose;

void look(vec2 aside)
{
	ivec2 there = ivec2(clamp(gl_FragCoord.xy + aside, vec2(0.5), vec2(1.0) / registers.inv_resolution - vec2(0.5)));
	float depth = texelFetch(uSteps, there, 0).x;
	if (depth < nearest)
	{
		nearest = depth;
		whose = there;
	}
}

void main()
{
	ivec2 here = ivec2(gl_FragCoord.xy);
	float depth = texelFetch(uSteps, here, 0).x;

	FragTranslucent = 0.0;
	nearest = depth;
	whose = here;
	look(vec2(1, 0));
	look(vec2(0, 1));
	look(vec2(0, -1));
	look(vec2(-1, 0));
	look(vec2(-1, 1));
	look(vec2(1, 1));
	look(vec2(-1, -1));
	look(vec2(1, -1));
	if (nearest < depth)
	{
		vec2 motion = texelFetch(uMotion, whose, 0).xy;
		vec2 apart = abs(motion - texelFetch(uMotion, here, 0).xy);
		vec2 was = gl_FragCoord.xy + motion;
		if (max(apart.x, apart.y) >= 0.5 && all(greaterThanEqual(was, vec2(0.0)))
				&& all(lessThan(was * registers.inv_resolution, vec2(1.0))))
		{
			/* 1 less the depth is as one over how far it is */
			float now = 1.0 - depth;
			float then = 1.0 - texelFetch(uDepthBefore, ivec2(was), 0).x;
			if (then < 1.0 && max(now, then) > min(now, then) * UPSCALER_AS_FAR + 0.00002)
				FragTranslucent = UPSCALER_NO_HISTORY / 255.0;
		}
	}
}
