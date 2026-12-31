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
	vert.input_mask = 0x1fff;
	vert.push_constant_size = 12;
	frag.output_mask = 3;
	frag.push_constant_size = 28;
	return granite_program_cache_graphics(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_outline_vert,
				sizeof(upscaler_outline_vert), &vert),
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
	vert.input_mask = 0x1fff;
	vert.push_constant_size = 12;
	frag.output_mask = seen ? 1 : 3;
	frag.sets[0].storage_buffer_mask = 1u << 0;
	frag.sets[0].array_size[0] = 1;
	/* what is behind, or the mask of the frame before */
	frag.sets[0].separate_image_mask = (1u << 1) | (1u << 2);
	frag.sets[0].fp_mask = (1u << 1) | (1u << 2);
	frag.sets[0].array_size[1] = 1;
	/* and its depth */
	frag.sets[0].array_size[2] = 1;
	if (seen)
	{
		/* and its mask, where the other is what is behind */
		frag.sets[0].separate_image_mask |= 1u << 3;
		frag.sets[0].fp_mask |= 1u << 3;
		frag.sets[0].array_size[3] = 1;
	}
	frag.push_constant_size = 64;
	return granite_program_cache_graphics(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_outline_vert,
				sizeof(upscaler_outline_vert), &vert),
			granite_program_cache_shader(&device->program_cache, seen ? upscaler_seen_frag : upscaler_writer_frag,
				seen ? sizeof(upscaler_seen_frag) : sizeof(upscaler_writer_frag), &frag));
}

/* The depth handed over: a triangle over the image, which reads the one drawn */
static granite_program_t *steps_program(granite_device_t *device)
{
	granite_resource_layout_t vert;
	granite_resource_layout_t frag;

	memset(&vert, 0, sizeof(vert));
	memset(&frag, 0, sizeof(frag));
	vert.input_mask = 0x1fff;
	vert.push_constant_size = 12;
	frag.output_mask = 1;
	frag.sets[0].separate_image_mask = 1u << 1;
	frag.sets[0].fp_mask = 1u << 1;
	frag.sets[0].array_size[1] = 1;
	return granite_program_cache_graphics(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_outline_vert,
				sizeof(upscaler_outline_vert), &vert),
			granite_program_cache_shader(&device->program_cache, upscaler_steps_frag,
				sizeof(upscaler_steps_frag), &frag));
}

/* The mask of what an upscaler moves with something nearer: a triangle over
 * the image too, which reads the depth in steps, the one of the frame before
 * and the motion */
static granite_program_t *beside_program(granite_device_t *device)
{
	granite_resource_layout_t vert;
	granite_resource_layout_t frag;

	memset(&vert, 0, sizeof(vert));
	memset(&frag, 0, sizeof(frag));
	vert.input_mask = 0x1fff;
	vert.push_constant_size = 12;
	frag.output_mask = 1;
	frag.sets[0].separate_image_mask = (1u << 1) | (1u << 2) | (1u << 3);
	frag.sets[0].fp_mask = (1u << 1) | (1u << 2) | (1u << 3);
	frag.sets[0].array_size[1] = 1;
	frag.sets[0].array_size[2] = 1;
	frag.sets[0].array_size[3] = 1;
	frag.push_constant_size = 8;
	return granite_program_cache_graphics(&device->program_cache,
			granite_program_cache_shader(&device->program_cache, upscaler_outline_vert,
				sizeof(upscaler_outline_vert), &vert),
			granite_program_cache_shader(&device->program_cache, upscaler_beside_frag,
				sizeof(upscaler_beside_frag), &frag));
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
	/* five times four floats, then motion and planes, eight times three */
	for (i = 0; i < 5; i++)
		granite_cb_set_vertex_attrib(cb, i, 0, VK_FORMAT_R32G32B32A32_SFLOAT, i * 4 * sizeof(float));
	for (i = 0; i < 8; i++)
		granite_cb_set_vertex_attrib(cb, 5 + i, 0, VK_FORMAT_R32G32B32_SFLOAT,
				offsetof(rdp_upscaler_outline_t, motion) + i * 3 * sizeof(float));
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
}

/* The motion alone, whoever wrote the pixel, of what is seen over a plain
 * colour, where nothing of the scene was drawn: the depth there is the far
 * end, and so is all that is drawn */
static void set_plain_pipeline(granite_device_t *device, granite_command_buffer_t *cb)
{
	set_motion_pipeline(device, cb);
	cb->pipeline_state.static_state.state.write_mask = 0xfu;
	granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	set_depth_test(cb, true, false);
}

/* The mask alone, of those that may be seen through or of what is @beside
 * something nearer: the largest is kept */
