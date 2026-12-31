#ifndef IMAGE_TARGET_H
#define IMAGE_TARGET_H

/* Drawing to a texture in place of the picture (Graphics/RDP/rdp_images.h), by
 * GL and by the renderer on Vulkan. To be included after the plugin's GL header,
 * and once more after vk_renderer.h for its part. C89. */
#include <retro_inline.h>

/* What follows is drawn to @tex, of @w by @h, and a depth of its own; @made is
 * what that takes, made the first time. @tex 0: the picture. */
static INLINE void image_target_gl(GLuint tex, GLsizei w, GLsizei h, unsigned made[2])
{
   GLuint fbo = 0, depth = 0;

   if (!tex || made[0])
   {
      glBindFramebuffer(GL_FRAMEBUFFER, tex ? made[0] : 0);
      return;
   }
   glGenFramebuffers(1, &fbo);
   glGenRenderbuffers(1, &depth);
   glBindRenderbuffer(GL_RENDERBUFFER, depth);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, w, h);
   glBindRenderbuffer(GL_RENDERBUFFER, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
   made[0] = fbo;
   made[1] = depth;
}

static INLINE void image_target_gl_delete(unsigned made[2])
{
   GLuint fbo = made[0], depth = made[1];

   if (fbo)
      glDeleteFramebuffers(1, &fbo);
   if (depth)
      glDeleteRenderbuffers(1, &depth);
   made[0] = made[1] = 0;
}

/* The picture's alpha is no one's, an image's beside it is what is drawn from
 * it: that of all that is in a pixel, whatever its color is of */
static INLINE void image_target_alpha(GLenum src, GLenum dst, GLenum *src_alpha, GLenum *dst_alpha)
{
   const int one = src == GL_ZERO || dst == GL_ZERO;
   *src_alpha = one ? src : GL_ONE;
   *dst_alpha = one ? dst : GL_ONE_MINUS_SRC_ALPHA;
}

#endif

#if defined(VK_RENDERER_H) && !defined(IMAGE_TARGET_VK_H)
#define IMAGE_TARGET_VK_H
/* @tex the renderer's handle, 0 for the picture, which is drawn to by @picture */
static INLINE void image_target_vk(vkr_renderer *r, unsigned tex, unsigned picture, unsigned w, unsigned h, unsigned made[2])
{
   if (tex && !made[0])
   {
      const unsigned fbo = vkr_fbo_new(r), depth = vkr_texture_new(r);
      if (!fbo || !depth)
         return;
      vkr_texture_init(r, depth, VKR_FMT_DEPTH, 1, w, h, 0, 1, NULL, 0);
      vkr_fbo_color(r, fbo, tex);
      vkr_fbo_depth(r, fbo, depth);
      made[0] = fbo;
      made[1] = depth;
   }
   vkr_fbo_bind(r, 1, 1, tex ? made[0] : picture);
}

static INLINE void image_target_vk_delete(vkr_renderer *r, unsigned made[2])
{
   if (made[0])
      vkr_fbo_delete(r, made[0]);
   if (made[1])
      vkr_texture_delete(r, made[1]);
   made[0] = made[1] = 0;
}
#endif
