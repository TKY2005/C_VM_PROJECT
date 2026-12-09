#include<stdlib.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdatomic.h>
#include<string.h>
#include<ctype.h>
#include<pthread.h>

#include<VM/vm.h>
#include<CPU/CPU.h>
#include<CPU/registers.h>
#include<Memory/memory.h>
#include<Memory/RAM.h>
#include<Memory/bios_rom.h>
#include<Memory/framebuffer.h>
#include<CPU/instruction_set.h>
#include<ISA_encoding_info.h>
#include<VM/vm_input.h>
#include<VM/vm_interrupts.h>
#include<VM/vm_settings.h>
#include<Timing/clock.h>

#include<utils/helpers.h>
#include<utils/tky_hashmap.h>

CPU* vm_cpu;
memory vm_memory;
bool ui_mode;
uint32_t vm_entry = 0;
tky_hashmap* vm_settings = NULL;
interrupt_controller vm_ic;
dc_thread* vm_dc = NULL;
pthread_t* timer_thread;
vm_display* display;
display_arg display_arguments = {0};
static atomic_bool reset_requested = ATOMIC_VAR_INIT(false);

void vm_init(int memsize) {
    if (vm_dc != NULL) {
        dc_destroy(vm_dc);
        vm_dc = NULL;
    }
    if (display != NULL) {
        if (window_close(display) != 0) return;
        display = NULL;
        display_arguments = (display_arg){0};
    }
    atomic_store(&reset_requested, false);
    if (vm_memory.ram != NULL && vm_memory.bios_rom != NULL && vm_memory.fb != NULL) mem_destroy(&vm_memory);
    if (vm_cpu) CPU_reset_state(vm_cpu);
    else {
        union registerfile* regfile = calloc(1, sizeof(union registerfile));    
        instruction* ins_set = setup_instruction_set();
        vm_cpu = CPU_init(regfile, ins_set);
    }
    vm_memory = mem_init(memsize);
    int load = load_BIOS_img(vm_conf.bios_path, vm_memory.bios_rom);
    if (load == BIOS_ERR_COULDNT_OPEN_FILE) {
        printf("Couldn't open the BIOS image file '%s'.\n", vm_conf.bios_path);
    }
    else if (load == BIOS_ERR_FILE_INCOMPLETE) {
        printf("warning: The BIOS image file '%s' has not been completley loaded into memory.\n", vm_conf.bios_path);
    }
    else if (load == BIOS_ERR_NOINIT) {
        printf("BIOS ROM is not initialized. Please initialize first using vm_init\n");
    }
    clock_configure(vm_conf.cycle_count);
    if (vm_clock_start() != 0) return;
    vm_entry = vm_conf.entrypoint;

    vm_ic = ic_init();
    vm_dc = dc_init();

    display = window_start();
    if (display == NULL) {
        fprintf(stderr, "Unable to allocate display state.\n");
        return;
    }
    display_arguments.d = display;
    display_arguments.fb = vm_memory.fb;

    int result = pthread_create(&display->update_thread, NULL, window_update, &display_arguments);
    if (result != 0) {
        fprintf(stderr, "Unable to start display thread (error %d).\n", result);
        window_close(display);
        display = NULL;
        display_arguments = (display_arg){0};
        return;
    }
    display->update_thread_started = true;
}

void vm_init_nomem() {
    atomic_store(&reset_requested, false);
    union registerfile* regfile = calloc(1, sizeof(union registerfile));
    
    instruction* ins_set = setup_instruction_set();
    vm_cpu = CPU_init(regfile, ins_set);
    clock_configure(vm_conf.cycle_count);
    if (vm_clock_start() != 0) return;
}

void vm_shutdown() {
    clock_shutdown();
    if (vm_dc != NULL) {
        dc_destroy(vm_dc);
        vm_dc = NULL;
    }
    if (display != NULL) {
        if (window_close(display) != 0) return;
        display = NULL;
        display_arguments = (display_arg){0};
    }
    CPU_destroy(vm_cpu);
    mem_destroy(&vm_memory);
    vm_free_settings(vm_settings);
    ic_free(&vm_ic);
}

void vm_request_reset(void) {
    atomic_store(&reset_requested, true);
}

bool vm_reset_pending(void) {
    return atomic_load(&reset_requested);
}

static int vm_boot_once(CPU* cpu, memory* mem) {
    cpu->registers->PC = vm_entry;
    cpu->state->CPU_RUNNING = 1;
    //reg_set_flags(cpu->registers, FLG_I); The Software should set this flag through 'sli' instruction
    return CPU_run(cpu, mem);
}

