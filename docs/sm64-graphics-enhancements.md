# Super Mario 64: Graphics Enhancements

Patch Manager option `parallel-n64-patch-sm64-gfx` (off / ON), for the
USA, Japan, Europe, Japan Shindou Edition and USA LodgeNet cartridges.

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