static void set_seen_pipeline(granite_device_t *device, granite_command_buffer_t *cb, bool beside)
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
	granite_cb_set_program(cb, beside ? beside_program(device) : writer_program(device, true));
}

static void set_steps_pipeline(granite_device_t *device, granite_command_buffer_t *cb)
{
	set_motion_pipeline(device, cb);
	cb->pipeline_state.static_state.state.depth_test = 0;
	cb->pipeline_state.static_state.state.depth_write = 0;
	granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_STATIC_STATE_BIT);
	granite_cb_set_program(cb, steps_program(device));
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

static void steps_pass_info(granite_render_pass_info_t *rp, const granite_image_t *steps)
{
	granite_render_pass_info_init(rp);
	rp->color_attachments[0] = steps->view;
	rp->num_color_attachments = 1;
	rp->store_attachments = 1;
	rp->op_flags = 0;
}

/* One new target, from no layout to being drawn to */
static void begin_steps(granite_command_buffer_t *cb, const granite_image_t *steps)
{
	granite_cb_image_barrier(cb, steps, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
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
	granite_image_t *steps = create_target(device, 1, 1, VK_FORMAT_R32_SFLOAT, 0);
	granite_render_pass_info_t rp;
	unsigned test, write;

	if (motion && depth && translucent)
	{
		begin_targets(cb, motion, translucent, depth);
		pass_info(&rp, motion, translucent, depth);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			granite_cb_allocate_vertex_data(cb, 0, sizeof(rdp_upscaler_outline_t), sizeof(rdp_upscaler_outline_t),
					VK_VERTEX_INPUT_RATE_INSTANCE);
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
			set_plain_pipeline(device, cb);
			add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
			granite_cb_end_render_pass(cb);
		}
		again_barrier(cb, translucent, false);
		seen_pass_info(&rp, translucent);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			granite_cb_allocate_vertex_data(cb, 0, sizeof(rdp_upscaler_outline_t), sizeof(rdp_upscaler_outline_t),
					VK_VERTEX_INPUT_RATE_INSTANCE);
			for (test = 0; test < 2; test++)
			{
				set_seen_pipeline(device, cb, test != 0);
				add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
			}
			granite_cb_end_render_pass(cb);
		}
	}
	if (steps)
	{
		begin_steps(cb, steps);
		steps_pass_info(&rp, steps);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			granite_cb_allocate_vertex_data(cb, 0, sizeof(rdp_upscaler_outline_t), sizeof(rdp_upscaler_outline_t),
					VK_VERTEX_INPUT_RATE_INSTANCE);
			set_steps_pipeline(device, cb);
			add(ctx, cb, PIPELINE_RECORD_GRAPHICS);
			granite_cb_end_render_pass(cb);
		}
		granite_image_unref(steps);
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

rdp_upscaler_outline_t *rdp_upscaler_pass_outlines(void *cb, unsigned count)
{
	return (rdp_upscaler_outline_t*)granite_cb_allocate_vertex_data((granite_command_buffer_t*)cb, 0,
			(VkDeviceSize)count * sizeof(rdp_upscaler_outline_t), sizeof(rdp_upscaler_outline_t),
			VK_VERTEX_INPUT_RATE_INSTANCE);
}

void rdp_upscaler_motion_pass(granite_device_t *device, granite_command_buffer_t *cb,
		const rdp_upscaler_geometry_t *geometry, unsigned width, unsigned height,
		rdp_upscaler_targets_t *targets)
{
	rdp_upscaler_motion_pass_writers(device, cb, geometry, width, height, NULL, targets);
}

/* What is black beside the picture stands still, whatever goes past the
 * picture's edge */
static void begin_scissor(granite_command_buffer_t *cb, const rdp_upscaler_geometry_t *geometry, unsigned width,
		unsigned height)
{
	const bool sides = geometry->shown_x1 > geometry->shown_x0 && geometry->shown_x1 <= width;
	VkRect2D shown;
	shown.offset.x = sides ? (int32_t)geometry->shown_x0 : 0;
	shown.offset.y = 0;
	shown.extent.width = sides ? geometry->shown_x1 - geometry->shown_x0 : width;
	shown.extent.height = height;
	granite_cb_set_scissor(cb, &shown);
}

/* What every draw of a pass is recorded with, bound in that pass */
static void begin_geometry(granite_command_buffer_t *cb, const rdp_upscaler_geometry_t *geometry, unsigned width,
		unsigned height)
{
	begin_scissor(cb, geometry, width, height);

	/* (what was bound before the render pass is not in it) */
	granite_cb_set_vertex_binding(cb, 0, (const granite_buffer_t*)cb->vbo_block.handle,
			(VkDeviceSize)((const uint8_t*)geometry->outlines - cb->vbo_block.mapped),
			sizeof(rdp_upscaler_outline_t), VK_VERTEX_INPUT_RATE_INSTANCE);
}

