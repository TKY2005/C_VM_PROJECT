#ifndef VM_DISK_IMAGE_H
#define VM_DISK_IMAGE_H

#include<stdint.h>

// Decimal IDs 0-255; byte counts optionally suffixed with b, mb or gb.
// Return 0 on success, -1 for invalid arguments or filesystem errors.
int vm_parse_disk_args(const char* id_text, const char* size_text,
                       unsigned int* id, uint64_t* size);
int vm_create_disk_image(unsigned int id, uint64_t size);

#endif
