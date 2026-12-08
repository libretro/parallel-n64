/* Killer Instinct Gold: FPS Unlock, the ways in from the game.
 * kig_fps.c is the code and says what it does; build.sh makes
 * kig_fps_code.h of both. Nothing here waits in a loop. */

#include "kig_versions.h"

/* KIG_OF(x): x of the cartridge this is built for */
#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define KIG_OF(x)         KIG_CAT(KIG_, KV, x)

#define zero $0
#define v0   $2
#define a0   $4
#define a3   $7
#define t8   $24
#define t9   $25
#define sp   $29
#define ra   $31

    .set noreorder
    .set noat
    .section .text.entry, "ax"
    .globl kig_vblank
    .globl kig_tick
    .globl kig_camera
    .globl kig_send
    .globl kig_pause_box
    .globl kig_audio
    .globl kig_sound1
    .globl kig_sound2
    .globl kig_retrace

/* From 0x80010308, in place of the main loop's load of the pictures still
 * with the RDP (lw $v0, -0x5BEC($v0), $v0 being 0x80050000; $a0, $a3 and
 * the $v1 of the next instruction are the loop's): that count for a vertical blank the loop is to go
 * through, and back to the loop's wait for another otherwise. */
kig_vblank:
    addiu   sp, sp, -0x20
    sw      ra, 0x14(sp)
    sw      a0, 0x18(sp)
    jal     kig_vblank_c
    sw      a3, 0x1C(sp)
    lw      ra, 0x14(sp)
    lw      a0, 0x18(sp)
    lw      a3, 0x1C(sp)
    beqz    v0, 1f
    addiu   sp, sp, 0x20
    lui     $3, 0x8005          /* (the loop's, set in the call's delay slot) */
    lui     v0, %hi(KIG_OF(PENDING))
    jr      ra
    lw      v0, %lo(KIG_OF(PENDING))(v0)
1:  lui     t9, KIG_OF(WAIT) >> 16
    ori     t9, t9, KIG_OF(WAIT) & 0xFFFF
    jr      t9
    nop

/* From 0x800020D8, in place of the scheduler's call that hands the
 * vertical blank's message to a queue */
kig_retrace:
    j       kig_retrace_c
    nop

/* From 0x800105C0 and 0x80011630, in place of the calls of the tick */
kig_tick:
    j       kig_tick_c
    nop

/* From 0x80010854, in place of the call of the camera's step */
kig_camera:
    j       kig_camera_c
    nop

/* From 0x8002AFA8, in place of the audio thread's call of its work */
kig_audio:
    j       kig_audio_c
    nop

/* From 0x80010810 and 0x80010BF8, in place of the main loop's calls for
 * the sounds of the place */
kig_sound1:
    j       kig_sound1_c
    nop
kig_sound2:
    j       kig_sound2_c
    nop

/* From 0x800115A4, in place of the call that hands the picture's list to
 * the RSP (osSendMesg, its arguments set): that, or back into the main
 * loop (0x8001031C) for another go through it, as kig_send_c says. The
 * loop's registers there are what the load of its count left. */
kig_send:
    addiu   sp, sp, -0x28
    sw      ra, 0x14(sp)
    sw      a0, 0x18(sp)
    sw      $5, 0x1C(sp)
    jal     kig_send_c
    sw      $6, 0x20(sp)
    lw      ra, 0x14(sp)
    lw      a0, 0x18(sp)
    lw      $5, 0x1C(sp)
    lw      $6, 0x20(sp)
    bnez    v0, 1f
    addiu   sp, sp, 0x28
    lui     t9, 0x8000
    ori     t9, t9, 0x3910
    jr      t9
    nop
1:  lui     $3, 0x8005
    lui     a0, 0x8005
    lui     a3, 0x8005
    lui     t9, KIG_OF(REENTER) >> 16
    ori     t9, t9, KIG_OF(REENTER) & 0xFFFF
    jr      t9
    nop

/* From 0x80010E9C, in place of the branch past the pause's box where the
 * game is not paused (beql $t8, $zero, 0x80011260 with lw $v0, ($s6) for
 * both ways): by what kig_paused gives, the game's own flag standing for
 * more than a pause at a vertical blank between two ticks. */
kig_pause_box:
    addiu   sp, sp, -0x18
    sw      ra, 0x14(sp)
    jal     kig_paused
    nop
    lw      ra, 0x14(sp)
    addiu   sp, sp, 0x18
    move    t8, v0
    /* (the register the game's branch tested: or $reg, $v0, $zero) */
    .word   0x00400025 | (KIG_OF(BOX_REG) << 11)
    bnez    t8, 1f
    lw      v0, 0($22)
    lui     t9, KIG_OF(BOX_OUT) >> 16
    ori     t9, t9, KIG_OF(BOX_OUT) & 0xFFFF
    jr      t9
    nop
