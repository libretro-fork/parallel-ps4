/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Microsoft's DXIL validator run on containers the core writes: the validator checks the
 * module against DXIL's rules, makes each of the container's parts again from the module and
 * compares them with the ones in the container, and signs a container it accepts with its
 * digest. This prints what it says of each file and whether the digest it signs with is the
 * one the file already has. It exits with 0 only if every file is accepted and has the
 * validator's digest.
 *
 * The validator is libdxil.so from github.com/microsoft/DirectXShaderCompiler (the target
 * dxildll of its CMake build): its path is the first argument, the containers follow. Its
 * interfaces are COM's, which a C++ compiler lays out as a table of functions behind the
 * object's first pointer: declared here as that, so that this stays C.
 *
 *   cc -O1 tools/dxil_validate.c -o dxil_validate -ldl
 *   ./dxil_validate <libdxil.so> <container>...
 *
 * A checking tool, no part of the core. */

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct validate_guid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
} validate_guid_t;

static const validate_guid_t validate_clsid_validator = {
    0x8ca3e215u, 0xf728, 0x4cf3, {0x8c, 0xdd, 0x88, 0xaf, 0x91, 0x75, 0x87, 0xa1}};
static const validate_guid_t validate_iid_validator = {
    0xa6e82bd2u, 0x1fd7, 0x4826, {0x98, 0x11, 0x28, 0x57, 0xe7, 0x97, 0xf4, 0x9a}};
static const validate_guid_t validate_iid_blob = {
    0x8ba5fb08u, 0x5195, 0x40e2, {0xac, 0x58, 0x0d, 0x98, 0x9c, 0x3a, 0x01, 0x02}};
static const validate_guid_t validate_iid_unknown = {
    0x00000000u, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

/* IUnknown's three, then each interface's own, in the order its header declares them */
typedef struct validate_blob validate_blob_t;
typedef struct validate_blob_table {
    int32_t (*query_interface)(validate_blob_t* self, const validate_guid_t* iid, void** out);
    uint32_t (*add_ref)(validate_blob_t* self);
    uint32_t (*release)(validate_blob_t* self);
    void* (*get_buffer_pointer)(validate_blob_t* self);
    size_t (*get_buffer_size)(validate_blob_t* self);
} validate_blob_table_t;
struct validate_blob {
    const validate_blob_table_t* table;
    /* Of the blob made here; one of the validator's is only ever used through its table */
    unsigned char* bytes;
    size_t size;
};

typedef struct validate_result validate_result_t;
typedef struct validate_result_table {
    int32_t (*query_interface)(validate_result_t* self, const validate_guid_t* iid, void** out);
    uint32_t (*add_ref)(validate_result_t* self);
    uint32_t (*release)(validate_result_t* self);
    int32_t (*get_status)(validate_result_t* self, int32_t* status);
    int32_t (*get_result)(validate_result_t* self, validate_blob_t** blob);
    int32_t (*get_error_buffer)(validate_result_t* self, validate_blob_t** text);
} validate_result_table_t;
struct validate_result {
    const validate_result_table_t* table;
};

typedef struct validate_validator validate_validator_t;
typedef struct validate_validator_table {
    int32_t (*query_interface)(validate_validator_t* self, const validate_guid_t* iid,
                               void** out);
    uint32_t (*add_ref)(validate_validator_t* self);
    uint32_t (*release)(validate_validator_t* self);
    int32_t (*validate)(validate_validator_t* self, validate_blob_t* shader, uint32_t flags,
                        validate_result_t** result);
} validate_validator_table_t;
struct validate_validator {
    const validate_validator_table_t* table;
};

#define VALIDATE_IN_PLACE 1u /* the validator may write its digest into the blob */

/* The blob the validator is given: the file's bytes, held here */
static int32_t blob_query_interface(validate_blob_t* self, const validate_guid_t* iid,
                                    void** out) {
    if (memcmp(iid, &validate_iid_blob, sizeof(*iid)) == 0 ||
        memcmp(iid, &validate_iid_unknown, sizeof(*iid)) == 0) {
        *out = self;
        return 0;
    }
    *out = NULL;
    return (int32_t)0x80004002u; /* E_NOINTERFACE */
}

static uint32_t blob_add_ref(validate_blob_t* self) {
    (void)self;
    return 2;
}

static uint32_t blob_release(validate_blob_t* self) {
    (void)self;
    return 1;
}

static void* blob_get_buffer_pointer(validate_blob_t* self) {
    return self->bytes;
}

static size_t blob_get_buffer_size(validate_blob_t* self) {
    return self->size;
}

static const validate_blob_table_t blob_table = {blob_query_interface, blob_add_ref,
                                                 blob_release, blob_get_buffer_pointer,
                                                 blob_get_buffer_size};

static unsigned char* read_file(const char* path, size_t* size) {
    FILE* const file = fopen(path, "rb");
    unsigned char* bytes = NULL;
    long length;
    if (!file) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) == 0 && (length = ftell(file)) > 0 &&
        fseek(file, 0, SEEK_SET) == 0) {
        bytes = (unsigned char*)malloc((size_t)length);
        if (bytes && fread(bytes, 1, (size_t)length, file) != (size_t)length) {
            free(bytes);
            bytes = NULL;
        }
        *size = (size_t)length;
    }
    fclose(file);
    return bytes;
}

