#!/usr/bin/env python3
"""SPVG_DXIL_SOURCES in spvg_dxil.h and SPVG_AIR_SOURCES in spvg_air.h name
the translators' sources.

What a translator wrote is kept on disk under its stamp (parallel-RDP's
pipeline caches: DXIL of spvg_dxil.c in vk_on_d3d12.c's, AIR of spvg_air.c in
vk_on_metal.c's), and what another version of it wrote must not be taken for
this one's. A stamp is the CRC-32 of the sources that decide what is written,
line endings aside: this fails when they changed and the stamp did not, and
says what it has to be. --write puts it there.
"""
import os
import re
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
GRAPHICS = os.path.join(HERE, "..", "..", "mupen64plus-video-gliden64", "src", "Graphics")
STAMPS = (
    ("SPVG_DXIL_SOURCES", "D3DContext/spvg_dxil.h",
     ("D3DContext/spvg_dxil.c", "D3DContext/spvg_module.h", "D3DContext/dxil_writer.c", "D3DContext/dxil_writer.h",
      "D3DContext/dx_container.c", "D3DContext/dx_shader.h")),
    ("SPVG_AIR_SOURCES", "MetalContext/spvg_air.h",
     ("MetalContext/spvg_air.c", "D3DContext/spvg_module.h", "MetalContext/air_writer.c", "MetalContext/air_writer.h")),
)


def check(name, header, sources):
    crc = 0
    for source in sources:
        with open(os.path.join(GRAPHICS, source), "rb") as f:
            crc = zlib.crc32(f.read().replace(b"\r", b""), crc)
    header = os.path.join(GRAPHICS, header)
    define = re.compile(b"(#define " + name.encode() + b" )0x([0-9a-f]{8})u")
    with open(header, "rb") as f:
        text = f.read()
    found = define.search(text)
    if not found:
        print("%s has no %s" % (os.path.basename(header), name))
        return 1
    have = int(found.group(2), 16)
    if have == crc:
        print("%s 0x%08xu: as the sources are" % (name, crc))
        return 0
    if "--write" in sys.argv[1:]:
        with open(header, "wb") as f:
            f.write(define.sub(lambda m: m.group(1) + b"0x%08xu" % crc, text))
        print("%s 0x%08xu written" % (name, crc))
        return 0
    print("%s is 0x%08xu and the translator's sources make it 0x%08xu:" % (name, have, crc))
    print("run tools/ci/spvg_dxil_stamp.py --write")
    return 1


if __name__ == "__main__":
    sys.exit(max(check(*stamp) for stamp in STAMPS))
