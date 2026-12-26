#ifndef MTLSIM_H
#define MTLSIM_H

/* A stand-in for Metal and the Objective-C runtime, for a machine that is
 * no Mac (tools/lrhost_metal.c).
 *
 * mtlsim.c takes the messages mtl_renderer.c sends, holds them to what
 * Metal asks of its caller - who owns an object and for how long, what a
 * pass, a pipeline state and a draw have to agree on, what has to be bound
 * and of which kind, what a copy may span, what this system has - and does
 * what comes of them in software, by running the shaders: air_native.py
 * turns the AIR the core made, the very bytes it hands to
 * newLibraryWithData:, into this machine's code. Whether Apple's Metal
 * takes that AIR only shows on a Mac.
 *
 * Command buffers run in the order they were committed, as late as the
 * frontend says or somebody waits: what one reads is read when it runs, so
 * memory written again too soon shows. x86-64 only. */

#include <stddef.h>
#include <stdint.h>

/* a rule was broken: said, counted, and the run fails */
void mtlsim_error(const char *fmt, ...);
extern unsigned mtlsim_errors;

/* --- what air_native.py makes of the shaders ----------------------------- */
enum
{
   MTLSIM_VERTEX_INPUT = 1,  /* index: its location; comps; uint */
   MTLSIM_VARYING,           /* index: 0 with the perspective, 1 flat, 2 on the screen; comps; uint; name */
   MTLSIM_POSITION,
   MTLSIM_BUFFER,            /* index */
   MTLSIM_TEXTURE,           /* index; comps: 1 multisampled, 2 an array, 3 written; uint */
   MTLSIM_SAMPLER,           /* index */
   MTLSIM_CLIP,
   MTLSIM_TARGET,            /* index; comps; uint */
   MTLSIM_DEPTH,
   MTLSIM_COLOR,             /* index: what the pixel has in that attachment */
   MTLSIM_WORDS,             /* index; comps: 1 read, 2 written too; its pointer is an mtlsim_words_t's */
   MTLSIM_THREAD,            /* index: in the grid, the group's in it, in the group, its number there; comps */
   MTLSIM_VERTEX_ID
};

/* a buffer of words, and how many there are: @words NULL, or one asked for
 * past the last, is mtlsim_word's to answer */
typedef struct mtlsim_words
{
   uint32_t *words;
   uint32_t  count;
} mtlsim_words_t;

typedef struct mtlsim_arg
{
   int kind, index, comps, uint;
   const char *name;
} mtlsim_arg_t;

typedef struct mtlsim_function
{
   const char *file, *name;
   int stage;                       /* 0 vertex, 1 fragment, 2 kernel */
   /* the library it is in, as the core made it: its size, its FNV-1a */
   unsigned lib_size;
   uint64_t lib_hash;
   /* values 16 bytes apart, the resources' pointers, the results 16
    * bytes apart */
   void (*run)(const float *in, void *const *res, float *out);
   const mtlsim_arg_t *args, *outs;
   unsigned num_args, num_outs;
} mtlsim_function_t;

/* each library air_native.py builds has these two:
 *   const mtlsim_function_t mtlsim_functions[];
 *   const unsigned mtlsim_num_functions; */

/* called by the shaders */
void mtlsim_sample(const void *texture, const void *sampler, float u, float v, int has_level, float level, void *out);
void mtlsim_read(const void *texture, int x, int y, int level, int sample, void *out);
int mtlsim_size(const void *texture, int side, int level);
float mtlsim_derivative(int down, float x);
float mtlsim_sine(float x);
void mtlsim_discard(void);
void mtlsim_expect(_Bool is);
/* and by kernels, and by what reads buffers of words */
uint32_t *mtlsim_word(const mtlsim_words_t *buffer, int index);
int mtlsim_element(int index, int count); /* of an array of the kernel's own: one there is */
void mtlsim_read_layer(const void *texture, int x, int y, int layer, int level, void *out);
void mtlsim_write(const void *texture, int x, int y, int level, const void *in);
void mtlsim_barrier(int memory, int scope);

#endif
