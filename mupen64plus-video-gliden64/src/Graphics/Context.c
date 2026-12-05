/* GLideN64's graphics context: the backend picked, started and stopped
 * (gli_context.h). C89. */
#include "gli_context.h"
#include "VulkanContext/vk_device.h"

gli_context gli_ctx;

bool gli_context_init(void)
{
	bool * const features[GLI_FEATURE_COUNT] = {
		&gli_ctx.multisampling,
		&gli_ctx.blitFramebuffer,
		&gli_ctx.weakBlitFramebuffer,
		&gli_ctx.depthFramebufferTextures,
		&gli_ctx.shaderProgramBinary,
		&gli_ctx.imageTextures,
		&gli_ctx.integerTextures,
		&gli_ctx.clipControl,
		&gli_ctx.framebufferFetch,
		&gli_ctx.textureBarrier,
		&gli_ctx.dualSourceBlending
	};
	u32 i;

	/* a backend left running is freed, as replacing it did */
	if (gli_ctx.impl != NULL)
		gli_ctx.ops->free_impl(gli_ctx.impl);

	if (gliden64_vulkan_enabled()) {
		gli_ctx.ops = gli_vk_context_ops();
		gli_ctx.impl = gli_vk_context_new();
	} else {
		gli_ctx.ops = gli_gl_context_ops();
		gli_ctx.impl = gli_gl_context_new();
	}
	gli_ctx.drawFramebuffer = GLI_BT_DRAW_FRAMEBUFFER;
	gli_ctx.readFramebuffer = GLI_BT_READ_FRAMEBUFFER;
	gli_ctx.ops->init(gli_ctx.impl);
	if (gliden64_vulkan_enabled() && !gli_vk_context_made()) {
		gli_context_destroy();
		return false;
	}

	{
		static const gli_fb_formats unset = GLI_FB_FORMATS_DEFAULT;
		gli_ctx.formats = unset;
		gli_ctx.ops->getFramebufferTextureFormats(gli_ctx.impl, &gli_ctx.formats);
	}

	for (i = 0; i < GLI_FEATURE_COUNT; i++)
		*features[i] = gli_ctx.ops->isSupported(gli_ctx.impl, i);
	return true;
}

void gli_context_destroy(void)
{
	gli_ctx.ops->destroy(gli_ctx.impl);
	gli_ctx.ops->free_impl(gli_ctx.impl);
	gli_ctx.impl = NULL;
}
