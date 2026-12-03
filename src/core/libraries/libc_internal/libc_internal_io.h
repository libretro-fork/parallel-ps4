/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_IO_H
#define SHADPS4_LIBC_INTERNAL_IO_H

/* libSceLibcInternal's files (the game's FILE, as its library lays it out) and snprintf.
 * Defined in libc_internal_io.c, registered in libs.cpp. */

#include <boolean.h>
#include <retro_common_api.h>

#include "common/types.h"
#include "common/va_ctx.h"
#include "core/libraries/kernel/kernel_c.h"

RETRO_BEGIN_DECLS

typedef union Orbis__mbstate_t {
    u8 __mbstate8[128];
    s64 _mbstateL;
} Orbis__mbstate_t;

typedef struct Orbis_Mbstatet {
    u64 _Wchar;
    u16 _Byte, _State;
    u32 pad;
} Orbis_Mbstatet;

typedef struct Orbisfpos_t {
    s64 _Off;
    Orbis_Mbstatet _Wstate;
} Orbisfpos_t;

typedef struct Orbis__sbuf {
    u8* _base;
    s32 _size;
} Orbis__sbuf;

typedef struct OrbisFILE {
    u16 _Mode;
    u8 _Idx;
    s32 _Handle;
    u8 *_Buf, *_Bend, *_Next;
    u8 *_Rend, *_Wend, *_Rback;
    u16 *_WRback, _WBack[2];
    u16 unk1;
    u8 *_Rsave, *_WRend, *_WWend;
    Orbis_Mbstatet _Wstate;
    u8* _Tmpnam;
    u8 _Back[6], _Cbuf;
    u8 unk2;
    kernel_pthread_mutex_t _Mutex; /* Libraries::Kernel::PthreadMutexT */
    u8* _p;
    s32 _r;
    s32 _w;
    s16 _flags;
    s16 _file;
    Orbis__sbuf _bf;
    s32 _lbfsize;
    void* _cookie;
    s32(PS4_SYSV_ABI* _close)(void*);
    s32(PS4_SYSV_ABI* _read)(void*, char*, s32);
    Orbisfpos_t(PS4_SYSV_ABI* _seek)(void*, Orbisfpos_t, s32);
    s32 (*_write)(void*, const char*, s32);
    Orbis__sbuf _ub;
    u8* _up;
    s32 _ur;
    u8 _ubuf[3];
    u8 _nbuf[1];
    Orbis__sbuf _lb;
    s32 _blksize;
    Orbisfpos_t _offset;
    void* _fl_mutex;
    void* _fl_owner;
    s32 _fl_count;
    s32 _orientation;
    Orbis__mbstate_t _mbstate;
} OrbisFILE;

s32 PS4_SYSV_ABI internal_snprintf(char* s, u64 n, VA_ARGS);
/* @list is the caller's va_list */
s32 PS4_SYSV_ABI internal_vsnprintf(char* s, u64 n, const char* format,
                                    const va_ctx_list_t* list);