int vm_reset_sequence(CPU* cpu, memory* mem) {
    if (cpu == NULL || mem == NULL) return CPU_EXEC_FAILURE;
    clock_timer_stop(timer_thread);
    ic_reset(&vm_ic);
    CPU_reset_state(cpu);
    clock_reset();
    atomic_store(&reset_requested, false);
    return vm_boot_once(cpu, mem);
}

static int vm_finish_run(CPU* cpu, memory* mem, int result) {
    while (result == CPU_EXEC_RESET) result = vm_reset_sequence(cpu, mem);
    return result;
}

int vm_boot_sequence(CPU* cpu, memory* mem) {
    if (cpu == NULL || mem == NULL) return CPU_EXEC_FAILURE;
    return vm_finish_run(cpu, mem, vm_boot_once(cpu, mem));
}

int vm_runf(CPU* cpu, memory* mem, const char* filepath) {

    int read = vm_load_code_file(mem->ram, filepath, &cpu->registers->PC);

    if (read == NO_VALID_TARGET) {
        printf("File has been opened but couldn't be loaded into memory.\n");
        return VM_COULDNT_EXECUTE;
    }
    else if (read == FILE_NOT_OPEN) {
        printf("Couldn't open the requested file '%s'\n", filepath);
        return VM_COULDNT_EXECUTE;
    }

    cpu->state->CPU_RUNNING = 1;
    //reg_set_flags(cpu->registers, FLG_I); The Software should set this flag through 'sli' instruction
    int result = vm_finish_run(cpu, mem, CPU_run(cpu, mem));

    return result == CPU_EXEC_SUCCESS ? VM_SUCCESS : VM_COULDNT_EXECUTE;
}

int vm_load_code_file(RAM* target, const char* filepath, uint32_t* entry_dest) {
    
    FILE* src = fopen(filepath, "rb");
    if (src == NULL) return FILE_NOT_OPEN;
    if (target == NULL){
        fclose(src);
        return NO_VALID_TARGET;
    }

    fseek(src, 0, SEEK_END);
    long size = ftell(src);
    rewind(src);

    if (size > ram_size(target)){
        fclose(src);
        return NOT_ENOUGH_MEMORY;
    }

    uint8_t* metadata = malloc(METADATA_SIZE * sizeof(uint8_t));
    int metalen = fread(metadata, sizeof(uint8_t), METADATA_SIZE, src);
    
    // the entrypoint is stored in little endian format in the binary file metadata.
    // the VM understands only big endian format.
    // this reads the bytes of the entrypoint and reconstructs them in big endian format
    uint32_t entry_hh = metadata[metalen - 1];
    uint32_t entry_lh = metadata[metalen - 2];
    uint32_t entry_hl = metadata[metalen - 3];
    uint32_t entry_ll = metadata[metalen - 4];

    if(entry_dest != NULL) *entry_dest = (entry_ll) | (entry_hl << 8) | (entry_lh << 16) | (entry_hh << 24);
    free(metadata);

    long read = fread(target->mem, sizeof(uint8_t), size, src);

    if (read != size - METADATA_SIZE){
        fclose(src);
        return FILE_INCOMPLETE;
    }

    fclose(src);
    return VM_SUCCESS;
}

int vm_load_binary_file(RAM* target, const char* filepath, uint32_t load_addr) {
    FILE* src = fopen(filepath, "rb");
    if (src == NULL) return FILE_NOT_OPEN;
    if (target == NULL){
        fclose(src);
        return NO_VALID_TARGET;
    }

    fseek(src, 0, SEEK_END);
    long size = ftell(src);
    rewind(src);

    if (size > ram_size(target) - load_addr){
        fclose(src);
        return NOT_ENOUGH_MEMORY;
    }

    long read = fread(target->mem + load_addr, sizeof(uint8_t), size, src);

    if (read < size){
        fclose(src);
        return FILE_INCOMPLETE;
    }

    fclose(src);
    return VM_SUCCESS;
}

int vm_runp(CPU* cpu, memory* mem, uint32_t entry) {
    
    cpu->registers->PC = entry;
    cpu->state->CPU_RUNNING = 1;
    //reg_set_flags(cpu->registers, FLG_I); The Software should set this flag through 'sli' instruction

    int result = vm_finish_run(cpu, mem, CPU_run(cpu, mem));
    return result == CPU_EXEC_SUCCESS ? VM_SUCCESS : VM_COULDNT_EXECUTE;
}
