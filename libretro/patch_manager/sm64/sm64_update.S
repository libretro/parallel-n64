/* Super Mario 64 (USA, Japan): behavior_script.c's cur_obj_update with
 * fewer instructions (Code Optimizations). The game runs it for every
 * object every frame: the distance and angle to Mario, the object's
 * behaviour script, its timer, what its flags ask for and whether it is
 * drawn. Built without optimisation, it keeps its locals on the stack and
 * loads gCurrentObject again for every field.
 *
 * Built once for each cartridge (SV names it; the routine is at
 * 0x80385C00 in both, what it uses and calls is not: sm64_versions.h).
 * Its second word becomes a jump here; the first, lowering $sp, is the
 * game's still, and so is the third, run in the jump's delay slot (a lui
 * into $t6, which this does not read), as in sm64_math.S.
 *
 * The same calls with the same arguments in the same order, the same
 * writes and the same comparison: gCurrentObject and gCurBhvCommand are
 * read again after each call, as the game reads them, objFlags is the low
 * half of oFlags read where the game reads it, and the distance kept for
 * the end is what was stored to oDistanceToMario, read back.
 *
 * At 0x80376C00 (sm64_update.ld), below sm64_draw.S, in memory these
 * cartridges leave empty. */
#include "sm64_versions.h"

#define SM64_UPDATE_CAT(a, b, c)  a##b##_##c
#define SM64_UPDATE_XCAT(a, b, c) SM64_UPDATE_CAT(a, b, c)
#define V(n)                      SM64_UPDATE_XCAT(SM64_, SV, n)

#define CUR_OBJ      V(CUR_OBJECT)
#define MARIO_OBJ    V(MARIO_OBJECT)
#define BHV_CMD      V(BHV_COMMAND)

/* struct Object fields */
#define O_FLAGS_LO   142                /* the low half of oFlags (0x8C) */
#define O_TIMER      340
#define O_SUB_ACTION 336
#define O_ACTION     332
#define O_PREV_ACT   396
#define O_DIST_MARIO 348
#define O_ANGLE_MARIO 352
#define O_BHV_CMD    460
#define O_MOVE_YAW   200
#define O_FACE_YAW   212
#define O_ROOM       416
#define O_COLLISION  536
#define O_DRAW_DIST  412
#define O_HELD_STATE 292
#define O_NODE_FLAGS 2
#define O_ACTIVE     116

    .set noreorder
    .set noat
    .section .text.update, "ax"
    .globl sm64_update
    .globl sm64_update_obj
    .globl sm64_update_end

    /* the three globals share their upper half: $s0 holds it */
    .if ((MARIO_OBJ + 0x8000) >> 16) - ((CUR_OBJ + 0x8000) >> 16)
    .error "gMarioObject's upper half"
    .endif
    .if ((BHV_CMD + 0x8000) >> 16) - ((CUR_OBJ + 0x8000) >> 16)
    .error "gCurBhvCommand's upper half"
    .endif

sm64_update:

/* cur_obj_update(), from a $sp lowered by 48: $s0 the globals' upper half,
 * $s1 objFlags; distanceFromMario at 36($sp) */
sm64_update_obj:
    sw      $ra, 20($sp)
    sw      $s0, 24($sp)
    sw      $s1, 40($sp)
    lui     $s0, %hi(CUR_OBJ)
    lw      $a0, %lo(CUR_OBJ)($s0)
    lh      $s1, O_FLAGS_LO($a0)
    andi    $t0, $s1, 0x40          /* OBJ_FLAG_COMPUTE_DIST_TO_MARIO */
    beqz    $t0, 1f
    mtc1    $zero, $f6
    jal     V(OBJ_DIST)             /* dist_between_objects */
    lw      $a1, %lo(MARIO_OBJ)($s0)
    lw      $t1, %lo(CUR_OBJ)($s0)
    swc1    $f0, O_DIST_MARIO($t1)
    lwc1    $f6, O_DIST_MARIO($t1)
1:
    andi    $t0, $s1, 0x2000        /* OBJ_FLAG_COMPUTE_ANGLE_TO_MARIO */
    beqz    $t0, 2f
    swc1    $f6, 36($sp)
    lw      $a0, %lo(CUR_OBJ)($s0)
    jal     V(OBJ_ANGLE)            /* obj_angle_to_object */
    lw      $a1, %lo(MARIO_OBJ)($s0)
    lw      $t1, %lo(CUR_OBJ)($s0)
    sw      $v0, O_ANGLE_MARIO($t1)
2:
    lw      $t1, %lo(CUR_OBJ)($s0)
    lw      $t2, O_PREV_ACT($t1)
    lw      $t3, O_ACTION($t1)
    beq     $t2, $t3, 3f
    lw      $t4, O_BHV_CMD($t1)
    sw      $zero, O_TIMER($t1)
    sw      $zero, O_SUB_ACTION($t1)
    sw      $t3, O_PREV_ACT($t1)
3:
    sw      $t4, %lo(BHV_CMD)($s0)
    /* the behaviour script: BehaviorCmdTable[*gCurBhvCommand >> 24]()
     * until one does not return BHV_PROC_CONTINUE (0) */
