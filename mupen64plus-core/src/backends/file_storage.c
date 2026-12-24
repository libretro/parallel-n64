/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - file_storage.c                                          *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2016 Bobby Smiles                                       *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "file_storage.h"

#include <stdlib.h>
#include <string.h>

#include "api/callbacks.h"
#include "api/m64p_types.h"
#include "backends/api/storage_backend.h"
#include "device/dd/dd_controller.h"
#include "main/util.h"

#include <libretro_private.h>

/* The run of bytes the deferred saves have yet to write */
static struct
{
    struct file_storage* storage;
    size_t start;
    size_t end;
    int fresh; /* saved to since the last try: a failed write waits for more */
} s_pending;

/* The files lent: a ROM and a RAM for each of four Transfer Paks */
static struct shared_file_storage
{
    struct file_storage storage;
    unsigned int users;
} s_shared[8];

static file_status_t file_storage_write(struct file_storage* fstorage, size_t start, size_t size)
{
    file_status_t err;

    /* On first save access ignore start/size and write full storage content,
     * otherwise write only updated chunk */
    if (fstorage->first_access) {
        err = write_to_file(fstorage->filename, fstorage->data, fstorage->size);
        if (err == file_ok)
            fstorage->first_access = 0;
    }
    else {
        err = write_chunk_to_file(fstorage->filename, fstorage->data + start, size, start);
    }

    switch(err)
    {
    case file_open_error:
        log_cb(RETRO_LOG_WARN, "Couldn't open storage file '%s' for writing\n", fstorage->filename);
        break;
    case file_write_error:
        log_cb(RETRO_LOG_WARN, "Failed to write storage file '%s'\n", fstorage->filename);
        break;
    default:
        break;
    }

    return err;
}

static void pending_write(void)
{
    s_pending.fresh = 0;
    if (file_storage_write(s_pending.storage, s_pending.start, s_pending.end - s_pending.start) == file_ok)
        s_pending.storage = NULL;
}

int open_file_storage(struct file_storage* fstorage, size_t size, const char* filename)
{
    if (s_pending.storage == fstorage)
        s_pending.storage = NULL;

    /* ! Take ownership of filename ! */
    fstorage->filename = filename;
    fstorage->size = size;
    fstorage->first_access = 1;

    /* allocate memory for holding data, zeroed as the file can be shorter */
    fstorage->data = calloc(1, fstorage->size);
    if (fstorage->data == NULL) {
        return -1;
    }

    return read_from_file(fstorage->filename, fstorage->data, fstorage->size);
}

int open_rom_file_storage(struct file_storage* fstorage, const char* filename)
{
    file_status_t err;

    fstorage->data = NULL;
    fstorage->size = 0;
    fstorage->filename = NULL;
    fstorage->first_access = 1;

    err = load_file(filename, (void**)&fstorage->data, &fstorage->size);

    if (err == file_ok) {
        /* ! take ownsership of filename ! */
        fstorage->filename = filename;
    }

    return err;
}

void close_file_storage(struct file_storage* fstorage)
{
    if (s_pending.storage == fstorage && fstorage != NULL) {
        pending_write();
        s_pending.storage = NULL;
    }

    if(fstorage->data)
    {
        free((void*)fstorage->data);
        fstorage->data = NULL;
    }

    if(fstorage->filename)
    {
        free((void*)fstorage->filename);
        fstorage->filename = NULL;
    }
}


int open_shared_file_storage(struct file_storage** storage, size_t size, const char* filename)
{
    struct shared_file_storage* unused = NULL;
    size_t i;
    int err;

    *storage = NULL;
    for (i = 0; i < sizeof(s_shared) / sizeof(s_shared[0]); ++i) {
        struct shared_file_storage* shared = &s_shared[i];

        if (shared->users == 0) {
            if (unused == NULL)
                unused = shared;
        }
        else if ((size == 0 || shared->storage.size == size)
                && strcmp(shared->storage.filename, filename) == 0) {
            free((void*)filename);
            ++shared->users;
            *storage = &shared->storage;
            return file_ok;
        }
    }

    if (unused == NULL)
        return file_open_error;

    if (size == 0) {
        err = open_rom_file_storage(&unused->storage, filename);
        if (err != file_ok)
            return err;
    }
    else {
        err = open_file_storage(&unused->storage, size, filename);
    }

    unused->users = 1;
    *storage = &unused->storage;
    return err;
}

void close_shared_file_storage(struct file_storage* storage)
{
    size_t i;

    for (i = 0; i < sizeof(s_shared) / sizeof(s_shared[0]); ++i) {
        if (storage == &s_shared[i].storage && s_shared[i].users != 0) {
            if (--s_shared[i].users == 0)
                close_file_storage(storage);
            return;
        }
    }
}


static uint8_t* file_storage_data(const void* storage)
{
    struct file_storage* fstorage = (struct file_storage*)storage;
    return fstorage->data;
}

static size_t file_storage_size(const void* storage)
{
    struct file_storage* fstorage = (struct file_storage*)storage;
    return fstorage->size;
}

static void file_storage_save(void* storage, size_t start, size_t size)
{
    file_storage_write((struct file_storage*)storage, start, size);
}

/* One run for all storages: the files get every save in order, also when two
 * storages are the same file, and only the bytes that were saved. */
static void file_storage_save_deferred(void* storage, size_t start, size_t size)
{
    struct file_storage* fstorage = (struct file_storage*)storage;
    size_t end = start + size;

    if (s_pending.storage == fstorage && start <= s_pending.end && end >= s_pending.start) {
        if (start < s_pending.start)
            s_pending.start = start;
        if (end > s_pending.end)
            s_pending.end = end;
    }
    else {
        if (s_pending.storage != NULL)
            pending_write();
        s_pending.storage = fstorage;
        s_pending.start = start;
        s_pending.end = end;
    }
    s_pending.fresh = 1;
}

void file_storage_flush(void)
{
    if (s_pending.storage != NULL && s_pending.fresh)
        pending_write();
}

static void file_storage_parent_save(void* storage, size_t start, size_t size)
{
    struct file_storage* fstorage = (struct file_storage*)((struct file_storage*)storage)->filename;
    file_storage_save(fstorage, start, size);
}

static void dummy_save(void* storage, size_t start, size_t size)
{
    /* do nothing */
}


const struct storage_backend_interface g_ifile_storage =
{
    file_storage_data,
    file_storage_size,
    file_storage_save
};


const struct storage_backend_interface g_ifile_storage_deferred =
{
    file_storage_data,
    file_storage_size,
    file_storage_save_deferred
};


const struct storage_backend_interface g_ifile_storage_ro =
{
    file_storage_data,
    file_storage_size,
    dummy_save
};

const struct storage_backend_interface g_isubfile_storage =
{
    file_storage_data,
    file_storage_size,
    file_storage_parent_save
};
