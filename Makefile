rwildcard = $(foreach d,$(wildcard $(1)/*),$(call rwildcard,$(d),$(2)) $(filter $(subst *,%,$(2)),$(d)))

EMUNAME = emu
ASMNAME = tkasm
LINKNAME = tkld

CC = gcc
CCCOMP = g++
INCLUDE_EMU = ./vm/headers
INCLUDE_ASM = ./assembler/headers
INCLUDE_PLATFORM = ./vm/platform_code/headers
INCLUDE_PLATFORM_SRC = ./vm/platform_code/srcs
INCLUDE_SHARED = ./shared
VM_FILES = $(wildcard ./vm/srcs/*/*.c)
PLATFORM_FILES = $(wildcard ./vm/platform_code/srcs/*.c)
SHARED_FILES = $(wildcard ./shared/*.c ./shared/utils/*.c ./shared/utils/*/*.c)
LIBS = -lm -lpthread
SRCS = $(wildcard ./*.c) -std=c11 $(VM_FILES) $(PLATFORM_FILES) $(SHARED_FILES) -I $(INCLUDE_EMU) -I $(INCLUDE_PLATFORM) -I $(INCLUDE_PLATFORM_SRC) -I $(INCLUDE_SHARED) $(LIBS)

ASM_FILES = $(call rwildcard,./assembler,*.cpp) -std=c++17 -I $(INCLUDE_ASM) -I $(INCLUDE_SHARED)
LINK_FILES = $(wildcard ./linker/*.cpp)
LINK_FLAGS = -std=c++17 -Wall -Wextra -Wpedantic -Werror

dbg_flags = -g -fno-omit-frame-pointer
make_output = mkdir bin

ifeq ($(OS),Windows_NT)
    # --- Raylib Windows Configuration ---
    RAYLIB_DIR = ./vm/raylib6_win
    RAYLIB_FLAGS = -I $(RAYLIB_DIR)/include -L $(RAYLIB_DIR)/lib -lraylib -lgdi32 -lwinmm
    SRCS += -DPLT_WIN $(RAYLIB_FLAGS)
    # ------------------------------------

    exec_path_r = .\bin\windows\release
    exec_path_d = .\bin\windows\debug
    target = $(exec_path_r)\$(EMUNAME).exe
    target_asm = $(exec_path_r)\$(ASMNAME).exe
    target_dbg = $(exec_path_d)\$(EMUNAME)_dbg.exe
    target_asm_dbg = $(exec_path_d)\$(ASMNAME)_dbg.exe
    shortcut = cmd /c mklink .\$(EMUNAME).exe $(target)
    shortcut_asm = cmd /c mklink .\$(ASMNAME).exe $(target_asm)
    shortcut_check = .\$(EMUNAME).exe
    shortcut_check_asm = .\$(ASMNAME).exe

    outputcheck = .\bin
    logcheck = .\logs
    output_target_os = .\bin\windows
else
    # --- Raylib Linux Configuration ---
    RAYLIB_DIR = ./vm/raylib6_linux
    RAYLIB_ORIGIN = ../../../vm/raylib6_linux/lib
    RAYLIB_FLAGS = -I $(RAYLIB_DIR)/include -L $(RAYLIB_DIR)/lib -lraylib -lm -lpthread -ldl -lrt -lX11 -Wl,-rpath,'$$ORIGIN/$(RAYLIB_ORIGIN)'
    SRCS += -DPLT_LINUX -D_POSIX_C_SOURCE=200112L $(RAYLIB_FLAGS)
    # ----------------------------------

    dbg_flags += -fsanitize=address
    exec_path_r = ./bin/linux/release
    exec_path_d = ./bin/linux/debug
    target = $(exec_path_r)/$(EMUNAME)
    target_asm = $(exec_path_r)/$(ASMNAME)
    target_dbg = $(exec_path_d)/$(EMUNAME)_dbg
    target_asm_dbg = $(exec_path_d)/$(ASMNAME)_dbg
    shortcut = ln -s $(target) ./$(EMUNAME)
    shortcut_asm = ln -s $(target_asm) ./$(ASMNAME)
    shortcut_check = ./$(EMUNAME)
    shortcut_check_asm = ./$(ASMNAME)
    outputcheck = ./bin
    logcheck = ./logs
    output_target_os = ./bin/linux
    release = /release
endif


build_all:
ifeq ("$(wildcard $(outputcheck))","")
	$(make_output)
	mkdir $(output_target_os)
	mkdir $(exec_path_r)
	mkdir $(exec_path_d)
endif
	$(CC) $(SRCS) -o $(target)
	$(CCCOMP) $(ASM_FILES) -o $(target_asm)
ifeq ("$(wildcard $(shortcut_check))","")
	$(shortcut)
endif
ifeq ("$(wildcard $(shortcut_check_asm))","")
	$(shortcut_asm)
endif
ifeq ("$(wildcard $(logcheck))","")
	mkdir $(logcheck)
endif

build_emu:
ifeq ("$(wildcard $(outputcheck))","")
	$(make_output)
	mkdir $(output_target_os)
	mkdir $(exec_path_r)
	mkdir $(exec_path_d)
endif
	$(CC) $(SRCS) -o $(target)
ifeq ("$(wildcard $(shortcut_check))","")
	$(shortcut)
endif
ifeq ("$(wildcard $(logcheck))","")
	mkdir $(logcheck)
endif

build_asm:
ifeq ("$(wildcard $(outputcheck))","")
	$(make_output)
	mkdir $(output_target_os)
	mkdir $(exec_path_r)
	mkdir $(exec_path_d)
endif
	$(CCCOMP) $(ASM_FILES) -o $(target_asm)
ifeq ("$(wildcard $(shortcut_check_asm))","")
	$(shortcut_asm)
endif
ifeq ("$(wildcard $(logcheck))","")
	mkdir $(logcheck)
endif

build_asm_dbg:
ifeq ("$(wildcard $(logcheck))","")
	mkdir $(logcheck)
endif
	$(CCCOMP) $(dbg_flags) $(ASM_FILES) -o $(target_asm_dbg)

build_emu_dbg:
ifeq ("$(wildcard $(logcheck))","")
	mkdir $(logcheck)
endif
	$(CC) $(dbg_flags) $(SRCS) -o $(target_dbg)

build_dbg:
ifeq ("$(wildcard $(logcheck))","")
	mkdir $(logcheck)
endif
	$(CC) $(dbg_flags) $(SRCS) -o $(target_dbg)
	$(CCCOMP) $(dbg_flags) $(ASM_FILES) -o $(target_asm_dbg)


# TKYC compiler. Keep build_compiler/build_compiler_dbg as compatibility aliases.
COMPNAME = tkyc
COMP_DRIVER_FILE = ./compiler/srcs/Driver/AssemblerDriver.cpp
COMP_FILES = $(filter-out $(COMP_DRIVER_FILE),$(call rwildcard,./compiler/srcs,*.cpp))
COMP_FLAGS = -std=c++17 -I ./compiler/headers
# Reuse frontend/backend objects across the strict regression test executables.
COMP_TEST_FLAGS = -Wall -Wextra -Wpedantic -Werror -D_GLIBCXX_ASSERTIONS $(COMP_FLAGS)
COMP_TEST_DIR = $(subst \,/,$(exec_path_d))/compiler-core
COMP_TEST_OBJECTS = $(patsubst ./compiler/srcs/%.cpp,$(COMP_TEST_DIR)/%.o,$(COMP_FILES))
COMP_CORE_DIR = $(subst \,/,$(exec_path_r))/compiler-core
COMP_CORE_OBJECTS = $(patsubst ./compiler/srcs/%.cpp,$(COMP_CORE_DIR)/%.o,$(COMP_FILES))

$(COMP_TEST_DIR)/%.o: compiler/srcs/%.cpp | compiler_dirs
ifeq ($(OS),Windows_NT)
	@if not exist "$(subst /,\,$(@D))" mkdir "$(subst /,\,$(@D))"
else
	@mkdir -p "$(@D)"
endif
	$(CCCOMP) $(COMP_TEST_FLAGS) -MMD -MP -c $< -o $@

$(COMP_CORE_DIR)/%.o: compiler/srcs/%.cpp | compiler_dirs
ifeq ($(OS),Windows_NT)
	@if not exist "$(subst /,\,$(@D))" mkdir "$(subst /,\,$(@D))"
else
	@mkdir -p "$(@D)"
endif
	$(CCCOMP) $(COMP_FLAGS) -MMD -MP -c $< -o $@

-include $(COMP_TEST_OBJECTS:.o=.d) $(COMP_CORE_OBJECTS:.o=.d)
# Isolate same-named assembler/compiler headers by compiling the assembler and
# its CLI bridge in their own translation units with assembler include order.
COMP_ASM_DIR = $(subst \,/,$(exec_path_r))/compiler-assembler
COMP_ASM_FILES = $(filter-out ./assembler/asm.cpp ./assembler/srcs/Disassembler.cpp,$(call rwildcard,./assembler,*.cpp))
COMP_ASM_OBJECTS = $(patsubst ./assembler/%.cpp,$(COMP_ASM_DIR)/%.o,$(COMP_ASM_FILES))
COMP_DRIVER_OBJECT = $(COMP_ASM_DIR)/AssemblerDriver.o
COMP_LINKER_FILES = ./linker/Linker.cpp ./linker/Script.cpp
COMP_LINKER_DIR = $(subst \,/,$(exec_path_r))/compiler-linker
COMP_LINKER_OBJECTS = $(patsubst ./linker/%.cpp,$(COMP_LINKER_DIR)/%.o,$(COMP_LINKER_FILES))
COMP_ASM_FLAGS = -std=c++17 -I ./assembler/headers -I ./shared

$(COMP_ASM_DIR)/%.o: ./assembler/%.cpp | compiler_dirs
ifeq ($(OS),Windows_NT)
	@if not exist "$(subst /,\,$(@D))" mkdir "$(subst /,\,$(@D))"
else
	@mkdir -p "$(@D)"
endif
	$(CCCOMP) $(COMP_ASM_FLAGS) -MMD -MP -c $< -o $@

$(COMP_DRIVER_OBJECT): $(COMP_DRIVER_FILE) compiler/headers/Driver/AssemblerDriver.hpp | compiler_dirs
ifeq ($(OS),Windows_NT)
	@if not exist "$(subst /,\,$(@D))" mkdir "$(subst /,\,$(@D))"
else
	@mkdir -p "$(@D)"
endif
	$(CCCOMP) $(COMP_ASM_FLAGS) -I ./compiler/headers -MMD -MP -c $< -o $@

-include $(COMP_ASM_OBJECTS:.o=.d) $(COMP_DRIVER_OBJECT:.o=.d)

$(COMP_LINKER_DIR)/%.o: ./linker/%.cpp | compiler_dirs
ifeq ($(OS),Windows_NT)
	@if not exist "$(subst /,\,$(@D))" mkdir "$(subst /,\,$(@D))"
else
	@mkdir -p "$(@D)"
endif
	$(CCCOMP) $(LINK_FLAGS) -MMD -MP -c $< -o $@

-include $(COMP_LINKER_OBJECTS:.o=.d)
ifeq ($(OS),Windows_NT)
    comp_ext = .exe
    # Keep the local executable usable without MinGW runtime DLLs on PATH.
    COMP_LINK_FLAGS = -static
    compiler_copy = copy /Y "$(subst /,\,$(target_compiler))" ".\compiler\$(COMPNAME).exe" > nul
    # Hard links work without administrator privileges; refresh after each build.
    shortcut_comp = cmd /c mklink /H ".\$(COMPNAME).exe" "$(subst /,\,$(target_compiler))"
    shortcut_check_comp = .\$(COMPNAME).exe
else
    comp_ext =
    COMP_LINK_FLAGS =
    compiler_copy = cp "$(target_compiler)" "./compiler/$(COMPNAME)"
    shortcut_comp = ln -s "$(target_compiler)" "./$(COMPNAME)"
    shortcut_check_comp = ./$(COMPNAME)
endif
target_compiler = $(exec_path_r)/$(COMPNAME)$(comp_ext)
target_compiler_dbg = $(exec_path_d)/$(COMPNAME)_dbg$(comp_ext)
target_compiler_tests = $(exec_path_d)/compiler_tests$(comp_ext)

.PHONY: build_all build_dbg build_emu build_emu_dbg build_asm build_asm_dbg
.PHONY: compiler_dirs build_comp build_comp_dbg build_compiler build_compiler_dbg test_compiler
compiler_dirs:
ifeq ($(OS),Windows_NT)
	@if not exist "$(exec_path_r)" mkdir "$(exec_path_r)"
	@if not exist "$(exec_path_d)" mkdir "$(exec_path_d)"
else
	@mkdir -p $(exec_path_r) $(exec_path_d)
endif

build_comp: compiler_dirs $(COMP_CORE_OBJECTS) $(COMP_ASM_OBJECTS) $(COMP_DRIVER_OBJECT) $(COMP_LINKER_OBJECTS)
	$(CCCOMP) $(COMP_FLAGS) compiler/comp.cpp $(COMP_CORE_OBJECTS) $(COMP_ASM_OBJECTS) $(COMP_DRIVER_OBJECT) $(COMP_LINKER_OBJECTS) $(COMP_LINK_FLAGS) -o $(target_compiler)
	$(compiler_copy)
ifeq ($(OS),Windows_NT)
	@if exist ".\$(COMPNAME).exe" del ".\$(COMPNAME).exe"
	$(shortcut_comp)
else ifeq ("$(wildcard $(shortcut_check_comp))","")
	$(shortcut_comp)
endif

build_comp_dbg: compiler_dirs $(COMP_ASM_OBJECTS) $(COMP_DRIVER_OBJECT) $(COMP_LINKER_OBJECTS)
	$(CCCOMP) $(dbg_flags) $(COMP_FLAGS) compiler/comp.cpp $(COMP_FILES) $(COMP_ASM_OBJECTS) $(COMP_DRIVER_OBJECT) $(COMP_LINKER_OBJECTS) -o $(target_compiler_dbg)

build_compiler: build_comp
build_compiler_dbg: build_comp_dbg

test_compiler: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/tests/frontend_tests.cpp $(COMP_TEST_OBJECTS) -o $(target_compiler_tests)
	$(target_compiler_tests)

build_all: build_comp
build_dbg: build_comp_dbg


.PHONY: test_frame_layout
target_frame_layout_tests = $(exec_path_d)/frame_layout_tests$(comp_ext)
test_frame_layout: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/tests/frame_layout_tests.cpp $(COMP_TEST_OBJECTS) -o $(target_frame_layout_tests)
	$(target_frame_layout_tests)

test_compiler: test_frame_layout

# Headless lowering integration tests link the production VM without its CLI main.
target_lowering_vm = $(exec_path_d)/lowering_vm$(comp_ext)
.PHONY: build_lowering_vm
build_lowering_vm: compiler_dirs
	$(CC) compiler/tests/vm_runner.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_lowering_vm)

.PHONY: build_store_trace_vm
build_store_trace_vm: compiler_dirs
	$(CC) -DTKYC_TRACE_WRITES compiler/regressions/store_trace_vm.c $(filter-out $(wildcard ./*.c),$(SRCS)) -Wl,--wrap=CPU_write_dest,--wrap=CPU_decode_src,--wrap=CPU_decode_dest -o $(exec_path_d)/store_trace_vm$(comp_ext)

.PHONY: test_o1_review
test_o1_review: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/regressions/o1_review_tests.cpp $(COMP_TEST_OBJECTS) -o $(exec_path_d)/o1_review_tests$(comp_ext)
	$(exec_path_d)/o1_review_tests$(comp_ext)

test_compiler: test_o1_review

target_assembly_tests = $(exec_path_d)/assembly_lowering_tests$(comp_ext)
.PHONY: test_assembly_lowering test_lowering_vm
test_assembly_lowering: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/tests/assembly_lowering_tests.cpp $(COMP_TEST_OBJECTS) -o $(target_assembly_tests)
	$(target_assembly_tests)

test_compiler: test_assembly_lowering

target_optimization_tests = $(exec_path_d)/optimization_tests$(comp_ext)
.PHONY: test_optimizations
.PHONY: test_power_root
test_power_root: build_comp build_lowering_vm
	$(PYTHON) compiler/tests/power_root_integration.py $(target_compiler) $(target_lowering_vm)

test_optimizations: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/tests/optimization_tests.cpp $(COMP_TEST_OBJECTS) -o $(target_optimization_tests)
	$(target_optimization_tests)

test_compiler: test_optimizations

.PHONY: test_o1_native
test_o1_native: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/validation/native_optimizations.cpp $(COMP_TEST_OBJECTS) -o $(exec_path_d)/o1_native_checks$(comp_ext)
	$(exec_path_d)/o1_native_checks$(comp_ext)

test_compiler: test_o1_native

.PHONY: test_o1_control
test_o1_control: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/validation/control_optimizations.cpp $(COMP_TEST_OBJECTS) -o $(exec_path_d)/o1_control_checks$(comp_ext)
	$(exec_path_d)/o1_control_checks$(comp_ext)

test_compiler: test_o1_control

# Requires Python 3 on PATH. No window, BIOS boot, or timer thread is started.
PYTHON ?= python
target_backend_fixtures = $(exec_path_d)/backend_fixtures$(comp_ext)
.PHONY: build_backend_fixtures
build_backend_fixtures: compiler_dirs $(COMP_TEST_OBJECTS)
	$(CCCOMP) $(COMP_TEST_FLAGS) compiler/tests/backend_fixtures.cpp $(COMP_TEST_OBJECTS) -o $(target_backend_fixtures)

test_lowering_vm: build_comp build_asm build_lowering_vm build_backend_fixtures
	$(PYTHON) compiler/tests/lowering_integration.py $(target_compiler) $(target_asm) $(target_lowering_vm) $(target_backend_fixtures) -O0
	$(PYTHON) compiler/tests/lowering_integration.py $(target_compiler) $(target_asm) $(target_lowering_vm) $(target_backend_fixtures) -O1
	$(PYTHON) compiler/tests/optimization_integration.py $(target_compiler) $(target_lowering_vm)

.PHONY: test_bit_assignment
test_bit_assignment: build_comp build_asm build_lowering_vm
	$(PYTHON) compiler/regressions/bit_assignment_integration.py $(target_compiler) $(target_asm) $(target_lowering_vm)

.PHONY: test_bit_concatenation
test_bit_concatenation: build_comp build_asm build_lowering_vm
	$(PYTHON) compiler/regressions/bit_concatenation_integration.py $(target_compiler) $(target_asm) $(target_lowering_vm)

.PHONY: test_bitseq
test_bitseq: build_comp build_asm build_lowering_vm
	$(PYTHON) compiler/regressions/bitseq_integration.py $(target_compiler) $(target_asm) $(target_lowering_vm)

# Real BIOS framebuffer, interrupt dispatch, keyboard editing and cursor checks.
.PHONY: test_bios_io
test_bios_io: build_comp
	$(PYTHON) comp_progs/tests/keyboard_integration.py

# Exact formatted output, binary32 rounding and variadic handling on the real CPU.
.PHONY: test_bios_printf
test_bios_printf: build_comp build_lowering_vm
	$(PYTHON) comp_progs/tests/printf_integration.py --compiler "$(target_compiler)" --runner "$(target_lowering_vm)"

# BIOS disk ABI and real hardware IRQ handshake, at both optimization levels.
.PHONY: test_bios_disk
test_bios_disk: build_comp
	$(PYTHON) comp_progs/regressions/disk_integration.py --compiler "$(target_compiler)"

PREVIOUS_COMPILER ?= bin/optimization-baseline/tkyc-before.exe
.PHONY: benchmark_optimizations
benchmark_optimizations: build_comp build_lowering_vm
	$(PYTHON) compiler/benchmarks/compare_optimizations.py --previous "$(PREVIOUS_COMPILER)" --compiler "$(target_compiler)" --runner "$(target_lowering_vm)"

# Production CPU tests for sign extension and numeric binary32 conversions.
target_vm_conversion_tests = $(exec_path_d)/vm_conversion_tests$(comp_ext)
.PHONY: test_vm_conversions
test_vm_conversions: compiler_dirs build_asm build_lowering_vm
	$(CC) vm/tests/conversion_tests.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_vm_conversion_tests)
	$(target_vm_conversion_tests)
	$(PYTHON) vm/tests/assembly_conversions.py $(target_asm) $(target_lowering_vm)

# Float arithmetic is also checked with optimization enabled to exercise fenv boundaries.
target_vm_float_tests = $(exec_path_d)/vm_float_tests$(comp_ext)
.PHONY: build_vm_float_tests test_vm_floats
build_vm_float_tests: compiler_dirs
	$(CC) -O2 vm/tests/float_tests.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_vm_float_tests)
test_vm_floats: build_vm_float_tests build_asm build_lowering_vm
	$(target_vm_float_tests)
	$(PYTHON) vm/tests/assembly_floats.py $(target_asm) $(target_lowering_vm)

# PCREQ must retain the faulting opcode address across handler instructions.
target_vm_exception_pc_tests = $(exec_path_d)/vm_exception_pc_tests$(comp_ext)
.PHONY: test_vm_exception_pc
test_vm_exception_pc: compiler_dirs
	$(CC) vm/tests/exception_pc_tests.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_vm_exception_pc_tests)
	$(target_vm_exception_pc_tests)

# Monotonic timer and hardware halt/wakeup tests, without a window.
target_vm_timing_tests = $(exec_path_d)/vm_timing_tests$(comp_ext)
.PHONY: test_vm_timing
test_vm_timing: compiler_dirs
	$(CC) -O2 vm/tests/timing_tests.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_vm_timing_tests)
	$(target_vm_timing_tests)
	$(PYTHON) vm/tests/debug_timer_tests.py "$(target_vm_timing_tests)"

# Real disk worker, register ports and idle/in-flight shutdown, without a window.
target_vm_disk_tests = $(exec_path_d)/vm_disk_tests$(comp_ext)
.PHONY: test_vm_disks
test_vm_disks: compiler_dirs
	$(CC) -O2 vm/tests/disk_tests.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_vm_disk_tests)
	$(target_vm_disk_tests) "$(exec_path_d)/vm_disk_test.img"

# Headless shell disk transfers using ordinary file I/O and sN LBA notation.
target_vm_disk_shell_runner = $(exec_path_d)/vm_disk_shell_runner$(comp_ext)
.PHONY: test_vm_disk_shell
test_vm_disk_shell: compiler_dirs build_emu
	$(CC) vm/tests/disk_shell_runner.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_vm_disk_shell_runner)
	$(PYTHON) vm/tests/disk_shell_tests.py "$(target)" "$(target_vm_disk_shell_runner)"

# Editor tooling links the frontend directly, without the assembler CLI bridge.
target_lsp = $(subst \,/,$(exec_path_r))/tkyc-lsp$(comp_ext)
LSP_HEADERS = $(call rwildcard,./compiler/headers,*.hpp) $(wildcard ./compiler/lsp/*.hpp ./compiler/lsp/vendor/*.hpp)
LSP_OPT_FLAGS ?= -O2
.PHONY: build_lsp test_lsp
build_lsp: $(target_lsp)

$(target_lsp): compiler/lsp/Server.cpp $(COMP_FILES) $(LSP_HEADERS) | compiler_dirs
	$(CCCOMP) -Wall -Wextra -Wpedantic -Werror $(LSP_OPT_FLAGS) $(COMP_FLAGS) -I ./compiler/lsp/vendor compiler/lsp/Server.cpp $(COMP_FILES) $(COMP_LINK_FLAGS) -pthread -o $(target_lsp)

test_lsp: build_lsp
	$(PYTHON) compiler/lsp/tests/protocol_tests.py $(target_lsp)

.PHONY: test_multi_input
test_multi_input: build_comp build_lowering_vm
	$(PYTHON) compiler/tests/multi_input_integration.py $(target_compiler) $(target_lowering_vm)

.PHONY: test_storage_classes
test_storage_classes: build_comp build_lowering_vm
	$(PYTHON) compiler/regressions/storage_classes_integration.py $(target_compiler) $(target_lowering_vm)

# Standalone TKYO static linker. It shares serialization definitions, not the assembler parser.
target_linker = $(subst \,/,$(exec_path_r))/$(LINKNAME)$(comp_ext)
target_linker_dbg = $(subst \,/,$(exec_path_d))/$(LINKNAME)_dbg$(comp_ext)
ifeq ($(OS),Windows_NT)
    # Hard links do not require administrator privileges; refresh after rebuilding.
    shortcut_linker = cmd /c mklink /H ".\$(LINKNAME).exe" "$(subst /,\,$(target_linker))"
else
    shortcut_linker = ln -s "$(target_linker)" "./$(LINKNAME)"
endif
.PHONY: build_ld build_ld_dbg build_linker build_linker_dbg test_object_linker
build_ld: compiler_dirs
	$(CCCOMP) $(LINK_FLAGS) $(LINK_FILES) $(COMP_LINK_FLAGS) -o $(target_linker)
ifeq ($(OS),Windows_NT)
	@if exist ".\$(LINKNAME).exe" del ".\$(LINKNAME).exe"
	$(shortcut_linker)
else ifeq ("$(wildcard ./$(LINKNAME))","")
	$(shortcut_linker)
endif

build_ld_dbg: compiler_dirs
	$(CCCOMP) $(dbg_flags) $(LINK_FLAGS) $(LINK_FILES) -o $(target_linker_dbg)

build_linker: build_ld
build_linker_dbg: build_ld_dbg
build_all: build_ld
build_dbg: build_ld_dbg

test_object_linker: build_asm build_ld
	$(PYTHON) linker/tests/integration.py $(target_asm) $(target_linker)

# Segmented ABI: independent CS/DS placement, DS=SS, and absolute compatibility.
target_segmented_vm = $(exec_path_d)/segmented_vm$(comp_ext)
.PHONY: build_segmented_vm test_segmented_toolchain
build_segmented_vm: compiler_dirs
	$(CC) linker/tests/segmented_vm_runner.c $(filter-out $(wildcard ./*.c),$(SRCS)) -o $(target_segmented_vm)

test_segmented_toolchain: build_asm build_ld build_comp build_segmented_vm
	$(PYTHON) linker/tests/segmented.py $(target_asm) $(target_linker) $(target_compiler) $(target_segmented_vm)

.PHONY: test_disassembler
test_disassembler: build_asm build_ld
	$(PYTHON) assembler/tests/disassembly_tests.py $(target_asm) $(target_linker)

.PHONY: test_mode_instructions
test_mode_instructions: build_asm build_comp build_ld
	$(PYTHON) assembler/tests/mode_instructions.py $(target_asm) $(target_compiler) $(target_linker)

.PHONY: test_compiler_objects
test_compiler_objects: build_comp build_asm build_ld build_lowering_vm
	$(PYTHON) compiler/tests/object_integration.py $(target_compiler) $(target_asm) $(target_linker) $(target_lowering_vm)

.PHONY: test_compiler_flat
test_compiler_flat: build_comp build_lowering_vm
	$(PYTHON) compiler/tests/flat_integration.py $(target_compiler) $(target_lowering_vm)
