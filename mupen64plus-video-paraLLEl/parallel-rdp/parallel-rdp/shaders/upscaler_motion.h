/* How far the pixel a motion pass fragment is at moved, in render pixels,
 * from where it is to where it was: what upscaler_motion.frag and
 * upscaler_writer.frag both write. The including shader declares the
 * varyings and the registers (origin, farthest). */
#ifndef UPSCALER_MOTION_H_
#define UPSCALER_MOTION_H_

/* The mask's highest levels, of 255: what is new, and, odd for being of this
 * one frame, what has no history. FSR takes the mask as its reactive one,
 * which is to end at 0.9: at 1 it shows this frame alone, whose edges the
 * jitter moves, and what stands still there shimmers. */
#define UPSCALER_NEW 230.0
#define UPSCALER_NO_HISTORY 231.0
/* How much has to be mixed over a pixel, of 255, for the frame before's mask
 * to be told of as less: by a quarter each time, for its colour is of now. It
 * is odd, but where what is mixed moves apart (upscaler_seen.frag): that is as
 * much of its history as well, and one level more would hide it from the next
 * frame. */
#define UPSCALER_MIXED 26u
uint upscaler_less(uint level)
{
	uint less = (level & 1u) == 0u ? level * 3u / 8u * 2u : 0u;
	return less < 4u ? 0u : less;
}
/* and what a level of a thing that fades has of it (rdp_upscaler_vertex_t) */
#define UPSCALER_FADE 14.0

/* and how much nearer it was there, as one over how far away: the planes' w
 * says (upscaler_planes_near) */
float upscaler_was_near = 1.0;

vec2 upscaler_motion()
{
	vec2 motion = vMotion;
	if (vPlaneAW != vec3(0.0))
	{
		/* The pixel was where the primitive before, planes A + D, gave
		 * the attributes over w it has here, u and v: on the two lines
		 * (A + D - u AW - u DW) . x' = 0. With x' = x + d and
		 * (A - u AW) . x = 0 that is a 2x2 system in d, exact in it,
		 * and only the differences D carry the motion. */
		vec3 x = vec3(gl_FragCoord.xy - registers.origin, 1.0);
		float w = dot(vPlaneAW, x);
		if (w != 0.0)
		{
			float u = dot(vPlaneA0, x) / w;
			float v = dot(vPlaneA1, x) / w;
			vec3 l0 = vPlaneA0 + vPlaneD0 - u * (vPlaneAW + vPlaneDW);
			vec3 l1 = vPlaneA1 + vPlaneD1 - v * (vPlaneAW + vPlaneDW);
			float r0 = dot(vPlaneD0 - u * vPlaneDW, x);
			float r1 = dot(vPlaneD1 - v * vPlaneDW, x);
			float det = l0.x * l1.y - l0.y * l1.x;
			if (det != 0.0)
			{
				vec2 d = vec2(r1 * l0.y - r0 * l1.y, r0 * l1.x - r1 * l0.x) / det;
				if (abs(d.x) <= registers.farthest && abs(d.y) <= registers.farthest)
					motion = d;
			}
			upscaler_was_near = clamp(dot(vPlaneAW + vPlaneDW, x + vec3(motion, 0.0)) / w, 0.5, 2.0);
		}
	}
	return motion;
}

#endif
