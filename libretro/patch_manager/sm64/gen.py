#!/usr/bin/env python3
"""gen.py dir: sm64_xpak_code.h on stdout, from dir/sm64_xpak_<V>.bin and .sym
dir/sm64_mio0.bin and .sym, dir/sm64_math.bin and .sym, and dir/sm64_draw_<V>
and dir/sm64_update_<V> .bin and .sym (USA and Japan)."""
import struct, sys

VERSIONS = ('US', 'JP', 'EU', 'SH', 'LN')
NAMES = ('sm64_xpak_dma', 'sm64_xpak_decompress', 'sm64_xpak')

def load(v):
    syms = {}
    for line in open('%s/sm64_xpak_%s.sym' % (sys.argv[1], v)):
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    code = open('%s/sm64_xpak_%s.bin' % (sys.argv[1], v), 'rb').read()
    code += b'\0' * (-len(code) % 4)
    return struct.unpack('>%dI' % (len(code) // 4), code), syms

built = dict((v, load(v)) for v in VERSIONS)
syms = built['US'][1]
for v in VERSIONS:
    # the ways in are at the same places in every one
    assert all(built[v][1][n] == syms[n] for n in NAMES), v
print('/* Made by build.sh from sm64_xpak.c, sm64_xpak.S, sm64_mio0.S, sm64_math.S, sm64_draw.S and sm64_update.S: do not edit. */')
print('#ifndef SM64_XPAK_CODE_H__')
print('#define SM64_XPAK_CODE_H__')
print()
print('#define SM64_XPAK_CODE       0x%08Xu' % syms['sm64_xpak_dma'])
print('#define SM64_XPAK_DMA        0x%08Xu' % syms['sm64_xpak_dma'])
print('#define SM64_XPAK_DECOMPRESS 0x%08Xu' % syms['sm64_xpak_decompress'])
print('#define SM64_XPAK_STATE      0x%08Xu' % syms['sm64_xpak'])
print('#define SM64_XPAK_STATE_WORDS %d' % (0x814 // 4))
print('#define SM64_XPAK_END        0x%08Xu' % max(built[v][1]['sm64_xpak_end'] for v in VERSIONS))
for v in VERSIONS:
    code = built[v][0]
    print()
    print('static const uint32_t sm64_xpak_code_%s[] = {' % v.lower())
    for i in range(0, len(code), 4):
        print('   ' + ', '.join('0x%08Xu' % w for w in code[i:i + 4]) + (',' if i + 4 < len(code) else ''))
    print('};')

# the MIO0 unpacker: the same in every cartridge, where the boot left
# words of its own, below libultra's variables at 0x80000300
mio0_syms = {}
for line in open('%s/sm64_mio0.sym' % sys.argv[1]):
    parts = line.split()
    if len(parts) == 3:
        mio0_syms[parts[2]] = int(parts[0], 16)
mio0 = open('%s/sm64_mio0.bin' % sys.argv[1], 'rb').read()
mio0 = struct.unpack('>%dI' % (len(mio0) // 4), mio0)
assert mio0_syms['sm64_mio0_end'] <= 0x80000300
# the section is padded: up to the routine's end
mio0 = mio0[:(mio0_syms['sm64_mio0_end'] - mio0_syms['sm64_mio0']) // 4]
print()
print('#define SM64_MIO0            0x%08Xu' % mio0_syms['sm64_mio0'])
print()
print('static const uint32_t sm64_mio0_code[] = {')
for i in range(0, len(mio0), 4):
    print('   ' + ', '.join('0x%08Xu' % w for w in mio0[i:i + 4]) + (',' if i + 4 < len(mio0) else ''))
print('};')

# the matrix routines of the USA and Japan cartridges, below math_util.c
math_syms = {}
for line in open('%s/sm64_math.sym' % sys.argv[1]):
    parts = line.split()
    if len(parts) == 3:
        math_syms[parts[2]] = int(parts[0], 16)
math = open('%s/sm64_math.bin' % sys.argv[1], 'rb').read()
math = struct.unpack('>%dI' % (len(math) // 4), math)
assert math_syms['sm64_math_end'] <= 0x80378800
math = math[:(math_syms['sm64_math_end'] - math_syms['sm64_math']) // 4]
print()
print('#define SM64_MATH            0x%08Xu' % math_syms['sm64_math'])
for n in ('copy', 'mul', 'scale', 'to_mtx', 'rotate_xyz', 'billboard'):
    print('#define SM64_MATH_%-10s 0x%08Xu' % (n.upper(), math_syms['sm64_math_' + n]))
print()
print('static const uint32_t sm64_math_code[] = {')
for i in range(0, len(math), 4):
    print('   ' + ', '.join('0x%08Xu' % w for w in math[i:i + 4]) + (',' if i + 4 < len(math) else ''))
print('};')

# rendering_graph_node.c's and behavior_script.c's routines of the same two,
# built for each
def load_built(f, v):
    syms = {}
    for line in open('%s/%s_%s.sym' % (sys.argv[1], f, v)):
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    code = open('%s/%s_%s.bin' % (sys.argv[1], f, v), 'rb').read()
    code = struct.unpack('>%dI' % (len(code) // 4), code)
    return code[:(syms[f + '_end'] - syms[f]) // 4], syms
def emit_built(f, names, below):
    built = dict((v, load_built(f, v)) for v in ('US', 'JP'))
    syms = built['US'][1]
    for n in [f, f + '_end'] + [f + '_' + n for n in names]:
        assert built['JP'][1][n] == syms[n], n
    assert syms[f + '_end'] <= below
    print()
    print('#define %-20s 0x%08Xu' % (f.upper(), syms[f]))
    for n in names:
        print('#define %-20s 0x%08Xu' % ((f + '_' + n).upper(), syms[f + '_' + n]))
    for v in ('US', 'JP'):
        code = built[v][0]
        print()
        print('static const uint32_t %s_code_%s[] = {' % (f, v.lower()))
        for i in range(0, len(code), 4):
            print('   ' + ', '.join('0x%08Xu' % w for w in code[i:i + 4]) + (',' if i + 4 < len(code) else ''))
        print('};')
    return syms[f]
draw_at = emit_built('sm64_draw', ('siblings', 'object', 'in_view', 'animated', 'append', 'master_sub', 'alloc'),
                     math_syms['sm64_math'])
emit_built('sm64_update', ('obj',), draw_at)
print()
print('#endif')
