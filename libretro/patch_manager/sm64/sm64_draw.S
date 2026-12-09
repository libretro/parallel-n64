/* Super Mario 64 (USA, Japan): rendering_graph_node.c's routines that
 * drawing a frame runs for every node of the scene, with fewer
 * instructions (Code Optimizations): geo_process_node_and_siblings,
 * geo_process_object, obj_is_in_view, geo_process_animated_part,
 * geo_append_display_list, geo_process_master_list_sub, and
 * alloc_display_list from game.c. These cartridges were built without
 * optimisation: every local lives on the stack and every global is loaded
 * again where it is used.
 *
 * Built once for each (SV names it, sm64_versions.h has the addresses).
 * Each routine's second word becomes a jump here; the first, lowering $sp,
 * is the game's still, and so is the third, run in the jump's delay slot
 * (a store of $a0 into the caller's frame, an and whose result is not
 * used, or alloc_display_list's size + 7, which its version goes on
 * from), as in sm64_math.S.
 *
 * What each does is what the game's does: the same calls with the same
 * arguments in the same order, the same writes, the same floating-point
 * operations on the same operands in the same order. The globals are read
 * again after each call, as the game reads them.
 *
 * geo_process_object, for an object neither thrown nor a billboard, does
 * mtxf_rotate_zxy_and_translate, mtxf_mul and mtxf_scale_vec3f itself in
 * one pass: the rotation in registers instead of a matrix on the stack,
 * the product scaled before it is stored instead of stored, read back and
 * stored again, the same operations as the three routines.
 * geo_process_animated_part likewise does mtxf_rotate_xyz_and_translate
 * and mtxf_mul itself. geo_process_master_list_sub keeps
 * gDisplayListHead in a register and stores it once at the end, as it
 * calls nothing.
 *
 * At 0x80376C00 (sm64_draw.ld), below sm64_math.S, in memory these
 * cartridges leave empty. */
#include "sm64_versions.h"

#define SM64_DRAW_CAT(a, b, c)  a##b##_##c
#define SM64_DRAW_XCAT(a, b, c) SM64_DRAW_CAT(a, b, c)
#define V(n)                    SM64_DRAW_XCAT(SM64_, SV, n)

#define GMSI         V(MAT_STACK_INDEX)
#define GMS          V(MAT_STACK)
#define GMSF         V(MAT_STACK_FIXED)
#define ANIM_TYPE    V(ANIM_TYPE)
#define ROOT         V(GRAPH_ROOT)
#define FRUSTUM      V(GRAPH_FRUSTUM)
#define CAMERA       V(GRAPH_CAMERA)
#define CUR_OBJECT   V(GRAPH_OBJECT)
#define FAR_PLANE    V(VIEW_FAR)
#define ALLOC_DL     V(ALLOC_DL)
#define SET_ANIM     V(SET_ANIM)
#define IN_VIEW      V(IN_VIEW)
#define SIBLINGS     V(SIBLINGS)
#define CHILDREN     V(CHILDREN)

#define DL_HEAD      V(DL_HEAD)
#define POOL_END     V(POOL_END)
#define MASTER_LIST  V(MASTER_LIST)
#define DL_HEAP      V(DL_HEAP)
#define ANIM_FRAME   V(ANIM_FRAME)
#define ANIM_MULT    V(ANIM_MULT)
#define ANIM_ATTR    V(ANIM_ATTR)
#define ANIM_DATA    V(ANIM_DATA)
#define APPEND       V(APPEND)

#define MTXF_MUL     0x80379F60
#define BILLBOARD    0x80379798
#define SINE_HI      0x8038            /* gSineTable 0x80386000, cosines 0x1000 on */

/* Row r of mtxf_mul(dest, R, b) for R's row e0, e1, e2 ($t8 b, $t9 dest),
 * then mtxf_scale_vec3f's scale[r] * each, the fourth column 0 */
    .macro SM64_DRAW_ROW r, e0, e1, e2
    lwc1    $f28, 0($t8)
    mul.s   $f20, \e0, $f28
    lwc1    $f28, 4($t8)
    mul.s   $f22, \e0, $f28
    lwc1    $f28, 8($t8)
    mul.s   $f24, \e0, $f28
    lwc1    $f28, 16($t8)
    mul.s   $f26, \e1, $f28
    add.s   $f20, $f20, $f26
    lwc1    $f28, 20($t8)
    mul.s   $f26, \e1, $f28
    add.s   $f22, $f22, $f26
    lwc1    $f28, 24($t8)
    mul.s   $f26, \e1, $f28
    add.s   $f24, $f24, $f26
    lwc1    $f28, 32($t8)
    mul.s   $f26, $f28, \e2
    add.s   $f20, $f26, $f20
    lwc1    $f28, 36($t8)
    mul.s   $f26, $f28, \e2
    add.s   $f22, $f26, $f22
    lwc1    $f28, 40($t8)
    mul.s   $f26, $f28, \e2
    add.s   $f24, $f26, $f24
    lwc1    $f18, 44+4*\r($s0)     /* scale[r] */
    mtc1    $zero, $f26
    mul.s   $f20, $f18, $f20
    mul.s   $f22, $f18, $f22
    mul.s   $f24, $f18, $f24
    mul.s   $f26, $f18, $f26        /* scale[r] * 0 */
    swc1    $f20, 16*\r+0($t9)
    swc1    $f22, 16*\r+4($t9)
    swc1    $f24, 16*\r+8($t9)
    swc1    $f26, 16*\r+12($t9)
    .endm

