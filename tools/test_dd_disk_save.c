/* A D64 disk with a RAM area, saved as the drive saves it, is a disk that
 * loads again.
 *
 * Build & run from the repo root:
 *   cc -Imupen64plus-core/src -Ilibretro-common/include -o test_dd_disk_save \
 *      tools/test_dd_disk_save.c mupen64plus-core/src/device/dd/disk.c
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device/dd/disk.h"

void DebugMessage(int level, const char* message, ...)
{
    (void)level;
    (void)message;
}

int main(void)
{
    /* the first RAM block of each disk type */
    static const unsigned int ram_start[6] = { 0x5A2, 0x7C6, 0x9EA, 0xC0E, 0xE32, 0x1010 };
    unsigned int type;

    for (type = 0; type < 6; ++type) {
        const unsigned int first = ram_start[type] - 24;
        const unsigned int last  = first + 3;
        const size_t loaded = 0x200 + LBAToByteA((uint8_t)type, 24, 1)
                            + LBAToByteA((uint8_t)type, ram_start[type], 4);
        unsigned int format, development;
        size_t size = loaded, saved, sys, id, ram, ram_size;
        uint8_t* disk = (uint8_t*)calloc(1, loaded);
        uint8_t* save;

        if (!disk)
            return 1;
        memcpy(disk, "\xe8\x48\xd3\x16", 4);
        disk[5]   = (uint8_t)type;
        disk[7]   = 1;
        disk[28]  = 0x80;
        disk[226] = (uint8_t)(first >> 8);
        disk[227] = (uint8_t)first;
        disk[228] = (uint8_t)(last >> 8);
        disk[229] = (uint8_t)last;

        disk = scan_and_expand_disk_format(disk, &size, &format, &development,
                &sys, &id, &ram, &ram_size);
        if (!disk || size <= loaded || size != ram + ram_size) {
            fprintf(stderr, "type %u: %u bytes, not grown over its RAM area\n",
                    type, (unsigned)size);
            return 1;
        }
        disk[size - 1] = 0x5a;

        save = (uint8_t*)malloc(size);
        if (!save)
            return 1;
        memcpy(save, disk, size);
        saved = size;
        save  = scan_and_expand_disk_format(save, &saved, &format, &development,
                &sys, &id, &ram, &ram_size);
        if (!save || saved != size || memcmp(save, disk, size) != 0) {
            fprintf(stderr, "type %u: the save is not the disk\n", type);
            return 1;
        }
        free(save);
        free(disk);
    }
    puts("PASS: D64 disks with a RAM area load from their saves");
    return 0;
}
