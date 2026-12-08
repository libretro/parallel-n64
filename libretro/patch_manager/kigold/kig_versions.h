/* Killer Instinct Gold's four cartridges: where each has what FPS Unlock
 * goes by. The game's code is the same in all of them but for where it
 * and its data lie, and for which register one branch tests. kig_fps.c
 * and kig_fps.S are built once for each (KV names the one);
 * patch_manager.c has the words that lead into them.
 * docs/kigold-fps-unlock.md says what each place is, by the 1.0
 * cartridge's addresses. */
#ifndef KIG_VERSIONS_H__
#define KIG_VERSIONS_H__

/* USA, 1.0: header check words 9E8FE2BA 8B270770. The main thread's stack is
 * 0x80007E30 to 0x8000BE30; the lowest word of it seen used is 0x8000B060. */
#define KIG_R0_CRC1        0x9E8FE2BA
#define KIG_R0_CRC2        0x8B270770
/* the main loop: its load of the pictures still with the RDP */
#define KIG_R0_VBLANK_AT   0x80010308
#define KIG_R0_VBLANK_WORD 0x8C42A414
#define KIG_R0_PENDING     0x8004A414
/* slti $at, $v0, 2 and the branch to the tick without a picture */
#define KIG_R0_CHECK1_AT   0x80010310
#define KIG_R0_CHECK2_AT   0x80010314
#define KIG_R0_CHECK2_WORD 0x102004C2
/* the loop's wait, and where it goes on after the load */
#define KIG_R0_WAIT        0x8001028C
#define KIG_R0_REENTER     0x8001031C
/* the scheduler handing the vertical blank's message to a queue, and the main loop's queue */
#define KIG_R0_RETRACE_AT  0x800020D8
#define KIG_R0_QUEUE       0x8004A298
/* the tick and its two calls */
#define KIG_R0_TICK        0x8001178C
#define KIG_R0_TICK1_AT    0x800105C0
#define KIG_R0_TICK2_AT    0x80011630
/* the camera's step and its call where a picture is drawn */
#define KIG_R0_CAMERA      0x8002BBD0
#define KIG_R0_CAMERA_AT   0x80010854
/* the picture's list handed to the RSP */
#define KIG_R0_SEND_AT     0x800115A4
/* the branch past the pause's box, the register it tests, its two ways */
#define KIG_R0_BOX_AT      0x80010E9C
#define KIG_R0_BOX_WORD    0x530000F0
#define KIG_R0_BOX_REG     24
#define KIG_R0_BOX_IN      0x80010EA4
#define KIG_R0_BOX_OUT     0x80011260
/* the audio thread's work at a vertical blank and its call */
#define KIG_R0_AUDIO       0x8002B034
#define KIG_R0_AUDIO_AT    0x8002AFA8
#define KIG_R0_AHEAD       0x80068168
#define KIG_R0_LEAST       0x80068164
/* osAiSetNextBuffer, the audio thread's work when the RSP is done with
 * a buffer and its call, and the hand-over of the buffer before to the
 * work at a vertical blank (move $a1, <the buffer before>) */
#define KIG_R0_AISET       0x80039A00
#define KIG_R0_AUDIO_DONE  0x8002B1EC
#define KIG_R0_AUDIO_DONE_AT 0x8002AFD8
#define KIG_R0_AUDIO_LAST_AT 0x8002AF94
#define KIG_R0_AUDIO_LAST_WORD 0x02002825
#define KIG_R0_AUDIO_DONE_SLOT 0x8D240004
/* the sounds of the place a fight is at: two calls in the main loop */
#define KIG_R0_SOUND1      0x80028708
#define KIG_R0_SOUND1_AT   0x80010810
#define KIG_R0_SOUND2      0x800287D4
#define KIG_R0_SOUND2_AT   0x80010BF8
/* a sprite decompressed, and its call for a fighter's */
#define KIG_R0_DECODE      0x800310C0
#define KIG_R0_DECODE_AT   0x8001DE34
/* the fighters' sprite buffers taking turns, and its call */
#define KIG_R0_ROTATE      0x8001D080
#define KIG_R0_ROTATE_AT   0x80010A34
/* whose turn, the sprite being decompressed, the sprites' buffers, the spare one, the code trees */
#define KIG_R0_TURN        0x8004EAA4
#define KIG_R0_SPRITE_INDEX 0x8004EA78
#define KIG_R0_SPRITES     0x8004CED0
#define KIG_R0_SPARE       0x8004EAA8
#define KIG_R0_TREES0      0x80065C64
#define KIG_R0_TREES1      0x80065C70
#define KIG_R0_COLOURS_AT  0x8001CF5C
/* the decompression's table of lines, a pointer, 0 for none */
#define KIG_R0_LINES_TABLE 0x8004F2C8
/* the inflater's way in (lui $v0, 0x8001 and addiu $v0, its
 * variables; then sw $a0, ($v0)) and its eight variables */
