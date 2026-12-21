#ifndef CPU_H
#define CPU_H

#include<stdint.h>
#include<stdarg.h>
#include<stdatomic.h>

#include<Memory/memory.h>
#include<CPU/registers.h>
#include<CPU/instruction_set.h>
#include<ISA_encoding_info.h>

#define ROM_START_ADDR 0xf9C00000u

#define POSINFINITY 0x7f800000u
#define NEGINFINITY 0xff800000u

#define CPU_EXEC_SUCCESS 0
#define CPU_EXEC_FAILURE -1
#define CPU_EXEC_RESET 1

#define CPU_EXCEPTION_HANDLER_IDX 0x00
#define CPU_DOUBLE_FAULT_HANDLER_IDX 0x10

#define CPU_DELIVERY_CLEAR 0
#define CPU_DELIVERY_EXCEPTION 1
#define CPU_DELIVERY_DF 2


#define CPU_EXCEPTION_DIVZERO 0x00
#define CPU_EXCEPTION_INVOP 0x01
#define CPU_EXCEPTION_CONVERSION 0x02
#define CPU_EXCEPTION_INTERRUPT_DELIVERY 0x03
#define CPU_EXCEPTION_CORRUPT_IVT_ENTRY 0x04
#define CPU_EXCEPTION_FAILED_ENTRY 0x05

#define CPU_DF_INTERRUPT_DELIVERY 0x00

#define CPU_UNDEFINED_OPCODE -1

#define SEGMENT_UNDEFINED 0
#define SEGMENT_CS_RELATIVE 1
#define SEGMENT_DS_RELATIVE 2
#define SEGMENT_SS_RELATIVE 3

#define INTERRUPT_ATTR_PRESENT      (1 << 7)
#define INTERRUPT_ATTR_TRAP_GATE    (1 << 0)
#define INTERRUPT_ATTR_RESERVED     ((1 << 1) | (1 << 2) | (1 << 3) | (1 << 4) | (1 << 5) | (1 << 6))

typedef enum {
    CPU_FLAG_OP_NONE = 0,
    CPU_FLAG_OP_ADD,
    CPU_FLAG_OP_SUB,
    CPU_FLAG_OP_BITWISE,
    CPU_FLAG_OP_SHIFT_LEFT,
    CPU_FLAG_OP_SHIFT_RIGHT
} CPU_FLAG_OP;

typedef enum {
    CPU_FLOAT_ADD,
    CPU_FLOAT_SUB,
    CPU_FLOAT_MUL,
    CPU_FLOAT_DIV,
    CPU_FLOAT_MOD
} CPU_FLOAT_OP;

typedef enum {
    BRANCH_ALWAYS, BRANCH_EQUAL, BRANCH_NOT_EQUAL, BRANCH_LESS,
    BRANCH_LESS_EQUAL, BRANCH_GREATER, BRANCH_GREATER_EQUAL,
    BRANCH_BELOW, BRANCH_CARRY, BRANCH_OVERFLOW, BRANCH_NOT_CARRY,
    BRANCH_NOT_OVERFLOW, BRANCH_ABOVE, BRANCH_ABOVE_EQUAL, BRANCH_BELOW_EQUAL,
    BRANCH_PARITY, BRANCH_NOT_PARITY
} branch_condition;

// Host execution state, separate from the guest's saved register flags.
typedef struct {
    uint8_t CPU_RUNNING;
    _Atomic uint8_t CPU_HALTED;
    uint8_t CPU_INTERRUPTED;
    uint8_t CPU_INTERRUPT_LINE_ENABLE;
    uint8_t CPU_PREVILEGED_MODE;
    uint8_t CPU_SEG_MODE_ACTIVE; // this is set when 'smode' is executed and cleared when 'amode' is executed.
    uint8_t CPU_EXCEPTION_DELIVERY_STATE;

    // the value of CPU_SEG_MODE_ACTIVE is copied here after a jmp instruction
    // this is the value that is actually checked when reading or writing
    uint8_t CPU_SEG_MODE;
} CPU_STATE;

typedef struct CPU {
    uint8_t arch;
	union registerfile* registers;
    CPU_STATE* state;
    instruction* instruction_set;
    // Opcode address before operand decoding advances PC.
    uint32_t current_instruction_pc;
    _Atomic uint64_t cycles_count;
} CPU;

// Initializes the CPU with the given registers and instructions set
CPU* CPU_init(union registerfile* regfile, instruction* ins_set);
// Resets the CPU state
void CPU_reset_state(CPU* cpu);
// when called the CPU will enter the fetch-decode-execute cycle starting at the memory address in PC register
int CPU_run(CPU* cpu, memory* mem);
// makes the CPU execute the instruction that corresponds to the opcode and increments the PC register
void CPU_exec_ins(CPU* cpu, memory* mem, uint8_t opcode);

