/* cxd4_vector_test -- the RSP interpreter's vector unit against what each
 * instruction is to do, written out a lane or a byte at a time.
 *
 * Every computational instruction but the multiplies and divides, which
 * angrylion_rsp_accumulator_test and angrylion_divide_test go through, is run
 * with every element from flags, an accumulator and operands picked near the
 * corners. Every load and store is run from every address of 32 around the end
 * of DMEM with every element. What n64-systemtest reads off a console is where
 * the rules here come from.
 *
 * Built by `make check-cxd4-vector` (top-level Makefile), with the SSE2 paths
 * and without. Exit status 0 on pass.
 */
#include "rsp.c"

int g_rsp_force_halt = 0;
void DebugMessage(int level, const char *message, ...)
{
    (void)level; (void)message;
}

static u32 s_memory[0x2000 / 4];
static u32 s_seed = 0x2545f491u;
static unsigned int s_wrong, s_run;

static u32 next(void)
{
    s_seed ^= s_seed << 13 & 0xffffffffu;
    s_seed ^= s_seed >> 17;
    s_seed ^= s_seed << 5 & 0xffffffffu;
    return s_seed;
}

static int near_a_corner(void)
{
    static const int corner[8] = { 0, 0, 0x7fff, -0x8000, 1, -1, 0x4000, 0x20 };
    const u32 r = next();

    if ((r & 3) == 0)
        return (int)(r >> 16) - 0x8000;
    return (i16)(corner[r >> 4 & 7] + (int)(r >> 8 & 3) - 1);
}

/* the byte order the registers and DMEM are kept in */
static unsigned int lane_byte(const i16 *v, unsigned int i)
{
    return (u16)v[i >> 1] >> (i & 1 ? 0 : 8) & 0xff;
}
static void set_lane_byte(i16 *v, unsigned int i, unsigned int byte)
{
    const unsigned int other = (u16)v[i >> 1];

    v[i >> 1] = (i16)(i & 1 ? (other & 0xff00) | byte : (other & 0x00ff) | byte << 8);
}
static unsigned int dmem_byte(unsigned int addr)
{
    return DMEM[BES(addr & 0xfff)];
}

struct machine { i16 v[32][N], acc[3][N], ne[N], co[N], clip[N], comp[N], vce[N]; };

static void take(struct machine *m)
{
    int i, k;

    for (i = 0; i < 32; i++)
        for (k = 0; k < N; k++)
            m->v[i][k] = VR[i][k];
    memcpy(m->acc, VACC, sizeof(m->acc));
    memcpy(m->ne, cf_ne, sizeof(m->ne));
    memcpy(m->co, cf_co, sizeof(m->co));
    memcpy(m->clip, cf_clip, sizeof(m->clip));
    memcpy(m->comp, cf_comp, sizeof(m->comp));
    memcpy(m->vce, cf_vce, sizeof(m->vce));
}

static int clamped(int x)
{
    return x < -32768 ? -32768 : x > 32767 ? 32767 : x;
}

