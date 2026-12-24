/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - file_storage.h                                          *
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

#ifndef M64P_MAIN_FILE_STORAGE_H
#define M64P_MAIN_FILE_STORAGE_H

#include <stddef.h>
#include <stdint.h>

struct file_storage
{
    uint8_t* data;
    size_t size;
    const char* filename;
    int first_access;
};


int open_file_storage(struct file_storage* storage, size_t size, const char* filename);
int open_rom_file_storage(struct file_storage* storage, const char* filename);
void close_file_storage(struct file_storage* storage);
/* A file open once for all that name it: they are lent one storage, and the
 * last to close it closes the file. With size 0 the storage is as large as
 * the file, and there is none if it cannot be read: *storage is then NULL and
 * filename still the caller's. Otherwise takes ownership of filename. */
int open_shared_file_storage(struct file_storage** storage, size_t size, const char* filename);
void close_shared_file_storage(struct file_storage* storage);
/* Writes what g_ifile_storage_deferred has yet to write. Closing does too. */
void file_storage_flush(void);

extern const struct storage_backend_interface g_ifile_storage;
/* Saves reach the file at the next flush, adjacent ones as one write */
extern const struct storage_backend_interface g_ifile_storage_deferred;
extern const struct storage_backend_interface g_ifile_storage_ro;
extern const struct storage_backend_interface g_isubfile_storage;

#endif
