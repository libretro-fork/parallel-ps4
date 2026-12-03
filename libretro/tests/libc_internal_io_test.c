/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal reading a file by the character and the line (fgetc,
 * fgets, ungetc, ftell, rewind, fgetpos, fsetpos, feof, ferror, clearerr, fileno), over a
 * file that is memory here: the kernel's open, read, lseek and close stand in. With
 * asprintf, the bounds-checked forms of sprintf and of the string copies, getenv and
 * setlocale. And fscanf from that file: numbers, words, a number that does not go on
 * where it looked, and what is left to read after each. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "core/libraries/kernel/kernel_c.h"
#include "core/libraries/libc_internal/libc_internal_io.h"
#include "core/libraries/libc_internal/libc_internal_memory.h"
#include "core/libraries/libc_internal/libc_internal_scan.h"
#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_str.h"
#include "core/libraries/libc_internal/libc_internal_threads.h"

static int failures;
#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("libc_internal_io_test: line %d: %s\n", __LINE__, #cond);                   \
            failures++;                                                                        \
        }                                                                                      \
    } while (0)

/* The one file: 200000 bytes, more than the library reads at once, in lines of 8 */
#define FILE_BYTES 200000
static char file_data[FILE_BYTES];
static s64 file_at;
static int file_open;
static s32 the_errno;

s32* kernel_errno_ptr(void) {
    return &the_errno;
}

s32 kernel_posix_open(const char* path, s32 flags, u16 mode) {
    (void)flags;
    (void)mode;
    if (strcmp(path, "/data/lines.txt") != 0 || file_open) {
        return -1;
    }
    file_open = 1;
    file_at = 0;
    return 7;
}

s32 kernel_posix_close(s32 fd) {
    if (fd != 7 || !file_open) {
        return -1;
    }
    file_open = 0;
    return 0;
}

s64 kernel_posix_lseek(s32 fd, s64 offset, s32 whence) {
    const s64 to = whence == 0 ? offset : whence == 1 ? file_at + offset : FILE_BYTES + offset;
    if (fd != 7 || to < 0) {
        return -1;
    }
    file_at = to;
    return to;
}

s64 kernel_read(s32 fd, void* buf, u64 nbytes) {
    s64 n = FILE_BYTES - file_at;
    if (fd != 7) {
        return -1;
    }
    if (n < 0) {
        n = 0;
    }
    if ((u64)n > nbytes) {
        n = (s64)nbytes;
    }
    memcpy(buf, file_data + file_at, (size_t)n);
    file_at += n;
    return n;
}

s64 kernel_write(s32 fd, const void* buf, u64 nbytes) {
    (void)fd;
    (void)buf;
    return (s64)nbytes;
}

/* The log, a stand-in: the last line is kept */
static char last_log[256];
void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    va_list ap;
    (void)log_class;
    (void)level;
    (void)func;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof(last_log), fmt, ap);
    va_end(ap);
}

s32 PS4_SYSV_ABI internal__Mtxinit(kernel_pthread_mutex_t* mtx, const char* name) {
    (void)mtx;
    (void)name;
    return 0;
}
s32 PS4_SYSV_ABI internal__Mtxlock(kernel_pthread_mutex_t* mtx) {
    (void)mtx;
    return 0;
}
s32 PS4_SYSV_ABI internal__Mtxunlock(kernel_pthread_mutex_t* mtx) {
    (void)mtx;
    return 0;
}
s32 PS4_SYSV_ABI internal__Mtxdst(kernel_pthread_mutex_t* mtx) {
    (void)mtx;
    return 0;
}

void* PS4_SYSV_ABI internal_malloc(size_t size) {
    return malloc(size);
}

/* Line @i of the file: seven characters of its number and the line's end */
static void line_of(long i, char out[9]) {
    sprintf(out, "%07ld\n", i);
}