/* one lane of the named instructions; returns 0 for a code that has no rule here */
static int lane(struct machine *m, int func, int vs_number, int s, int t, int i, int *result)
{
    const int ne = m->ne[i], co = m->co[i], clip = m->clip[i], comp = m->comp[i], ce = m->vce[i];
    int wide, low = 0, d = 0, flags = 1; /* flags: a select, which clears $vco */
    i64 acc = ((i64)m->acc[HI][i] * 65536 + (u16)m->acc[MD][i]) * 65536 + (u16)m->acc[LO][i];

    switch (func) {
    case 002: case 012: /* VRNDP, VRNDN */
        if ((acc < 0) == (func == 012))
            acc += vs_number & 1 ? (i64)t * 65536 : t;
        m->acc[HI][i] = (i16)(acc >> 32);
        m->acc[MD][i] = (i16)(acc >> 16);
        m->acc[LO][i] = (i16)acc;
        *result = clamped((s32)(acc >> 16));
        return 1;
    case 003: case 013: /* VMULQ, VMACQ */
        wide = func == 003 ? s * t : (s32)(acc >> 16);
        if (func == 003)
            wide += wide < 0 ? 31 : 0;
        else if (!(wide & 32))
            wide += wide < 0 ? 32 : wide >= 32 ? -32 : 0;
        m->acc[HI][i] = (i16)(wide >> 16);
        m->acc[MD][i] = (i16)wide;
        if (func == 003)
            m->acc[LO][i] = 0;
        *result = clamped(wide >> 1) & ~15;
        return 1;
    case 020: low = s + t + co; d = clamped(low); break;
    case 021: low = s - t - co; d = clamped(low); break;
    case 023: low = s < 0 ? -t : s > 0 ? t : 0; d = clamped(low); flags = 0; break;
    case 024:
        low = d = (i16)(s + t);
        m->ne[i] = 0;
        m->co[i] = (u16)s + (u16)t > 0xffff;
        flags = 0;
        break;
    case 025:
        low = d = (i16)(s - t);
        m->ne[i] = s != t;
        m->co[i] = (u16)s < (u16)t;
        flags = 0;
        break;
    case 040: case 041: case 042: case 043: /* VLT, VEQ, VNE, VGE */
        m->comp[i] = func == 040 ? s < t || (s == t && ne && co)
                   : func == 041 ? s == t && !ne
                   : func == 042 ? s != t || ne
                   : s > t || (s == t && !(ne && co));
        m->clip[i] = 0;
        low = d = func == 041 ? t : func == 042 ? s : m->comp[i] ? s : t;
        break;
    case 044: /* VCL */
        if (co) {
            const int sum = (u16)s + (u16)t;
            if (!ne)
                m->comp[i] = ce ? !(sum & 0xffff) || sum < 0x10000 : !(sum & 0xffff) && sum < 0x10000;
            low = d = m->comp[i] ? (i16)-t : s;
        } else {
            if (!ne)
                m->clip[i] = (u16)s >= (u16)t;
            low = d = m->clip[i] ? t : s;
        }
        m->vce[i] = 0;
        break;
    case 045: /* VCH */
        if ((s ^ t) < 0) {
            m->comp[i] = s + t <= 0;
            m->clip[i] = t < 0;
            m->co[i] = 1;
            m->ne[i] = s + t != 0 && s + t != -1;
            m->vce[i] = s + t == -1;
            low = d = m->comp[i] ? (i16)-t : s;
        } else {
            m->comp[i] = t < 0;
            m->clip[i] = s - t >= 0;
            m->co[i] = 0;
            m->ne[i] = s != t;
            m->vce[i] = 0;
            low = d = m->clip[i] ? t : s;
        }
        flags = 0;
        break;
    case 046: /* VCR */
        if ((s ^ t) < 0) {
            m->comp[i] = s + t + 1 <= 0;
            m->clip[i] = t < 0;
            low = d = m->comp[i] ? ~t : s;
        } else {
            m->comp[i] = t < 0;
            m->clip[i] = s - t >= 0;
            low = d = m->clip[i] ? t : s;
        }
        m->vce[i] = 0;
        break;
    case 047: low = d = comp ? s : t; break;
    case 050: low = d = s & t; flags = 0; break;
    case 051: low = d = ~(s & t); flags = 0; break;
    case 052: low = d = s | t; flags = 0; break;
    case 053: low = d = ~(s | t); flags = 0; break;
    case 054: low = d = s ^ t; flags = 0; break;
    case 055: low = d = ~(s ^ t); flags = 0; break;
    case 022: case 026: case 027: case 030: case 031: case 032: case 033: case 034: case 036: case 037:
    case 056: case 057: case 070: case 071: case 072: case 073: case 074: case 075: case 076:
        low = s + t; flags = 0; break; /* no name */
    default:
        return 0;
    }
    (void)clip;
    if (flags)
        m->ne[i] = m->co[i] = 0;
    m->acc[LO][i] = (i16)low;
    *result = d;
    return 1;
}

static int source_lane(int e, int i)
{
    return e < 2 ? i : e < 4 ? (i & 6) + (e & 1) : e < 8 ? (i & 4) + (e & 3) : e & 7;
}

