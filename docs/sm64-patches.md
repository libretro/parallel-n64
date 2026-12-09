# Super Mario 64: Patch Manager

Four options for the USA, Japan, Europe, Japan Shindou Edition and USA
LodgeNet cartridges: Graphics Enhancements (`parallel-n64-patch-sm64-gfx`,
off to begin with), Code Optimizations (`parallel-n64-patch-sm64-code`,
on to begin with), Reduce Audio Latency
(`parallel-n64-patch-sm64-audio`, off to begin with) and Expansion Pak
Enhancements (`parallel-n64-patch-sm64-xpak`, Auto to begin with).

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

### What a load unpacks

A level, the title or a demo unpacks what it loads with `decompress`
(MIO0: a header, words of flags, the bytes stored as they are and the
references back, 3 to 18 bytes from up to 4096 back). The game's routine
is hand-written, in two shapes (USA and Japan; the others reordered), and
makes a byte at a time with a `nop` in most delay slots: about 13
instructions for a byte stored as it is and 7 for each byte of a
reference. A block is about a million instructions.

Code Optimizations makes `decompress`'s first word a jump to
`sm64/sm64_mio0.S` (the word after it, in the jump's delay slot, is one of
the game's loads from the header, which the routine makes again). It
makes the same bytes in the same places and writes nowhere else: a
reference of 4 bytes or more from at least 4 back is copied 4 at a time
with unaligned loads and stores, its last 4 bytes once more over what is
made already; one of 3 bytes, the commonest, with three loads and stores
and no loop; any other shorter one, or one closer than 4, a byte at a
time. A byte stored as it is is loaded while the one before it is
stored, and the delay slots do work. It lies at `0x80000190`, after the general
exception vector, where the boot leaves words of its own that nothing runs
or reads after it; libultra's variables begin at `0x80000300`. It is the
same in every cartridge. The checks are `decompress`'s second word, its
`sub $t1, $a1, $t2` and its `jr $ra`:

| Cartridge | `decompress` | `sub` | `jr $ra` |
|---|---|---|---|
| USA | `0x8027F4E0` | `0x8027F548` | `0x8027F57C` |
| Japan | `0x8027EF30` | `0x8027EF98` | `0x8027EFCC` |
| Europe | `0x8026ED60` | `0x8026EDC4` | `0x8026EDF0` |
| Japan (Shindou) | `0x802772A0` | `0x80277304` | `0x80277330` |
| USA (LodgeNet) | `0x80272B10` | `0x80272B74` | `0x80272BA0` |

With Expansion Pak Enhancements the segments not kept yet are unpacked by
it too.

### The matrix routines (USA and Japan)

These two cartridges were built without optimisation. In `math_util.c`
(at the same addresses in both) every value goes through the stack and
every index is worked out again; `mtxf_mul` makes its matrix on the
stack and calls `mtxf_copy` to copy it out. Drawing a frame calls
`mtxf_mul`, `mtxf_copy`, `mtxf_scale_vec3f` and `mtxf_to_mtx` for every
object and every piece of a level: in Castle Grounds about 18% of the
CPU's instructions. `mtxf_rotate_xyz_and_translate` and `mtxf_billboard`
take another 2.5%. The other three cartridges were built with
optimisation and are left as they are.

Code Optimizations makes each one's second word a jump to its version in
`sm64/sm64_math.S`. The first word, which lowers `$sp`, stays the game's,
and so does the third, run in the jump's delay slot (a move, a set, or a
store of `$a0` into the caller's frame, as the game does); each version
gives the frame back as it returns. A thread stopped anywhere in the
game's routine when the word changes goes on in the game's routine.

| Routine | Address | Second word | Checks (first and third words, `jr $ra`) |
|---|---|---|---|
| `mtxf_copy` | `0x80378E68` | `move $a3, $a0` | `0x80378E68`, `0x80378E70`, `0x80378EAC` |
| `mtxf_mul` | `0x80379F60` | `sw $ra, 52($sp)` | `0x80379F60`, `0x80379F68`, `0x8037A294` |
| `mtxf_scale_vec3f` | `0x8037A29C` | `move $a3, $zero` | `0x8037A29C`, `0x8037A2A4`, `0x8037A340` |
| `mtxf_to_mtx` | `0x8037A434` | `move $a3, $a0` | `0x8037A434`, `0x8037A43C`, `0x8037A4B0` |
| `mtxf_rotate_xyz_and_translate` | `0x803795F0` | `lhu $t6, 0($a2)` | `0x803795F0`, `0x803795F8`, `0x80379790` |
| `mtxf_billboard` | `0x80379798` | `sra $a3, $a3, 16` | `0x80379798`, `0x803797A0`, `0x80379908` |

`mtxf_billboard` has no frame: its first word, kept, shifts the angle in `$a3` up
by 16, and its version starts by shifting it back down, as the second
word did; its third word (`andi $t6, $a3, 0xffff`) is not read.

Each version does the same floating-point operations on the same
operands in the same order as the game's, so every result is rounded the
same way. `mtxf_mul` writes its matrix straight to the destination: b's
first three rows are in registers before anything is written, and each
row of a is read before that row is written, so a destination that is a
or b comes out as the game's does. It saves `$f20` to `$f26` where the
game does. `mtxf_billboard` writes the rotation before it reads the
matrix and the position, as the game's does, so a destination that is
the matrix comes out the same too. The code lies at `0x80378000`
(`sm64_math.ld`), below
`math_util.c`, in memory the game leaves empty from `0x803673CC` in the
USA cartridge and `0x8036605C` in Japan's: nothing writes there, by the
CPU or by DMA, through the attract cycle (9000
frames) of either cartridge or 3000 frames of Castle Grounds.

### The drawing routines (USA and Japan)

Drawing a frame walks the scene's graph: `geo_process_node_and_siblings`
runs the routine for each node's type, `geo_process_object` places each
object (its matrix from its position, angle and scale, the check whether
it is in view, its display list's matrix) and `obj_is_in_view` does that
check. Built without optimisation, they keep every local on the stack
and load every global again where it is used: in Castle Grounds about
17% of the CPU's instructions, with the rotation, product and scaling
that `geo_process_object` calls.

Code Optimizations makes each one's second word a jump to its version in
`sm64/sm64_draw.S`, the first and third words the game's as with the
matrix routines. These routines are at other addresses in the two
cartridges, and so are the globals they use and the routines they call
(`sm64_versions.h`), so the code is built for each:

| Routine | USA | Japan | Third word |
|---|---|---|---|
| `geo_process_node_and_siblings` | `0x8027DEA8` | `0x8027D8F8` | `sw $a0, 48($sp)` |
| `geo_process_object` | `0x8027D6FC` | `0x8027D14C` | `sw $a0, 112($sp)` |
| `obj_is_in_view` | `0x8027D518` | `0x8027CF68` | `andi $t7, $t6, 0x10` (its result unused) |
| `geo_process_animated_part` | `0x8027CA70` | `0x8027C4C0` | `sw $a0, 128($sp)` |
| `geo_append_display_list` | `0x8027B904` | `0x8027B354` | `sw $a0, 32($sp)` |
| `geo_process_master_list_sub` | `0x8027B6C0` | `0x8027B110` | `andi $t7, $t6, 8` (its result unused) |
| `alloc_display_list` | `0x80278F2C` | `0x8027897C` | `addiu $a0, $a0, 7` (its version goes on from it) |

The checks are the first and third words and the `jr $ra`. Each version
makes the same calls with the same arguments in the same order, writes
the same globals and fields, and does the same floating-point operations
on the same operands in the same order; the globals are read again after
each call, as the game reads them. `geo_process_node_and_siblings` looks
up each type's routine in a table of its own instead of jumping into the
game's switch. For an object that is neither thrown nor a billboard,
`geo_process_object` does the work of `mtxf_rotate_zxy_and_translate`,
`mtxf_mul` and `mtxf_scale_vec3f` in one pass: the rotation stays in
registers instead of going through a matrix on the stack, and each
product is scaled before it is stored instead of being stored, read back
and stored again. `geo_process_animated_part`, which places each part of
an animated model (Mario's limbs, for one), likewise does the work of
`mtxf_rotate_xyz_and_translate` and `mtxf_mul` in one pass.
`geo_process_master_list_sub`, which writes the display list's matrix
and display list commands for every node, calls nothing, so it keeps
`gDisplayListHead` in a register and stores it once at the end. The code
lies at `0x80376C00`, below the matrix routines, in the same empty
memory.

### The object update (USA and Japan)

`cur_obj_update` (`behavior_script.c`, `0x80385C00` in both cartridges)
runs for every object every frame: its distance and angle to Mario, its
behaviour script, its timer, what its flags ask for and whether it is
drawn. Built without optimisation, it keeps its locals on the stack and
loads `gCurrentObject` again for every field: in Castle Grounds about 6%
of the CPU's instructions, the routine's own.

Code Optimizations makes its second word a jump to its version in
`sm64/sm64_update.S` at `0x80376800`, built for each cartridge as what it
uses and calls is at other addresses (`sm64_versions.h`). The first word
lowers `$sp`, the third (`lui $t6, 0x8036`, run in the delay slot) is not
read; the checks are those two and the `jr $ra` at `0x80385F80`. The same
calls with the same arguments in the same order and the same writes:
`gCurrentObject` and `gCurBhvCommand` are read again after each call,
`objFlags` is the low half of `oFlags` read where the game reads it, and
the distance the end compares is the one stored to `oDistanceToMario`,
read back.

## Measured

Every cartridge, 9000 frames from power on (title, Mario's head, the
attract demos), off against on. What memory and the pictures hold for a
given step of the game is not the point of difference: the time is. With
the emulator's timing a frame of the game sometimes takes longer than its
two vertical blanks and the next one starts late. Without the loops
fewer frames start late: in the USA cartridge the game's count of its own
frames (`0x8032D5D4`) is 1054 against 1032 after 2400 vertical blanks and
2498 against 2432 after 5500 with the cache routines alone, and 1059
and 2509 with the unpacker as well (4181 against 4029 after 9000). So the
same demos are reached sooner and
the pictures at a given vertical blank are not the ones of the option
off; the title's Mario head, which moves by the time that passes, moves
differently.

The unpacker: a build that, at every return from `decompress`, unpacks
the block again with a reference decoder on the host and compares, and
checks that the 16 bytes after it are as they were: every block the same
and nothing after one touched, on each cartridge from power on through
the title, the file select and the castle (4000 frames, 14 to 21 blocks),
and on the USA cartridge through the attract cycle with and without
Expansion Pak Enhancements (9000 frames, 27 and 20 blocks). Unpacking
the first 18 blocks of the USA cartridge from power on takes 9.45 million
instructions against the game's 19.20 million.

The matrix routines: the game's own (taken from memory) and these were
run side by side under `qemu-mips` on 400,000 sets of inputs (ordinary
values, any bit patterns including NaNs and infinities, signed zeros,
any angles), `mtxf_mul` also with the destination being a and being b
and `mtxf_billboard` with the destination being the matrix: every
output byte the same, and `$f20` to `$f30` kept. In Castle Grounds
`mtxf_rotate_xyz_and_translate` and `mtxf_billboard` take 2.8 million
instructions against 5.3 million, 1.2% fewer for the CPU in all. From a savestate in Castle
Grounds, 2000 frames with the option off and on give the same picture
every frame; the four routines take 17.5 million instructions against
the game's 47.2 million, and the CPU's instructions in all are 11%
fewer.

The drawing routines: from the same savestate the same picture every
frame with the option off and on (2000 frames), and the same from one of
the Japanese cartridge; and from savestates in the attract demos (the
Bowser fight, where Mario holds and throws Bowser) the same pictures
until the Mario head comes back, whose sparkles depend on the time the
CPU takes. Memory after 2000 frames differs from the run without these
three only in the threads' stacks, in a timer and in the patch's own
words. In Castle Grounds the routines, with the rotation, product and
scaling, take 26.3 million instructions against 38.9 million, 5.6% fewer
for the CPU in all (on top of the matrix routines).

The object update: the same pictures every frame from both Castle Grounds
savestates, and from the Bowser fight until the Mario head. In Castle
Grounds it takes 8.0 million instructions against 12.7 million, 2.2%
fewer for the CPU in all. Every object in memory is the same after 2000
frames. The sound comes out slightly different (two samples fewer in all,
the first difference after four seconds): how many samples the game makes
each frame depends on how much room the audio interface has left when the
audio thread runs, and so on how long the CPU took before it.

`geo_process_animated_part`, `geo_append_display_list`,
`geo_process_master_list_sub` and `alloc_display_list`: the same pictures
every frame from both Castle Grounds savestates and from the Bowser fight
until the Mario head; every object in memory the same. The CPU's
instructions in Castle Grounds are 1.8% fewer in all.

Not tested on hardware.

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

# Expansion Pak Enhancements

## What the game does

A level, the title or a demo loads its data from the cartridge with
`dma_read` and unpacks what is packed (MIO0) with `decompress`, into the
4 MiB every console has. Going back to a level it has left, it reads and
unpacks the same data again. With the Pak enabled, the game writes
nothing above 4 MiB but the boot's size test (`0x80400000`,
`0x80600000`).

## The patch

Two calls are sent to code of the patch's at `0x80401100`, after the
game's own: the `dma_read` that reads a packed block, which notes the
cartridge range read and where it went, and the `decompress` of that
block, which looks for the range and the unpacked size among what it
kept. Found, the unpacked data is copied from the store (`0x80410000` up
to 8 MiB); not found, the game's `decompress` runs and what it made is
kept, the oldest given up when the store or the list (128) is full. The
cartridge is read as before, so the data in memory is the game's.

| Cartridge | `dma_read` | `decompress` | Calls sent |
|---|---|---|---|
| USA | `0x80278504` | `0x8027F4E0` | `0x8027883C`, `0x80278918`, `0x80278868`, `0x80278928` |
| Japan | `0x80277F54` | `0x8027EF30` | `0x8027828C`, `0x80278368`, `0x802782B8`, `0x80278378` |
| Europe | `0x80269758` | `0x8026ED60` | `0x802699E4`, `0x80269A78`, `0x80269A08`, `0x80269A88` |
| Japan (Shindou) | `0x80271CB8` | `0x802772A0` | `0x80271F44`, `0x80271FD8`, `0x80271F68`, `0x80271FE8` |
| USA (LodgeNet) | `0x8026D568` | `0x80272B10` | `0x8026D7F4`, `0x8026D888`, `0x8026D818`, `0x8026D898` |

The option is Auto (on when the Pak is enabled) or OFF; without the Pak
the patch is out. It does not need Code Optimizations.

## Measured

- A build that, at every block found, also runs the game's `decompress`
  over the copy and compares: each cartridge from power on through the
  attract cycle (9000 frames), 4 to 10 blocks found, none different.
- A `decompress` is about 1.1 million instructions, some 12 ms of the
  console's CPU; a block found saves that, on a load the game shows a
  black screen for. Small: a load is shorter by under a frame per block.

Not tested on hardware.