static void test_reading(void) {
    OrbisFILE* f;
    char line[16], want[9];
    long i;
    Orbisfpos_t pos;
    for (i = 0; i < FILE_BYTES / 8; i++) {
        line_of(i, want);
        memcpy(file_data + i * 8, want, 8);
    }
    f = internal_fopen("/data/lines.txt", "r");
    CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    CHECK(internal_fileno(f) == 7 && internal_ftell(f) == 0 && !internal_feof(f));
    CHECK(internal_fgetc(f) == '0' && internal_ftell(f) == 1);
    CHECK(internal_ungetc('0', f) == '0' && internal_ftell(f) == 0);
    /* Every line, and where the reading is after each */
    for (i = 0; i < FILE_BYTES / 8; i++) {
        line_of(i, want);
        if (internal_fgets(line, sizeof(line), f) != line || strcmp(line, want) != 0 ||
            internal_ftell(f) != (i + 1) * 8) {
            printf("line %ld: got \"%s\" at %ld\n", i, line, (long)internal_ftell(f));
            failures++;
            break;
        }
    }
    CHECK(!internal_feof(f));
    CHECK(internal_fgets(line, sizeof(line), f) == NULL && internal_feof(f));
    CHECK(internal_fgetc(f) == -1 && !internal_ferror(f));
    internal_clearerr(f);
    CHECK(!internal_feof(f));
    /* Back to a line in the middle, and a line cut by the size given */
    CHECK(internal_fseek(f, 8 * 12345, 0) == 0 && internal_ftell(f) == 8 * 12345);
    CHECK(internal_fgets(line, 5, f) == line && strcmp(line, "0012") == 0);
    CHECK(internal_ftell(f) == 8 * 12345 + 4);
    CHECK(internal_fgetpos(f, &pos) == 0 && pos._Off == 8 * 12345 + 4);
    CHECK(internal_fgets(line, sizeof(line), f) == line && strcmp(line, "345\n") == 0);
    /* Put back: read again first, newest first, and counted by ftell */
    CHECK(internal_ungetc('x', f) == 'x' && internal_ungetc('y', f) == 'y');
    CHECK(internal_ftell(f) == 8 * 12346 - 2);
    CHECK(internal_fgetc(f) == 'y' && internal_fgetc(f) == 'x' && internal_fgetc(f) == '0');
    CHECK(internal_ungetc(-1, f) == -1);
    CHECK(internal_fsetpos(f, &pos) == 0 && internal_fgetc(f) == '3');
    internal_rewind(f);
    CHECK(internal_ftell(f) == 0 && internal_fgetc(f) == '0');
    /* The end of the file by the character */
    CHECK(internal_fseek(f, -1, 2) == 0 && internal_fgetc(f) == '\n' && internal_fgetc(f) == -1 &&
          internal_feof(f));
    CHECK(internal_ungetc('z', f) == 'z' && !internal_feof(f) && internal_fgetc(f) == 'z');
    CHECK(internal_fclose(f) == 0 && !file_open);
    /* The standard streams */
    CHECK(internal_fileno(libc_internal_std_stream(2)) == 2);
    CHECK(internal_fgetc(libc_internal_std_stream(0)) == -1);
    CHECK(internal_fgets(line, sizeof(line), libc_internal_std_stream(0)) == NULL);
    CHECK(internal_ftell(libc_internal_std_stream(1)) == -1);
}

/* The arguments as the caller's va_list hands them once its registers are read */
static s32 vas(char** out, const char* format, u64 a, u64 b) {
    u64 stack[2];
    va_ctx_list_t list;
    stack[0] = a;
    stack[1] = b;
    memset(&list, 0, sizeof(list));
    list.gp_offset = 48;
    list.fp_offset = 304;
    list.overflow_arg_area = stack;
    if (out == NULL) {
        return -100;
    }
    return internal_vasprintf(out, format, &list);
}

static s32 vsn(int which, char* s, u64 n, const char* format, u64 a) {
    u64 stack[1];
    va_ctx_list_t list;
    stack[0] = a;
    memset(&list, 0, sizeof(list));
    list.gp_offset = 48;
    list.fp_offset = 304;
    list.overflow_arg_area = stack;
    return which ? internal_vsprintf_s(s, n, format, &list)
                 : internal_vsnprintf_s(s, n, format, &list);
}