static const char *const s_name[64] = {
    "VMULF", "VMULU", "VRNDP", "VMULQ", "VMUDL", "VMUDM", "VMUDN", "VMUDH",
    "VMACF", "VMACU", "VRNDN", "VMACQ", "VMADL", "VMADM", "VMADN", "VMADH",
    "VADD", "VSUB", "VSUT", "VABS", "VADDC", "VSUBC", "VADDB", "VSUBB",
    "VACCB", "VSUCB", "VSAD", "VSAC", "VSUM", "VSAW", "V30", "V31",
    "VLT", "VEQ", "VNE", "VGE", "VCL", "VCH", "VCR", "VMRG",
    "VAND", "VNAND", "VOR", "VNOR", "VXOR", "VNXOR", "V46", "V47",
    "VRCP", "VRCPL", "VRCPH", "VMOV", "VRSQ", "VRSQL", "VRSQH", "VNOP",
    "VEXTT", "VEXTQ", "VEXTN", "V59", "VINST", "VINSQ", "VINSN", "VNULL"
};

static void compute(int func)
{
    static struct machine want, got;
    unsigned int wrong = 0;
    int k, i, e;

    for (k = 0; k < 16 * 4000; k++) {
        const int vs = next() % 3, vt = next() % 3, vd = next() % 4;

        e = k & 15;
        for (i = 0; i < 4 * N; i++)
            VR[i / N][i % N] = (i16)near_a_corner();
        for (i = 0; i < 3 * N; i++)
            VACC[i / N][i % N] = (i16)near_a_corner();
        for (i = 0; i < N; i++) {
            const u32 r = next();
            cf_ne[i] = r >> 4 & 1; cf_co[i] = r >> 5 & 1; cf_clip[i] = r >> 6 & 1;
            cf_comp[i] = r >> 7 & 1; cf_vce[i] = r >> 8 & 1;
        }
        take(&want);
        got = want;
        for (i = 0; i < N; i++) {
            const int t = got.v[vt][source_lane(e, i)];
            int d;

            if (func == 063) { /* VMOV:  one lane, numbered by vs */
                want.acc[LO][i] = (i16)t;
                if (i == (vs & 7))
                    want.v[vd][i] = (i16)t;
            } else if (func != 067 && func != 077) { /* the two that do nothing */
                if (!lane(&want, func, vs, got.v[vs][i], t, i, &d))
                    return;
                want.v[vd][i] = (i16)d;
            }
        }
        inst_word = 0x4a000000u | (u32)e << 21 | (u32)vt << 16 | (u32)vs << 11 | (u32)vd << 6 | (u32)func;
        COP2(inst_word);
        take(&got);
        wrong += memcmp(&want, &got, sizeof(want)) != 0;
    }
    ++s_run;
    if (wrong)
        printf("  %s: %u of %d wrong\n", s_name[func], wrong, k);
    s_wrong += wrong != 0;
}

/*
 * Transfers, as (register, byte of it, address) for each byte in turn.
 */
static const char *const s_load[12] = { "LBV", "LSV", "LLV", "LDV", "LQV", "LRV", "LPV", "LUV", "LHV", "LFV", "", "LTV" };
static const char *const s_store[12] = { "SBV", "SSV", "SLV", "SDV", "SQV", "SRV", "SPV", "SUV", "SHV", "SFV", "SWV", "STV" };