/* Row r of mtxf_mul(dest, R, b) for R's row e0, e1, e2 ($t8 b, $t9 dest),
 * the fourth column 0 */
    .macro SM64_DRAW_ROW_PLAIN r, e0, e1, e2
    lwc1    $f28, 0($t8)
    mul.s   $f20, \e0, $f28
    lwc1    $f28, 4($t8)
    mul.s   $f22, \e0, $f28
    lwc1    $f28, 8($t8)
    mul.s   $f24, \e0, $f28
    lwc1    $f28, 16($t8)
    mul.s   $f26, \e1, $f28
    add.s   $f20, $f20, $f26
    lwc1    $f28, 20($t8)
    mul.s   $f26, \e1, $f28
    add.s   $f22, $f22, $f26
    lwc1    $f28, 24($t8)
    mul.s   $f26, \e1, $f28
    add.s   $f24, $f24, $f26
    lwc1    $f28, 32($t8)
    mul.s   $f26, $f28, \e2
    add.s   $f20, $f26, $f20
    lwc1    $f28, 36($t8)
    mul.s   $f26, $f28, \e2
    add.s   $f22, $f26, $f22
    lwc1    $f28, 40($t8)
    mul.s   $f26, $f28, \e2
    add.s   $f24, $f26, $f24
    swc1    $f20, 16*\r+0($t9)
    swc1    $f22, 16*\r+4($t9)
    swc1    $f24, 16*\r+8($t9)
    sw      $zero, 16*\r+12($t9)
    .endm

/* geo_process_animated_part's translation[x] += gCurAnimData[retrieve_
 * animation_index(gCurrAnimFrame, &gCurrAnimAttribute)] * multiplier,
 * translation at 44($sp), and its rotation[x] = that value, at 56($sp) */
    .macro SM64_DRAW_ANIM_TRANSLATE x
    lui     $a0, %hi(ANIM_FRAME)
    lui     $a1, %hi(ANIM_ATTR)
    addiu   $a1, $a1, %lo(ANIM_ATTR)
    jal     SM64_ANIM_INDEX
    lh      $a0, %lo(ANIM_FRAME)($a0)
    lui     $t1, %hi(ANIM_DATA)
    lw      $t1, %lo(ANIM_DATA)($t1)
    sll     $t2, $v0, 1
    addu    $t3, $t1, $t2
    lh      $t4, 0($t3)
    lui     $at, %hi(ANIM_MULT)
    lwc1    $f18, %lo(ANIM_MULT)($at)
    mtc1    $t4, $f10
    lwc1    $f6, 44+4*\x($sp)
    cvt.s.w $f16, $f10
    mul.s   $f4, $f16, $f18
    add.s   $f8, $f6, $f4
    swc1    $f8, 44+4*\x($sp)
    .endm
    .macro SM64_DRAW_ANIM_ROTATE x
    lui     $a0, %hi(ANIM_FRAME)
    lui     $a1, %hi(ANIM_ATTR)
    addiu   $a1, $a1, %lo(ANIM_ATTR)
    jal     SM64_ANIM_INDEX
    lh      $a0, %lo(ANIM_FRAME)($a0)
    lui     $t1, %hi(ANIM_DATA)
    lw      $t1, %lo(ANIM_DATA)($t1)
    sll     $t2, $v0, 1
    addu    $t3, $t1, $t2
    lh      $t4, 0($t3)
    sh      $t4, 56+2*\x($sp)
    .endm
    .macro SM64_DRAW_ANIM_SKIP n
    lui     $at, %hi(ANIM_ATTR)
    lw      $t3, %lo(ANIM_ATTR)($at)
    addiu   $t3, $t3, \n
    sw      $t3, %lo(ANIM_ATTR)($at)
    .endm

    .set noreorder
    .set noat
    .section .text.draw, "ax"
    .globl sm64_draw
    .globl sm64_draw_siblings
    .globl sm64_draw_object
    .globl sm64_draw_in_view
    .globl sm64_draw_animated
    .globl sm64_draw_append
    .globl sm64_draw_master_sub
    .globl sm64_draw_alloc
    .globl sm64_draw_end
sm64_draw:

/* geo_process_node_and_siblings(firstNode), from a $sp lowered by 48:
 * each node of the list (only the first when the parent is a switch case,
 * type 0x10C) by its type when it is active and does not draw its
 * children first; an object that is not active has its throwMatrix
 * cleared. $s0 the node, $s1 the first, $s2 whether to go on. */
sm64_draw_siblings:
    sw      $ra, 28($sp)
    sw      $s0, 24($sp)
    sw      $s1, 32($sp)
    sw      $s2, 36($sp)
    lw      $t0, 12($a0)            /* parent */
    move    $s0, $a0
    move    $s1, $a0
    beqz    $t0, 1f
    li      $s2, 1
    lh      $t1, 0($t0)
    xori    $t1, $t1, 0x10C
    sltu    $s2, $zero, $t1
1:
    lh      $t2, 2($s0)             /* flags */
2:
    andi    $t3, $t2, 1             /* GRAPH_RENDER_ACTIVE */
    beqz    $t3, 5f
    andi    $t3, $t2, 2             /* GRAPH_RENDER_CHILDREN_FIRST */
    bnez    $t3, 4f
    lh      $t4, 0($s0)             /* type */
    slti    $at, $t4, 42
    beqz    $at, 3f
    addiu   $t5, $t4, -2
    sltiu   $at, $t5, 40
    beqz    $at, 4f
    sll     $t5, $t5, 2
    lui     $t6, %hi(sm64_draw_types_2)
    addu    $t6, $t6, $t5
    lw      $t9, %lo(sm64_draw_types_2)($t6)
    jalr    $t9
    move    $a0, $s0
    b       6f
    nop