1:  lui     t9, KIG_OF(BOX_IN) >> 16
    ori     t9, t9, KIG_OF(BOX_IN) & 0xFFFF
    jr      t9
    nop

/* The sprites' part has its own code, apart from the rest (kig_fps.ld) */
    .section .text.sprites, "ax"
    .globl kig_rotate
    .globl kig_decode

/* From 0x80010A34 and 0x8001DE34, in place of the calls that give a
 * fighter the spare sprite buffer and decompress its sprite into it
 * (kig_sprites.c) */
kig_rotate:
    j       kig_rotate_c
    nop
kig_decode:
    j       kig_decode_c
    nop

/* After the sprites' code, so that it stays where it was: from the audio
 * thread's call of its work when the RSP is done with a buffer (Reduce
 * Audio Latency, kig_audio.c) */
    .section .text.audio, "ax"
    .globl kig_audio_done
kig_audio_done:
    j       kig_audio_done_c
    nop

/* Expansion Pak Enhancements (kig_xpak.c), in the Expansion Pak's memory:
 * from the decompression's first word, the sprite kept or made (the
 * second, in the jump's delay slot, is a nop); the decompression itself
 * with those two words done here; and copies and a comparison 8 bytes
 * at a time */
    .section .text.xpak, "ax"
    .globl kig_xpak_decode
    .globl kig_xpak_decompress
    .globl kig_xpak_copy
    .globl kig_xpak_copy_in
    .globl kig_xpak_same
    .globl kig_xpak_inflate
    .globl kig_xpak_inflate_game
kig_xpak_decode:
    j       kig_xpak_decode_c
    nop
kig_xpak_decompress:
    addiu   sp, sp, -0x30
    lui     t9, (KIG_OF(DECODE) + 8) >> 16
    ori     t9, t9, (KIG_OF(DECODE) + 8) & 0xFFFF
    jr      t9
    sw      $16, 0x28(sp)
/* ld, sd, ldl and ldr as the processor's, 64 bits each (the assembler
 * would make each two 32-bit ones for o32) */
    .set    push
    .set    gp=64
kig_xpak_copy:
    andi    $9, $6, 24
    beqz    $9, 2f
    subu    $6, $6, $9
1:  ld      $8, 0($5)
    addiu   $9, $9, -8
    addiu   $5, $5, 8
    sd      $8, 0($4)
    bnez    $9, 1b
    addiu   $4, $4, 8
2:  beqz    $6, 4f
    nop
3:  ld      $8, 0($5)
    ld      $9, 8($5)
    ld      $10, 16($5)
    ld      $11, 24($5)
    addiu   $6, $6, -32
    addiu   $5, $5, 32
    sd      $8, 0($4)
    sd      $9, 8($4)
    sd      $10, 16($4)
    sd      $11, 24($4)
    bnez    $6, 3b
    addiu   $4, $4, 32
4:  jr      $31
    nop
kig_xpak_copy_in:
    andi    $9, $6, 8
    beqz    $9, 2f
    subu    $6, $6, $9
    ldl     $8, 0($5)
    ldr     $8, 7($5)
    addiu   $5, $5, 8
    sd      $8, 0($4)
    addiu   $4, $4, 8
2:  beqz    $6, 4f
    nop
3:  ldl     $8, 0($5)
    ldr     $8, 7($5)
    ldl     $9, 8($5)
    ldr     $9, 15($5)
    addiu   $6, $6, -16
    addiu   $5, $5, 16
    sd      $8, 0($4)
    sd      $9, 8($4)
    bnez    $6, 3b
    addiu   $4, $4, 16
4:  jr      $31
    nop
kig_xpak_same:
    beqz    $6, 2f
    addiu   $2, $0, 1
1:  ld      $8, 0($4)
    ldl     $9, 0($5)
    ldr     $9, 7($5)
    addiu   $6, $6, -8
    addiu   $4, $4, 8
    bne     $8, $9, 3f
    addiu   $5, $5, 8
    bnez    $6, 1b
    nop
2:  jr      $31
    nop
3:  jr      $31
    move    $2, $0
    .set    pop
/* from the inflater's first word (the second, in the jump's delay slot,
 * a nop), the inflate kept or made; and the inflater itself with those
 * two words done here */
kig_xpak_inflate:
    j       kig_xpak_inflate_c
    nop
kig_xpak_inflate_game:
    lui     v0, 0x8001
    addiu   v0, v0, KIG_OF(INFLATE_VARS) - 0x80010000
    lui     t9, (KIG_OF(INFLATE) + 8) >> 16
    ori     t9, t9, (KIG_OF(INFLATE) + 8) & 0xFFFF
    jr      t9
    nop