typedef int32_t (*validate_create_fn)(const validate_guid_t* clsid, const validate_guid_t* iid,
                                      void** out);

int main(int argc, char** argv) {
    validate_validator_t* validator = NULL;
    validate_create_fn create;
    void* library;
    void* symbol;
    int bad = 0;
    int i;
    if (argc < 3) {
        printf("usage: dxil_validate <libdxil.so> <container>...\n");
        return 2;
    }
    library = dlopen(argv[1], RTLD_NOW);
    if (!library) {
        printf("dxil_validate: %s\n", dlerror());
        return 2;
    }
    symbol = dlsym(library, "DxcCreateInstance");
    if (!symbol) {
        printf("dxil_validate: no DxcCreateInstance in %s\n", argv[1]);
        return 2;
    }
    /* A function's address out of dlsym, the way POSIX has it done */
    memcpy(&create, &symbol, sizeof(create));
    if (create(&validate_clsid_validator, &validate_iid_validator, (void**)&validator) < 0 ||
        !validator) {
        printf("dxil_validate: the library gives no validator\n");
        return 2;
    }
    for (i = 2; i < argc; i++) {
        validate_blob_t blob;
        validate_result_t* result = NULL;
        validate_blob_t* text = NULL;
        unsigned char before[16];
        int32_t status = -1;
        int32_t hr;
        blob.table = &blob_table;
        blob.bytes = read_file(argv[i], &blob.size);
        if (!blob.bytes || blob.size < 20) {
            printf("%s: cannot be read\n", argv[i]);
            free(blob.bytes);
            bad++;
            continue;
        }
        memcpy(before, blob.bytes + 4, sizeof(before));
        hr = validator->table->validate(validator, &blob, VALIDATE_IN_PLACE, &result);
        if (hr >= 0 && result) {
            result->table->get_status(result, &status);
            if (result->table->get_error_buffer(result, &text) >= 0 && text &&
                text->table->get_buffer_size(text) != 0) {
                printf("%.*s\n", (int)text->table->get_buffer_size(text),
                       (const char*)text->table->get_buffer_pointer(text));
            }
        }
        if (hr < 0 || status < 0) {
            printf("%s: NOT VALID (0x%08lx, 0x%08lx)\n", argv[i],
                   (unsigned long)(uint32_t)hr, (unsigned long)(uint32_t)status);
            bad++;
        } else if (memcmp(before, blob.bytes + 4, sizeof(before)) != 0) {
            printf("%s: valid, but its digest is not the validator's\n", argv[i]);
            bad++;
        } else {
            printf("%s: valid, and its digest is the validator's\n", argv[i]);
        }
        if (text) {
            text->table->release(text);
        }
        if (result) {
            result->table->release(result);
        }
        free(blob.bytes);
    }
    validator->table->release(validator);
    return bad ? 1 : 0;
}