#define KIG_R0_INFLATE      0x80000900
#define KIG_R0_INFLATE_VARS 0x8000BF80
/* the inflater's codes (inflate_codes) and the masks they use */
#define KIG_R0_INFLATE_CODES 0x80000FA0
#define KIG_R0_INFLATE_MASKS 0x80006630
/* the game's data */
#define KIG_R0_PAUSE       0x8004A40C
#define KIG_R0_SHOWN       0x8004A450
#define KIG_R0_MESSAGE     0x801D8760
#define KIG_R0_DERIVE      0x8002BAF0
#define KIG_R0_VIEW        0x800695B8
/* the fight's code and data */
#define KIG_R0_FIGHT0      0x801AE454
#define KIG_R0_FIGHT1      0x801AE53C
#define KIG_R0_FIGHTERS    0x801D3430
#define KIG_R0_SPARKS      0x801D5D58

/* USA, 1.1: header check words 9E8FCDFA 49F5652B. The main thread's stack is
 * 0x80007E30 to 0x8000BE30; the lowest word of it seen used is 0x8000B060. */
#define KIG_R1_CRC1        0x9E8FCDFA
#define KIG_R1_CRC2        0x49F5652B
/* the main loop: its load of the pictures still with the RDP */
#define KIG_R1_VBLANK_AT   0x8001032C
#define KIG_R1_VBLANK_WORD 0x8C42A47C
#define KIG_R1_PENDING     0x8004A47C
/* slti $at, $v0, 2 and the branch to the tick without a picture */
#define KIG_R1_CHECK1_AT   0x80010334
#define KIG_R1_CHECK2_AT   0x80010338
#define KIG_R1_CHECK2_WORD 0x102004C1
/* the loop's wait, and where it goes on after the load */
#define KIG_R1_WAIT        0x800102B0
#define KIG_R1_REENTER     0x80010340
/* the scheduler handing the vertical blank's message to a queue, and the main loop's queue */
#define KIG_R1_RETRACE_AT  0x800020D8
#define KIG_R1_QUEUE       0x8004A2F8
/* the tick and its two calls */
#define KIG_R1_TICK        0x800117AC
#define KIG_R1_TICK1_AT    0x800105E4
#define KIG_R1_TICK2_AT    0x80011650
/* the camera's step and its call where a picture is drawn */
#define KIG_R1_CAMERA      0x8002BBF0
#define KIG_R1_CAMERA_AT   0x80010878
/* the picture's list handed to the RSP */
#define KIG_R1_SEND_AT     0x800115C4
/* the branch past the pause's box, the register it tests, its two ways */
#define KIG_R1_BOX_AT      0x80010EBC
#define KIG_R1_BOX_WORD    0x530000F0
#define KIG_R1_BOX_REG     24
#define KIG_R1_BOX_IN      0x80010EC4
#define KIG_R1_BOX_OUT     0x80011280
/* the audio thread's work at a vertical blank and its call */
#define KIG_R1_AUDIO       0x8002B054
#define KIG_R1_AUDIO_AT    0x8002AFC8
#define KIG_R1_AHEAD       0x800681C8
#define KIG_R1_LEAST       0x800681C4
#define KIG_R1_AISET       0x80039A60
#define KIG_R1_AUDIO_DONE  0x8002B20C
#define KIG_R1_AUDIO_DONE_AT 0x8002AFF8
#define KIG_R1_AUDIO_LAST_AT 0x8002AFB4
#define KIG_R1_AUDIO_LAST_WORD 0x02002825
#define KIG_R1_AUDIO_DONE_SLOT 0x8D240004
/* the sounds of the place a fight is at: two calls in the main loop */
#define KIG_R1_SOUND1      0x80028728
#define KIG_R1_SOUND1_AT   0x80010834
#define KIG_R1_SOUND2      0x800287F4
#define KIG_R1_SOUND2_AT   0x80010C18
/* a sprite decompressed, and its call for a fighter's */
#define KIG_R1_DECODE      0x800310E0
#define KIG_R1_DECODE_AT   0x8001DE54
/* the fighters' sprite buffers taking turns, and its call */
#define KIG_R1_ROTATE      0x8001D0A0
#define KIG_R1_ROTATE_AT   0x80010A54
/* whose turn, the sprite being decompressed, the sprites' buffers, the spare one, the code trees */
#define KIG_R1_TURN        0x8004EB04
#define KIG_R1_SPRITE_INDEX 0x8004EAD8
#define KIG_R1_SPRITES     0x8004CF30
#define KIG_R1_SPARE       0x8004EB08
#define KIG_R1_TREES0      0x80065CC4
#define KIG_R1_TREES1      0x80065CD0
#define KIG_R1_COLOURS_AT  0x8001CF7C
#define KIG_R1_LINES_TABLE 0x8004F328
/* the inflater's way in (lui $v0, 0x8001 and addiu $v0, its
 * variables; then sw $a0, ($v0)) and its eight variables */