static void test_text(void) {
    char* text = NULL;
    char buf[8];
    CHECK(vas(&text, "%d-%s", 42, (u64)(size_t) "abc") == 6 && text != NULL &&
          strcmp(text, "42-abc") == 0);
    free(text);
    CHECK(vsn(0, buf, sizeof(buf), "%d", 1234567) == 7 && strcmp(buf, "1234567") == 0);
    CHECK(vsn(0, buf, sizeof(buf), "%d", 123456789) == 9 && strcmp(buf, "1234567") == 0);
    CHECK(vsn(1, buf, sizeof(buf), "%d", 1234567) == 7);
    CHECK(vsn(1, buf, sizeof(buf), "%d", 12345678) == 0 && buf[0] == 0);
    CHECK(vsn(0, NULL, 8, "%d", 1) < 0 && vsn(1, buf, 0, "%d", 1) < 0);

    memset(buf, 'z', sizeof(buf));
    CHECK(internal_strcpy_s(buf, sizeof(buf), "abcdefg") == 0 && strcmp(buf, "abcdefg") == 0);
    CHECK(internal_strcpy_s(buf, sizeof(buf), "abcdefgh") == 34 && buf[0] == 0);
    CHECK(internal_strcpy_s(NULL, 8, "a") == 22 && internal_strcpy_s(buf, 0, "a") == 22);
    CHECK(internal_strcpy_s(buf, sizeof(buf), NULL) == 22);
    CHECK(internal_strcpy_s(buf, sizeof(buf), "abc") == 0);
    CHECK(internal_strcat_s(buf, sizeof(buf), "defg") == 0 && strcmp(buf, "abcdefg") == 0);
    CHECK(internal_strcat_s(buf, sizeof(buf), "h") == 34 && buf[0] == 0);
    CHECK(internal_strncpy_s(buf, sizeof(buf), "abcdefghij", 3) == 0 && strcmp(buf, "abc") == 0);
    CHECK(internal_strncpy_s(buf, sizeof(buf), "abcdefghij", 8) == 34 && buf[0] == 0);
    CHECK(internal_strncpy_s(buf, 4, "abc", 99) == 0 && strcmp(buf, "abc") == 0);
    CHECK(internal_strncat_s(buf, sizeof(buf), "defghi", 2) == 0 && strcmp(buf, "abcde") == 0);
    memset(buf, 'z', sizeof(buf));
    CHECK(internal_strncat_s(buf, sizeof(buf), "a", 1) == 22 && buf[0] == 0);
    memcpy(buf, "abcdefg", 8);
    CHECK(internal_memcpy_s(buf, 8, "xy", 2) == 0 && strcmp(buf, "xycdefg") == 0);
    CHECK(internal_memcpy_s(buf, 4, "abcdefg", 5) == 34 && buf[0] == 0 && buf[3] == 0 &&
          buf[4] == 'e');
    memcpy(buf, "abcdefg", 8);
    CHECK(internal_memmove_s(buf + 1, 7, buf, 6) == 0 && strcmp(buf, "aabcdef") == 0);
    CHECK(internal_memmove_s(buf, 2, buf + 1, 3) == 34 && buf[0] == 0 && buf[1] == 0);
    CHECK(internal_getenv("PATH") == NULL);
    CHECK(strcmp(internal_setlocale(0, NULL), "C") == 0 &&
          strcmp(internal_setlocale(0, ""), "C") == 0 && internal_setlocale(0, "ja_JP") == NULL);
}

/* fscanf's arguments, as vas's */
static s32 fsc(OrbisFILE* f, const char* format, void* a, void* b, void* c) {
    void* stack[3];
    va_ctx_list_t list;
    stack[0] = a;
    stack[1] = b;
    stack[2] = c;
    memset(&list, 0, sizeof(list));
    list.gp_offset = 48;
    list.fp_offset = 304;
    list.overflow_arg_area = stack;
    return internal_vfscanf(f, format, &list);
}