void CPU_destroy(CPU* cpu);
// increments the PC register and returns its value
uint32_t CPU_step(CPU* cpu);
// increments the PC register (used as an event)
void CPU_step_e(void** arg);

int CPU_read_byte(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t* result);
int CPU_read_word(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t* result);
int CPU_read_dword(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t* result);

int CPU_write_byte(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t val);
int CPU_write_word(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t val);
int CPU_write_dword(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t val);

int CPU_read_byte_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t* result, vm_func_event e, void** args);
int CPU_read_word_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t* result, vm_func_event e, void** args);
int CPU_read_dword_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t* result, vm_func_event e, void** args);

int CPU_write_byte_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t val, vm_func_event e, void** args);
int CPU_write_word_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t val, vm_func_event e, void** args);
int CPU_write_dword_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t val, vm_func_event e, void** args);

uint32_t CPU_calc_segmented_addr(union registerfile* regs, uint8_t segment, uint32_t offset);

// Reads the opertypes byte and reads the rest of the instruction operands accordingly. puts the result in 'ins'
int CPU_read_operand_bytes(CPU* cpu, memory* mem, ins_encoding* ins);
// Advances past operands and decodes a present source operand
int CPU_advance_next(CPU* cpu, memory* mem, ins_encoding* ins);
// Reads the operand types byte and places the result in 'ins->operand_types'
int CPU_read_opertype(CPU* cpu, memory* mem, ins_encoding* ins);
// Reads the register select byte and places the result in 'ins->register_select'
int CPU_read_regselect(CPU* cpu, memory* mem, ins_encoding* ins);
// Reads the memory info byte and places the result in 'ins->displacement_info'
int CPU_read_dispinfo(CPU* cpu, memory* mem, ins_encoding* ins);

// Reads the memory displacement value, places it in 'ins->disp_val', and increments the PC register
int CPU_read_displacement_value(CPU* cpu, memory* mem, ins_encoding* ins);
// Reads a symbol, places it in 'ins->sym', and incremets the PC register
int CPU_read_sym(CPU* cpu, memory* mem, ins_encoding* ins);

// Reads an 8-bit immediate, places it in 'ins->imm_val', and increments the PC register
int CPU_read_imm8(CPU* cpu, memory* mem, ins_encoding* ins);
// Reads a 16-bit immediate, places it in 'ins->imm_val', and increments the PC register
int CPU_read_imm16(CPU* cpu, memory* mem, ins_encoding* ins);
// Reads a 32-bit immediate, places it in 'ins->imm_val', and increments the PC register
int CPU_read_imm32(CPU* cpu, memory* mem, ins_encoding* ins);

// Pushes the cpu flags, CS & PC registers to the stack, calculates the ISR address using 'icode' and jumps to that address
int CPU_interrupt(CPU* cpu, memory* mem, uint8_t icode);
// Saves the opcode address in PCEXCEP, sets EXPR and triggers interrupt 0x00.
int CPU_exception(CPU* cpu, memory* mem, uint8_t expcode);
// Pushes the guest register flags to the stack
int CPU_push_flags(CPU* cpu, memory* mem);
// Pops the guest register flags from the stack
int CPU_pop_flags(CPU* cpu, memory* mem);

// reads the lh_select bit for 8-bit registers in 'reg' and returns the result
int CPU_check_lh_8bit(REG_SELECT* reg, uint8_t operselect);
// reads the register select bits for 8-bit registers in 'reg' and returns the result
int CPU_get_regcode_8bit(REG_SELECT* reg, uint8_t operselect);

// reads the 'ins->opertype.dest_type' field, fetches the operand value accordingly and returns the result
uint32_t CPU_decode_dest(CPU* cpu, memory* mem, ins_encoding* ins);
// reads the 'ins->opertype.src_type' field, fetches the operand value accordingly and returns the result
uint32_t CPU_decode_src(CPU* cpu, memory* mem, ins_encoding* ins);
// goes to the given address in 'ins->sym' reads a number of bytes and places the value in 'result'
int CPU_deref_sym(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t* result);
// writes the given value to the destination operand accordingly
int CPU_write_dest(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t val);
// Checks register selectors; source=1 selects source, source=0 selects destination
int CPU_valid_conversion_register(ins_encoding* ins, int source);
// Reads a validated register/memory operand; returns 1 on success, 0 on a failed read
int CPU_read_sized_operand(CPU* cpu, memory* mem, ins_encoding* ins, int source, uint32_t* value);
// Writes a validated word/dword destination; returns 1 on success, 0 on a failed write
int CPU_write_conversion_result(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t value);
// Decodes and validates a unary 32-bit conversion operand; returns 1 on success, 0 on failure
int CPU_read_conversion(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t* value);
// Evaluates binary32 bits using nearest-even rounding; preserves the host FP environment/errno
// Returns 1 on success and reports FFLG_* exceptions; 0 on failure. NaNs are canonicalized.
int CPU_float_binary32(CPU_FLOAT_OP operation, uint32_t left, uint32_t right, uint32_t* result, uint8_t* raised_flags);
// Decodes validated binary32 operands; returns 1 on success and 0 on failure
int CPU_read_float_operands(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t* left, uint32_t* right);
// Compares binary32 operands into Z/C/P, clears N/O, preserves control flags and fflags
void CPU_float_compare(CPU* cpu, memory* mem);
// Copies fflags into a 32-bit register without changing either flag register
void CPU_get_float_flags(CPU* cpu, memory* mem);
// Executes float arithmetic, preserving regular flags and accumulating sticky fflags
void CPU_float_arithmetic(CPU* cpu, memory* mem, CPU_FLOAT_OP operation);
// decrements the SP register by 4 and writes a 32-bit value to the address pointed to by SP
int CPU_stack_push(CPU* cpu, memory* mem, uint32_t val);
// reads a 32-bit value from the address pointed to by SP and increments SP by 4
int CPU_stack_pop(CPU* cpu, memory* mem, uint32_t* result);
// Changes the value of the PC register to the given jump address
void CPU_jump_addr(CPU* cpu, uint32_t jmpaddr);
// Tests the current flags against a branch condition
int CPU_branch_condition(CPU* cpu, branch_condition condition);
// Performs a conditional call/jump or consumes the skipped instruction's operands
void CPU_conditional_transfer(CPU* cpu, memory* mem, branch_condition condition, int is_call);
// Pushes the current PC register value to the address pointed to by SP and changes the PC value to the given call address
void CPU_call_addr(CPU* cpu, memory* mem, uint32_t calladdr);
// Returns the sign bit or full-width mask for an 8/16/32-bit operand
uint32_t CPU_flag_sign_mask(uint8_t width_bits);
uint32_t CPU_flag_width_mask(uint8_t width_bits);
// Sets zero/negative flags from the width-limited result
void CPU_update_common_flags(CPU* cpu, uint32_t val, uint8_t width_bits);
// Sets carry/overflow flags specifically for addition, subtraction or shifts
void CPU_update_add_flags(CPU* cpu, uint32_t dest, uint32_t src, uint32_t val, uint8_t width_bits);
void CPU_update_sub_flags(CPU* cpu, uint32_t dest, uint32_t src, uint32_t val, uint8_t width_bits);
void CPU_update_shift_flags(CPU* cpu, uint32_t dest, uint32_t count, uint32_t val, uint8_t width_bits, int shift_left);
// Updates the flags for 8-bit operations
void CPU_update_flags8(CPU* cpu, uint8_t dest, uint8_t src, uint8_t val);
// Updates the flags for 16-bit operations
void CPU_update_flags16(CPU* cpu, uint16_t dest, uint16_t src, uint16_t val);
// Updates the flags for 32-bit operations
void CPU_update_flags32(CPU* cpu, uint32_t dest, uint32_t src, uint32_t val);
// Resets the flags and updates its value according to the destination operand and operation type
void CPU_update_flags(CPU* cpu, ins_encoding* ins, uint32_t dest, uint32_t src, uint32_t val, CPU_FLAG_OP operation);
// returns the number of cycles elapsed since the last run
uint64_t CPU_get_cycles(CPU* cpu);

// returns the effective address using the formula: base + (index * scale) + displacement
uint32_t CPU_calc_addr(CPU* cpu, ins_encoding* ins);

int CPU_get_reg_idx(int idx);
int CPU_get_base_idx(int base);

int CPU_dest_is_reg(uint8_t dest);
int CPU_src_is_reg(uint8_t src);
int CPU_dest_is_mem(uint8_t dest);
int CPU_src_is_mem(uint8_t src);
int CPU_dest_is_num(uint8_t dest);
int CPU_src_is_num(uint8_t src);

int CPU_dest_size(uint8_t dest);
int CPU_src_size(uint8_t src);

int CPU_destsize_32(uint8_t dest);
int CPU_destsize_16(uint8_t dest);
int CPU_destsize_8(uint8_t dest);

int CPU_srcsize_32(uint8_t src);
int CPU_srcsize_16(uint8_t src);
int CPU_srcsize_8(uint8_t src);


void CPU_write_out(CPU* cpu, memory* mem, const char* txt, ...);

void CPU_fail(CPU* cpu, const char* msg, ...);

#endif
