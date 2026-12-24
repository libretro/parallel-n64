/* angrylion_rsp_accumulator_test -- the RSP's multiplies, and what they do
 * to the 48-bit accumulator, against 64-bit arithmetic.
 *
 * Every multiply and multiply-accumulate runs through the cxd4 interpreter
 * from accumulators and operands picked near the corners: the result, its
 * clamp and the accumulator left behind must be the reference's. A middle
 * slice of 0x7fff or 0x8000 under a high slice that is not its sign is the
 * corner a clamp told from the middle slice alone gets wrong. The HLE
 * emitter's own accumulating multiplies go through the same.
 *
 * Built by `make check-angrylion` (top-level Makefile), with the SSE2 paths
 * and without. Exit status 0 on pass.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "api/m64p_plugin.h"
#include "plugin/rsp_regs.h"
#include "rdp_emit_f3dtri.c"
#include "rdp_emit_f3dex2.h"
#include "rdp_emit_frontend.h"

void cxd4InitiateRSP(RSP_INFO Rsp_Info, unsigned int *CycleCount);
unsigned int cxd4DoRspCycles(unsigned int cycles);

/* referenced by the interpreter's frontend glue */
int g_rsp_force_halt = 0;
void DebugMessage(int level, const char *message, ...)
{
    (void)level; (void)message;
}

/* microcode detection the walkers beside the emitter's units call */
int s2dex1_ucode_match(const unsigned char *r, unsigned int size,
                       unsigned int ud, unsigned int ut)
{
    (void)r; (void)size; (void)ud; (void)ut;
    return 0;
}
void gsp_detect_ucode_params(GSPState *st, const unsigned char *r,
                             unsigned int size, unsigned int ud,
                             unsigned int ut)
{
    (void)st; (void)r; (void)size; (void)ud; (void)ut;
}

static unsigned char s_sp_mem[0x2000];
static unsigned char s_rdram[0x1000];
static unsigned int s_regs[32];
static uint32_t s_seed = 0x2545f491u;

static void no_op(void) { }

static uint32_t next(void)
{
    s_seed ^= s_seed << 13;
    s_seed ^= s_seed >> 17;
    s_seed ^= s_seed << 5;
    return s_seed;
}

/* a 16-bit value, half the time one of the corners */
static uint16_t pick(void)
{
    static const uint16_t corners[] = {
        0, 1, 2, 0x7ffe, 0x7fff, 0x8000, 0x8001, 0xfffe, 0xffff
    };
    uint32_t r = next();
    if (r & 0x10000)
        return (uint16_t)r;
    return corners[(r >> 20) % (sizeof(corners) / sizeof(corners[0]))];
}

static void init_plugin(void)
{
    RSP_INFO info;
    unsigned int cycles = 0;

    memset(&info, 0, sizeof(info));
    info.RDRAM = s_rdram;
    info.DMEM = s_sp_mem;
    info.IMEM = s_sp_mem + 0x1000;
    info.MI_INTR_REG = &s_regs[0];
    info.SP_MEM_ADDR_REG = &s_regs[1];
    info.SP_DRAM_ADDR_REG = &s_regs[2];
    info.SP_RD_LEN_REG = &s_regs[3];
    info.SP_WR_LEN_REG = &s_regs[4];
    info.SP_STATUS_REG = &s_regs[5];
    info.SP_DMA_FULL_REG = &s_regs[6];
    info.SP_DMA_BUSY_REG = &s_regs[7];
    info.SP_PC_REG = &s_regs[8];
    info.SP_SEMAPHORE_REG = &s_regs[9];
    info.DPC_START_REG = &s_regs[10];
    info.DPC_END_REG = &s_regs[11];
    info.DPC_CURRENT_REG = &s_regs[12];
    info.DPC_STATUS_REG = &s_regs[13];
    info.DPC_CLOCK_REG = &s_regs[14];
    info.DPC_BUFBUSY_REG = &s_regs[15];
    info.DPC_PIPEBUSY_REG = &s_regs[16];
    info.DPC_TMEM_REG = &s_regs[17];
    info.CheckInterrupts = no_op;
    info.ProcessDlistList = no_op;
    info.ProcessAlistList = no_op;
    info.ProcessRdpList = no_op;
    info.ShowCFB = no_op;
    cxd4InitiateRSP(info, &cycles);
}

/* bits 47..0 of x, signed */
static int64_t sign48(int64_t x)
{
    x &= ((int64_t)1 << 48) - 1;
    return (x ^ ((int64_t)1 << 47)) - ((int64_t)1 << 47);
}

