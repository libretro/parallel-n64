# Killer Instinct Gold - FPS Unlock

Patch Manager > FPS Unlock: OFF, 60fps, 90fps, 120fps (50fps, 75fps and
100fps on the European cartridge, whose console runs at 50). The code is
`libretro/patch_manager/kigold/`; the words that lead into it are in
`libretro/patch_manager/patch_manager.c`.

| cartridge | header check words |
|---|---|
| USA, 1.0 | 9E8FE2BA 8B270770 |
| USA, 1.1 | 9E8FCDFA 49F5652B |
| USA, 1.2 | F908CA4C 36464327 |
| Europe | 979B263E F8470004 |

The four have the same code at other addresses, and in 1.2 one branch
tests another register; `kigold/kig_versions.h` has each one's places and
the patch's code is built for each. The addresses below are the USA 1.0
cartridge's.

## How the game keeps time

The game runs at 60 everywhere: the title, the menus and the fights. Its
main loop (0x80010298, in the code inflated to 0x8000F960 at start) waits
on a queue (0x8004A298) for two kinds of message: a vertical blank, and a
picture the RDP has finished. At a vertical blank it goes through once:

| | |
|---|---|
| 0x80010308 | the pictures still with the RDP (0x8004A414). With two out it runs the tick and draws nothing (0x80011620): the game's own frame skip, taken when the CPU had no time left |
| 0x800105C0 | the tick (0x8001178C): reads the pads, handles Start, calls 0x801AE454 - the fight's tick while the fight's code is inflated there, the menus' while theirs is - and copies where the two fighters are to what the renderer goes by (0x8004A450, 0x30 bytes each) |
| 0x80010854 | the camera's step (0x8002BBD0) from those two, into ten floats at 0x800695B8 |
| after it | the picture, drawn from all of that |

Paused (the flag at 0x8004A40C), it goes through without the tick and
without the camera's step and draws the same picture again, with a box
over it (0x80010E9C).

Nothing scales: the fight (0x801AD900 on, hand-written) adds whole
velocities to positions and counts its animations and input windows in
ticks. Its random numbers mix in the CPU's Count register (0x801B6538).

## What the option does

Every setting gives the CPU twice the time between two vertical blanks
(three times at 90, where some vertical blanks have the loop go through
twice: see 4).
The tick and its picture fit, and the frame skip is never taken: in
practice mode 11 ticks of 303 went without a picture, with the option
none.

At 90 and 120 the console's vertical blank runs at that rate, and six
places of the game are pointed at the patch's code (the four above,
0x800115A4 where the picture's list is handed to the RSP, and 0x800020D8
in the game's scheduler):

1. A tick is due at 60 of the vertical blanks a second (two of three at
   90, every second at 120). The scheduler (the loop at 0x80001FBC) hands
   the vertical blank's message to three queues, the main loop's
   (0x8004A298) first; the patch has it hand that queue the message only
   at the vertical blanks a tick is due at. Every loop that takes the
   message from that queue then runs as often as it ever did: the main
   loop, and the loops the menus have of their own (the character select
   reads the queue at 0x801ACB4C and never comes by the main loop). The
   game's ticks, the pads they read and all they count are the game's
   own. From a fight the main loop asks for the vertical blank between
   as well, each time it has run a tick.
2. A tick's own picture is the game's: what the tick left, drawn at the
   vertical blank the tick ran at. Nothing is shown later than the game
   shows it.
3. At a vertical blank between two ticks of a fight, the loop goes through
   as it does paused, without the box, and draws a picture of its own,
   with everything put ahead of where the last tick left it by as much of
   that tick's own step as the time since (half a step at 120, two thirds
   at 90): the fight's things (41 of 0x100 bytes from 0x801D3430, the two
   fighters first, what is thrown after them), the sparks of a hit and of
   a thing's trail (200 of 0x1C bytes from 0x801D5D58), the weather's
   flakes (200 of 12 bytes from 0x801D7490: where one is, down the screen
   in the upper half of a word and across in the lower) and the camera.
   Where each stood before the tick is kept for that, and where the
   camera was before its step. A thing that is new, or moved further than
   a walk or a throw goes in a tick, is drawn where it is; a fighter on
   the ground (height 0) stays on it, and one coming down stops at it.
   The camera's ten floats are two halves of five: the second is the
   first with the screen's shake on it (a hit jolts the fourth of them,
   and holds it for four ticks). A shake jumps and is on its way nowhere,
   so the second half goes ahead as the first does, and by its own step
   away from the first only as far as the tick before stepped away the
   same way: put ahead whole, each jolt went half as far again for one
   picture and came back.
   The next vertical blank puts back where each thing stands and where
   on the screen the picture had it, before anything else runs - unless
   the fighters are no longer as they were put: the game begins the next
   fight from the loop, between two vertical blanks, and what was kept is
   then of a fight that is over. Outside a fight, and while the game is really paused, the loop
   goes back to its wait and the picture stays.
