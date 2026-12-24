#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>
#include<inttypes.h>
#include<utils/helpers.h>

#include<VM/vm_shell.h>
#include<VM/vm.h>
#include<VM/vm_settings.h>
#include<VM/disk_image.h>
#include<Timing/clock.h>

// Disk positions/counts use sN for sectors, otherwise bytes. Decimal and 0x
// hexadecimal numbers are accepted; a leading zero does not imply octal.
static int shell_number(const char* text, int sectors, uint64_t limit, uint64_t* value) {
    uint64_t unit = 1;
    if (sectors && (*text == 's' || *text == 'S')) {
        unit = SECTOR_SIZE;
        ++text;
    }
    if (*text < '0' || *text > '9') return -1;
    int base = text[0] == '0' && (text[1] == 'x' || text[1] == 'X') ? 16 : 10;
    char* end;
    errno = 0;
    unsigned long long number = strtoull(text, &end, base);
    if (errno == ERANGE || *end != '\0' || number > limit / unit) return -1;
    *value = (uint64_t)number * unit;
    return 0;
}

static int shell_file_size(FILE* file, uint64_t* size) {
    if (fseek64(file, 0, SEEK_END) != 0) return -1;
    file_offset_t end = ftell64(file);
    if (end < 0) return -1;
    *size = (uint64_t)end;
    return 0;
}

// Use the mounted stream so shell operations and the controller see each
// other's writes. The shell runs while the CPU is stopped, but a disk command
// may still be pending when the debugger is entered.
static FILE* shell_open_disk(unsigned int id, int writing, int* owned) {
    *owned = 0;
    if (vm_dc != NULL) {
        if (atomic_load(&vm_dc->dc->operation_register) != 0 ||
            atomic_load(&vm_dc->dc->status_register) == DC_STATUS_BUSY) {
            fprintf(stderr, "Disk controller is busy.\n");
            return NULL;
        }
        if (vm_dc->dc->disks[id] != NULL) return vm_dc->dc->disks[id];
    }
    char path[32];
    snprintf(path, sizeof(path), "disks/disk%u.img", id);
    FILE* file = fopen(path, writing ? "r+b" : "rb");
    if (file == NULL) fprintf(stderr, "Cannot open '%s': %s\n", path, strerror(errno));
    else *owned = 1;
    return file;
}

static int shell_memory_range(uint64_t address, uint64_t count) {
    if (vm_memory.ram == NULL || address > UINT32_MAX ||
        count > (UINT64_C(1) << 32) - address) return -1;
    uint64_t end = address + count;
    if (is_addr_fb((uint32_t)address)) {
        return vm_memory.fb != NULL && vm_memory.fb->mem != NULL &&
            end <= (uint64_t)FRAMEBUFFER_START + vm_memory.fb->size &&
            end <= (uint64_t)FRAMEBUFFER_END + 1 ? 0 : -1;
    }
    if (address >= ram_size(vm_memory.ram) || end > ram_size(vm_memory.ram)) return -1;
    if (address <= BIOS_END && end > BIOS_START) return -1;
    if (address <= FRAMEBUFFER_END && end > FRAMEBUFFER_START) return -1;
    return 0;
}

static void shell_disk_transfer(char** parts, size_t argc, int writing) {
    uint64_t id, offset, count = 0, address = 0;
    if (argc != (writing ? 4u : 5u) ||
        shell_number(parts[1], 0, 255, &id) != 0 ||
        shell_number(parts[2], 1, INT64_MAX, &offset) != 0 ||
        (writing && parts[3][0] == '\0') ||
        (!writing && (shell_number(parts[3], 1, INT64_MAX, &count) != 0 ||
                      shell_number(parts[4], 0, UINT32_MAX, &address) != 0))) {
        fprintf(stderr, writing ?
            "Usage: disk_write <disk-id (0-255)> <byte-offset|sN> <file.tky>\n" :
            "Usage: disk_read <disk-id (0-255)> <byte-offset|sN> <byte-count|sN> <address>\n");
        return;
    }
    if (!writing && shell_memory_range(address, count) != 0) {
        fprintf(stderr, "Invalid destination memory range; initialize with vm_init first.\n");
        return;
    }

    FILE* source = NULL;
    if (writing) {
        source = fopen(parts[3], "rb");
        if (source == NULL) {
            fprintf(stderr, "Cannot open '%s': %s\n", parts[3], strerror(errno));
            return;
        }
        if (shell_file_size(source, &count) != 0 || fseek64(source, 0, SEEK_SET) != 0) {
            fprintf(stderr, "Cannot determine binary image size.\n");
            fclose(source);
            return;
        }
    }

    int owned;
    FILE* disk = shell_open_disk((unsigned int)id, writing, &owned);
    if (disk == NULL) {
        if (source != NULL) fclose(source);
        return;
    }
    uint64_t size, transferred = 0;
    int failed = 0;
    clearerr(disk);
    if (shell_file_size(disk, &size) != 0 || offset > size || count > size - offset) {
        fprintf(stderr, "Transfer is outside the disk image.\n");
        failed = 1;
    }
    else if (fseek64(disk, (file_offset_t)offset, SEEK_SET) != 0) {
        fprintf(stderr, "Cannot seek to disk offset.\n");
        failed = 1;
    }
    else {
        uint8_t buffer[65536];
        while (transferred < count) {
            size_t chunk = count - transferred > sizeof(buffer) ? sizeof(buffer) :
                           (size_t)(count - transferred);
            size_t received = fread(buffer, 1, chunk, writing ? source : disk);
            size_t stored = 0;
            if (writing) stored = fwrite(buffer, 1, received, disk);
            else if (received != 0 && mem_write_bytes(&vm_memory,
                         (uint32_t)(address + transferred), (int)received, buffer) == MEM_WRITE_SUCCESS)
                stored = received;
            transferred += stored;
            if (received != chunk || stored != received) {
                failed = 1;
                break;
            }
        }
        if (writing && fflush(disk) != 0) failed = 1;
        if (failed) fprintf(stderr, "Disk transfer failed after %" PRIu64 " bytes.\n", transferred);
    }
    if (source != NULL && fclose(source) != 0) failed = 1;
    if (owned && fclose(disk) != 0) {
        fprintf(stderr, "Cannot close disk image.\n");
        failed = 1;
    }
    if (!failed) {
        if (writing) printf("Wrote %" PRIu64 " bytes to disk %u at byte offset %" PRIu64 ".\n",
                            count, (unsigned int)id, offset);
        else printf("Read %" PRIu64 " bytes from disk %u at byte offset %" PRIu64
                    " into 0x%08" PRIX32 ".\n", count, (unsigned int)id, offset, (uint32_t)address);
    }
}