3:
    addiu   $t5, $t4, -259
    sltiu   $at, $t5, 44
    beqz    $at, 4f
    sll     $t5, $t5, 2
    lui     $t6, %hi(sm64_draw_types_259)
    addu    $t6, $t6, $t5
    lw      $t9, %lo(sm64_draw_types_259)($t6)
    jalr    $t9
    move    $a0, $s0
    b       6f
    nop
4:
    jal     CHILDREN                /* geo_try_process_children */
    move    $a0, $s0
    b       6f
    nop
5:
    lh      $t4, 0($s0)
    li      $at, 24                 /* GRAPH_NODE_TYPE_OBJECT */
    bnel    $t4, $at, 6f
    nop
    sw      $zero, 80($s0)          /* throwMatrix */
6:
    beqz    $s2, 7f
    nop
    lw      $s0, 8($s0)             /* next */
    bnel    $s0, $s1, 2b
    lh      $t2, 2($s0)
7:
    lw      $ra, 28($sp)
    lw      $s0, 24($sp)
    lw      $s1, 32($sp)
    lw      $s2, 36($sp)
    jr      $ra
    addiu   $sp, $sp, 48

/* geo_process_object(node), from a $sp lowered by 112. $s0 the node;
 * hasAnimation at 44($sp) and the display list's matrix at 40($sp), as
 * the game keeps them; $f20 to $f28 saved at 48 to 80, where the game
 * keeps the matrix this does not need. */
sm64_draw_object:
    sw      $ra, 28($sp)
    sw      $s0, 24($sp)
    move    $s0, $a0
    lh      $t7, 2($a0)             /* flags */
    lui     $t2, %hi(ROOT)
    lw      $t2, %lo(ROOT)($t2)
    andi    $t8, $t7, 0x20          /* GRAPH_RENDER_HAS_ANIMATION */
    sltu    $t9, $zero, $t8
    sw      $t9, 44($sp)
    lbu     $t3, 20($t2)            /* the root's areaIndex */
    lb      $t1, 24($a0)            /* the object's */
    bne     $t1, $t3, sm64_draw_object_ret
    lw      $t5, 80($a0)            /* throwMatrix */
    lui     $t6, %hi(GMSI)
    lh      $t6, %lo(GMSI)($t6)
    lui     $t8, %hi(GMS)
    addiu   $t8, $t8, %lo(GMS)
    sll     $t6, $t6, 6
    addu    $a2, $t6, $t8           /* gMatStack[i] */
    beqz    $t5, 1f
    addiu   $a0, $a2, 64            /* gMatStack[i + 1] */
    jal     MTXF_MUL
    move    $a1, $t5
    b       2f
    nop
1:
    andi    $t3, $t7, 4             /* GRAPH_RENDER_BILLBOARD */
    beqz    $t3, sm64_draw_object_own
    lui     $t0, %hi(CAMERA)
    lw      $t0, %lo(CAMERA)($t0)
    move    $a1, $a2
    addiu   $a2, $s0, 32            /* pos */
    jal     BILLBOARD
    lh      $a3, 56($t0)            /* roll */
2:
    /* mtxf_scale_vec3f(gMatStack[i + 1], gMatStack[i + 1], scale): rows
     * 0 to 2 by scale[r], scale[r] * m; row 3 as it is */
    lui     $t6, %hi(GMSI)
    lh      $t6, %lo(GMSI)($t6)
    lui     $t8, %hi(GMS + 64)
    addiu   $t8, $t8, %lo(GMS + 64)
    sll     $t6, $t6, 6
    addu    $t9, $t6, $t8
    lwc1    $f0, 44($s0)
    lwc1    $f2, 48($s0)
    lwc1    $f4, 52($s0)
    .irp i, 0, 4, 8, 12
    lwc1    $f6, \i+0($t9)
    lwc1    $f8, \i+16($t9)
    lwc1    $f10, \i+32($t9)
    mul.s   $f6, $f0, $f6
    mul.s   $f8, $f2, $f8
    mul.s   $f10, $f4, $f10
    swc1    $f6, \i+0($t9)
    swc1    $f8, \i+16($t9)
    swc1    $f10, \i+32($t9)
    .endr
    lw      $t2, 48($t9)            /* cameraToObject: row 3 */
    lw      $t3, 52($t9)
    lw      $t4, 56($t9)
    sw      $t2, 84($s0)
    sw      $t3, 88($s0)
    b       sm64_draw_object_pushed
    sw      $t4, 92($s0)

sm64_draw_object_own:
    /* mtxf_rotate_zxy_and_translate(mtxf, pos, angle), mtxf_mul(gMatStack
     * [i + 1], mtxf, gMatStack[i]) and mtxf_scale_vec3f in one: $t8 the
     * product's right side, $t9 where it goes */
    sdc1    $f20, 48($sp)
    sdc1    $f22, 56($sp)
    sdc1    $f24, 64($sp)
    sdc1    $f26, 72($sp)
    sdc1    $f28, 80($sp)
    move    $t8, $a2
    move    $t9, $a0
    lhu     $t0, 26($s0)            /* angle */
    lhu     $t1, 28($s0)
    lhu     $t2, 30($s0)
    lui     $t7, SINE_HI
    andi    $t0, $t0, 0xFFF0
    andi    $t1, $t1, 0xFFF0
    andi    $t2, $t2, 0xFFF0
    srl     $t0, $t0, 2
    srl     $t1, $t1, 2
    srl     $t2, $t2, 2
    addu    $t0, $t0, $t7
    addu    $t1, $t1, $t7
    addu    $t2, $t2, $t7
    lwc1    $f18, 0x6000($t0)       /* sx */
    lwc1    $f20, 0x7000($t0)       /* cx */
    lwc1    $f22, 0x6000($t1)       /* sy */
    lwc1    $f24, 0x7000($t1)       /* cy */
    lwc1    $f26, 0x6000($t2)       /* sz */
    lwc1    $f28, 0x7000($t2)       /* cz */
    /* the rotation, as mtxf_rotate_zxy_and_translate makes it */
    mul.s   $f12, $f18, $f22        /* sx*sy */
    mul.s   $f14, $f18, $f24        /* sx*cy */
    mul.s   $f0, $f24, $f28
    mul.s   $f16, $f12, $f26
    add.s   $f0, $f0, $f16          /* [0][0] cy*cz + sx*sy*sz */
    neg.s   $f6, $f24
    mul.s   $f6, $f6, $f26
    mul.s   $f16, $f12, $f28
    add.s   $f6, $f6, $f16          /* [1][0] -cy*sz + sx*sy*cz */
    neg.s   $f4, $f22
    mul.s   $f4, $f4, $f28
    mul.s   $f16, $f14, $f26
    add.s   $f4, $f4, $f16          /* [0][2] -sy*cz + sx*cy*sz */
    mul.s   $f10, $f22, $f26
    mul.s   $f16, $f14, $f28
    add.s   $f10, $f10, $f16        /* [1][2] sy*sz + sx*cy*cz */
    mul.s   $f2, $f20, $f26         /* [0][1] cx*sz */
    mul.s   $f8, $f20, $f28         /* [1][1] cx*cz */
    mul.s   $f12, $f20, $f22        /* [2][0] cx*sy */
    neg.s   $f14, $f18              /* [2][1] -sx */
    mul.s   $f16, $f20, $f24        /* [2][2] cx*cy */
    /* rows 0 to 2 by gMatStack[i] (e*b, e*b, b*e), then by scale[r] */
    SM64_DRAW_ROW 0, $f0, $f2, $f4
    SM64_DRAW_ROW 1, $f6, $f8, $f10
    SM64_DRAW_ROW 2, $f12, $f14, $f16
    /* row 3: pos by gMatStack[i] (e*b, e*b, + e*b), then b[3] + that */
    lwc1    $f0, 32($s0)
    lwc1    $f2, 36($s0)
    lwc1    $f4, 40($s0)
    lwc1    $f28, 0($t8)
    mul.s   $f20, $f0, $f28
    lwc1    $f28, 4($t8)
    mul.s   $f22, $f0, $f28
    lwc1    $f28, 8($t8)
    mul.s   $f24, $f0, $f28
    lwc1    $f28, 16($t8)
    mul.s   $f26, $f2, $f28
    add.s   $f20, $f20, $f26
    lwc1    $f28, 20($t8)
    mul.s   $f26, $f2, $f28
    add.s   $f22, $f22, $f26
    lwc1    $f28, 24($t8)
    mul.s   $f26, $f2, $f28
    add.s   $f24, $f24, $f26
    lwc1    $f28, 32($t8)
    mul.s   $f26, $f4, $f28
    add.s   $f20, $f20, $f26
    lwc1    $f28, 36($t8)
    mul.s   $f26, $f4, $f28
    add.s   $f22, $f22, $f26
    lwc1    $f28, 40($t8)
    mul.s   $f26, $f4, $f28
    add.s   $f24, $f24, $f26
    lwc1    $f28, 48($t8)
    add.s   $f20, $f28, $f20
    lwc1    $f28, 52($t8)
    add.s   $f22, $f28, $f22
    lwc1    $f28, 56($t8)
    add.s   $f24, $f28, $f24
    lui     $at, 0x3F80             /* 1.0 */
    swc1    $f20, 48($t9)
    swc1    $f22, 52($t9)
    swc1    $f24, 56($t9)
    sw      $at, 60($t9)
    swc1    $f20, 84($s0)           /* cameraToObject */
    swc1    $f22, 88($s0)
    swc1    $f24, 92($s0)
    ldc1    $f20, 48($sp)
    ldc1    $f22, 56($sp)
    ldc1    $f24, 64($sp)
    ldc1    $f26, 72($sp)
    ldc1    $f28, 80($sp)

sm64_draw_object_pushed:
    /* throwMatrix = &gMatStack[++gMatStackIndex] */
    lui     $t6, %hi(GMSI)
    lh      $t0, %lo(GMSI)($t6)
    lui     $t8, %hi(GMS)
    addiu   $t8, $t8, %lo(GMS)
    addiu   $t0, $t0, 1
    sll     $t0, $t0, 16
    sra     $t0, $t0, 16
    sh      $t0, %lo(GMSI)($t6)
    sll     $t1, $t0, 6
    addu    $t1, $t1, $t8
    lw      $t5, 60($s0)            /* unk38.curAnim */
    beqz    $t5, 1f
    sw      $t1, 80($s0)
    addiu   $a0, $s0, 56
    jal     SET_ANIM                /* geo_set_animation_globals */
    lw      $a1, 44($sp)
