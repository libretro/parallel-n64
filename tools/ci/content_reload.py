#!/usr/bin/env python3
"""Run synthetic cartridge and 64DD reloads in one real libretro core."""

import argparse
import ctypes as C
from pathlib import Path
import struct
import tempfile
import zipfile


class Game(C.Structure):
    _fields_ = [
        ("path", C.c_char_p), ("data", C.c_char_p),
        ("size", C.c_size_t), ("meta", C.c_char_p),
    ]


class Variable(C.Structure):
    _fields_ = [("key", C.c_char_p), ("value", C.c_char_p)]


def boot_image(marker, disk_ipl=False):
    image = bytearray(4096 if disk_ipl else 2 * 1024 * 1024)
    struct.pack_into(">4I", image, 0, 0x80270740 if disk_ipl else 0x80371240,
                     0, 0x80000400, 0)
    image[0x20:0x34] = b"CONTENT RELOAD PROBE"
    image[0x3b] = ord("C")  # A combo boots the cart when the IPL is present.
    image[0x3e] = ord("E")
    words = (
        0x3c08a440,             # lui t0, 0xa440 (VI registers)
        0xad00000c,             # sw zero, 0x0c(t0)
        0x3409020d,             # ori t1, zero, 525 scanlines
        0xad090018,             # sw t1, 0x18(t0)
        0x3c08a000,             # lui t0, 0xa000 (uncached RDRAM)
        0x34090000 | marker,    # ori t1, zero, marker
        0xad092400,             # sw t1, 0x2400(t0)
        0x3c0ab000,             # lui t2, 0xb000 (uncached cartridge bus)
        0x8d4b0000,             # lw t3, 0(t2)
        0xad0b2404,             # sw t3, 0x2404(t0)
        0x1000ffff, 0,          # spin; VI interrupts delimit slices
    )
    struct.pack_into(f">{len(words)}I", image, 0x40, *words)
    if disk_ipl:
        # The HLE PIF recognizes a DD boot by the IPL's bootcode checksum.
        remaining = 0xd2e53ef008 - sum(words)
        for offset in range(0x200, len(image), 4):
            word = min(remaining, 0xffffffff)
            struct.pack_into(">I", image, offset, word)
            remaining -= word
            if not remaining:
                break
        assert not remaining
    return bytes(image)


def swapped(image, code):
    count = len(image) // struct.calcsize(code)
    return struct.pack(f"<{count}{code}", *struct.unpack(f">{count}{code}", image))


def disk_image():
    image = bytearray(0x200 + 232 * 85)
    image[:4] = b"\xe8\x48\xd3\x16"
    image[5] = 6  # Type 6, one ROM LBA, no RAM LBAs.
    image[7] = 1  # IPL loads one block.
    image[28] = 0x80  # IPL load address 0x80000000.
    image[226:230] = b"\xff" * 4
    return bytes(image)


def disk_save_name(image):
    """The save's name: FNV-1a of the image's head and its length."""
    value = 1469598103934665603
    for byte in image[:0x10000]:
        value = (value ^ byte) * 1099511628211 & (1 << 64) - 1
    value = (value ^ len(image)) * 1099511628211 & (1 << 64) - 1
    return f"parallel_n64_dd_{value:016x}.ndd.disk_save"