#define KIG_R1_INFLATE      0x80000900
#define KIG_R1_INFLATE_VARS 0x8000BF80
/* the inflater's codes (inflate_codes) and the masks they use */
#define KIG_R1_INFLATE_CODES 0x80000FA0
#define KIG_R1_INFLATE_MASKS 0x80006630
/* the game's data */
#define KIG_R1_PAUSE       0x8004A474
#define KIG_R1_SHOWN       0x8004A4B8
#define KIG_R1_MESSAGE     0x801D8760
#define KIG_R1_DERIVE      0x8002BB10
#define KIG_R1_VIEW        0x80069618
/* the fight's code and data */
#define KIG_R1_FIGHT0      0x801AE454
#define KIG_R1_FIGHT1      0x801AE53C
#define KIG_R1_FIGHTERS    0x801D3430
#define KIG_R1_SPARKS      0x801D5D58

/* USA, 1.2: header check words F908CA4C 36464327. The main thread's stack is
 * 0x80007E20 to 0x8000BE20; the lowest word of it seen used is 0x8000B050. */
#define KIG_R2_CRC1        0xF908CA4C
#define KIG_R2_CRC2        0x36464327
/* the main loop: its load of the pictures still with the RDP */
#define KIG_R2_VBLANK_AT   0x8001036C
#define KIG_R2_VBLANK_WORD 0x8C42A308
#define KIG_R2_PENDING     0x8004A308
/* slti $at, $v0, 2 and the branch to the tick without a picture */
#define KIG_R2_CHECK1_AT   0x80010378
#define KIG_R2_CHECK2_AT   0x8001037C
#define KIG_R2_CHECK2_WORD 0x102004C9
/* the loop's wait, and where it goes on after the load */
#define KIG_R2_WAIT        0x800102F0
#define KIG_R2_REENTER     0x80010384
/* the scheduler handing the vertical blank's message to a queue, and the main loop's queue */
#define KIG_R2_RETRACE_AT  0x800020C0
#define KIG_R2_QUEUE       0x8004A168
/* the tick and its two calls */
#define KIG_R2_TICK        0x80011824
#define KIG_R2_TICK1_AT    0x80010628
#define KIG_R2_TICK2_AT    0x800116B4
/* the camera's step and its call where a picture is drawn */
#define KIG_R2_CAMERA      0x8002BA70
#define KIG_R2_CAMERA_AT   0x800108C0
/* the picture's list handed to the RSP */
#define KIG_R2_SEND_AT     0x80011620
/* the branch past the pause's box, the register it tests, its two ways */
#define KIG_R2_BOX_AT      0x80010F18
#define KIG_R2_BOX_WORD    0x51E000F0
#define KIG_R2_BOX_REG     15
#define KIG_R2_BOX_IN      0x80010F20
#define KIG_R2_BOX_OUT     0x800112DC
/* the audio thread's work at a vertical blank and its call */
#define KIG_R2_AUDIO       0x8002AED8
#define KIG_R2_AUDIO_AT    0x8002AE4C
#define KIG_R2_AHEAD       0x80068058
#define KIG_R2_LEAST       0x80068054
#define KIG_R2_AISET       0x800398E0
#define KIG_R2_AUDIO_DONE  0x8002B090
#define KIG_R2_AUDIO_DONE_AT 0x8002AE7C
#define KIG_R2_AUDIO_LAST_AT 0x8002AE38
#define KIG_R2_AUDIO_LAST_WORD 0x02402825
#define KIG_R2_AUDIO_DONE_SLOT 0x8D640004
/* the sounds of the place a fight is at: two calls in the main loop */
#define KIG_R2_SOUND1      0x800285D4
#define KIG_R2_SOUND1_AT   0x80010878
#define KIG_R2_SOUND2      0x800286A0
#define KIG_R2_SOUND2_AT   0x80010C64
/* a sprite decompressed, and its call for a fighter's */
#define KIG_R2_DECODE      0x80030F60
#define KIG_R2_DECODE_AT   0x8001DE74
/* the fighters' sprite buffers taking turns, and its call */
#define KIG_R2_ROTATE      0x8001D0C0
#define KIG_R2_ROTATE_AT   0x80010AA0
/* whose turn, the sprite being decompressed, the sprites' buffers, the spare one, the code trees */
#define KIG_R2_TURN        0x8004E994
#define KIG_R2_SPRITE_INDEX 0x8004E968
#define KIG_R2_SPRITES     0x8004CDC0
#define KIG_R2_SPARE       0x8004E998
#define KIG_R2_TREES0      0x80065B54
#define KIG_R2_TREES1      0x80065B60
#define KIG_R2_COLOURS_AT  0x8001CF9C
#define KIG_R2_LINES_TABLE 0x8004F1B8
/* the inflater's way in (lui $v0, 0x8001 and addiu $v0, its
 * variables; then sw $a0, ($v0)) and its eight variables */
