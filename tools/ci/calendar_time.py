#!/usr/bin/env python3
"""Round-trip a cartridge and Transfer Pak clock through the core.

Build lrhost and savestate_latch_test, then run from the repo root:
  python3 tools/ci/calendar_time.py --core ./parallel_n64_libretro.so
"""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--core", required=True, type=Path)
    parser.add_argument("--host", default="./lrhost", type=Path)
    parser.add_argument("--generator", default="./savestate_latch_test", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        rom = root / "clock.z64"
        subprocess.run([args.generator.resolve(), "rom", rom], check=True)
        # Select a Transfer Pak entry from the ROM database for the test cart.
        with rom.open("r+b") as f:
            f.seek(0x10)
            f.write(bytes.fromhex("26CD0F54 53EBEFE0"))
        gb = bytearray(32768)
        gb[0x147] = 0x0f  # MBC3 with clock and no RAM
        rom.with_suffix(".gb").write_bytes(gb)
        command = [args.host.resolve(), args.core.resolve(), rom, "4",
                   "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                   "parallel-n64-cpucore=cached_interpreter", "parallel-n64-pak1=transfer",
                   "parallel-n64-rtc-savestate=disabled"]
        env = {k: v for k, v in os.environ.items() if not k.startswith("LRHOST_")}
        subprocess.run(command, cwd=root, check=True,
                       env=dict(env, LRHOST_CALENDAR="1", LRHOST_SAVE="saved", LRHOST_SAVE_AT="2"))
        state = bytearray((root / "saved").read_bytes())
        # Non-Aleck64 layout: v1.6, mouse, Flash/noise, COP0/COP2, calendar,
        # RSP registers.
        start = 16789580 - (8 << 20) + 4 + 512 * 16  # 1.12: runs for the TLB's LUTs
        calendar = start + 20 + 146 + 16
        transfer = start - 32 - 4 * 50
        control = transfer - 36 + 5 * 4  # tm_year in the 1.1 block
        last = transfer + 42  # first MBC3 last_time
        # (what came later is from 0x10000 to spare, but for RDRAM's ninth bits)
        assert len(state) == calendar + 20 + 710 + 0x10000 + 0x100000
        assert struct.unpack_from(">I", state, 8)[0] == 0x1000f
        assert struct.unpack_from("<IqiI", state, calendar)[:3] == (1, 946684800, 19800)
        # Year 2040, five seconds after the last MBC3 update.
        struct.pack_into("<IqiI", state, calendar, 1, 2208988800, -12600, 1470)
        struct.pack_into("<I", state, control, 0x1234)
        struct.pack_into("<q", state, last, 2208988795)
        (root / "saved").write_bytes(state)
        env.update(LRHOST_STATE="saved", LRHOST_RESAVE="resaved")
        # The clock was last read five seconds before the save. Changing
        # time sources must keep those seconds and the host's control word.
        before = int(time.time())
        subprocess.run(command, cwd=root, check=True, env=env)
        host = (root / "resaved").read_bytes()
        assert struct.unpack_from("<I", host, control)[0] == 0x200
        assert before - 5 <= struct.unpack_from("<q", host, last)[0] <= int(time.time()) - 5

        subprocess.run(command, cwd=root, check=True, env=dict(env, LRHOST_CALENDAR="1"))
        live = (root / "resaved").read_bytes()
        assert live[calendar:calendar + 20] == state[calendar:calendar + 20]
        assert struct.unpack_from("<I", live, control)[0] == 0x1234
        assert struct.unpack_from("<q", live, last)[0] == 2208988795
    print("calendar savestate: passed")


if __name__ == "__main__":
    main()
