#include<CPU/CPU.h>
#include<Memory/memory.h>
#include<CPU/registers.h>
#include<CPU/instruction_set.h>
#include<ISA_encoding_info.h>
#include<debuglogger.h>
#include<VM/vm.h>
#include<VM/vm_settings.h>
#include<VM/vm_interrupts.h>
#include<Timing/clock.h>

#include<stdarg.h>
#include<stdlib.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<float.h>
#include<fenv.h>
#include<math.h>
#include<errno.h>
#if defined(__SSE__)
#include<xmmintrin.h>
#endif

_Static_assert(sizeof(float) == sizeof(uint32_t) && FLT_RADIX == 2 &&
    FLT_MANT_DIG == 24 && FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128,
    "TKY floating-point instructions require an IEEE 754 binary32 host float");

_Static_assert(offsetof(union registerfile, EXPREG) == 64 &&
    offsetof(union registerfile, rflags) == 65 && offsetof(union registerfile, fflags) == 66 &&
    offsetof(union registerfile, PCEXCEP) == 60,
    "Status registers must follow the existing dword register layout");

CPU* CPU_init(union registerfile* regfile, instruction* ins_set) {
    CPU* cpu = malloc(sizeof(CPU));

    cpu->arch = 32;
    if(regfile == NULL) cpu->registers = calloc(1, sizeof(union registerfile));
    else cpu->registers = regfile;

    cpu->state = calloc(1, sizeof(CPU_STATE));
    atomic_init(&cpu->state->CPU_HALTED, 0);

    cpu->instruction_set = ins_set;
    cpu->current_instruction_pc = 0;
    atomic_init(&cpu->cycles_count, 0);

    return cpu;
}

void CPU_reset_state(CPU* cpu) {
    cpu->current_instruction_pc = 0;
    memset(cpu->registers, 0, sizeof(*cpu->registers));
    /*cpu->state->CPU_RUNNING = 0;
    atomic_store(&cpu->state->CPU_HALTED, 0);
    cpu->state->CPU_INTERRUPTED = 0;
    cpu->state->CPU_INTERRUPT_LINE_ENABLE = 0;
    cpu->state->CPU_PREVILEGED_MODE = 0;
    cpu->state->CPU_EXCEPTION_DELIVERY_STATE = CPU_DELIVERY_CLEAR;
    cpu->state->CPU_SEG_MODE_ACTIVE = 0;
    cpu->state->CPU_SEG_MODE = 0;*/
    memset(cpu->state, 0, sizeof(CPU_STATE));
    atomic_store(&cpu->cycles_count, 0);
}

void CPU_destroy(CPU* cpu) {
    if (cpu){
        free(cpu->instruction_set);
        free(cpu->registers);
        free(cpu->state);
        free(cpu);
    }
}

int CPU_run(CPU* cpu, memory* mem) {
    atomic_store(&cpu->cycles_count, 0);
    clock_reset();
    if (clock_timer_start(vm_conf.timer_interval) == NULL) return CPU_EXEC_FAILURE;


    while (cpu->state->CPU_RUNNING && !cpu->state->CPU_HALTED && !vm_reset_pending()) {

        uint8_t opcode = 0;
        //int read = mem_read_byte(mem, cpu->registers->PC, &opcode);
        int read = CPU_read_byte(cpu, mem, cpu->registers->PC, SEGMENT_CS_RELATIVE, &opcode);

        if (read == MEM_READ_FAILURE) {
            // error handling
        }
        else {
            printd("Executing instruction 0x%02X at address: 0x%08X\n", opcode, cpu->registers->PC);
            if (reg_check_flag(cpu->registers, FLG_T)) vm_debug_shell();
            CPU_exec_ins(cpu, mem, opcode);
        }

        interrupt_handler:

        int interrupt_pending = ic_interrupt_line_status(&vm_ic);
        if (interrupt_pending < 0) {
            CPU_fail(cpu, "Unable to check interrupt line.\n");
        }
        else if (interrupt_pending && reg_check_flag(cpu->registers, FLG_I)) {
            int icode = ic_interrupt_acknowledge(&vm_ic);
            if (icode < 0) CPU_fail(cpu, "Unable to acknowledge interrupt.\n");
            else {
                
                cpu->registers->PC--;
                CPU_interrupt(cpu, mem, (uint8_t) icode);
                CPU_step(cpu);
            }
        }
    }

    // Eligible hardware interrupts clear CPU_HALTED in ic_interrupt_enqueue.
    // Waiting consumes no guest cycles and leaves wake eligibility to the IC.
    if (cpu->state->CPU_HALTED && !vm_reset_pending()) {
        while (cpu->state->CPU_HALTED && !vm_reset_pending()) {}
        if (vm_reset_pending()) goto run_finished;
        // Halted wall time must not become a CPU pacing catch-up burst.
        clock_reset();
        goto interrupt_handler;
    }
    
    run_finished:
    clock_timer_stop(timer_thread);
    ic_reset(&vm_ic);
    return vm_reset_pending() ? CPU_EXEC_RESET : CPU_EXEC_SUCCESS;
}

void CPU_exec_ins(CPU* cpu, memory* mem, uint8_t opcode) {
    cpu->current_instruction_pc = cpu->registers->PC;
    instruction ins = cpu->instruction_set[opcode];
    if (ins == NULL) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_INVOP);
        CPU_step(cpu);
        char buff[2048] = {0};
        sprintf(buff, "The CPU requested instruction with opcode: 0x%02X but it isn't defined.\n", opcode);
        printd(buff);
        //CPU_fail(cpu, buff);
    }
    else {
        ins(cpu, mem);
        CPU_step(cpu);
    }
}

uint32_t CPU_step(CPU* cpu) {
    cpu->registers->PC++;
    atomic_fetch_add(&cpu->cycles_count, 1);
    if (vm_conf.cycle_count != 0) 
        clock_tick();
    return cpu->registers->PC;
}
void CPU_step_e(void** arg) {
    CPU* cpu = (CPU*) arg[0];

    cpu->registers->PC++;
    atomic_fetch_add(&cpu->cycles_count, 1);
    if (vm_conf.cycle_count != 0) 
        clock_tick();
    return;
}

