CC ?= gcc
CFLAGS := -std=c99 -Wall -Wextra -pedantic

SRC_DIR := src
BUILD_DIR := build
TARGET := essc
VM_TARGET := essvm

SOURCES := $(wildcard $(SRC_DIR)/*.c)
ESSC_SOURCES := $(filter-out $(SRC_DIR)/essvm.c,$(SOURCES))
OBJECTS := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(ESSC_SOURCES))
VM_OBJECTS := $(BUILD_DIR)/essvm.o $(BUILD_DIR)/vm.o \
              $(BUILD_DIR)/bytecode.o $(BUILD_DIR)/common.o

.PHONY: all clean test bootstrap advanced test-advanced test-endian

all: $(TARGET) $(VM_TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS)

$(VM_TARGET): $(VM_OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(VM_OBJECTS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -I$(SRC_DIR) -c -o $@ $<

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Self-hosting bootstrap.
bootstrap: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) src_ess/essc.ess -o $(BUILD_DIR)/essc_stage1
	@./$(BUILD_DIR)/essc_stage1 src_ess/essc.ess -o $(BUILD_DIR)/essc_stage2
	@./$(BUILD_DIR)/essc_stage2 examples/hello.ess -o $(BUILD_DIR)/hello_self
	@output="$$($(BUILD_DIR)/hello_self)" && \
	  test "$$output" = "Hello World!" && \
	  echo "Bootstrap passed: E// compiled E//, independent of C"

# Advanced systems examples.
advanced: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) examples/elf_reader.ess -o $(BUILD_DIR)/elf_reader
	@./$(TARGET) examples/net_echo.ess -o $(BUILD_DIR)/net_echo
	@./$(TARGET) examples/fib_bench.ess -o $(BUILD_DIR)/fib_bench
	@./$(TARGET) examples/endian_test.ess -o $(BUILD_DIR)/endian_test
	@echo "Advanced examples built: elf_reader, net_echo, fib_bench, endian_test"

test-endian: advanced $(VM_TARGET)
	@./$(TARGET) examples/endian_test.ess -o $(BUILD_DIR)/endian_test
	@out="$$(./$(BUILD_DIR)/endian_test)" && \
	  echo "$$out" | grep -q "be_u16 ok: 12 34" && \
	  echo "$$out" | grep -q "le_u16 ok: 34 12" && \
	  echo "$$out" | grep -q "be_u32 ok: 11 22 33 44" && \
	  echo "$$out" | grep -q "be_u64 ok: 11 22 33 44 55 66 77 88" && \
	  echo "$$out" | grep -q "big bitstruct ok: 7f 45 4c 46" && \
	  echo "$$out" | grep -q "native u16: little" && \
	  echo "$$out" | grep -q "endian test passed" && \
	  echo "Advanced test passed: be/le types, @endian bitstructs, little default"
	@./$(TARGET) --endian=big examples/endian_test.ess -o $(BUILD_DIR)/endian_test_be
	@out="$$(./$(BUILD_DIR)/endian_test_be)" && \
	  echo "$$out" | grep -q "be_u16 ok: 12 34" && \
	  echo "$$out" | grep -q "le_u16 ok: 34 12" && \
	  echo "$$out" | grep -q "native u16: big (12 34)" && \
	  echo "$$out" | grep -q "endian test passed" && \
	  echo "Advanced test passed: --endian=big changes default memory order"
	@bytes="$$(./$(TARGET) --vm examples/endian_vm_test.ess | od -An -tx1 | tr -d ' \n')" && \
	  test "$$bytes" = "1122334444332211" && \
	  ./$(TARGET) --emit-bytecode -o $(BUILD_DIR)/endian_vm.essb examples/endian_vm_test.ess && \
	  bytes="$$(./$(VM_TARGET) $(BUILD_DIR)/endian_vm.essb | od -An -tx1 | tr -d ' \n')" && \
	  test "$$bytes" = "1122334444332211" && \
	  echo "Advanced test passed: VM and essvm honor be/le pointer byte order"

test-advanced: advanced test-endian
	@./$(TARGET) examples/hello.ess -o $(BUILD_DIR)/hello
	@./$(BUILD_DIR)/elf_reader $(BUILD_DIR)/hello | grep -q "ELF magic: 7f 45 4c 46" && \
	  ./$(BUILD_DIR)/elf_reader $(BUILD_DIR)/hello | grep -q "entry: 0x" && \
	  echo "Advanced test passed: ELF64 magic + entry point parsed"
	@out="$$(./$(BUILD_DIR)/fib_bench)" && \
	  echo "$$out" | grep -q "fib(60) = 1548008755920" && \
	  echo "Advanced test passed: fib(60) benchmark"
	@port=18471; \
	  timeout 15 ./$(BUILD_DIR)/net_echo $$port 2 > $(BUILD_DIR)/net.out 2>&1 & \
	  pid=$$!; \
	  if python3 tests/net_client.py $$port > $(BUILD_DIR)/net.client1 && \
	     python3 tests/net_client.py $$port > $(BUILD_DIR)/net.client2; then \
	    wait $$pid; \
	  else \
	    kill $$pid 2>/dev/null; wait $$pid 2>/dev/null; exit 1; \
	  fi; \
	  test "$$(cat $(BUILD_DIR)/net.client1)" = "E// echo" && \
	  test "$$(cat $(BUILD_DIR)/net.client2)" = "E// echo" && \
	  test "$$(grep -c 'request: ping' $(BUILD_DIR)/net.out)" -eq 2 && \
	  echo "Advanced test passed: TCP echo, 2 connections, per-connection arena"

# Core language + bootstrap checks.
test: $(TARGET) $(VM_TARGET) bootstrap
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) examples/hello.ess -o $(BUILD_DIR)/hello && \
	  output="$$($(BUILD_DIR)/hello)" && \
	  test "$$output" = "Hello World!" && \
	  echo "Hello test passed: 'Hello World!', exit 0"
	@./$(TARGET) examples/arena_test.ess -o $(BUILD_DIR)/arena_test && \
	  expected="$$(printf 'arena\nOK\narena\nHi\narena ok')" && \
	  actual="$$($(BUILD_DIR)/arena_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Lexical scope test passed: lexical scopes + arenas, exit 0"
	@./$(TARGET) examples/ownership_test.ess -o $(BUILD_DIR)/ownership_test && \
	  expected="$$(printf 'OK\nok')" && \
	  actual="$$($(BUILD_DIR)/ownership_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Move test passed: move accepted, exit 0"
	@if ./$(TARGET) tests/use_after_move.ess -o $(BUILD_DIR)/bad1 2>$(BUILD_DIR)/err1.txt; then \
	  echo "use-after-move was not rejected"; exit 1; \
	fi && grep -q "use of moved 'buf'" $(BUILD_DIR)/err1.txt && \
	  echo "Ownership check: use-after-move rejected"
	@if ./$(TARGET) tests/double_move.ess -o $(BUILD_DIR)/bad2 2>$(BUILD_DIR)/err2.txt; then \
	  echo "double move was not rejected"; exit 1; \
	fi && grep -q "use of moved 'buf'" $(BUILD_DIR)/err2.txt && \
	  echo "Ownership check: double move rejected"
	@if ./$(TARGET) tests/expired_arena.ess -o $(BUILD_DIR)/bad3 2>$(BUILD_DIR)/err3.txt; then \
	  echo "out-of-scope arena pointer was not rejected"; exit 1; \
	fi && grep -q "arena pointer 'p' out of scope" $(BUILD_DIR)/err3.txt && \
	  echo "Ownership check: out-of-scope arena pointer rejected"
	@if ./$(TARGET) examples/fail_move.ess -o $(BUILD_DIR)/fail_move 2>$(BUILD_DIR)/err_move.txt; then \
	  echo "examples/fail_move.ess was not rejected"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/err_move.txt)" -eq 1 && \
	  grep -q "use of moved 'buf'" $(BUILD_DIR)/err_move.txt && \
	  echo "Ownership example rejected: fail_move.ess (one line)"
	@if ./$(TARGET) examples/fail_scope.ess -o $(BUILD_DIR)/fail_scope 2>$(BUILD_DIR)/err_scope.txt; then \
	  echo "examples/fail_scope.ess was not rejected"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/err_scope.txt)" -eq 1 && \
	  grep -q "arena pointer 'p' out of scope" $(BUILD_DIR)/err_scope.txt && \
	  echo "Ownership example rejected: fail_scope.ess (one line)"
	@./$(TARGET) examples/hw_test.ess -o $(BUILD_DIR)/hw_test && \
	  $(BUILD_DIR)/hw_test > $(BUILD_DIR)/hw.out && \
	  printf '\012\003ok\n' > $(BUILD_DIR)/hw.expected && \
	  cmp -s $(BUILD_DIR)/hw.out $(BUILD_DIR)/hw.expected && \
	  echo "Hardware test passed: registers, bitstructs, raw opcodes, inline asm, exit 0"
	@./$(TARGET) examples/hybrid_test.ess -o $(BUILD_DIR)/hybrid_test && \
	  expected="$$(printf 'Hello, E//!\nstring ok\nvector ok\nlow ok')" && \
	  actual="$$($(BUILD_DIR)/hybrid_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Hybrid test passed: @low + @high, session str/vec, scope cleanup"
	@./$(TARGET) examples/reg_scope_test.ess -o $(BUILD_DIR)/reg_scope_test && \
	  test "$$($(BUILD_DIR)/reg_scope_test)" = "12" && \
	  echo "Register scope test passed: no slot leak from register bindings"
	@if ./$(TARGET) examples/fail_low_high.ess -o $(BUILD_DIR)/fail_low_high 2>$(BUILD_DIR)/fail_low_high.err; then \
	  echo "examples/fail_low_high.ess was not rejected"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/fail_low_high.err)" -eq 1 && \
	  grep -q "high-level construct 'str' forbidden in @low mode" $(BUILD_DIR)/fail_low_high.err && \
	  echo "Hybrid check: str inside @low rejected (one line)"
	@./$(TARGET) examples/vm_test.ess --vm > $(BUILD_DIR)/vm.out && \
	  printf 'VM OK\n*VM OK\n' > $(BUILD_DIR)/vm.expected && \
	  cmp -s $(BUILD_DIR)/vm.out $(BUILD_DIR)/vm.expected && \
	  echo "Bytecode test passed: essc --vm ran bytecode, exit 0"
	@./$(TARGET) examples/vm_test.ess --emit-bytecode -o $(BUILD_DIR)/vm_test.essb && \
	  ./$(VM_TARGET) $(BUILD_DIR)/vm_test.essb > $(BUILD_DIR)/vm2.out && \
	  cmp -s $(BUILD_DIR)/vm2.out $(BUILD_DIR)/vm.expected && \
	  echo "Bytecode test passed: essvm ran saved bytecode, exit 0"
	@head -c 32 $(BUILD_DIR)/vm_test.essb > $(BUILD_DIR)/trunc.essb && \
	  if ./$(VM_TARGET) $(BUILD_DIR)/trunc.essb >/dev/null 2>&1; then \
	    echo "truncated .essb was not rejected"; exit 1; \
	  fi && \
	  echo "Bytecode check: truncated .essb rejected"

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(VM_TARGET)