/* What the function leaves in the accumulator, and gives. */
static uint16_t reference(unsigned funct, int64_t *acc, uint16_t vs, uint16_t vt)
{
    int64_t s = (int16_t)vs, t = (int16_t)vt, us = vs, ut = vt, old = *acc, a, top;

    if (!(funct & 8))
        old = 0;
    switch (funct & 7)
    {
        case 0: case 1: a = s * t * 2 + ((funct & 8) ? 0 : 0x8000); break;
        case 4:         a = (us * ut) >> 16;                        break;
        case 5:         a = s * ut;                                 break;
        case 6:         a = us * t;                                 break;
        default:        a = s * t * 65536;                          break;
    }
    a    = sign48(old + a);
    *acc = a;
    top  = (a - (a & 0xffff)) / 65536;
    switch (funct & 7)
    {
        case 1:         return (uint16_t)(top < 0 ? 0 : top > 32767 ? 0xffff : top);
        case 4: case 6: return (uint16_t)(top < -32768 ? 0 : top > 32767 ? 0xffff : a & 0xffff);
        default:        return (uint16_t)(top < -32768 ? -32768 : top > 32767 ? 32767 : top);
    }
}

static unsigned check(const char *name, unsigned funct,
        void (*emitter)(F3dVu *u, int vd, int vs, int vt, int e))
{
    unsigned pass, failures = 0;
    struct rsp_regs regs;
    static F3dVu u;
    uint32_t op = 0x4a000000u | (2u << 16) | (1u << 11) | (3u << 6) | funct;

    memcpy(s_sp_mem + 0x1000, &op, 4);
    op = 0x0000000du; /* break */
    memcpy(s_sp_mem + 0x1004, &op, 4);
    memset(&regs, 0, sizeof(regs));
    regs.status_polls = RSP_REGS_POLLS;
    for (pass = 0; pass < 20000; pass++)
    {
        uint16_t acc[3][8], vs[8], vt[8];
        int i;

        for (i = 0; i < 8; i++)
        {
            acc[0][i] = pick(); acc[1][i] = pick(); acc[2][i] = pick();
            vs[i] = pick(); vt[i] = pick();
        }
        if (emitter)
        {
            memcpy(u.acch, acc[0], 16); memcpy(u.accm, acc[1], 16); memcpy(u.accl, acc[2], 16);
            memcpy(u.v[1], vs, 16); memcpy(u.v[2], vt, 16);
            emitter(&u, 3, 1, 2, 0);
            memcpy(regs.acc[0], u.acch, 16); memcpy(regs.acc[1], u.accm, 16); memcpy(regs.acc[2], u.accl, 16);
            memcpy(regs.vr[3], u.v[3], 16);
        }
        else
        {
            memcpy(regs.acc, acc, sizeof(acc));
            memcpy(regs.vr[1], vs, 16); memcpy(regs.vr[2], vt, 16);
            cxd4LoadRegs(&regs);
            s_regs[5] = 0;
            s_regs[8] = 0;
            cxd4DoRspCycles(1000);
            cxd4SaveRegs(&regs);
        }
        for (i = 0; i < 8; i++)
        {
            int64_t a = sign48(((int64_t)acc[0][i] << 32) | ((int64_t)acc[1][i] << 16) | acc[2][i]);
            int64_t left;
            uint16_t want = reference(funct, &a, vs[i], vt[i]);
            left = sign48(((int64_t)regs.acc[0][i] << 32) | ((int64_t)regs.acc[1][i] << 16) | regs.acc[2][i]);
            if (regs.vr[3][i] != want || left != a)
            {
                if (!failures)
                    printf("FAIL: %s from %04x %04x %04x, %04x x %04x: %04x, not %04x%s\n", name,
                           acc[0][i], acc[1][i], acc[2][i], vs[i], vt[i], regs.vr[3][i], want,
                           left != a ? ", and another accumulator" : "");
                failures++;
            }
        }
    }
    return failures;
}

int main(void)
{
    unsigned failures = 0;

    init_plugin();
    failures += check("VMULF", 0x00, 0);
    failures += check("VMULU", 0x01, 0);
    failures += check("VMUDL", 0x04, 0);
    failures += check("VMUDM", 0x05, 0);
    failures += check("VMUDN", 0x06, 0);
    failures += check("VMUDH", 0x07, 0);
    failures += check("VMACF", 0x08, 0);
    failures += check("VMACU", 0x09, 0);
    failures += check("VMADL", 0x0c, 0);
    failures += check("VMADM", 0x0d, 0);
    failures += check("VMADN", 0x0e, 0);
    failures += check("VMADH", 0x0f, 0);
    failures += check("the emitter's VMADL", 0x0c, vmadl_);
    failures += check("the emitter's VMADM", 0x0d, vmadm_);
    failures += check("the emitter's VMADN", 0x0e, vmadn_);
    failures += check("the emitter's VMADH", 0x0f, vmadh_);
    if (failures)
        return 1;
    printf("angrylion_rsp_accumulator_test: all checks passed\n");
    return 0;
}
