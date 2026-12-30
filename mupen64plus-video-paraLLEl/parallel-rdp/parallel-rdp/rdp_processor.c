/* Copyright (c) 2020 Themaister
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


#include <stdlib.h>
#include <string.h>
#include "rdp_processor.h"
#include "command_buffer.h"
#include "fence.h"
#include "logging.h"
#include "../../../mupen64plus-video-angrylion/rdp_saved_images.h"

/* An environment override: whether @name is set above 0, @fallback when
 * it is not set */
static bool env_flag(const char *name, bool fallback)
{
	const char *env = getenv(name);
	return env ? strtol(env, NULL, 0) > 0 : fallback;
}

/* The VI's shaders have no defines; the rest are the renderer's */
static int resolve_shader_define(void *user, const char *name, const char *define)
{
	if (strncmp(name, "vi_", 3) == 0)
		return 0;
	return rdp_renderer_resolve_shader_define((const rdp_renderer_t *)user, name, define);
}

/* Where the VI reads an upscaled frame from */
static void vi_update_upscaled(void *user, granite_command_buffer_t *cb, unsigned addr, unsigned pixels,
		unsigned pixel_size_log2)
{
	rdp_renderer_update_upscaled_domain((rdp_renderer_t *)user, cb, addr, pixels, pixel_size_log2);
}

static const granite_buffer_t *vi_upscaled_rdram(void *user)
{
	return rdp_renderer_upscaled_rdram((const rdp_renderer_t *)user);
}

static const granite_buffer_t *vi_upscaled_hidden_rdram(void *user)
{
	return rdp_renderer_upscaled_hidden_rdram((const rdp_renderer_t *)user);
}

static granite_buffer_t *create_buffer(granite_device_t *device, VkDeviceSize size, VkBufferUsageFlags usage,
		granite_buffer_domain_t domain, uint32_t misc)
{
	granite_buffer_info_t info;
	memset(&info, 0, sizeof(info));
	info.size = size;
	info.usage = usage;
	info.domain = domain;
	info.misc = misc;
	return granite_device_create_buffer(device, &info, NULL);
}

static void clear_buffer(rdp_processor_t *p, granite_buffer_t *buffer, uint32_t value)
{
	if (!buffer)
		return;
	if (!buffer->alloc.host_base)
	{
		granite_command_buffer_t *cb = granite_device_request_command_buffer(p->device, GRANITE_QUEUE_GRAPHICS);
		granite_fence_t *fence = NULL;
		if (!cb)
			return;
		granite_cb_fill_buffer(cb, buffer, value, 0, VK_WHOLE_SIZE);
		granite_device_submit(p->device, cb, &fence, 0, NULL);
		if (fence)
		{
			granite_fence_wait_for(fence);
			granite_fence_unref(fence);
		}
	}
	else
	{
		/* (the whole 32-bit value, as vkCmdFillBuffer writes it: 16-bit
		 * hidden RDRAM is 0x0003 an entry, not 0x0303) */
		uint32_t *mapped = (uint32_t *)granite_device_map_host_buffer(p->device, buffer,
				GRANITE_MEMORY_ACCESS_WRITE_BIT, 0, buffer->info.size);
		const size_t words = (size_t)(buffer->info.size / 4);
		size_t i;
		for (i = 0; i < words; i++)
			mapped[i] = value;
		granite_device_unmap_host_buffer(p->device, buffer, GRANITE_MEMORY_ACCESS_WRITE_BIT, 0, buffer->info.size);
	}
}

static void create_rdram(rdp_processor_t *p, void *rdram_ptr, size_t rdram_offset)
{
	const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

	if (!rdram_ptr)
	{
		p->rdram = create_buffer(p->device, p->rdram_size, storage,
				GRANITE_BUFFER_DOMAIN_CACHED_COHERENT_HOST_PREFER_CACHED, GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT);
		return;
	}

	if (env_flag("PARALLEL_RDP_ALLOW_EXTERNAL_HOST", true) && p->device->ext.supports_external_memory_host)
	{
		const size_t align = (size_t)p->device->ext.host_memory_properties.minImportedHostPointerAlignment;
		granite_buffer_info_t info;
		memset(&info, 0, sizeof(info));
		info.size = (p->rdram_size + rdram_offset + align - 1) & ~(align - 1);
		info.usage = storage;
		info.domain = GRANITE_BUFFER_DOMAIN_CACHED_COHERENT_HOST_PREFER_CACHED;
		info.misc = GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT;
		p->rdram = granite_device_create_imported_host_buffer(p->device, &info, rdram_ptr);
		if (!p->rdram)
			LOGE("Failed to allocate RDRAM with VK_EXT_external_memory_host.\n");
	}

	if (!p->rdram)
	{
		LOGW("VK_EXT_external_memory_host not supported or failed, falling back to a slower path.\n");
		p->is_host_coherent = false;
		p->rdram_offset = 0;
		p->host_rdram = (uint8_t *)rdram_ptr + rdram_offset;
		/* twice the size: the data, then its write mask */
		p->rdram = create_buffer(p->device, (VkDeviceSize)p->rdram_size * 2,
				storage | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
				p->device->gpu_props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
						? GRANITE_BUFFER_DOMAIN_CACHED_COHERENT_HOST_PREFER_CACHED : GRANITE_BUFFER_DOMAIN_DEVICE,
				GRANITE_BUFFER_MISC_ZERO_INITIALIZE_BIT);
	}
}

