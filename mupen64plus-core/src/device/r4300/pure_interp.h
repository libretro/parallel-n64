/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - pure_interp.h                                           *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2002 Hacktarux                                          *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#ifndef M64P_DEVICE_R4300_PURE_INTERP_H
#define M64P_DEVICE_R4300_PURE_INTERP_H

#include <stdint.h>

struct r4300_core;

void run_pure_interpreter(struct r4300_core* r4300);

uint32_t pure_interp_run_mi_window(struct r4300_core* r4300, uint32_t pc);
int pure_interp_mi_window_wanted(uint32_t address, uint32_t value, uint32_t mask);
extern int g_mi_window_active;

/* Runs supervisor and user mode, which few games have any of, until the CPU is
 * back in kernel mode or is stopped; for both interpreters. The recompilers
 * have no such modes, and this returns at once. */
void pure_interp_run_modes(struct r4300_core* r4300);

/* A jump that is in the delay slot of another one that is taken, with PC at the
 * second: the instruction after it is the one the first goes to, and it goes
 * and links from there. Runs that instruction and leaves the rest to the first
 * jump, by way of skip_jump. Returns 0 if there is no such first jump. */
int pure_interp_jump_in_slot(struct r4300_core* r4300);

#endif /* M64P_DEVICE_R4300_PURE_INTERP_H */
