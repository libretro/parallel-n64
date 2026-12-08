/* Killer Instinct Gold: the sound handed over as soon as it is made, the
 * game's side (Reduce Audio Latency).
 *
 * The addresses in these comments are the USA 1.0 cartridge's; see
 * kig_versions.h. */

#include "kig_versions.h"

#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define KIG_OF(x)         KIG_CAT(KIG_, KV, x)

typedef unsigned int kig_u32;

/* Reduce Audio Latency. The audio thread is the library's audio manager:
 * at a vertical blank its work (0x8002B034) hands the DAC the buffer the
 * work before made, asks how much the DAC has left and makes the RSP's
 * task for a buffer that brings it to what it keeps ahead; the thread then
 * waits for the RSP to be done with it (0x8002AFCC). The buffer is ready
 * from then on, and waits for the next vertical blank, a frame, to be
 * handed over. Here it is handed over when the RSP is done with it, in
 * place of the call of the work for that (0x8002AFD8), and the work at the
 * vertical blank is given no buffer before (0x8002AF94). What the DAC has
 * left is asked a frame after a hand-over, so the work makes what keeps
 * the DAC as far ahead as before. */
#define KIGS_AISET       ((int (*)(void *, kig_u32))KIG_OF(AISET))
#define KIGS_AUDIO_DONE  ((void (*)(void *))KIG_OF(AUDIO_DONE))

struct kig_audio_buffer
{
   void *kab_data;
   short kab_samples;      /* stereo samples */
};

void kig_audio_done_c(void *buffer)
{
   const struct kig_audio_buffer *made = (const struct kig_audio_buffer *)buffer;

   KIGS_AISET(made->kab_data, (kig_u32)made->kab_samples << 2);
   KIGS_AUDIO_DONE(buffer);
}
