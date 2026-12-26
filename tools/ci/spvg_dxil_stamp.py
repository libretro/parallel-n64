#!/usr/bin/env python3
"""SPVG_DXIL_SOURCES in spvg_dxil.h names the translator's sources.

DXIL that spvg_dxil.c wrote is kept on disk under that stamp (parallel-RDP
on D3D12: the pipeline cache of vk_on_d3d12.c), and DXIL another version of
the translator wrote must not be taken for this one's. The stamp is the
CRC-32 of the sources that decide what is written, line endings aside:
this fails when they changed and the stamp did not, and says what it has
to be. --write puts it there.
"""
import os
import re
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
DIR = os.path.join(HERE, "..", "..", "mupen64plus-video-gliden64", "src", "Graphics", "D3DContext")
SOURCES = ("spvg_dxil.c", "spvg_module.h", "dxil_writer.c", "dxil_writer.h", "dx_container.c", "dx_shader.h")
HEADER = os.path.join(DIR, "spvg_dxil.h")
DEFINE = re.compile(rb"(#define SPVG_DXIL_SOURCES )0x([0-9a-f]{8})u")


def main():
    crc = 0
    for name in SOURCES:
        with open(os.path.join(DIR, name), "rb") as f:
            crc = zlib.crc32(f.read().replace(b"\r", b""), crc)
    with open(HEADER, "rb") as f:
        text = f.read()
    found = DEFINE.search(text)
    if not found:
        print("spvg_dxil.h has no SPVG_DXIL_SOURCES")
        return 1
    have = int(found.group(2), 16)
    if have == crc:
        print("SPVG_DXIL_SOURCES 0x%08xu: as the sources are" % crc)
        return 0
    if "--write" in sys.argv[1:]:
        with open(HEADER, "wb") as f:
            f.write(DEFINE.sub(lambda m: m.group(1) + b"0x%08xu" % crc, text))
        print("SPVG_DXIL_SOURCES 0x%08xu written" % crc)
        return 0
    print("SPVG_DXIL_SOURCES is 0x%08xu and the translator's sources make it 0x%08xu:" % (have, crc))
    print("run tools/ci/spvg_dxil_stamp.py --write")
    return 1


if __name__ == "__main__":
    sys.exit(main())
