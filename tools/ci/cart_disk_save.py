"""Check the cartridge save declaration without a ROM. Pass the core path."""
import ctypes as c
import sys


class Memory(c.Structure):
    _fields_ = [('extension', c.c_char_p), ('type', c.c_uint)]


class Rom(c.Structure):
    _fields_ = [('desc', c.c_char_p), ('extensions', c.c_char_p),
                ('fullpath', c.c_bool), ('block_extract', c.c_bool),
                ('required', c.c_bool), ('memory', c.POINTER(Memory)),
                ('num_memory', c.c_uint)]


class Subsystem(c.Structure):
    _fields_ = [('desc', c.c_char_p), ('ident', c.c_char_p),
                ('roms', c.POINTER(Rom)), ('num_roms', c.c_uint),
                ('id', c.c_uint)]


saves = {}


@c.CFUNCTYPE(c.c_bool, c.c_uint, c.c_void_p)
def environment(cmd, data):
    if cmd != 34:  # RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO
        return False
    for system in c.cast(data, c.POINTER(Subsystem)):
        if not system.ident:
            break
        if system.ident == b'n64_cart_disk':
            for i, rom in enumerate(system.roms[:system.num_roms]):
                saves[i] = [(rom.memory[j].extension, rom.memory[j].type)
                            for j in range(rom.num_memory)]
    return True


core = c.CDLL(sys.argv[1])
core.retro_set_environment.restype = None
core.retro_set_environment(environment)
# RetroArch builds its subsystem save list from these declarations.
if saves != {0: [(b'srm', 0)], 1: []}:  # RETRO_MEMORY_SAVE_RAM = 0
    sys.exit(f'Expected cartridge SRAM and core-managed disk saves, got {saves}')
