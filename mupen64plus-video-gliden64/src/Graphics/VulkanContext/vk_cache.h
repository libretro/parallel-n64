#ifndef VK_CACHE_H
#define VK_CACHE_H

/* GLideN64's Vulkan cache: one file every game shares, in the shaders
 * folder (GLideN64.Vulkan.cache). The N64's combiners are fixed function:
 * a key is the same whatever the game.
 *
 * A header of three words (the magic, the version, how many bytes of
 * pipeline cache), the driver's pipeline cache, then records
 * (CombinerKeyJournal.h's), which the key journal appends to as a game
 * meets them, so a crash loses none: key records, and since version 2
 * shape records, an image of a shape a game made mid-game (one each)
 * that its next loads make at load. Host order. A file without its
 * header and pipeline cache whole is none; the records a crash cut short
 * are cut off. A file of version 1, of key records only, is read too.
 *
 * Before it there was a file a game (GLideN64.<name>.Vulkan.cache), and
 * before those one journal of every game's keys (GLideN64.vulkan.keys.
 * journal) with a pipeline cache beside it (.pipelines).
 *
 * C89. */

#include <stddef.h>
#include <stdint.h>
#include <streams/file_stream.h>
#include <CombinerKeyJournal.h>

#define VK_CACHE_MAGIC 0x564E4C47u /* "GLNV" */
#define VK_CACHE_VERSION 2u
#define VK_CACHE_HEAD 12

/* A shape record: its kind, the image's format (VKR_FMT_*, the low five
 * bits) and whether it is multisampled, then the game's CRC in the high
 * word and the shape in the low: width in the high half, height in the
 * low. One level. The CRC is a small single-sampled colour shape's; a
 * larger shape's, a depth one's or a multisampled one's, the frame
 * buffers' sizes depending on the screen, mixes in what those depend on
 * (the game's frame buffer settings). */
#define VK_CACHE_RECORD_SHAPE 'S'
#define VK_CACHE_SHAPE(_game, _w, _h) \
	(((uint64_t)(_game) << 32) | ((uint64_t)((_w) & 0xFFFFu) << 16) | (uint64_t)((_h) & 0xFFFFu))
#define VK_CACHE_SHAPE_FORMAT(_bits) ((_bits) & 31u)
#define VK_CACHE_SHAPE_MULTISAMPLED 32u

typedef struct vk_cache
{
	/* lent from the file until close */
	const void *pipelines;
	size_t pipelines_size;
	const unsigned char *records; /* the whole ones */
	size_t records_size;
	/* the file there, its header whole */
	int found;
	/* past the whole records: what a crash cut short */
	int cut;
	/* of version 1: made version 2 at close, before shape records follow */
	int old;

	RFILE *file;
	void *copy;
} vk_cache;

/* The file at @path, mapped where it can be, read once where not.
 * Nothing there, or not whole: not found, nothing lent. */
void vk_cache_open(vk_cache *_c, const char *_path);

/* @_cb for each key record lent; how many */
unsigned vk_cache_keys(const vk_cache *_c, combiner_journal_key_t _cb, void *_ctx);

/* @_cb for each shape record lent, its key and its format; how many */
unsigned vk_cache_shapes(const vk_cache *_c, combiner_journal_key_t _cb, void *_ctx);

/* What was lent let go, and what a crash cut short cut off the file at
 * @_path, so that the journal appends to whole records; one of version 1
 * made version 2 there, so that it reads the shape records appended */
void vk_cache_close(vk_cache *_c, const char *_path);

/* The file written, each part from where it is: the header, @_size bytes
 * of @_pipelines, @_recordsSize of @_records, @_moreSize of @_more.
 * Whether it was. */
int vk_cache_write(const char *_path, const void *_pipelines, size_t _size,
	const void *_records, size_t _recordsSize, const void *_more, size_t _moreSize);

#endif