4. At 90 the ticks cannot fall evenly: every other one runs a third of
   its time after it was due, the vertical blank before it being too
   early. So that things move as far from each picture to the next, that
   tick's picture is put ahead by a third of the step too. The fight
   reads at its next tick where on the screen the tick's own picture had
   each thing (0x68 to 0x70 of it), so the loop first goes through once
   as the game's own; that list is dropped, everything is put ahead, and
   the loop goes through again as it does paused for the list that is
   handed over. A picture put ahead leaves those places as the game's own
   picture had them: they are put back with the rest.

So fighters, thrown things, sparks, the weather and the camera move at
every vertical blank, and a tick's last position is shown when the game
shows it. What is put ahead is where a thing would be if it went on as in
its last tick: a thing that stops or turns is shown up to half a step
(two thirds at 90) past where it stopped for one vertical blank, and is
back at the next. The simulation is not stepped faster; a fighter's
picture still changes at most 60 times a second, as it was drawn.

A walking fighter's place on the screen from one picture to the next, in
65536ths of a pixel: 33645, 33564, 33418, 33379, 33212 at 120 and 43691,
43518, 43448, 43327, 43205 at 90.

The patch's code and what it keeps are in the lower half of the main
thread's stack: 0x80007E40 to 0x8000A4C0 of 0x80007E30 to 0x8000BE30
(16 bytes lower on 1.2 and higher on the European cartridge): what the
core clears from 0x80007E40, the code in 0x80008000 to 0x80008FFF with
nothing else in those 4 KiB (the recompiler makes code again when its
4 KiB are written to), and the rest of what is kept from 0x80009000. The lowest
word of it the game is seen to use is 0x8000B060, reached while it
starts; a savestate from the end of a long match shows the same.

## The sound

The game's audio thread has the vertical blank's message too, and at each
does its work (0x8002B034, called at 0x8002AFA8): it hands the DAC what
the call before made, asks the DAC how much it has left (AI_LEN), and makes
what brings that up to what it keeps ahead (0x80068168, 368 frames; never
less than the 352 at 0x80068164). How much sound comes out goes by the DAC
alone, so it is the same at any rate of the vertical blank. What the game
steps of its music and sound it steps once a call, though, so at 120 calls
a second all of that ran twice as fast as the samples it went into. The
option has the call made at 60 of the vertical blanks a second (50 on the
European cartridge), counted apart from the main loop's ticks.

The main loop's own two calls for the sounds of the place a fight is at
(0x80028708 at 0x80010810 and 0x800287D4 at 0x80010BF8) count the times the
loop goes through, and are left out where it goes through for a picture
between two ticks.

## What a tick asks the picture for

The fight's tick asks the next picture for a message - "READY" and the
like - by a word (0x801D8760: where on the screen, nonzero; which one
follows it). The picture's code draws it (0x800269AC) and, where the game
is not paused, takes the word back (0x800257E4), so that it is drawn for
as long as the ticks go on asking. A picture between two ticks has no tick
before it and found the word taken back: the message was in every other
picture and looked dim. The second of the two calls above lies between
the fight's tick and the picture's code. There the word the tick left is
kept, and a picture between two ticks is given it again; the next
vertical blank takes it back as the game would have.

A call that finds the DAC run dry would leave it running dry at every
call after: asked right after it took a whole call's worth, the DAC has
that much left, the game makes its least, and that is less than the time
to the next call. Changing the pace under the game is enough to start it.
Such a call keeps 320 frames more ahead that once, which is as much as
the game's buffers have room for.