4:
    lw      $t5, %lo(BHV_CMD)($s0)
    lui     $t8, %hi(SM64_BHV_TABLE)
    lw      $t6, 0($t5)
    srl     $t6, $t6, 24
    sll     $t6, $t6, 2
    addu    $t8, $t8, $t6
    lw      $t9, %lo(SM64_BHV_TABLE)($t8)
    jalr    $t9
    nop
    beqz    $v0, 4b
    nop
    lw      $t1, %lo(CUR_OBJ)($s0)
    lw      $t0, %lo(BHV_CMD)($s0)
    lui     $at, 0x3FFF
    sw      $t0, O_BHV_CMD($t1)
    lw      $t4, O_TIMER($t1)
    ori     $at, $at, 0xFFFF
    slt     $at, $t4, $at
    beqz    $at, 5f
    addiu   $t4, $t4, 1
    sw      $t4, O_TIMER($t1)
5:
    lw      $t2, O_PREV_ACT($t1)
    lw      $t3, O_ACTION($t1)
    beq     $t2, $t3, 6f
    nop
    sw      $zero, O_TIMER($t1)
    sw      $zero, O_SUB_ACTION($t1)
    sw      $t3, O_PREV_ACT($t1)
6:
    lh      $s1, O_FLAGS_LO($t1)
    andi    $t0, $s1, 0x10          /* OBJ_FLAG_SET_FACE_ANGLE_TO_MOVE_ANGLE */
    beqz    $t0, 7f
    nop
    jal     V(OBJ_FACE_MOVE)        /* obj_set_face_angle_to_move_angle */
    move    $a0, $t1
7:
    andi    $t0, $s1, 0x8           /* OBJ_FLAG_SET_FACE_YAW_TO_MOVE_YAW */
    beqz    $t0, 8f
    lw      $t1, %lo(CUR_OBJ)($s0)
    lw      $t2, O_MOVE_YAW($t1)
    sw      $t2, O_FACE_YAW($t1)
8:
    andi    $t0, $s1, 0x2           /* OBJ_FLAG_MOVE_XZ_USING_FVEL */
    beqz    $t0, 9f
    nop
    jal     V(OBJ_MOVE_XZ)          /* cur_obj_move_xz_using_fvel_and_yaw */
    nop
9:
    andi    $t0, $s1, 0x4           /* OBJ_FLAG_MOVE_Y_WITH_TERMINAL_VEL */
    beqz    $t0, 10f
    nop
    jal     V(OBJ_MOVE_Y)           /* cur_obj_move_y_with_terminal_vel */
    nop
10:
    andi    $t0, $s1, 0x200         /* OBJ_FLAG_TRANSFORM_RELATIVE_TO_PARENT */
    beqz    $t0, 11f
    nop
    jal     V(OBJ_REL_PARENT)       /* obj_build_transform_relative_to_parent */
    lw      $a0, %lo(CUR_OBJ)($s0)
11:
    andi    $t0, $s1, 0x800         /* OBJ_FLAG_0800 */
    beqz    $t0, 12f
    nop
    jal     V(OBJ_THROW_MTX)        /* obj_set_throw_matrix_from_transform */
    lw      $a0, %lo(CUR_OBJ)($s0)
12:
    andi    $t0, $s1, 0x1           /* OBJ_FLAG_UPDATE_GFX_POS_AND_ANGLE */
    beqz    $t0, 13f
    nop
    jal     V(OBJ_GFX_POS)          /* obj_update_gfx_pos_and_angle */
    lw      $a0, %lo(CUR_OBJ)($s0)
13:
    lw      $t1, %lo(CUR_OBJ)($s0)
    li      $at, -1
    lw      $t3, O_ROOM($t1)
    beq     $t3, $at, 14f
    andi    $t0, $s1, 0x40
    jal     V(OBJ_ROOM)             /* cur_obj_enable_rendering_if_mario_in_room */
    nop
    b       16f
    nop
14:
    /* computes its distance, has no collision and is not active from afar:
     * not drawn past its drawing distance, drawn again within it if free */
    beqz    $t0, 16f
    lw      $t5, O_COLLISION($t1)
    bnez    $t5, 16f
    andi    $t0, $s1, 0x80          /* OBJ_FLAG_ACTIVE_FROM_AFAR */
    bnez    $t0, 16f
    lwc1    $f8, 36($sp)
    lwc1    $f10, O_DRAW_DIST($t1)
    nop
    c.lt.s  $f10, $f8
    nop
    bc1f    15f
    nop
    lh      $t4, O_NODE_FLAGS($t1)
    li      $at, -2
    and     $t4, $t4, $at
    sh      $t4, O_NODE_FLAGS($t1)
    lh      $t7, O_ACTIVE($t1)
    ori     $t7, $t7, 0x2           /* ACTIVE_FLAG_FAR_AWAY */
    b       16f
    sh      $t7, O_ACTIVE($t1)
15:
    lw      $t9, O_HELD_STATE($t1)
    bnez    $t9, 16f
    nop
    lh      $t2, O_NODE_FLAGS($t1)
    ori     $t2, $t2, 0x1           /* GRAPH_RENDER_ACTIVE */
    sh      $t2, O_NODE_FLAGS($t1)
    lh      $t0, O_ACTIVE($t1)
    li      $at, -3
    and     $t0, $t0, $at
    sh      $t0, O_ACTIVE($t1)
16:
    lw      $ra, 20($sp)
    lw      $s0, 24($sp)
    lw      $s1, 40($sp)
    jr      $ra
    addiu   $sp, $sp, 48
sm64_update_end:
