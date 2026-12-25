#ifdef DEBUG_JIT
#include "debug_rsp.hpp"
#else
#include "rsp_jit.hpp"
#endif
#include <stdint.h>

#include "m64p_plugin.h"
#include "rsp_1.1.h"
#include "plugin/rsp_regs.h"

#define RSP_PARALLEL_VERSION 0x0101
#define RSP_PLUGIN_API_VERSION 0x020000

namespace RSP
{
RSP_INFO rsp;
#ifdef DEBUG_JIT
RSP::CPU cpu;
#else
RSP::JIT::CPU cpu;
#endif
short MFC0_count[32];
int SP_STATUS_TIMEOUT;
/* The program set SP_STATUS_HALT with a write of its own */
int halted_itself;
} // namespace RSP

extern "C"
{
	/* Defined by the libretro frontend (libretro.c); set in
	 * retro_unload_game while content is being torn down. The run loop
	 * below bails on it instead of spinning until a SP_STATUS_HALT that a
	 * half-finished task may never set. */
	extern int g_rsp_force_halt;
	// Hack entry point to use when loading savestates when we're tracing.
	void rsp_clear_registers()
	{
		memset(RSP::cpu.get_state().sr, 0, sizeof(uint32_t) * 32);
		memset(&RSP::cpu.get_state().cp2, 0, sizeof(RSP::cpu.get_state().cp2));
	}

#ifdef INTENSE_DEBUG
	// Need super-fast hash here.
	static uint64_t hash_imem(const uint8_t *data, size_t size)
	{
		uint64_t h = 0xcbf29ce484222325ull;
		size_t i;
		for (i = 0; i < size; i++)
			h = (h * 0x100000001b3ull) ^ data[i];
		return h;
	}

	void log_rsp_mem_parallel(void)
	{
		fprintf(stderr, "IMEM HASH: 0x%016llx\n", hash_imem(RSP::rsp.IMEM, 0x1000));
		fprintf(stderr, "DMEM HASH: 0x%016llx\n", hash_imem(RSP::rsp.DMEM, 0x1000));
	}
#endif

	EXPORT unsigned int CALL parallelRSPDoRspCycles(unsigned int cycles)
	{
		if (g_rsp_force_halt)
			return 0;
		if (*RSP::rsp.SP_STATUS_REG & (SP_STATUS_HALT | SP_STATUS_BROKE))
			return 0;

		// We don't know if Mupen from the outside invalidated our IMEM.
		RSP::cpu.invalidate_imem();

		// Run CPU until we either break or we need to fire an IRQ.
		RSP::cpu.get_state().pc = *RSP::rsp.SP_PC_REG & 0xfff;

#ifdef INTENSE_DEBUG
		fprintf(stderr, "RUN TASK: %u\n", RSP::cpu.get_state().pc);
		log_rsp_mem_parallel();
#endif

		for (auto &count : RSP::MFC0_count)
			count = 0;
		RSP::halted_itself = 0;

		while (!(*RSP::rsp.SP_STATUS_REG & SP_STATUS_HALT))
		{
			if (g_rsp_force_halt)
				break;
			auto mode = RSP::cpu.run();
			if (mode == RSP::MODE_CHECK_FLAGS && (*RSP::cpu.get_state().cp0.irq & 1))
				break;
		}

		*RSP::rsp.SP_PC_REG = 0x04001000 | (RSP::cpu.get_state().pc & 0xffc);

		// From CXD4.
		if (*RSP::rsp.SP_STATUS_REG & SP_STATUS_BROKE)
			return cycles;
		else if (*RSP::cpu.get_state().cp0.irq & 1)
			RSP::rsp.CheckInterrupts();
		/* Do NOT early-return here on SP_STATUS_HALT.  A task that stops
		 * without executing BREAK (an F3DEX-style yield, or an internal
		 * MFC0 timeout/semaphore guard in cp0.cpp) leaves SP_STATUS_HALT
		 * set purely as a signal to exit the run loop above -- it is a
		 * transient, not a real halt.  cxd4's module.c never returns on it;
		 * it always falls through to clear the bit (see below), and this
		 * wrapper is meant to mirror cxd4 ("From CXD4").  Returning early
		 * leaves HALT set, which makes do_SP_Task() in the core skip the
		 * "(HALT|BROKE)==0" branch that raises MI_INTR_SP.  With no SP
		 * interrupt the game's CPU never learns the task yielded, so it
		 * never resumes the RSP and the machine deadlocks after the first
		 * yielding task.  This is exactly what stalled Gauntlet Legends,
		 * World Driver Championship and Stunt Racer 64 under paraLLEl while
		 * they booted fine under cxd4 (verified: identical framebuffers
		 * once this bit is cleared). */
		else if (RSP::halted_itself)
		{
		}
		else if (*RSP::rsp.SP_SEMAPHORE_REG != 0) // Semaphore lock fixes.
		{
		}
		else
			RSP::SP_STATUS_TIMEOUT = 16; // From now on, wait 16 times, not 0x7fff

		// That one stays, until the CPU clears it.
		if (RSP::halted_itself)
			return cycles;

		// CPU restarts with the correct SIGs.
		*RSP::rsp.SP_STATUS_REG &= ~SP_STATUS_HALT;

		return cycles;
	}

	EXPORT void CALL parallelRSPRomClosed(void)
	{
		*RSP::rsp.SP_PC_REG = 0x00000000;
	}

	void parallelRSPSaveRegs(struct rsp_regs *regs)
	{
		const RSP::CPUState &state = RSP::cpu.get_state();

		memcpy(regs->sr, state.sr, sizeof(regs->sr));
		memcpy(regs->vr, state.cp2.regs, sizeof(regs->vr));
		memcpy(regs->acc[0], state.cp2.acc.e + RSP::RSP_ACC_HI, sizeof(regs->acc[0]));
		memcpy(regs->acc[1], state.cp2.acc.e + RSP::RSP_ACC_MD, sizeof(regs->acc[1]));
		memcpy(regs->acc[2], state.cp2.acc.e + RSP::RSP_ACC_LO, sizeof(regs->acc[2]));
		regs->vco           = (uint16_t)rsp_get_flags(state.cp2.flags[RSP::RSP_VCO].e);
		regs->vcc           = (uint16_t)rsp_get_flags(state.cp2.flags[RSP::RSP_VCC].e);
		regs->vce           = (uint16_t)(rsp_get_flags(state.cp2.flags[RSP::RSP_VCE].e) & 0xff);
		regs->div_double    = (uint16_t)(state.cp2.dp_flag & 1);
		regs->div_in        = regs->div_double ? (uint16_t)state.cp2.div_in : 0;
		regs->div_out       = (uint16_t)state.cp2.div_out;
		regs->status_polls  = (uint32_t)RSP::SP_STATUS_TIMEOUT;
		regs->delay_slot    = (uint16_t)(state.has_delay_slot != 0);
		regs->branch_target = regs->delay_slot ? state.branch_target : 0;
	}

	void parallelRSPLoadRegs(const struct rsp_regs *regs)
	{
		RSP::CPUState &state = RSP::cpu.get_state();

		memcpy(state.sr, regs->sr, sizeof(regs->sr));
		state.sr[0] = 0;
		memcpy(state.cp2.regs, regs->vr, sizeof(regs->vr));
		memcpy(state.cp2.acc.e + RSP::RSP_ACC_HI, regs->acc[0], sizeof(regs->acc[0]));
		memcpy(state.cp2.acc.e + RSP::RSP_ACC_MD, regs->acc[1], sizeof(regs->acc[1]));
		memcpy(state.cp2.acc.e + RSP::RSP_ACC_LO, regs->acc[2], sizeof(regs->acc[2]));
		rsp_set_flags(state.cp2.flags[RSP::RSP_VCO].e, regs->vco);
		rsp_set_flags(state.cp2.flags[RSP::RSP_VCC].e, regs->vcc);
		rsp_set_flags(state.cp2.flags[RSP::RSP_VCE].e, (uint16_t)(regs->vce & 0xff));
		state.cp2.dp_flag  = (int8_t)(regs->div_double != 0);
		state.cp2.div_in   = (int16_t)regs->div_in;
		state.cp2.div_out  = (int16_t)regs->div_out;
		state.has_delay_slot = regs->delay_slot != 0;
		state.branch_target  = regs->branch_target & 0xffc;
		RSP::SP_STATUS_TIMEOUT = (int)regs->status_polls;
	}

	EXPORT void CALL parallelRSPInitiateRSP(RSP_INFO Rsp_Info, unsigned int *CycleCount)
	{
		if (CycleCount)
			*CycleCount = 0;

		if (Rsp_Info.DMEM == Rsp_Info.IMEM) /* usually dummy RSP data for testing */
			return; /* DMA is not executed just because plugin initiates. */

		RSP::rsp = Rsp_Info;
		*RSP::rsp.SP_PC_REG = 0x04001000 & 0x00000FFF; /* task init bug on Mupen64 */

		auto **cr = RSP::cpu.get_state().cp0.cr;
		cr[0x0] = RSP::rsp.SP_MEM_ADDR_REG;
		cr[0x1] = RSP::rsp.SP_DRAM_ADDR_REG;
		cr[0x2] = RSP::rsp.SP_RD_LEN_REG;
		cr[0x3] = RSP::rsp.SP_WR_LEN_REG;
		cr[0x4] = RSP::rsp.SP_STATUS_REG;
		cr[0x5] = RSP::rsp.SP_DMA_FULL_REG;
		cr[0x6] = RSP::rsp.SP_DMA_BUSY_REG;
		cr[0x7] = RSP::rsp.SP_SEMAPHORE_REG;
		cr[0x8] = RSP::rsp.DPC_START_REG;
		cr[0x9] = RSP::rsp.DPC_END_REG;
		cr[0xA] = RSP::rsp.DPC_CURRENT_REG;
		cr[0xB] = RSP::rsp.DPC_STATUS_REG;
		cr[0xC] = RSP::rsp.DPC_CLOCK_REG;
		cr[0xD] = RSP::rsp.DPC_BUFBUSY_REG;
		cr[0xE] = RSP::rsp.DPC_PIPEBUSY_REG;
		cr[0xF] = RSP::rsp.DPC_TMEM_REG;

		*cr[RSP::CP0_REGISTER_SP_STATUS] = SP_STATUS_HALT;
		RSP::cpu.get_state().cp0.irq = RSP::rsp.MI_INTR_REG;

		// From CXD4.
		RSP::SP_STATUS_TIMEOUT = 0x7fff;

		RSP::cpu.set_dmem(reinterpret_cast<uint32_t *>(Rsp_Info.DMEM));
		RSP::cpu.set_imem(reinterpret_cast<uint32_t *>(Rsp_Info.IMEM));
		RSP::cpu.set_rdram(reinterpret_cast<uint32_t *>(Rsp_Info.RDRAM));
	}
}