uint32_t CPU_calc_segmented_addr(union registerfile* regs, uint8_t segment, uint32_t offset) {
    uint32_t base = 0x00;
    switch (segment) {
        case SEGMENT_CS_RELATIVE:
            base = regs->CS;
            break;
        case SEGMENT_DS_RELATIVE:
            base = regs->DS;
            break;
        case SEGMENT_SS_RELATIVE:
            base = regs->SS;
            break;
        default:
            base = 0;
            break;
    }

    return base + offset;
    
}

// SEGMENT_UNDEFINED explicitly bypasses segmentation for absolute accesses.
static uint32_t CPU_resolve_addr(CPU* cpu, uint32_t addr, uint8_t segment) {
    if (!cpu->state->CPU_SEG_MODE || segment == SEGMENT_UNDEFINED) return addr;
    return CPU_calc_segmented_addr(cpu->registers, segment, addr);
}

// The encoded base selects the segment; index-only and direct operands use DS.
static uint8_t CPU_operand_segment(const ins_encoding* ins) {
    if (!ins->dispinfo.reg_enable) return SEGMENT_DS_RELATIVE;
    switch (ins->dispinfo.base) {
        case CS:
        case DS:
        case SS:
            return SEGMENT_UNDEFINED;
        case SP:
        case BP:
            return SEGMENT_SS_RELATIVE;
        case SI:
        case DI:
        default:
            return SEGMENT_DS_RELATIVE;
    }
}

int CPU_read_byte(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t* result) {
    return mem_read_byte(mem, CPU_resolve_addr(cpu, addr, segment), result);
}

int CPU_write_byte(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t val) {
    return mem_write_byte(mem, CPU_resolve_addr(cpu, addr, segment), val);
}

int CPU_read_word(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t* result) {
    return mem_read_word(mem, CPU_resolve_addr(cpu, addr, segment), result);
}

int CPU_read_dword(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t* result) {
    return mem_read_dword(mem, CPU_resolve_addr(cpu, addr, segment), result);
}

int CPU_write_word(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t val) {
    return mem_write_word(mem, CPU_resolve_addr(cpu, addr, segment), val);
}

int CPU_write_dword(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t val) {
    return mem_write_dword(mem, CPU_resolve_addr(cpu, addr, segment), val);
}

int CPU_read_byte_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t* result, vm_func_event e, void** args) {
    return mem_read_byte_e(mem, CPU_resolve_addr(cpu, addr, segment), result, e, args);
}

int CPU_read_word_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t* result, vm_func_event e, void** args) {
    return mem_read_word_e(mem, CPU_resolve_addr(cpu, addr, segment), result, e, args);
}

int CPU_read_dword_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t* result, vm_func_event e, void** args) {
    return mem_read_dword_e(mem, CPU_resolve_addr(cpu, addr, segment), result, e, args);
}

int CPU_write_byte_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint8_t val, vm_func_event e, void** args) {
    return mem_write_byte_e(mem, CPU_resolve_addr(cpu, addr, segment), val, e, args);
}

int CPU_write_word_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint16_t val, vm_func_event e, void** args) {
    return mem_write_word_e(mem, CPU_resolve_addr(cpu, addr, segment), val, e, args);
}

int CPU_write_dword_e(CPU* cpu, memory* mem, uint32_t addr, uint8_t segment, uint32_t val, vm_func_event e, void** args) {
    return mem_write_dword_e(mem, CPU_resolve_addr(cpu, addr, segment), val, e, args);
}

int CPU_read_operand_bytes(CPU* cpu, memory* mem, ins_encoding* ins) {

    int oper = CPU_read_opertype(cpu, mem, ins);
    if (oper == MEM_READ_FAILURE) return oper;

    else {
        uint8_t dest = ins->opertype.dest_type; uint8_t src = ins->opertype.src_type;

        if ( CPU_dest_is_reg(dest) || CPU_src_is_reg(src) ) {
            int reg = CPU_read_regselect(cpu, mem, ins);
            if (reg == MEM_READ_FAILURE) return reg;
        }
        if ( CPU_dest_is_mem(dest) || CPU_src_is_mem(src) ) {

            int disp = CPU_read_dispinfo(cpu, mem, ins);
    
            if (disp == MEM_READ_FAILURE) return disp;
            else {
                if (ins->dispinfo.disp_enable) {
                    CPU_step(cpu);
                    int read = CPU_read_displacement_value(cpu, mem, ins);
                    cpu->registers->PC--; // we have to sub 1 because PC gets automatically incremented after each instruction
                    if (read == MEM_READ_FAILURE) return read;
                }
            }
        }
        if ( CPU_dest_is_num(dest) || CPU_src_is_num(src) ) {
            CPU_step(cpu);
            int read;
            if (CPU_dest_is_num(dest) || CPU_destsize_32(dest)) read = CPU_read_imm32(cpu, mem, ins);
            else if (CPU_destsize_16(dest)) read = CPU_read_imm16(cpu, mem, ins);
            else if (CPU_destsize_8(dest)) read = CPU_read_imm8(cpu, mem, ins);
            else read = CPU_read_imm32(cpu, mem, ins);
            cpu->registers->PC--;
            if (read == MEM_READ_FAILURE) return read;
        }

        // our last assumption is there is an symbol and read the next 4 bytes
        if ((dest == UNKNOWN && ins->single_oper) || (src == UNKNOWN && dest != UNKNOWN && !ins->single_oper)) { 
            ins->symflg = 1;
            CPU_step(cpu);
            int read = CPU_read_sym(cpu, mem, ins);
            cpu->registers->PC--;
            if (read == MEM_READ_FAILURE) return read;
        }
    }
    return MEM_READ_SUCCESS;
}

int CPU_read_opertype(CPU* cpu, memory* mem, ins_encoding* ins) {

    //int read = mem_read_byte(mem, CPU_step(cpu), &ins->operand_types);
    return CPU_read_byte(cpu, mem, CPU_step(cpu), SEGMENT_CS_RELATIVE, &ins->operand_types);
}
int CPU_read_regselect(CPU* cpu, memory* mem, ins_encoding* ins) {

    //int read = mem_read_byte(mem, CPU_step(cpu), &ins->register_select);
    return CPU_read_byte(cpu, mem, CPU_step(cpu), SEGMENT_CS_RELATIVE, &ins->register_select);
}
int CPU_read_dispinfo(CPU* cpu, memory* mem, ins_encoding* ins) {

    //int read = mem_read_byte(mem, CPU_step(cpu), &ins->displacement_info);
    return CPU_read_byte(cpu, mem, CPU_step(cpu), SEGMENT_CS_RELATIVE, &ins->displacement_info);
}

int CPU_advance_next(CPU* cpu, memory* mem, ins_encoding* ins) {
    CPU_read_operand_bytes(cpu, mem, ins);
    if (ins->opertype.src_type != UNKNOWN) {
        CPU_decode_src(cpu, mem, ins);
    }
}

int CPU_read_imm8(CPU* cpu, memory* mem, ins_encoding* ins) {
    //return mem_read_byte_e(mem, cpu->registers->PC, (uint8_t*) &ins->imm_val, CPU_step_e, (void*) &cpu);
    return CPU_read_byte_e(cpu, mem, cpu->registers->PC, SEGMENT_CS_RELATIVE, (uint8_t*) &ins->imm_val, CPU_step_e, (void*) &cpu);
}
int CPU_read_imm16(CPU* cpu, memory* mem, ins_encoding* ins) {
    //return mem_read_word_e(mem, cpu->registers->PC, (uint16_t*) &ins->imm_val, CPU_step_e, (void*) &cpu);
    return CPU_read_word_e(cpu, mem, cpu->registers->PC, SEGMENT_CS_RELATIVE, (uint16_t*) &ins->imm_val, CPU_step_e, (void*) &cpu);
}
int CPU_read_imm32(CPU* cpu, memory* mem, ins_encoding* ins) {
    //return mem_read_dword_e(mem, cpu->registers->PC, &ins->imm_val, CPU_step_e, (void*) &cpu);
    return CPU_read_dword_e(cpu, mem, cpu->registers->PC, SEGMENT_CS_RELATIVE, &ins->imm_val, CPU_step_e, (void*) &cpu);
}

int CPU_interrupt(CPU* cpu, memory* mem, uint8_t icode) {

    uint32_t ivtr_base = cpu->registers->IVTR;

    uint32_t interrupt_index = 0;

    if (cpu->state->CPU_SEG_MODE) {
        uint32_t seg        = 0;
        uint32_t offset     = 0;
        uint8_t attr        = 0;

        interrupt_index = ivtr_base + (icode * 12);

        if (mem_read_dword(mem, interrupt_index, &seg) != MEM_READ_SUCCESS ) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_INTERRUPT_DELIVERY);
        }
        if (mem_read_dword(mem, interrupt_index + 4, &offset) != MEM_READ_SUCCESS){
            return CPU_exception(cpu, mem, CPU_EXCEPTION_INTERRUPT_DELIVERY);
        }
        if (mem_read_byte(mem, interrupt_index + 8, &attr) != MEM_READ_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_INTERRUPT_DELIVERY);
        }

        if ((attr & INTERRUPT_ATTR_PRESENT) == 0) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_CORRUPT_IVT_ENTRY);
        }

        // check for false positives
        if ((attr & INTERRUPT_ATTR_RESERVED) != 0) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_CORRUPT_IVT_ENTRY);
        }

        if (CPU_stack_push(cpu, mem, cpu->registers->PC) != MEM_WRITE_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_FAILED_ENTRY);
        }
        if (CPU_stack_push(cpu, mem, cpu->registers->CS) != MEM_WRITE_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_FAILED_ENTRY);
        }
        if (CPU_push_flags(cpu, mem) != MEM_WRITE_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_FAILED_ENTRY);
        }

        // interrupt gate clears the interrupt flag. trap gate preserves it.
        if ((attr & INTERRUPT_ATTR_TRAP_GATE) == 0) {
            reg_clear_flags(cpu->registers, FLG_I);
        }

        cpu->registers->CS = seg;
        CPU_jump_addr(cpu, offset);
    }
    else { // absolute mode interrupts
        uint32_t interrupt_addr = 0;
        interrupt_index = ivtr_base + (icode * 4);
        if(mem_read_dword(mem, interrupt_index, &interrupt_addr) != MEM_READ_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_INTERRUPT_DELIVERY);
        }

        if (CPU_stack_push(cpu, mem, cpu->registers->PC) != MEM_WRITE_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_FAILED_ENTRY);
        }
        if (CPU_stack_push(cpu, mem, cpu->registers->CS) != MEM_WRITE_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_FAILED_ENTRY);
        }
        if (CPU_push_flags(cpu, mem) != MEM_WRITE_SUCCESS) {
            return CPU_exception(cpu, mem, CPU_EXCEPTION_FAILED_ENTRY);
        }
        reg_clear_flags(cpu->registers, FLG_I);
        CPU_jump_addr(cpu, interrupt_addr);
    }
}

int CPU_exception(CPU* cpu, memory* mem, uint8_t expcode) {
    cpu->registers->PCEXCEP = cpu->current_instruction_pc;
    cpu->registers->EXPREG = expcode;

    switch (cpu->state->CPU_EXCEPTION_DELIVERY_STATE) {
        case CPU_DELIVERY_CLEAR: {
            cpu->state->CPU_EXCEPTION_DELIVERY_STATE = CPU_DELIVERY_EXCEPTION;
            CPU_interrupt(cpu, mem, CPU_EXCEPTION_HANDLER_IDX);
            break;
        }
        case CPU_DELIVERY_EXCEPTION: {
            cpu->state->CPU_EXCEPTION_DELIVERY_STATE = CPU_DELIVERY_DF;
            uint8_t icode = 0;
            switch(expcode) { // temp arrangement. different exceptions can lead to different escalations.
                case CPU_EXCEPTION_DIVZERO:
                case CPU_EXCEPTION_INVOP:
                case CPU_EXCEPTION_CONVERSION:
                case CPU_EXCEPTION_INTERRUPT_DELIVERY:
                case CPU_EXCEPTION_CORRUPT_IVT_ENTRY:
                case CPU_EXCEPTION_FAILED_ENTRY:
                    icode = CPU_DF_INTERRUPT_DELIVERY;
                    break;

                default:
                    break;
            }
            cpu->registers->EXPREG = icode;
            CPU_interrupt(cpu, mem, CPU_DOUBLE_FAULT_HANDLER_IDX);
            break;
        }
        case CPU_DELIVERY_DF:
            // we can add some diagnostic info later.
            printf("TRIPLE FAULT ENCOUNTERED. EXECUTION HALTED.\n");
            reg_set_flags(cpu->registers, FLG_T);
            vm_debug_shell();
            vm_request_reset();
            return 0;
    }
    cpu->state->CPU_EXCEPTION_DELIVERY_STATE = CPU_DELIVERY_CLEAR;
}

int CPU_push_flags(CPU* cpu, memory* mem) {
    return CPU_stack_push(cpu, mem, cpu->registers->rflags);
}

int CPU_pop_flags(CPU* cpu, memory* mem) {
    uint32_t x = 0;
    CPU_stack_pop(cpu, mem, &x);

    cpu->registers->rflags = (uint8_t) x;
}

int CPU_check_lh_8bit(REG_SELECT* reg, uint8_t operselect) {
    if (operselect == SRC) return reg->src & LH_CHECK;
    else if (operselect == DEST) return reg->dest & LH_CHECK;
    else return -1;
}
int CPU_get_regcode_8bit(REG_SELECT* reg, uint8_t operselect) {
    if (operselect == SRC) return reg->src & REG_CHECK;
    else if (operselect == DEST) return reg->dest & REG_CHECK;
    else return -1;
}

int CPU_deref_sym(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t* result) {
    if (CPU_destsize_8(ins->opertype.dest_type)) return CPU_read_byte(cpu, mem, ins->sym, SEGMENT_DS_RELATIVE, (uint8_t*) result);
    if (CPU_destsize_16(ins->opertype.dest_type)) return CPU_read_word(cpu, mem, ins->sym, SEGMENT_DS_RELATIVE, (uint16_t*) result);
    return CPU_read_dword(cpu, mem, ins->sym, SEGMENT_DS_RELATIVE, result);
}

int CPU_stack_push(CPU* cpu, memory* mem, uint32_t val) {
    cpu->registers->SP -= 4;
    //int wr = mem_write_dword(mem, cpu->registers->SP, val);
    return CPU_write_dword(cpu, mem, cpu->registers->SP, SEGMENT_SS_RELATIVE, val);
}

int CPU_stack_pop(CPU* cpu, memory* mem, uint32_t* result) {
    //int rd = mem_read_dword(mem, cpu->registers->SP, result);
    int rd = CPU_read_dword(cpu, mem, cpu->registers->SP, SEGMENT_SS_RELATIVE, result);
    cpu->registers->SP += 4;
    return rd;
}

void CPU_jump_addr(CPU* cpu, uint32_t jmpaddr) {
    cpu->registers->PC = jmpaddr - 1; // sub 1 because the PC is auto incremented after each instruction
    cpu->state->CPU_SEG_MODE = cpu->state->CPU_SEG_MODE_ACTIVE;
}

int CPU_branch_condition(CPU* cpu, branch_condition condition) {
    int z = reg_check_flag(cpu->registers, FLG_Z) != 0;
    int n = reg_check_flag(cpu->registers, FLG_N) != 0;
    int c = reg_check_flag(cpu->registers, FLG_C) != 0;
    int o = reg_check_flag(cpu->registers, FLG_O) != 0;
    switch (condition) {
        case BRANCH_ALWAYS: return 1;
        case BRANCH_EQUAL: return z;
        case BRANCH_NOT_EQUAL: return !z;
        case BRANCH_LESS: return n != o;
        case BRANCH_LESS_EQUAL: return z || (n != o);
        case BRANCH_GREATER: return !z && (n == o);
        case BRANCH_GREATER_EQUAL: return n == o;
        case BRANCH_BELOW:
        case BRANCH_CARRY: return c;
        case BRANCH_NOT_CARRY: return !c;
        case BRANCH_OVERFLOW: return o;
        case BRANCH_NOT_OVERFLOW: return !o;
        case BRANCH_ABOVE: return !c && !z;
        case BRANCH_ABOVE_EQUAL: return !c;
        case BRANCH_BELOW_EQUAL: return c || z;
        case BRANCH_PARITY: return reg_check_flag(cpu->registers, FLG_P) != 0;
        case BRANCH_NOT_PARITY: return reg_check_flag(cpu->registers, FLG_P) == 0;
        default: return 0;
    }
}

void CPU_conditional_transfer(CPU* cpu, memory* mem, branch_condition condition, int is_call) {
    if (CPU_branch_condition(cpu, condition)) {
        if (is_call) _call(cpu, mem);
        else _jmp(cpu, mem);
    } else {
        ins_encoding skipped = {.single_oper = 1};
        if (CPU_read_operand_bytes(cpu, mem, &skipped) == MEM_READ_FAILURE)
            CPU_fail(cpu, "Invalid branch operand @ 0x%08X.", cpu->registers->PC);
    }
}

void CPU_call_addr(CPU* cpu, memory* mem, uint32_t calladdr) {

    CPU_stack_push(cpu, mem, cpu->registers->PC);
    CPU_jump_addr(cpu, calladdr);
}

uint32_t CPU_flag_sign_mask(uint8_t width_bits) {
    switch (width_bits) {
        case 8: return 0x80u;
        case 16: return 0x8000u;
        case 32: return 0x80000000u;
        default: return 0u;
    }
}

uint32_t CPU_flag_width_mask(uint8_t width_bits) {
    switch (width_bits) {
        case 8: return 0xffu;
        case 16: return 0xffffu;
        case 32: return 0xffffffffu;
        default: return 0u;
    }
}

void CPU_update_common_flags(CPU* cpu, uint32_t val, uint8_t width_bits) {
    uint32_t width_mask = CPU_flag_width_mask(width_bits);
    uint32_t sign_mask = CPU_flag_sign_mask(width_bits);
    val &= width_mask;
    if (val == 0) reg_set_flags(cpu->registers, FLG_Z);
    if ((val & sign_mask) != 0) reg_set_flags(cpu->registers, FLG_N);
}

void CPU_update_flags8(CPU* cpu, uint8_t dest, uint8_t src, uint8_t val) {
    reg_reset_arithmetic_flags(cpu->registers);
    CPU_update_common_flags(cpu, (uint32_t) val, 8);
    CPU_update_add_flags(cpu, dest, src, val, 8);
}
void CPU_update_flags16(CPU* cpu, uint16_t dest, uint16_t src, uint16_t val) {
    reg_reset_arithmetic_flags(cpu->registers);
    CPU_update_common_flags(cpu, (uint32_t) val, 16);
    CPU_update_add_flags(cpu, dest, src, val, 16);
}
void CPU_update_flags32(CPU* cpu, uint32_t dest, uint32_t src, uint32_t val) {
    reg_reset_arithmetic_flags(cpu->registers);
    CPU_update_common_flags(cpu, val, 32);
    CPU_update_add_flags(cpu, dest, src, val, 32);
}

void CPU_update_add_flags(CPU* cpu, uint32_t dest, uint32_t src, uint32_t val, uint8_t width_bits) {
    uint32_t max_value = width_bits == 8 ? 0xffu : width_bits == 16 ? 0xffffu : 0xffffffffu;
    uint32_t sign_mask = CPU_flag_sign_mask(width_bits);

    if ((uint64_t) dest + (uint64_t) src > max_value) reg_set_flags(cpu->registers, FLG_C);
    if (((dest ^ val) & ((src ^ val) & sign_mask)) != 0u) reg_set_flags(cpu->registers, FLG_O);
}

void CPU_update_sub_flags(CPU* cpu, uint32_t dest, uint32_t src, uint32_t val, uint8_t width_bits) {
    uint32_t sign_mask = CPU_flag_sign_mask(width_bits);

    if (width_bits == 8) {
        if ((uint8_t) dest < (uint8_t) src) reg_set_flags(cpu->registers, FLG_C);
    }
    else if (width_bits == 16) {
        if ((uint16_t) dest < (uint16_t) src) reg_set_flags(cpu->registers, FLG_C);
    }
    else {
        if (dest < src) reg_set_flags(cpu->registers, FLG_C);
    }

    if (((dest ^ src) & ((dest ^ val) & sign_mask)) != 0u) reg_set_flags(cpu->registers, FLG_O);
}

void CPU_update_shift_flags(CPU* cpu, uint32_t dest, uint32_t count, uint32_t val, uint8_t width_bits, int shift_left) {
    if (count == 0 || count > width_bits) return;

    uint32_t carry_bit = shift_left ? width_bits - count : count - 1;
    int carry = ((dest >> carry_bit) & 1u) != 0u;
    if (carry) reg_set_flags(cpu->registers, FLG_C);

    if (count == 1) {
        uint32_t sign_mask = CPU_flag_sign_mask(width_bits);
        int overflow = shift_left
            ? (((val & sign_mask) != 0u) != carry)
            : ((dest & sign_mask) != 0u);
        if (overflow) reg_set_flags(cpu->registers, FLG_O);
    }
}

void CPU_update_flags(CPU* cpu, ins_encoding* ins, uint32_t dest, uint32_t src, uint32_t val, CPU_FLAG_OP operation) {

    if (ins->flg_mod) {
        reg_reset_arithmetic_flags(cpu->registers);

        uint8_t width_bits = 32;
        if (CPU_destsize_8(ins->opertype.dest_type)) width_bits = 8;
        else if (CPU_destsize_16(ins->opertype.dest_type)) width_bits = 16;

        uint32_t width_mask = CPU_flag_width_mask(width_bits);
        dest &= width_mask;
        if (operation != CPU_FLAG_OP_SHIFT_LEFT && operation != CPU_FLAG_OP_SHIFT_RIGHT)
            src &= width_mask;
        val &= width_mask;

        CPU_update_common_flags(cpu, val, width_bits);

        switch (operation) {
            case CPU_FLAG_OP_ADD:
                CPU_update_add_flags(cpu, dest, src, val, width_bits);
                break;
            case CPU_FLAG_OP_SUB:
                CPU_update_sub_flags(cpu, dest, src, val, width_bits);
                break;
            case CPU_FLAG_OP_SHIFT_LEFT:
                CPU_update_shift_flags(cpu, dest, src, val, width_bits, 1);
                break;
            case CPU_FLAG_OP_SHIFT_RIGHT:
                CPU_update_shift_flags(cpu, dest, src, val, width_bits, 0);
                break;
            case CPU_FLAG_OP_BITWISE:
            default:
                break;
        }
    }
}

uint64_t CPU_get_cycles(CPU* cpu){
    return atomic_load(&cpu->cycles_count);
}

int CPU_read_displacement_value(CPU* cpu, memory* mem, ins_encoding* ins) {
    //return mem_read_dword_e(mem, cpu->registers->PC, &ins->disp_val, CPU_step_e, (void*) &cpu);
    return CPU_read_dword_e(cpu, mem, cpu->registers->PC, SEGMENT_CS_RELATIVE, &ins->disp_val, CPU_step_e, (void*) &cpu);
}

int CPU_read_sym(CPU* cpu, memory* mem, ins_encoding* ins) {
    //return mem_read_dword_e(mem, cpu->registers->PC, &ins->sym, CPU_step_e, (void*) &cpu);
    return CPU_read_dword_e(cpu, mem, cpu->registers->PC, SEGMENT_CS_RELATIVE, &ins->sym, CPU_step_e, (void*) &cpu);
}


uint32_t CPU_decode_dest(CPU* cpu, memory* mem, ins_encoding* ins) {

    uint32_t val = 0;
    if ( CPU_dest_is_reg(ins->opertype.dest_type) ) {
        int is8bit = ins->opertype.dest_type == REG8;

        int reg_idx = 0;
        if (is8bit) reg_idx = CPU_get_reg_idx( CPU_get_regcode_8bit(&ins->regselect, DEST) );
        else reg_idx = CPU_get_reg_idx(ins->regselect.dest);

        switch(ins->opertype.dest_type) {
            case REG8: {
                if (CPU_check_lh_8bit(&ins->regselect, DEST) != 0) val = reg_read_b(cpu->registers, reg_idx + 1);
                else val = reg_read_b(cpu->registers, reg_idx);
                break;
            }
            case REG16:
            val = reg_read_w(cpu->registers, reg_idx / 2);
            break;
            case REG32:
            val = reg_read_dw(cpu->registers, reg_idx / 4);
            break;
        }
    }

    else if ( CPU_dest_is_mem(ins->opertype.dest_type) ) {

        uint32_t addr = CPU_calc_addr(cpu, ins);
        switch (ins->opertype.dest_type) {
            case MEM8:
                CPU_read_byte(cpu, mem, addr, CPU_operand_segment(ins), (uint8_t*) &val);
                break;
            case MEM16:
                CPU_read_word(cpu, mem, addr, CPU_operand_segment(ins), (uint16_t*) &val);
                break;
            case MEM32:
                CPU_read_dword(cpu, mem, addr, CPU_operand_segment(ins), &val);
                break;
            
        }
    }

    else if ( CPU_dest_is_num(ins->opertype.dest_type) ) {
        val = ins->imm_val;
    }
    else if (ins->symflg) {
        val = ins->sym;
    }
    else CPU_fail(cpu, "Couldn't decode destination operand: %02X\n", ins->operand_types);
    return val;
}

uint32_t CPU_decode_src(CPU* cpu, memory* mem, ins_encoding* ins) {
    uint32_t val = 0;
    if ( CPU_src_is_reg(ins->opertype.src_type) ) {
        int is8bit = ins->opertype.src_type == REG8;
        int reg_idx = 0;
        if (is8bit) reg_idx = CPU_get_reg_idx( CPU_get_regcode_8bit(&ins->regselect, SRC) );
        else reg_idx = CPU_get_reg_idx(ins->regselect.src);

        switch(ins->opertype.src_type) {
            case REG8: {
                if (CPU_check_lh_8bit(&ins->regselect, SRC) != 0) val = reg_read_b(cpu->registers, reg_idx + 1);
                else val = reg_read_b(cpu->registers, reg_idx);
                break;
            }
            case REG16:
            val = reg_read_w(cpu->registers, reg_idx / 2);
            break;
            case REG32:
            val = reg_read_dw(cpu->registers, reg_idx / 4);
            break;
        }
    }

    else if ( CPU_src_is_mem(ins->opertype.src_type) ) {

        uint32_t addr = CPU_calc_addr(cpu, ins);
        switch (ins->opertype.src_type) {
            case MEM8:
                CPU_read_byte(cpu, mem, addr, CPU_operand_segment(ins), (uint8_t*) &val);
                break;
            case MEM16:
                CPU_read_word(cpu, mem, addr, CPU_operand_segment(ins), (uint16_t*) &val);
                break;
            case MEM32:
                CPU_read_dword(cpu, mem, addr, CPU_operand_segment(ins), &val);
                break;
            
        }
    }

    else if ( CPU_src_is_num(ins->opertype.src_type) ) {
        val = ins->imm_val;
    }

    else if (ins->symflg) {
        val = ins->sym;

        if (ins->resolve_sym) {
            CPU_deref_sym(cpu, mem, ins, &val);
        }
    }

    else CPU_fail(cpu, "Couldn't decode source operand: %02X\n", ins->operand_types);
    return val;
}

int CPU_write_dest(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t val) {

    if (CPU_dest_is_reg(ins->opertype.dest_type)) {
        int is8bit = ins->opertype.dest_type == REG8;

        int idx = 0;
        if (is8bit) idx = CPU_get_reg_idx( CPU_get_regcode_8bit(&ins->regselect, DEST) );
        else idx = CPU_get_reg_idx(ins->regselect.dest);

        switch(ins->opertype.dest_type) {
            case REG8: {
                if (CPU_check_lh_8bit(&ins->regselect, DEST) != 0) reg_write_b(cpu->registers, idx + 1, (uint32_t) val);
                else reg_write_b(cpu->registers, idx, (uint8_t) val);
                break;
            }
            case REG16:
            reg_write_w(cpu->registers, idx / 2, (uint16_t) val);
            break;
            case REG32:
            reg_write_dw(cpu->registers, idx / 4, val);
            break;
        }
    }
    else if (CPU_dest_is_mem(ins->opertype.dest_type)) {

        uint32_t addr = CPU_calc_addr(cpu, ins);

        switch(ins->opertype.dest_type) {
            case MEM8:
            CPU_write_byte(cpu, mem, addr, CPU_operand_segment(ins), (uint8_t) val);
            break;
            case MEM16:
            CPU_write_word(cpu, mem, addr, CPU_operand_segment(ins), (uint16_t) val);
            break;
            case MEM32:
            CPU_write_dword(cpu, mem, addr, CPU_operand_segment(ins), val);
            break;
        }
    }
    else {
        CPU_fail(cpu, "Invalid destination type.");
    }
}

int CPU_valid_conversion_register(ins_encoding* ins, int source) {
    uint8_t type = source ? ins->opertype.src_type : ins->opertype.dest_type;
    int code = source ? ins->regselect.src : ins->regselect.dest;
    if (!CPU_dest_is_reg(type)) return 1;
    if (type == REG8) {
        code = CPU_get_regcode_8bit(&ins->regselect, source ? SRC : DEST);
        return code <= REG_EFX;
    }
    return CPU_get_reg_idx(code) >= 0;
}

int CPU_read_sized_operand(CPU* cpu, memory* mem, ins_encoding* ins,
                                  int source, uint32_t* value) {
    uint8_t type = source ? ins->opertype.src_type : ins->opertype.dest_type;
    if (!CPU_dest_is_mem(type)) {
        *value = source ? CPU_decode_src(cpu, mem, ins) : CPU_decode_dest(cpu, mem, ins);
        return 1;
    }
    uint32_t addr = CPU_calc_addr(cpu, ins);
    int read;
    if (type == MEM8) {
        uint8_t byte = 0;
        read = CPU_read_byte(cpu, mem, addr, CPU_operand_segment(ins), &byte);
        *value = byte;
    }
    else if (type == MEM16) {
        uint16_t word = 0;
        read = CPU_read_word(cpu, mem, addr, CPU_operand_segment(ins), &word);
        *value = word;
    }
    else read = CPU_read_dword(cpu, mem, addr, CPU_operand_segment(ins), value);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid conversion operand read.");
        return 0;
    }
    return 1;
}

int CPU_write_conversion_result(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t value) {
    if (CPU_dest_is_mem(ins->opertype.dest_type)) {
        uint32_t addr = CPU_calc_addr(cpu, ins);
        int write = ins->opertype.dest_type == MEM16 ?
            CPU_write_word(cpu, mem, addr, CPU_operand_segment(ins), (uint16_t)value) :
            CPU_write_dword(cpu, mem, addr, CPU_operand_segment(ins), value);
        if (write == MEM_WRITE_FAILURE) {
            CPU_fail(cpu, "Invalid conversion operand write.");
            return 0;
        }
    }
    else CPU_write_dest(cpu, mem, ins, value);
    return 1;
}

int CPU_read_conversion(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t* value) {
    if (CPU_read_operand_bytes(cpu, mem, ins) == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid conversion instruction read.");
        return 0;
    }
    if (!CPU_destsize_32(ins->opertype.dest_type) || ins->opertype.src_type != UNKNOWN ||
        !CPU_valid_conversion_register(ins, 0)) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_INVOP);
        return 0;
    }
    return CPU_read_sized_operand(cpu, mem, ins, 0, value);
}

int CPU_float_binary32(CPU_FLOAT_OP operation, uint32_t left, uint32_t right, uint32_t* result, uint8_t* raised_flags) {
    if (operation < CPU_FLOAT_ADD || operation > CPU_FLOAT_MOD) return 0;
    int saved_errno = errno;
    fenv_t environment;
#if defined(__SSE__)
    unsigned saved_mxcsr = _mm_getcsr();
#endif
    if (feholdexcept(&environment) != 0) {
        errno = saved_errno;
        return 0;
    }
    // Mask host FP traps, select nearest-even, and enable gradual underflow.
    // Restore the complete caller environment, including its exception flags.
    if (fesetenv(FE_DFL_ENV) != 0 || fesetround(FE_TONEAREST) != 0) {
        fesetenv(&environment);
#if defined(__SSE__)
        _mm_setcsr(saved_mxcsr);
#endif
        errno = saved_errno;
        return 0;
    }
#if defined(__SSE__)
    // MinGW's fenv does not reset all MXCSR controls. Explicitly mask traps,
    // select nearest-even, and disable flush-to-zero/denormals-are-zero.
    _mm_setcsr(0x1f80u);
#endif
    float left_value, right_value;
    memcpy(&left_value, &left, sizeof(left_value));
    memcpy(&right_value, &right, sizeof(right_value));
    // Volatile loads/stores keep runtime operations inside the environment above
    // and round each result to float storage before restoring the host state.
    volatile float a = left_value, b = right_value, value;
    switch (operation) {
        case CPU_FLOAT_ADD: value = a + b; break;
        case CPU_FLOAT_SUB: value = a - b; break;
        case CPU_FLOAT_MUL: value = a * b; break;
        case CPU_FLOAT_DIV: value = a / b; break;
        case CPU_FLOAT_MOD: value = fmodf(a, b); break;
        default: value = 0.0f; break;
    }
    float stored = value;
    uint32_t bits;
    memcpy(&bits, &stored, sizeof(bits));
    int exceptions = fetestexcept(FE_ALL_EXCEPT);
    uint8_t raised = 0;
    if (exceptions & FE_INVALID) raised |= FFLG_INVALID;
    if (exceptions & FE_DIVBYZERO) raised |= FFLG_DIVZERO;
    if (exceptions & FE_OVERFLOW) raised |= FFLG_OVERFLOW;
    if (exceptions & FE_UNDERFLOW) raised |= FFLG_UNDERFLOW;
    if (exceptions & FE_INEXACT) raised |= FFLG_INEXACT;
#if defined(__SSE__)
    unsigned status = _mm_getcsr();
    if (status & 0x01u) raised |= FFLG_INVALID;
    if (status & 0x04u) raised |= FFLG_DIVZERO;
    if (status & 0x08u) raised |= FFLG_OVERFLOW;
    if (status & 0x10u) raised |= FFLG_UNDERFLOW;
    if (status & 0x20u) raised |= FFLG_INEXACT;
#endif
    int restored = fesetenv(&environment);
#if defined(__SSE__)
    _mm_setcsr(saved_mxcsr);
#endif
    errno = saved_errno;
    if (restored != 0) return 0;
    // Do not expose host-specific NaN signs or payloads to TKY programs.
    if ((bits & 0x7fffffffu) > 0x7f800000u) bits = 0x7fc00000u;
    *result = bits;
    *raised_flags = raised;
    return 1;
}

int CPU_read_float_operands(CPU* cpu, memory* mem, ins_encoding* ins, uint32_t* left, uint32_t* right) {
    if (CPU_read_operand_bytes(cpu, mem, ins) == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid floating-point instruction read.\n");
        return 0;
    }
    uint8_t destination = ins->opertype.dest_type, source = ins->opertype.src_type;
    if (!CPU_destsize_32(destination) ||
        (!CPU_srcsize_32(source) && source != NUMBER && source != UNKNOWN) ||
        (CPU_dest_is_mem(destination) && CPU_src_is_mem(source)) ||
        !CPU_valid_conversion_register(ins, 0) || !CPU_valid_conversion_register(ins, 1)) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_INVOP);
        return 0;
    }
    if (!CPU_read_sized_operand(cpu, mem, ins, 0, left)) return 0;
    if (source == NUMBER) *right = ins->imm_val;
    else if (source == UNKNOWN) {
        if (CPU_read_dword(cpu, mem, ins->sym, SEGMENT_DS_RELATIVE, right) == MEM_READ_FAILURE) {
            CPU_fail(cpu, "Invalid floating-point symbol read.\n");
            return 0;
        }
    }
    else if (!CPU_read_sized_operand(cpu, mem, ins, 1, right)) return 0;
    return 1;
}

void CPU_float_arithmetic(CPU* cpu, memory* mem, CPU_FLOAT_OP operation) {
    ins_encoding encoding = {0};
    uint32_t left = 0, right = 0, result = 0;
    uint8_t raised = 0;
    if (!CPU_read_float_operands(cpu, mem, &encoding, &left, &right)) return;
    if (!CPU_float_binary32(operation, left, right, &result, &raised)) {
        CPU_fail(cpu, "Could not evaluate binary32 arithmetic.\n");
        return;
    }
    if (CPU_write_conversion_result(cpu, mem, &encoding, result))
        cpu->registers->fflags |= raised;
}

void CPU_float_compare(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    uint32_t left = 0, right = 0;
    if (!CPU_read_float_operands(cpu, mem, &encoding, &left, &right)) return;
    uint32_t left_abs = left & 0x7fffffffu, right_abs = right & 0x7fffffffu;
    uint8_t comparison = 0;
    // Compare representations without host arithmetic: even signaling NaNs are
    // quiet/unordered here and do not raise FP exceptions or alter host state.
    if (left_abs > POSINFINITY || right_abs > POSINFINITY)
        comparison = FLG_Z | FLG_C | FLG_P;
    else if (left == right || (left_abs == 0 && right_abs == 0)) comparison = FLG_Z;
    else {
        int less;
        if ((left ^ right) & 0x80000000u) less = (left >> 31) != 0;
        else less = (left >> 31) ? left > right : left < right;
        if (less) comparison = FLG_C;
    }
    reg_reset_arithmetic_flags(cpu->registers);
    reg_set_flags(cpu->registers, comparison);
}

void CPU_get_float_flags(CPU* cpu, memory* mem) {
    ins_encoding encoding = {.single_oper = 1};
    if (CPU_read_operand_bytes(cpu, mem, &encoding) == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid getf instruction read.\n");
        return;
    }
    if (encoding.opertype.dest_type != REG32 || encoding.opertype.src_type != UNKNOWN ||
        !CPU_valid_conversion_register(&encoding, 0)) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_INVOP);
        return;
    }
    CPU_write_dest(cpu, mem, &encoding, cpu->registers->fflags);
}

uint32_t CPU_calc_addr(CPU* cpu, ins_encoding* ins) {
    uint32_t index = 0, base = 0;
    int scale = 0;
    switch(ins->opertype.mem_mode) {
        case X1SCALE:
        scale = 1;
        break;
        case X2SCALE:
        scale = 2;
        break;
        case X4SCALE:
        scale = 4;
        break;
    }

    if (ins->dispinfo.reg_enable) {
        if (ins->dispinfo.index != INDEX_UNSELECTED)
            index = reg_read_dw(cpu->registers, CPU_get_reg_idx(ins->dispinfo.index) / 4);

        if (ins->dispinfo.base != BASE_UNSELECTED)
            base = reg_read_dw(cpu->registers, CPU_get_base_idx(ins->dispinfo.base) / 4);
    }
    return base + (index * scale) + ins->disp_val;
}

int CPU_get_reg_idx(int idx) {
    
    if (idx >= REG_EAX && idx <= REG_EFX) return idx * 4;
    else {
        switch(idx) {

            case REG_SI:
            return REG_SI_IDX * 4;
            break;
            
            case REG_DI:
            return REG_DI_IDX * 4;
            break;
            
            case REG_BP:
            return REG_BP_IDX * 4;
            break;
            
            case REG_SP:
            return REG_SP_IDX * 4;
            break;
            
            case REG_SS:
            return REG_SS_IDX * 4;
            break;
            
            case REG_DS:
            return REG_DS_IDX * 4;
            break;
            
            case REG_CS:
            return REG_CS_IDX * 4;
            break;

            default:
            return -1;
            break;
        }
    }
    return -1;
}

int CPU_get_base_idx(int base) {
    switch(base) {
        case SP:
        return REG_SP_IDX * 4;
        break;
        case BP:
        return REG_BP_IDX * 4;
        break;

        case SI:
        return REG_SI_IDX * 4;
        break;

        case DI:
        return REG_DI_IDX * 4;
        break;

        case CS:
        return REG_CS_IDX * 4;
        break;

        case SS:
        return REG_SS_IDX * 4;
        break;

        case DS:
        return REG_DS_IDX * 4;
        break;

        default:
        return -1;
        break;
    }
    return -1;
}

int CPU_dest_is_reg(uint8_t dest) {
    return ( dest >= REG8 && dest <= REG32 );
}
int CPU_src_is_reg(uint8_t src) {
    return ( src >= REG8 && src <= REG32 );
}
int CPU_dest_is_mem(uint8_t dest) {
    return ( dest >= MEM8 && dest <= MEM32 );
}
int CPU_src_is_mem(uint8_t src) {
    return ( src >= MEM8 && src <= MEM32 );
}
int CPU_dest_is_num(uint8_t dest) {
    return ( dest == NUMBER );
}
int CPU_src_is_num(uint8_t src) {
    return (src == NUMBER);
}

int CPU_dest_size(uint8_t dest) {
    if (CPU_destsize_8(dest)) return 8;
    else if (CPU_destsize_16(dest)) return 16;
    else if (CPU_destsize_32(dest)) return 32;
    return 0;
}

int CPU_src_size(uint8_t src) {
    if (CPU_srcsize_8(src)) return 8;
    else if (CPU_srcsize_16(src)) return 16;
    else if (CPU_srcsize_32(src)) return 32;
    return 0;
}

int CPU_destsize_32(uint8_t dest) {
    return ( dest == REG32 || dest == MEM32 );
}
int CPU_destsize_16(uint8_t dest) {
    return (dest == REG16 || dest == MEM16);
}
int CPU_destsize_8(uint8_t dest) {
    return (dest == REG8 || dest == MEM8);
}

int CPU_srcsize_32(uint8_t src) {
    return ( src == REG32 || src == MEM32 );
}
int CPU_srcsize_16(uint8_t src) {
    return ( src == REG16 || src == MEM16 );
}
int CPU_srcsize_8(uint8_t src) {
    return ( src == REG8 || src == MEM8 );
}

void CPU_write_out(CPU* cpu, memory* mem, const char* txt, ...) {

    char buff[4096] = {0};
    va_list args;
    va_start(args, txt);

    vsnprintf(buff, sizeof(buff), txt, args);
    
    va_end(args);

    //vm_interrupt(cpu, mem, VM_SINTR_WRITE_FD);
}

void CPU_fail(CPU* cpu, const char* msg, ...) {
    
    printd("0x%08X: \n", cpu->registers->PC);
    printd(msg);
    
    printf("0x%08X: ", cpu->registers->PC);
    printf(msg);
    cpu->state->CPU_RUNNING = 0;
}
