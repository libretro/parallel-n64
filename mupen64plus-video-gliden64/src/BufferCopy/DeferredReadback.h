#ifndef DeferredReadback_H
#define DeferredReadback_H

/* The order of the asynchronous copies to RDRAM. Each read goes into the
 * next of a ring of slots and keeps what it was read for, so it lands
 * where it was meant to go. A read is written to RDRAM at a later copy
 * once the GPU has finished it, oldest first. The copy waits only when
 * the slot it is about to reuse is still in flight, i.e. when the GPU is
 * a whole ring of copies behind. C89; inline.
 *
 * A picture drawn once has no later copy to write it: a poll at each
 * vertical interrupt writes what was left in flight at the one before.
 *
 * A state is of another moment than the reads in flight when it is loaded.
 * Each read keeps the console's clock (COUNT) when it was issued and when
 * it was written, so that a load can tell which are the state's.
 *
 * What a slot was read for is the copy's own, kept by slot: it is set for
 * the slot begin hands out before issued, and write reads it. */

#include <retro_inline.h>
#include "../Types.h"

#define GLI_READBACK_MAX_SLOTS 3
/* COUNT over 12 PAL frames, the furthest run-ahead goes: a load moving the
 * clock no further is run-ahead's or a rewind's */
#define GLI_READBACK_NEAR 11250000

static INLINE int gli_readback_is_near(u32 _a, u32 _b)
{
	return _a - _b + GLI_READBACK_NEAR <= 2u * GLI_READBACK_NEAR;
}

typedef struct gli_readback_ops
{
	/* whether @_slot's read has landed, waiting for it when @_wait */
	int (*ready)(void *_ctx, u32 _slot, int _wait);
	/* @_slot's read, landed, written to RDRAM */
	void (*write)(void *_ctx, u32 _slot);
	void *ctx;
	/* asked by a poll, of a read from before the last interrupt: whether
	 * its picture is still wanted in RDRAM. NULL: always */
	int (*wanted)(void *_ctx, u32 _slot);
} gli_readback_ops;

/* what wanted answers */
enum
{
	GLI_READBACK_DROP = -1, /* its RDRAM is something else's by now */
	GLI_READBACK_LEAVE,     /* for the next copy to write */
	GLI_READBACK_WRITE
};

/* RDRAM under a picture when its read was issued: a word in each of so many
 * equal parts. A game that has loaded something else there meanwhile has
 * changed some of them. */
#define GLI_READBACK_WATCHED 256

typedef struct gli_readback_watch
{
	u32 start, step, count;
	u32 word[GLI_READBACK_WATCHED];
} gli_readback_watch;

static INLINE void gli_readback_watch_set(gli_readback_watch *_w, const u8 *_rdram, u32 _rdramSize, u32 _start, u32 _bytes)
{
	u32 i;
	_start &= ~3u;
	if (_start >= _rdramSize)
		_bytes = 0;
	else if (_bytes > _rdramSize - _start)
		_bytes = _rdramSize - _start;
	_w->start = _start;
	_w->step = (_bytes / GLI_READBACK_WATCHED) & ~3u;
	_w->count = GLI_READBACK_WATCHED;
	if (_w->step == 0) {
		_w->step = 4;
		_w->count = _bytes >> 2;
	}
	for (i = 0; i < _w->count; ++i)
		_w->word[i] = *(const u32 *)(const void *)(_rdram + _start + i * _w->step);
}

static INLINE int gli_readback_watch_same(const gli_readback_watch *_w, const u8 *_rdram)
{
	u32 i;
	for (i = 0; i < _w->count; ++i)
		if (_w->word[i] != *(const u32 *)(const void *)(_rdram + _w->start + i * _w->step))
			return 0;
	return 1;
}

typedef struct gli_readback
{
	u32 slots;
	u32 next;
	u8 pending[GLI_READBACK_MAX_SLOTS];
	u8 written[GLI_READBACK_MAX_SLOTS]; /* in RDRAM, and still in its slot */
	u8 polled[GLI_READBACK_MAX_SLOTS];
	u8 undone[GLI_READBACK_MAX_SLOTS];  /* a load took its frame back */
	u32 issuedAt[GLI_READBACK_MAX_SLOTS];
	u32 writtenAt[GLI_READBACK_MAX_SLOTS];
} gli_readback;

/* @_slots slots, one to GLI_READBACK_MAX_SLOTS, none in flight */
static INLINE void gli_readback_reset(gli_readback *_r, u32 _slots)
{
	u32 i;
	_r->slots = _slots == 0 ? 1 : (_slots > GLI_READBACK_MAX_SLOTS ? GLI_READBACK_MAX_SLOTS : _slots);
	_r->next = 0;
	for (i = 0; i < GLI_READBACK_MAX_SLOTS; ++i)
		_r->pending[i] = _r->written[i] = _r->polled[i] = _r->undone[i] = 0;
}

