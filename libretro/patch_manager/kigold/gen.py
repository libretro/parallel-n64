#!/usr/bin/env python3
"""gen.py dir: kig_fps_code.h on stdout, from dir/kig_fps_<V>.bin, dir/kig_sprites_<V>.bin and .sym."""
import struct, sys

VERSIONS = ('R0', 'R1', 'R2', 'EU')
NAMES = ('kig_vblank', 'kig_retrace', 'kig_tick', 'kig_camera', 'kig_send', 'kig_pause_box',
         'kig_audio', 'kig_sound1', 'kig_sound2', 'kig_rotate', 'kig_decode', 'kig_audio_done', 'kig_xpak_decode',
         'kig_xpak_inflate', 'kig_inflate_codes')

def words(path):
    code = open(path, 'rb').read()
    code += b'\0' * (-len(code) % 4)
    return struct.unpack('>%dI' % (len(code) // 4), code)

def load(v):
    syms = {}
    for line in open('%s/kig_fps_%s.sym' % (sys.argv[1], v)):
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    return (words('%s/kig_fps_%s.bin' % (sys.argv[1], v)),
            words('%s/kig_sprites_%s.bin' % (sys.argv[1], v)), syms,
            words('%s/kig_xpak_%s.bin' % (sys.argv[1], v)),
            words('%s/kig_inflate_%s.bin' % (sys.argv[1], v)))

built = dict((v, load(v)) for v in VERSIONS)
syms = built['R0'][2]
base = syms['kig_vblank']
for v in VERSIONS:
    # the ways in are at the same places in every one
    assert all(built[v][2][n] == syms[n] for n in NAMES + ('kig', 'kig_sprites', 'kig_big', 'kig_inflate_start')), v
for v in VERSIONS:
    # each in the memory it is given
    assert built[v][2]['kig_end'] <= built[v][2]['kig_inflate_start'], v
    assert built[v][2]['kig_inflate_end'] <= 0x8000B000, v
print('/* Made by build.sh from kig_fps.c, kig_sprites.c and kig_fps.S: do not edit. */')
print('#ifndef KIG_FPS_CODE_H__')
print('#define KIG_FPS_CODE_H__')
print()
print('#define KIG_FPS_CODE   0x%08Xu' % base)
print('#define KIG_FPS_STATE  0x%08Xu' % syms['kig'])
print('#define KIG_FPS_STATE_WORDS %d' % ((syms['kig_sprites'] - syms['kig']) // 4))
print('#define KIG_FPS_RATE   0x%08Xu' % syms['kig'])
print('#define KIG_FPS_IDLE   0x%08Xu' % (syms['kig'] + 4))
print('#define KIG_FPS_BIG    0x%08Xu' % syms['kig_big'])
print('#define KIG_SPRITES_CODE  0x%08Xu' % syms['kig_rotate'])
print('#define KIG_SPRITES_STATE 0x%08Xu' % syms['kig_sprites'])
print('#define KIG_SPRITES_STATE_WORDS %d' % (0x40 // 4))
print('#define KIG_FPS_END    0x%08Xu' % max(built[v][2]['kig_end'] for v in VERSIONS))
print('#define KIG_INFLATE_CODE 0x%08Xu' % syms['kig_inflate_start'])
print('#define KIG_INFLATE_END  0x%08Xu' % max(built[v][2]['kig_inflate_end'] for v in VERSIONS))
print('#define KIG_XPAK_CODE  0x%08Xu' % syms['kig_xpak_decode'])
print('#define KIG_XPAK_STATE 0x%08Xu' % syms['kig_xpak'])
print('#define KIG_XPAK_STATE_WORDS %d' % (0x4510 // 4))
print('#define KIG_XPAK_END   0x%08Xu' % max(built[v][2]['kig_xpak_end'] for v in VERSIONS))
for name in NAMES:
    print('#define %-14s 0x%08Xu' % (name.upper(), syms[name]))
for which, at in (('fps', 0), ('sprites', 1), ('xpak', 3), ('inflate', 4)):
    for v in VERSIONS:
        code = built[v][at]
        print()
        print('static const uint32_t kig_%s_code_%s[] = {' % (which, v.lower()))
        for i in range(0, len(code), 4):
            print('   ' + ', '.join('0x%08Xu' % w for w in code[i:i + 4]) + (',' if i + 4 < len(code) else ''))
        print('};')
print()
print('#endif')
