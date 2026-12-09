#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include<VM/disk_image.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<inttypes.h>
#include<sys/stat.h>

#if defined(PLT_WIN)
#include<direct.h>
#include<io.h>
#else
#include<unistd.h>
#endif

int vm_parse_disk_args(const char* id_text, const char* size_text,
                           unsigned int* id, uint64_t* size) {
    if (*id_text < '0' || *id_text > '9') return -1;
    errno = 0;
    char* end;
    unsigned long parsed_id = strtoul(id_text, &end, 10);
    if (errno == ERANGE || *end != '\0' || parsed_id > 255) return -1;

    if (*size_text < '0' || *size_text > '9') return -1;
    errno = 0;
    unsigned long long amount = strtoull(size_text, &end, 10);
    if (errno == ERANGE) return -1;

    uint64_t multiplier;
    if (*end == '\0' || strcmp(end, "b") == 0) multiplier = 1;
    else if (strcmp(end, "mb") == 0) multiplier = UINT64_C(1024) * 1024;
    else if (strcmp(end, "gb") == 0) multiplier = UINT64_C(1024) * 1024 * 1024;
    else return -1;

    if (amount > INT64_MAX / multiplier) return -1;
    *id = (unsigned int)parsed_id;
    *size = (uint64_t)amount * multiplier;
    return 0;
}

int vm_create_disk_image(unsigned int id, uint64_t size) {
#if defined(PLT_WIN)
    int result = _mkdir("disks");
#else
    int result = mkdir("disks", 0755);
#endif
    if (result != 0 && errno != EEXIST) {
        fprintf(stderr, "Cannot create disks directory: %s\n", strerror(errno));
        return -1;
    }

    char filename[32];
    snprintf(filename, sizeof(filename), "disks/disk%u.img", id);
    // Exclusive creation keeps existing disk contents intact.
    FILE* file = fopen(filename, "wbx");
    if (file == NULL) {
        fprintf(stderr, "Cannot create '%s': %s\n", filename, strerror(errno));
        return -1;
    }

#if defined(PLT_WIN)
    result = _chsize_s(_fileno(file), (__int64)size);
    if (result != 0) errno = result;
#else
    result = ftruncate(fileno(file), (off_t)size);
#endif
    int resize_error = errno;
    int close_result = fclose(file);
    if (result != 0 || close_result != 0) {
        int error = result != 0 ? resize_error : errno;
        remove(filename);
        fprintf(stderr, "Cannot size '%s': %s\n", filename, strerror(error));
        return -1;
    }

    printf("Created '%s' (%" PRIu64 " bytes).\n", filename, size);
    return 0;
}