#define KIG_R2_INFLATE      0x80000900
#define KIG_R2_INFLATE_VARS 0x8000BF70
/* the inflater's codes (inflate_codes) and the masks they use */
#define KIG_R2_INFLATE_CODES 0x80000FA0
#define KIG_R2_INFLATE_MASKS 0x80006630
/* the game's data */
#define KIG_R2_PAUSE       0x8004A302
#define KIG_R2_SHOWN       0x8004A348
#define KIG_R2_MESSAGE     0x801D87F0
#define KIG_R2_DERIVE      0x8002B990
#define KIG_R2_VIEW        0x800694A8
/* the fight's code and data */
#define KIG_R2_FIGHT0      0x801AE460
#define KIG_R2_FIGHT1      0x801AE548
#define KIG_R2_FIGHTERS    0x801D34C0
#define KIG_R2_SPARKS      0x801D5DE8

/* Europe: header check words 979B263E F8470004. The main thread's stack is
 * 0x80007E40 to 0x8000BE40; the lowest word of it seen used is 0x8000B070. */
#define KIG_EU_CRC1        0x979B263E
#define KIG_EU_CRC2        0xF8470004
/* the main loop: its load of the pictures still with the RDP */
#define KIG_EU_VBLANK_AT   0x8001034C
#define KIG_EU_VBLANK_WORD 0x8C42A4AC
#define KIG_EU_PENDING     0x8004A4AC
/* slti $at, $v0, 2 and the branch to the tick without a picture */
#define KIG_EU_CHECK1_AT   0x80010354
#define KIG_EU_CHECK2_AT   0x80010358
#define KIG_EU_CHECK2_WORD 0x102004C2
/* the loop's wait, and where it goes on after the load */
#define KIG_EU_WAIT        0x800102D0
#define KIG_EU_REENTER     0x80010360
/* the scheduler handing the vertical blank's message to a queue, and the main loop's queue */
#define KIG_EU_RETRACE_AT  0x800020D8
#define KIG_EU_QUEUE       0x8004A328
/* the tick and its two calls */
#define KIG_EU_TICK        0x800117D0
#define KIG_EU_TICK1_AT    0x80010604
#define KIG_EU_TICK2_AT    0x80011674
/* the camera's step and its call where a picture is drawn */
#define KIG_EU_CAMERA      0x8002BC20
#define KIG_EU_CAMERA_AT   0x80010898
/* the picture's list handed to the RSP */
#define KIG_EU_SEND_AT     0x800115E8
/* the branch past the pause's box, the register it tests, its two ways */
#define KIG_EU_BOX_AT      0x80010EE0
#define KIG_EU_BOX_WORD    0x530000F0
#define KIG_EU_BOX_REG     24
#define KIG_EU_BOX_IN      0x80010EE8
#define KIG_EU_BOX_OUT     0x800112A4
/* the audio thread's work at a vertical blank and its call */
#define KIG_EU_AUDIO       0x8002B084
#define KIG_EU_AUDIO_AT    0x8002AFF8
#define KIG_EU_AHEAD       0x800681F8
#define KIG_EU_LEAST       0x800681F4
#define KIG_EU_AISET       0x80039A50
#define KIG_EU_AUDIO_DONE  0x8002B23C
#define KIG_EU_AUDIO_DONE_AT 0x8002B028
#define KIG_EU_AUDIO_LAST_AT 0x8002AFE4
#define KIG_EU_AUDIO_LAST_WORD 0x02002825
#define KIG_EU_AUDIO_DONE_SLOT 0x8D240004
/* the sounds of the place a fight is at: two calls in the main loop */
#define KIG_EU_SOUND1      0x80028738
#define KIG_EU_SOUND1_AT   0x80010854
#define KIG_EU_SOUND2      0x80028804
#define KIG_EU_SOUND2_AT   0x80010C3C
/* a sprite decompressed, and its call for a fighter's */
#define KIG_EU_DECODE      0x80031110
#define KIG_EU_DECODE_AT   0x8001DE64
/* the fighters' sprite buffers taking turns, and its call */
#define KIG_EU_ROTATE      0x8001D0B0
#define KIG_EU_ROTATE_AT   0x80010A78
/* whose turn, the sprite being decompressed, the sprites' buffers, the spare one, the code trees */
#define KIG_EU_TURN        0x8004EB34
#define KIG_EU_SPRITE_INDEX 0x8004EB08
#define KIG_EU_SPRITES     0x8004CF60
#define KIG_EU_SPARE       0x8004EB38
#define KIG_EU_TREES0      0x80065CF4
#define KIG_EU_TREES1      0x80065D00
#define KIG_EU_COLOURS_AT  0x8001CF8C
#define KIG_EU_LINES_TABLE 0x8004F358
/* the inflater's way in (lui $v0, 0x8001 and addiu $v0, its
 * variables; then sw $a0, ($v0)) and its eight variables */
#define KIG_EU_INFLATE      0x80000900
#define KIG_EU_INFLATE_VARS 0x8000BF90
/* the inflater's codes (inflate_codes) and the masks they use */
#define KIG_EU_INFLATE_CODES 0x80000FA0
#define KIG_EU_INFLATE_MASKS 0x80006640
/* the game's data */
#define KIG_EU_PAUSE       0x8004A4A4
#define KIG_EU_SHOWN       0x8004A4E8
#define KIG_EU_MESSAGE     0x801D8860
#define KIG_EU_DERIVE      0x8002BB40
#define KIG_EU_VIEW        0x80069648
/* the fight's code and data */
#define KIG_EU_FIGHT0      0x801AE460
#define KIG_EU_FIGHT1      0x801AE548
#define KIG_EU_FIGHTERS    0x801D3530
#define KIG_EU_SPARKS      0x801D5E58

#endif
