/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - assem_x64.c                                             *
 *   Copyright (C) 2009-2011 Ari64                                         *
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

void jump_vaddr_eax(void);
void jump_vaddr_ecx(void);
void jump_vaddr_edx(void);
void jump_vaddr_ebx(void);
void jump_vaddr_ebp(void);
void jump_vaddr_esi(void);
void jump_vaddr_edi(void);
void invalidate_block_eax(void);
void invalidate_block_ecx(void);
void invalidate_block_edx(void);
void invalidate_block_ebx(void);
void invalidate_block_ebp(void);
void invalidate_block_esi(void);
void invalidate_block_edi(void);

// We need these for cmovcc instructions on x64
static const u_int const_zero=0;
static const u_int const_one=1;

static const uintptr_t jump_vaddr_reg[8] = {
  (uintptr_t)jump_vaddr_eax,
  (uintptr_t)jump_vaddr_ecx,
  (uintptr_t)jump_vaddr_edx,
#ifdef _WIN32
  (uintptr_t)jump_vaddr_ebx,
#else
  0,
#endif
  0,
  (uintptr_t)jump_vaddr_ebp,
#ifdef _WIN32
  0,
#else
  (uintptr_t)jump_vaddr_esi,
#endif
  (uintptr_t)jump_vaddr_edi };

static const uintptr_t invalidate_block_reg[8] = {
  (uintptr_t)invalidate_block_eax,
  (uintptr_t)invalidate_block_ecx,
  (uintptr_t)invalidate_block_edx,
  (uintptr_t)invalidate_block_ebx,
  0,
  (uintptr_t)invalidate_block_ebp,
  (uintptr_t)invalidate_block_esi,
  (uintptr_t)invalidate_block_edi };

/* Linker */

static void set_jump_target(uintptr_t addr,uintptr_t target)
{
  u_char *ptr=(u_char *)addr;
  
  if(!ptr) // Indiana Jones is weird
    return;
    
  if(*ptr==0x0f)
  {
    assert(ptr[1]>=0x80&&ptr[1]<=0x8f); /* conditional jmp */
    CODE_PUT32(ptr+2,(intptr_t)target-(intptr_t)(ptr+2)-4);
  }
  else if(*ptr==0xe8||*ptr==0xe9) {
    CODE_PUT32(ptr+1,(intptr_t)target-(intptr_t)(ptr+1)-4);
  }
  else
  {
    /* mini_ht */
    assert(*(ptr+1)==0xbf); /* mov immediate to r15 (store address) */
    CODE_PUT64(ptr+2,target);
  }
}

static void *add_pointer(void *src, void* addr)
{
  u_char *ptr=(u_char*)src;
  int32_t rel;
  u_char *ptr2;
  CODE_GET32(rel,ptr);
  ptr2=ptr+rel+4;
  assert(ptr2[1]==0x8d); /* lea */
  CODE_PUT32(ptr,(uintptr_t)addr-(uintptr_t)ptr-4);
  return (void*)ptr2;
}

static void *kill_pointer(void *stub)
{
  u_char *ptr=(u_char*)stub+3;
  int32_t rel;
  u_char *i_ptr;
  CODE_GET32(rel,ptr);
  i_ptr=ptr+rel+4; /* rip relative */
  CODE_PUT32(i_ptr,(intptr_t)stub-(intptr_t)i_ptr-4);
  return (void *)i_ptr;
}
static intptr_t get_pointer(void *stub)
{
  u_char *ptr=(u_char*)stub+3;
  int32_t rel;
  u_char *i_ptr;
  CODE_GET32(rel,ptr);
  i_ptr=ptr+rel+4; /* rip relative */
  CODE_GET32(rel,i_ptr);
  return rel+(intptr_t)i_ptr+4;
}

/* Register allocation */