static void load(i16 (*v)[N], int op, unsigned int vt, unsigned int e, unsigned int addr)
{
    const unsigned int around = addr & ~7u, first = (addr & 7) - e;
    i16 other[N];
    unsigned int i, from = e, to = 16;

    switch (op) {
    case 0: case 1: case 2: case 3:
        to = e + (1u << op);
        break;
    case 4:
        to = e + 16 - (addr & 15);
        break;
    case 5:
        from = 16 - (addr & 15) + e;
        addr &= ~15u;
        break;
    case 6: case 7:
        for (i = 0; i < N; i++)
            v[vt][i] = (i16)(dmem_byte(around + (first + i & 15)) << (op == 6 ? 8 : 7));
        return;
    case 8:
        for (i = 0; i < N; i++)
            v[vt][i] = (i16)(dmem_byte(around + (first + 2 * i & 15)) << 7);
        return;
    case 9:
        for (i = 0; i < N; i++)
            other[i] = (i16)(dmem_byte(around + (first + 4 * i + (i & 4 ? 8 : 0) & 15)) << 7);
        for (i = e; i < e + 8 && i < 16; i++)
            set_lane_byte(v[vt], i, lane_byte(other, i));
        return;
    default:
        for (i = 0; i < 16; i++)
            set_lane_byte(v[(vt & ~7u) + (e / 2 + i / 2 & 7)], i, dmem_byte(around + (e + (addr & 8) + i & 15)));
        return;
    }
    for (i = from; i < to && i < 16; i++)
        set_lane_byte(v[vt], i, dmem_byte(addr + i - from));
}

static void store_all(unsigned char *mem, int op, unsigned int vt, unsigned int e, unsigned int addr)
{
    static const char fourth[16][5] = { /* SFV's lanes */
        "0123", "6745", "....", "....", "1230", "7456", "....", "....",
        "4567", "....", "....", "3012", "5674", "....", "....", "0123" };
    const unsigned int around = addr & ~7u, off = addr & 7;
    unsigned int i, count = 16, from = e;

    switch (op) {
    case 0: case 1: case 2: case 3:
        count = 1u << op;
        break;
    case 4:
        count = 16 - (addr & 15);
        break;
    case 5:
        count = addr & 15;
        from = e + 16 - count;
        addr &= ~15u;
        break;
    case 6: case 7:
        for (i = e; i < e + 8; i++)
            mem[addr + i - e & 0xfff] = (unsigned char)((u16)VR[vt][i & 7] >> (((i & 15) < 8) == (op == 6) ? 8 : 7));
        return;
    case 8:
        for (i = 0; i < 16; i += 2)
            mem[around + (off + i & 15) & 0xfff] =
                (unsigned char)(lane_byte(VR[vt], e + i & 15) << 1 | lane_byte(VR[vt], e + i + 1 & 15) >> 7);
        return;
    case 9:
        for (i = 0; i < 4; i++)
            mem[around + (off + 4 * i & 15) & 0xfff] =
                (unsigned char)(fourth[e][i] == '.' ? 0 : (u16)VR[vt][fourth[e][i] - '0'] >> 7);
        return;
    case 10:
        for (i = 0; i < 16; i++)
            mem[around + (off + i & 15) & 0xfff] = (unsigned char)lane_byte(VR[vt], e + i & 15);
        return;
    default:
        e &= ~1u;
        for (i = 0; i < 16; i++)
            mem[around + (off - e + i & 15) & 0xfff] = (unsigned char)lane_byte(VR[(vt & ~7u) + i / 2], i - e & 15);
        return;
    }
    for (i = 0; i < count; i++)
        mem[addr + i & 0xfff] = (unsigned char)lane_byte(VR[vt], from + i & 15);
}

static void transfer(int op, int is_store)
{
    static struct machine before, want, got;
    static unsigned char mem[0x1000];
    unsigned int e, k, i, wrong = 0, first = 0;

    for (e = 0; e < 16; e++)
        for (k = 0; k < 96; k++) {
            const unsigned int vt = next() & 31, addr = 0xfe0 + (k & 31) & 0xfff;

            for (i = 0; i < 0x1000 / 4; i++)
                if (i < 16 || i >= 0x1000 / 4 - 16)
                    s_memory[i] = next();
            for (i = 0; i < 32 * N; i++)
                VR[i / N][i % N] = (i16)next();
            for (i = 0; i < 0x1000; i++)
                mem[i] = (unsigned char)dmem_byte(i);
            take(&before);
            want = before;
            if (is_store)
                store_all(mem, op, vt, e, addr);
            else
                load(want.v, op, vt, e, addr);
            /* the address from a register and an offset below or above it */
            SR[5] = addr - ((int)(k % 3) - 1) * (op < 4 ? 1 << op : op < 8 && op > 5 ? 8 : 16);
            (is_store ? SWC2 : LWC2)[op](vt, e, (int)(k % 3) - 1, 5);
            take(&got);
            for (i = 0; i < 0x1000 && mem[i] == dmem_byte(i); i++)
                ;
            if (memcmp(&want, &got, sizeof(want)) || i != 0x1000) {
                if (!wrong++)
                    first = e << 16 | addr;
            }
        }
    ++s_run;
    if (wrong)
        printf("  %s: %u of %d wrong, the first at element %u address %03x\n",
               (is_store ? s_store : s_load)[op], wrong, 16 * 96, first >> 16, first & 0xfff);
    s_wrong += wrong != 0;
}

