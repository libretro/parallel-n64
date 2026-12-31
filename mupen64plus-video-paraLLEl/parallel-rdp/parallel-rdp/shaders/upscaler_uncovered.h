/* What the frame before had where a pixel was (upscaler_writer.frag and
 * upscaler_seen.frag, whose registers have inv_resolution and view) */
/* the depth of the frame before */
layout(set = 0, binding = 2) uniform texture2D uDepthBefore;

/* Whether that is in what the frame before had its scene in (registers.view).
 * What comes out from under a black bar, or in from beside the image, was not
 * in the frame before. */
bool upscaler_in_view(vec2 at)
{
	return at.x >= registers.view.x && at.y >= registers.view.y
		&& at.x <= registers.view.z && at.y <= registers.view.w;
}

/* How far the depth goes on in a pixel, which main has to begin with: the
 * frame before was jittered another way, and its pixel is the nearest. A
 * floor seen along itself is another twentieth away in a quarter of one. */
float upscaler_slope = 0.0;

/* Whether that was nearer than this was, by more than that and a twentieth (upscaler_motion.h,
 * included before, and asked for the motion first). What has no depth but the nearest is told of by the
 * mask: there it is as @front says. */
bool upscaler_nearer(vec2 at, bool front)
{
	vec2 inside = clamp(at, vec2(0.5), vec2(1.0) / registers.inv_resolution - vec2(0.5));
	float depth = texelFetch(uDepthBefore, ivec2(inside), 0).x;
	if (depth <= 0.0)
		return front;
	return 1.0 - depth > ((1.0 - gl_FragCoord.z) * 1.05 + upscaler_slope) * upscaler_was_near + 0.00002;
}

/* What comes out from behind something has no history: that is of what hid
 * it. By the edge of what stands still a pixel is one and the other in turns,
 * as the frames are jittered: there it has to have been well behind. (or
 * between that and what is in front of the scene, a score, whose own edge
 * hides no more than the score does) */
bool upscaler_uncovered(vec2 was, vec2 motion)
{
	bool moved = max(abs(motion.x), abs(motion.y)) >= 0.5;
	/* (what moves came out from what is in front of the scene as well, if
	 * it is not there itself: a title that is blended is known by its
	 * depth alone, its level in the mask is how much is seen through it) */
	if (!upscaler_nearer(was, moved && gl_FragCoord.z > 0.0))
		return false;
	if (moved)
		return true;
	return upscaler_nearer(was + vec2(1.0, 0.0), true) && upscaler_nearer(was - vec2(1.0, 0.0), true)
		&& upscaler_nearer(was + vec2(0.0, 1.0), true) && upscaler_nearer(was - vec2(0.0, 1.0), true);
}
