/* The renderer's functions, for vkr_dispatch.c: VKR_FN for those that
 * return a value, VKR_PROC for the rest; (name, return type, parameters,
 * arguments, the argument that names the backend: the renderer, or the
 * readback). C89. */

#define VKR_API(VKR_FN, VKR_PROC) \
   VKR_PROC(destroy, (vkr_renderer *r), (r), r) \
   VKR_FN(destroy_taking_cache, void*, (vkr_renderer *r, size_t *size, int *changed), (r, size, changed), r) \
   VKR_FN(get_caps, const vkr_caps*, (const vkr_renderer *r), (r), r) \
   VKR_PROC(set_window, (vkr_renderer *r, unsigned w, unsigned h), (r, w, h), r) \
   VKR_PROC(reserve, (vkr_renderer *r, uint64_t textures, uint64_t colors, uint64_t depths), (r, textures, colors, depths), r) \
   VKR_FN(blocks_grown, unsigned, (const vkr_renderer *r), (r), r) \
   VKR_PROC(present, (vkr_renderer *r), (r), r) \
   VKR_PROC(presented_size, (const vkr_renderer *r, unsigned *w, unsigned *h), (r, w, h), r) \
   VKR_FN(upscaler_init, int, (vkr_renderer *r), (r), r) \
   VKR_PROC(present_upscaled, (vkr_renderer *r, const vkr_upscaler_frame *u), (r, u), r) \
   VKR_PROC(jitter, (vkr_renderer *r, float x, float y), (r, x, y), r) \
   VKR_FN(writers, int, (vkr_renderer *r, int on), (r, on), r) \
   VKR_PROC(writer, (vkr_renderer *r, unsigned name), (r, name), r) \
   VKR_PROC(get_viewport, (const vkr_renderer *r, float *xywh), (r, xywh), r) \
   VKR_FN(draw_fbo, unsigned, (const vkr_renderer *r), (r), r) \
   VKR_FN(draw_state, unsigned, (const vkr_renderer *r, int *cull), (r, cull), r) \
   VKR_PROC(enable, (vkr_renderer *r, int cap, int on), (r, cap, on), r) \
   VKR_FN(is_enabled, int, (const vkr_renderer *r, int cap), (r, cap), r) \
   VKR_PROC(set_clamp, (vkr_renderer *r, int depth_clamp, int clip), (r, depth_clamp, clip), r) \
   VKR_PROC(cull, (vkr_renderer *r, int mode), (r, mode), r) \
   VKR_PROC(depth_write, (vkr_renderer *r, int on), (r, on), r) \
   VKR_PROC(depth_compare, (vkr_renderer *r, int cmp), (r, cmp), r) \
   VKR_PROC(viewport, (vkr_renderer *r, int x, int y, int w, int h), (r, x, y, w, h), r) \
   VKR_PROC(scissor, (vkr_renderer *r, int x, int y, int w, int h), (r, x, y, w, h), r) \
   VKR_PROC(blend, (vkr_renderer *r, int src, int dst, int src_a, int dst_a), (r, src, dst, src_a, dst_a), r) \
   VKR_PROC(blend_color, (vkr_renderer *r, float cr, float g, float b, float a), (r, cr, g, b, a), r) \
   VKR_PROC(polygon_offset, (vkr_renderer *r, float factor, float units), (r, factor, units), r) \
   VKR_PROC(clear_color, (vkr_renderer *r, float cr, float g, float b, float a), (r, cr, g, b, a), r) \
   VKR_PROC(clear_depth, (vkr_renderer *r, float depth), (r, depth), r) \
   VKR_PROC(clear_masked, (vkr_renderer *r, const float *rgba, int depth, float z), (r, rgba, depth, z), r) \
   VKR_PROC(color_mask, (vkr_renderer *r, int rgb, int alpha), (r, rgb, alpha), r) \
   VKR_FN(texture_new, unsigned, (vkr_renderer *r), (r), r) \
   VKR_PROC(texture_delete, (vkr_renderer *r, unsigned h), (r, h), r) \
   VKR_PROC(texture_init, (vkr_renderer *r, unsigned h, int fmt, unsigned samples, unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes), (r, h, fmt, samples, w, hgt, level, levels, data, data_bytes), r) \
   VKR_PROC(texture_stock, (vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count), (r, fmt, samples, w, h, count), r) \
   VKR_PROC(on_shape_made, (vkr_renderer *r, vkr_shape_made_t cb, void *ctx), (r, cb, ctx), r) \
   VKR_PROC(framebuffer_stock, (vkr_renderer *r, unsigned w, unsigned h), (r, w, h), r) \
   VKR_FN(texture_lend, void*, (vkr_renderer *r, size_t bytes), (r, bytes), r) \
   VKR_PROC(texture_update, (vkr_renderer *r, unsigned h, unsigned level, unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes), (r, h, level, x, y, w, hgt, data, data_bytes), r) \
   VKR_PROC(texture_params, (vkr_renderer *r, unsigned h, int mag, int min, int mip_linear, int wrap_s, int wrap_t, float max_lod, float anisotropy), (r, h, mag, min, mip_linear, wrap_s, wrap_t, max_lod, anisotropy), r) \
   VKR_PROC(bind, (vkr_renderer *r, unsigned unit, unsigned h), (r, unit, h), r) \
   VKR_PROC(bind_image, (vkr_renderer *r, unsigned unit, unsigned h), (r, unit, h), r) \
   VKR_FN(fbo_new, unsigned, (vkr_renderer *r), (r), r) \
   VKR_PROC(fbo_delete, (vkr_renderer *r, unsigned h), (r, h), r) \
   VKR_PROC(fbo_bind, (vkr_renderer *r, int read, int draw, unsigned h), (r, read, draw, h), r) \
   VKR_PROC(fbo_color, (vkr_renderer *r, unsigned fbo, unsigned tex), (r, fbo, tex), r) \
   VKR_PROC(fbo_depth, (vkr_renderer *r, unsigned fbo, unsigned tex), (r, fbo, tex), r) \
   VKR_FN(blit, int, (vkr_renderer *r, unsigned read, unsigned draw, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, int color, int depth, int linear), (r, read, draw, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, color, depth, linear), r) \
   VKR_FN(readback_new, vkr_readback*, (vkr_renderer *r, size_t bytes), (r, bytes), r) \
   VKR_PROC(readback_delete, (vkr_renderer *r, vkr_readback *rb), (r, rb), r) \
   VKR_PROC(readback_fbo, (vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth), (r, rb, x, y, w, hgt, depth), r) \
   VKR_PROC(readback_tex, (vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt), (r, rb, tex, x, y, w, hgt), r) \
   VKR_FN(readback_ready, int, (vkr_renderer *r, vkr_readback *rb, int wait), (r, rb, wait), r) \
   VKR_FN(readback_data, const void*, (vkr_readback *rb), (rb), rb) \
   VKR_FN(combiner_new, vkr_program*, (vkr_renderer *r, const vkr_combiner_desc *desc, int rect), (r, desc, rect), r) \
   VKR_FN(special_new, vkr_program*, (vkr_renderer *r, int vs_kind, int fs_kind), (r, vs_kind, fs_kind), r) \
   VKR_PROC(program_delete, (vkr_renderer *r, vkr_program *p), (r, p), r) \
   VKR_PROC(use, (vkr_renderer *r, vkr_program *p), (r, p), r) \
   VKR_PROC(values, (vkr_renderer *r, vkr_program *p, const CombinerValues *v), (r, p, v), r) \
   VKR_PROC(special_params, (vkr_renderer *r, vkr_program *p, float a, float b, float c, float d), (r, p, a, b, c, d), r) \
   VKR_FN(client_new, vkr_program*, (vkr_renderer *r, const vkr_client_desc *desc), (r, desc), r) \
   VKR_PROC(client_prewarm, (vkr_renderer *r, vkr_program *p), (r, p), r) \
   VKR_PROC(client_prewarm_wait, (vkr_renderer *r), (r), r) \
   VKR_FN(client_prewarm_ahead, int, (vkr_renderer *r, vkr_program *p), (r, p), r) \
   VKR_PROC(client_prewarm_ahead_wait_for_test, (vkr_renderer *r), (r), r) \
   VKR_PROC(client_push, (vkr_renderer *r, vkr_program *p, const int ops[16], int flags, const float special[4]), (r, p, ops, flags, special), r) \
   VKR_PROC(values_raw, (vkr_renderer *r, vkr_program *p, const void *v, size_t bytes), (r, p, v, bytes), r) \
   VKR_FN(tri_reserve, vkr_tri_vertex*, (vkr_renderer *r, unsigned count), (r, count), r) \
   VKR_FN(rect_reserve, vkr_rect_vertex*, (vkr_renderer *r, unsigned count), (r, count), r) \
   VKR_FN(index_reserve, uint16_t*, (vkr_renderer *r, unsigned count), (r, count), r) \
   VKR_FN(vertex_reserve, void*, (vkr_renderer *r, unsigned count, size_t stride), (r, count, stride), r) \
   VKR_FN(vertex_open, void*, (vkr_renderer *r, unsigned count, size_t stride), (r, count, stride), r) \
   VKR_PROC(vertex_close, (vkr_renderer *r, size_t used), (r, used), r) \
   VKR_PROC(draw_tris, (vkr_renderer *r, int topology, unsigned vertices, unsigned indices), (r, topology, vertices, indices), r) \
   VKR_PROC(draw_rects, (vkr_renderer *r, int topology, unsigned vertices), (r, topology, vertices), r) \
   VKR_PROC(draw_line, (vkr_renderer *r, unsigned vertices, float width), (r, vertices, width), r)
