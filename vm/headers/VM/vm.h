#ifndef VM_H
#define VM_H

#include<CPU/CPU.h>
#include<Memory/memory.h>
#include<utils/tky_hashmap.h>
#include<VM/vm_interrupts.h>
#include<VM/vm_display.h>
#include<VM/disks.h>

#include<stdint.h>
#include<pthread.h>

#define VM_VER "4.0.0b"

// ERRORS: < 0
#define FILE_NOT_OPEN -1
#define NOT_ENOUGH_MEMORY -2
#define NO_VALID_TARGET -3
#define VM_COULDNT_EXECUTE -4
#define INTERRUPT_FLAG_DISABLED -5

// WARNINGS: > 0
#define FILE_INCOMPLETE 1

#define VM_SUCCESS 0

#define METADATA_SIZE 33

extern CPU* vm_cpu;
extern memory vm_memory;
extern bool ui_mode;
extern uint32_t vm_entry;
extern tky_hashmap* vm_settings;
extern interrupt_controller vm_ic;
extern dc_thread* vm_dc;
extern pthread_t* timer_thread;
extern vm_display* display;
extern display_arg display_arguments;

void vm_init(int memsize);
void vm_init_nomem();
int vm_load_code_file(RAM* target, const char* filepath, uint32_t* entry_dest);
int vm_load_binary_file(RAM* target, const char* filepath, uint32_t load_addr);

int vm_runp(CPU* cpu, memory* mem, uint32_t entry);
int vm_runf(CPU* cpu, memory* mem, const char* filepath);
int vm_boot_sequence(CPU* cpu, memory* mem);
int vm_reset_sequence(CPU* cpu, memory* mem);
void vm_request_reset(void);
bool vm_reset_pending(void);


void vm_shutdown();

void vm_shell();
void vm_run_shell_command(char* command);
void vm_debug_shell();

#endif
