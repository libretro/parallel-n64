#!/usr/bin/env python3
"""Save and load states with ParaLLEl-RDP: what it draws must stay the same.

Runs under tools/lrhost_vk on any Vulkan driver (Mesa's lavapipe will do),
with the cartridges of state_replay.py that set the RDP up once: one draws
with a texture that is gone from RDRAM and sends its commands in halves, the
other blends over the coverage of what it drew before. RDRAM after 31 frames
must be the same when a state of frame 16 is loaded in a new session, when
every frame is run ahead of (saved, run, loaded and run again), and when
the frontend makes a new Vulkan device every five frames. All of that
at 1x and 2x, with the shader variants of devices without 8 and 16-bit
storage, without the RDRAM import, single-threaded, and asynchronous.

A state is also loaded by angrylion, and one of angrylion's by ParaLLEl-RDP:
they draw the same, so each must go on as if it had been its own.

Interlaced, the pictures shown are compared: with run-ahead they must be what
they are without, and the first after a load may have nothing of the one
before it.

  parallel_rdp_state.py --core parallel_n64_libretro.so --host ./lrhost_vk \\
                        --software-host ./lrhost
"""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile

import state_replay

PARALLEL = ("parallel-n64-gfxplugin=parallel",)
ANGRYLION = ("parallel-n64-gfxplugin=angrylion",)
OPTIONS = ("parallel-n64-rspplugin=cxd4", "parallel-n64-cpucore=cached_interpreter")
VARIANTS = (
    ("as it is", (), {}),
    ("no 8-bit storage", (), {"PARALLEL_RDP_NO_STORAGE_8BIT": "1"}),
    ("no 16-bit storage", (), {"PARALLEL_RDP_NO_STORAGE_16BIT": "1"}),
    ("RDRAM not imported", (), {"PARALLEL_RDP_ALLOW_EXTERNAL_HOST": "0"}),
    ("single-threaded", (), {"PARALLEL_RDP_SINGLE_THREADED_COMMAND": "1"}),
    ("2x", ("parallel-n64-upscaling=2x",), {}),
)
RDRAM = 448                             # in a state
SAVED, RUNS = 16, 31


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", required=True, type=Path)
    parser.add_argument("--host", default="./lrhost_vk", type=Path)
    parser.add_argument("--software-host", default="./lrhost", type=Path)
    args = parser.parse_args()
    failures = 0

    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)

        def run(host, rom, runs, options, **environment):
            """RDRAM out of a state of the last run: that has waited for
            all that was drawn."""
            last = root / "last"
            hosts = dict(os.environ, PARALLEL_RDP_TEST_WAIT_PIPELINES="1")
            hosts.setdefault("LRHOST_SAVE", str(last))
            hosts.setdefault("LRHOST_SAVE_AT", str(runs - 1))
            hosts.update(environment)
            subprocess.run([host.resolve(), args.core.resolve(), rom, str(runs), *OPTIONS, *options],
                           env=hosts, check=True, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=600)
            return Path(hosts["LRHOST_SAVE"]).read_bytes()[RDRAM:RDRAM + 0x800000]

        def check(name, got, want):
            nonlocal failures
            apart = sum(a != b for a, b in zip(got, want)) if got != want else 0
            print(f"{name}: {'passed' if not apart else f'{apart} bytes differ'}")
            failures += apart != 0

        for title, image in (("set up once", state_replay.set_up_once_cartridge()),
                             ("edges over edges", state_replay.edges_cartridge())):
            rom = root / "cartridge.z64"
            rom.write_bytes(image)
            variants = list(VARIANTS)
            if title != "set up once":  # (that one takes its texture away)
                variants.append(("asynchronous", ("parallel-n64-parallel-rdp-synchronous=disabled",), {}))
            software = run(args.software_host, rom, RUNS, ANGRYLION)
            for variant, extra, environment in variants:
                name = f"{title}, {variant}"
                options = PARALLEL + extra
                state = str(root / "state")
                want = run(args.host, rom, RUNS, options, **environment)
                if "2x" not in variant:
                    check(f"{name}, what angrylion draws", want, software)
                run(args.host, rom, RUNS, options, LRHOST_SAVE=state, LRHOST_SAVE_AT=str(SAVED), **environment)
                check(f"{name}, a new session",
                      run(args.host, rom, RUNS - SAVED - 1, options, LRHOST_STATE=state, **environment), want)
                check(f"{name}, run ahead", run(args.host, rom, RUNS, options, LRHOST_RUNAHEAD="1", **environment), want)
                check(f"{name}, new devices",
                      run(args.host, rom, RUNS, options, LRHOST_VK_RESET_EVERY="5", **environment), want)
            state = str(root / "state")
            run(args.host, rom, RUNS, PARALLEL, LRHOST_SAVE=state, LRHOST_SAVE_AT=str(SAVED))
            check(f"{title}, a state of ParaLLEl-RDP's in angrylion",
                  run(args.software_host, rom, RUNS - SAVED - 1, ANGRYLION, LRHOST_STATE=state), software)
            run(args.software_host, rom, RUNS, ANGRYLION, LRHOST_SAVE=state, LRHOST_SAVE_AT=str(SAVED))
            check(f"{title}, a state of angrylion's in ParaLLEl-RDP",
                  run(args.host, rom, RUNS - SAVED - 1, PARALLEL, LRHOST_STATE=state), software)

        def shown(first, count, options, **environment):
            """The pictures of those runs, and their height."""
            with tempfile.TemporaryDirectory() as frames:
                run(args.host, rom, first + count, PARALLEL + options, LRHOST_DUMPDIR=frames,
                    LRHOST_DUMP_FROM=str(first + 1), LRHOST_DUMP_TO=str(first + count), **environment)
                files = [Path(frames) / f"{number:04d}.raw" for number in range(first + 1, first + count + 1)]
                height = int(Path(f"{files[0]}.size").read_text().split()[1])
                return [file.read_bytes() for file in files], height

        def expect(name, passed):
            nonlocal failures
            print(f"{name}: {'passed' if passed else 'FAILED'}")
            failures += not passed

        rom.write_bytes(state_replay.interlaced_cartridge())
        for title, options in (("1x", ()), ("2x", ("parallel-n64-upscaling=2x",)),
                               ("2x, downscaled", ("parallel-n64-upscaling=2x",
                                                   "parallel-n64-parallel-rdp-downscaling=1/2"))):
            title = "interlaced, " + title
            state = str(root / "state")
            want, height = shown(19, 3, options, LRHOST_SAVE=state, LRHOST_SAVE_AT="18")
            expect(f"{title}, the fields differ", not state_replay.field_alone(want[0], want[0], height))
            expect(f"{title}, run ahead", shown(19, 3, options, LRHOST_RUNAHEAD="1")[0] == want)
            # (run 18 is saved, and run 44 in the other picture)
            over = shown(44, 4, options, LRHOST_SAVE=str(root / "again"), LRHOST_SAVE_AT="18", LRHOST_LOAD_AT="44")[0]
            new = shown(1, 3, options, LRHOST_STATE=state)[0]
            expect(f"{title}, loaded over another picture or in a new session",
                   over[0] not in want and over[1:] == new)
            if "downscaled" not in title:   # (there a line has some of both)
                expect(f"{title}, the first is its field and the next as they were",
                       state_replay.field_alone(new[0], want[0], height) and new[1:] == want[1:])
    raise SystemExit(1 if failures else 0)


if __name__ == "__main__":
    main()
