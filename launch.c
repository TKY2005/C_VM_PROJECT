#include<CPU/CPU.h>
#include<Memory/memory.h>
#include<VM/vm.h>
#include<VM/vm_settings.h>
#include<VM/vm_shell.h>
#include<VM/disk_image.h>
#include<CPU/registers.h>
#include<utils/tky_hashmap.h>
#include<debuglogger.h>

#include<stdlib.h>
#include<string.h>

int main(int argc, char** argv) {
    char* positional_args[2];
    int positional_count = 0;
    int disks_created = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0) {
            dolog = 1;
        }
        else if (strcmp(argv[i], "-dc") == 0 || strcmp(argv[i], "--disk-create") == 0) {
            unsigned int id;
            uint64_t size;
            if (argc - i < 3 || vm_parse_disk_args(argv[i + 1], argv[i + 2], &id, &size) != 0) {
                fprintf(stderr, "Usage: %s %s <disk-id (0-255)> <size>[b|mb|gb]\n", argv[0], argv[i]);
                return EXIT_FAILURE;
            }
            if (vm_create_disk_image(id, size) != 0) return EXIT_FAILURE;
            disks_created = 1;
            i += 2;
        }
        else if (positional_count < 2) {
            positional_args[positional_count++] = argv[i];
        }
    }

    if (disks_created && positional_count == 0) return EXIT_SUCCESS;

    log_init();
    if (positional_count == 0) {
        printd("Starting from shell.\n");
        vm_shell();
    }
    else {
        printd("Starting from file '%s'\n", positional_args[0]);
        vm_settings = vm_get_settings(CONFIG_PATH);
        vm_set_settings(vm_settings, &vm_conf);
        vm_init(vm_conf.mem_size);
        
        vm_load_binary_file(vm_memory.ram, positional_args[0],
                            positional_count > 1 ? strtoul(positional_args[1], NULL, 0) : 0);
        vm_boot_sequence(vm_cpu, &vm_memory);
        vm_shutdown();
    }
    log_close();
    return 0;
}