void vm_shell() {
    printf("======== TKY VIRTUAL MACHINE V%s ========\n", VM_VER);
    while (1) {
        printf(">> ");
        char command[2048] = {0};
        if (fgets(command, sizeof(command), stdin) == NULL) {
            if (vm_cpu != NULL) vm_shutdown();
            break;
        }
        command[strcspn(command, "\r\n")] = '\0';
        strtolower(command, strcspn(command, " \t"));

        if (strcmp(command, "exit") == 0){
            printf("Goodbye.\n");
            if (vm_cpu != NULL) vm_shutdown();
            break;
        }
        vm_run_shell_command(command);
    }
    return;
}

void vm_debug_shell() {
    int resume_timer = clock_timer_pause();
    uint8_t o; mem_read_byte(&vm_memory, vm_cpu->registers->PC + 1, &o);
    printf("PC = 0x%08X -> 0x%02X\n", vm_cpu->registers->PC + 1, o);
    while (reg_check_flag(vm_cpu->registers, FLG_T) != 0) {
        printf(">> ");
        char buff[2048] = {0};
        if (fgets(buff, sizeof(buff), stdin) == NULL) {
            reg_clear_flags(vm_cpu->registers, FLG_T);
            vm_cpu->state->CPU_RUNNING = 0;
            break;
        }
        buff[strcspn(buff, "\r\n")] = '\0';
        vm_run_shell_command(buff);
        printf("\n");
    }
    clock_reset();
    if (resume_timer && clock_timer_resume() != 0)
        CPU_fail(vm_cpu, "Unable to resume periodic timer after debugging.\n");
}