/* scalar instructions, run from IMEM */
static void scalar(const char *what, const u32 *code, unsigned int count, unsigned int reg, u32 want)
{
    unsigned int i;

    for (i = 0; i < 0x1000 / 4; i++)
        s_memory[0x400 + i] = 0x0000000d; /* BREAK */
    for (i = 0; i < count; i++)
        s_memory[0x400 + i] = code[i];
    memset(SR, 0, sizeof(SR));
    *CR[0x4] = 0;
    GET_RCP_REG(SP_PC_REG) = 0;
    for (i = 0; i < 16 && !(*CR[0x4] & SP_STATUS_BROKE); i++) { /* it may give the CPU a turn */
        *CR[0x4] = 0;
        run_task();
    }
    ++s_run;
    if (SR[reg] != want) {
        printf("  %s: %08x, not %08x\n", what, (unsigned int)SR[reg], (unsigned int)want);
        ++s_wrong;
    }
}

#define ADDIU_(rt, rs, imm) (0x24000000u | (u32)(rs) << 21 | (u32)(rt) << 16 | ((u32)(imm) & 0xffff))

int main(void)
{
    static unsigned int regs[32];
    RSP_INFO info;
    unsigned int i;

    memset(&info, 0, sizeof(info));
    for (i = 0; i < NUMBER_OF_CP0_REGISTERS; i++)
        CR[i] = &regs[i];
    info.SP_SEMAPHORE_REG = &regs[7];
    info.SP_STATUS_REG = &regs[4];
    info.SP_PC_REG = &regs[16];
    info.MI_INTR_REG = &regs[17];
    RSP_INFO_NAME = info;
    DMEM = (pu8)s_memory;
    IMEM = DMEM + 0x1000;
    MF_SP_STATUS_TIMEOUT = 32767;

    for (i = 0; i < 64; i++)
        compute((int)i);
    for (i = 0; i < 12; i++) {
        if (i != 10) /* LWV loads nothing */
            transfer((int)i, 0);
        transfer((int)i, 1);
    }
    {
        static const u32 sltiu[] = { ADDIU_(1, 0, -16), 0x2c22fff1u };
        static const u32 lwu[] = { ADDIU_(1, 0, 0x1234), 0xac010010u, 0x9c020010u };
        static const u32 bltzal[] = { ADDIU_(31, 0, -1), 0x07f00002u, 0, ADDIU_(2, 2, 1) };
        static const u32 bgezal[] = { ADDIU_(31, 0, -1), 0x07f10002u, 0, ADDIU_(2, 2, 1) };
        static const u32 jalr[] = { ADDIU_(3, 0, 16), 0x00601809u, 0, ADDIU_(2, 2, 1), ADDIU_(2, 2, 2) };
        static const u32 semaphore[] = { 0x40803800u, 0x40013800u, 0x40023800u, 0x00221023u };

        scalar("SLTIU against a negative number", sltiu, 2, 2, 1);
        scalar("LWU", lwu, 3, 2, 0x1234);
        scalar("BLTZAL on the link register", bltzal, 4, 2, 0);
        scalar("BGEZAL on the link register", bgezal, 4, 2, 1);
        scalar("JALR to the register it links", jalr, 5, 2, 2);
        scalar("the semaphore, first and second read", semaphore, 4, 2, 0xffffffffu);
    }
    printf("cxd4_vector_test: %u of %u wrong\n", s_wrong, s_run);
    return s_wrong ? 1 : 0;
}