/* Without a size: the caller's buffer is taken to hold the whole */
s32 PS4_SYSV_ABI internal_sprintf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vsprintf(char* s, const char* format, const va_ctx_list_t* list);
/* printf, vprintf and puts write a line to the log: there is no standard output */
s32 PS4_SYSV_ABI internal_printf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vprintf(const char* format, const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_puts(const char* s);
/* stdin, stdout, stderr by 0, 1, 2: what the library's objects _Stdin, _Stdout and _Stderr
 * are. To stdout and stderr these write a line to the log; to any other FILE they fail
 * (-1, or 0 items), files being opened here for reading. */
OrbisFILE* libc_internal_std_stream(int which);
s32 PS4_SYSV_ABI internal_fprintf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vfprintf(OrbisFILE* file, const char* format,
                                   const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_fputs(const char* s, OrbisFILE* file);
u64 PS4_SYSV_ABI internal_fwrite(const char* ptr, u64 size, u64 count, OrbisFILE* file);
void PS4_SYSV_ABI internal__Lockfilelock(OrbisFILE* file);
void PS4_SYSV_ABI internal__Unlockfilelock(OrbisFILE* file);
OrbisFILE* PS4_SYSV_ABI internal__Fofind(void);
OrbisFILE* PS4_SYSV_ABI internal__Foprep(const char* path, const char* mode, OrbisFILE* file,
                                         s32 fd, s32 s_mode, s32 flag);
s32 PS4_SYSV_ABI internal__Fopen(const char* path, u16 mode, bool flag);
OrbisFILE* PS4_SYSV_ABI internal_fopen(const char* path, const char* mode);
s64 PS4_SYSV_ABI internal__Nnl(OrbisFILE* file, u8* val1, u8* val2);
s32 PS4_SYSV_ABI internal__Fspos(OrbisFILE* file, Orbisfpos_t* file_pos, s64 offset, s32 whence);
s32 PS4_SYSV_ABI internal_fflush(OrbisFILE* file);
s32 PS4_SYSV_ABI internal_fseek(OrbisFILE* file, s64 offset, s32 whence);
s32 PS4_SYSV_ABI internal__Frprep(OrbisFILE* file);
u64 PS4_SYSV_ABI internal_fread(char* ptr, u64 size, u64 nmemb, OrbisFILE* file);
void PS4_SYSV_ABI internal__Fofree(OrbisFILE* file);
s32 PS4_SYSV_ABI internal_fclose(OrbisFILE* file);

/* Reading a file by the character and the line, and where the reading is. On the standard
 * streams these fail (no standard input), but for fileno, which gives 0, 1 and 2. */
s32 PS4_SYSV_ABI internal_fgetc(OrbisFILE* file);
char* PS4_SYSV_ABI internal_fgets(char* s, s32 n, OrbisFILE* file);
/* Up to 6 characters can be put back */
s32 PS4_SYSV_ABI internal_ungetc(s32 c, OrbisFILE* file);
s32 PS4_SYSV_ABI internal_feof(OrbisFILE* file);
s32 PS4_SYSV_ABI internal_ferror(OrbisFILE* file);
void PS4_SYSV_ABI internal_clearerr(OrbisFILE* file);
s32 PS4_SYSV_ABI internal_fileno(OrbisFILE* file);
s64 PS4_SYSV_ABI internal_ftell(OrbisFILE* file);
void PS4_SYSV_ABI internal_rewind(OrbisFILE* file);
s32 PS4_SYSV_ABI internal_fgetpos(OrbisFILE* file, Orbisfpos_t* pos);
s32 PS4_SYSV_ABI internal_fsetpos(OrbisFILE* file, const Orbisfpos_t* pos);
/* The text in memory of the library's heap, which the caller frees; -1 and a NULL when
 * there is none */
s32 PS4_SYSV_ABI internal_asprintf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vasprintf(char** out, const char* format, const va_ctx_list_t* list);
/* The bounds-checked forms (the C standard's Annex K) */
s32 PS4_SYSV_ABI internal_sprintf_s(VA_ARGS);
s32 PS4_SYSV_ABI internal_snprintf_s(VA_ARGS);
s32 PS4_SYSV_ABI internal_vsprintf_s(char* s, u64 n, const char* format,
                                     const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_vsnprintf_s(char* s, u64 n, const char* format,
                                      const va_ctx_list_t* list);

/* swprintf and vswprintf: wide text from a wide format (32-bit characters); -1 when it and
 * its end do not fit */
s32 PS4_SYSV_ABI internal_swprintf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vswprintf(s32* s, u64 n, const s32* format, const va_ctx_list_t* list);

/* The wide forms of the file functions, by the "C" locale (a file's byte is a character;
 * -1 for a character above 255, which has no byte). To stdout and stderr a wide text is a
 * line in the log. fwide answers what it is asked: a file is not kept as narrow or wide. */
s32 PS4_SYSV_ABI internal_fgetwc(OrbisFILE* file);
s32 PS4_SYSV_ABI internal_getwchar(void);
s32 PS4_SYSV_ABI internal_ungetwc(s32 c, OrbisFILE* file);
s32* PS4_SYSV_ABI internal_fgetws(s32* s, s32 n, OrbisFILE* file);
s32 PS4_SYSV_ABI internal_fputwc(s32 c, OrbisFILE* file);
s32 PS4_SYSV_ABI internal_putwchar(s32 c);
s32 PS4_SYSV_ABI internal_fputws(const s32* s, OrbisFILE* file);
s32 PS4_SYSV_ABI internal_fwprintf(VA_ARGS);
s32 PS4_SYSV_ABI internal_wprintf(VA_ARGS);
s32 PS4_SYSV_ABI internal_vfwprintf(OrbisFILE* file, const s32* format,
                                    const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_vwprintf(const s32* format, const va_ctx_list_t* list);
s32 PS4_SYSV_ABI internal_fwide(OrbisFILE* file, s32 mode);

RETRO_END_DECLS

#endif
