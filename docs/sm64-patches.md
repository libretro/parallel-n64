# Super Mario 64: Patch Manager

Three options for the USA, Japan, Europe, Japan Shindou Edition and USA
LodgeNet cartridges: Graphics Enhancements (`parallel-n64-patch-sm64-gfx`,
off to begin with) and Code Optimizations (`parallel-n64-patch-sm64-code`,
on to begin with) and Reduce Audio Latency
(`parallel-n64-patch-sm64-audio`, off to begin with).

# Graphics Enhancements

## What the game does

A model, or a piece of a level, can be put in the scene's graph under
level-of-detail nodes (`GEO_RENDER_RANGE(min, max)` in the decompilation).
When the graph is drawn, `geo_process_level_of_detail` reads the distance
to the camera from the matrix the node is drawn with (the negated whole
part of its Z translation) and draws what is below the node only while
that distance lies in `[min, max)`.

The game has 64 such nodes. Most come in pairs: a detailed version near
the camera (`-2048, 600` to `-2048, 5000`) and a simpler one beyond
(`600, 1600` up to `5000, 32767`). Mario has three. Cool, Cool Mountain
and Tall, Tall Mountain put pieces of the level under a node with one
range and no far version: those pieces are left out past a distance.

## The patch

One word. The negation of the distance becomes a 0, so every node draws
as it does for the camera right beside it:

| Cartridge | Address | Game's word | Patched |
|---|---|---|---|
| USA | `0x8027BE20` | `negu $t1, $t0` | `move $t1, $zero` |
| Japan | `0x8027B870` | `negu $t1, $t0` | `move $t1, $zero` |
| Europe | `0x8026C180` | `negu $v1, $v1` | `move $v1, $zero` |
| Japan (Shindou) | `0x802746BC` | `negu $v1, $v1` | `move $v1, $zero` |
| USA (LodgeNet) | `0x8026FF34` | `negu $v1, $v1` | `move $v1, $zero` |

USA and Japan were built without optimisation, the others with it, so
the checks (the load of the distance before the word and the word after
it) are of two shapes. Every range of the game contains 0 or is the far
version of one that does, so nothing goes from the picture: models are
always their detailed version and the single-range pieces of a level are
drawn at any distance.

## Measured

USA, the attract demos (Bowser in the Dark World, Whomp's Fortress and the
ones after), 9000 frames from power on, option off against on:

- Mario's action and position are the same at frames 2400, 5500 and 6700,
  in both levels.
- Pictures differ where Mario is drawn with his detailed model instead of
  a simpler one: some hundred to a few thousand pixels of a 640x240
  picture.
- More is drawn, so a frame takes the console longer. By frame 8400 the
  game's count at 0x8032D5D4 (written by its vertical blank handling) was
  6 apart, and the attract sequence reached the title's Mario head at
  other moments, so its sparkles differ there. From the same savestate of
  the title the pictures are identical, off and on.

More geometry is drawn, so the RSP and RDP have more to do than with the
option off. Not measured on hardware.

# Code Optimizations

## What the game does

Before the RSP or a DMA reads or writes memory the game cleans the CPU's
data cache, every frame: the whole of it (`osWritebackDCacheAll`, a loop
of 512 `cache` instructions) and ranges of it (`osInvalDCache`,
`osWritebackDCache`). The emulated CPU has no data cache: a `cache`
instruction does nothing (`mips_instructions.def`). The loops are time
and nothing else: about 2,600 of the 110,000 instructions of a frame in
Castle Grounds.

## The patch

Each routine returns at its first word (`jr $ra`; the word after it,
run in the delay slot, is a `nop` or sets a scratch register):

| Cartridge | osWritebackDCacheAll | osInvalDCache | osWritebackDCache |
|---|---|---|---|
| USA | `0x80322F40` | `0x803243B0` | `0x80325D20` |
| Japan | `0x80322010` | `0x80323480` | `0x80324DF0` |
| Europe | `0x802EF610` | `0x802F1120` | `0x802F41F0` |
| Japan (Shindou) | `0x80301390` | `0x80303690` | `0x80306740` |
| USA (LodgeNet) | `0x802F71E0` | `0x802F8750` | `0x802FA0C0` |

The checks are the next words of each routine, the same in every
cartridge.

## Measured

Every cartridge, 9000 frames from power on (title, Mario's head, the
attract demos), off against on. What memory and the pictures hold for a
given step of the game is not the point of difference: the time is. With
the emulator's timing a frame of the game sometimes takes longer than its
two vertical blanks and the next one starts late. Without the loops
fewer frames start late: in the USA cartridge the game's count of its own
frames (`0x8032D5D4`) is 1054 against 1032 after 2400 vertical blanks and
2498 against 2432 after 5500. So the same demos are reached sooner and
the pictures at a given vertical blank are not the ones of the option
off; the title's Mario head, which moves by the time that passes, moves
differently. Not tested on hardware.

# Reduce Audio Latency

## What the game does

Each frame the audio thread (`create_next_audio_frame_task`) makes the
RSP's work for one buffer of sound, of the frame's length, and hands the
console's audio output (the AI) the buffer made two frames before: one
frame for the task to reach the RSP at a vertical blank, one for the RSP
to finish it. The buffers are three, and the index of the one handed
over is worked out as (this frame's + 1) mod 3. The AI is one buffer
deep: when the game hands it a buffer, one is playing (measured at every
hand-over, USA and Killer Instinct Gold alike).

## The patch

The emulated RSP runs a task as it is started, so the buffer a frame's
task makes is there at the vertical blank that starts it, a frame before
the game hands it over. The index becomes (this frame's + 2) mod 3: the
buffer of the frame before.

| Cartridge | Address | Game's word | Patched |
|---|---|---|---|
| USA | `0x8031E828` | `addiu $t4, $t8, 1` | `addiu $t4, $t8, 2` |
| Japan | `0x8031D994` | `addiu $t4, $t8, 1` | `addiu $t4, $t8, 2` |
| Europe | `0x802ED88C` | `addiu $t9, $t7, 1` | `addiu $t9, $t7, 2` |
| Japan (Shindou) | `0x802F5B64` | `addiu $t3, $t9, 1` | `addiu $t3, $t9, 2` |
| USA (LodgeNet) | `0x802F2B08` | `addiu $t4, $t8, 1` | `addiu $t4, $t8, 2` |

## Measured

- Each cartridge, 1800 frames from power on, the sound with the option
  off against on: the same sound a frame sooner (544 samples at 32 kHz,
  16.5 ms; Europe 640, a frame at 50). The game sizes each buffer by what
  the AI still has to play, so the buffers' sizes come in another order
  and notes start up to 32 samples (1 ms) from where they did: in 1024
  sample windows the median correlation is 0.99.
- A buffer handed over before the RSP made it this time round would be
  the one it made three frames before. The trace build stamps every write
  the RSP makes to memory and every hand-over: no buffer was handed over
  without having been made since it was last handed over, in Castle
  Grounds (900 frames, interpreter and recompiler) or from power on
  (1800 frames).
- Handing over the buffer of this very frame (+3) is not the game's sound
  (5% of samples as they were): the RSP has not made it yet.

What the frontend buffers comes after this and is its own setting. Not
tested on hardware.
