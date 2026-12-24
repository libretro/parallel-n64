/* rdp_emit_state.h -- the display-list walkers in a savestate.
 *
 * A microcode that pauses in the middle of its task keeps its place and what
 * it has loaded in the RSP. The walkers that stand in for it keep them in
 * their own variables, and each names its variables once, for saving and
 * loading alike. 32-bit words are little-endian in the state; addresses of
 * this process are never in it.
 */
#ifndef RDP_EMIT_STATE_H
#define RDP_EMIT_STATE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

/* What the walkers write, all of them, to the byte. When this has to change,
 * so does the savestate's version. */
#define RDP_EMIT_STATE_SIZE 37738u

typedef struct RdpEmitState
{
    unsigned char *at;
    unsigned char *end;
    int            load;    /* 1 out of the state, 0 into it */
} RdpEmitState;

static INLINE void rdp_emit_state_put(RdpEmitState *st, void *data,
                                      size_t count, size_t size)
{
    unsigned char *host = (unsigned char *)data;
    size_t bytes = count * size;
    if ((size_t)(st->end - st->at) < bytes)
    {
        st->at = st->end;
        return;
    }
#ifdef MSB_FIRST
    {
        size_t i;
        for (i = 0; i < bytes; i++)
        {
            size_t swapped = i ^ (size - 1u);
            if (st->load)
                host[swapped] = st->at[i];
            else
                st->at[i] = host[swapped];
        }
    }
#else
    if (st->load)
        memcpy(host, st->at, bytes);
    else
        memcpy(st->at, host, bytes);
#endif
    st->at += bytes;
}

/* a variable or an array of the size named */
#define ST_WORDS(st, v)  rdp_emit_state_put((st), &(v), sizeof(v) / 4u, 4u)
#define ST_HALVES(st, v) rdp_emit_state_put((st), &(v), sizeof(v) / 2u, 2u)
#define ST_BYTES(st, v)  rdp_emit_state_put((st), &(v), sizeof(v), 1u)
#define ST_LONG(st, v)   rdp_emit_state_put((st), &(v), sizeof(v) / 8u, 8u)

/* the members of a struct from one to another, which are all 32-bit */
#define ST_MEMBERS(st, p, type, first, last) \
    rdp_emit_state_put((st), (unsigned char *)(p) + offsetof(type, first), \
        (offsetof(type, last) + sizeof((p)->last) - offsetof(type, first)) \
        / 4u, 4u)

/* An index out of a state is no better than the state */
#define ST_LIMIT(st, v, most) \
    do { if ((st)->load && (unsigned int)(v) > (unsigned int)(most)) \
             (v) = 0; } while (0)

/* One for each file that has any */
void rdp_emit_state_setup(RdpEmitState *st);                /* rdp_emit.c */
void rdp_emit_state_bridge(RdpEmitState *st);
void rdp_emit_state_rsp(RdpEmitState *st);
void rdp_emit_state_frontend(RdpEmitState *st);
void rdp_emit_state_s2dex(RdpEmitState *st);
void rdp_emit_state_f3dex2(RdpEmitState *st);
void rdp_emit_state_rs(RdpEmitState *st);
void rdp_emit_state_naboo(RdpEmitState *st);
void rdp_emit_state_zboss(RdpEmitState *st);

const unsigned char *f3dex2_cbfd_dmem(void);

/* A walk that was paused is not gone on with */
void f3dex2_stream_drop(void);
int  f3dex2_stream_paused(void);
void rs_stream_drop(void);
int  rs_stream_paused(void);
void naboo_drop(void);
void zboss_drop(void);

/* All of them (rdp_emit_hle.c): RDP_EMIT_STATE_SIZE bytes. Nothing is
 * written past the size given; the number returned is what was written. */
size_t rdp_emit_hle_save(unsigned char *state, size_t size);
void   rdp_emit_hle_load(const unsigned char *state, size_t size);
void   rdp_emit_hle_drop(void);

#endif /* RDP_EMIT_STATE_H */
