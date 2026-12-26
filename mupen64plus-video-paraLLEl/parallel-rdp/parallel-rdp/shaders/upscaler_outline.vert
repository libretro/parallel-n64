#version 450
/* The motion vector pass: a primitive of the frame, an instance, where it
 * was drawn, in pixels of the render size, and how far its pixels moved, in
 * render pixels, from where they are to where they were; and the attribute
 * planes of the primitive and of the one it was, which say where each of
 * its pixels was. Twelve vertices: its outline of six points as a fan from
 * the first. */
layout(location = 0) in vec4 aX;
layout(location = 1) in vec4 aY;
layout(location = 2) in vec4 aZ;
/* x and y of the last two points, */
layout(location = 3) in vec4 aLast;
/* their depths, and the renderer's name for the primitive as a writer of
 * pixels: its low and high 16 bits */
layout(location = 4) in vec4 aLastName;
/* over x, y and 1 */
layout(location = 5) in vec3 aMotionX;
layout(location = 6) in vec3 aMotionY;
layout(location = 7) in vec3 aPlaneA0;
layout(location = 8) in vec3 aPlaneA1;
layout(location = 9) in vec3 aPlaneAW;
layout(location = 10) in vec3 aPlaneB0;
layout(location = 11) in vec3 aPlaneB1;
layout(location = 12) in vec3 aPlaneBW;
layout(location = 0) out vec2 vMotion;
layout(location = 1) flat out vec3 vPlaneA0;
layout(location = 2) flat out vec3 vPlaneA1;
layout(location = 3) flat out vec3 vPlaneAW;
layout(location = 4) flat out vec3 vPlaneB0;
layout(location = 5) flat out vec3 vPlaneB1;
layout(location = 6) flat out vec3 vPlaneBW;
layout(location = 7) flat out vec2 vWriter;

layout(push_constant, std430) uniform Registers
{
	vec2 inv_resolution;
	/* less than 0: what is under all of them, a triangle over the whole
	 * image that stands still (upscaler_writer.frag) */
	float translucent;
} registers;

void main()
{
	if (registers.translucent < -0.5)
	{
		/* (behind all of them, or, less still, in front: a black bar) */
		gl_Position = vec4(float(gl_VertexIndex & 1) * 4.0 - 1.0, float(gl_VertexIndex >> 1) * 4.0 - 1.0,
				registers.translucent < -1.5 ? 0.0 : 1.0, 1.0);
		vMotion = vec2(0.0);
		vPlaneA0 = vPlaneA1 = vPlaneAW = vPlaneB0 = vPlaneB1 = vPlaneBW = vec3(0.0);
		vWriter = vec2(0.0);
		return;
	}
	int triangle = gl_VertexIndex / 3;
	int corner = gl_VertexIndex - triangle * 3;
	int point = corner == 0 ? 0 : triangle + corner;
	vec3 at;
	if (point == 0)
		at = vec3(aX.x, aY.x, aZ.x);
	else if (point == 1)
		at = vec3(aX.y, aY.y, aZ.y);
	else if (point == 2)
		at = vec3(aX.z, aY.z, aZ.z);
	else if (point == 3)
		at = vec3(aX.w, aY.w, aZ.w);
	else if (point == 4)
		at = vec3(aLast.xz, aLastName.x);
	else
		at = vec3(aLast.yw, aLastName.y);
	gl_Position = vec4(at.xy * registers.inv_resolution * 2.0 - 1.0, at.z, 1.0);
	at.z = 1.0;
	vMotion = vec2(dot(aMotionX, at), dot(aMotionY, at));
	vPlaneA0 = aPlaneA0;
	vPlaneA1 = aPlaneA1;
	vPlaneAW = aPlaneAW;
	vPlaneB0 = aPlaneB0;
	vPlaneB1 = aPlaneB1;
	vPlaneBW = aPlaneBW;
	vWriter = aLastName.zw;
}