def run(core_path, directory, case, cpu):
    core = C.CDLL(str(core_path))
    options = {
        b"parallel-n64-gfxplugin": b"angrylion",
        b"parallel-n64-rspplugin": b"hle",
        b"parallel-n64-cpucore": cpu.encode(),
        b"parallel-n64-angrylion-async": b"disabled",
    }
    path = str(directory).encode()

    def environment(command, data):
        if command in (9, 31):  # GET_SYSTEM_DIRECTORY, GET_SAVE_DIRECTORY
            C.cast(data, C.POINTER(C.c_char_p))[0] = path
        elif command == 15:  # GET_VARIABLE
            var = C.cast(data, C.POINTER(Variable)).contents
            var.value = options.get(var.key)
            return var.value is not None
        elif command != 10:  # SET_PIXEL_FORMAT
            return False
        return True

    polls = []
    callbacks = []
    for name, result, args, callback in (
        ("environment", C.c_bool, (C.c_uint, C.c_void_p), environment),
        ("video_refresh", None, (C.c_void_p, C.c_uint, C.c_uint, C.c_size_t),
         lambda *_: None),
        ("audio_sample_batch", C.c_size_t, (C.c_void_p, C.c_size_t),
         lambda _, frames: frames),
        ("input_poll", None, (), lambda: polls.append(1)),
        ("input_state", C.c_int16, (C.c_uint,) * 4, lambda *_: 0),
    ):
        callbacks.append(C.CFUNCTYPE(result, *args)(callback))
        getattr(core, "retro_set_" + name)(callbacks[-1])

    core.retro_load_game.argtypes = [C.POINTER(Game)]
    core.retro_load_game.restype = C.c_bool
    core.retro_load_game_special.argtypes = [C.c_uint, C.POINTER(Game), C.c_size_t]
    core.retro_load_game_special.restype = C.c_bool
    core.retro_get_memory_data.restype = C.c_void_p
    core.retro_get_memory_size.restype = C.c_size_t
    core.retro_serialize_size.restype = C.c_size_t
    core.retro_serialize.argtypes = [C.c_void_p, C.c_size_t]
    core.retro_serialize.restype = C.c_bool
    core.retro_unserialize.argtypes = [C.c_void_p, C.c_size_t]
    core.retro_unserialize.restype = C.c_bool

    def game(name, data):
        return Game(name, data, len(data), None)

    def load(media):
        assert core.retro_load_game(C.byref(media)), f"load failed: {media.path!r}"

    def combo(disk):
        media = (Game * 2)(cart, disk)
        return core.retro_load_game_special(0x0101, media, len(media))

    def boot(marker):
        for _ in range(3):
            core.retro_run()
        ram = core.retro_get_memory_data(2)  # RETRO_MEMORY_SYSTEM_RAM
        actual = C.c_uint32.from_address(ram + 0x2400).value
        assert actual == marker, f"guest boot marker: {actual:#x}, expected {marker:#x}"
        header = C.c_uint32.from_address(ram + 0x2404).value
        expected = 0 if marker == 0x9abc else 0x80371240
        assert header == expected, f"cartridge bus: {header:#010x}, expected {expected:#010x}"

    cart = game(b"first.z64", boot_image(0x1234))
    second = game(b"second.z64", boot_image(0x5678))
    disk = game(b"test.d64", disk_image())
    core.retro_init()
    if case == "cart":
        load(cart)
        boot(0x1234)
        core.retro_unload_game()
        load(second)
        boot(0x5678)
        # From disk, in each byte order and out of a zip; the image is
        # normalized where the cartridge is mapped.
        image = boot_image(0x5678)
        orders = {
            "z64": image,
            "v64": swapped(image, "H"),
            "n64": swapped(image, "I"),
        }
        for ext, data in orders.items():
            (directory / f"disk.{ext}").write_bytes(data)
        with zipfile.ZipFile(directory / "disk.zip", "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("member.v64", orders["v64"])
        for name in ("disk.z64", "disk.v64", "disk.n64", "disk.zip"):
            core.retro_unload_game()
            load(cart)
            boot(0x1234)
            core.retro_unload_game()
            load(Game(str(directory / name).encode(), None, 0, None))
            boot(0x5678)
    elif case == "disk":
        load(disk)
        boot(0x9abc)
        save_size = core.retro_get_memory_size(0)  # RETRO_MEMORY_SAVE_RAM
        core.retro_unload_game()
        load(disk)
        boot(0x9abc)
        assert core.retro_get_memory_size(0) == save_size
        assert not list(directory.glob("*.ndd")), "disk image written out"
        # A save stands in for the disk.
        core.retro_unload_game()
        save = directory / disk_save_name(disk_image())
        save.write_bytes(disk_image())
        load(disk)
        boot(0x9abc)
        core.retro_unload_game()
        load(cart)
        boot(0x1234)
        assert core.retro_get_memory_size(0) == save_size
    elif case == "combo":
        for _ in range(2):
            assert combo(disk), "cart + disk load failed"
            boot(0x1234)
            core.retro_unload_game()
        # The disk by its path alone, as its slot asks for it.
        disk_path = directory / "disk.ndd"
        disk_path.write_bytes(disk_image())
        assert combo(Game(str(disk_path).encode(), None, 0, None)), "cart + disk path load failed"
        boot(0x1234)
        core.retro_unload_game()
        disk_path.unlink()
        assert not combo(Game(str(disk_path).encode(), None, 0, None)), "missing disk accepted"
        load(disk)
        boot(0x9abc)
    elif case == "failure":
        assert not combo(game(b"bad.d64", bytes(128))), "malformed disk accepted"
        load(cart)
        core.retro_unload_game()  # A cartridge can also be closed before setup.
        load(disk)
        # The disk is good; make device setup fail on what stands for its save.
        save = directory / disk_save_name(disk_image())
        save.write_bytes(bytes(128))
        core.retro_run()
        polls.clear()
        core.retro_run()  # A failed setup must not be retried here.
        assert len(polls) == 1, "input not polled with the game stopped"
        state = C.create_string_buffer(core.retro_serialize_size())
        assert not core.retro_serialize(state, len(state)), "state saved after failed setup"
        core.retro_unload_game()
        save.unlink()
        load(cart)
        boot(0x1234)
    elif case == "state":
        load(cart)
        boot(0x1234)
        state = C.create_string_buffer(core.retro_serialize_size())
        assert core.retro_serialize(state, len(state))
        core.retro_unload_game()
        assert not core.retro_unserialize(state, len(state)), "state loaded after unload"
        assert not core.retro_serialize(state, len(state)), "state saved after unload"
        load(cart)
        assert not core.retro_unserialize(state, len(state)), "state loaded before first run"
        assert not core.retro_serialize(state, len(state)), "state saved before first run"
        boot(0x1234)
        assert core.retro_unserialize(state, len(state))
    elif case == "deinit":
        load(cart)
        boot(0x1234)
        core.retro_deinit()  # No preceding unload.
        core.retro_init()
        assert not core.retro_get_memory_data(2), "RAM outlived the core"
        load(second)
        boot(0x5678)
        if Path("/proc/self/statm").exists():
            import resource  # not on Windows

            def mapped():
                pages = int(Path("/proc/self/statm").read_text().split()[0])
                return pages * resource.getpagesize() >> 20
            before = mapped()
            for _ in range(3):
                core.retro_unload_game()
                core.retro_deinit()
                core.retro_init()
                load(second)
                boot(0x5678)
            assert mapped() - before < 256, "the core's memory was not released"
    core.retro_unload_game()
    core.retro_deinit()
    print(f"PASS: {case} ({cpu})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", type=Path, required=True)
    parser.add_argument("--cpu", default="cached_interpreter")
    parser.add_argument("case", choices=("cart", "disk", "combo", "failure", "state", "deinit"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="parallel-n64-reload-") as temp:
        directory = Path(temp)
        (directory / "64DD_IPL.bin").write_bytes(boot_image(0x9abc, disk_ipl=True))
        run(args.core.resolve(), directory, args.case, args.cpu)


if __name__ == "__main__":
    main()
