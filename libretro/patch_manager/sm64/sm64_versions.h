/* Super Mario 64's five cartridges: where each has what Expansion Pak
 * Enhancements goes by. sm64_xpak.c and sm64_xpak.S are built once for
 * each (SV names the one); patch_manager.c has the words that lead into
 * them. docs/sm64-patches.md says what each place is. */
#ifndef SM64_VERSIONS_H__
#define SM64_VERSIONS_H__

/* dma_read (memory.c), decompress (decompress.s), and the calls of each in
 * load_segment_decompress and load_segment_decompress_heap. In decompress
 * (two shapes: USA and Japan, the others reordered) its sub $t1, $a1, $t2
 * and its jr $ra, which Code Optimizations checks. */
#define SM64_US_DMA          0x80278504
#define SM64_US_DECOMPRESS   0x8027F4E0
#define SM64_US_DMA_AT1      0x8027883C
#define SM64_US_DMA_AT2      0x80278918
#define SM64_US_DECOMPRESS_AT1 0x80278868
#define SM64_US_DECOMPRESS_AT2 0x80278928
#define SM64_US_DECOMPRESS_SUB 0x8027F548
#define SM64_US_DECOMPRESS_RET 0x8027F57C

#define SM64_JP_DMA          0x80277F54
#define SM64_JP_DECOMPRESS   0x8027EF30
#define SM64_JP_DMA_AT1      0x8027828C
#define SM64_JP_DMA_AT2      0x80278368
#define SM64_JP_DECOMPRESS_AT1 0x802782B8
#define SM64_JP_DECOMPRESS_AT2 0x80278378
#define SM64_JP_DECOMPRESS_SUB 0x8027EF98
#define SM64_JP_DECOMPRESS_RET 0x8027EFCC

#define SM64_EU_DMA          0x80269758
#define SM64_EU_DECOMPRESS   0x8026ED60
#define SM64_EU_DMA_AT1      0x802699E4
#define SM64_EU_DMA_AT2      0x80269A78
#define SM64_EU_DECOMPRESS_AT1 0x80269A08
#define SM64_EU_DECOMPRESS_AT2 0x80269A88
#define SM64_EU_DECOMPRESS_SUB 0x8026EDC4
#define SM64_EU_DECOMPRESS_RET 0x8026EDF0

#define SM64_SH_DMA          0x80271CB8
#define SM64_SH_DECOMPRESS   0x802772A0
#define SM64_SH_DMA_AT1      0x80271F44
#define SM64_SH_DMA_AT2      0x80271FD8
#define SM64_SH_DECOMPRESS_AT1 0x80271F68
#define SM64_SH_DECOMPRESS_AT2 0x80271FE8
#define SM64_SH_DECOMPRESS_SUB 0x80277304
#define SM64_SH_DECOMPRESS_RET 0x80277330

#define SM64_LN_DMA          0x8026D568
#define SM64_LN_DECOMPRESS   0x80272B10
#define SM64_LN_DMA_AT1      0x8026D7F4
#define SM64_LN_DMA_AT2      0x8026D888
#define SM64_LN_DECOMPRESS_AT1 0x8026D818
#define SM64_LN_DECOMPRESS_AT2 0x8026D898
#define SM64_LN_DECOMPRESS_SUB 0x80272B74
#define SM64_LN_DECOMPRESS_RET 0x80272BA0

/* rendering_graph_node.c in the USA and Japan cartridges (sm64_draw.S):
 * geo_process_node_and_siblings, geo_process_object, obj_is_in_view and
 * geo_try_process_children, what geo_process_object calls and the globals
 * they use; GEO_n the routine the switch runs for a node of type n */