1:
    lui     $t6, %hi(GMSI)
    lh      $t6, %lo(GMSI)($t6)
    lui     $t8, %hi(GMS)
    addiu   $t8, $t8, %lo(GMS)
    sll     $t6, $t6, 6
    addu    $a1, $t6, $t8
    jal     IN_VIEW                 /* obj_is_in_view */
    move    $a0, $s0
    beqz    $v0, sm64_draw_object_out
    nop
    jal     ALLOC_DL                /* alloc_display_list */
    li      $a0, 64
    sw      $v0, 40($sp)
    lui     $t7, %hi(GMSI)
    lh      $t7, %lo(GMSI)($t7)
    lui     $t1, %hi(GMS)
    addiu   $t1, $t1, %lo(GMS)
    sll     $t9, $t7, 6
    addu    $a1, $t9, $t1
    jal     0x8037A434              /* mtxf_to_mtx */
    move    $a0, $v0
    lui     $t3, %hi(GMSI)
    lh      $t3, %lo(GMSI)($t3)
    lw      $t2, 40($sp)
    sll     $t4, $t3, 2
    lui     $at, %hi(GMSF)
    addu    $at, $at, $t4
    sw      $t2, %lo(GMSF)($at)
    lw      $t6, 20($s0)            /* sharedChild */
    beqz    $t6, 2f
    lui     $at, %hi(CUR_OBJECT)
    sw      $s0, %lo(CUR_OBJECT)($at)
    sw      $s0, 12($t6)            /* its parent */
    jal     SIBLINGS
    move    $a0, $t6
    lw      $t3, 20($s0)
    lui     $at, %hi(CUR_OBJECT)
    sw      $zero, 12($t3)
    sw      $zero, %lo(CUR_OBJECT)($at)
2:
    lw      $t4, 16($s0)            /* children */
    beqz    $t4, sm64_draw_object_out
    nop
    jal     SIBLINGS
    move    $a0, $t4
sm64_draw_object_out:
    lui     $at, %hi(GMSI)
    lh      $t6, %lo(GMSI)($at)
    addiu   $t0, $t6, -1
    sh      $t0, %lo(GMSI)($at)
    lui     $at, %hi(ANIM_TYPE)
    sb      $zero, %lo(ANIM_TYPE)($at)
    sw      $zero, 80($s0)
sm64_draw_object_ret:
    lw      $ra, 28($sp)
    lw      $s0, 24($sp)
    jr      $ra
    addiu   $sp, $sp, 112

/* obj_is_in_view(node, matrix), from a $sp lowered by 16: the game's
 * halfFov, hScreenEdge and four comparisons, in its order */
sm64_draw_in_view:
    lh      $t6, 2($a0)
    andi    $t7, $t6, 0x10          /* GRAPH_RENDER_INVISIBLE */
    bnez    $t7, 9f
    lw      $t8, 20($a0)            /* sharedChild */
    lui     $t9, %hi(FRUSTUM)
    lw      $t9, %lo(FRUSTUM)($t9)
    lui     $t0, %hi(sm64_draw_in_view_k)
    addiu   $t0, $t0, %lo(sm64_draw_in_view_k)
    lwc1    $f4, 28($t9)            /* fov */
    lwc1    $f6, 0($t0)             /* 2 */
    lwc1    $f10, 4($t0)            /* 1 */
    div.s   $f8, $f4, $f6
    lwc1    $f18, 8($t0)            /* 32768 */
    lwc1    $f6, 12($t0)            /* 180 */
    add.s   $f16, $f8, $f10
    lwc1    $f10, 16($t0)           /* 0.5 */
    mul.s   $f4, $f16, $f18
    div.s   $f8, $f4, $f6
    add.s   $f16, $f8, $f10
    trunc.w.s $f18, $f16
    mfc1    $t1, $f18               /* halfFov */
    lwc1    $f4, 56($a1)            /* matrix[3][2] */
    andi    $t2, $t1, 0xFFF0
    srl     $t4, $t2, 2
    lui     $at, SINE_HI
    addu    $at, $at, $t4
    lwc1    $f8, 0x6000($at)
    lwc1    $f16, 0x7000($at)
    neg.s   $f6, $f4
    mul.s   $f10, $f6, $f8
    div.s   $f18, $f10, $f16        /* hScreenEdge */
    beqz    $t8, 1f
    li      $t5, 300
    lh      $t6, 0($t8)
    li      $at, 47                 /* GRAPH_NODE_TYPE_CULLING_RADIUS */
    bnel    $t6, $at, 1f
    nop
    lh      $t5, 20($t8)
1:
    mtc1    $t5, $f2
    lwc1    $f16, 20($t0)           /* -100 */
    cvt.s.w $f2, $f2                /* cullingRadius */
    lui     $at, %hi(FAR_PLANE)
    add.s   $f6, $f16, $f2
    lwc1    $f10, %lo(FAR_PLANE)($at)   /* -20000 */
    c.lt.s  $f6, $f4
    sub.s   $f10, $f10, $f2
    bc1t    9f
    lwc1    $f6, 48($a1)            /* matrix[3][0] */
    c.lt.s  $f4, $f10
    add.s   $f8, $f18, $f2
    bc1t    9f
    neg.s   $f16, $f18
    c.lt.s  $f8, $f6
    sub.s   $f8, $f16, $f2
    bc1t    9f
    nop
    c.lt.s  $f6, $f8
    nop
    bc1t    9f
    nop
    li      $v0, 1
    jr      $ra
    addiu   $sp, $sp, 16
9:
    move    $v0, $zero
    jr      $ra
    addiu   $sp, $sp, 16

/* geo_process_animated_part(node), from a $sp lowered by 128: the
 * display list's matrix at 40($sp), the translation at 44, the rotation
 * at 56, as the game keeps them; $s0 the node; $f20 to $f28 saved at 64
 * to 96, where the game keeps the matrix this does not need */