static void init_renderer(rdp_processor_t *p)
{
	rdp_renderer_options_t options;
	rdp_vi_upscaled_source_t source;
	unsigned factor = 1, plain;
	VkDeviceSize hidden_size;
	bool writers;

	p->is_supported = false;
	if (!p->rdram || !p->hidden_rdram || !p->tmem || !p->timeline.worker)
		return;

	rdp_renderer_set_device(&p->renderer, p->device);
	if (!rdp_renderer_set_rdram(&p->renderer, p->rdram, p->host_rdram, p->rdram_offset, p->rdram_size,
			p->is_host_coherent))
		return;
	rdp_renderer_set_hidden_rdram(&p->renderer, p->hidden_rdram);
	rdp_renderer_set_tmem(&p->renderer, p->tmem);

	if (p->flags & RDP_PROCESSOR_UPSCALING_8X)
		factor = 8;
	else if (p->flags & RDP_PROCESSOR_UPSCALING_4X)
		factor = 4;
	else if (p->flags & RDP_PROCESSOR_UPSCALING_2X)
		factor = 2;

	/* Where the device's storage buffer bindings are too small for the
	 * factor, the factor comes down; but where only the super-sampled
	 * read-back's write mask (which sits after the upscaled RDRAM) is what
	 * does not fit, the read-back goes rather than half the resolution. */
	hidden_size = p->hidden_rdram->info.size;
	plain = rdp_renderer_fitting_upscaling_factor(p->device, factor, p->rdram_size, hidden_size, false,
			false);
	/* The writers sit there too. A frontend that has an upscaler which is
	 * off is no reason for a lower factor. */
	writers = (p->flags & RDP_PROCESSOR_UPSCALER_WRITERS) != 0 && plain > 1;
	if (writers)
	{
		unsigned with_writers = rdp_renderer_fitting_upscaling_factor(p->device, factor, p->rdram_size, hidden_size,
				false, true);
		if (with_writers == plain || ((p->flags & RDP_PROCESSOR_UPSCALER_ON) && with_writers > 1))
			plain = with_writers;
		else
			writers = false;
	}
	p->super_sampled_readback = (p->flags & RDP_PROCESSOR_SUPER_SAMPLED_READ_BACK) != 0;
	if (p->super_sampled_readback)
	{
		unsigned with_ssaa = rdp_renderer_fitting_upscaling_factor(p->device, factor, p->rdram_size, hidden_size,
				true, writers);
		if (with_ssaa < plain || with_ssaa == 1)
		{
			LOGW("Super-sampled read-back does not fit this device's storage buffer bindings at %ux: off.\n", plain);
			p->super_sampled_readback = false;
		}
	}
	if (plain < factor)
		LOGW("Upscaling %ux does not fit this device's storage buffer bindings: %ux.\n", factor, plain);
	factor = plain;
	if (factor != 1)
		LOGI("Enabling upscaling: %ux.\n", factor);

	options.upscaling_factor = factor;
	options.upscaler_writers = writers;
	options.super_sampled_readback = p->super_sampled_readback;
	options.super_sampled_readback_dither = p->super_sampled_readback
			&& (p->flags & RDP_PROCESSOR_SUPER_SAMPLED_DITHER) != 0;
	options.no_storage_8bit = p->no_storage_8bit;
	options.no_storage_16bit = p->no_storage_16bit;
	p->is_supported = rdp_renderer_init_renderer(&p->renderer, &options);

	rdp_vi_set_device(&p->vi, p->device);
	rdp_vi_set_rdram(&p->vi, p->rdram, p->rdram_offset, p->rdram_size);
	p->vi.hidden_rdram = p->hidden_rdram;
	source.user = &p->renderer;
	source.update = vi_update_upscaled;
	source.rdram = vi_upscaled_rdram;
	source.hidden_rdram = vi_upscaled_hidden_rdram;
	p->vi.upscaled = source;

	rdp_shader_bank_init(&p->shader_bank, p->device, resolve_shader_define, &p->renderer);
	rdp_renderer_set_shader_bank(&p->renderer, &p->shader_bank);
	rdp_vi_set_shader_bank(&p->vi, &p->shader_bank);
}

static void run_ring_command(void *self, unsigned num_words, const uint32_t *words)
{
	rdp_processor_run((rdp_processor_t *)self, num_words, words);
}

void rdp_processor_init(rdp_processor_t *p, granite_device_t *device, void *rdram_ptr, size_t rdram_offset,
		size_t rdram_size, size_t hidden_rdram_size, uint32_t flags)
{
	const char *env;

	memset(p, 0, sizeof(*p));
	p->device = device;
	p->rdram_offset = rdram_offset;
	p->cpu_rdram = rdram_ptr ? (const uint8_t *)rdram_ptr + rdram_offset : NULL;
	p->rdram_size = rdram_size;
	p->flags = flags;
	p->is_host_coherent = true;
	p->scanout_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	rdp_vi_scanout_options_init(&p->scanout_options);

	/* Not started only if an allocation failed; init_renderer says so */
	rdp_timeline_init(&p->timeline, device);
	rdp_renderer_init(&p->renderer, &p->timeline);
	p->upscaler = rdp_upscaler_new();
	rdp_commands_init(&p->commands, &p->renderer, p->upscaler);

	if ((env = getenv("PARALLEL_RDP_DUMP_PATH")) != NULL)
	{
		p->dump_writer = rdp_dump_writer_new(env, (uint32_t)rdram_size, (uint32_t)hidden_rdram_size);
		if (!p->dump_writer)
			LOGE("Failed to init RDP dump: %s.\n", env);
		else
		{
			LOGI("Dumping RDP commands to: %s.\n", env);
			p->flags |= RDP_PROCESSOR_HOST_VISIBLE_HIDDEN_RDRAM;
		}
	}

	create_rdram(p, rdram_ptr, rdram_offset);
	if (!p->rdram)
		LOGE("Failed to allocate RDRAM.\n");

	/* The timeline worker's nodes, so that none is made mid-game: the
	 * waits and timeline values of the submissions in flight, and where
	 * the GPU's writes are read back, a few readbacks of the most copies
	 * one can have (a run of pages each, so half the pages, rounded up) */
	if (!rdp_timeline_reserve(&p->timeline, 64, p->is_host_coherent ? 0 : 4,
			(unsigned)((rdram_size / RDP_RDRAM_PAGE_SIZE + 1) / 2 + 1)))
		LOGE("Failed to reserve the timeline worker's nodes.\n");

	/* Without 8-bit SSBO access the shaders keep hidden RDRAM as one
	 * 16-bit element per entry, so neighbouring pixels never share a word */
	p->no_storage_8bit = !device->ext.storage_8bit_features.storageBuffer8BitAccess;
	if (getenv("PARALLEL_RDP_NO_STORAGE_8BIT"))
	{
		p->no_storage_8bit = env_flag("PARALLEL_RDP_NO_STORAGE_8BIT", false);
		LOGI("Overriding no 8-bit storage = %d.\n", (int)p->no_storage_8bit);
	}
	/* Without 16-bit SSBO access either, the NO_STORAGE_16BIT variants: the
	 * same buffers, hidden RDRAM's layout too, through 32-bit words */
	p->no_storage_16bit = !device->ext.storage_16bit_features.storageBuffer16BitAccess;
	if (getenv("PARALLEL_RDP_NO_STORAGE_16BIT"))
	{
		p->no_storage_16bit = env_flag("PARALLEL_RDP_NO_STORAGE_16BIT", false);
		LOGI("Overriding no 16-bit storage = %d.\n", (int)p->no_storage_16bit);
	}
	if (p->no_storage_16bit)
		p->no_storage_8bit = true;

	/* Should be cached host, but some incoherent Arm systems misbehave with
	 * it, so it is coherent memory for the time being */
	p->hidden_rdram = create_buffer(device, (VkDeviceSize)hidden_rdram_size * (p->no_storage_8bit ? 2 : 1),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			(p->flags & RDP_PROCESSOR_HOST_VISIBLE_HIDDEN_RDRAM)
					? GRANITE_BUFFER_DOMAIN_CACHED_COHERENT_HOST_PREFER_COHERENT : GRANITE_BUFFER_DOMAIN_DEVICE, 0);
	p->tmem = create_buffer(device, 0x1000, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			(p->flags & RDP_PROCESSOR_HOST_VISIBLE_TMEM)
					? GRANITE_BUFFER_DOMAIN_CACHED_COHERENT_HOST_PREFER_COHERENT : GRANITE_BUFFER_DOMAIN_DEVICE, 0);

	clear_buffer(p, p->hidden_rdram, p->no_storage_8bit ? 0x00030003u : 0x03030303u);
	clear_buffer(p, p->tmem, 0);
	init_renderer(p);

	p->single_threaded = env_flag("PARALLEL_RDP_SINGLE_THREADED_COMMAND", false);
	if (p->single_threaded)
		LOGI("Will use single threaded command processing.\n");
	else if (!(p->ring = rdp_command_ring_new(run_ring_command, p, 4 * 1024)))
		p->single_threaded = true;
}

static void clear_upscaler_frame(rdp_processor_t *p)
{
	rdp_upscaler_targets_t *t = &p->upscaler_frame;
	if (t->motion_vectors)
		granite_image_unref(t->motion_vectors);
	if (t->depth)
		granite_image_unref(t->depth);
	if (t->depth_steps)
		granite_image_unref(t->depth_steps);
	if (t->translucent)
		granite_image_unref(t->translucent);
	memset(t, 0, sizeof(*t));
}

void rdp_processor_free(rdp_processor_t *p)
{
	rdp_processor_idle(p);
	/* The command thread goes before anything else: an idle tick can
	 * still flush and queue work to the timeline worker */
	rdp_command_ring_free(p->ring);
	p->ring = NULL;
	rdp_timeline_free(&p->timeline);
	rdp_upscaler_free(p->upscaler);
	p->upscaler = NULL;
	rdp_dump_writer_free(p->dump_writer);
	p->dump_writer = NULL;
	clear_upscaler_frame(p);
	if (p->scanout_result)
		granite_image_unref(p->scanout_result);
	p->scanout_result = NULL;
	rdp_vi_free(&p->vi);
	rdp_renderer_free(&p->renderer);
	if (p->upload_fence)
		granite_fence_unref(p->upload_fence);
	p->upload_fence = NULL;
	if (p->readback)
		granite_buffer_unref(p->readback);
	if (p->upload)
		granite_buffer_unref(p->upload);
	p->readback = p->upload = NULL;
	if (p->tmem)
		granite_buffer_unref(p->tmem);
	if (p->hidden_rdram)
		granite_buffer_unref(p->hidden_rdram);
	if (p->rdram)
		granite_buffer_unref(p->rdram);
	p->tmem = p->hidden_rdram = p->rdram = NULL;
}

bool rdp_processor_supported(const rdp_processor_t *p)
{
	return p->is_supported;
}

unsigned rdp_processor_scaling_factor(const rdp_processor_t *p)
{
	return rdp_renderer_scaling_factor(&p->renderer);
}

bool rdp_processor_super_sampled_readback(const rdp_processor_t *p)
{
	return p->super_sampled_readback;
}