#define SM64_US_SIBLINGS          0x8027DEA8
#define SM64_US_OBJECT            0x8027D6FC
#define SM64_US_IN_VIEW           0x8027D518
#define SM64_US_CHILDREN          0x8027DE68
#define SM64_US_ALLOC_DL          0x80278F2C
#define SM64_US_SET_ANIM          0x8027CF38
#define SM64_US_MAT_STACK_INDEX   0x8033BAE0
#define SM64_US_MAT_STACK         0x8033BAE8
#define SM64_US_MAT_STACK_FIXED   0x8033C2E8
#define SM64_US_ANIM_TYPE         0x8033C378
#define SM64_US_GRAPH_ROOT        0x8032DEF0
#define SM64_US_GRAPH_FRUSTUM     0x8032DEF8
#define SM64_US_GRAPH_CAMERA      0x8032DEFC
#define SM64_US_GRAPH_OBJECT      0x8032DF00
#define SM64_US_VIEW_FAR          0x80336F98
#define SM64_US_GEO_2             0x8027BA98
#define SM64_US_GEO_4             0x8027BA00
#define SM64_US_GEO_11            0x8027BDF0
#define SM64_US_GEO_21            0x8027C114
#define SM64_US_GEO_22            0x8027C238
#define SM64_US_GEO_23            0x8027C35C
#define SM64_US_GEO_24            0x8027D6FC
#define SM64_US_GEO_25            0x8027CA70
#define SM64_US_GEO_26            0x8027C594
#define SM64_US_GEO_27            0x8027C73C
#define SM64_US_GEO_28            0x8027C474
#define SM64_US_GEO_40            0x8027D0B8
#define SM64_US_GEO_41            0x8027DA10
#define SM64_US_GEO_259           0x8027BC74
#define SM64_US_GEO_268           0x8027BE84
#define SM64_US_GEO_276           0x8027BF58
#define SM64_US_GEO_298           0x8027C7A4
#define SM64_US_GEO_300           0x8027C858
#define SM64_US_GEO_302           0x8027DA84

#define SM64_JP_SIBLINGS          0x8027D8F8
#define SM64_JP_OBJECT            0x8027D14C
#define SM64_JP_IN_VIEW           0x8027CF68
#define SM64_JP_CHILDREN          0x8027D8B8
#define SM64_JP_ALLOC_DL          0x8027897C
#define SM64_JP_SET_ANIM          0x8027C988
#define SM64_JP_MAT_STACK_INDEX   0x8033A770
#define SM64_JP_MAT_STACK         0x8033A778
#define SM64_JP_MAT_STACK_FIXED   0x8033AF78
#define SM64_JP_ANIM_TYPE         0x8033B008
#define SM64_JP_GRAPH_ROOT        0x8032CF90
#define SM64_JP_GRAPH_FRUSTUM     0x8032CF98
#define SM64_JP_GRAPH_CAMERA      0x8032CF9C
#define SM64_JP_GRAPH_OBJECT      0x8032CFA0
#define SM64_JP_VIEW_FAR          0x80335DF8
#define SM64_JP_GEO_2             0x8027B4E8
#define SM64_JP_GEO_4             0x8027B450
#define SM64_JP_GEO_11            0x8027B840
#define SM64_JP_GEO_21            0x8027BB64
#define SM64_JP_GEO_22            0x8027BC88
#define SM64_JP_GEO_23            0x8027BDAC
#define SM64_JP_GEO_24            0x8027D14C
#define SM64_JP_GEO_25            0x8027C4C0
#define SM64_JP_GEO_26            0x8027BFE4
#define SM64_JP_GEO_27            0x8027C18C
#define SM64_JP_GEO_28            0x8027BEC4
#define SM64_JP_GEO_40            0x8027CB08
#define SM64_JP_GEO_41            0x8027D460
#define SM64_JP_GEO_259           0x8027B6C4
#define SM64_JP_GEO_268           0x8027B8D4
#define SM64_JP_GEO_276           0x8027B9A8
#define SM64_JP_GEO_298           0x8027C1F4
#define SM64_JP_GEO_300           0x8027C2A8
#define SM64_JP_GEO_302           0x8027D4D4

