/* test_gb_save_batch -- deferred saves of GB cartridge RAM.
 *
 *  - adjacent saves reach the file as one write, at the flush or the close;
 *  - after every flush the file holds what saving each block at once gives,
 *    also when two ports save to the same file;
 *  - a failed write is tried again at the next save or close, not at every
 *    flush;
 *  - ports with one save file share its storage, so that none writes over
 *    another's progress, and it is written and closed with the last of them;
 *  - the immediate backend, which the 64DD uses, still writes at once.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>

#include "backends/api/storage_backend.h"
#include "backends/file_storage.h"
#include "main/util.h"

#define SIZE 0x2030
#define BLOCK 0x20

struct mem_file
{
    uint8_t data[SIZE];
    unsigned writes;
    unsigned loads;
};

static struct mem_file s_files[3];
static int s_fail;
static int s_failures;

static void RETRO_CALLCONV quiet_log(enum retro_log_level level, const char* fmt, ...)
{
    (void)level; (void)fmt;
}

retro_log_printf_t log_cb = quiet_log;

static struct mem_file* find(const char* filename) { return &s_files[filename[0] - '0']; }

file_status_t read_from_file(const char* filename, void* data, size_t size)
{
    ++find(filename)->loads;
    memcpy(data, find(filename)->data, size);
    return file_ok;
}

file_status_t write_to_file(const char* filename, const void* data, size_t size)
{
    struct mem_file* f = find(filename);

    ++f->writes;
    if (s_fail)
        return file_open_error;
    memcpy(f->data, data, size);
    return file_ok;
}

file_status_t write_chunk_to_file(const char* filename, const void* data, size_t size, size_t offset)
{
    struct mem_file* f = find(filename);

    ++f->writes;
    if (s_fail)
        return file_open_error;
    memcpy(f->data + offset, data, size);
    return file_ok;
}

file_status_t load_file(const char* filename, void** buffer, size_t* size)
{
    struct mem_file* f;

    if (filename[0] < '0' || filename[0] > '2')
        return file_open_error;
    f = find(filename);
    ++f->loads;
    *size = SIZE;
    *buffer = malloc(SIZE);
    memcpy(*buffer, f->data, SIZE);
    return file_ok;
}

static void check(int cond, const char* what)
{
    if (cond)
        return;
    ++s_failures;
    fprintf(stderr, "FAIL: %s\n", what);
}

static char* name_of(const char* name)
{
    char* filename = (char*)malloc(2);

    memcpy(filename, name, 2);
    return filename;
}

static void open_storage(struct file_storage* storage, const char* name)
{
    memset(storage, 0, sizeof(*storage));
    open_file_storage(storage, SIZE, name_of(name));
}

static void save(struct file_storage* storage, const struct storage_backend_interface* istorage, size_t start, size_t size, int value)
{
    memset(istorage->data(storage) + start, value, size);
    istorage->save(storage, start, size);
}

static void test_merge(void)
{
    const struct storage_backend_interface* deferred = &g_ifile_storage_deferred;
    struct file_storage a;
    size_t i;

    memset(s_files, 0, sizeof(s_files));
    open_storage(&a, "0");
    save(&a, deferred, 0, BLOCK, 1);
    check(s_files[0].writes == 0, "a deferred save wrote at once");
    file_storage_flush();
    check(s_files[0].writes == 1, "the first save did not write the file");

    for (i = 0; i < 0x2000; i += BLOCK)
        save(&a, deferred, i, BLOCK, 2);
    file_storage_flush();
    check(s_files[0].writes == 2, "adjacent saves were not one write");
    file_storage_flush();
    check(s_files[0].writes == 2, "a flush with nothing to save wrote");

    /* what lies between two runs may be another port's */
    s_files[0].data[0x1000] = 0x77;
    save(&a, deferred, 0, BLOCK, 3);
    save(&a, deferred, 0x2000, 0x30, 4);
    file_storage_flush();
    check(s_files[0].data[0] == 3 && s_files[0].data[0x2000] == 4, "a run was lost");
    check(s_files[0].data[0x1000] == 0x77, "bytes nobody saved were written");

    save(&a, deferred, 0x100, BLOCK, 5);
    close_file_storage(&a);
    check(s_files[0].data[0x100] == 5, "closing lost a save");
    i = s_files[0].writes;
    file_storage_flush();
    check(s_files[0].writes == i, "a closed storage was written");
}

static void test_failure(void)
{
    const struct storage_backend_interface* deferred = &g_ifile_storage_deferred;
    struct file_storage a;

    memset(s_files, 0, sizeof(s_files));
    open_storage(&a, "0");
    s_fail = 1;
    save(&a, deferred, 0x40, BLOCK, 1);
    file_storage_flush();
    file_storage_flush();
    check(s_files[0].writes == 1, "a failed write was tried again without a save");
    s_fail = 0;
    save(&a, deferred, 0x400, BLOCK, 2);
    file_storage_flush();
    check(s_files[0].data[0x40] == 1 && s_files[0].data[0x400] == 2, "a failed write was not made up for");

    s_fail = 1;
    save(&a, deferred, 0x80, BLOCK, 3);
    file_storage_flush();
    s_fail = 0;
    close_file_storage(&a);
    check(s_files[0].data[0x80] == 3, "closing did not try a failed write again");
}