sm64_draw_animated:
    sw      $ra, 28($sp)
    sw      $s0, 24($sp)
    move    $s0, $a0
    jal     ALLOC_DL                /* alloc_display_list */
    li      $a0, 64
    sw      $v0, 40($sp)
    lui     $t0, %hi(SM64_VEC3S_ZERO)   /* vec3s_copy(rotation, gVec3sZero) */
    lh      $t1, %lo(SM64_VEC3S_ZERO)($t0)
    lh      $t2, %lo(SM64_VEC3S_ZERO + 2)($t0)
    lh      $t3, %lo(SM64_VEC3S_ZERO + 4)($t0)
    sh      $t1, 56($sp)
    sh      $t2, 58($sp)
    sh      $t3, 60($sp)
    lh      $t7, 24($s0)            /* vec3f_set(translation, node->translation) */
    lh      $t8, 26($s0)
    lh      $t9, 28($s0)
    mtc1    $t7, $f4
    mtc1    $t8, $f6
    mtc1    $t9, $f8
    cvt.s.w $f4, $f4
    cvt.s.w $f6, $f6
    cvt.s.w $f8, $f8
    swc1    $f4, 44($sp)
    swc1    $f6, 48($sp)
    swc1    $f8, 52($sp)
    lui     $t0, %hi(ANIM_TYPE)
    lbu     $t0, %lo(ANIM_TYPE)($t0)
    li      $at, 1                  /* ANIM_TYPE_TRANSLATION */
    bne     $t0, $at, 1f
    li      $at, 3
    SM64_DRAW_ANIM_TRANSLATE 0
    SM64_DRAW_ANIM_TRANSLATE 1
    SM64_DRAW_ANIM_TRANSLATE 2
    b       4f
    nop
1:
    bne     $t0, $at, 2f            /* ANIM_TYPE_LATERAL_TRANSLATION */
    li      $at, 2
    SM64_DRAW_ANIM_TRANSLATE 0
    SM64_DRAW_ANIM_SKIP 4
    SM64_DRAW_ANIM_TRANSLATE 2
    b       4f
    nop
2:
    bne     $t0, $at, 3f            /* ANIM_TYPE_VERTICAL_TRANSLATION */
    li      $at, 4
    SM64_DRAW_ANIM_SKIP 4
    SM64_DRAW_ANIM_TRANSLATE 1
    SM64_DRAW_ANIM_SKIP 4
    b       4f
    nop
3:
    bne     $t0, $at, 5f            /* ANIM_TYPE_NO_TRANSLATION */
    nop
    SM64_DRAW_ANIM_SKIP 12
4:
    li      $t7, 5                  /* ANIM_TYPE_ROTATION */
    lui     $at, %hi(ANIM_TYPE)
    sb      $t7, %lo(ANIM_TYPE)($at)
5:
    lui     $t0, %hi(ANIM_TYPE)
    lbu     $t0, %lo(ANIM_TYPE)($t0)
    li      $at, 5
    bne     $t0, $at, 6f
    nop
    SM64_DRAW_ANIM_ROTATE 0
    SM64_DRAW_ANIM_ROTATE 1
    SM64_DRAW_ANIM_ROTATE 2