/* and alloc_display_list, geo_append_display_list, geo_process_master_
 * list_sub and geo_process_animated_part (GEO_25), with what they use */
#define SM64_ANIM_INDEX            0x8037C7D8
#define SM64_VEC3S_ZERO            0x80385FDC
#define SM64_US_APPEND            0x8027B904
#define SM64_US_MASTER_SUB        0x8027B6C0
#define SM64_US_POOL_ALLOC        0x80278AB8
#define SM64_US_DL_HEAD           0x8033B06C
#define SM64_US_POOL_END          0x8033B070
#define SM64_US_MASTER_LIST       0x8032DEF4
#define SM64_US_DL_HEAP           0x8033C388
#define SM64_US_MODES_1CYCLE      0x8032DE70
#define SM64_US_MODES_2CYCLE      0x8032DEB0
#define SM64_US_ANIM_FRAME        0x8033C37A
#define SM64_US_ANIM_MULT         0x8033C37C
#define SM64_US_ANIM_ATTR         0x8033C380
#define SM64_US_ANIM_DATA         0x8033C384

#define SM64_JP_APPEND            0x8027B354
#define SM64_JP_MASTER_SUB        0x8027B110
#define SM64_JP_POOL_ALLOC        0x80278508
#define SM64_JP_DL_HEAD           0x80339CFC
#define SM64_JP_POOL_END          0x80339D00
#define SM64_JP_MASTER_LIST       0x8032CF94
#define SM64_JP_DL_HEAP           0x8033B018
#define SM64_JP_MODES_1CYCLE      0x8032CF10
#define SM64_JP_MODES_2CYCLE      0x8032CF50
#define SM64_JP_ANIM_FRAME        0x8033B00A
#define SM64_JP_ANIM_MULT         0x8033B00C
#define SM64_JP_ANIM_ATTR         0x8033B010
#define SM64_JP_ANIM_DATA         0x8033B014

/* behavior_script.c's cur_obj_update in the USA and Japan cartridges
 * (sm64_update.S, at the same address in both), the globals it uses and
 * what it calls */
#define SM64_CUR_OBJ_UPDATE        0x80385C00
#define SM64_BHV_TABLE             0x8038B9B0
#define SM64_US_CUR_OBJECT        0x80361160
#define SM64_US_MARIO_OBJECT      0x80361158
#define SM64_US_BHV_COMMAND       0x80361164
#define SM64_US_OBJ_DIST          0x8029E2F8
#define SM64_US_OBJ_ANGLE         0x8029E694
#define SM64_US_OBJ_FACE_MOVE     0x8029F8EC
#define SM64_US_OBJ_MOVE_XZ       0x802A120C
#define SM64_US_OBJ_MOVE_Y        0x802A12A4
#define SM64_US_OBJ_REL_PARENT    0x802A2A84
#define SM64_US_OBJ_THROW_MTX     0x802A2A18
#define SM64_US_OBJ_GFX_POS       0x80383D68
#define SM64_US_OBJ_ROOM          0x802A4210

#define SM64_JP_CUR_OBJECT        0x8035FDF0
#define SM64_JP_MARIO_OBJECT      0x8035FDE8
#define SM64_JP_BHV_COMMAND       0x8035FDF4
#define SM64_JP_OBJ_DIST          0x8029DB7C
#define SM64_JP_OBJ_ANGLE         0x8029DF18
#define SM64_JP_OBJ_FACE_MOVE     0x8029F170
#define SM64_JP_OBJ_MOVE_XZ       0x802A0A90
#define SM64_JP_OBJ_MOVE_Y        0x802A0B28
#define SM64_JP_OBJ_REL_PARENT    0x802A22DC
#define SM64_JP_OBJ_THROW_MTX     0x802A2270
#define SM64_JP_OBJ_GFX_POS       0x80383D68
#define SM64_JP_OBJ_ROOM          0x802A3A68

#endif