static INLINE void gli_readback_retire(gli_readback *_r, const gli_readback_ops *_ops, u32 _slot, u32 _now)
{
	_r->pending[_slot] = 0;
	_r->written[_slot] = 1;
	_r->writtenAt[_slot] = _now;
	_ops->write(_ops->ctx, _slot);
}

/* Writes what has finished and hands back the slot to read into. */
static INLINE u32 gli_readback_begin(gli_readback *_r, const gli_readback_ops *_ops, u32 _now)
{
	u32 i;
	for (i = 0; i < _r->slots; ++i) {
		const u32 slot = (_r->next + i) % _r->slots;
		if (!_r->pending[slot])
			continue;
		if (!_ops->ready(_ops->ctx, slot, 0))
			break;
		gli_readback_retire(_r, _ops, slot, _now);
	}
	if (_r->pending[_r->next]) {
		_ops->ready(_ops->ctx, _r->next, 1);
		gli_readback_retire(_r, _ops, _r->next, _now);
	}
	_r->written[_r->next] = 0;
	return _r->next;
}

/* The read begin handed out is on its way. */
static INLINE void gli_readback_issued(gli_readback *_r, u32 _now)
{
	_r->pending[_r->next] = 1;
	_r->polled[_r->next] = _r->undone[_r->next] = 0;
	_r->issuedAt[_r->next] = _now;
	_r->next = (_r->next + 1) % _r->slots;
}

/* Writes every read in flight, waiting for each; the next slot is free
 * afterwards, for a read that is waited for at once. */
static INLINE u32 gli_readback_drain(gli_readback *_r, const gli_readback_ops *_ops, u32 _now)
{
	u32 i;
	for (i = 0; i < _r->slots; ++i) {
		const u32 slot = (_r->next + i) % _r->slots;
		if (_r->pending[slot]) {
			_ops->ready(_ops->ctx, slot, 1);
			gli_readback_retire(_r, _ops, slot, _now);
		}
	}
	_r->written[_r->next] = 0;
	return _r->next;
}

/* Writes what has finished of the reads that an earlier poll found in
 * flight, without waiting. Reads issued since are left to the next poll:
 * a game that draws every frame has its copies written by the next copy.
 * So are those of frames a load has taken back, until the clock is past
 * them: nothing has drawn since, and they are dropped. And so is, before
 * anything is written over it, a read whose RDRAM is no longer its
 * picture's: Killer Instinct Gold stops drawing and loads the fight there. */
static INLINE void gli_readback_poll(gli_readback *_r, const gli_readback_ops *_ops, u32 _now)
{
	u32 i;
	for (i = 0; i < _r->slots; ++i) {
		const u32 slot = (_r->next + i) % _r->slots;
		if (!_r->pending[slot])
			continue;
		if (_now - _r->issuedAt[slot] >= 0x80000000u)
			break;
		if (_r->undone[slot]) {
			_r->pending[slot] = 0;
			continue;
		}
		if (!_r->polled[slot]) {
			_r->polled[slot] = 1;
			break;
		}
		if (_ops->wanted != NULL) {
			const int wanted = _ops->wanted(_ops->ctx, slot);
			if (wanted == GLI_READBACK_DROP) {
				_r->pending[slot] = 0;
				continue;
			}
			if (wanted == GLI_READBACK_LEAVE)
				break;
		}
		if (!_ops->ready(_ops->ctx, slot, 0))
			break;
		gli_readback_retire(_r, _ops, slot, _now);
	}
}

/* A state was loaded, the clock now @_now. A read of that moment that was
 * written after it is written again, as the state's RDRAM is without it;
 * the reads of any other moment are not. Those of the frames just after it
 * are still written by a copy: with run-ahead, there may be no others. */
static INLINE void gli_readback_state_loaded(gli_readback *_r, u32 _now)
{
	u32 i;
	for (i = 0; i < _r->slots; ++i) {
		if (!gli_readback_is_near(_r->issuedAt[i], _now))
			_r->pending[i] = _r->written[i] = 0;
		else if (_r->written[i] && _now - _r->issuedAt[i] < 0x80000000u &&
				_r->writtenAt[i] - _now - 1u < 0x7FFFFFFFu)
			_r->pending[i] = _r->polled[i] = 1;
		if (_r->issuedAt[i] - _now - 1u < 0x7FFFFFFFu)
			_r->undone[i] = 1;
	}
}

static INLINE int gli_readback_pending(const gli_readback *_r, u32 _slot)
{
	return _r->pending[_slot];
}

#endif