In the core, what was under way when the pace changes is kept as long as
it was going to be outside the machine: the field (vi_set_pace) and the
DAC's transfers (ai_keep_pace), also for a savestate made at another
setting. The silence the DAC clocks out with nothing to play is handed
to the frontend as long as it was (ai_hand_over_idle), not a field of it
for each frame that ends with nothing in flight.

## Code Optimizations: a sprite decompressed once

A fighter is drawn from a sprite the game decompresses into a buffer
(0x800310C0, with 0x80032600 and 0x80032670 reading its codes a bit at a
time): in a fight that is 66 of every 100 instructions the CPU runs. It is
done for one fighter at each picture, the two taking turns (the byte at
0x8004EAA4, flipped once a picture), whether or not the fighter shows
another sprite than at its last turn. A fighter stands in one sprite for
some five ticks, so most of that work makes what is there already. (It
also means a fighter's sprite changes 30 times a second at most in the
game as it is; with two pictures a tick, at 90 and 120, each has a turn
every tick.)

There are three buffers for the two fighters. At its turn a fighter is
given the spare one (0x8001D080, called at 0x80010A34, changes the
fighter's entry at 0x8004CED0 + 0x1C * fighter and the spare at 0x8004EAA8
round), its colours are copied to the page the game maps at address 0
(0x803A4000), and the sprite is decompressed (the call at 0x8001DE34).

kig_sprites.c is called in place of both calls. It leaves the
decompression out where the stream, the 256 colours and the two code trees
(0x80065C64, 0x80065C70) are those of the fighter's last one and the
buffer it gave up a moment ago is the one made from them: the fighter is
given that buffer back, and the spare stays spare. Nothing is copied. A
turn whose sprite came by another of the game's decoders, or by none, is
followed by a decompression whatever comes next, and so is anything
outside a fight.

This is a part of its own in the Patch Manager, of two patches: Code
Optimizations (on to begin with) and FPS Unlock at every setting. With
both on it is in the game once.

What is the same and what is not, measured on the interpreter with the
game's use of the Count register for its random numbers held still (it
reads Count, and less work changes when):

- The fight's memory after 600 frames of a scripted fight with moves is
  word for word the same with and without it.
- The sprite in a buffer is byte for byte what the decoder makes.
- The decoder does not write every texel of a buffer: some at the end of
  a line and the lines after the sprite's last keep what an earlier sprite
  left, and the RDP's filter reads a texel of that at the sprite's edge.
  Which earlier sprite depends on which buffer, in the game as here. So a
  few pixels at a fighter's edge come out a little different: over 300
  frames on each cartridge 26, 2, 6 and 3 pictures differ (1.0, 1.1, 1.2,
  Europe), by 12 pixels at most in a box of 7 by 2, the largest difference
  64 of 765 summed over red, green and blue; over the 600-frame fight on
  1.0, 6 pictures, 12 pixels at most.
- Instructions run for a vertical blank in that test, with it and without:
  212920 and 309792 (1.0), 214995 and 305422 (1.1), 260948 and 347976
  (1.2), 253750 and 352464 (Europe).

- Pictures the game draws at its own rate in 601 vertical blanks, with it
  and without: 593 and 581 standing in practice mode on 1.0, 503 and 407
  on the snow stage on 1.2.

Savestates made with either setting load with the other, and both options
were switched nine times in a fight; the game went on each time (on the
recompiler).

## Code Optimizations: the data cache left alone

The game writes back and invalidates the CPU's data cache before the RSP
and the DMA use memory: the whole cache with libultra's
osWritebackDCacheAll (512 turns of a loop, about twice a frame) and ranges
with osInvalDCache and osWritebackDCache. The emulated CPU has no data
cache and runs a cache instruction as nothing, so the three only take
time. A second part of Code Optimizations (and of FPS Unlock) has each
return at its first word (`jr $ra`; the word after it, in the delay slot,
only sets a register the routine would have clobbered anyway).

| Cartridge | osWritebackDCacheAll | osInvalDCache | osWritebackDCache |
|---|---|---|---|
| USA 1.0 | `0x80036DC0` | `0x80002CA0` | `0x80004610` |
| USA 1.1 | `0x80036E20` | `0x80002CA0` | `0x80004610` |
| USA 1.2 | `0x80036CA0` | `0x80002CA0` | `0x80004610` |
| Europe | `0x80036E10` | `0x80002CA0` | `0x80004610` |

