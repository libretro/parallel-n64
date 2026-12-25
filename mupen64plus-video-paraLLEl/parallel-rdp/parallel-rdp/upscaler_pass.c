/* Copyright (c) 2026 The RetroArch team
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <stddef.h>
#include <string.h>
#include "upscaler_pass.h"
#include "command_ops.h"
#include "pipeline_record.h"
#include "upscaler_shaders.h"

/* Granite is built without SPIR-V reflection: the layouts are spelt out */
granite_program_t *rdp_upscaler_color_program(granite_device_t *device)
{
	granite_resource_layout_t layout;

	memset(&layout, 0, sizeof(layout));
	layout.sets[0].storage_image_mask = 1u << 0;
	layout.sets[0].storage_buffer_mask = 1u << 1;
	layout.sets[0].sampled_texel_buffer_mask = 1u << 2;
	layout.sets[0].fp_mask = 1u << 0;
	layout.sets[0].array_size[0] = 1;
	layout.sets[0].array_size[1] = 1;
	layout.sets[0].array_size[2] = 1;
	layout.push_constant_size = 24;
	layout.spec_constant_mask = 0xf;
	return granite_program_cache_compute(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_color_comp,
				sizeof(upscaler_color_comp), &layout));
}

static granite_program_t *motion_program(granite_device_t *device)
{
	granite_resource_layout_t vert;
	granite_resource_layout_t frag;

	memset(&vert, 0, sizeof(vert));
	memset(&frag, 0, sizeof(frag));
	vert.input_mask = 0xff;
	vert.push_constant_size = 8;
	frag.output_mask = 3;
	frag.push_constant_size = 28;
	return granite_program_cache_graphics(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_motion_vert,
				sizeof(upscaler_motion_vert), &vert),
			granite_program_cache_shader(&device->program_cache, upscaler_motion_frag,
				sizeof(upscaler_motion_frag), &frag));
}

/* @seen: upscaler_seen.frag, which draws the mask alone */
static granite_program_t *writer_program(granite_device_t *device, bool seen)
{
	granite_resource_layout_t vert;
	granite_resource_layout_t frag;

	memset(&vert, 0, sizeof(vert));
	memset(&frag, 0, sizeof(frag));
	vert.input_mask = 0x1ff;
	vert.push_constant_size = 8;
	frag.output_mask = seen ? 1 : 3;
	frag.sets[0].storage_buffer_mask = 1u << 0;
	frag.sets[0].array_size[0] = 1;
	if (seen)
	{
		frag.sets[0].separate_image_mask = 1u << 1;
		frag.sets[0].fp_mask = 1u << 1;
		frag.sets[0].array_size[1] = 1;
	}
	frag.push_constant_size = 48;
	return granite_program_cache_graphics(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_writer_vert,
				sizeof(upscaler_writer_vert), &vert),
			granite_program_cache_shader(&device->program_cache, seen ? upscaler_seen_frag : upscaler_writer_frag,
				seen ? sizeof(upscaler_seen_frag) : sizeof(upscaler_writer_frag), &frag));
}

static VkFormat depth_format(granite_device_t *device)
{
	VkFormatFeatureFlags2KHR need = VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT_KHR
		| VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT_KHR;
	if (granite_image_format_is_supported(device->gpu, VK_FORMAT_D32_SFLOAT, need, VK_IMAGE_TILING_OPTIMAL,
				device->ext.supports_format_feature_flags2))
		return VK_FORMAT_D32_SFLOAT;
	return VK_FORMAT_D16_UNORM;
}

/* A 2D render target of one level; @usage 0 for the attachment and
 * transfers */
