#ifndef M64P_PLUGIN_RSP_REGS_H
#define M64P_PLUGIN_RSP_REGS_H

#include <stdint.h>

/* The RSP's own registers, as no plugin in particular holds them. A task
 * that pauses goes on from these, and one that ends leaves them to the
 * next, so a savestate has them. */
struct rsp_regs
{
   uint32_t sr[32];
   uint32_t branch_target;  /* where to after the delay slot, if in one */
   uint32_t status_polls;   /* of SP_STATUS in a run before it pauses */
   uint16_t vr[32][8];
   uint16_t acc[3][8];      /* high, middle, low */
   uint16_t vco;
   uint16_t vcc;
   uint16_t vce;
   uint16_t div_in;         /* the divider's high halves */
   uint16_t div_out;
   uint16_t div_double;
   uint16_t delay_slot;
};

#define RSP_REGS_POLLS 0x7fff /* at power-on */

#ifdef __cplusplus
extern "C" {
#endif

void cxd4SaveRegs(struct rsp_regs* regs);
void cxd4LoadRegs(const struct rsp_regs* regs);
void parallelRSPSaveRegs(struct rsp_regs* regs);
void parallelRSPLoadRegs(const struct rsp_regs* regs);

/* Those of the plugin that runs the task in DMEM, and to every plugin */
void plugin_rsp_save_regs(struct rsp_regs* regs);
void plugin_rsp_load_regs(const struct rsp_regs* regs);

#ifdef __cplusplus
}
#endif

#endif