static void test_immediate(void)
{
    struct file_storage a;

    memset(s_files, 0, sizeof(s_files));
    open_storage(&a, "0");
    save(&a, &g_ifile_storage, 0, BLOCK, 1);
    save(&a, &g_ifile_storage, BLOCK, BLOCK, 2);
    check(s_files[0].writes == 2 && s_files[0].data[BLOCK] == 2, "an immediate save waited");
    close_file_storage(&a);
}

static void test_shared(void)
{
    const struct storage_backend_interface* deferred = &g_ifile_storage_deferred;
    struct file_storage *port[2], *rom[2], *other, *many[9];
    char* missing;
    unsigned i;

    memset(s_files, 0, sizeof(s_files));
    check(open_shared_file_storage(&port[0], SIZE, name_of("0")) == file_ok, "the first port has no storage");
    check(open_shared_file_storage(&port[1], SIZE, name_of("0")) == file_ok, "the second port has no storage");
    check(port[0] == port[1] && s_files[0].loads == 1, "two ports with one file have two storages");
    check(open_shared_file_storage(&other, SIZE, name_of("1")) == file_ok && other != port[0], "two files share a storage");

    /* one port saves, then the other for the first time */
    save(port[0], deferred, 0x100, BLOCK, 1);
    file_storage_flush();
    save(port[1], deferred, 0x200, BLOCK, 2);
    file_storage_flush();
    check(s_files[0].data[0x100] == 1 && s_files[0].data[0x200] == 2, "a port's first save erased another's");

    save(port[0], deferred, 0x300, BLOCK, 3);
    close_shared_file_storage(port[0]);
    check(port[1]->data != NULL && port[1]->data[0x300] == 3, "a port's storage closed with another's");
    close_shared_file_storage(port[1]);
    check(s_files[0].data[0x300] == 3, "the last to close lost a save");
    check(port[1]->data == NULL, "the storage was not closed with the last port");
    close_shared_file_storage(port[1]);
    close_shared_file_storage(NULL);

    /* once closed the file is read again */
    s_files[0].data[0x300] = 9;
    open_shared_file_storage(&port[0], SIZE, name_of("0"));
    check(port[0]->data[0x300] == 9, "a closed storage was lent");
    close_shared_file_storage(port[0]);
    close_shared_file_storage(other);

    check(open_shared_file_storage(&rom[0], 0, name_of("2")) == file_ok
            && open_shared_file_storage(&rom[1], 0, name_of("2")) == file_ok
            && rom[0] == rom[1] && rom[0]->size == SIZE && s_files[2].loads == 1, "a ROM was read twice");
    close_shared_file_storage(rom[0]);
    close_shared_file_storage(rom[1]);

    missing = name_of("x");
    check(open_shared_file_storage(&rom[0], 0, missing) != file_ok && rom[0] == NULL, "a missing ROM has a storage");
    free(missing);

    /* a size of its own is a storage of its own; there are eight */
    for (i = 0; i < 9; ++i)
    {
        char* filename = name_of("0");
        open_shared_file_storage(&many[i], SIZE - i, filename);
        if (many[i] == NULL)
            free(filename);
        check((many[i] != NULL) == (i < 8), "not eight storages");
    }
    for (i = 0; i < 9; ++i)
        close_shared_file_storage(many[i]);
}

/* File 0 through the deferred backend, file 1 through the immediate one,
 * with two ports on each */
static void test_against_immediate(void)
{
    struct file_storage deferred[2], immediate[2];
    uint32_t rng = 1;
    unsigned i;

    memset(s_files, 0, sizeof(s_files));
    for (i = 0; i < 2; ++i)
    {
        open_storage(&deferred[i], "0");
        open_storage(&immediate[i], "1");
    }
    for (i = 0; i < 20000; ++i)
    {
        size_t start, size;
        unsigned port;

        rng = rng * 1664525u + 1013904223u;
        port = (rng >> 28) & 1;
        size = ((rng >> 24) & 7) ? BLOCK : 0x30;
        start = (size == BLOCK) ? ((rng >> 8) & 0xff) * BLOCK : 0x2000;
        if ((rng >> 29) != 0 && start + BLOCK < 0x2000)
            start = (i & 0xff) * BLOCK;
        save(&deferred[port], &g_ifile_storage_deferred, start, size, (int)(i & 0xff));
        save(&immediate[port], &g_ifile_storage, start, size, (int)(i & 0xff));
        if (((rng >> 16) & 0xf) == 0)
        {
            file_storage_flush();
            if (memcmp(s_files[0].data, s_files[1].data, SIZE) != 0)
            {
                check(0, "a flushed file differs from one saved block by block");
                break;
            }
        }
    }
    for (i = 0; i < 2; ++i)
    {
        close_file_storage(&deferred[i]);
        close_file_storage(&immediate[i]);
    }
    check(memcmp(s_files[0].data, s_files[1].data, SIZE) == 0, "a closed file differs from one saved block by block");
    check(s_files[0].writes < s_files[1].writes, "deferred saves were not merged");
}

int main(void)
{
    test_merge();
    test_failure();
    test_immediate();
    test_shared();
    test_against_immediate();

    if (s_failures)
    {
        fprintf(stderr, "test_gb_save_batch: %d failure(s)\n", s_failures);
        return 1;
    }
    printf("test_gb_save_batch: all checks passed\n");
    return 0;
}
