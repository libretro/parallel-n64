#version 450
#extension GL_EXT_samplerless_texture_functions : require
/* The depth an upscaler is given, of the one the pass drew, over the image:
 * how far it is in steps, sixteen a doubling. An upscaler takes the motion of
 * the nearest of the pixels around, for the edges of things; on a floor that
 * is always the row below's, which goes faster. On one step none is nearer.
 * (upscaler_outline.vert, told that it is what is under all of them) */
layout(location = 0) out float FragDepth;
layout(set = 0, binding = 1) uniform texture2D uDepth;

void main()
{
	/* 1 less the depth is as one over how far it is: rounded to the four
	 * highest bits of its mantissa. What is as far as can be stays there. */
	float away = 1.0 - texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).x;
	FragDepth = 1.0 - uintBitsToFloat((floatBitsToUint(max(away, 0.0)) + 0x40000u) & 0xfff80000u);
}