bool rdp_processor_upscaler_writers(const rdp_processor_t *p)
{
	return p->renderer.caps.upscaler_writers;
}

/* ---- queuing ---- */
static void enqueue_inner(rdp_processor_t *p, unsigned num_words, const uint32_t *words)
{
	if (p->single_threaded)
		rdp_processor_run(p, num_words, words);
	else
		rdp_command_ring_enqueue(p->ring, num_words, words);
}

static void drain(rdp_processor_t *p)
{
	if (p->ring)
		rdp_command_ring_drain(p->ring);
}

/* Dumps keep one byte per hidden RDRAM entry in either layout */
static void flush_hidden_rdram_to_dump(rdp_processor_t *p)
{
	const void *hidden = rdp_processor_begin_read_hidden_rdram(p);
	const size_t size = (size_t)p->hidden_rdram->info.size;
	if (p->no_storage_8bit)
		rdp_dump_writer_flush_hidden_dram_wide(p->dump_writer, (const uint16_t *)hidden, (uint32_t)(size / 2));
	else
		rdp_dump_writer_flush_hidden_dram(p->dump_writer, hidden, (uint32_t)size);
}

static void dump_rdram(rdp_processor_t *p)
{
	rdp_processor_wait_for_timeline(p, rdp_processor_signal_timeline(p));
	rdp_dump_writer_flush_dram(p->dump_writer, rdp_processor_begin_read_rdram(p), (uint32_t)p->rdram_size);
	flush_hidden_rdram_to_dump(p);
}

/* Out of the way of rdp_processor_enqueue, which runs for every command */
static void enqueue_dumped(rdp_processor_t *p, unsigned num_words, const uint32_t *words)
{
	const uint32_t op = (words[0] >> 24) & 63;

	if (!p->dump_in_command_list)
	{
		dump_rdram(p);
		p->dump_in_command_list = true;
	}

	enqueue_inner(p, num_words, words);

	if (op == RDP_PROCESSOR_SYNC_FULL)
	{
		rdp_dump_writer_signal_complete(p->dump_writer);
		p->dump_in_command_list = false;
	}
	else
		rdp_dump_writer_emit_command(p->dump_writer, op, words, num_words);
}

void rdp_processor_enqueue(rdp_processor_t *p, unsigned num_words, const uint32_t *words)
{
	/* Opcodes 1 to 7 are invalid RDP commands, no-ops on hardware
	 * (angrylion ignores them too), but here they are the processor's own:
	 * game data never signals a timeline, sets quirks or scans out */
	const uint32_t op = (words[0] >> 24) & 63;
	if (op >= 1 && op <= 7)
		return;
	if (p->dump_writer)
		enqueue_dumped(p, num_words, words);
	else
		enqueue_inner(p, num_words, words);
}

/* The plane of writers the renderer keeps for a colour image */
static bool upscaler_writers(void *ctx, uint32_t image_addr, rdp_upscaler_writers_t *writers)
{
	const rdp_processor_t *p = (const rdp_processor_t *)ctx;
	const rdp_renderer_t *renderer = &p->renderer;
	writers->buffer = rdp_renderer_upscaled_rdram(renderer);
	writers->before = p->upscaler_frame.translucent;
	writers->depth_before = p->upscaler_frame.depth;
	return writers->buffer && rdp_renderer_writer_plane(renderer, image_addr, &writers->offset, &writers->stride);
}

/* Of 32 bytes at a time: a change to one word always changes it */
static uint64_t sum_bytes(const uint8_t *bytes, size_t size)
{
	const uint64_t odd = ((uint64_t)0x9e3779b9u << 32) | 0x7f4a7c15u;
	uint64_t lane[4], in[4];
	size_t at;
	unsigned i;
	for (i = 0; i < 4; i++)
		lane[i] = i + 1;
	for (at = 0; at + sizeof(in) <= size; at += sizeof(in))
	{
		memcpy(in, bytes + at, sizeof(in));
		lane[0] = (lane[0] ^ in[0]) * odd;
		lane[1] = (lane[1] ^ in[1]) * odd;
		lane[2] = (lane[2] ^ in[2]) * odd;
		lane[3] = (lane[3] ^ in[3]) * odd;
	}
	for (; at < size; at++)
		lane[0] = (lane[0] ^ bytes[at]) * odd;
	for (i = 1; i < 4; i++)
		lane[0] = (lane[0] ^ (lane[i] >> 29) ^ lane[i]) * odd;
	return lane[0];
}

/* Whether the picture to scan out is the last one, pixel for pixel. What the
 * RDP drew is told by its commands, whether the GPU has run them or not. */
static bool scanned_already(rdp_processor_t *p)
{
	rdp_scanned_picture_t now;
	bool same;

	memset(&now, 0, sizeof(now));
	if (p->cpu_rdram && rdp_upscaler_is_active(p->upscaler)
			&& rdp_vi_upscaler_framebuffer(&p->vi, &now.fb, &now.gamma))
	{
		const size_t start = now.fb.origin;
		const size_t size = ((size_t)now.fb.stride * now.fb.height) << now.fb.size_log2;
		if (start < p->rdram_size && size <= p->rdram_size - start)
		{
			now.drawn = rdp_upscaler_drawn(p->upscaler, &now.fb);
			now.sum = sum_bytes(p->cpu_rdram + start, size);
			now.valid = true;
		}
	}
	same = now.valid && p->scanned.valid && p->scanout_options.upscaler.shown && !p->scanout_options.upscaler.reset
		&& now.drawn == p->scanned.drawn && now.sum == p->scanned.sum && now.gamma == p->scanned.gamma
		&& memcmp(&now.fb, &p->scanned.fb, sizeof(now.fb)) == 0;
	p->scanned = now;
	return same;
}