static void test_scanning(void) {
    static const char text[] = "12 -7 0x1f word 1.5e+x infinitq 99";
    OrbisFILE* f;
    s32 a = 0, b = 0, c = 0, n = 0;
    long i;
    double d = 0;
    char word[16], want[9];
    /* The file's lines again after a first line of its own */
    memset(file_data, '\n', 64);
    memcpy(file_data, text, sizeof(text) - 1);
    f = internal_fopen("/data/lines.txt", "r");
    CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    CHECK(fsc(f, "%d %d %i", &a, &b, &c) == 3 && a == 12 && b == -7 && c == 31);
    CHECK(internal_ftell(f) == 10);
    CHECK(fsc(f, "%s%n", word, &n, NULL) == 1 && strcmp(word, "word") == 0 && n == 5);
    /* A number that does not go on where it looked: "1.5", and "e+x" is still to read */
    CHECK(fsc(f, "%lf", &d, NULL, NULL) == 1 && d == 1.5);
    CHECK(internal_ftell(f) == 19 && internal_fgetc(f) == 'e' && internal_fgetc(f) == '+');
    CHECK(fsc(f, "x %lf", &d, NULL, NULL) == 1 && d > 1e300);
    CHECK(fsc(f, "%4s", word, NULL, NULL) == 1 && strcmp(word, "init") == 0);
    CHECK(fsc(f, "q%d", &a, NULL, NULL) == 1 && a == 99);
    /* A mismatch leaves the character there */
    CHECK(internal_fseek(f, 64, 0) == 0);
    CHECK(fsc(f, "x%d", &a, NULL, NULL) == 0 && internal_ftell(f) == 64);
    /* The lines: a number each, the line's end skipped as white space */
    for (i = 8; i < FILE_BYTES / 8; i++) {
        if (fsc(f, "%d", &a, NULL, NULL) != 1 || a != i) {
            printf("number %ld: got %d\n", i, a);
            failures++;
            break;
        }
    }
    CHECK(internal_ftell(f) == FILE_BYTES - 1 && internal_fgetc(f) == '\n');
    CHECK(fsc(f, "%d", &a, NULL, NULL) == -1 && internal_feof(f));
    /* Fields by their widths, across what the library reads at once */
    CHECK(internal_fseek(f, 65536 - 8, 0) == 0);
    CHECK(fsc(f, "%3d%4d %7c", &a, &b, want) == 3 && a == 0 && b == 8191 &&
          memcmp(want, "0008192", 7) == 0);
    /* The wide forms: a file's byte is a character */
    {
        s32 wline[16];
        static const s32 hello[] = {'h', 'i', 0x3042, 0};
        CHECK(internal_fseek(f, 64, 0) == 0);
        CHECK(internal_fgetwc(f) == '0' && internal_ungetwc('9', f) == '9' &&
              internal_ungetwc(0x3042, f) == -1);
        CHECK(internal_fgetws(wline, 16, f) == wline && wline[0] == '9' && wline[6] == '8' &&
              wline[7] == '\n' && wline[8] == 0);
        CHECK(internal_fputwc('a', f) == -1 && internal_fputws(hello, f) == -1);
        CHECK(internal_fputwc(0x3042, libc_internal_std_stream(1)) == 0x3042);
        CHECK(internal_fputws(hello, libc_internal_std_stream(2)) == 0);
        CHECK(internal_getwchar() == -1 && internal_putwchar('q') == 'q');
        CHECK(internal_fwide(f, 1) == 1 && internal_fwide(f, -5) == -1 && internal_fwide(f, 0) == 0);
    }
    {
        static const s32 wf[] = {'%', 'd', '-', '%', 'l', 's', 0};
        static const s32 ws[] = {0x3042, 'z', 0};
        u64 stack[2];
        va_ctx_list_t list;
        stack[0] = 42;
        stack[1] = (u64)(size_t)ws;
        memset(&list, 0, sizeof(list));
        list.gp_offset = 48;
        list.fp_offset = 304;
        list.overflow_arg_area = stack;
        CHECK(internal_vwprintf(wf, &list) == 5);
        CHECK(strcmp(last_log, "42-?z") == 0);
        CHECK(internal_vfwprintf(f, wf, &list) == -1);
    }
    CHECK(internal_fclose(f) == 0);
    CHECK(fsc(libc_internal_std_stream(0), "%d", &a, NULL, NULL) == -1);
}

int main(void) {
    test_reading();
    test_scanning();
    test_text();
    if (failures) {
        printf("libc_internal_io_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("libc_internal_io_test: ok\n");
    return 0;
}
