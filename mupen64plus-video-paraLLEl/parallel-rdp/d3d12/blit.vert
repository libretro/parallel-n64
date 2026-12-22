#version 450
/* vkCmdBlitImage on D3D12, which has no scaled copy: a triangle over the
 * destination's rectangle (the viewport), reading the source's rectangle.
 * SPIR-V in vk_on_d3d12_shaders.h (tools/gen_upscaler_shaders.py). */

layout(location = 0) out vec2 vUV;

layout(push_constant) uniform Registers
{
    /* the source's rectangle in its image: size, then where it begins */
    vec4 rect;
} registers;

void main()
{
    if (gl_VertexIndex == 0)
        gl_Position = vec4(-1.0, -1.0, 0.0, 1.0);
    else if (gl_VertexIndex == 1)
        gl_Position = vec4(-1.0, +3.0, 0.0, 1.0);
    else
        gl_Position = vec4(+3.0, -1.0, 0.0, 1.0);

    vUV = (gl_Position.xy * 0.5 + 0.5) * registers.rect.xy + registers.rect.zw;
}