static void upscaler_scanout_hidden(rdp_processor_t *p)
{
	rdp_upscaler_framebuffer_t fb;
	bool gamma;
	if (rdp_vi_upscaler_framebuffer(&p->vi, &fb, &gamma))
		rdp_upscaler_pass_over(p->upscaler, &fb);
}

static void upscaler_scanout(rdp_processor_t *p)
{
	rdp_upscaler_targets_t targets;
	enum rdp_upscaler_frame frame;

	memset(&targets, 0, sizeof(targets));
	p->scanout_result = rdp_upscaler_view_scanout(p->upscaler, &p->vi, p->device,
			rdp_renderer_scaling_factor(&p->renderer), p->scanout_options.upscaler.jitter_phase,
			p->scanout_options.upscaler.reset, upscaler_writers, p, &targets, &frame);
	if (frame == RDP_UPSCALER_FRAME_NONE)
		clear_upscaler_frame(p);
	else if (frame == RDP_UPSCALER_FRAME_REPEAT)
		p->upscaler_frame.reset = false;
	else
	{
		clear_upscaler_frame(p);
		p->upscaler_frame = targets;
	}
}

/* (from 8 on they are the RDP's) */
typedef char rdp_processor_ops_fit[RDP_PROCESSOR_CALL < 8 ? 1 : -1];

void rdp_processor_run(rdp_processor_t *p, unsigned num_words, const uint32_t *words)
{
	(void)num_words;
	switch ((words[0] >> 24) & 63)
	{
	case RDP_PROCESSOR_SIGNAL_TIMELINE:
	{
		rdp_timeline_op_t op;
		rdp_renderer_flush_and_signal(&p->renderer);
		memset(&op, 0, sizeof(op));
		op.timeline_value = words[1] | ((uint64_t)words[2] << 32);
		rdp_timeline_enqueue(&p->timeline, &op);
		break;
	}

	case RDP_PROCESSOR_FLUSH:
		rdp_renderer_flush_and_signal(&p->renderer);
		break;

	case RDP_PROCESSOR_IDLE:
		rdp_renderer_notify_idle(&p->renderer);
		break;

	case RDP_PROCESSOR_SET_QUIRKS:
		rdp_commands_set_quirks(&p->commands, words[1]);
		break;

	case RDP_PROCESSOR_SCANOUT_PREPARE:
		/* The whole scanout runs where every other command runs: it never
		 * overlaps the idle flush, and the device is only driven from this
		 * thread. The options and VI registers were written by the caller
		 * before it queued this command. */
		rdp_renderer_flush_and_signal(&p->renderer);
		rdp_vi_fields_follow(&p->vi.fields, p->vi.registers);
		p->scanout_again = false;
		if (p->scanout_options.upscaler.hidden && p->scanout_options.upscaler.enable && p->upscaler)
		{
			upscaler_scanout_hidden(p);
			p->scanout_again = true;
		}
		else if (p->scanout_options.upscaler.enable && p->upscaler)
			p->scanout_again = scanned_already(p);
		else
			p->scanned.valid = false;
		if (p->scanout_again)
			break;
		if (words[3])
			rdp_renderer_resolve_coherency_external(&p->renderer, words[1], words[2]);
		if (p->scanout_options.upscaler.enable && p->upscaler)
			upscaler_scanout(p);
		else
		{
			if (p->upscaler)
				rdp_upscaler_configure(p->upscaler, false, 1, false);
			clear_upscaler_frame(p);
			p->scanout_result = rdp_vi_scanout(&p->vi, p->scanout_layout, &p->scanout_options,
					rdp_renderer_scaling_factor(&p->renderer));
		}
		break;

	case RDP_PROCESSOR_NEXT_FRAME_CONTEXT:
		granite_device_next_frame_context(p->device);
		rdp_vi_begin_frame_context(&p->vi);
		break;

	case RDP_PROCESSOR_CALL:
	{
		/* fn and ctx, each split into two 32-bit words */
		void (*fn)(void *);
		const uintptr_t f = (uintptr_t)(((uint64_t)words[2] << 32) | words[1]);
		const uintptr_t ctx = (uintptr_t)(((uint64_t)words[4] << 32) | words[3]);
		const unsigned call = words[0] & 0xffffffu;
		if (call != RDP_PROCESSOR_CALL_FUNCTION)
		{
			if (call == RDP_PROCESSOR_CALL_STATE_LOADED)
				/* (its texture memory is what it was then, and so is where that
				 * came from, by which what is drawn is known) */
				rdp_upscaler_state_loaded(p->upscaler, (const void *)ctx, &p->commands.upscaler_view.load_addr);
			else
				rdp_upscaler_state_saved(p->upscaler, (const void *)ctx, p->commands.upscaler_view.load_addr);
			break;
		}
		memcpy(&fn, &f, sizeof(fn));
		fn((void *)ctx);
		break;
	}

	default:
		rdp_commands_run(&p->commands, words);
		break;
	}
}

void rdp_processor_set_quirks(rdp_processor_t *p, uint32_t quirks)
{
	uint32_t words[2];
	words[0] = (uint32_t)RDP_PROCESSOR_SET_QUIRKS << 24;
	words[1] = quirks;
	enqueue_inner(p, 2, words);
}

void rdp_processor_flush(rdp_processor_t *p)
{
	const uint32_t word = (uint32_t)RDP_PROCESSOR_FLUSH << 24;
	enqueue_inner(p, 1, &word);
}