// Note: registers are allocated clean (unmodified state)
// if you intend to modify the register, you must call dirty_reg().
static void alloc_reg(struct regstat *cur,int i,signed char reg)
{
  int r,hr;
  int preferred_reg = (reg&3)+(reg>28)*4-(reg==32)+(HOST_CCREG-4)*(reg==36)-(reg==40)-(reg==44)-(reg==48);

  // Don't allocate unused registers
  if((cur->u>>reg)&1) return;

  // see if it's already allocated
  for(hr=0;hr<HOST_REGS;hr++)
  {
    if(cur->regmap[hr]==reg) return;
  }

  // Keep the same mapping if the register was already allocated in a loop
  preferred_reg = loop_reg(i,reg,preferred_reg);

  // Try to allocate the preferred register
  if(cur->regmap[preferred_reg]==-1) {
    cur->regmap[preferred_reg]=reg;
    cur->dirty&=~(1<<preferred_reg);
    cur->isconst&=~(1<<preferred_reg);
    return;
  }
  r=cur->regmap[preferred_reg];
  if(r<64&&((cur->u>>r)&1)) {
    cur->regmap[preferred_reg]=reg;
    cur->dirty&=~(1<<preferred_reg);
    cur->isconst&=~(1<<preferred_reg);
    return;
  }
  if(r>=64&&((cur->uu>>(r&63))&1)) {
    cur->regmap[preferred_reg]=reg;
    cur->dirty&=~(1<<preferred_reg);
    cur->isconst&=~(1<<preferred_reg);
    return;
  }

  // Try to allocate EAX, EBX, ECX, or EDX
  // We prefer these because they can do byte and halfword loads
  for(hr=0;hr<4;hr++) {
    if(cur->regmap[hr]==-1) {
      cur->regmap[hr]=reg;
      cur->dirty&=~(1<<hr);
      cur->isconst&=~(1<<hr);
      return;
    }
  }

  // Clear any unneeded registers
  // We try to keep the mapping consistent, if possible, because it
  // makes branches easier (especially loops).  So we try to allocate
  // first (see above) before removing old mappings.  If this is not
  // possible then go ahead and clear out the registers that are no
  // longer needed.
  for(hr=0;hr<HOST_REGS;hr++)
  {
    r=cur->regmap[hr];
    if(r>=0) {
      if(r<64) {
        if((cur->u>>r)&1)
          if(i==0||(unneeded_reg[i-1]>>r)&1) {cur->regmap[hr]=-1;break;}
      }
      else
      {
        if((cur->uu>>(r&63))&1)
          if(i==0||(unneeded_reg_upper[i-1]>>(r&63))&1) {cur->regmap[hr]=-1;break;}
      }
    }
  }
  // Try to allocate any available register, but prefer
  // registers that have not been used recently.
  if(i>0) {
    for(hr=0;hr<HOST_REGS;hr++) {
      if(hr!=EXCLUDE_REG&&cur->regmap[hr]==-1) {
        if(regs[i-1].regmap[hr]!=rs1[i-1]&&regs[i-1].regmap[hr]!=rs2[i-1]&&regs[i-1].regmap[hr]!=rt1[i-1]&&regs[i-1].regmap[hr]!=rt2[i-1]) {
          cur->regmap[hr]=reg;
          cur->dirty&=~(1<<hr);
          cur->isconst&=~(1<<hr);
          return;
        }
      }
    }
  }
  // Try to allocate any available register
  for(hr=0;hr<HOST_REGS;hr++) {
    if(hr!=EXCLUDE_REG&&cur->regmap[hr]==-1) {
      cur->regmap[hr]=reg;
      cur->dirty&=~(1<<hr);
      cur->isconst&=~(1<<hr);
      return;
    }
  }

  // Ok, now we have to evict someone
  // Pick a register we hopefully won't need soon
  u_char hsn[MAXREG+1];
  memset(hsn,10,sizeof(hsn));
  int j;
  lsn(hsn,i,&preferred_reg);
  if(i>0) {
    // Don't evict the cycle count at entry points, otherwise the entry
    // stub will have to write it.
    if(bt[i]&&hsn[CCREG]>2) hsn[CCREG]=2;
    if(i>1&&hsn[CCREG]>2&&(itype[i-2]==RJUMP||itype[i-2]==UJUMP||itype[i-2]==CJUMP||itype[i-2]==SJUMP||itype[i-2]==FJUMP)) hsn[CCREG]=2;
    for(j=10;j>=3;j--)
    {
      // Alloc preferred register if available
      if(hsn[r=cur->regmap[preferred_reg]&63]==j) {
        for(hr=0;hr<HOST_REGS;hr++) {
          // Evict both parts of a 64-bit register
          if((cur->regmap[hr]&63)==r) {
            cur->regmap[hr]=-1;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
          }
        }
        cur->regmap[preferred_reg]=reg;
        return;
      }
      for(r=1;r<=MAXREG;r++)
      {
        if(hsn[r]==j&&r!=rs1[i-1]&&r!=rs2[i-1]&&r!=rt1[i-1]&&r!=rt2[i-1]) {
          for(hr=0;hr<HOST_REGS;hr++) {
            if(hr!=HOST_CCREG||j<hsn[CCREG]) {
              if(cur->regmap[hr]==r+64) {
                cur->regmap[hr]=reg;
                cur->dirty&=~(1<<hr);
                cur->isconst&=~(1<<hr);
                return;
              }
            }
          }
          for(hr=0;hr<HOST_REGS;hr++) {
            if(hr!=HOST_CCREG||j<hsn[CCREG]) {
              if(cur->regmap[hr]==r) {
                cur->regmap[hr]=reg;
                cur->dirty&=~(1<<hr);
                cur->isconst&=~(1<<hr);
                return;
              }
            }
          }
        }
      }
    }
  }
  for(j=10;j>=0;j--)
  {
    for(r=1;r<=MAXREG;r++)
    {
      if(hsn[r]==j) {
        for(hr=0;hr<HOST_REGS;hr++) {
          if(cur->regmap[hr]==r+64) {
            cur->regmap[hr]=reg;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
        for(hr=0;hr<HOST_REGS;hr++) {
          if(cur->regmap[hr]==r) {
            cur->regmap[hr]=reg;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
      }
    }
  }
  DebugMessage(M64MSG_ERROR, "This shouldn't happen (alloc_reg)");exit(1);
}

static void alloc_reg64(struct regstat *cur,int i,signed char reg)
{
  int preferred_reg = 5+reg%3;
  int r,hr;

  // allocate the lower 32 bits
  alloc_reg(cur,i,reg);

  // Don't allocate unused registers
  if((cur->uu>>reg)&1) return;

  // see if the upper half is already allocated
  for(hr=0;hr<HOST_REGS;hr++)
  {
    if(cur->regmap[hr]==reg+64) return;
  }

  // Keep the same mapping if the register was already allocated in a loop
  preferred_reg = loop_reg(i,reg,preferred_reg);

  // Try to allocate the preferred register
  if(cur->regmap[preferred_reg]==-1) {
    cur->regmap[preferred_reg]=reg|64;
    cur->dirty&=~(1<<preferred_reg);
    cur->isconst&=~(1<<preferred_reg);
    return;
  }
  r=cur->regmap[preferred_reg];
  if(r<64&&((cur->u>>r)&1)) {
    cur->regmap[preferred_reg]=reg|64;
    cur->dirty&=~(1<<preferred_reg);
    cur->isconst&=~(1<<preferred_reg);
    return;
  }
  if(r>=64&&((cur->uu>>(r&63))&1)) {
    cur->regmap[preferred_reg]=reg|64;
    cur->dirty&=~(1<<preferred_reg);
    cur->isconst&=~(1<<preferred_reg);
    return;
  }

  // Try to allocate EBP, ESI or EDI
  for(hr=5;hr<8;hr++) {
    if(cur->regmap[hr]==-1) {
      cur->regmap[hr]=reg|64;
      cur->dirty&=~(1<<hr);
      cur->isconst&=~(1<<hr);
      return;
    }
  }

  // Clear any unneeded registers
  // We try to keep the mapping consistent, if possible, because it
  // makes branches easier (especially loops).  So we try to allocate
  // first (see above) before removing old mappings.  If this is not
  // possible then go ahead and clear out the registers that are no
  // longer needed.
  for(hr=HOST_REGS-1;hr>=0;hr--)
  {
    r=cur->regmap[hr];
    if(r>=0) {
      if(r<64) {
        if((cur->u>>r)&1) {cur->regmap[hr]=-1;break;}
      }
      else
      {
        if((cur->uu>>(r&63))&1) {cur->regmap[hr]=-1;break;}
      }
    }
  }
  // Try to allocate any available register, but prefer
  // registers that have not been used recently.
  if(i>0) {
    for(hr=0;hr<HOST_REGS;hr++) {
      if(hr!=EXCLUDE_REG&&cur->regmap[hr]==-1) {
        if(regs[i-1].regmap[hr]!=rs1[i-1]&&regs[i-1].regmap[hr]!=rs2[i-1]&&regs[i-1].regmap[hr]!=rt1[i-1]&&regs[i-1].regmap[hr]!=rt2[i-1]) {
          cur->regmap[hr]=reg|64;
          cur->dirty&=~(1<<hr);
          cur->isconst&=~(1<<hr);
          return;
        }
      }
    }
  }
  // Try to allocate any available register
  for(hr=0;hr<HOST_REGS;hr++) {
    if(hr!=EXCLUDE_REG&&cur->regmap[hr]==-1) {
      cur->regmap[hr]=reg|64;
      cur->dirty&=~(1<<hr);
      cur->isconst&=~(1<<hr);
      return;
    }
  }

  // Ok, now we have to evict someone
  // Pick a register we hopefully won't need soon
  u_char hsn[MAXREG+1];
  memset(hsn,10,sizeof(hsn));
  int j;
  lsn(hsn,i,&preferred_reg);
  if(i>0) {
    // Don't evict the cycle count at entry points, otherwise the entry
    // stub will have to write it.
    if(bt[i]&&hsn[CCREG]>2) hsn[CCREG]=2;
    if(i>1&&hsn[CCREG]>2&&(itype[i-2]==RJUMP||itype[i-2]==UJUMP||itype[i-2]==CJUMP||itype[i-2]==SJUMP||itype[i-2]==FJUMP)) hsn[CCREG]=2;
    for(j=10;j>=3;j--)
    {
      // Alloc preferred register if available
      if(hsn[r=cur->regmap[preferred_reg]&63]==j) {
        for(hr=0;hr<HOST_REGS;hr++) {
          // Evict both parts of a 64-bit register
          if((cur->regmap[hr]&63)==r) {
            cur->regmap[hr]=-1;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
          }
        }
        cur->regmap[preferred_reg]=reg|64;
        return;
      }
      for(r=1;r<=MAXREG;r++)
      {
        if(hsn[r]==j&&r!=rs1[i-1]&&r!=rs2[i-1]&&r!=rt1[i-1]&&r!=rt2[i-1]) {
          for(hr=0;hr<HOST_REGS;hr++) {
            if(hr!=HOST_CCREG||j<hsn[CCREG]) {
              if(cur->regmap[hr]==r+64) {
                cur->regmap[hr]=reg|64;
                cur->dirty&=~(1<<hr);
                cur->isconst&=~(1<<hr);
                return;
              }
            }
          }
          for(hr=0;hr<HOST_REGS;hr++) {
            if(hr!=HOST_CCREG||j<hsn[CCREG]) {
              if(cur->regmap[hr]==r) {
                cur->regmap[hr]=reg|64;
                cur->dirty&=~(1<<hr);
                cur->isconst&=~(1<<hr);
                return;
              }
            }
          }
        }
      }
    }
  }
  for(j=10;j>=0;j--)
  {
    for(r=1;r<=MAXREG;r++)
    {
      if(hsn[r]==j) {
        for(hr=0;hr<HOST_REGS;hr++) {
          if(cur->regmap[hr]==r+64) {
            cur->regmap[hr]=reg|64;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
        for(hr=0;hr<HOST_REGS;hr++) {
          if(cur->regmap[hr]==r) {
            cur->regmap[hr]=reg|64;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
      }
    }
  }
  DebugMessage(M64MSG_ERROR, "This shouldn't happen");exit(1);
}

// Allocate a temporary register.  This is done without regard to
// dirty status or whether the register we request is on the unneeded list
// Note: This will only allocate one register, even if called multiple times
static void alloc_reg_temp(struct regstat *cur,int i,signed char reg)
{
  int r,hr;
  int preferred_reg = -1;

  // see if it's already allocated
  for(hr=0;hr<HOST_REGS;hr++)
  {
    if(hr!=EXCLUDE_REG&&cur->regmap[hr]==reg) return;
  }

  // Try to allocate any available register, starting with EDI, ESI, EBP...
  // We prefer EDI, ESI, EBP since the others are used for byte/halfword stores
  for(hr=HOST_REGS-1;hr>=0;hr--) {
    if(hr!=EXCLUDE_REG&&cur->regmap[hr]==-1) {
      cur->regmap[hr]=reg;
      cur->dirty&=~(1<<hr);
      cur->isconst&=~(1<<hr);
      return;
    }
  }

  // Find an unneeded register
  for(hr=HOST_REGS-1;hr>=0;hr--)
  {
    r=cur->regmap[hr];
    if(r>=0) {
      if(r<64) {
        if((cur->u>>r)&1) {
          if(i==0||((unneeded_reg[i-1]>>r)&1)) {
            cur->regmap[hr]=reg;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
      }
      else
      {
        if((cur->uu>>(r&63))&1) {
          if(i==0||((unneeded_reg_upper[i-1]>>(r&63))&1)) {
            cur->regmap[hr]=reg;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
      }
    }
  }

  // Ok, now we have to evict someone
  // Pick a register we hopefully won't need soon
  // TODO: we might want to follow unconditional jumps here
  // TODO: get rid of dupe code and make this into a function
  u_char hsn[MAXREG+1];
  memset(hsn,10,sizeof(hsn));
  int j;
  lsn(hsn,i,&preferred_reg);
  if(i>0) {
    // Don't evict the cycle count at entry points, otherwise the entry
    // stub will have to write it.
    if(bt[i]&&hsn[CCREG]>2) hsn[CCREG]=2;
    if(i>1&&hsn[CCREG]>2&&(itype[i-2]==RJUMP||itype[i-2]==UJUMP||itype[i-2]==CJUMP||itype[i-2]==SJUMP||itype[i-2]==FJUMP)) hsn[CCREG]=2;
    for(j=10;j>=3;j--)
    {
      for(r=1;r<=MAXREG;r++)
      {
        if(hsn[r]==j&&r!=rs1[i-1]&&r!=rs2[i-1]&&r!=rt1[i-1]&&r!=rt2[i-1]) {
          for(hr=0;hr<HOST_REGS;hr++) {
            if(hr!=HOST_CCREG||hsn[CCREG]>2) {
              if(cur->regmap[hr]==r+64) {
                cur->regmap[hr]=reg;
                cur->dirty&=~(1<<hr);
                cur->isconst&=~(1<<hr);
                return;
              }
            }
          }
          for(hr=0;hr<HOST_REGS;hr++) {
            if(hr!=HOST_CCREG||hsn[CCREG]>2) {
              if(cur->regmap[hr]==r) {
                cur->regmap[hr]=reg;
                cur->dirty&=~(1<<hr);
                cur->isconst&=~(1<<hr);
                return;
              }
            }
          }
        }
      }
    }
  }
  for(j=10;j>=0;j--)
  {
    for(r=1;r<=MAXREG;r++)
    {
      if(hsn[r]==j) {
        for(hr=0;hr<HOST_REGS;hr++) {
          if(cur->regmap[hr]==r+64) {
            cur->regmap[hr]=reg;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
        for(hr=0;hr<HOST_REGS;hr++) {
          if(cur->regmap[hr]==r) {
            cur->regmap[hr]=reg;
            cur->dirty&=~(1<<hr);
            cur->isconst&=~(1<<hr);
            return;
          }
        }
      }
    }
  }
  DebugMessage(M64MSG_ERROR, "This shouldn't happen");exit(1);
}
// Allocate a specific x64 register.
static void alloc_x64_reg(struct regstat *cur,int i,signed char reg,int hr)
{
  int n;
  int dirty=0;

  // see if it's already allocated (and dealloc it)
  for(n=0;n<HOST_REGS;n++)
  {
    if(n!=ESP&&cur->regmap[n]==reg) {
      dirty=(cur->dirty>>n)&1;
      cur->regmap[n]=-1;
    }
  }

  cur->regmap[hr]=reg;
  cur->dirty&=~(1<<hr);
  cur->dirty|=dirty<<hr;
  cur->isconst&=~(1<<hr);
}

// Alloc cycle count into dedicated register
static void alloc_cc(struct regstat *cur,int i)
{
  alloc_x64_reg(cur,i,CCREG,HOST_CCREG);
}

/* Special alloc */

static void multdiv_alloc_x64(struct regstat *current,int i)
{
  //  case 0x18: MULT
  //  case 0x19: MULTU
  //  case 0x1A: DIV
  //  case 0x1B: DIVU
  //  case 0x1C: DMULT
  //  case 0x1D: DMULTU
  //  case 0x1E: DDIV
  //  case 0x1F: DDIVU
  clear_const(current,rs1[i]);
  clear_const(current,rs2[i]);
  if(rs1[i]&&rs2[i])
  {
    if((opcode2[i]&4)==0) // 32-bit
    {
#ifdef INTERPRET_MULT
      if((opcode2[i]==0x18) || (opcode2[i]==0x19)) { //MULT/MULTU
        alloc_reg(current,i,HIREG);
        alloc_reg(current,i,LOREG);
      }
      else
#endif
#ifdef INTERPRET_DIV
      if((opcode2[i]==0x1A) || (opcode2[i]==0x1B)) { //DIV/DIVU
        alloc_reg(current,i,HIREG);
        alloc_reg(current,i,LOREG);
      }
      else
#endif
      {
        current->u&=~(1LL<<HIREG);
        current->u&=~(1LL<<LOREG);
        alloc_x64_reg(current,i,HIREG,EDX);
        alloc_x64_reg(current,i,LOREG,EAX);
      }
      alloc_reg(current,i,rs1[i]);
      alloc_reg(current,i,rs2[i]);
      current->is32|=1LL<<HIREG;
      current->is32|=1LL<<LOREG;
      dirty_reg(current,HIREG);
      dirty_reg(current,LOREG);
    }
    else // 64-bit
    {
      // avoid running out of registers
      if(((current->u>>LOREG)&1)||((current->uu>>LOREG)&1))
        alloc_reg64(current,i,HIREG);
      else {
        // (the upper half may be there from before, and is written over)
        int hr=get_reg(current->regmap,HIREG|64);
        if(hr>=0) {
          current->regmap[hr]=-1;
          current->dirty&=~(1<<hr);
          current->isconst&=~(1<<hr);
        }
        alloc_reg(current,i,HIREG);
      }

      alloc_reg64(current,i,LOREG);
      alloc_reg64(current,i,rs1[i]);
      alloc_reg64(current,i,rs2[i]);
      current->is32&=~(1LL<<HIREG);
      current->is32&=~(1LL<<LOREG);
      dirty_reg(current,HIREG);
      dirty_reg(current,LOREG);
    }
  }
  else
  {
    // Multiply by zero is zero. (Divisions with r0 in them are the interpreter's.)
    alloc_reg(current,i,HIREG);
    alloc_reg(current,i,LOREG);
    current->is32|=1LL<<HIREG;
    current->is32|=1LL<<LOREG;
    dirty_reg(current,HIREG);
    dirty_reg(current,LOREG);
  }
}
#define multdiv_alloc multdiv_alloc_x64

/* Assembler */

static const char regname[16][4] = {
 "eax",
 "ecx",
 "edx",
 "ebx",
 "esp",
 "ebp",
 "esi",
 "edi",
 "r8",
 "r9",
 "r10",
 "r11",
 "r12",
 "r13",
 "r14",
 "r15"};

static void output_byte(u_char byte)
{
  *(out++)=byte;
}
static void output_modrm(u_char mod,u_char rm,u_char ext)
{
  assert(mod<4);
  assert(rm<8);
  assert(ext<8);
  u_char byte=(mod<<6)|(ext<<3)|rm;
  *(out++)=byte;
}
static void output_sib(u_char scale,u_char index,u_char base)
{
  assert(scale<4);
  assert(index<8);
  assert(base<8);
  u_char byte=(scale<<6)|(index<<3)|base;
  *(out++)=byte;
}
static void output_rex(u_char w,u_char r,u_char x,u_char b)
{
  assert(w<2);
  assert(r<2);
  assert(x<2);
  assert(b<2);
  u_char byte=0x40|(w<<3)|(r<<2)|(x<<1)|b;
  *(out++)=byte;
}
static void output_w32(u_int word)
{
  CODE_PUT32(out,word);
  out+=4;
}
static void output_w64(uint64_t dword)
{
  CODE_PUT64(out,dword);
  out+=8;
}

static void emit_mov(int rs,int rt)
{
  assem_debug("mov %%%s,%%%s",regname[rs],regname[rt]);
  if(rs>=8||rt>=8) output_rex(0,rs>>3,0,rt>>3);
  output_byte(0x89);
  output_modrm(3,rt&7,rs&7);
}

static void emit_mov64(int rs,int rt)
{
  assem_debug("mov %%%s,%%%s",regname[rs],regname[rt]);
  output_rex(1,0,0,rt>>3); // FIXME
  output_byte(0x89);
  output_modrm(3,rt&7,rs);
}

static void emit_add(int rs1,int rs2,int rt)
{
  if(rs1==rt) {
    assem_debug("add %%%s,%%%s",regname[rs2],regname[rs1]);
    output_byte(0x01);
    output_modrm(3,rs1,rs2);
  }else if(rs2==rt) {
    assem_debug("add %%%s,%%%s",regname[rs1],regname[rs2]);
    output_byte(0x01);
    output_modrm(3,rs2,rs1);
  }else {
    assem_debug("mov %%%s,%%%s",regname[rs1],regname[rt]);
    output_byte(0x89);
    output_modrm(3,rt,rs1);
    assem_debug("add %%%s,%%%s",regname[rs2],regname[rt]);
    output_byte(0x01);
    output_modrm(3,rt,rs2);
  }
}

static void emit_adc(int rs1,int rs2,int rt)
{
  if(rs1==rt) {
    assem_debug("adc %%%s,%%%s",regname[rs2],regname[rs1]);
    output_byte(0x11);
    output_modrm(3,rs1,rs2);
  }else if(rs2==rt) {
    assem_debug("adc %%%s,%%%s",regname[rs1],regname[rs2]);
    output_byte(0x11);
    output_modrm(3,rs2,rs1);
  }else {
    assem_debug("mov %%%s,%%%s",regname[rs1],regname[rt]);
    output_byte(0x89);
    output_modrm(3,rt,rs1);
    assem_debug("adc %%%s,%%%s",regname[rs2],regname[rt]);
    output_byte(0x11);
    output_modrm(3,rt,rs2);
  }
}

static void emit_adds(int rs1,int rs2,int rt)
{
  emit_add(rs1,rs2,rt);
}

static void emit_lea8(int rs1,int rt)
{
  assem_debug("lea 0(%%%s,8),%%%s",regname[rs1],regname[rt]);
  output_byte(0x8D);
  output_modrm(0,4,rt);
  output_sib(3,rs1,5);
  output_w32(0);
}
static void emit_leairrx1(int imm,int rs1,int rs2,int rt)
{
  assem_debug("lea %x(%%%s,%%%s,1),%%%s",imm,regname[rs1],regname[rs2],regname[rt]);
  output_rex(1,rt>>3,rs2>>3,rs1>>3);
  output_byte(0x8D);
  if(imm!=0||rs1==EBP) {
    output_modrm(2,4,rt&7);
    output_sib(0,rs2&7,rs1&7);
    output_w32(imm);
  }else{
    output_modrm(0,4,rt&7);
    output_sib(0,rs2&7,rs1&7);
  }
}
static void emit_leairrx4(int imm,int rs1,int rs2,int rt)
{
  assem_debug("lea %x(%%%s,%%%s,4),%%%s",imm,regname[rs1],regname[rs2],regname[rt]);
  output_rex(1,rt>>3,rs2>>3,rs1>>3);
  output_byte(0x8D);
  if(imm!=0||rs1==EBP) {
    output_modrm(2,4,rt&7);
    output_sib(2,rs2&7,rs1&7);
    output_w32(imm);
  }else{
    output_modrm(0,4,rt&7);
    output_sib(2,rs2&7,rs1&7);
  }
}

static void emit_lea_rip(intptr_t addr, int hr)
{
  assert(addr-(intptr_t)out>=-2147483648LL&&addr-(intptr_t)out<2147483647LL);
  if(addr==(intptr_t)&g_dev.r4300.new_dynarec_hot_state.memory_map)
      assem_debug("lea %llx,%%%s%s",addr,regname[hr]," [memory_map]");
  if(addr==(intptr_t)&g_dev.r4300.cached_interp.invalid_code)
      assem_debug("lea %llx,%%%s%s",addr,regname[hr]," [invalid_code]");

  output_rex(1,hr>>3,0,0); // 64-bit registers
  output_byte(0x8D);
  output_modrm(0,5,hr&7);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}

static void emit_neg(int rs, int rt)
{
  if(rs!=rt) emit_mov(rs,rt);
  assem_debug("neg %%%s",regname[rt]);
  output_byte(0xF7);
  output_modrm(3,rt,3);
}

static void emit_negs(int rs, int rt)
{
  emit_neg(rs,rt);
}

static void emit_sub(int rs1,int rs2,int rt)
{
  if(rs1==rt) {
    assem_debug("sub %%%s,%%%s",regname[rs2],regname[rs1]);
    output_byte(0x29);
    output_modrm(3,rs1,rs2);
  } else if(rs2==rt) {
    emit_neg(rs2,rs2);
    emit_add(rs2,rs1,rs2);
  } else {
    emit_mov(rs1,rt);
    emit_sub(rt,rs2,rt);
  }
}

static void emit_subs(int rs1,int rs2,int rt)
{
  emit_sub(rs1,rs2,rt);
}

static void emit_zeroreg(int rt)
{
  if(rt>=8) output_rex(0,rt>>3,0,rt>>3);
  output_byte(0x31);
  output_modrm(3,rt&7,rt&7);
  assem_debug("xor %%%s,%%%s",regname[rt],regname[rt]);
}

static void emit_loadreg(int r, int hr)
{
  if((r&63)==0)
    emit_zeroreg(hr);
  else if(r==MMREG) emit_lea_rip((intptr_t)g_dev.r4300.new_dynarec_hot_state.memory_map,hr);
  else if(r==INVCP) emit_lea_rip((intptr_t)g_dev.r4300.cached_interp.invalid_code,hr);
  else if(r==ROREG)
  {
    intptr_t addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.ram_offset;
    assert(addr-(intptr_t)out>=-2147483648LL&&addr-(intptr_t)out<2147483647LL);
    assem_debug("mov (%llx),%%%s [ram_offset]",addr,regname[hr]);
    output_rex(1,hr>>3,0,0); // 64-bit load
    output_byte(0x8B);
    output_modrm(0,5,hr&7); // allow r15
    output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
  }
  else
  {
    intptr_t addr=((intptr_t)g_dev.r4300.new_dynarec_hot_state.regs)+((r&63)<<3)+((r&64)>>4);
    if((r&63)==HIREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.hi+((r&64)>>4);
    if((r&63)==LOREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.lo+((r&64)>>4);
    if(r==CCREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.cycle_count;
    if(r==CSREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.cp0_regs[CP0_STATUS_REG];
    if(r==FSREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.cp1_fcr31;
    assert(addr-(intptr_t)out>=-2147483648LL&&addr-(intptr_t)out<2147483647LL);
    assem_debug("mov %llx+%d,%%%s",addr,r,regname[hr]);
    if(hr>=8) output_rex(0,hr>>3,0,0);
    output_byte(0x8B);
    output_modrm(0,5,hr&7);
    output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
  }
}
static void emit_storereg(int r, int hr)
{
  intptr_t addr=((intptr_t)g_dev.r4300.new_dynarec_hot_state.regs)+((r&63)<<3)+((r&64)>>4);
  if((r&63)==HIREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.hi+((r&64)>>4);
  if((r&63)==LOREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.lo+((r&64)>>4);
  if(r==CCREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.cycle_count;
  if(r==FSREG) addr=(intptr_t)&g_dev.r4300.new_dynarec_hot_state.cp1_fcr31;
  assert((r&63)!=CSREG);
  assert((r&63)!=0);
  assert((r&63)<=CCREG);
  assert(addr-(intptr_t)out>=-2147483648LL&&addr-(intptr_t)out<2147483647LL);
  assem_debug("mov %%%s,%llx+%d",regname[hr],addr,r);
  if(hr>=8) output_rex(0,hr>>3,0,0);
  output_byte(0x89);
  output_modrm(0,5,hr&7);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}

static void emit_test(int rs, int rt)
{
  assem_debug("test %%%s,%%%s",regname[rs],regname[rt]);
  output_byte(0x85);
  output_modrm(3,rs,rt);
}

static void emit_test64(int rs, int rt)
{
  assert(rs<8&&rt<8);
  assem_debug("test %%%s,%%%s",regname[rs],regname[rt]);
  output_rex(1,0,0,0);
  output_byte(0x85);
  output_modrm(3,rs,rt);
}

static void emit_testimm(int rs,int imm)
{
  assem_debug("test $0x%x,%%%s",imm,regname[rs]);
  if(imm<128&&imm>=-128&&rs<4) {
    output_byte(0xF6);
    output_modrm(3,rs,0);
    output_byte(imm);
  }
  else if(imm>=0&&imm<128) {
    output_rex(0,0,0,rs>>3); // the low byte of any register
    output_byte(0xF6);
    output_modrm(3,rs&7,0);
    output_byte(imm);
  }
  else
  {
    if(rs>=8) output_rex(0,0,0,1);
    output_byte(0xF7);
    output_modrm(3,rs&7,0);
    output_w32(imm);
  }
}

static void emit_not(int rs,int rt)
{
  if(rs!=rt) emit_mov(rs,rt);
  assem_debug("not %%%s",regname[rt]);
  output_byte(0xF7);
  output_modrm(3,rt,2);
}

static void emit_and(u_int rs1,u_int rs2,u_int rt)
{
  assert(rs1<8);
  assert(rs2<8);
  assert(rt<8);
  if(rs1==rt) {
    assem_debug("and %%%s,%%%s",regname[rs2],regname[rt]);
    output_byte(0x21);
    output_modrm(3,rs1,rs2);
  }
  else
  if(rs2==rt) {
    assem_debug("and %%%s,%%%s",regname[rs1],regname[rt]);
    output_byte(0x21);
    output_modrm(3,rs2,rs1);
  }
  else {
    emit_mov(rs1,rt);
    emit_and(rt,rs2,rt);
  }
}

static void emit_or(u_int rs1,u_int rs2,u_int rt)
{
  assert(rs1<8);
  assert(rs2<8);
  assert(rt<8);
  if(rs1==rt) {
    assem_debug("or %%%s,%%%s",regname[rs2],regname[rt]);
    output_byte(0x09);
    output_modrm(3,rs1,rs2);
  }
  else
  if(rs2==rt) {
    assem_debug("or %%%s,%%%s",regname[rs1],regname[rt]);
    output_byte(0x09);
    output_modrm(3,rs2,rs1);
  }
  else {
    emit_mov(rs1,rt);
    emit_or(rt,rs2,rt);
  }
}
static void emit_or_and_set_flags(int rs1,int rs2,int rt)
{
  emit_or(rs1,rs2,rt);
}

static void emit_xor(u_int rs1,u_int rs2,u_int rt)
{
  assert(rs1<8);
  assert(rs2<8);
  assert(rt<8);
  if(rs1==rt) {
    assem_debug("xor %%%s,%%%s",regname[rs2],regname[rt]);
    output_byte(0x31);
    output_modrm(3,rs1,rs2);
  }
  else
  if(rs2==rt) {
    assem_debug("xor %%%s,%%%s",regname[rs1],regname[rt]);
    output_byte(0x31);
    output_modrm(3,rs2,rs1);
  }
  else {
    emit_mov(rs1,rt);
    emit_xor(rt,rs2,rt);
  }
}

static void emit_movimm(int imm,u_int rt)
{
  assem_debug("mov $%d,%%%s",imm,regname[rt]);
  assert(rt<16);
  if(rt>=8) output_rex(0,0,0,1);
  output_byte(0xB8+(rt&7));
  output_w32(imm);
}

static void emit_movimm64(int64_t imm,u_int rt)
{
  assem_debug("mov $%lld,%%%s",imm,regname[rt]);
  assert(rt<16);
  output_rex(1,0,0,rt>>3);
  output_byte(0xB8+(rt&7));
  output_w64(imm);
}

static void emit_addimm(int rs,int imm,int rt)
{
  if(rs==rt) {
    if(imm!=0) {
      assem_debug("add $%d,%%%s",imm,regname[rt]);
      if(rt>=8) output_rex(0,0,0,1);
      if(imm<128&&imm>=-128) {
        output_byte(0x83);
        output_modrm(3,rt&7,0);
        output_byte(imm);
      }
      else
      {
        output_byte(0x81);
        output_modrm(3,rt&7,0);
        output_w32(imm);
      }
    }
  }
  else {
    if(imm!=0) {
      assem_debug("lea %d(%%%s),%%%s",imm,regname[rs],regname[rt]);
      if(rs>=8||rt>=8) output_rex(0,rt>>3,0,rs>>3);
      output_byte(0x8D);
      if(imm<128&&imm>=-128) {
        output_modrm(1,rs&7,rt&7);
        output_byte(imm);
      }else{
        output_modrm(2,rs&7,rt&7);
        output_w32(imm);
      }
    }else{
      emit_mov(rs,rt);
    }
  }
}

static void emit_addimm64(int rs,int imm,int rt)
{
  if(rs==rt) {
    if(imm!=0) {
      assem_debug("add $%d,%%%s",imm,regname[rt]);
      if(imm<128&&imm>=-128) {
        output_rex(1,0,0,rt>>3);
        output_byte(0x83);
        output_modrm(3,rt&7,0);
        output_byte(imm);
      }
      else
      {
        output_rex(1,0,0,rt>>3);
        output_byte(0x81);
        output_modrm(3,rt&7,0);
        output_w32(imm);
      }
    }
  }
  else {
    if(imm!=0) {
      assem_debug("lea %d(%%%s),%%%s",imm,regname[rs],regname[rt]);
      output_rex(1,rt>>3,0,rs>>3);
      output_byte(0x8D);
      if(imm<128&&imm>=-128) {
        output_modrm(1,rs&7,rt&7);
        output_byte(imm);
      }else{
        output_modrm(2,rs&7,rt&7);
        output_w32(imm);
      }
    }else{
      emit_mov(rs,rt);
    }
  }
}

static void emit_addimm_and_set_flags(int imm,int rt)
{
  assem_debug("add $%d,%%%s",imm,regname[rt]);
  if(imm<128&&imm>=-128) {
    output_byte(0x83);
    output_modrm(3,rt,0);
    output_byte(imm);
  }
  else
  {
    output_byte(0x81);
    output_modrm(3,rt,0);
    output_w32(imm);
  }
}
static void emit_addimm_no_flags(int imm,int rt)
{
  if(imm!=0) {
    assem_debug("lea %d(%%%s),%%%s",imm,regname[rt],regname[rt]);
    output_byte(0x8D);
    if(imm<128&&imm>=-128) {
      output_modrm(1,rt,rt);
      output_byte(imm);
    }else{
      output_modrm(2,rt,rt);
      output_w32(imm);
    }
  }
}

static void emit_adcimm(int imm,u_int rt)
{
  assem_debug("adc $%d,%%%s",imm,regname[rt]);
  assert(rt<8);
  if(imm<128&&imm>=-128) {
    output_byte(0x83);
    output_modrm(3,rt,2);
    output_byte(imm);
  }
  else
  {
    output_byte(0x81);
    output_modrm(3,rt,2);
    output_w32(imm);
  }
}
static void emit_sbbimm(int imm,u_int rt)
{
  assem_debug("sbb $%d,%%%s",imm,regname[rt]);
  assert(rt<8);
  if(imm<128&&imm>=-128) {
    output_byte(0x83);
    output_modrm(3,rt,3);
    output_byte(imm);
  }
  else
  {
    output_byte(0x81);
    output_modrm(3,rt,3);
    output_w32(imm);
  }
}

static void emit_addimm64_32(int rsh,int rsl,int imm,int rth,int rtl)
{
  if(rsh==rth&&rsl==rtl) {
    assem_debug("add $%d,%%%s",imm,regname[rtl]);
    if(imm<128&&imm>=-128) {
      output_byte(0x83);
      output_modrm(3,rtl,0);
      output_byte(imm);
    }
    else
    {
      output_byte(0x81);
      output_modrm(3,rtl,0);
      output_w32(imm);
    }
    assem_debug("adc $%d,%%%s",imm>>31,regname[rth]);
    output_byte(0x83);
    output_modrm(3,rth,2);
    output_byte(imm>>31);
  }
  else {
    emit_mov(rsh,rth);
    emit_mov(rsl,rtl);
    emit_addimm64_32(rth,rtl,imm,rth,rtl);
  }
}

static void emit_sub64_32(int rs1l,int rs1h,int rs2l,int rs2h,int rtl,int rth)
{
  if((rs1l==rtl)&&(rs1h==rth)) {
    assem_debug("sub %%%s,%%%s",regname[rs2l],regname[rs1l]);
    output_byte(0x29);
    output_modrm(3,rs1l,rs2l);
    assem_debug("sbb %%%s,%%%s",regname[rs2h],regname[rs1h]);
    output_byte(0x19);
    output_modrm(3,rs1h,rs2h);
  } else if((rs2l==rtl)&&(rs2h==rth)) {
    emit_neg(rs2l,rs2l);
    emit_adcimm(-1,rs2h);
    assem_debug("add %%%s,%%%s",regname[rs1l],regname[rs2l]);
    output_byte(0x01);
    output_modrm(3,rs2l,rs1l);
    emit_not(rs2h,rs2h);
    assem_debug("adc %%%s,%%%s",regname[rs1h],regname[rs2h]);
    output_byte(0x11);
    output_modrm(3,rs2h,rs1h);
  } else {
    emit_mov(rs1l,rtl);
    assem_debug("sub %%%s,%%%s",regname[rs2l],regname[rtl]);
    output_byte(0x29);
    output_modrm(3,rtl,rs2l);
    emit_mov(rs1h,rth);
    assem_debug("sbb %%%s,%%%s",regname[rs2h],regname[rth]);
    output_byte(0x19);
    output_modrm(3,rth,rs2h);
  }
}

static void emit_sbb(int rs1,int rs2)
{
  assem_debug("sbb %%%s,%%%s",regname[rs1],regname[rs2]);
  output_byte(0x19);
  output_modrm(3,rs2,rs1);
}

static void emit_andimm(int rs,int imm,int rt)
{
  if(imm==0) {
    emit_zeroreg(rt);
  }
  else if(rs==rt) {
    assem_debug("and $%d,%%%s",imm,regname[rt]);
    if(imm<128&&imm>=-128) {
      output_byte(0x83);
      output_modrm(3,rt,4);
      output_byte(imm);
    }
    else
    {
      output_byte(0x81);
      output_modrm(3,rt,4);
      output_w32(imm);
    }
  }
  else {
    emit_mov(rs,rt);
    emit_andimm(rt,imm,rt);
  }
}

static void emit_orimm(int rs,int imm,int rt)
{
  if(rs==rt) {
    if(imm!=0) {
      assem_debug("or $%d,%%%s",imm,regname[rt]);
      if(imm<128&&imm>=-128) {
        if(rt>=8) output_rex(0,0,0,1);
        output_byte(0x83);
        output_modrm(3,rt&7,1);
        output_byte(imm);
      }
      else
      {
        if(rt>=8) output_rex(0,0,0,1);
        output_byte(0x81);
        output_modrm(3,rt&7,1);
        output_w32(imm);
      }
    }
  }
  else {
    emit_mov(rs,rt);
    emit_orimm(rt,imm,rt);
  }
}

static void emit_xorimm(int rs,int imm,int rt)
{
  if(rs==rt) {
    if(imm!=0) {
      assem_debug("xor $%d,%%%s",imm,regname[rt]);
      if(imm<128&&imm>=-128) {
        output_byte(0x83);
        output_modrm(3,rt,6);
        output_byte(imm);
      }
      else
      {
        output_byte(0x81);
        output_modrm(3,rt,6);
        output_w32(imm);
      }
    }
  }
  else {
    emit_mov(rs,rt);
    emit_xorimm(rt,imm,rt);
  }
}

static void emit_shlimm(int rs,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("shl %%%s,%d",regname[rt],imm);
    assert(imm>0);
    if(imm==1) output_byte(0xD1);
    else output_byte(0xC1);
    output_modrm(3,rt,4);
    if(imm>1) output_byte(imm);
  }
  else {
    emit_mov(rs,rt);
    emit_shlimm(rt,imm,rt);
  }
}

static void emit_shlimm64(int rs,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("shl %%%s,%d",regname[rt],imm);
    assert(imm>0);
    output_rex(1,0,0,rt>>3);
    if(imm==1) output_byte(0xD1);
    else output_byte(0xC1);
    output_modrm(3,rt&7,4);
    if(imm>1) output_byte(imm);
  }
  else {
    emit_mov64(rs,rt);
    emit_shlimm64(rt,imm,rt);
  }
}

static void emit_shrimm(int rs,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("shr %%%s,%d",regname[rt],imm);
    assert(imm>0);
    if(imm==1) output_byte(0xD1);
    else output_byte(0xC1);
    output_modrm(3,rt,5);
    if(imm>1) output_byte(imm);
  }
  else {
    emit_mov(rs,rt);
    emit_shrimm(rt,imm,rt);
  }
}

static void emit_shrimm64(int rs,u_int imm,int rt)
{
  assert(rs==rt);
  if(rs==rt) {
    assem_debug("shr %%%s,%d",regname[rt],imm);
    assert(imm>0);
    output_rex(1,0,0,rt>>3);
    if(imm==1) output_byte(0xD1);
    else output_byte(0xC1);
    output_modrm(3,rt&7,5);
    if(imm>1) output_byte(imm);
  }
  else {
    emit_mov64(rs,rt);
    emit_shrimm64(rt,imm,rt);
  }
}

static void emit_sarimm(int rs,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("sar %%%s,%d",regname[rt],imm);
    assert(imm>0);
    if(rt>=8) output_rex(0,0,0,rt>>3);
    if(imm==1) output_byte(0xD1);
    else output_byte(0xC1);
    output_modrm(3,rt&7,7);
    if(imm>1) output_byte(imm);
  }
  else {
    emit_mov(rs,rt);
    emit_sarimm(rt,imm,rt);
  }
}

static void emit_rorimm(int rs,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("ror %%%s,%d",regname[rt],imm);
    assert(imm>0);
    if(imm==1) output_byte(0xD1);
    else output_byte(0xC1);
    output_modrm(3,rt,1);
    if(imm>1) output_byte(imm);
  }
  else {
    emit_mov(rs,rt);
    emit_rorimm(rt,imm,rt);
  }
}

static void emit_shldimm(int rs,int rs2,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("shld %%%s,%%%s,%d",regname[rt],regname[rs2],imm);
    assert(imm>0);
    output_byte(0x0F);
    output_byte(0xA4);
    output_modrm(3,rt,rs2);
    output_byte(imm);
  }
  else {
    emit_mov(rs,rt);
    emit_shldimm(rt,rs2,imm,rt);
  }
}

static void emit_shrdimm(int rs,int rs2,u_int imm,int rt)
{
  if(rs==rt) {
    assem_debug("shrd %%%s,%%%s,%d",regname[rt],regname[rs2],imm);
    assert(imm>0);
    output_byte(0x0F);
    output_byte(0xAC);
    output_modrm(3,rt,rs2);
    output_byte(imm);
  }
  else {
    emit_mov(rs,rt);
    emit_shrdimm(rt,rs2,imm,rt);
  }
}

static void emit_shlcl(int r)
{
  assem_debug("shl %%%s,%%cl",regname[r]);
  if(r>=8)output_rex(0,0,0,r>>3);
  output_byte(0xD3);
  output_modrm(3,r&7,4);
}
static void emit_shrcl(int r)
{
  assem_debug("shr %%%s,%%cl",regname[r]);
  if(r>=8)output_rex(0,0,0,r>>3);
  output_byte(0xD3);
  output_modrm(3,r&7,5);
}
static void emit_sarcl(int r)
{
  assem_debug("sar %%%s,%%cl",regname[r]);
  output_byte(0xD3);
  output_modrm(3,r,7);
}

static void emit_shldcl(int r1,int r2)
{
  assem_debug("shld %%%s,%%%s,%%cl",regname[r1],regname[r2]);
  output_byte(0x0F);
  output_byte(0xA5);
  output_modrm(3,r1,r2);
}
static void emit_shrdcl(int r1,int r2)
{
  assem_debug("shrd %%%s,%%%s,%%cl",regname[r1],regname[r2]);
  output_byte(0x0F);
  output_byte(0xAD);
  output_modrm(3,r1,r2);
}

static void emit_cmpimm(int rs,int imm)
{
  assem_debug("cmp $%d,%%%s",imm,regname[rs]);
  if(imm<128&&imm>=-128) {
    if(rs>=8) output_rex(0,0,0,1);
    output_byte(0x83);
    output_modrm(3,rs&7,7);
    output_byte(imm);
  }
  else
  {
    if(rs>=8) output_rex(0,0,0,1);
    output_byte(0x81);
    output_modrm(3,rs&7,7);
    output_w32(imm);
  }
}

static void emit_cmovne(const u_int *addr,int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("cmovne %llx,%%%s",(intptr_t)addr,regname[rt]);
  if(addr==&const_zero) assem_debug(" [zero]");
  else if(addr==&const_one) assem_debug(" [one]");
  else assem_debug("");
  output_byte(0x0F);
  output_byte(0x45);
  output_modrm(0,5,rt);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_cmovl(const u_int *addr,int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("cmovl %llx,%%%s",(intptr_t)addr,regname[rt]);
  if(addr==&const_zero) assem_debug(" [zero]");
  else if(addr==&const_one) assem_debug(" [one]");
  else assem_debug("");
  output_byte(0x0F);
  output_byte(0x4C);
  output_modrm(0,5,rt);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_cmovs(const u_int *addr,int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("cmovs %llx,%%%s",(intptr_t)addr,regname[rt]);
  if(addr==&const_zero) assem_debug(" [zero]");
  else if(addr==&const_one) assem_debug(" [one]");
  else assem_debug("");
  output_byte(0x0F);
  output_byte(0x48);
  output_modrm(0,5,rt);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_cmovne_reg(int rs,int rt)
{
  assem_debug("cmovne %%%s,%%%s",regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0x45);
  output_modrm(3,rs,rt);
}
static void emit_cmovl_reg(int rs,int rt)
{
  assem_debug("cmovl %%%s,%%%s",regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0x4C);
  output_modrm(3,rs,rt);
}
static void emit_cmovs_reg(int rs,int rt)
{
  assem_debug("cmovs %%%s,%%%s",regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0x48);
  output_modrm(3,rs,rt);
}
static void emit_setl(int rt)
{
  assem_debug("setl %%%s",regname[rt]);
  output_byte(0x0F);
  output_byte(0x9C);
  output_modrm(3,rt,2);
}
static void emit_movzbl_reg(int rs, int rt)
{
  if(rs<4&&rt<8) {
    assem_debug("movzbl %%%s,%%%s",regname[rs]+1,regname[rt]);
    output_byte(0x0F);
    output_byte(0xB6);
    output_modrm(3,rs,rt);
  }
  else {
    assert(rs<8);
    assert(rt<8);
    assem_debug("movzbl %%%s,%%%s",regname[rs]+1,regname[rt]);
    output_rex(0,rt>>3,0,rs>>3);
    output_byte(0x0F);
    output_byte(0xB6);
    output_modrm(3,rs&7,rt&7);
  }
}

static void emit_slti32(int rs,int imm,int rt)
{
  if(rs!=rt) emit_zeroreg(rt);
  emit_cmpimm(rs,imm);
  if(rt<4) {
    emit_setl(rt);
    if(rs==rt) emit_movzbl_reg(rt,rt);
  }
  else
  {
    if(rs==rt) emit_movimm(0,rt);
    emit_cmovl(&const_one,rt);
  }
}
static void emit_sltiu32(int rs,int imm,int rt)
{
  if(rs!=rt) emit_zeroreg(rt);
  emit_cmpimm(rs,imm);
  if(rs==rt) emit_movimm(0,rt);
  emit_adcimm(0,rt);
}
static void emit_slti64_32(int rsh,int rsl,int imm,int rt)
{
  assert(rsh!=rt);
  // the lower half has no sign of its own
  emit_sltiu32(rsl,imm,rt);
  if(imm>=0)
  {
    emit_test(rsh,rsh);
    emit_cmovne(&const_zero,rt);
    emit_cmovs(&const_one,rt);
  }
  else
  {
    emit_cmpimm(rsh,-1);
    emit_cmovne(&const_zero,rt);
    emit_cmovl(&const_one,rt);
  }
}
static void emit_sltiu64_32(int rsh,int rsl,int imm,int rt)
{
  assert(rsh!=rt);
  emit_sltiu32(rsl,imm,rt);
  if(imm>=0)
  {
    emit_test(rsh,rsh);
    emit_cmovne(&const_zero,rt);
  }
  else
  {
    emit_cmpimm(rsh,-1);
    emit_cmovne(&const_one,rt);
  }
}

static void emit_cmp(int rs,int rt)
{
  assem_debug("cmp %%%s,%%%s",regname[rt],regname[rs]);
  output_byte(0x39);
  output_modrm(3,rs,rt);
}
static void emit_set_gz32(int rs, int rt)
{
  //assem_debug("set_gz32");
  emit_cmpimm(rs,1);
  emit_movimm(1,rt);
  emit_cmovl(&const_zero,rt);
}
static void emit_set_nz32(int rs, int rt)
{
  //assem_debug("set_nz32");
  emit_cmpimm(rs,1);
  emit_movimm(1,rt);
  emit_sbbimm(0,rt);
}
static void emit_set_gz64_32(int rsh, int rsl, int rt)
{
  //assem_debug("set_gz64");
  // the lower half has no sign of its own
  emit_set_nz32(rsl,rt);
  emit_test(rsh,rsh);
  emit_cmovne(&const_one,rt);
  emit_cmovs(&const_zero,rt);
}
static void emit_set_nz64_32(int rsh, int rsl, int rt)
{
  //assem_debug("set_nz64");
  emit_or_and_set_flags(rsh,rsl,rt);
  emit_cmovne(&const_one,rt);
}
static void emit_set_if_less32(int rs1, int rs2, int rt)
{
  //assem_debug("set if less (%%%s,%%%s),%%%s",regname[rs1],regname[rs2],regname[rt]);
  if(rs1!=rt&&rs2!=rt) emit_zeroreg(rt);
  emit_cmp(rs1,rs2);
  if(rs1==rt||rs2==rt) emit_movimm(0,rt);
  emit_cmovl(&const_one,rt);
}
static void emit_set_if_carry32(int rs1, int rs2, int rt)
{
  //assem_debug("set if carry (%%%s,%%%s),%%%s",regname[rs1],regname[rs2],regname[rt]);
  if(rs1!=rt&&rs2!=rt) emit_zeroreg(rt);
  emit_cmp(rs1,rs2);
  if(rs1==rt||rs2==rt) emit_movimm(0,rt);
  emit_adcimm(0,rt);
}
static void emit_set_if_less64_32(int u1, int l1, int u2, int l2, int rt)
{
  //assem_debug("set if less64 (%%%s,%%%s,%%%s,%%%s),%%%s",regname[u1],regname[l1],regname[u2],regname[l2],regname[rt]);
  assert(u1!=rt);
  assert(u2!=rt);
  emit_cmp(l1,l2);
  emit_mov(u1,rt);
  emit_sbb(u2,rt);
  emit_movimm(0,rt);
  emit_cmovl(&const_one,rt);
}
static void emit_set_if_carry64_32(int u1, int l1, int u2, int l2, int rt)
{
  //assem_debug("set if carry64 (%%%s,%%%s,%%%s,%%%s),%%%s",regname[u1],regname[l1],regname[u2],regname[l2],regname[rt]);
  assert(u1!=rt);
  assert(u2!=rt);
  emit_cmp(l1,l2);
  emit_mov(u1,rt);
  emit_sbb(u2,rt);
  emit_movimm(0,rt);
  emit_adcimm(0,rt);
}

static void emit_call(intptr_t a)
{
  assem_debug("call %llx (%llx+%llx)",a,(intptr_t)out+5,a-(intptr_t)out-5);
  output_byte(0xe8);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jmp(intptr_t a)
{
  assem_debug("jmp %llx (%llx+%llx)",a,(intptr_t)out+5,a-(intptr_t)out-5);
  output_byte(0xe9);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jne(intptr_t a)
{
  assem_debug("jne %llx",a);
  output_byte(0x0f);
  output_byte(0x85);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jeq(intptr_t a)
{
  assem_debug("jeq %llx",a);
  output_byte(0x0f);
  output_byte(0x84);
  output_w32(a-(intptr_t)out-4);
}
static void emit_js(intptr_t a)
{
  assem_debug("js %llx",a);
  output_byte(0x0f);
  output_byte(0x88);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jns(intptr_t a)
{
  assem_debug("jns %llx",a);
  output_byte(0x0f);
  output_byte(0x89);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jl(intptr_t a)
{
  assem_debug("jl %llx",a);
  output_byte(0x0f);
  output_byte(0x8c);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jge(intptr_t a)
{
  assem_debug("jge %llx",a);
  output_byte(0x0f);
  output_byte(0x8d);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jno(intptr_t a)
{
  assem_debug("jno %llx",a);
  output_byte(0x0f);
  output_byte(0x81);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jc(intptr_t a)
{
  assem_debug("jc %llx",a);
  output_byte(0x0f);
  output_byte(0x82);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jae(intptr_t a)
{
  assem_debug("jae %llx",a);
  output_byte(0x0f);
  output_byte(0x83);
  output_w32(a-(intptr_t)out-4);
}
static void emit_jb(intptr_t a)
{
  assem_debug("jb %llx",a);
  output_byte(0x0f);
  output_byte(0x82);
  output_w32(a-(intptr_t)out-4);
}

static void emit_pushimm(int imm)
{
  assert(0);
  assem_debug("push $%x",imm);
  output_byte(0x68);
  output_w32(imm);
}
static void emit_pushreg(u_int r)
{
  assem_debug("push %%%s",regname[r]);
  if(r>=8)
    output_rex(0,0,0,r>>3);
  output_byte(0x50+(r&7));
}
static void emit_popreg(u_int r)
{
  assem_debug("pop %%%s",regname[r]);
  if(r>=8)
    output_rex(0,0,0,r>>3);
  output_byte(0x58+(r&7));
}
static void emit_callreg(u_int r)
{
  assem_debug("call *%%%s",regname[r]);
  assert(r<8);
  output_byte(0xFF);
  output_modrm(3,r,2);
}
static void emit_jmpreg(u_int r)
{
  assem_debug("jmp *%%%s",regname[r]);
  assert(r<8);
  output_byte(0xFF);
  output_modrm(3,r,4);
}
static void emit_jmpmem_indexed(u_int addr,u_int r)
{
  assem_debug("jmp *%x(%%%s)",addr,regname[r]);
  assert(r<8);
  output_byte(0xFF);
  output_modrm(2,r,4);
  output_w32(addr);
}

static void emit_addmem64(intptr_t addr,int hr)
{
  assert(0);
  assert(addr-(intptr_t)out>-2147483648LL&&addr-(intptr_t)out<2147483647LL);
  if(addr==(intptr_t)&g_dev.r4300.new_dynarec_hot_state.ram_offset) assem_debug("add (%llx),%%%s [ram_offset]",addr,regname[hr]);
  //else if(addr==(intptr_t)&rounding_modes_ptr) assem_debug("add (%x),%%%s [rounding_modes]",addr,regname[hr]);
  else assem_debug("add (%llx),%%%s",addr,regname[hr]);
  output_rex(1,hr>>3,0,0); // 64-bit load
  output_byte(0x03);
  output_modrm(0,5,hr&7);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
// Undo the above operation
static void emit_submem64(intptr_t addr,int hr)
{
  assert(0);
  assert(addr-(intptr_t)out>-2147483648LL&&addr-(intptr_t)out<2147483647LL);
  if(addr==(intptr_t)&g_dev.r4300.new_dynarec_hot_state.ram_offset) assem_debug("sub (%llx),%%%s [ram_offset]",addr,regname[hr]);
  else assem_debug("sub (%llx),%%%s",addr,regname[hr]);
  output_rex(1,hr>>3,0,0); // 64-bit load
  output_byte(0x2B);
  output_modrm(0,5,hr&7);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}

static void emit_readword(intptr_t addr, int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("mov %llx,%%%s",addr,regname[rt]);
  output_byte(0x8B);
  output_modrm(0,5,rt);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_readword_indexed(intptr_t addr, int rs, int rt)
{
  assem_debug("mov %llx+%%%s,%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x8B);
  if(addr<128&&addr>=-128) {
    output_modrm(1,rs,rt);
    if(rs==ESP) output_sib(0,4,4);
    output_byte(addr);
  }
  else
  {
    assert((uintptr_t)addr<4294967296LL);
    output_modrm(2,rs,rt);
    if(rs==ESP) output_sib(0,4,4);
    output_w32(addr);
  }
}
/* What loads go by is an entry of memory_map as it is, a quarter of what is to
 * be added to the address: the way it is addressed takes that times four. The
 * offset of RDRAM is not in quarters. */
static int load_map_scale(int map)
{
  return (using_tlb&&map!=HOST_TEMPREG)?2:0;
}

static void emit_readword_indexed_tlb(int addr, int rs, int map, int rt)
{
  assert(map>=0);
  /*if(map<0) emit_readword_indexed(addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs, rt);
  else*/ {
    assem_debug("mov %x(%%%s,%%%s),%%%s",addr,regname[rs],regname[map],regname[rt]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(map>=8)
    {
      assert(map==HOST_TEMPREG);
      output_rex(0,0,map>>3,0);
    }
    output_byte(0x8B);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_w32(addr);
    }
  }
}
static void emit_readdword_dualindexedx8(int rs1, int rs2, int rt)
{
  assem_debug("mov (%%%s,%%%s,8),%%%s",regname[rs1],regname[rs2],regname[rt]);
  assert(rs1!=ESP);
  output_rex(1,rt>>3,rs2>>3,rs1>>3);
  output_byte(0x8B);
  if(rs1!=EBP) {
    output_modrm(0,4,rt&7);
    output_sib(3,rs2&7,rs1&7);
  }
  else {
    output_modrm(1,4,rt);
    output_sib(3,rs2&7,rs1&7);
    output_byte(0);
  }
}
static void emit_movmem_indexedx4(int addr, int rs, int rt)
{
  assert(0);
  assem_debug("mov (%x,%%%s,4),%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x8B);
  output_modrm(0,4,rt);
  output_sib(2,rs,5);
  output_w32(addr);
}
static void emit_movmem_indexedx4_addr32(int addr, int rs, int rt)
{
  assert(0);
  assem_debug("addr32 mov (%x,%%%s,4),%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x67);
  output_byte(0x8B);
  output_modrm(0,4,rt);
  output_sib(2,rs,5);
  output_w32(addr);
}
static void emit_movmem_indexedx8(int addr, int rs, int rt)
{
  assert(0);
  assem_debug("mov (%x,%%%s,8),%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x8B);
  output_modrm(0,4,rt);
  output_sib(3,rs,5);
  output_w32(addr);
}
static void emit_movmem64_irrx8(int offset, int rs1, int rs2, int rt)
{
  assert(0);
  assem_debug("mov %x(%%%s,%%%s,8),%%%s",offset,regname[rs1],regname[rs2],regname[rt]);
  output_rex(1,rt>>3,rs2>>3,rs1>>3);
  output_byte(0x8B);
  if(offset!=0||rs1==EBP) {
    output_modrm(2,4,rt&7);
    output_sib(3,rs2&7,rs1&7);
    output_w32(offset);
  }else{
    output_modrm(0,4,rt&7);
    output_sib(3,rs2&7,rs1&7);
  }
}
static void emit_movmem64(intptr_t addr, int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movq %llx,%%%s",addr,regname[rt]);
  output_rex(1,rt>>3,0,0);
  output_byte(0x8B);
  output_modrm(0,5,rt&7);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_readdword_indexed(intptr_t addr, int rs, int rt)
{
  assem_debug("mov %x+%%%s,%%%s",addr,regname[rs],regname[rt]);
  output_rex(1,rt>>3,0,rs>>3);
  output_byte(0x8B);
  if(addr<128&&addr>=-128) {
    output_modrm(1,rs&7,rt&7);
    if(rs==ESP) output_sib(0,4,4);
    output_byte(addr);
  }
  else
  {
    assert(addr<4294967296LL);
    output_modrm(2,rs&7,rt&7);
    if(rs==ESP) output_sib(0,4,4);
    output_w32(addr);
  }
}
static void emit_readdword_indexed_tlb(int addr, int rs, int map, int rh, int rl)
{
  assert(map>=0);
  assert(rh!=rs);
  if(rh>=0) emit_readword_indexed_tlb(addr, rs, map, rh);
  emit_readword_indexed_tlb(addr+4, rs, map, rl);
}
static void emit_movsbl(intptr_t addr, int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movsbl %llx,%%%s",addr,regname[rt]);
  output_byte(0x0F);
  output_byte(0xBE);
  output_modrm(0,5,rt);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_movsbl_indexed(uintptr_t addr, int rs, int rt)
{
  assert(addr<4294967296LL);
  assem_debug("movsbl %llx+%%%s,%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0xBE);
  output_modrm(2,rs,rt);
  output_w32(addr);
}
static void emit_movsbl_indexed_tlb(int addr, int rs, int map, int rt)
{
  assert(map>=0);
  /*if(map<0) emit_movsbl_indexed(addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs, rt);
  else*/ {
    assem_debug("movsbl %x(%%%s,%%%s),%%%s",addr,regname[rs],regname[map],regname[rt]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(map>=8)
    {
      assert(map==HOST_TEMPREG);
      output_rex(0,0,map>>3,0);
    }
    output_byte(0x0F);
    output_byte(0xBE);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_w32(addr);
    }
  }
}
static void emit_movswl(intptr_t addr, int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movswl %llx,%%%s",addr,regname[rt]);
  output_byte(0x0F);
  output_byte(0xBF);
  output_modrm(0,5,rt);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_movswl_indexed(uintptr_t addr, int rs, int rt)
{
  assert(addr<4294967296LL);
  assem_debug("movswl %llx+%%%s,%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0xBF);
  output_modrm(2,rs,rt);
  output_w32(addr);
}
static void emit_movswl_indexed_tlb(int addr, int rs, int map, int rt)
{
  assert(map>=0);
  /*if(map<0) emit_movswl_indexed(addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs, rt);
  else*/ {
    assem_debug("movswl %x(%%%s,%%%s),%%%s",addr,regname[rs],regname[map],regname[rt]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(map>=8)
    {
      assert(map==HOST_TEMPREG);
      output_rex(0,0,map>>3,0);
    }
    output_byte(0x0F);
    output_byte(0xBF);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_w32(addr);
    }
  }
}
static void emit_movzbl(intptr_t addr, int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movzbl %llx,%%%s",addr,regname[rt]);
  output_byte(0x0F);
  output_byte(0xB6);
  output_modrm(0,5,rt);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_movzbl_indexed(uintptr_t addr, int rs, int rt)
{
  assert(addr<4294967296LL);
  assem_debug("movzbl %llx+%%%s,%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0xB6);
  output_modrm(2,rs,rt);
  output_w32(addr);
}
static void emit_movzbl_indexed_tlb(int addr, int rs, int map, int rt)
{
  assert(map>=0);
  /*if(map<0) emit_movzbl_indexed(addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs, rt);
  else*/ {
    assem_debug("movzbl %x(%%%s,%%%s),%%%s",addr,regname[rs],regname[map],regname[rt]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(map>=8)
    {
      assert(map==HOST_TEMPREG);
      output_rex(0,0,map>>3,0);
    }
    output_byte(0x0F);
    output_byte(0xB6);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_w32(addr);
    }
  }
}
static void emit_movzwl(intptr_t addr, int rt)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movzwl %llx,%%%s",addr,regname[rt]);
  output_byte(0x0F);
  output_byte(0xB7);
  output_modrm(0,5,rt);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_movzwl_indexed(uintptr_t addr, int rs, int rt)
{
  assert(addr<4294967296LL);
  assem_debug("movzwl %llx+%%%s,%%%s",addr,regname[rs],regname[rt]);
  output_byte(0x0F);
  output_byte(0xB7);
  output_modrm(2,rs,rt);
  output_w32(addr);
}
static void emit_movzwl_indexed_tlb(int addr, int rs, int map, int rt)
{
  assert(map>=0);
  /*if(map<0) emit_movzwl_indexed(addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs, rt);
  else*/ {
    assem_debug("movzwl %x(%%%s,%%%s),%%%s",addr,regname[rs],regname[map],regname[rt]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(map>=8)
    {
      assert(map==HOST_TEMPREG);
      output_rex(0,0,map>>3,0);
    }
    output_byte(0x0F);
    output_byte(0xB7);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt);
      output_sib(load_map_scale(map),map&7,rs);
      output_w32(addr);
    }
  }
}

static void emit_xchg(int rs, int rt)
{
  assem_debug("xchg %%%s,%%%s",regname[rs],regname[rt]);
  if(rs==EAX) {
    output_byte(0x90+rt);
  }
  else
  {
    output_byte(0x87);
    output_modrm(3,rs,rt);
  }
}
static void emit_xchg64(int rs, int rt)
{
  assem_debug("xchg %%%s,%%%s",regname[rs],regname[rt]);
  if(rs==EAX) {
    output_rex(1,0,0,rt>>3); // FIXME
    output_byte(0x90+(rt&7));
  }
  else
  {
    output_rex(1,0,0,rt>>3); // FIXME
    output_byte(0x87);
    output_modrm(3,rs,rt&7);
  }
}
static void emit_writeword(int rt, intptr_t addr)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movl %%%s,%llx",regname[rt],addr);
  if(rt>=8) output_rex(0,1,0,0);
  output_byte(0x89);
  output_modrm(0,5,rt&7);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_writeword_indexed(int rt, intptr_t addr, int rs)
{
  assem_debug("mov %%%s,%llx+%%%s",regname[rt],addr,regname[rs]);
  output_byte(0x89);
  if(addr<128&&addr>=-128) {
    output_modrm(1,rs,rt);
    if(rs==ESP) output_sib(0,4,4);
    output_byte(addr);
  }
  else
  {
    assert((uintptr_t)addr<4294967296LL);
    output_modrm(2,rs,rt);
    if(rs==ESP) output_sib(0,4,4);
    output_w32(addr);
  }
}

static void emit_writeword_indexed_tlb(int rt, int addr, int rs, int map)
{
  assert(map>=0);
  /*if(map<0) emit_writeword_indexed(rt, addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs);
  else*/ {
    assem_debug("mov %%%s,%x(%%%s,%%%s)",regname[rt],addr,regname[rs],regname[map]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(map>=8)
    {
      assert(map==HOST_TEMPREG);
      output_rex(0,0,map>>3,0);
    }
    output_byte(0x89);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt);
      output_sib(0,map&7,rs);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt);
      output_sib(0,map&7,rs);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt);
      output_sib(0,map&7,rs);
      output_w32(addr);
    }
  }
}

static void emit_writedword_indexed_tlb(int rh, int rl, int addr, int rs, int map)
{
  assert(map>=0);
  assert(rh>=0);
  emit_writeword_indexed_tlb(rh, addr, rs, map);
  emit_writeword_indexed_tlb(rl, addr+4, rs, map);
}
static void emit_writehword(int rt, int addr)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movw %%%s,%llx",regname[rt]+1,addr);
  output_byte(0x66);
  output_byte(0x89);
  output_modrm(0,5,rt);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_writehword_indexed(int rt, intptr_t addr, int rs)
{
  assem_debug("movw %%%s,%llx+%%%s",regname[rt]+1,addr,regname[rs]);
  output_byte(0x66);
  output_byte(0x89);
  if(addr<128&&addr>=-128) {
    output_modrm(1,rs,rt);
    output_byte(addr);
  }
  else
  {
    assert((uintptr_t)addr<4294967296LL);
    output_modrm(2,rs,rt);
    output_w32(addr);
  }
}
static void emit_writehword_indexed_tlb(int rt, int addr, int rs, int map)
{
  assert(map>=0);
  /*if(map<0) emit_writehword_indexed(rt, addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs);
  else*/
  {
    assem_debug("movw %%%s,%x(%%%s,%%%s)",regname[rt]+1,addr,regname[rs],regname[map]);
    assert(rs!=ESP);
    output_byte(0x66);
    if(rt>=4||rs>=8||map>=8)
    {
      if(map>=8) assert(map==HOST_TEMPREG);
      assert(rs<8);
      output_rex(0,rt>>3,map>>3,rs>>3);
    }
    output_byte(0x89);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt&7);
      output_sib(0,map&7,rs&7);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt&7);
      output_sib(0,map&7,rs&7);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt&7);
      output_sib(0,map&7,rs&7);
      output_w32(addr);
    }
  }
}
static void emit_writebyte(int rt, int addr)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movb %%%cl,%llx",regname[rt][1],addr);
  if(rt>=4) output_rex(0,rt>>3,0,0);
  output_byte(0x88);
  output_modrm(0,5,rt&7);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
static void emit_writebyte_indexed(int rt, intptr_t addr, int rs)
{
  assem_debug("movb %%%cl,%llx+%%%s",regname[rt][1],addr,regname[rs]);
  if(rt>=4||rs>=8) output_rex(0,rt>>3,0,rs>>3);
  output_byte(0x88);
  if(addr<128&&addr>=-128) {
    output_modrm(1,rs&7,rt&7);
    output_byte(addr);
  }
  else
  {
    assert((uintptr_t)addr<4294967296LL);
    output_modrm(2,rs,rt);
    output_w32(addr);
  }
}
static void emit_writebyte_indexed_tlb(int rt, int addr, int rs, int map)
{
  assert(map>=0);
  /*if(map<0) emit_writebyte_indexed(rt, addr+(intptr_t)g_dev.rdram.dram-0x80000000LL, rs);
  else*/
  {
    assem_debug("movb %%%cl,%x(%%%s,%%%s)",regname[rt][1],addr,regname[rs],regname[map]);
    assert(rs!=ESP);
    //output_byte(0x67);
    if(rt>=4||rs>=8||map>=8)
    {
      if(map>=8) assert(map==HOST_TEMPREG);
      assert(rs<8);
      output_rex(0,rt>>3,map>>3,rs>>3);
    }
    output_byte(0x88);
    if(addr==0&&rs!=EBP) {
      output_modrm(0,4,rt&7);
      output_sib(0,map&7,rs&7);
    }
    else if(addr<128&&addr>=-128) {
      output_modrm(1,4,rt&7);
      output_sib(0,map&7,rs&7);
      output_byte(addr);
    }
    else
    {
      output_modrm(2,4,rt&7);
      output_sib(0,map&7,rs&7);
      output_w32(addr);
    }
  }
}
static void emit_writeword_imm(int imm, intptr_t addr)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movl $%x,%llx",imm,addr);
  output_byte(0xC7);
  output_modrm(0,5,0);
  output_w32(addr-(intptr_t)out-8); // Note: rip-relative in 64-bit mode
  output_w32(imm);
}
static void emit_writeword_imm_esp(int imm, intptr_t addr)
{
  assert(0);
  assem_debug("mov $%x,%llx(%%esp)",imm,addr);
  assert(addr>=-128&&addr<128);
  output_byte(0xC7);
  output_modrm(!!addr,4,0);
  output_sib(0,4,4);
  if(addr) output_byte(addr);
  output_w32(imm);
}
static void emit_writedword_imm32(int imm, intptr_t addr)
{
  assert(0);
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movq $%x,%llx",imm,addr);
  output_rex(1,0,0,0);
  output_byte(0xC7);
  output_modrm(0,5,0);
  output_w32(addr-(intptr_t)out-8); // Note: rip-relative in 64-bit mode
  output_w32(imm); // Note: This 32-bit value will be sign extended
}
static void emit_writebyte_imm(int imm, intptr_t addr)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movb $%x,%llx",imm,addr);
  assert(imm>=-128&&imm<128);
  output_byte(0xC6);
  output_modrm(0,5,0);
  output_w32(addr-(intptr_t)out-5); // Note: rip-relative in 64-bit mode
  output_byte(imm);
}
static void emit_writedword(int rt, intptr_t addr)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("movq %%%s,%llx",regname[rt],addr);
  output_rex(1,rt>>3,0,0);
  output_byte(0x89);
  output_modrm(0,5,rt&7);
  output_w32(addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}

static void emit_mul(int rs)
{
  assem_debug("mul %%%s",regname[rs]);
  output_byte(0xF7);
  output_modrm(3,rs,4);
}
static void emit_imul(int rs)
{
  assem_debug("imul %%%s",regname[rs]);
  output_byte(0xF7);
  output_modrm(3,rs,5);
}
static void emit_div(int rs)
{
  assem_debug("div %%%s",regname[rs]);
  output_byte(0xF7);
  output_modrm(3,rs,6);
}
static void emit_idiv(int rs)
{
  assem_debug("idiv %%%s",regname[rs]);
  output_byte(0xF7);
  output_modrm(3,rs,7);
}
static void emit_cdq(void)
{
  assem_debug("cdq");
  output_byte(0x99);
}

// Load 2 immediates optimizing for small code size
static void emit_mov2imm_compact(int imm1,u_int rt1,int imm2,u_int rt2)
{
  /* the 32-bit add wraps, so the difference is taken modulo 2^32 */
  int diff=(int)((u_int)imm2-(u_int)imm1);
  emit_movimm(imm1,rt1);
  if(diff<128&&diff>=-128) emit_addimm(rt1,diff,rt2);
  else emit_movimm(imm2,rt2);
}

// special case for checking pending_exception
static void emit_cmpmem_imm(intptr_t addr, int imm)
{
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assert(imm<128&&imm>=-127);
  assem_debug("cmp $%d,%llx",imm,addr);
  output_byte(0x83);
  output_modrm(0,5,7);
  output_w32(addr-(intptr_t)out-5); // Note: rip-relative in 64-bit mode
  output_byte(imm);
}

// special case for checking invalid_code
static void emit_cmpmem_indexedsr12_imm(int addr,int r,int imm)
{
  assert(0);
}
static void emit_cmpmem_indexedsr12_reg(int base,int r,int imm)
{
  assert(imm<128&&imm>=-127);
  assert(r>=0&&r<8);
  emit_shrimm(r,12,r);
  assem_debug("cmp $%d,(%%%s,%%%s)",imm,regname[r],regname[base]);
  output_byte(0x80);
  output_modrm(0,4,7);
  assert(r!=base);
  if(r!=EBP) {
    output_sib(0,base,r);
  }else{
    output_sib(0,r,base);
  }
  output_byte(imm);
}

// special case for checking hash_table
static void emit_cmpmem_dualindexed(int base,int rs,int rt)
{
  assert(rs>=0&&rs<8);
  assert(rt>=0&&rt<8);
  assert(base==HOST_TEMPREG);
  assem_debug("cmp (%%%s,%%%s),%%%s",regname[rs],regname[base],regname[rt]);
  output_rex(0,0,0,base>>3);
  output_byte(0x3B);
  output_modrm(0,4,rt);
  output_sib(0,rs,base&7);
}
static void emit_readdword_dualindexed(int offset, int base,int rs,int rt)
{
  assert(rs>=0&&rs<8);
  assert(rt>=0&&rt<8);
  assert(base==HOST_TEMPREG);
  assert(offset<128&&offset>=-128);
  assem_debug("mov %x(%%%s,%%%s),%%%s",offset,regname[rs],regname[base],regname[rt]);
  output_rex(1,0,0,base>>3);
  output_byte(0x8B);
  if(offset==0) {
    output_modrm(0,4,rt);
    output_sib(0,rs,base&7);
  }
  else if(offset<128&&offset>=-128) {
    output_modrm(1,4,rt);
    output_sib(0,rs,base&7);
    output_byte(offset);
  }
}

// special case for checking memory_map in verify_mapping
static void emit_cmpmem(intptr_t addr,int rt)
{
  assert(0);
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assert(rt>=0&&rt<8);
  assem_debug("cmp %llx,%%%s",addr,regname[rt]);
  output_byte(0x39);
  output_modrm(0,5,rt);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}

// Used to preload hash table entries
#ifdef IMM_PREFETCH
static void emit_prefetch(void *addr)
{
  assert(0);
  assert((intptr_t)addr-(intptr_t)out>=-2147483648LL&&(intptr_t)addr-(intptr_t)out<2147483647LL);
  assem_debug("prefetch %llx",(intptr_t)addr);
  output_byte(0x0F);
  output_byte(0x18);
  output_modrm(0,5,1);
  output_w32((intptr_t)addr-(intptr_t)out-4); // Note: rip-relative in 64-bit mode
}
#endif

/*void emit_submem(int r,intptr_t addr)
{
  assert(r>=0&&r<8);
  assem_debug("sub %llx,%%%s",addr,regname[r]);
  output_byte(0x2B);
  output_modrm(0,5,r);
  output_w32(addr);
}*/

static void emit_readptr(intptr_t addr, int rt)
{
  emit_movmem64(addr,rt);
}

static void emit_fldcw_indexed(intptr_t addr,int r)
{
  assert(0);
  assem_debug("fldcw %llx(%%%s,2)",addr,regname[r]);
  output_byte(0xd9);
  output_modrm(0,4,5);
  output_sib(1,r,5);
  output_w32(addr);
}
static unsigned int count_bits(u_int reglist)
{
  int count=0;
  while(reglist)
  {
    count+=reglist&1;
    reglist>>=1;
  }
  return count;
}

// Save registers before function call
// This code is executed infrequently so we try to minimize code size
// by pushing registers onto the stack instead of writing them to their
// usual locations
static void save_regs2(u_int reglist)
{
  int hr;
  reglist&=~(1<<ESP);
  int count=count_bits(reglist);
  if(count) {
    for(hr=0;hr<HOST_REGS*2;hr++) {
      if(hr!=EXCLUDE_REG) {
        if((reglist>>hr)&1) {
          emit_pushreg(hr);
        }
      }
    }
  }

  emit_addimm64(ESP,-(16-count)*8,ESP);
}
// Restore registers after function call
static void restore_regs2(u_int reglist)
{
  int hr;
  reglist&=~(1<<ESP);
  int count=count_bits(reglist);
  assert(count<=8);
  emit_addimm64(ESP,(16-count)*8,ESP);
  if(count) {
    for(hr=(HOST_REGS*2)-1;hr>=0;hr--) {
      if(hr!=EXCLUDE_REG) {
        if((reglist>>hr)&1) {
          emit_popreg(hr);
        }
      }
    }
  }
}

static void save_regs(u_int reglist)
{
  reglist&=CALLER_SAVED_REGS; // only save the caller-save registers
  save_regs2(reglist);
}

static void restore_regs(u_int reglist)
{
  reglist&=CALLER_SAVED_REGS; // only restore the caller-save registers
  restore_regs2(reglist);
}

/* Stubs/epilogue */

static void emit_extjump2(intptr_t addr, int target, intptr_t linker)
{
  u_char *ptr=(u_char *)addr;
  if(*ptr==0x0f)
  {
    assert(ptr[1]>=0x80&&ptr[1]<=0x8f);
    addr+=2;
  }
  else
  {
    assert(*ptr==0xe8||*ptr==0xe9);
    addr++;
  }
  emit_lea_rip(addr,ARG1_REG);
  emit_movimm(target,ARG2_REG);
  emit_jmp(linker);
}

static void do_invstub(int n)
{
  u_int reglist=stubs[n][3];
  set_jump_target(stubs[n][1],(intptr_t)out);
  save_regs(reglist);
  emit_call((intptr_t)invalidate_block_reg[stubs[n][4]]);
  restore_regs(reglist);
  emit_jmp(stubs[n][2]); // return address
}

static intptr_t do_dirty_stub(int i, struct ll_entry * head)
{
  assem_debug("do_dirty_stub %x",head->vaddr);
  emit_movimm64((intptr_t)head,ARG1_REG);
  emit_call((intptr_t)verify_code);
  intptr_t entry=(intptr_t)out;
  load_regs_entry(i);
  if(entry==(intptr_t)out) entry=instr_addr[i];
  emit_jmp(instr_addr[i]);
  return entry;
}

static void do_dirty_stub_ds(struct ll_entry *head)
{
  assem_debug("do_dirty_stub_ds %x",head->vaddr);
  emit_movimm64((intptr_t)head,ARG1_REG);
  emit_call((intptr_t)verify_code);
}

/* TLB */

static int do_tlb_r(int s,int ar,int map,int cache,int x,int c,u_int addr)
{
  if(c) {
    // Stores to memory go thru the mapper to detect self-modifying
    // code, loads don't.
    // if(addr<0x80800000) load directly from RDRAM to avoid generating tlb code

    if((signed int)addr>=(signed int)0xC0000000)
    {
      emit_movmem64((intptr_t)(g_dev.r4300.new_dynarec_hot_state.memory_map+(addr>>12)),map);
    }
    else if((signed int)addr<(signed int)0x80800000)
    {
      emit_loadreg(ROREG,HOST_TEMPREG); // On 64bit ROREG is needed to load from RDRAM
      return HOST_TEMPREG;
    }
    else
      return -1; // No mapping

  }
  else {
    if(cache<0)
      emit_loadreg(MMREG,cache=HOST_TEMPREG);

    assert(s!=map);
    emit_shrimm(s,12,map);
    // Schedule this while we wait on the load
    //if(x) emit_xorimm(addr,x,addr);
    emit_readdword_dualindexedx8(cache,map,map);
  }
  return map;
}
static int do_tlb_r_branch(int map, int c, u_int addr, intptr_t *jaddr)
{
  if(!c||(signed int)addr>=(signed int)0xC0000000) {
    emit_test64(map,map);
    *jaddr=(intptr_t)out;
    emit_js(0);
  }
  return map;
}

static int do_tlb_w(int s,int ar,int map,int cache,int x,int c,u_int addr)
{
  if(c) {
    if(addr<0x80800000||addr>=0xC0000000) {
      emit_movmem64((intptr_t)(g_dev.r4300.new_dynarec_hot_state.memory_map+(addr>>12)),map);
    }
    else
    {
      return -1; // No mapping
    }
  }
  else {
    if(cache<0)
      emit_loadreg(MMREG,cache=HOST_TEMPREG);

    assert(s!=map);
    emit_shrimm(s,12,map);
    // Schedule this while we wait on the load
    //if(x) emit_xorimm(s,x,addr);
    emit_readdword_dualindexedx8(cache,map,map);
  }
  emit_shlimm64(map,2,map);
  return map;
}
static void do_tlb_w_branch(int map, int c, u_int addr, intptr_t *jaddr)
{
  if(!c||addr<0x80800000||addr>=0xC0000000) {
    *jaddr=(intptr_t)out;
    emit_jc(0);
  }
}

// We don't need this for x64
static void generate_map_const(u_int addr,int reg) {
  // void *mapaddr=g_dev.r4300.new_dynarec_hot_state.memory_map+(addr>>12);
}

/* CTC1 to FCR31: cp1_mxcsr(), in code, and loaded where it is another one */
static void set_rounding_mode(int s,int temp)
{
  intptr_t mxcsr=(intptr_t)&g_dev.r4300.cp1.mxcsr;
  assert(temp>=0);
  emit_mov(s,HOST_TEMPREG);
  output_rex(0,0,0,1); // shr $9,%r15d
  output_byte(0xC1);
  output_modrm(3,HOST_TEMPREG&7,5);
  output_byte(24-15);
  output_rex(0,0,0,1); // and $0x8000,%r15d
  output_byte(0x81);
  output_modrm(3,HOST_TEMPREG&7,4);
  output_w32(0x8000);
  emit_neg(s,temp);
  emit_andimm(temp,3,temp);
  emit_shlimm(temp,13,temp);
  output_rex(0,1,0,0); // or %r15d,temp
  output_byte(0x09);
  output_modrm(3,temp,HOST_TEMPREG&7);
  emit_orimm(temp,0x1f80,temp);
  output_byte(0x39); // cmp temp,mxcsr
  output_modrm(0,5,temp);
  output_w32(mxcsr-(intptr_t)out-4);
  output_byte(0x74); // je over the next two
  output_byte(13);
  output_byte(0x89); // mov temp,mxcsr
  output_modrm(0,5,temp);
  output_w32(mxcsr-(intptr_t)out-4);
  output_byte(0x0f); // ldmxcsr mxcsr
  output_byte(0xae);
  output_modrm(0,5,2);
  output_w32(mxcsr-(intptr_t)out-4);
}

/* Special assem */

/* Shifts HOST_TEMPREG, all 64 bits of it if @wide, by the register @shift, in
   the way of the shift group's operation @op, by 5 bits of that even then if
   @five. ECX comes back as it was. */
static void emit_shift_temp(int op,int wide,int shift,int five,struct regstat *i_regs)
{
  int saved=(shift!=ECX||five)&&i_regs->regmap[ECX]>=0;
  if(saved) {
    assem_debug("mov %%rcx,%%r8");
    output_rex(1,0,0,1);
    output_byte(0x89);
    output_modrm(3,0,ECX);
  }
  if(shift!=ECX) emit_mov(shift,ECX);
  if(five) emit_andimm(ECX,31,ECX);
  assem_debug("%s %%%s,%%cl",op==4?"shl":op==5?"shr":"sar",regname[HOST_TEMPREG]);
  output_rex(wide,0,0,1);
  output_byte(0xD3);
  output_modrm(3,HOST_TEMPREG&7,op);
  if(saved) {
    assem_debug("mov %%r8,%%rcx");
    output_rex(1,1,0,0);
    output_byte(0x89);
    output_modrm(3,ECX,0);
  }
}

/* shl or shr of all 64 bits of HOST_TEMPREG by 32 */
static void emit_shift_temp_32(int op)
{
  assem_debug("%s %%%s,32",op==4?"shl":"shr",regname[HOST_TEMPREG]);
  output_rex(1,0,0,1);
  output_byte(0xC1);
  output_modrm(3,HOST_TEMPREG&7,op);
  output_byte(32);
}

/* or of the word in @rs, zero-extended, into HOST_TEMPREG */
static void emit_or_temp(int rs)
{
  emit_mov(rs,R9);
  assem_debug("or %%r9,%%%s",regname[HOST_TEMPREG]);
  output_rex(1,1,0,1);
  output_byte(0x09);
  output_modrm(3,HOST_TEMPREG&7,R9&7);
}

/* The sources are read before anything is written, so any of the registers
   may be the same, or ECX */
static void shift_assemble_x64(int i,struct regstat *i_regs)
{
  if(rt1[i]) {
    int op=(opcode2[i]&3)==0?4:(opcode2[i]&3)==2?5:7;
    signed char sl=get_reg(i_regs->regmap,rs1[i]);
    signed char tl=get_reg(i_regs->regmap,rt1[i]);
    signed char shift=get_reg(i_regs->regmap,rs2[i]);
    if(opcode2[i]<=0x07) // SLLV/SRLV/SRAV
    {
      if(tl>=0){
        if(rs1[i]==0)
        {
          emit_zeroreg(tl);
        }
        else if(rs2[i]==0)
        {
          assert(sl>=0);
          if(sl!=tl) emit_mov(sl,tl);
        }
        else
        {
          assert(sl>=0);
          assert(shift>=0);
          if(op==7&&sra_has_upper(i_regs,i)) {
            emit_mov(get_reg(i_regs->regmap,rs1[i]|64),HOST_TEMPREG);
            emit_shift_temp_32(4);
            emit_or_temp(sl);
            emit_shift_temp(op,1,shift,1,i_regs);
            emit_mov(HOST_TEMPREG,tl);
          }
          else if(shift==ECX&&tl!=ECX) {
            if(sl!=tl) emit_mov(sl,tl);
            if(op==4) emit_shlcl(tl);
            else if(op==5) emit_shrcl(tl);
            else emit_sarcl(tl);
          }
          else {
            emit_mov(sl,HOST_TEMPREG);
            emit_shift_temp(op,0,shift,0,i_regs);
            emit_mov(HOST_TEMPREG,tl);
          }
        }
      }
    } else { // DSLLV/DSRLV/DSRAV
      signed char th=get_reg(i_regs->regmap,rt1[i]|64);
      signed char sh=get_reg(i_regs->regmap,rs1[i]|64);
      if(tl>=0){
        if(rs1[i]==0)
        {
          emit_zeroreg(tl);
          if(th>=0) emit_zeroreg(th);
        }
        else if(rs2[i]==0)
        {
          assert(sl>=0);
          if(sl!=tl) emit_mov(sl,tl);
          if(th>=0&&sh!=th) emit_mov(sh,th);
        }
        else
        {
          assert(sl>=0);
          assert(sh>=0);
          assert(shift>=0);
          emit_mov(sh,HOST_TEMPREG);
          emit_shift_temp_32(4);
          emit_or_temp(sl);
          emit_shift_temp(op,1,shift,0,i_regs);
          emit_mov(HOST_TEMPREG,tl);
          if(th>=0) {
            emit_shift_temp_32(5);
            emit_mov(HOST_TEMPREG,th);
          }
        }
      }
    }
  }
}
#define shift_assemble shift_assemble_x64

static void loadlr_assemble_x64(int i,struct regstat *i_regs)
{
  signed char s,th,tl,temp,temp2,temp2h,addr,map=-1,cache=-1;
  int offset,type=0,memtarget=0,c=0;
  intptr_t jaddr=0;
  u_int hr,reglist=0;
  th=get_reg(i_regs->regmap,rt1[i]|64);
  tl=get_reg(i_regs->regmap,rt1[i]);
  s=get_reg(i_regs->regmap,rs1[i]);
  temp=get_reg(i_regs->regmap,-1);
  temp2=get_reg(i_regs->regmap,FTEMP);
  temp2h=get_reg(i_regs->regmap,FTEMP|64);
  addr=get_reg(i_regs->regmap,AGEN1+(i&1));
  assert(addr<0);
  assert(temp>=0);
  assert(temp2>=0);
  offset=imm[i];

  for(hr=0;hr<HOST_REGS;hr++) {
    if(i_regs->regmap[hr]>=0) reglist|=1<<hr;
  }
  reglist|=1<<temp;
  if(s>=0) {
    c=(i_regs->wasconst>>s)&1;
    memtarget=c&&((signed int)(constmap[i][s]+offset))<(signed int)0x80800000;
    if(c&&using_tlb&&((signed int)(constmap[i][s]+offset))>=(signed int)0xC0000000) memtarget=1;
  }
  if(offset||s<0||c) addr=temp2;
  else addr=s;
  int dummy=(rt1[i]==0)||(tl!=get_reg(i_regs->regmap,rt1[i])); // ignore loads to r0 and unneeded reg

  switch(opcode[i]) {
    case 0x22: type=LOADWL_STUB; break;
    case 0x26: type=LOADWR_STUB; break;
    case 0x1A: type=LOADDL_STUB; break;
    case 0x1B: type=LOADDR_STUB; break;
  }

  if(opcode[i]==0x26&&th>=0) {
    /* the upper half stays, or is of the word's sign once all of it is there */
    inline_readstub(type,i,c?(constmap[i][s]+offset):0,addr,i_regs,rt1[i],ccadj[i],reglist);
    return;
  }

#ifndef INTERPRET_LOADLR
  int ldlr=(opcode[i]==0x1A||opcode[i]==0x1B); // LDL/LDR always do inline_readstub if non constant
  if(!using_tlb) {
    if(!c&&!ldlr) {
      emit_cmpimm(addr,0x800000);
      jaddr=(intptr_t)out;
      emit_jno(0);
    }
    #ifdef RAM_OFFSET
    if(((!c&&!ldlr)||memtarget)&&!dummy) {
      map=get_reg(i_regs->regmap,ROREG);
      if(map<0) emit_loadreg(ROREG,map=HOST_TEMPREG);
    }
    #endif
  }else{ // using tlb
    map=get_reg(i_regs->regmap,TLREG);
    cache=get_reg(i_regs->regmap,MMREG);
    assert(map>=0);
    reglist&=~(1<<map);
    if((!c&&!ldlr)||memtarget) {
      map=do_tlb_r(addr,temp2,map,cache,0,c,c?(constmap[i][s]+offset):0);
      do_tlb_r_branch(map,c,c?(constmap[i][s]+offset):0,&jaddr);
    }
  }
  if((!c||memtarget)&&!dummy) {
    if(opcode[i]==0x22||opcode[i]==0x26) { // LWL/LWR
      assert(tl>=0);
      if(!c) {
        emit_lea8(addr,temp);
        emit_andimm(addr,~3,temp2);
        emit_readword_indexed_tlb(0,temp2,map,temp2);
        emit_andimm(temp,24,temp);
        if (opcode[i]==0x26) emit_xorimm(temp,24,temp); // LWR
        if(temp!=ECX) emit_xchg64(ECX,temp);
        emit_movimm(-1,HOST_TEMPREG);
        if (opcode[i]==0x26) {
          emit_shrcl(HOST_TEMPREG);
          emit_shrcl(temp2==ECX?temp:temp2);
        }else{
          emit_shlcl(HOST_TEMPREG);
          emit_shlcl(temp2==ECX?temp:temp2);
        }
        emit_mov(HOST_TEMPREG,ECX);
        emit_not(ECX,ECX);
        if(temp!=ECX) emit_xchg64(temp,ECX);
        emit_and(temp,tl,tl);
        emit_or(temp2,tl,tl);
      }
      else
      {
        int shift=((constmap[i][s]+offset)&3)<<3;
        uint32_t mask=~UINT32_C(0);
        if (opcode[i]==0x26) { //LWR
          shift^=24;
          mask>>=shift;
        } else { //LWL
          mask<<=shift;
        }

        if((constmap[i][s]+offset)&3)
          emit_andimm(addr,~3,temp2);

        if(shift) {
          emit_readword_indexed_tlb(0,temp2,map,temp2);
          if (opcode[i]==0x26) emit_shrimm(temp2,shift,temp2);
          else emit_shlimm(temp2,shift,temp2);
          emit_andimm(tl,~mask,tl);
          emit_or(temp2,tl,tl);
        }
        else
          emit_readword_indexed_tlb(0,temp2,map,tl);
      }
    }
    if(opcode[i]==0x1A||opcode[i]==0x1B) { // LDL/LDR
      assert(tl>=0);
      assert(th>=0);
      assert(temp2h>=0);
      if(!c) {
        //TODO: implement recompiled code
        inline_readstub(type,i,0,addr,i_regs,rt1[i],ccadj[i],reglist);
      }
      else
      {
        int shift=((constmap[i][s]+offset)&7)<<3;
        uint64_t mask=~UINT64_C(0);
        if (opcode[i]==0x1B) { //LDR
          shift^=56;
          mask>>=shift;
        } else { //LDL
          mask<<=shift;
        }

        if((constmap[i][s]+offset)&7)
          emit_andimm(addr,~7,temp2);

        if(shift) {
          emit_readdword_indexed_tlb(0,temp2,map,temp2h,temp2);
          /* temp2h:temp2 is the aligned doubleword; shift it into place
           * and merge the bytes it covers. A shift of 32 or more moves
           * one word into the other half and leaves the far half alone. */
          if (opcode[i]==0x1B) { // LDR
            if(shift<32) {
              emit_shrdimm(temp2,temp2h,shift,temp2);
              emit_shrimm(temp2h,shift,temp2h);
              emit_andimm(th,~(mask>>32),th);
              emit_or(temp2h,th,th);
            }
            else if(shift>32)
              emit_shrimm(temp2h,shift-32,temp2h);
            emit_andimm(tl,~mask,tl);
            emit_or(shift<32?temp2:temp2h,tl,tl);
          } else { // LDL
            if(shift<32) {
              emit_shldimm(temp2h,temp2,shift,temp2h);
              emit_shlimm(temp2,shift,temp2);
              emit_andimm(tl,~mask,tl);
              emit_or(temp2,tl,tl);
            }
            else if(shift>32)
              emit_shlimm(temp2,shift-32,temp2);
            emit_andimm(th,~(mask>>32),th);
            emit_or(shift<32?temp2h:temp2,th,th);
          }
        }
        else
          emit_readdword_indexed_tlb(0,temp2,map,th,tl);
      }
    }
  }
  if(jaddr) {
    add_stub(type,jaddr,(intptr_t)out,i,addr,(intptr_t)i_regs,ccadj[i],reglist);
  } else if(c&&!memtarget) {
    inline_readstub(type,i,(constmap[i][s]+offset),addr,i_regs,rt1[i],ccadj[i],reglist);
  }
#else
  inline_readstub(type,i,c?(constmap[i][s]+offset):0,addr,i_regs,rt1[i],ccadj[i],reglist);
#endif
}
#define loadlr_assemble loadlr_assemble_x64

/* Check cop1 unusable */
static void cop1_check(int i,struct regstat *i_regs)
{
  if(!cop1_usable) {
    signed char cs=get_reg(i_regs->regmap,CSREG);
    assert(cs>=0);
    emit_testimm(cs,CP0_STATUS_CU1);
    intptr_t jaddr=(intptr_t)out;
    emit_jeq(0);
    add_stub(FP_STUB,jaddr,(intptr_t)out,i,cs,(intptr_t)i_regs,is_delayslot,0);
    cop1_usable=1;
  }
}

/* As the interpreters do (CP1_FS, CP1_FT and CP1_FD in mips_instructions.def), a
 * result is all 64 bits of its register, and only the first operand's register
 * loses the lowest bit of its number without Status' FR bit: that is what the
 * pointers of cp1_regs_double are for. The address of any other is
 * known here. */

/* The first operand, register @n: its address in @temp, which is returned, or -1
 * where that isn't needed */
static int emit_fpr_first(int n,int temp)
{
  if(!(n&1)) return -1;
  emit_readptr((intptr_t)&g_dev.r4300.new_dynarec_hot_state.cp1_regs_double[n],temp);
  return temp;
}

/* @op of SSE2's, or of others for a @prefix of 0, on register @reg and the FPU
 * register @n, at the address in @ptr if that isn't -1. An integer is of 64 bits
 * where @wide. @after is the size of what comes after the address. */
static void emit_op_fpr(u_char prefix,int wide,int op,int reg,int n,int ptr,int after)
{
  if(prefix) output_byte(prefix);
  if(wide) output_rex(1,0,0,0);
  if(op&0xff00) output_byte(op>>8);
  output_byte(op&0xff);
  if(ptr<0) {
    output_modrm(0,5,reg);
    output_w32((intptr_t)&g_dev.r4300.cp1.regs[n]-(intptr_t)out-4-after); // Note: rip-relative in 64-bit mode
  }
  else if(ptr!=EBP) output_modrm(0,ptr,reg);
  else {output_modrm(1,EBP,reg);output_byte(0);}
}
static void emit_sse(u_char prefix,int wide,u_char op,int reg,int rm)
{
  if(prefix) output_byte(prefix);
  if(wide||rm>=8) output_rex(wide,0,0,rm>>3);
  output_byte(0x0f);
  output_byte(op);
  output_modrm(3,rm&7,reg);
}
// add or sub HOST_TEMPREG
static void emit_add_temp(int sub,int wide,int rt)
{
  output_rex(wide,1,0,0);
  output_byte(sub?0x29:0x01);
  output_modrm(3,rt,HOST_TEMPREG&7);
}

#define SSE_SCALAR(d) ((d)?0xf2:0xf3)

static void fconv_assemble_x64(int i,struct regstat *i_regs)
{
  int fs=(source[i]>>11)&0x1f;
  int fd=(source[i]>>6)&0x1f;
  int fn=source[i]&0x3f;
  int fmt=opcode2[i];
  int prefix=SSE_SCALAR(fmt==0x11),ptr;
  signed char temp=get_reg(i_regs->regmap,-1);
  assert(temp>=0);
  cop1_check(i,i_regs);
  ptr=emit_fpr_first(fs,temp);

  if(fn==0x20||fn==0x21) { // cvt_s, cvt_d
    emit_sse(0,0,0x57,0,0); // xorps: the rest of the register is 0
    if(fmt>=0x14) emit_op_fpr(SSE_SCALAR(fn==0x21),fmt==0x15,0x0f2a,0,fs,ptr,0); // cvtsi2ss
    else emit_op_fpr(prefix,0,0x0f5a,0,fs,ptr,0); // cvtss2sd, cvtsd2ss
    emit_op_fpr(0x66,0,0x0fd6,0,fd,-1,0); // movq
  }
  else {
    int wide=fn==0x25||fn<0x0c;
    int mode=fn&3; // round, trunc, ceil, floor
    if(fn>=0x24) emit_op_fpr(prefix,wide,0x0f2d,temp,fs,ptr,0); // cvt_w, cvt_l: cvtss2si
    else if(mode==1) emit_op_fpr(prefix,wide,0x0f2c,temp,fs,ptr,0); // cvttss2si
    else if(mode==0) {
      static const uint32_t nearest=0x1f80;
      emit_op_fpr(prefix,0,0x0f10,0,fs,ptr,0); // movss
      emit_movimm64((intptr_t)&nearest,HOST_TEMPREG);
      output_rex(0,0,0,1); // ldmxcsr (%r15)
      output_byte(0x0f);
      output_byte(0xae);
      output_modrm(0,HOST_TEMPREG&7,2);
      emit_sse(prefix,wide,0x2d,temp,0); // cvtss2si
      output_byte(0x0f); // ldmxcsr
      output_byte(0xae);
      output_modrm(0,5,2);
      output_w32((intptr_t)&g_dev.r4300.cp1.mxcsr-(intptr_t)out-4);
    }
    else {
      // Cut off, and one more or less where that was the wrong way, which is
      // quicker to see than to load MXCSR twice. The integer has no more bits
      // than the operand, so xmm0 has it exactly.
      int less=mode==3;
      emit_op_fpr(prefix,0,0x0f10,1,fs,ptr,0); // movss
      emit_sse(prefix,wide,0x2c,temp,1); // cvttss2si
      emit_sse(0,0,0x57,0,0); // xorps
      emit_sse(prefix,wide,0x2a,0,temp); // cvtsi2ss
      emit_sse(prefix,0,0xc2,less,!less); // cmpltss
      output_byte(1);
      emit_sse(0x66,0,0x7e,less,HOST_TEMPREG); // movd: 0 or -1
      if(wide) { // movslq %r15d,%r15
        output_rex(1,1,0,1);
        output_byte(0x63);
        output_modrm(3,HOST_TEMPREG&7,HOST_TEMPREG&7);
      }
      emit_add_temp(!less,wide,temp);
    }
    emit_op_fpr(0,1,0x89,temp,fd,-1,0); // mov, all 64 bits
  }
}
#define fconv_assemble fconv_assemble_x64

static void fcomp_assemble(int i,struct regstat *i_regs)
{
  // 1 is for unordered, 2 for equal, 4 for less than, and 8 for one that is an
  // invalid operation with a NaN
  static const u_char predicate[4]={0,0,1,2}; // (none), eq, lt, le
  signed char fcr=get_reg(i_regs->regmap,FSREG);
  int fs=(source[i]>>11)&0x1f;
  int ft=(source[i]>>16)&0x1f;
  int cond=source[i]&0xf;
  int prefix=SSE_SCALAR(opcode2[i]==0x11),ptr;
  signed char temp=get_reg(i_regs->regmap,-1);
  assert(temp>=0);
  cop1_check(i,i_regs);
  if(cond) {
    ptr=emit_fpr_first(fs,temp);
    emit_op_fpr(prefix,0,0x0f10,0,fs,ptr,0); // movss
  }
  // Masks of what holds, without a branch: none for a NaN but the second
  if(cond&9) {
    emit_sse(0,0,0x28,1,0); // movaps
    emit_op_fpr(prefix,0,0x0fc2,1,ft,-1,1); // cmpunordss
    output_byte(3);
  }
  emit_andimm(fcr,~0x800000,fcr);
  if(cond&6) {
    emit_op_fpr(prefix,0,0x0fc2,0,ft,-1,1); // cmpss
    output_byte(predicate[(cond>>1)&3]);
    emit_sse(0x66,0,0x7e,0,temp); // movd
    emit_andimm(temp,0x800000,temp);
    emit_or(fcr,temp,fcr);
  }
  if(cond&9) {
    emit_sse(0x66,0,0x7e,1,temp); // movd
    emit_andimm(temp,(cond&1?0x800000:0)|(cond&8?0x10040:0),temp);
    emit_or(fcr,temp,fcr);
  }
}

static void float_assemble(int i,struct regstat *i_regs)
{
  static const u_char ops[5]={0x58,0x5c,0x59,0x5e,0x51}; // add, sub, mul, div, sqrt
  int fs=(source[i]>>11)&0x1f;
  int ft=(source[i]>>16)&0x1f;
  int fd=(source[i]>>6)&0x1f;
  int fn=source[i]&0x3f;
  int wide=opcode2[i]==0x11;
  int prefix=SSE_SCALAR(wide),ptr;
  signed char temp=get_reg(i_regs->regmap,-1);
  assert(temp>=0);
  cop1_check(i,i_regs);
  ptr=emit_fpr_first(fs,temp);

  if(fn>4) {
    // mov, which has all 64 bits in any format, abs and neg
    emit_op_fpr(0,wide||fn==6,0x8b,temp,fs,ptr,0);
    if(fn!=6) { // btr or btc of the sign
      output_rex(1,0,0,0);
      output_byte(0x0f);
      output_byte(0xba);
      output_modrm(3,temp,fn==5?6:7);
      output_byte(wide?63:31);
    }
    emit_op_fpr(0,1,0x89,temp,fd,-1,0);
    return;
  }
  emit_op_fpr(prefix,0,0x0f10,0,fs,ptr,0); // movss: the rest of the register is 0
  if(fn==4) emit_sse(prefix,0,0x51,0,0);
  else emit_op_fpr(prefix,0,0x0f00|ops[fn],0,ft,-1,0);
  emit_op_fpr(0x66,0,0x0fd6,0,fd,-1,0); // movq
}

static void multdiv_assemble_x64(int i,struct regstat *i_regs)
{
  //  case 0x18: MULT
  //  case 0x19: MULTU
  //  case 0x1A: DIV
  //  case 0x1B: DIVU
  //  case 0x1C: DMULT
  //  case 0x1D: DMULTU
  //  case 0x1E: DDIV
  //  case 0x1F: DDIVU
  if(rs1[i]&&rs2[i])
  {
    if((opcode2[i]&4)==0) // 32-bit
    {
#ifndef INTERPRET_MULT
      if((opcode2[i]==0x18) || (opcode2[i]==0x19))
      {
        signed char m1=get_reg(i_regs->regmap,rs1[i]);
        signed char m2=get_reg(i_regs->regmap,rs2[i]);
        assert(m1>=0);
        assert(m2>=0);
        emit_mov(m1,EAX);

        if(opcode2[i]==0x18) //MULT
          emit_imul(m2);
        else if(opcode2[i]==0x19) //MULTU
          emit_mul(m2);
      }
      else
#endif
#ifndef INTERPRET_DIV
      if((opcode2[i]==0x1A) || (opcode2[i]==0x1B))
      {
        signed char d1=get_reg(i_regs->regmap,rs1[i]);
        signed char d2=get_reg(i_regs->regmap,rs2[i]);
        intptr_t jzero,jdone;
        assert(d1>=0);
        assert(d2>=0);
        emit_mov(d1,EAX);

        if(opcode2[i]==0x1A) //DIV
        {
          intptr_t jminus,jdone2;
          emit_cdq();
          emit_test(d2,d2);
          jzero=(intptr_t)out;
          emit_jeq(0);
          /* x/-1 is a negation; idiv would fault on INT32_MIN/-1 */
          emit_cmpimm(d2,-1);
          jminus=(intptr_t)out;
          emit_jeq(0);
          emit_idiv(d2);
          jdone=(intptr_t)out;
          emit_jmp(0);
          set_jump_target(jminus,(intptr_t)out);
          emit_neg(EAX,EAX);
          emit_zeroreg(EDX);
          jdone2=(intptr_t)out;
          emit_jmp(0);
          /* x/0: LO = x<0 ? 1 : -1, HI = x */
          set_jump_target(jzero,(intptr_t)out);
          emit_mov(EAX,EDX);
          emit_sarimm(EAX,31,EAX);
          emit_shlimm(EAX,1,EAX);
          emit_not(EAX,EAX);
          set_jump_target(jdone2,(intptr_t)out);
        }
        else //DIVU
        {
          emit_zeroreg(EDX);
          emit_test(d2,d2);
          jzero=(intptr_t)out;
          emit_jeq(0);
          emit_div(d2);
          jdone=(intptr_t)out;
          emit_jmp(0);
          /* x/0: LO = -1, HI = x */
          set_jump_target(jzero,(intptr_t)out);
          emit_mov(EAX,EDX);
          emit_movimm(-1,EAX);
        }
        set_jump_target(jdone,(intptr_t)out);
      }
      else
#endif
      {
        u_int reglist=0;
        signed char r1=get_reg(i_regs->regmap,rs1[i]);
        signed char r2=get_reg(i_regs->regmap,rs2[i]);
        signed char hi=get_reg(i_regs->regmap,HIREG);
        signed char lo=get_reg(i_regs->regmap,LOREG);
        assert(r1>=0);
        assert(r2>=0);

        for(int hr=0;hr<HOST_REGS;hr++) {
          if(i_regs->regmap[hr]>=0) reglist|=1<<hr;
        }

        //Don't save lo and hi regs are they will be overwritten anyway
        if(hi>=0) reglist&=~(1<<hi);
        if(lo>=0) reglist&=~(1<<lo);

        emit_writeword(r1,(intptr_t)&g_dev.r4300.new_dynarec_hot_state.rs);
        emit_writeword(r2,(intptr_t)&g_dev.r4300.new_dynarec_hot_state.rt);

        save_regs(reglist);

        if(opcode2[i]==0x18)
          emit_call((intptr_t)cached_interp_MULT);
        else if(opcode2[i]==0x19)
          emit_call((intptr_t)cached_interp_MULTU);
        else if(opcode2[i]==0x1A)
          emit_call((intptr_t)cached_interp_DIV);
        else if(opcode2[i]==0x1B)
          emit_call((intptr_t)cached_interp_DIVU);

        restore_regs(reglist);

        if(hi>=0) emit_loadreg(HIREG,hi);
        if(lo>=0) emit_loadreg(LOREG,lo);
      }
    }
    else // 64-bit
    {
      u_int reglist=0;
      signed char r1h=get_reg(i_regs->regmap,rs1[i]|64);
      signed char r1l=get_reg(i_regs->regmap,rs1[i]);
      signed char r2h=get_reg(i_regs->regmap,rs2[i]|64);
      signed char r2l=get_reg(i_regs->regmap,rs2[i]);
      signed char hih=get_reg(i_regs->regmap,HIREG|64);
      signed char hil=get_reg(i_regs->regmap,HIREG);
      signed char loh=get_reg(i_regs->regmap,LOREG|64);
      signed char lol=get_reg(i_regs->regmap,LOREG);
      assert(r1h>=0);
      assert(r2h>=0);
      assert(r1l>=0);
      assert(r2l>=0);

      for(int hr=0;hr<HOST_REGS;hr++) {
        if(i_regs->regmap[hr]>=0) reglist|=1<<hr;
      }

      //Don't save lo and hi regs are they will be overwritten anyway
      if(hih>=0) reglist&=~(1<<hih);
      if(hil>=0) reglist&=~(1<<hil);
      if(loh>=0) reglist&=~(1<<loh);
      if(lol>=0) reglist&=~(1<<lol);

      emit_writeword(r1l,(intptr_t)&g_dev.r4300.new_dynarec_hot_state.rs);
      emit_writeword(r1h,((intptr_t)&g_dev.r4300.new_dynarec_hot_state.rs)+4);
      emit_writeword(r2l,(intptr_t)&g_dev.r4300.new_dynarec_hot_state.rt);
      emit_writeword(r2h,((intptr_t)&g_dev.r4300.new_dynarec_hot_state.rt)+4);

      save_regs(reglist);

      if(opcode2[i]==0x1C) // DMULT
        emit_call((intptr_t)cached_interp_DMULT);
      else if(opcode2[i]==0x1D) // DMULTU
        emit_call((intptr_t)cached_interp_DMULTU);
      else if(opcode2[i]==0x1E) // DDIV
        emit_call((intptr_t)cached_interp_DDIV);
      else if(opcode2[i]==0x1F) // DDIVU
        emit_call((intptr_t)cached_interp_DDIVU);

      restore_regs(reglist);
      if(hih>=0) emit_loadreg(HIREG|64,hih);
      if(hil>=0) emit_loadreg(HIREG,hil);
      if(loh>=0) emit_loadreg(LOREG|64,loh);
      if(lol>=0) emit_loadreg(LOREG,lol);
    }
  }
  else
  {
    // Multiply by zero is zero. (Divisions with r0 in them are the interpreter's.)
    signed char hr=get_reg(i_regs->regmap,HIREG);
    signed char lr=get_reg(i_regs->regmap,LOREG);
    if(hr>=0) emit_zeroreg(hr);
    if(lr>=0) emit_zeroreg(lr);
  }
}
#define multdiv_assemble multdiv_assemble_x64

static void do_preload_rhash(int r) {
  emit_movimm(0x1f0,r);
}

static void do_preload_rhtbl(int r) {
  // Don't need this for x64
}

static void do_rhash(int rs,int rh) {
  emit_and(rs,rh,rh);
}

static void do_miniht_load(int ht,int rh) {
  // Don't need this for x64.  The load and compare can be combined into
  // a single instruction (below)
}

static void do_miniht_jump(int rs,int rh,int ht) {
  emit_lea_rip((intptr_t)g_dev.r4300.new_dynarec_hot_state.mini_ht,HOST_TEMPREG);
  emit_cmpmem_dualindexed(HOST_TEMPREG,rh,rs);
  emit_jne(jump_vaddr_reg[rs]);
  emit_readdword_dualindexed(8,HOST_TEMPREG,rh,rh);
  emit_jmpreg(rh);
}

static void do_miniht_insert(int return_address,int rt,int temp) {
  emit_movimm(return_address,rt); // PC into link register
  emit_writeword(rt,(intptr_t)&g_dev.r4300.new_dynarec_hot_state.mini_ht[(return_address&0x1FF)>>4][0]);
  add_to_linker((intptr_t)out,return_address,1);
  emit_movimm64(0,temp);
  emit_writedword(temp,(intptr_t)&g_dev.r4300.new_dynarec_hot_state.mini_ht[(return_address&0x1FF)>>4][1]);
}

// We don't need this for x64
static void literal_pool(int n) {}
static void literal_pool_jumpover(int n) {}

// CPU-architecture-specific initialization
static void arch_init()
{

  g_dev.r4300.new_dynarec_hot_state.ram_offset=(intptr_t)g_dev.rdram.dram-(intptr_t)0x80000000LL;
}
