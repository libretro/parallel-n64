/* parallel-rdp's command ring (parallel-rdp/command_ring.c) through a
 * small ring, so commands wrap all the time: every command reaches the
 * command thread whole, in order and unchanged, whether it is run where
 * it lies in the ring or copied out because it wraps, and its words stay
 * as they were for as long as it runs (the space it takes is not handed
 * back to the producer before then). The processor is a stand-in that
 * checks each command twice, before and after a stretch of work.
 *
 * The thread has a stack for a driver that compiles on it, also where the
 * platform's own default is a console's 128 KB. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>

#include "command_ring.h"
#include "rdp_worker.h"

#if defined(__GLIBC__)
#include <pthread.h>
#define HAVE_SMALL_DEFAULT
#endif

#define RING_WORDS 64u
#define COMMANDS   200000u
#define MAX_WORDS  44u /* the RDP's longest command */
#define IDLE_WORD  (3u << 24) /* Op::MetaIdle */

static unsigned next_seq;
static unsigned mismatches;
static volatile unsigned sink;

static unsigned size_of(unsigned seq)
{
	return 1u + (seq * 7u) % MAX_WORDS;
}

static uint32_t word_of(unsigned seq, unsigned i)
{
	/* the top byte is never one of the processor's meta ops */
	return (0x3fu << 24) | ((seq * 131u + i * 17u) & 0xffffffu);
}

static unsigned check(unsigned seq, unsigned num_words, const uint32_t *words)
{
	unsigned i, bad = num_words != size_of(seq);
	for (i = 0; !bad && i < num_words; i++)
		bad = words[i] != word_of(seq, i);
	return bad;
}

/* the command thread's side: runs every command, MetaIdle included */
static void run_command(void *user, unsigned num_words, const uint32_t *words)
{
	unsigned k, seq;
	(void)user;
	if (num_words == 1 && words[0] == IDLE_WORD)
		return;
	seq = next_seq++;
	mismatches += check(seq, num_words, words);
	/* a while later, the words must still be the same */
	for (k = 0; k < 200; k++)
		sink += k * words[k % num_words];
	mismatches += check(seq, num_words, words);
}

#ifdef HAVE_SMALL_DEFAULT
static size_t stack_size;

static void measure_stack(void *user, unsigned num_words, const uint32_t *words)
{
	pthread_attr_t attr;
	(void)user;
	(void)num_words;
	(void)words;
	if (pthread_getattr_np(pthread_self(), &attr) != 0)
		return;
	pthread_attr_getstacksize(&attr, &stack_size);
	pthread_attr_destroy(&attr);
}

/* as on the Switch: every thread that does not say gets 128 KB */
static int check_stack(void)
{
	static const uint32_t word = 0x3fu << 24;
	rdp_command_ring_t *ring;
	pthread_attr_t attr;
	int err;

	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128 * 1024);
	err = pthread_setattr_default_np(&attr);
	pthread_attr_destroy(&attr);
	if (err || !(ring = rdp_command_ring_new(measure_stack, NULL, RING_WORDS)))
		return 0;
	rdp_command_ring_enqueue(ring, 1, &word);
	rdp_command_ring_drain(ring);
	rdp_command_ring_free(ring);
	return stack_size >= RDP_WORKER_COMPILES;
}
#endif

int main(void)
{
	rdp_command_ring_t *ring;
	uint32_t words[MAX_WORDS];
	unsigned seq, i;

	ring = rdp_command_ring_new(run_command, NULL, RING_WORDS);
	if (!ring)
	{
		fprintf(stderr, "test_command_ring: no command thread\n");
		return 1;
	}
	for (seq = 0; seq < COMMANDS; seq++)
	{
		for (i = 0; i < size_of(seq); i++)
			words[i] = word_of(seq, i);
		rdp_command_ring_enqueue(ring, size_of(seq), words);
	}
	rdp_command_ring_drain(ring);
	rdp_command_ring_free(ring);
	if (next_seq != COMMANDS || mismatches)
	{
		fprintf(stderr, "test_command_ring: FAIL: %u of %u commands run, %u changed\n",
		        next_seq, COMMANDS, mismatches);
		return 1;
	}
#ifdef HAVE_SMALL_DEFAULT
	if (!check_stack())
	{
		fprintf(stderr, "test_command_ring: FAIL: the thread has a stack of %u KB\n",
		        (unsigned)(stack_size / 1024));
		return 1;
	}
#endif
	printf("test_command_ring: ok\n");
	return 0;
}