uint64_t rdp_processor_signal_timeline(rdp_processor_t *p)
{
	uint32_t words[3];
	p->timeline_value++;
	words[0] = (uint32_t)RDP_PROCESSOR_SIGNAL_TIMELINE << 24;
	words[1] = (uint32_t)p->timeline_value;
	words[2] = (uint32_t)(p->timeline_value >> 32);
	enqueue_inner(p, 3, words);
	return p->timeline_value;
}

void rdp_processor_wait_for_timeline(rdp_processor_t *p, uint64_t value)
{
	rdp_timeline_wait(&p->timeline, value);
}

void rdp_processor_idle(rdp_processor_t *p)
{
	rdp_processor_flush(p);
	rdp_processor_wait_for_timeline(p, rdp_processor_signal_timeline(p));
}

void rdp_processor_begin_frame_context(rdp_processor_t *p)
{
	/* The frame switch runs on the command thread, which drives the
	 * device; waiting for it keeps the caller paced as before */
	const uint32_t word = (uint32_t)RDP_PROCESSOR_NEXT_FRAME_CONTEXT << 24;
	rdp_processor_flush(p);
	enqueue_inner(p, 1, &word);
	drain(p);
}

void rdp_processor_run_on_command_thread(rdp_processor_t *p, void (*fn)(void *), void *ctx)
{
	uintptr_t f;
	const uint64_t c = (uint64_t)(uintptr_t)ctx;
	uint32_t words[5];
	memcpy(&f, &fn, sizeof(f));
	words[0] = (uint32_t)RDP_PROCESSOR_CALL << 24;
	words[1] = (uint32_t)(uint64_t)f;
	words[2] = (uint32_t)((uint64_t)f >> 32);
	words[3] = (uint32_t)c;
	words[4] = (uint32_t)(c >> 32);
	enqueue_inner(p, 5, words);
	drain(p);
}

static void enqueue_upscaler_state(rdp_processor_t *p, enum rdp_processor_call call, const void *state)
{
	const uint64_t s = (uint64_t)(uintptr_t)state;
	uint32_t words[5];
	if (!p->upscaler)
		return;
	words[0] = ((uint32_t)RDP_PROCESSOR_CALL << 24) | (uint32_t)call;
	words[1] = words[2] = 0;
	words[3] = (uint32_t)s;
	words[4] = (uint32_t)(s >> 32);
	enqueue_inner(p, 5, words);
}

void rdp_processor_upscaler_state_saved(rdp_processor_t *p, const void *state)
{
	enqueue_upscaler_state(p, RDP_PROCESSOR_CALL_STATE_SAVED, state);
}

void rdp_processor_upscaler_state_loaded(rdp_processor_t *p, const void *state)
{
	enqueue_upscaler_state(p, RDP_PROCESSOR_CALL_STATE_LOADED, state);
}

typedef struct pipelines_ahead
{
	rdp_processor_t *p;
	const pipeline_record_t *records;
	size_t count;
	bool with_upscaler;
} pipelines_ahead_t;

static void build_pipelines_ahead_on_command_thread(void *ctx)
{
	pipelines_ahead_t *ahead = (pipelines_ahead_t *)ctx;
	rdp_renderer_build_pipelines_ahead(&ahead->p->renderer, ahead->records, ahead->count, &ahead->p->vi,
			ahead->with_upscaler);
}

void rdp_processor_build_pipelines_ahead(rdp_processor_t *p, const pipeline_record_t *records, size_t count,
		bool with_upscaler)
{
	pipelines_ahead_t ahead;
	ahead.p = p;
	ahead.records = records;
	ahead.count = count;
	ahead.with_upscaler = with_upscaler;
	/* (not waited for: building them on a cold driver cache takes most of
	 * a minute on a software driver, and long enough on a real one to
	 * look like a hang, with load blocked on it) */
	rdp_processor_run_on_command_thread(p, build_pipelines_ahead_on_command_thread, &ahead);
}

void rdp_processor_wait_pipelines_ahead_for_test(rdp_processor_t *p)
{
	rdp_renderer_wait_pipelines_ahead_for_test(&p->renderer);
}

typedef struct validation_set
{
	rdp_renderer_t *renderer;
	rdp_report_crash_fn report;
	void *user;
} validation_set_t;

static void set_validation_on_command_thread(void *ctx)
{
	validation_set_t *set = (validation_set_t *)ctx;
	rdp_renderer_set_validation(set->renderer, set->report, set->user);
}

void rdp_processor_set_validation(rdp_processor_t *p, rdp_report_crash_fn report, void *user)
{
	validation_set_t set;
	set.renderer = &p->renderer;
	set.report = report;
	set.user = user;
	rdp_processor_run_on_command_thread(p, set_validation_on_command_thread, &set);
}

/* ---- the VI and memory ---- */
void rdp_processor_set_vi_register(rdp_processor_t *p, enum rdp_vi_register reg, uint32_t value)
{
	rdp_vi_set_register(&p->vi, reg, value);
	if (p->dump_writer)
		rdp_dump_writer_set_vi_register(p->dump_writer, (uint32_t)reg, value);
}