The first is in the code the game inflates; the checks are the routines'
next words.

Measured (USA 1.0, from the instruction profile of the stock code, 300
frames): the three cost about 2,840 instructions a vertical blank in a
fight (1.1% of 265,000) and 3,110 in the menus (2.9% of 105,000); with the
part in, 2 a call.

Pictures, 600 frames from a state, the build before against this one, both
with Code Optimizations on:

- The menus: identical, on the recompiler and the interpreter.
- A fight: different from the second frame. The fight seeds its random
  numbers from the CPU's Count register, and the game leaves a tick's
  picture out when the CPU has no time left, so any change in the CPU's
  work changes what follows (the sprite part does the same). With both
  taken away - the fight's two Count reads made 0 and FPS Unlock at 60,
  where every tick is drawn - the 600 pictures are identical.

## Code Optimizations: the inflater's codes read faster

What the game loads from the cartridge is deflated (gzip's inflate,
Rare's, without the window: what it makes goes straight where it was
asked for). 0x80000900 inflates a stream block by block, and each
block's codes are read by inflate_codes at 0x80000FA0: most of a fight's
load is spent there. It keeps where it reads and how far it has read in
memory, and loads them again for each byte it reads and each byte it
writes. A third part of Code Optimizations (and of FPS Unlock, and of
Expansion Pak Enhancements) makes its first two words a jump to
`kigold/kig_inflate.c` and a nop, and that reads the codes with those
kept in registers: the same bytes read at the same points, the same
bytes made, and the variables (how far it read, how much it made, the
bits read and not used and how many) left as the game's leaves them.
It lies after the sprites' code, below the stack (0x8000A780).

| Cartridge | inflate_codes | its variables | its masks |
|---|---|---|---|
| USA 1.0, 1.1 | `0x80000FA0` | `0x8000BF80` | `0x80006630` |
| USA 1.2 | `0x80000FA0` | `0x8000BF70` | `0x80006630` |
| Europe | `0x80000FA0` | `0x8000BF90` | `0x80006640` |

Checked block by block: a build that reads each block with both, the
game's after this one from the same variables, and compares what they
made and left, found them the same at every block (179 to 189 on each
cartridge, from power on through two fights, the screens between and
their loads, 12000 frames, and 51 through a Team Elimination match's
first two fighters).

Measured, USA 1.0, from the screen before a Team Elimination match's
fight (`te/sel.st`): the codes' instructions over the load 9.6 million
against 7.5 million, and the fight's load, the frames without a picture,
74 against 63.

## Code Optimizations: the cartridge read without waiting for a vertical blank

The boot code's read of a long run of the cartridge (0x800007B4, the
same place on every cartridge: source, destination, length) reads it 80
KiB (0x14000 bytes) at a time, and before each part waits on its own
queue for the scheduler's vertical blank message (it first empties the
queue, then takes one, and reads a part only if the message is a
vertical blank's, type 1). Each part is then a DMA through the PI
manager, waited for. A fight's load reads the two fighters' sprites so:
about 1.5 MiB, 20 parts, 20 vertical blanks at the end of the load with
nothing else to do. The boot and the screens between read with it too.

