/* Super Mario 64 (USA, Japan): three of rendering_graph_node.c's routines
 * with fewer instructions (Code Optimizations): geo_process_node_and_
 * siblings, geo_process_object and obj_is_in_view, which drawing a frame
 * runs for every node of the scene and every object. These cartridges
 * were built without optimisation: every local lives on the stack and
 * every global is loaded again where it is used.
 *
 * Built once for each (SV names it, sm64_versions.h has the addresses).
 * Each routine's second word becomes a jump here; the first, lowering $sp,
 * is the game's still, and so is the third, run in the jump's delay slot
 * (a store of $a0 into the caller's frame, or an and whose result is not
 * used), as in sm64_math.S.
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
 *
 * At 0x80377000 (sm64_draw.ld), below sm64_math.S, in memory these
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

    .set noreorder
    .set noat
    .section .text.draw, "ax"
    .globl sm64_draw
    .globl sm64_draw_siblings
    .globl sm64_draw_object
    .globl sm64_draw_in_view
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