granite_image_t *rdp_processor_scanout(rdp_processor_t *p, const rdp_vi_scanout_options_t *options,
		VkImageLayout layout)
{
	uint32_t words[4];
	unsigned offset = 0, length = 0;
	granite_image_t *image;

	drain(p);
	if (p->dump_writer)
	{
		dump_rdram(p);
		rdp_dump_writer_end_frame(p->dump_writer);
	}

	/* Flush, and resolve the scanout range on non-coherent hosts, on the
	 * command thread. The VI registers are read here, on the thread that
	 * writes them; the range travels in the command. */
	if (!p->is_host_coherent)
		rdp_vi_scanout_memory_range(p->vi.registers, &offset, &length);
	words[0] = (uint32_t)RDP_PROCESSOR_SCANOUT_PREPARE << 24;
	words[1] = offset;
	words[2] = length;
	words[3] = (uint32_t)!p->is_host_coherent;
	p->scanout_options = *options;
	p->scanout_layout = layout;
	enqueue_inner(p, 4, words);
	drain(p);

	image = p->scanout_result;
	p->scanout_result = NULL;
	return image;
}

bool rdp_processor_scanout_again(const rdp_processor_t *p)
{
	return p->scanout_again;
}

void rdp_processor_upscaler_frame(rdp_processor_t *p, rdp_upscaler_targets_t *frame)
{
	/* (kept: a repeated frame hands it over again) */
	*frame = p->upscaler_frame;
	if (frame->motion_vectors)
		granite_image_ref(frame->motion_vectors);
	if (frame->depth)
		granite_image_ref(frame->depth);
	if (frame->depth_steps)
		granite_image_ref(frame->depth_steps);
	if (frame->translucent)
		granite_image_ref(frame->translucent);
}

void *rdp_processor_begin_read_rdram(rdp_processor_t *p)
{
	if (!p->rdram)
		return NULL;
	return granite_device_map_host_buffer(p->device, p->rdram, GRANITE_MEMORY_ACCESS_READ_BIT, 0, p->rdram->info.size);
}

void *rdp_processor_begin_read_hidden_rdram(rdp_processor_t *p)
{
	return granite_device_map_host_buffer(p->device, p->hidden_rdram, GRANITE_MEMORY_ACCESS_READ_BIT, 0,
			p->hidden_rdram->info.size);
}

/* ---- a savestate's TMEM and hidden RDRAM ---- */
#define TMEM_BYTES 0x1000u
/* the words of a region, each an entry of a byte, or of two */
#define REGION_WORDS (RDP_HIDDEN_BLOCKS * 64u)

typedef struct memory_transfer
{
	rdp_processor_t *p;
	uint32_t *tmem;
	const uint32_t *tmem_in;
	uint8_t *packed;
	const uint8_t *packed_in;
	const struct rdp_saved_images *images;
	const struct rdp_saved_images *before;
	bool ok;
} memory_transfer_t;

/* The staging buffer's: TMEM, then all of hidden RDRAM at its offsets */
static granite_buffer_t *transfer_buffer(rdp_processor_t *p, granite_buffer_t **buffer, granite_buffer_domain_t domain)
{
	if (!*buffer)
		*buffer = create_buffer(p->device, TMEM_BYTES + p->hidden_rdram->info.size,
				VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, domain, 0);
	return *buffer;
}

static void transfer_barrier(granite_command_buffer_t *cb, VkPipelineStageFlags src_stages, VkAccessFlags src_access,
		VkPipelineStageFlags dst_stages, VkAccessFlags dst_access)
{
	VkMemoryBarrier barrier;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = src_access;
	barrier.dstAccessMask = dst_access;
	granite_cb_barrier(cb, src_stages, dst_stages, 1, &barrier, 0, NULL, 0, NULL);
}

/* The regions drawn in, of either, as copies between hidden RDRAM and the
 * staging buffer: runs of them are one */
static unsigned region_copies(const rdp_processor_t *p, const struct rdp_saved_images *a,
		const struct rdp_saved_images *b, bool to_gpu, VkBufferCopy *copies)
{
	const VkDeviceSize size = REGION_WORDS * (p->no_storage_8bit ? 2u : 1u);
	unsigned count = 0, region;
	bool running = false;
	for (region = 0; region < RDP_IMAGES_REGIONS; region++)
	{
		if (!(a && rdp_images_is_drawn(a, region)) && !(b && rdp_images_is_drawn(b, region)))
		{
			running = false;
			continue;
		}
		if (!running)
		{
			copies[count].srcOffset = region * size + (to_gpu ? TMEM_BYTES : 0);
			copies[count].dstOffset = region * size + (to_gpu ? 0 : TMEM_BYTES);
			copies[count].size = 0;
			count++;
		}
		copies[count - 1].size += size;
		running = true;
	}
	return count;
}

/* Hidden RDRAM is in the console's order, as in the state; without 8-bit
 * storage in 16 bits an entry. */
static void pack_block(const rdp_processor_t *p, uint8_t *packed, const uint8_t *hidden, uint32_t word)
{
	uint8_t words[64];
	uint32_t i;
	if (!p->no_storage_8bit)
	{
		rdp_hidden_pack(packed, hidden + word);
		return;
	}
	for (i = 0; i < 64; i++)
		words[i] = (uint8_t)((const uint16_t *)(const void *)hidden)[word + i];
	rdp_hidden_pack(packed, words);
}

/* (@packed NULL: as where nothing was drawn) */
static void unpack_block(const rdp_processor_t *p, uint8_t *hidden, uint32_t word, const uint8_t *packed)
{
	uint8_t words[64];
	uint8_t *out = p->no_storage_8bit ? words : hidden + word;
	uint32_t i;
	if (packed)
		rdp_hidden_unpack(out, packed);
	else
		memset(out, 3, 64);
	if (p->no_storage_8bit)
		for (i = 0; i < 64; i++)
			((uint16_t *)(void *)hidden)[word + i] = words[i];
}