static granite_image_t *create_target(granite_device_t *device, unsigned width, unsigned height, VkFormat format,
		VkImageUsageFlags usage)
{
	const bool depth = (granite_format_aspect_mask(format) & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
	granite_image_info_t info;

	memset(&info, 0, sizeof(info));
	info.width = width;
	info.height = height;
	info.depth = 1;
	info.levels = 1;
	info.layers = 1;
	info.format = format;
	info.type = VK_IMAGE_TYPE_2D;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (usage)
		info.usage = usage | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
	else
		info.usage = (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
			| VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	return granite_device_create_image(device, &info, NULL);
}

static void set_depth_test(granite_command_buffer_t *cb, bool test, bool write)
{
	granite_pipeline_state_t *state = &cb->pipeline_state.static_state;
	if (state->state.depth_test != (unsigned)test || state->state.depth_write != (unsigned)write)
	{
		state->state.depth_test = test;
		state->state.depth_write = write;
		granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	}
}

static void set_motion_pipeline(granite_device_t *device, granite_command_buffer_t *cb)
{
	unsigned i;

	granite_cb_set_opaque_state(cb);
	cb->pipeline_state.static_state.state.cull_mode = VK_CULL_MODE_NONE;
	cb->pipeline_state.static_state.state.depth_compare = VK_COMPARE_OP_LESS_OR_EQUAL;
	granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	granite_cb_set_program(cb, motion_program(device));
	granite_cb_set_vertex_attrib(cb, 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(rdp_upscaler_vertex_t, x));
	granite_cb_set_vertex_attrib(cb, 1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(rdp_upscaler_vertex_t, motion_x));
	for (i = 0; i < 6; i++)
		granite_cb_set_vertex_attrib(cb, 2 + i, 0, VK_FORMAT_R32G32B32_SFLOAT,
				offsetof(rdp_upscaler_vertex_t, plane) + i * 3 * sizeof(float));
}

/* The pass again for the pixels each primitive wrote: whatever is there,
 * the writer's fragment replaces it. @blended: of those that may be seen
 * through, whose mask is made already */
static void set_writer_pipeline(granite_device_t *device, granite_command_buffer_t *cb, bool blended)
{
	set_motion_pipeline(device, cb);
	cb->pipeline_state.static_state.state.depth_compare = VK_COMPARE_OP_ALWAYS;
	if (blended)
		cb->pipeline_state.static_state.state.write_mask = 0xfu;
	granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	granite_cb_set_program(cb, writer_program(device, false));
	granite_cb_set_vertex_attrib(cb, 8, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(rdp_upscaler_vertex_t, writer_low));
}

/* And for the translucent primitives, drawn where they are seen over what
 * none wrote: tested against the depth the writers left, as they were
 * against the first drawing's */
static void set_after_pipeline(granite_device_t *device, granite_command_buffer_t *cb)
{
	set_motion_pipeline(device, cb);
	cb->pipeline_state.static_state.state.write_mask = 0xfu;
	granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	granite_cb_set_program(cb, writer_program(device, false));
	granite_cb_set_vertex_attrib(cb, 8, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(rdp_upscaler_vertex_t, writer_low));
}

/* The mask of those that may be seen through: the largest is kept */
static void set_seen_pipeline(granite_device_t *device, granite_command_buffer_t *cb)
{
	granite_pipeline_state_t *state = &cb->pipeline_state.static_state;
	set_motion_pipeline(device, cb);
	state->state.depth_test = 0;
	state->state.depth_write = 0;
	state->state.blend_enable = 1;
	state->state.src_color_blend = state->state.src_alpha_blend = VK_BLEND_FACTOR_ONE;
	state->state.dst_color_blend = state->state.dst_alpha_blend = VK_BLEND_FACTOR_ONE;
	state->state.color_blend_op = state->state.alpha_blend_op = VK_BLEND_OP_MAX;
	granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	granite_cb_set_program(cb, writer_program(device, true));
	granite_cb_set_vertex_attrib(cb, 8, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(rdp_upscaler_vertex_t, writer_low));
}

/* The three new targets go from no layout to being drawn to */
static void begin_targets(granite_command_buffer_t *cb, const granite_image_t *motion,
		const granite_image_t *translucent, const granite_image_t *depth)
{
	granite_cb_image_barrier(cb, motion, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
	granite_cb_image_barrier(cb, translucent, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
	granite_cb_image_barrier(cb, depth, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
			VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
			VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

static void pass_info(granite_render_pass_info_t *rp, const granite_image_t *motion,
		const granite_image_t *translucent, const granite_image_t *depth)
{
	granite_render_pass_info_init(rp);
	rp->color_attachments[0] = motion->view;
	rp->color_attachments[1] = translucent->view;
	rp->depth_stencil = depth->view;
	rp->num_color_attachments = 2;
	rp->store_attachments = 3;
	rp->op_flags = GRANITE_RENDER_PASS_OP_CLEAR_DEPTH_STENCIL_BIT | GRANITE_RENDER_PASS_OP_STORE_DEPTH_STENCIL_BIT;
}

static void seen_pass_info(granite_render_pass_info_t *rp, const granite_image_t *translucent)
{
	granite_render_pass_info_init(rp);
	rp->color_attachments[0] = translucent->view;
	rp->num_color_attachments = 1;
	rp->load_attachments = 1;
	rp->store_attachments = 1;
	rp->op_flags = 0;
}

/* The motion of what is solid, from being drawn to where the mask's
 * primitives read it, or back */
static void behind_barrier(granite_command_buffer_t *cb, const granite_image_t *motion, bool back)
{
	if (back)
		granite_cb_image_barrier(cb, motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
				VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
	else
		granite_cb_image_barrier(cb, motion, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
				VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
				VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
				VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

/* An attachment drawn to in one pass, for the next to go on with */
static void again_barrier(granite_command_buffer_t *cb, const granite_image_t *image, bool depth)
{
	const VkImageLayout layout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
		: VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	const VkPipelineStageFlags stages = depth
		? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
		: VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	const VkAccessFlags writes = depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	const VkAccessFlags reads = depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
	granite_cb_image_barrier(cb, image, layout, layout, stages, writes, stages, reads | writes);
}

void rdp_upscaler_queue_known_pipelines(granite_device_t *device, granite_command_buffer_t *cb,
		rdp_known_pipeline_fn add, void *ctx)
{
	granite_image_t *motion = create_target(device, 1, 1, VK_FORMAT_R16G16_SFLOAT, 0);
	granite_image_t *depth = create_target(device, 1, 1, depth_format(device), 0);
	granite_image_t *translucent = create_target(device, 1, 1, VK_FORMAT_R8_UNORM, 0);
	granite_render_pass_info_t rp;
	unsigned test, write;

	if (motion && depth && translucent)
	{
		begin_targets(cb, motion, translucent, depth);
		pass_info(&rp, motion, translucent, depth);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			granite_cb_allocate_vertex_data(cb, 0, sizeof(rdp_upscaler_vertex_t), sizeof(rdp_upscaler_vertex_t),
					VK_VERTEX_INPUT_RATE_VERTEX);
			set_motion_pipeline(device, cb);
			for (test = 0; test < 2; test++)
				for (write = 0; write < 2; write++)
				{
					set_depth_test(cb, test != 0, write != 0);
					add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
				}
			/* (a writer's depth is written whatever is there, or not at all) */
			for (test = 0; test < 2; test++)
			{
				set_writer_pipeline(device, cb, test != 0);
				for (write = 0; write < 2; write++)
				{
					set_depth_test(cb, write != 0, write != 0);
					add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
				}
			}
			/* (a translucent primitive writes no depth) */
			set_after_pipeline(device, cb);
			for (test = 0; test < 2; test++)
			{
				set_depth_test(cb, test != 0, false);
				add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
			}
			granite_cb_end_render_pass(cb);
		}
		again_barrier(cb, translucent, false);
		seen_pass_info(&rp, translucent);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			granite_cb_allocate_vertex_data(cb, 0, sizeof(rdp_upscaler_vertex_t), sizeof(rdp_upscaler_vertex_t),
					VK_VERTEX_INPUT_RATE_VERTEX);
			set_seen_pipeline(device, cb);
			add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
			granite_cb_end_render_pass(cb);
		}
	}

	/* (theirs until the frame they were used in comes round) */
	if (motion)
		granite_image_unref(motion);
	if (depth)
		granite_image_unref(depth);
	if (translucent)
		granite_image_unref(translucent);
}

/* Drawn to: to where the upscaler samples them */
static void end_target(granite_command_buffer_t *cb, const granite_image_t *image, bool depth)
{
	granite_cb_image_barrier(cb, image,
			depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			depth ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_SHADER_READ_BIT);
}

rdp_upscaler_vertex_t *rdp_upscaler_pass_vertices(void *cb, unsigned count)
{
	return (rdp_upscaler_vertex_t*)granite_cb_allocate_vertex_data((granite_command_buffer_t*)cb, 0,
			(VkDeviceSize)count * sizeof(rdp_upscaler_vertex_t), sizeof(rdp_upscaler_vertex_t),
			VK_VERTEX_INPUT_RATE_VERTEX);
}

void rdp_upscaler_motion_pass(granite_device_t *device, granite_command_buffer_t *cb,
		const rdp_upscaler_geometry_t *geometry, unsigned width, unsigned height,
		rdp_upscaler_targets_t *targets)
{
	rdp_upscaler_motion_pass_writers(device, cb, geometry, width, height, NULL, targets);
}

/* What every draw of a pass is recorded with, bound in that pass */
static void begin_geometry(granite_command_buffer_t *cb, const rdp_upscaler_geometry_t *geometry, unsigned width,
		unsigned height)
{
	/* what is black beside the picture stands still, whatever goes past the
	 * picture's edge */
	if (geometry->shown_x1 > geometry->shown_x0 && geometry->shown_x1 <= width)
	{
		VkRect2D shown;
		shown.offset.x = (int32_t)geometry->shown_x0;
		shown.offset.y = 0;
		shown.extent.width = geometry->shown_x1 - geometry->shown_x0;
		shown.extent.height = height;
		granite_cb_set_scissor(cb, &shown);
	}

	/* (what was bound before the render pass is not in it) */
	if (geometry->in_place)
		granite_cb_set_vertex_binding(cb, 0, (const granite_buffer_t*)cb->vbo_block.handle,
				(VkDeviceSize)((const uint8_t*)geometry->vertices - cb->vbo_block.mapped),
				sizeof(rdp_upscaler_vertex_t), VK_VERTEX_INPUT_RATE_VERTEX);
	else
	{
		void *vertices = rdp_upscaler_pass_vertices(cb, geometry->num_vertices);
		if (vertices)
			memcpy(vertices, geometry->vertices, geometry->num_vertices * sizeof(rdp_upscaler_vertex_t));
	}
}

typedef struct upscaler_push
{
	float inv_resolution[2];
	float translucent;
	float unused;
	float origin[2];
	float farthest;
	float unused2;
	int32_t image_x, image_y;
	uint32_t writer_offset, writer_stride;
} upscaler_push_t;

/* Each primitive on the pixels it wrote: those that may be seen through, or
 * the others */
static void draw_writers(granite_command_buffer_t *cb, const rdp_upscaler_geometry_t *geometry, bool blended)
{
	unsigned i;
	for (i = 0; i < geometry->num_draws; i++)
	{
		const rdp_upscaler_draw_t *draw = &geometry->draws[i];
		const bool write = (draw->flags & RDP_UPSCALER_DEPTH_WRITE) != 0;
		if (((draw->flags & RDP_UPSCALER_BLENDED) != 0) != blended)
			continue;
		set_depth_test(cb, write, write);
		granite_cb_draw(cb, draw->count, 1, draw->first, 0);
	}
}

static void set_push(granite_command_buffer_t *cb, const upscaler_push_t *push, bool writers)
{
	granite_cb_push_constants(cb, push, 0, writers ? sizeof(*push) : 28);
}

void rdp_upscaler_motion_pass_writers(granite_device_t *device, granite_command_buffer_t *cb,
		const rdp_upscaler_geometry_t *geometry, unsigned width, unsigned height,
		const rdp_upscaler_writers_t *writers, rdp_upscaler_targets_t *targets)
{
	granite_image_t *motion = create_target(device, width, height, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT);
	granite_image_t *depth = create_target(device, width, height, depth_format(device), VK_IMAGE_USAGE_SAMPLED_BIT);
	granite_image_t *translucent = create_target(device, width, height, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
	granite_render_pass_info_t rp;
	upscaler_push_t push;
	bool blended = false;
	unsigned i;

	memset(targets, 0, sizeof(*targets));

	if (motion && depth && translucent)
	{
		begin_targets(cb, motion, translucent, depth);
		pass_info(&rp, motion, translucent, depth);
		rp.clear_attachments = 3;
	}
	if (!motion || !depth || !translucent || !granite_cb_begin_render_pass(cb, &rp))
	{
		if (motion)
			granite_image_unref(motion);
		if (depth)
			granite_image_unref(depth);
		if (translucent)
			granite_image_unref(translucent);
		return;
	}

	memset(&push, 0, sizeof(push));
	push.inv_resolution[0] = 1.0f / (float)width;
	push.inv_resolution[1] = 1.0f / (float)height;
	push.origin[0] = geometry->jitter_x + (float)width * 0.5f;
	push.origin[1] = geometry->jitter_y + (float)height * 0.5f;
	push.farthest = geometry->farthest;
	if (writers)
	{
		push.image_x = (int32_t)geometry->image_x;
		push.image_y = (int32_t)geometry->image_y;
		push.writer_offset = writers->offset;
		push.writer_stride = writers->stride;
	}

	if (geometry->num_vertices)
	{
		begin_geometry(cb, geometry, width, height);
		set_motion_pipeline(device, cb);
		for (i = 0; i < geometry->num_draws; i++)
		{
			const rdp_upscaler_draw_t *draw = &geometry->draws[i];
			blended = blended || (draw->flags & RDP_UPSCALER_BLENDED) != 0;
			/* (with the writers this is for what is behind the pixels of
			 * those that write no depth: what is solid all over) */
			if (writers && (draw->flags & (RDP_UPSCALER_BLENDED | RDP_UPSCALER_CUT_OUT)))
				continue;
			set_depth_test(cb, (draw->flags & RDP_UPSCALER_DEPTH_TEST) != 0,
					(draw->flags & RDP_UPSCALER_DEPTH_WRITE) != 0);
			push.translucent = (draw->flags & RDP_UPSCALER_TRANSLUCENT) ? 1.0f : 0.0f;
			set_push(cb, &push, false);
			granite_cb_draw(cb, draw->count, 1, draw->first, 0);
		}
		push.translucent = 0.0f;

		if (writers)
		{
			set_writer_pipeline(device, cb, false);
			granite_cb_set_storage_buffer(cb, 0, 0, writers->buffer, 0, writers->buffer->info.size);
			set_push(cb, &push, true);
			draw_writers(cb, geometry, false);
		}
	}

	granite_cb_end_render_pass(cb);

	/* What may be seen through, over that: how much of it is, and where it
	 * is most of a pixel, that pixel's motion */
	if (writers && blended)
	{
		behind_barrier(cb, motion, false);
		again_barrier(cb, translucent, false);
		again_barrier(cb, depth, true);
		seen_pass_info(&rp, translucent);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			begin_geometry(cb, geometry, width, height);
			set_seen_pipeline(device, cb);
			granite_cb_set_storage_buffer(cb, 0, 0, writers->buffer, 0, writers->buffer->info.size);
			granite_cb_set_texture(cb, 0, 1, motion->view, -1);
			set_push(cb, &push, true);
			for (i = 0; i < geometry->num_draws; i++)
				if (geometry->draws[i].flags & RDP_UPSCALER_BLENDED)
					granite_cb_draw(cb, geometry->draws[i].count, 1, geometry->draws[i].first, 0);
			granite_cb_end_render_pass(cb);
		}
		behind_barrier(cb, motion, true);
		again_barrier(cb, translucent, false);
		pass_info(&rp, motion, translucent, depth);
		rp.load_attachments = 3;
		rp.op_flags = GRANITE_RENDER_PASS_OP_LOAD_DEPTH_STENCIL_BIT | GRANITE_RENDER_PASS_OP_STORE_DEPTH_STENCIL_BIT;
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			begin_geometry(cb, geometry, width, height);
			set_writer_pipeline(device, cb, true);
			granite_cb_set_storage_buffer(cb, 0, 0, writers->buffer, 0, writers->buffer->info.size);
			set_push(cb, &push, true);
			draw_writers(cb, geometry, true);

			/* The translucent ones again where no primitive is the writer:
			 * a cloud over a cleared sky has its own motion. */
			set_after_pipeline(device, cb);
			push.translucent = 1.0f;
			set_push(cb, &push, true);
			for (i = 0; i < geometry->num_draws; i++)
			{
				const rdp_upscaler_draw_t *draw = &geometry->draws[i];
				if (!(draw->flags & RDP_UPSCALER_TRANSLUCENT))
					continue;
				set_depth_test(cb, (draw->flags & RDP_UPSCALER_DEPTH_TEST) != 0, false);
				granite_cb_draw(cb, draw->count, 1, draw->first, 0);
			}
			granite_cb_end_render_pass(cb);
		}
	}

	end_target(cb, motion, false);
	end_target(cb, translucent, false);
	end_target(cb, depth, true);

	targets->motion_vectors = motion;
	targets->depth = depth;
	targets->translucent = translucent;
	targets->jitter_x = geometry->jitter_x;
	targets->jitter_y = geometry->jitter_y;
	targets->reset = geometry->reset;
}