void vm_run_shell_command(char* command) {

    char** parts = split_string(command, ' ');
    if (parts == NULL) return;
    size_t argc = 0;
    while (parts[argc] != NULL) ++argc;
    // Normalize only the command, preserving case-sensitive host paths.
    strtolower(parts[0], strlen(parts[0]));

    if (strcmp(parts[0], "disk_write") == 0 || strcmp(parts[0], "disk_read") == 0) {
        shell_disk_transfer(parts, argc, strcmp(parts[0], "disk_write") == 0);
    }
    else if (strcmp(parts[0], "disk_create") == 0) {
        unsigned int id;
        uint64_t size;
        if (argc >= 3) strtolower(parts[2], strlen(parts[2]));
        if (parts[1] == NULL || parts[2] == NULL || parts[3] != NULL ||
            vm_parse_disk_args(parts[1], parts[2], &id, &size) != 0) {
            fprintf(stderr, "Usage: disk_create <disk-id (0-255)> <size>[b|mb|gb]\n");
        }
        else {
            vm_create_disk_image(id, size);
        }
    }
    else if (strcmp(parts[0], "vm_init") == 0) {
        vm_settings = vm_get_settings(CONFIG_PATH);
        vm_set_settings(vm_settings, &vm_conf);

        uint32_t size;
        char* msize = &parts[1][0];
        if (!msize) size = vm_conf.mem_size;
        else size = strtoul(parts[1], NULL, 0);
        vm_init(size);
        printf("Initialized the VM with %lu bytes of available virtual memory.\n", ram_size(vm_memory.ram));
        printf("CPU speed set to %lu clock events/second\n", vm_conf.cycle_count);
    }
    else if (strcmp(parts[0], "boot") == 0) {
        vm_boot_sequence(vm_cpu, &vm_memory);
    }
    else if (strcmp(parts[0], "cycles") == 0) {
        if (vm_cpu == NULL) printf("CPU not initialized. intialize with vm_init first.\n");
        else {
            printf("Cycles since last run: %lu\n", CPU_get_cycles(vm_cpu));
        }
    }
    else if (strcmp(parts[0], "loadfile") == 0) {

        if (vm_memory.ram == NULL) printf("No virtual memory to load the file to. initialize with vm_init first.\n");
        else {
            int load = vm_load_code_file(vm_memory.ram, parts[1], &vm_cpu->registers->PC);
            switch(load) {
                case NOT_ENOUGH_MEMORY:
                printf("There isn't enough memory to load the file to. please allocate more memory.\n");
                break;
                case FILE_INCOMPLETE:
                printf("Warning: The file has not been completley loaded into memory.\n");
                break;
                case FILE_NOT_OPEN:
                printf("Couldn't open the requested file '%s'\n", parts[1]);
                break;
                case VM_SUCCESS:
                printf("Successfully loaded file into memory.\n");
                break;
            }
        }
    }
    else if (strcmp(parts[0], "loadbin") == 0) {
        if (vm_memory.ram == NULL) printf("No virtual memory to load the file to. initialize with vm_init first.\n");
        else {
            char* al = &parts[2][0];
            if (!al) {
                printf("for flat binary files, you must specify the address where the file will be loaded.\n");
            }
            else {
                uint32_t load_addr = (uint32_t) strtoul(parts[2], NULL, 0);
                int load = vm_load_binary_file(vm_memory.ram, parts[1], load_addr);
                switch(load) {
                    case NOT_ENOUGH_MEMORY:
                    printf("There isn't enough memory to load the file to. please allocate more memory.\n");
                    break;
                    case FILE_INCOMPLETE:
                    printf("Warning: The file has not been completley loaded into memory.\n");
                    break;
                    case FILE_NOT_OPEN:
                    printf("Couldn't open the requested file '%s'\n", parts[1]);
                    break;
                    case VM_SUCCESS:
                    printf("Successfully loaded file into memory.\n");
                    break;
                }
            }
        }
    }
    else if (strcmp(parts[0], "run") == 0) {
        vm_runp(vm_cpu, &vm_memory, vm_cpu->registers->PC);
    }
    else if (strcmp(parts[0], "memview") == 0) {
        if (parts[1] == NULL || parts[2] == NULL || parts[3] == NULL) {
            printf("Usage: memview <start_address> <count> <chunk_size>\n");
            return;
        }
        uint32_t start = (uint32_t) strtoul(parts[1], NULL, 0);
        int count = strtol(parts[2], NULL, 0);
        int chunk = strtol(parts[3], NULL, 0);
        char* s = mem_display(&vm_memory, start, count, chunk);
        if (s == NULL) printf("Error displaying memory. Either the start address is out of bounds or memory is not initialized.\n");
        else {
            printf("%s\n", s);
            free(s);
        }
    }
    else if (strcmp(parts[0], "regview") == 0) {
        char* s = display_registers(vm_cpu->registers);
        printf("%s\n", s);
        free(s);
    }

    else if (strcmp(parts[0], "memwrite") == 0) {
        if (parts[1] == NULL || parts[2] == NULL) {
            printf("Usage: memwrite <address> <value> [mode]\n");
            return;
        }
        uint32_t addr = strtoul(parts[1], NULL, 0);
        uint32_t val = strtoul(parts[2], NULL, 0);
        char* wmode = &parts[3][0];
        if (!wmode) printf("You need to specifiy the write mode.\n");
        else{
            char mode = *wmode;
            uint32_t wr = 0;
            switch (mode) {
                case 'b':
                    wr = mem_write_byte(&vm_memory, addr, val);
                    break;
                case 'w':
                    wr = mem_write_word(&vm_memory, addr, val);
                    break;
                case 'd':
                    wr = mem_write_dword(&vm_memory, addr, val);
                    break;
                default:
                    printf("Unknown write mode '%c'\n", mode);
                    break;
            }

            if (wr != MEM_WRITE_SUCCESS) printf("Unable to write value: %u to address: 0x%08X\n", val, addr);
        }
    }
    else if (strcmp(parts[0], "regwrite") == 0) {
        int index = reg_get_index(parts[1]);
        if (index == -1) printf("Unkown register alias: '%s'\n", parts[1]);
        else{
            uint32_t val = strtol(parts[2], NULL, 0);
            char* wmode = &parts[3][0];
            if (!wmode) printf("You need to specify the write mode.\n");
            else {
                char mode = *wmode;
                switch (mode) {
                    case 'b':
                        reg_write_b(vm_cpu->registers, index, val);
                        break;
                    case 'w':
                        reg_write_w(vm_cpu->registers, index / 2, val);
                        break;
                    case 'd':
                        reg_write_dw(vm_cpu->registers, index / 4, val);
                        break;
                    default:
                        printf("Unknown write mode '%c'\n", mode);
                        break;
                }
            }
        }
    }
    else if (strcmp(parts[0], "c") == 0) reg_clear_flags(vm_cpu->registers, FLG_T);
    else printf("Unkown command.\n");
    split_string_free(parts);
}