static void save_memory_on_command_thread(void *ctx)
{
	memory_transfer_t *t = (memory_transfer_t *)ctx;
	rdp_processor_t *p = t->p;
	granite_buffer_t *staging = transfer_buffer(p, &p->readback, GRANITE_BUFFER_DOMAIN_CACHED_HOST);
	VkBufferCopy copies[RDP_IMAGES_REGIONS], tmem;
	granite_command_buffer_t *cb;
	granite_fence_t *fence = NULL;
	const uint8_t *mapped;
	uint32_t region, block;
	unsigned count;

	rdp_renderer_flush_and_signal(&p->renderer);
	if (!staging || !(cb = granite_device_request_command_buffer(p->device, GRANITE_QUEUE_COMPUTE)))
		return;
	transfer_barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
	memset(&tmem, 0, sizeof(tmem));
	tmem.size = TMEM_BYTES;
	granite_cb_copy_buffer(cb, staging, p->tmem, &tmem, 1);
	count = region_copies(p, t->images, NULL, false, copies);
	if (count)
		granite_cb_copy_buffer(cb, staging, p->hidden_rdram, copies, count);
	transfer_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
	granite_device_submit(p->device, cb, &fence, 0, NULL);
	if (!fence)
		return;
	t->ok = granite_fence_wait_for(fence);
	granite_fence_unref(fence);
	if (!t->ok)
		return;

	mapped = (const uint8_t *)granite_device_map_host_buffer(p->device, staging, GRANITE_MEMORY_ACCESS_READ_BIT, 0,
			staging->info.size);
	memcpy(t->tmem, mapped, TMEM_BYTES);
	mapped += TMEM_BYTES;
	for (region = 0; region < RDP_IMAGES_REGIONS; region++)
	{
		uint8_t *packed = t->packed + region * RDP_HIDDEN_BLOCKS * 16;
		if (!rdp_images_is_drawn(t->images, region))
		{
			memset(packed, 0, RDP_HIDDEN_BLOCKS * 16);
			continue;
		}
		for (block = 0; block < RDP_HIDDEN_BLOCKS; block++)
			pack_block(p, packed + block * 16, mapped, region * REGION_WORDS + block * 64);
	}
}

bool rdp_processor_save_memory(rdp_processor_t *p, uint32_t tmem[0x1000 / 4], uint8_t *packed,
		const struct rdp_saved_images *images)
{
	memory_transfer_t t;
	memset(&t, 0, sizeof(t));
	t.p = p;
	t.tmem = tmem;
	t.packed = packed;
	t.images = images;
	rdp_processor_run_on_command_thread(p, save_memory_on_command_thread, &t);
	return t.ok;
}

static void load_memory_on_command_thread(void *ctx)
{
	memory_transfer_t *t = (memory_transfer_t *)ctx;
	rdp_processor_t *p = t->p;
	granite_buffer_t *staging = transfer_buffer(p, &p->upload, GRANITE_BUFFER_DOMAIN_HOST);
	VkBufferCopy copies[RDP_IMAGES_REGIONS], tmem;
	granite_command_buffer_t *cb;
	uint8_t *mapped;
	uint32_t region, block;
	unsigned count;

	rdp_renderer_flush_and_signal(&p->renderer);
	if (!staging)
		return;
	/* (the last one has long been taken but for a load right after it) */
	if (p->upload_fence)
	{
		granite_fence_wait_for(p->upload_fence);
		granite_fence_unref(p->upload_fence);
		p->upload_fence = NULL;
	}
	mapped = (uint8_t *)granite_device_map_host_buffer(p->device, staging, GRANITE_MEMORY_ACCESS_WRITE_BIT, 0,
			staging->info.size);
	if (t->tmem_in)
		memcpy(mapped, t->tmem_in, TMEM_BYTES);
	for (region = 0; region < RDP_IMAGES_REGIONS; region++)
	{
		const bool drawn = t->packed_in && t->images && rdp_images_is_drawn(t->images, region);
		if (!drawn && !(t->before && rdp_images_is_drawn(t->before, region)))
			continue;
		for (block = 0; block < RDP_HIDDEN_BLOCKS; block++)
			unpack_block(p, mapped + TMEM_BYTES, region * REGION_WORDS + block * 64,
					drawn ? t->packed_in + (region * RDP_HIDDEN_BLOCKS + block) * 16 : NULL);
	}
	granite_device_unmap_host_buffer(p->device, staging, GRANITE_MEMORY_ACCESS_WRITE_BIT, 0, staging->info.size);

	if (!(cb = granite_device_request_command_buffer(p->device, GRANITE_QUEUE_COMPUTE)))
		return;
	transfer_barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
	if (t->tmem_in)
	{
		memset(&tmem, 0, sizeof(tmem));
		tmem.size = TMEM_BYTES;
		granite_cb_copy_buffer(cb, p->tmem, staging, &tmem, 1);
	}
	count = region_copies(p, t->packed_in ? t->images : NULL, t->before, true, copies);
	if (count)
		granite_cb_copy_buffer(cb, p->hidden_rdram, staging, copies, count);
	transfer_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
			| VK_ACCESS_TRANSFER_READ_BIT);
	granite_device_submit(p->device, cb, &p->upload_fence, 0, NULL);
	t->ok = true;
}

bool rdp_processor_load_memory(rdp_processor_t *p, const uint32_t *tmem, const uint8_t *packed,
		const struct rdp_saved_images *images, const struct rdp_saved_images *before)
{
	memory_transfer_t t;
	memset(&t, 0, sizeof(t));
	t.p = p;
	t.tmem_in = tmem;
	t.packed_in = packed;
	t.images = images;
	t.before = before;
	rdp_processor_run_on_command_thread(p, load_memory_on_command_thread, &t);
	return t.ok;
}