6:
    /* mtxf_rotate_xyz_and_translate(matrix, translation, rotation) and
     * mtxf_mul(gMatStack[i + 1], matrix, gMatStack[i]) in one */
    sdc1    $f20, 64($sp)
    sdc1    $f22, 72($sp)
    sdc1    $f24, 80($sp)
    sdc1    $f26, 88($sp)
    sdc1    $f28, 96($sp)
    lui     $t6, %hi(GMSI)
    lh      $t6, %lo(GMSI)($t6)
    lui     $t8, %hi(GMS)
    addiu   $t8, $t8, %lo(GMS)
    sll     $t6, $t6, 6
    addu    $t8, $t8, $t6           /* gMatStack[i] */
    addiu   $t9, $t8, 64            /* gMatStack[i + 1] */
    lhu     $t0, 56($sp)
    lhu     $t1, 58($sp)
    lhu     $t2, 60($sp)
    lui     $t7, SINE_HI
    andi    $t0, $t0, 0xFFF0
    andi    $t1, $t1, 0xFFF0
    andi    $t2, $t2, 0xFFF0
    srl     $t0, $t0, 2
    srl     $t1, $t1, 2
    srl     $t2, $t2, 2
    addu    $t0, $t0, $t7
    addu    $t1, $t1, $t7
    addu    $t2, $t2, $t7
    lwc1    $f18, 0x6000($t0)       /* sx */
    lwc1    $f20, 0x7000($t0)       /* cx */
    lwc1    $f22, 0x6000($t1)       /* sy */
    lwc1    $f24, 0x7000($t1)       /* cy */
    lwc1    $f26, 0x6000($t2)       /* sz */
    lwc1    $f28, 0x7000($t2)       /* cz */
    /* the rotation, as mtxf_rotate_xyz_and_translate makes it */
    mul.s   $f0, $f24, $f28         /* [0][0] cy*cz */
    mul.s   $f2, $f24, $f26         /* [0][1] cy*sz */
    neg.s   $f4, $f22               /* [0][2] -sy */
    mul.s   $f12, $f18, $f22        /* sx*sy */
    mul.s   $f6, $f12, $f28
    mul.s   $f16, $f20, $f26
    sub.s   $f6, $f6, $f16          /* [1][0] sx*sy*cz - cx*sz */
    mul.s   $f8, $f12, $f26
    mul.s   $f16, $f20, $f28
    add.s   $f8, $f8, $f16          /* [1][1] sx*sy*sz + cx*cz */
    mul.s   $f10, $f18, $f24        /* [1][2] sx*cy */
    mul.s   $f14, $f20, $f22        /* cx*sy */
    mul.s   $f12, $f14, $f28
    mul.s   $f16, $f18, $f26
    add.s   $f12, $f12, $f16        /* [2][0] cx*sy*cz + sx*sz */
    mul.s   $f14, $f14, $f26
    mul.s   $f16, $f18, $f28
    sub.s   $f14, $f14, $f16        /* [2][1] cx*sy*sz - sx*cz */
    mul.s   $f16, $f20, $f24        /* [2][2] cx*cy */
    SM64_DRAW_ROW_PLAIN 0, $f0, $f2, $f4
    SM64_DRAW_ROW_PLAIN 1, $f6, $f8, $f10
    SM64_DRAW_ROW_PLAIN 2, $f12, $f14, $f16
    /* row 3: the translation by gMatStack[i] (e*b, e*b, + e*b), then b[3]
     * + that */
    lwc1    $f0, 44($sp)
    lwc1    $f2, 48($sp)
    lwc1    $f4, 52($sp)
    lwc1    $f28, 0($t8)
    mul.s   $f20, $f0, $f28
    lwc1    $f28, 4($t8)
    mul.s   $f22, $f0, $f28
    lwc1    $f28, 8($t8)
    mul.s   $f24, $f0, $f28
    lwc1    $f28, 16($t8)
    mul.s   $f26, $f2, $f28
    add.s   $f20, $f20, $f26
    lwc1    $f28, 20($t8)
    mul.s   $f26, $f2, $f28
    add.s   $f22, $f22, $f26
    lwc1    $f28, 24($t8)
    mul.s   $f26, $f2, $f28
    add.s   $f24, $f24, $f26
    lwc1    $f28, 32($t8)
    mul.s   $f26, $f4, $f28
    add.s   $f20, $f20, $f26
    lwc1    $f28, 36($t8)
    mul.s   $f26, $f4, $f28
    add.s   $f22, $f22, $f26
    lwc1    $f28, 40($t8)
    mul.s   $f26, $f4, $f28
    add.s   $f24, $f24, $f26
    lwc1    $f28, 48($t8)
    add.s   $f20, $f28, $f20
    lwc1    $f28, 52($t8)
    add.s   $f22, $f28, $f22
    lwc1    $f28, 56($t8)
    add.s   $f24, $f28, $f24
    lui     $at, 0x3F80             /* 1.0 */
    swc1    $f20, 48($t9)
    swc1    $f22, 52($t9)
    swc1    $f24, 56($t9)
    sw      $at, 60($t9)
    ldc1    $f20, 64($sp)
    ldc1    $f22, 72($sp)
    ldc1    $f24, 80($sp)
    ldc1    $f26, 88($sp)
    ldc1    $f28, 96($sp)
    /* gMatStackIndex++, mtxf_to_mtx(matrixPtr, gMatStack[i]), and it
     * in gMatStackFixed[i] */
    lui     $t6, %hi(GMSI)
    lh      $t7, %lo(GMSI)($t6)
    lui     $t0, %hi(GMS)
    addiu   $t0, $t0, %lo(GMS)
    addiu   $t7, $t7, 1
    sh      $t7, %lo(GMSI)($t6)
    sll     $t7, $t7, 16
    sra     $t7, $t7, 10            /* (s16) i * 64 */
    addu    $a1, $t7, $t0
    jal     0x8037A434              /* mtxf_to_mtx */
    lw      $a0, 40($sp)
    lui     $t2, %hi(GMSI)
    lh      $t2, %lo(GMSI)($t2)
    lw      $t1, 40($sp)
    sll     $t4, $t2, 2
    lui     $at, %hi(GMSF)
    addu    $at, $at, $t4
    sw      $t1, %lo(GMSF)($at)
    lw      $a0, 20($s0)            /* displayList */
    beqz    $a0, 7f
    lh      $a1, 2($s0)
    jal     APPEND                  /* geo_append_display_list(dl, flags >> 8) */
    sra     $a1, $a1, 8
7:
    lw      $a0, 16($s0)            /* children */
    beqz    $a0, 8f
    nop
    jal     SIBLINGS
    nop
8:
    lui     $at, %hi(GMSI)
    lh      $t2, %lo(GMSI)($at)
    addiu   $t1, $t2, -1
    sh      $t1, %lo(GMSI)($at)
    lw      $ra, 28($sp)
    lw      $s0, 24($sp)
    jr      $ra
    addiu   $sp, $sp, 128

/* geo_append_display_list(displayList, layer), from a $sp lowered by 32
 * with displayList at 32: a DisplayListNode from gDisplayListHeap at the
 * end of the master list's layer, (s16) layer */
sm64_draw_append:
    lui     $t6, %hi(MASTER_LIST)
    lw      $t6, %lo(MASTER_LIST)($t6)
    beqz    $t6, 9f
    sw      $a1, 36($sp)
    sw      $ra, 20($sp)
    lui     $a0, %hi(DL_HEAP)
    lw      $a0, %lo(DL_HEAP)($a0)
    jal     V(POOL_ALLOC)           /* alloc_only_pool_alloc */
    li      $a1, 12
    lui     $t7, %hi(GMSI)
    lh      $t7, %lo(GMSI)($t7)
    lui     $t9, %hi(GMSF)
    lw      $t1, 32($sp)
    sll     $t8, $t7, 2
    addu    $t9, $t9, $t8
    lw      $t9, %lo(GMSF)($t9)
    lh      $t5, 38($sp)
    lui     $t4, %hi(MASTER_LIST)
    lw      $t4, %lo(MASTER_LIST)($t4)
    sw      $t9, 0($v0)             /* transform */
    sw      $t1, 4($v0)             /* displayList */
    sw      $zero, 8($v0)           /* next */
    sll     $t6, $t5, 2
    addu    $t7, $t4, $t6
    lw      $t8, 20($t7)            /* listHeads[layer] */
    bnezl   $t8, 1f
    lw      $t1, 52($t7)            /* listTails[layer] */
    b       2f
    sw      $v0, 20($t7)