typedef struct upscaler_push
{
	float inv_resolution[2];
	float translucent;
	float before;
	float origin[2];
	float farthest;
	float unused2;
	int32_t image_x, image_y;
	uint32_t writer_offset, writer_stride;
	float view[4];
} upscaler_push_t;

static void draw_outlines(granite_command_buffer_t *cb, const rdp_upscaler_draw_t *draw)
{
	granite_cb_draw(cb, RDP_UPSCALER_OUTLINE_VERTICES, draw->count, 0, draw->first);
}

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
		draw_outlines(cb, draw);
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
	const granite_image_t *before = writers && !geometry->reset ? writers->before : NULL;
	granite_image_t *nothing = NULL;
	granite_image_t *steps = NULL;
	granite_render_pass_info_t rp;
	upscaler_push_t push;
	rdp_upscaler_bar_t bars[4];
	bool blended = false;
	bool plain = false;
	unsigned i, count;

	memset(targets, 0, sizeof(*targets));

	if (before && (!writers->depth_before || before->info.width != width || before->info.height != height
				|| writers->depth_before->info.width != width || writers->depth_before->info.height != height))
		before = NULL;
	if (writers && !before)
	{
		/* (one is bound, whether it is read or not) */
		nothing = create_target(device, 1, 1, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
		if (nothing)
			granite_cb_image_barrier(cb, nothing, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
					VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
					VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
		else
			writers = NULL;
	}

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
		if (nothing)
			granite_image_unref(nothing);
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
		memcpy(push.view, geometry->view, sizeof(push.view));
		push.before = !before ? 0.0f : geometry->still ? 2.0f : 1.0f;
	}

	if (geometry->num_outlines)
	{
		begin_geometry(cb, geometry, width, height);
		if (writers)
		{
			/* what is under all of them: the shader makes its three vertices */
			set_writer_pipeline(device, cb, false);
			set_depth_test(cb, false, false);
			granite_cb_set_storage_buffer(cb, 0, 0, writers->buffer, 0, writers->buffer->info.size);
			granite_cb_set_texture(cb, 0, 1, before ? before->view : nothing->view, -1);
			granite_cb_set_texture(cb, 0, 2, before ? writers->depth_before->view : nothing->view, -1);
			push.translucent = -1.0f;
			set_push(cb, &push, true);
			granite_cb_draw(cb, 3, 1, 0, 0);
		}
		set_motion_pipeline(device, cb);
		for (i = 0; i < geometry->num_draws; i++)
		{
			const rdp_upscaler_draw_t *draw = &geometry->draws[i];
			blended = blended || (draw->flags & RDP_UPSCALER_BLENDED) != 0;
			plain   = plain || (draw->flags & RDP_UPSCALER_OVER_PLAIN) != 0;
			/* (with the writers this is for what is behind the pixels of
			 * those that write no depth: what is solid all over) */
			if (writers && (draw->flags & (RDP_UPSCALER_BLENDED | RDP_UPSCALER_CUT_OUT)))
				continue;
			set_depth_test(cb, (draw->flags & RDP_UPSCALER_DEPTH_TEST) != 0,
					(draw->flags & RDP_UPSCALER_DEPTH_WRITE) != 0);
			push.translucent = (draw->flags & RDP_UPSCALER_TRANSLUCENT) ? 1.0f : 0.0f;
			set_push(cb, &push, false);
			draw_outlines(cb, draw);
		}
		push.translucent = 0.0f;

		if (writers)
		{
			set_writer_pipeline(device, cb, false);
			granite_cb_set_storage_buffer(cb, 0, 0, writers->buffer, 0, writers->buffer->info.size);
			granite_cb_set_texture(cb, 0, 1, before ? before->view : nothing->view, -1);
			granite_cb_set_texture(cb, 0, 2, before ? writers->depth_before->view : nothing->view, -1);
			/* In front of all that is solid, the bars beside the scene. After
			 * it: what is drawn without a depth test, a road, goes over them
			 * by outline, and its motion would be the black's beside it. */
			count = rdp_upscaler_bars(geometry->scene, width, height, bars);
			set_depth_test(cb, true, true);
			push.translucent = -2.0f;
			if (count)
				set_push(cb, &push, true);
			for (i = 0; i < count; i++)
			{
				VkRect2D bar;
				bar.offset.x = bars[i].x0;
				bar.offset.y = bars[i].y0;
				bar.extent.width = (uint32_t)(bars[i].x1 - bars[i].x0);
				bar.extent.height = (uint32_t)(bars[i].y1 - bars[i].y0);
				granite_cb_set_scissor(cb, &bar);
				granite_cb_draw(cb, 3, 1, 0, 0);
			}
			if (count)
				begin_scissor(cb, geometry, width, height);
			push.translucent = 0.0f;
			set_push(cb, &push, true);
			draw_writers(cb, geometry, false);
			if (plain)
			{
				/* (the next pass begins with its own) */
				cb->state.viewport.minDepth = 1.0f;
				granite_cb_set_dirty(cb, GRANITE_COMMAND_BUFFER_DIRTY_VIEWPORT_BIT);
				set_plain_pipeline(device, cb);
				set_push(cb, &push, false);
				for (i = 0; i < geometry->num_draws; i++)
					if (geometry->draws[i].flags & RDP_UPSCALER_OVER_PLAIN)
						draw_outlines(cb, &geometry->draws[i]);
			}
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
			set_seen_pipeline(device, cb, false);
			granite_cb_set_storage_buffer(cb, 0, 0, writers->buffer, 0, writers->buffer->info.size);
			granite_cb_set_texture(cb, 0, 1, push.before > 1.5f ? before->view : motion->view, -1);
			granite_cb_set_texture(cb, 0, 2, before ? writers->depth_before->view : nothing->view, -1);
			granite_cb_set_texture(cb, 0, 3, before ? before->view : nothing->view, -1);
			set_push(cb, &push, true);
			for (i = 0; i < geometry->num_draws; i++)
				if (geometry->draws[i].flags & RDP_UPSCALER_BLENDED)
					draw_outlines(cb, &geometry->draws[i]);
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
			granite_cb_set_texture(cb, 0, 1, before ? before->view : nothing->view, -1);
			granite_cb_set_texture(cb, 0, 2, before ? writers->depth_before->view : nothing->view, -1);
			push.translucent = 1.0f;
			set_push(cb, &push, true);
			draw_writers(cb, geometry, true);
			granite_cb_end_render_pass(cb);
		}
	}

	/* (its until the frame it was used in comes round) */
	if (nothing)
		granite_image_unref(nothing);

	end_target(cb, motion, false);
	end_target(cb, depth, true);

	/* The depth as it is handed over; the one drawn stays for the frame
	 * after, which tells by it what was hidden */
	if (writers && geometry->num_outlines)
		steps = create_target(device, width, height, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT);
	if (steps)
	{
		VkRect2D whole;
		memset(&whole, 0, sizeof(whole));
		whole.extent.width = width;
		whole.extent.height = height;
		begin_steps(cb, steps);
		steps_pass_info(&rp, steps);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			begin_geometry(cb, geometry, width, height);
			granite_cb_set_scissor(cb, &whole);
			set_steps_pipeline(device, cb);
			granite_cb_set_texture(cb, 0, 1, depth->view, -1);
			push.translucent = -1.0f;
			granite_cb_push_constants(cb, &push, 0, 12);
			granite_cb_draw(cb, 3, 1, 0, 0);
			granite_cb_end_render_pass(cb);
			end_target(cb, steps, false);
			targets->depth_steps = steps;
		}
		else
			granite_image_unref(steps);
	}
	/* (a frame shown again has the mask it had) */
	if (targets->depth_steps && before && !geometry->still)
	{
		again_barrier(cb, translucent, false);
		seen_pass_info(&rp, translucent);
		if (granite_cb_begin_render_pass(cb, &rp))
		{
			VkRect2D all;
			memset(&all, 0, sizeof(all));
			all.extent.width = width;
			all.extent.height = height;
			begin_geometry(cb, geometry, width, height);
			granite_cb_set_scissor(cb, &all);
			set_seen_pipeline(device, cb, true);
			granite_cb_set_texture(cb, 0, 1, targets->depth_steps->view, -1);
			granite_cb_set_texture(cb, 0, 2, writers->depth_before->view, -1);
			granite_cb_set_texture(cb, 0, 3, motion->view, -1);
			push.translucent = -1.0f;
			granite_cb_push_constants(cb, &push, 0, 12);
			granite_cb_draw(cb, 3, 1, 0, 0);
			granite_cb_end_render_pass(cb);
		}
	}
	end_target(cb, translucent, false);

	targets->motion_vectors = motion;
	targets->depth = depth;
	targets->translucent = translucent;
	targets->jitter_x = geometry->jitter_x;
	targets->jitter_y = geometry->jitter_y;
	targets->reset = geometry->reset;
}
