#version 450
/* vkCmdBlitImage on D3D12 (blit.vert): the source through the sampler the
 * blit's filter names. */

layout(location = 0) in vec2 vUV;
layout(set = 0, binding = 0) uniform sampler2D uSource;
layout(location = 0) out vec4 FragColor;

void main()
{
    FragColor = textureLod(uSource, vUV, 0.0);
}