The wait was the bus's: on the console 80 KiB take about as long as a
picture to come from the cartridge, and the audio thread's own reads (2
KiB at a time, through the same PI manager) get in between the parts. In
the emulator a DMA is done long before a vertical blank. A fourth part
of Code Optimizations (and of FPS Unlock) writes a nop over the wait
(`jal osRecvMesg`, at +0xA0) and makes the message's type a 1 (`lh $t7,
($t6)` at +0xB4 becomes `addiu $t7, $zero, 1`): the parts follow each
other at once, each still a DMA the read waits for, and the audio
thread's reads still get in between them. The queue fills with
vertical blanks the read no longer takes; the scheduler gives up on a
full queue without waiting. Checked, besides the words written: the
function's first word, `lui $s7, 0x8001` before the queue's address
(which differs by cartridge), the part's size and the call of
osPiStartDma.

Checked: from the screen before a fight (USA 1.0, the interpreter), the
sound made is the same sample for sample up to the frame the shorter load
ends (no gap in it with either, and the AI no more often dry than
before), and the
memory the sprites are read into is the same after it. The fight comes
in that much earlier: the game's own sequence after a load (READY and
what follows) begins the same number of frames after the load's last
frame as before. The camera's sweep before READY is timed from before
the load, so more of it is seen. A fight between the computer's fighters
then goes its own way, as with any change of timing: the game reads
Count.

## With paraLLEl-RDP's asynchronous mode

In that mode the RDP's work is finished on the GPU some time after the
game is told it is done, and what it draws is written back to the
console's memory then. The game uses parts of the memory its pictures
are drawn in for other things between pictures: what is inflated is read
in at `0x802D4000` and its tables built at `0x803A2000`, both in picture
memory. Reads from the cartridge into memory the GPU is still to write
wait for it already (the rest of the time nothing waits). A check over
the attract cycle, fights and the team mode, which compared each picture
when last drawn with the memory under it later, also found 30 bytes at
`0x803A4000` written by the CPU in the frame after the picture was drawn,
when a fighter is changed. So for this game alone, every frame begins by
waiting for the GPU to finish the frame before (the core knows the game
by its cartridge, whatever the options). Other games keep the overlap.
The same check found nothing in Super Mario 64 or Mario Kart 64; in
Ocarina of Time some 50 bytes of the depth buffer about every 220
frames, which is left as it is.

The wait could not be timed here: on a software GPU the run-to-run
spread is larger than any difference.

## Not in between yet

The bars and what else the game draws flat on the screen move at each
tick, 60 a second, also at 90 and 120. The menus and the character select
run and draw 60 times a second at every setting, each picture shown for
two vertical blanks (or one and two).

## Savestates from another build

A savestate holds the game's memory, the patch's code and the jumps into
it among it. One made by another build of the core has that build's code
and jumps to where its entries were. The Patch Manager gives back to the
game any word a part replaces that is a jump into the memory the patches
lie in (0x80007E40 to 0x8000B000) but not this build's, and the part
then goes in as it does into a game just loaded. A state caught while
the game was inside the other build's code - in the middle of a
decompression, mostly - has a return address into it, which nothing
mends.

## Measured

In practice mode (Jago against Fulgore), on the interpreter in a trace
build, over the same 5.05 seconds:

| | OFF | 60 | 90 | 120 |
|---|---|---|---|---|
| vertical blanks | 303 | 303 | 454 | 606 |
| ticks | 303 | 303 | 303 | 303 |
| pictures | 292 | 302 | 455 | 607 |
| sound, frames | 111304 | 111306 | 111183 | 111306 |

Over 5.00 seconds the DAC is handed 302, 302, 301 and 301 buffers.
The sound at 90 and 120 is the sound at OFF 6 to 8 ms later: loudness in
1 ms steps over ten seconds matches at 0.998 and 0.999 with that offset.
With the setting changed three times in the middle of a fight
(OFF, 120, 90, OFF) the sound that comes out is as long as the time, to
4 frames in 238769, and the DAC runs dry three times in all.

Moves, with the pad scripted: each step of the motion held 4 ticks,
nothing for g ticks, then the button. The move that comes out and its
animation's count 12 ticks later are the same at every setting:

| | comes out for | otherwise |
|---|---|---|
| down, down-forward, forward + punch (0x4D) | g <= 8 | the plain punch |
| down-back, down, down-forward + quick kick (0x17) | g <= 3 | 0x11 |
| forward, down, down-forward + fierce punch (0x43) | g <= 3 | the plain punch |

With the Count register taken out of the random numbers (a trace build
only), the fight's own memory (0x801D32C0 to 0x801DA0C0: every thing,
spark, flake, timer and health bar) was compared at a vertical blank that shows
what the tick left: after 270, 420, 421 and 422 ticks of scripted
walking, jumping and punches, and with a fireball in flight (70 ticks)
and just landed (96). At 90 and 120 it is the same as at 60 to the last
bit. (At 90 with only twice the CPU's time it was not: one vertical blank
in eight ended with the loop still drawing, and the screen places it
left were a tick old, as the game's own are when it leaves a picture
out.)

The counts and the memory comparison were repeated on each of the four
cartridges, with the same result; the moves on 1.0.

Nothing here has been run on a console or on a player's machine.

## Reduce Audio Latency

`parallel-n64-patch-kigold-audio`, off to begin with, all four cartridges.

The audio thread is the library's audio manager. At a vertical blank its
work (`0x8002B034`) hands the DAC the buffer of sound made at the one
before (`osAiSetNextBuffer`, the call at `0x8002B070`), asks how much the
DAC has left of what it is playing, and makes the RSP's task for a buffer
that brings it to what it keeps ahead; the thread then waits for the RSP
to be done (`0x8002AFCC`) and calls the work for that (`0x8002AFD8`). A
buffer is ready from then on and waits for the next vertical blank, a
frame, to be handed over.

With the patch the call at `0x8002AFD8` goes to `kig_audio_done`
(`kigold/kig_audio.c`, in the sprites' code page after the sprites' code,
so their code stays where it was): it hands the DAC the buffer the RSP is
done with, then calls the game's work. The work at the vertical blank is
given no buffer before (`move $a1, $s0` at `0x8002AF94` becomes `move $a1,
$zero`; the 1.2 cartridge keeps it in `$s2`). What the DAC has left is
asked a frame after a hand-over, as before, so the game keeps the DAC as
far ahead as it did.

Measured from `ust4/s4.st` (a fight), 600 frames: the fight draws its
random numbers from the Count register, so its course, and the sound
effects with it, change with any change of timing. With the fight's two
reads of Count held at 0 (the trace build's `KT_NOCOUNT`) the sound with
the option on is the sound with it off 352 samples (16 ms) sooner, every
1024-sample window with a correlation of 1.000, at FPS Unlock 60, 90 and
120; no write to the DAC refused, as many times dry as without it. The
menus (`ust/menu.st`), which draw no such numbers, give the same at the
console's rate: 348 samples sooner, correlation 1.000.

Turning it off while the game runs hands the last buffer over a second
time once (the work at the next vertical blank is given it again); on
while the game runs, the buffer the thread had waiting is not handed over
once. Not tested on hardware.

## Expansion Pak Enhancements: the fighters' sprites and what is inflated, kept

`parallel-n64-patch-kigold-xpak`: Auto (on to begin with) or OFF. Auto
is in only on a console with the Expansion Pak's memory (the core's
"Enable Expansion Pak RAM"): the part needs 8 MiB (`pmt_min_words`) and
is out without it, whatever the option says, and the patch's other part
(the faster inflater) with it.

The game never touches the 4 MiB the Expansion Pak adds: with it enabled,
through the title, the menus and a fight, the only words written there
are the boot's test of the memory's size (0x80400000 and 0x80600000).

`kigold/kig_xpak.c`, in the Expansion Pak's memory: code at 0x80401100,
the lists at 0x80402000, the sprites from 0x80410000 to 0x80600000 and
what is inflated from 0x80600000 to the end.

### Sprites

Code Optimizations leaves a fighter's sprite undecompressed when it is
the one the fighter showed at its turn before. A fighter going through a
move shows sprites it showed a moment ago, and those are decompressed
again: in a fight of 20 seconds 987 decompressions were left, of 151
sprites, 85% of them of a sprite decompressed before. The screens that
show the fighters (the one they are chosen on, the one before a fight)
decompress them again each time they come back. A sprite is about 28 KiB
(the buffer's two halves), so the 2 MiB keep some 70.

The decompression's first two words (`addiu $sp, -0x30`, `sw $s0,
0x28($sp)`) become a jump there and a nop in its delay slot, and the
decompression itself is entered at its third word with those two done.
A sprite is known by its stream (where it is, and two sums of
its first 256 bytes: the game loads streams into the same place one after
another, as on the screen that shows the fighters, and a new fight's
fighters where the last's were), the two code trees and two sums of its
256 colours. What the
decompression writes is the buffer's two halves from their start (a
sprite's lines times its line's length, and 16 bytes more, in the first;
lines times the line rounded up to 8 in the second), the sprite's place
and size in the fighter's entry (halfwords 0x8 to 0x10) and, where the
main loop has pointed the word at 0x8004F2C8 at a fighter's table of
lines (0x8004EAC8, 0x8004EEC8), a record of 4 bytes for each line, the
pointer moved on past them. A sprite asked for again is copied back,
records and pointer with it; the game's buffers, entries and the
buffers' turns are its own throughout, so the game's other decoders,
which write into the same buffers, are left as they are. Where the
decompression leaves a word of the copy as it was (beside a line, after
the last) the copy has what lay there when the sprite was kept: the
texels at a fighter's edge Code Optimizations tells of.

It was in fights only at first: the menus' screens decompress each
sprite once a visit, and keeping it cost them time. With the copies 32
bytes at a time it costs them nothing seen (the screen the fighters are
chosen on, first visit: 8 pictures left out with it and without), and
the screens coming back leave fewer out (29 and 46 against 22 and 42, the
350 frames before the second and third fights of the run below).

Measured from `ust4/s4.st`, 1200 frames, FPS Unlock at 60 and the fight's
reads of Count held (as for the cache part): every picture the same as
with the option off; decompressions 677 without it, 26 with it; the CPU's
instructions a vertical blank 220,189 without it, 133,819 with it.

### What is inflated

A fight's load inflates the fight's code (150 KiB), the stage, the
fighters and what every fight shows: some 420 KiB in 24 streams, about 40
of the load's 74 frames (USA 1.0, Team Elimination's first fight). The
next fight inflates much of it again. The inflater's first two words
(`lui $v0, 0x8001`, `addiu $v0, its variables`) become a jump to the
patch's code and a nop; the inflater itself is entered at its third word
with those two done. What it made is kept with the bytes it read to make
it (the stream after its 2-byte header, as far as the inflater read,
kept with it), known by two sums of the stream's first 32 bytes and
compared whole; asked for again it is copied to where it is asked for,
and the inflater's eight variables are set to what it left them at
(where it read, wrote and made its tables taken as the call's). The
tables it makes in the memory it is given are not: they are made again
from the stream at each block, and nothing reads them after.

| Cartridge | inflater | its variables |
|---|---|---|
| USA 1.0, 1.1 | `0x80000900` | `0x8000BF80` |
| USA 1.2 | `0x80000900` | `0x8000BF70` |
| Europe | `0x80000900` | `0x8000BF90` |

Keeping what is made costs a load its first time: the copies, 32 bytes at
a time, are some 360,000 instructions over a fight's load. The faster
inflater, a part of this patch as well, gives back more.

The frames without a picture at each load, USA 1.0, the same input from
power on (two fights lost, continued, a third), on the recompiler:

| | first fight | after it | second fight | after it | third fight |
|---|---|---|---|---|---|
| Off, Code Optimizations off | 80 | 67 | 80 | 67 | 80 |
| Code Optimizations | 37 | 46 | 37 | 46 | 37 |
| Expansion Pak Enhancements | 70 | 47 | 39 | 47 | 39 |
| Both (as they begin) | 38 | 43 | 11 | 43 | 11 |

Code Optimizations here is the faster inflater and the read without the
vertical blanks' waits; before the second it was 62, 50, 63, 50, 63, and
both 63, 47, 35, 47, 35. The other cartridges, Code Optimizations off and
on, the first fight and after it: USA 1.1 72 and 67 against 37 and 46,
USA 1.2 80 and 67 against 44 and 46, Europe 64 and 56 against 30 and 38.

From the screen before a Team Elimination match's fight, nothing kept
yet, on the recompiler: 79 off, 43 with Code Optimizations, 70 with
Expansion Pak Enhancements, 44 with both. In the match, the fighter coming in after a
knockout inflates its things too (3 of them were already kept in the
first two knockouts); that happens while the knocked-out one falls, with
no load of its own to shorten.

### Checked

A build that, at every sprite copied back, also decompresses it over the
copy and compares the two halves, the table's records and the entry's
halfwords; and at every inflate copied back, inflates it again over the
copy and compares what was made, the 64 bytes after it and the
variables: the same at every one. On each cartridge, from power on
through two fights, the screens between and their loads (12000 frames):
707 to 856 sprites and 48 inflates; through a Team Elimination match's
first two fighters (USA 1.0, 3000 frames): 1464 sprites and 3 inflates.
Pictures from power on differ from the option off once a fight begins,
as with any change of timing: the game reads Count there.

At the console's own rate the game still leaves out as many pictures in
a fight (94 of 600 without, 93 with, the fight above): those wait on the
RCP, not the CPU. What it buys there is the CPU's time: FPS Unlock's
settings, and the host's time on the interpreters.