1:
    sw      $v0, 8($t1)
2:
    sw      $v0, 52($t7)
    lw      $ra, 20($sp)
9:
    jr      $ra
    addiu   $sp, $sp, 32

/* geo_process_master_list_sub(node), from a $sp lowered by 48: for each
 * layer with a list, its render modes, then each node's gSPMatrix and
 * gSPDisplayList; around them a pipe sync and setting or clearing
 * G_ZBUFFER when the node has GRAPH_RENDER_Z_BUFFER. gDisplayListHead in
 * $v1, stored at the end */
sm64_draw_master_sub:
    lh      $t6, 2($a0)
    lui     $t1, %hi(V(MODES_1CYCLE))
    addiu   $t1, $t1, %lo(V(MODES_1CYCLE))
    andi    $t7, $t6, 0x8           /* GRAPH_RENDER_Z_BUFFER */
    sltu    $t8, $zero, $t7
    sll     $t9, $t8, 5
    lui     $t2, %hi(V(MODES_2CYCLE))
    addiu   $t2, $t2, %lo(V(MODES_2CYCLE))
    addu    $t1, $t1, $t9
    addu    $t2, $t2, $t9
    lui     $t3, %hi(DL_HEAD)
    lw      $v1, %lo(DL_HEAD)($t3)
    beqz    $t8, 1f
    lui     $t4, 0xE700             /* gDPPipeSync */
    lui     $t5, 0xB700             /* gSPSetGeometryMode(G_ZBUFFER) */
    li      $t6, 1
    sw      $t4, 0($v1)
    sw      $zero, 4($v1)
    sw      $t5, 8($v1)
    sw      $t6, 12($v1)
    addiu   $v1, $v1, 16
1:
    move    $t0, $zero
    li      $t9, 32
    lui     $a1, 0xB900             /* gDPSetRenderMode */
    ori     $a1, $a1, 0x31D
    lui     $a2, 0x0102             /* gSPMatrix, modelview load nopush */
    ori     $a2, $a2, 0x40
    lui     $a3, 0x1FFF
    ori     $a3, $a3, 0xFFFF
    lui     $t7, 0x0600             /* gSPDisplayList */
2:
    addu    $t5, $a0, $t0
    lw      $t6, 20($t5)            /* listHeads[i] */
    beqz    $t6, 4f
    addu    $t5, $t1, $t0
    lw      $t5, 0($t5)
    addu    $at, $t2, $t0
    lw      $at, 0($at)
    sw      $a1, 0($v1)
    or      $t5, $t5, $at
    sw      $t5, 4($v1)
    addiu   $v1, $v1, 8
3:
    lw      $t5, 0($t6)             /* transform */
    sw      $a2, 0($v1)
    and     $t5, $t5, $a3
    sw      $t5, 4($v1)
    lw      $t5, 4($t6)             /* displayList */
    sw      $t7, 8($v1)
    sw      $t5, 12($v1)
    lw      $t6, 8($t6)             /* next */
    bnez    $t6, 3b
    addiu   $v1, $v1, 16
4:
    addiu   $t0, $t0, 4
    bne     $t0, $t9, 2b
    nop
    beqz    $t8, 5f
    lui     $t4, 0xE700             /* gDPPipeSync */
    lui     $t5, 0xB600             /* gSPClearGeometryMode(G_ZBUFFER) */
    li      $t6, 1
    sw      $t4, 0($v1)
    sw      $zero, 4($v1)
    sw      $t5, 8($v1)
    sw      $t6, 12($v1)
    addiu   $v1, $v1, 16
5:
    sw      $v1, %lo(DL_HEAD)($t3)
    jr      $ra
    addiu   $sp, $sp, 48

/* alloc_display_list(size), from a $sp lowered by 8 and size + 7: the
 * size rounded up to 8 taken off the end of the pool if what is left
 * reaches gDisplayListHead, else NULL */
sm64_draw_alloc:
    li      $at, -8
    and     $a0, $a0, $at
    lui     $t9, %hi(POOL_END)
    lw      $t7, %lo(POOL_END)($t9)
    lui     $t8, %hi(DL_HEAD)
    lw      $t8, %lo(DL_HEAD)($t8)
    subu    $t6, $t7, $a0
    sltu    $at, $t6, $t8
    bnez    $at, 1f
    move    $v0, $zero
    sw      $t6, %lo(POOL_END)($t9)
    move    $v0, $t6
1:
    jr      $ra
    addiu   $sp, $sp, 8

    .align  2
sm64_draw_in_view_k:
    .word   0x40000000, 0x3F800000, 0x47000000, 0x43340000, 0x3F000000, 0xC2C80000

/* what geo_process_node_and_siblings does with each type: the game's
 * switch, the types it has none for to geo_try_process_children */
#define C CHILDREN
sm64_draw_types_2:
    .word V(GEO_2), C, V(GEO_4), C, C, C, C, C, C, V(GEO_11)
    .word C, C, C, C, C, C, C, C, C, V(GEO_21)
    .word V(GEO_22), V(GEO_23), V(GEO_24), V(GEO_25), V(GEO_26), V(GEO_27), V(GEO_28), C, C, C
    .word C, C, C, C, C, C, C, C, V(GEO_40), V(GEO_41)
sm64_draw_types_259:
    .word V(GEO_259), C, C, C, C, C, C, C, C, V(GEO_268)
    .word C, C, C, C, C, C, C, V(GEO_276), C, C
    .word C, C, C, C, C, C, C, C, C, C
    .word C, C, C, C, C, C, C, C, C, V(GEO_298)
    .word C, V(GEO_300), C, V(GEO_302)
sm64_draw_end:
