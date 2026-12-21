#include<stdint.h>
#include<stdlib.h>

#include<Memory/memory.h>
#include<CPU/instruction_set.h>
#include<CPU/CPU.h>
#include<VM/vm.h>
#include<VM/vm_input.h>
#include<ISA_encoding_info.h>
#include<Timing/clock.h>
#include<VM/vm_io.h>
#include<math.h>
#include<time.h>

instruction* create_ins_table() {
    instruction* ins_table = (instruction*) calloc(0x100, sizeof(instruction*));
    return ins_table;
}

void free_ins_table(instruction* table) {
    free(table);
}

#define X(mnemonic, opcode, funcname) t[INS_##mnemonic] = funcname;

instruction* setup_instruction_set() {

    instruction* t = create_ins_table();

    INSTRUCTION_LIST(X)
    return t;
}

#undef X

void _ext(CPU* cpu, memory* mem) {
    cpu->state->CPU_RUNNING = 0;
    reg_clear_flags(cpu->registers, FLG_I);
}

void _nop(CPU* cpu, memory* mem) {
    printf("nop.\n");
}

void _set(CPU* cpu, memory* mem) {
    
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_src(cpu, mem, ins);
        CPU_write_dest(cpu, mem, ins, val);
    }
}

void _out(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);

    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        printf("%u", val);
    }

}

void _add(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest + src;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_ADD);
    }
}
void _sub(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest - src;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_SUB);
    }
}
void _mul(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest * src;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
    }
}
void _div(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);

        if (src == 0) CPU_exception(cpu, mem, CPU_EXCEPTION_DIVZERO);
        else {
            uint32_t val = dest / src;
            CPU_write_dest(cpu, mem, ins, val);
            CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
        }
    }
}
void _pow(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = pow(dest, src);
        CPU_write_dest(cpu, mem, ins, val);
    }
}
void _sqrt(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        val = sqrt(val);
        CPU_write_dest(cpu, mem, ins, val);
    }
}

void _rnd(CPU* cpu, memory* mem) { // src is the upper bound whereas the lower bound is 0

    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        srand(time(NULL));
        uint32_t val = rand() % (src - 0 + 1) + 0;
        CPU_write_dest(cpu, mem, ins, val);
    }
}
// Conversion instructions use integer bit operations so VM rounding never depends
// on the host floating-point environment or out-of-range C casts.
void _cti(CPU* cpu, memory* mem) {
    ins_encoding encoding = {.single_oper = 1};
    uint32_t bits = 0;
    if (!CPU_read_conversion(cpu, mem, &encoding, &bits)) return;

    uint32_t sign = bits >> 31;
    uint32_t exponent = (bits >> 23) & 0xffu;
    uint32_t fraction = bits & 0x7fffffu;
    // NaN/infinity and values beyond signed int32 range trap before any write.
    if (exponent == 255 || exponent > 158 ||
        (exponent == 158 && (!sign || fraction != 0))) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_CONVERSION);
        return;
    }
    uint32_t magnitude = 0;
    if (exponent >= 127) {
        uint32_t significand = 0x800000u | fraction;
        uint32_t shift = exponent - 127;
        magnitude = shift < 23 ? significand >> (23 - shift) : significand << (shift - 23);
    }
    // Discarding fraction bits truncates toward zero, including subnormals/-0.
    CPU_write_conversion_result(cpu, mem, &encoding, sign ? 0u - magnitude : magnitude);
}

void _inc(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        val++;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, val - 1, 1, val, CPU_FLAG_OP_ADD);
    }
}
void _dec(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        val--;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, val + 1, 1, val, CPU_FLAG_OP_SUB);
    }
}

void _la(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_src(cpu, mem, ins);
        CPU_write_dest(cpu, mem, ins, val);
    }
}
void _len(CPU* cpu, memory* mem) { }
void _str(CPU* cpu, memory* mem) { }
void _outs(CPU* cpu, memory* mem) {

    uint32_t straddr = cpu->registers->SI;
    uint8_t chr;
    uint32_t offset = 0;
    int read;
    while ( (read = CPU_read_byte(cpu, mem, straddr + offset, SEGMENT_DS_RELATIVE, &chr)) != MEM_READ_FAILURE ) {
        if (chr == '\0') break;
        printf("%c", chr);
        clock_tick();
        offset++;
    }
}
void _inp(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    encoding.resolve_sym = 1;

    int read = CPU_read_operand_bytes(cpu, mem, &encoding);

    uint32_t port = CPU_decode_src(cpu, mem, &encoding);

    uint32_t result = 0;
    int r = io_read((uint8_t) port, &result);

    CPU_write_dest(cpu, mem, &encoding, result);
}
void _inps(CPU* cpu, memory* mem) { }

void _push(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        CPU_stack_push(cpu, mem, val);
    }
}

void _pop(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = 0;
        CPU_stack_pop(cpu, mem, &val);
        CPU_write_dest(cpu, mem, ins, val);
    }
}

void _call(CPU* cpu, memory* mem) {
    ins_encoding ins = {0};
    ins.single_oper = 1;
    int read = CPU_read_operand_bytes(cpu, mem, &ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
        return;
    }
    uint32_t calladdr = CPU_decode_dest(cpu, mem, &ins);
    CPU_call_addr(cpu, mem, calladdr);
}
void _cale(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_EQUAL, 1);
}
void _calne(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_EQUAL, 1);
}
void _cal(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_LESS, 1);
}
void _calle(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_LESS_EQUAL, 1);
}
void _calg(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_GREATER, 1);
}
void _calge(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_GREATER_EQUAL, 1);
}
void _calb(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_BELOW, 1);
}

void _jmp(CPU* cpu, memory* mem) {

    ins_encoding ins = {0};
    ins.single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, &ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid branch operand @ 0x%08X.", cpu->registers->PC);
        return;
    }
    uint32_t jmpval = CPU_decode_dest(cpu, mem, &ins);
    CPU_jump_addr(cpu, jmpval);

}
void _je(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_EQUAL, 0);
}
void _jne(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_EQUAL, 0);
}
void _jl(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_LESS, 0);
}
void _jle(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_LESS_EQUAL, 0);
}
void _jg(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_GREATER, 0);
}
void _jge(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_GREATER_EQUAL, 0);
}

void _jb(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_BELOW, 0);
}

void _and_(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest & src;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
    }
}

void _or_(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest | src;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
    }
}

void _xor(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest ^ src;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
    }
}

void _not_(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        val = ~val;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, ~val, 1, val, CPU_FLAG_OP_BITWISE);
    }
}
void _nand(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = ~(dest & src);
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
    }
}

void _nor(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = ~(dest | src);
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
    }
}

void _cmp(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint32_t val = dest - src;
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_SUB);
    }
}
void _loop(CPU* cpu, memory* mem) {
    
    cpu->registers->C--;
    if (cpu->registers->C != 0){
        _jmp(cpu, mem);
    }
    else {
        CPU_read_operand_bytes(cpu, mem, &(ins_encoding){.single_oper = 1});
    }
}

void _ret(CPU* cpu, memory* mem) {
    CPU_stack_pop(cpu, mem, &cpu->registers->PC);
}

void _end(CPU* cpu, memory* mem) { }

void _int_(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ CS: 0x%08x, PC: 0x%08x (0x%08x)", 
        cpu->registers->CS, cpu->registers->PC, cpu->registers->CS + cpu->registers->PC);
    }
    else {
        uint32_t intcode = CPU_decode_dest(cpu, mem, ins);
        CPU_interrupt(cpu, mem, intcode);
    }
}

void _outc(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);

    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X. CPU shutting down.\n", cpu->registers->PC);
    }
    else {
        uint32_t val = CPU_decode_dest(cpu, mem, ins);
        printf("%c", vmchr_to_platform(val));
    }
}

void _shl(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint8_t width_bits = CPU_destsize_8(ins->opertype.dest_type) ? 8
            : CPU_destsize_16(ins->opertype.dest_type) ? 16 : 32;
        uint32_t width_mask = width_bits == 8 ? 0xffu : width_bits == 16 ? 0xffffu : 0xffffffffu;
        uint32_t val = src >= width_bits ? 0u : (dest << src) & width_mask;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_SHIFT_LEFT);
    }
}
void _shr(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);
        uint8_t width_bits = CPU_destsize_8(ins->opertype.dest_type) ? 8
            : CPU_destsize_16(ins->opertype.dest_type) ? 16 : 32;
        uint32_t width_mask = width_bits == 8 ? 0xffu : width_bits == 16 ? 0xffffu : 0xffffffffu;
        uint32_t val = src >= width_bits ? 0u : (dest >> src) & width_mask;
        CPU_write_dest(cpu, mem, ins, val);
        CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_SHIFT_RIGHT);
    }
}
void _outsw(CPU* cpu, memory* mem) {
    uint32_t straddr = cpu->registers->SI;
    uint16_t chr;
    uint32_t offset = 0;
    int read;
    while ( (read = CPU_read_word(cpu, mem, straddr + offset, SEGMENT_DS_RELATIVE, &chr)) != MEM_READ_FAILURE ) {
        if (chr == '\0') break;
        printf("%c", chr);
        clock_tick();
        offset += 2;
    }
}

void _lenw(CPU* cpu, memory* mem) { }

void _jc(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_CARRY, 0);
}
void _jo(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_OVERFLOW, 0);
}
void _jnc(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_CARRY, 0);
}
void _jno(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_OVERFLOW, 0);
}
void _calc(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_CARRY, 1);
}
void _calo(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_OVERFLOW, 1);
}
void _calnc(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_CARRY, 1);
}
void _calno(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_OVERFLOW, 1);
}
void _clc(CPU* cpu, memory* mem) {
    reg_clear_flags(cpu->registers, FLG_C);
}
void _clo(CPU* cpu, memory* mem) {
    reg_clear_flags(cpu->registers, FLG_O);
}
void _clz(CPU* cpu, memory* mem) {
    reg_clear_flags(cpu->registers, FLG_Z);
}
void _cln(CPU* cpu, memory* mem) {
    reg_clear_flags(cpu->registers, FLG_N);
}
void _cli(CPU* cpu, memory* mem) {
    reg_clear_flags(cpu->registers, FLG_I);
}
void _slc(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_C);
}
void _slo(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_O);
}
void _slz(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_Z);
}
void _sln(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_N);
}
void _sli(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_I);
}

void _ja(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_ABOVE, 0);
}

void _jae(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_ABOVE_EQUAL, 0);
}

void _jbe(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_BELOW_EQUAL, 0);
}

void _cala(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_ABOVE, 1);
}

void _calae(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_ABOVE_EQUAL, 1);
}

void _calbe(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_BELOW_EQUAL, 1);
}

void _iret(CPU* cpu, memory* mem) {
    CPU_pop_flags(cpu, mem);
    CPU_stack_pop(cpu, mem, &cpu->registers->CS);
    CPU_stack_pop(cpu, mem, &cpu->registers->PC);
}

void _livt(CPU* cpu, memory* mem) {
    ins_encoding encoding = {.single_oper = 1};
    CPU_read_operand_bytes(cpu, mem, &encoding);

    uint32_t ivtaddr = CPU_decode_dest(cpu, mem, &encoding);
    cpu->registers->IVTR = ivtaddr;
}

void _outp(CPU* cpu, memory* mem) {
    ins_encoding encoding = {.single_oper = 1};
    encoding.resolve_sym = 1;

    int read = CPU_read_operand_bytes(cpu, mem, &encoding);

    uint32_t port = CPU_decode_dest(cpu, mem, &encoding);
    uint32_t val = CPU_decode_src(cpu, mem, &encoding);

    io_write((uint8_t) port, val);
}

void _hlt(CPU* cpu, memory* mem) {
    cpu->state->CPU_HALTED = 1;
}

void _dbg(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_T);
    vm_debug_shell();
}

void _rem(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    ins_encoding* ins = &encoding;
    ins->resolve_sym = 1;
    ins->flg_mod = 1;

    int read = CPU_read_operand_bytes(cpu, mem, ins);
    if (read == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid read operation @ 0x%08X.", cpu->registers->PC);
    }
    else {
        uint32_t dest = CPU_decode_dest(cpu, mem, ins);
        uint32_t src = CPU_decode_src(cpu, mem, ins);

        if (src == 0) CPU_exception(cpu, mem, CPU_EXCEPTION_DIVZERO);
        else {
            uint32_t val = dest % src;
            CPU_write_dest(cpu, mem, ins, val);
            CPU_update_flags(cpu, ins, dest, src, val, CPU_FLAG_OP_BITWISE);
        }
    }
}

void _excep(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};

    encoding.single_oper = 1;

    int read = CPU_read_operand_bytes(cpu, mem, &encoding);

    CPU_write_dest(cpu, mem, &encoding, (uint32_t) cpu->registers->EXPREG);
}

void _movsx(CPU* cpu, memory* mem) {
    ins_encoding encoding = {0};
    if (CPU_read_operand_bytes(cpu, mem, &encoding) == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid sign-extension instruction read.");
        return;
    }
    int sourceSize = CPU_src_size(encoding.opertype.src_type);
    int destinationSize = CPU_dest_size(encoding.opertype.dest_type);
    if ((sourceSize != 8 && sourceSize != 16) || destinationSize <= sourceSize ||
        (CPU_src_is_mem(encoding.opertype.src_type) && CPU_dest_is_mem(encoding.opertype.dest_type)) ||
        !CPU_valid_conversion_register(&encoding, 0) || !CPU_valid_conversion_register(&encoding, 1)) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_INVOP);
        return;
    }
    uint32_t source = 0;
    if (!CPU_read_sized_operand(cpu, mem, &encoding, 1, &source)) return;
    uint32_t mask = (1u << sourceSize) - 1u;
    source &= mask;
    if (source & (1u << (sourceSize - 1))) source |= ~mask;
    CPU_write_conversion_result(cpu, mem, &encoding, source);
}

void _ctf(CPU* cpu, memory* mem) {
    ins_encoding encoding = {.single_oper = 1};
    uint32_t value = 0;
    if (!CPU_read_conversion(cpu, mem, &encoding, &value)) return;

    uint32_t sign = value & 0x80000000u;
    uint32_t magnitude = sign ? 0u - value : value;
    if (magnitude == 0) {
        CPU_write_conversion_result(cpu, mem, &encoding, 0);
        return;
    }
    unsigned highestBit = 0;
    for (uint32_t remaining = magnitude; remaining >>= 1;) ++highestBit;
    uint32_t exponent = highestBit + 127;
    uint32_t significand;
    if (highestBit <= 23) significand = magnitude << (23 - highestBit);
    else {
        unsigned shift = highestBit - 23;
        significand = magnitude >> shift;
        uint32_t remainder = magnitude & ((1u << shift) - 1u);
        uint32_t halfway = 1u << (shift - 1);
        // Round to nearest, ties to even. Rounding can carry into the exponent.
        if (remainder > halfway || (remainder == halfway && (significand & 1u))) {
            ++significand;
            if (significand == 0x1000000u) {
                significand >>= 1;
                ++exponent;
            }
        }
    }
    uint32_t bits = sign | (exponent << 23) | (significand & 0x7fffffu);
    CPU_write_conversion_result(cpu, mem, &encoding, bits);
}

void _fadd(CPU* cpu, memory* mem) {
    CPU_float_arithmetic(cpu, mem, CPU_FLOAT_ADD);
}

void _fsub(CPU* cpu, memory* mem) {
    CPU_float_arithmetic(cpu, mem, CPU_FLOAT_SUB);
}

void _fmul(CPU* cpu, memory* mem) {
    CPU_float_arithmetic(cpu, mem, CPU_FLOAT_MUL);
}

void _fdiv(CPU* cpu, memory* mem) {
    CPU_float_arithmetic(cpu, mem, CPU_FLOAT_DIV);
}

void _fmod(CPU* cpu, memory* mem) {
    CPU_float_arithmetic(cpu, mem, CPU_FLOAT_MOD);
}

void _fcmp(CPU* cpu, memory* mem) {
    CPU_float_compare(cpu, mem);
}

void _getf(CPU* cpu, memory* mem) {
    CPU_get_float_flags(cpu, mem);
}

void _clrf(CPU* cpu, memory* mem) {
    cpu->registers->fflags = 0;
}

void _jp(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_PARITY, 0);
}

void _jnp(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_PARITY, 0);
}

void _calp(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_PARITY, 1);
}

void _calnp(CPU* cpu, memory* mem) {
    CPU_conditional_transfer(cpu, mem, BRANCH_NOT_PARITY, 1);
}

void _clp(CPU* cpu, memory* mem) {
    reg_clear_flags(cpu->registers, FLG_P);
}

void _slp(CPU* cpu, memory* mem) {
    reg_set_flags(cpu->registers, FLG_P);
}

void _pshall(CPU* cpu, memory* mem) {
    CPU_stack_push(cpu, mem, cpu->registers->A);
    CPU_stack_push(cpu, mem, cpu->registers->B);
    CPU_stack_push(cpu, mem, cpu->registers->C);
    CPU_stack_push(cpu, mem, cpu->registers->D);
    CPU_stack_push(cpu, mem, cpu->registers->E);
    CPU_stack_push(cpu, mem, cpu->registers->F);
    CPU_stack_push(cpu, mem, cpu->registers->SI);
    CPU_stack_push(cpu, mem, cpu->registers->DI);
    CPU_stack_push(cpu, mem, cpu->registers->CS);
    CPU_stack_push(cpu, mem, cpu->registers->DS);
    CPU_stack_push(cpu, mem, cpu->registers->SS);
}

void _popall(CPU* cpu, memory* mem) {
    CPU_stack_pop(cpu, mem, &cpu->registers->SS);
    CPU_stack_pop(cpu, mem, &cpu->registers->DS);
    CPU_stack_pop(cpu, mem, &cpu->registers->CS);
    CPU_stack_pop(cpu, mem, &cpu->registers->DI);
    CPU_stack_pop(cpu, mem, &cpu->registers->SI);
    CPU_stack_pop(cpu, mem, &cpu->registers->F);
    CPU_stack_pop(cpu, mem, &cpu->registers->E);
    CPU_stack_pop(cpu, mem, &cpu->registers->D);
    CPU_stack_pop(cpu, mem, &cpu->registers->C);
    CPU_stack_pop(cpu, mem, &cpu->registers->B);
    CPU_stack_pop(cpu, mem, &cpu->registers->A);
}


void _pcreq(CPU* cpu, memory* mem) {
    ins_encoding ins = {.single_oper = 1};
    if (CPU_read_operand_bytes(cpu, mem, &ins) == MEM_READ_FAILURE) {
        CPU_fail(cpu, "Invalid exception-PC instruction read.\n");
        return;
    }
    if ((!CPU_dest_is_reg(ins.opertype.dest_type) && !CPU_dest_is_mem(ins.opertype.dest_type)) ||
        ins.opertype.src_type != UNKNOWN || !CPU_valid_conversion_register(&ins, 0)) {
        CPU_exception(cpu, mem, CPU_EXCEPTION_INVOP);
        return;
    }
    CPU_write_dest(cpu, mem, &ins, cpu->registers->PCEXCEP);
    CPU_read_byte(cpu, mem, cpu->registers->PCEXCEP, SEGMENT_UNDEFINED, &cpu->registers->EXPREG);
}

void _smode(CPU* cpu, memory* mem) {
    cpu->state->CPU_SEG_MODE_ACTIVE = 1;
}

void _amode(CPU* cpu, memory* mem) {
    cpu->state->CPU_SEG_MODE_ACTIVE = 0;
}
