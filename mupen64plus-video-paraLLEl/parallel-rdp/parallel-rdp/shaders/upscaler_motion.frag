#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec2 vMotion;
layout(location = 1) flat in vec3 vPlaneA0;
layout(location = 2) flat in vec3 vPlaneA1;
layout(location = 3) flat in vec3 vPlaneAW;
layout(location = 4) flat in vec3 vPlaneD0;
layout(location = 5) flat in vec3 vPlaneD1;
layout(location = 6) flat in vec3 vPlaneDW;
layout(location = 0) out vec2 FragMotion;
/* 1 where a translucent primitive is the last drawn */
layout(location = 1) out float FragTranslucent;

layout(push_constant, std430) uniform Registers
{
	layout(offset = 8) float translucent;
	/* the pixel the planes are from: the centre, jittered */
	layout(offset = 16) vec2 origin;
	/* farther than this, in pixels, nothing is the same thing */
	layout(offset = 24) float farthest;
} registers;

#include "upscaler_motion.h"

void main()
{
	FragMotion = upscaler_motion();
	FragTranslucent = min(registers.translucent, UPSCALER_NEW / 255.0);
}
