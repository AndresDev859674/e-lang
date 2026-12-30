CC ?= gcc
CFLAGS := -std=c99 -Wall -Wextra -pedantic
LDFLAGS ?=

SRC_DIR := src
BUILD_DIR := build
TARGET := essc
VM_TARGET := essvm

INCLUDES := -I$(SRC_DIR) -I$(SRC_DIR)/frontend -I$(SRC_DIR)/codegen \
            -I$(SRC_DIR)/platform -I$(SRC_DIR)/vm

# The demo project may live under examples/ or demos/ depending on checkout
# organization; resolve whichever build.ess is present.
DEMO_BUILD := $(firstword $(wildcard demos/project_demo/build.ess examples/project_demo/build.ess))
DEMO_OUTPUT := $(if $(DEMO_BUILD),$(dir $(DEMO_BUILD))build/project_demo,)

# Exact expected output of examples/crypto_hash_test.ess: RFC/NIST known-answer
# vectors for lib/hash.ess and lib/crypto.ess. printf expands the \n escapes.
CRYPTO_EXPECTED := crc32 = cbf43926\nfnv1a_64 = a430d84680aabd0b\ndjb2_64 = 000000310f923099\nsha256(abc) = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\nsha256(empty) = e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\nsha256(56) = 248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1\nsha256(130) = 1e3c4f4750c8c29bbfa9ced317788176b156d342e57f7777f62fd7221a44312f\nchacha20_rfc8439 = ok\nchacha20_roundtrip = ok\nct_memeq = ok\ncrypto_hash_test: all ok

SOURCES := $(wildcard $(SRC_DIR)/*.c $(SRC_DIR)/*/*.c)
ESSC_SOURCES := $(filter-out $(SRC_DIR)/vm/essvm.c,$(SOURCES))
OBJECTS := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(ESSC_SOURCES))
VM_OBJECTS := $(BUILD_DIR)/vm/essvm.o $(BUILD_DIR)/vm/vm.o \
              $(BUILD_DIR)/vm/bytecode.o $(BUILD_DIR)/common.o

.PHONY: all clean test bootstrap advanced test-advanced test-endian \
        test-targets test-cross test-x86-16 test-arm32 test-riscv64 \
        test-apps test-comments test-use test-lib test-unit test-build-sys test-tools test-extern test-sdl test-no-nasm test-direct-run test-structs-cross test-switch-cross test-mips-ppc test-win32 test-win64 test-mips-ppc-asm

all: $(TARGET) $(VM_TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJECTS)

$(VM_TARGET): $(VM_OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VM_OBJECTS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -c -o $@ $<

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

# General-purpose user-space applications: strings, vectors, sessions,
# algorithms, and zero-copy byte pointers in one program each.
test-apps: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) examples/cli_wordcount.ess -o $(BUILD_DIR)/cli_wordcount
	@out="$$($(BUILD_DIR)/cli_wordcount 'the quick brown fox')" && \
	  expected="$$(printf 'wordcount v1\nlines=1\nwords=4\nchars=19\nlongest=5')" && \
	  test "$$out" = "$$expected" && \
	  echo "App test passed: cli_wordcount (str + vec + session)"
	@if $(BUILD_DIR)/cli_wordcount > $(BUILD_DIR)/wc_usage.txt 2>&1; then \
	  echo "wordcount accepted a missing argument"; exit 1; \
	fi && grep -q 'usage: wordcount' $(BUILD_DIR)/wc_usage.txt && \
	  echo "App test passed: cli_wordcount usage path"
	@./$(TARGET) examples/kv_config_parser.ess -o $(BUILD_DIR)/kv_config_parser
	@out="$$($(BUILD_DIR)/kv_config_parser)" && \
	  expected="$$(printf 'kv-config: zero-copy\nhost=localhost\nport=8080\nmode=fast')" && \
	  test "$$out" = "$$expected" && \
	  echo "App test passed: kv_config_parser (@high + @low zero-copy)"
	@./$(TARGET) examples/algo_sort_search.ess -o $(BUILD_DIR)/algo_sort_search
	@out="$$($(BUILD_DIR)/algo_sort_search)" && \
	  expected="$$(printf 'algo sort+search\nsorted:3 7 8 11 19 25 42\nfound 19 at 4')" && \
	  test "$$out" = "$$expected" && \
	  echo "App test passed: algo_sort_search (sort + binary search)"

# Direct file inclusion: `use "path/file.ess";` + circular rejection.
test-use: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) examples/use_test.ess -o $(BUILD_DIR)/use_test && \
	  test "$$($(BUILD_DIR)/use_test)" = "use ok" && \
	  echo "Inclusion test passed: use \"...\" attaches an .ess library"
	@if ./$(TARGET) tests/fail_circular_a.ess \
	  -o $(BUILD_DIR)/bad_circular_a > $(BUILD_DIR)/circular.err 2>&1; then \
	  echo "circular include was not rejected"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/circular.err)" -eq 1 && \
	  grep -q "circular include" $(BUILD_DIR)/circular.err && \
	  echo "Inclusion check: circular include rejected (one line)"

# lib/hash.ess and lib/crypto.ess: pure E// hash and crypto modules checked
# against RFC/NIST known-answer vectors, from this tree and from a directory
# that cannot see lib/ relative to the source file.
test-lib: $(TARGET)
	@mkdir -p $(BUILD_DIR) && \
	  expected="$$(printf '$(CRYPTO_EXPECTED)')" && \
	  ./$(TARGET) examples/crypto_hash_test.ess -o $(BUILD_DIR)/crypto_hash_test && \
	  actual="$$($(BUILD_DIR)/crypto_hash_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Library test passed: crc32/fnv1a_64/djb2_64/sha256/chacha20/ct_memeq vectors"
	@mkdir -p $(BUILD_DIR)/lib_scratch && rm -rf $(BUILD_DIR)/lib_scratch/* && \
	  expected="$$(printf '$(CRYPTO_EXPECTED)')" && \
	  (cd $(BUILD_DIR)/lib_scratch && \
	    $(CURDIR)/$(TARGET) $(CURDIR)/examples/crypto_hash_test.ess -o crypto_hash_test) && \
	  out="$$(cd $(BUILD_DIR)/lib_scratch && ./crypto_hash_test)" && \
	  test "$$out" = "$$expected" && \
	  rm -rf $(BUILD_DIR)/lib_scratch && \
	  echo "Library test passed: use \"lib/...\" resolves from a foreign working directory"
	@rm -rf $(BUILD_DIR)/prefix $(BUILD_DIR)/lib_scratch && \
	  mkdir -p $(BUILD_DIR)/prefix/bin $(BUILD_DIR)/prefix/share/e-lang \
	    $(BUILD_DIR)/lib_scratch && \
	  cp $(TARGET) $(BUILD_DIR)/prefix/bin/ && \
	  cp -r lib $(BUILD_DIR)/prefix/share/e-lang/ && \
	  expected="$$(printf '$(CRYPTO_EXPECTED)')" && \
	  (cd $(BUILD_DIR)/lib_scratch && \
	    $(CURDIR)/$(BUILD_DIR)/prefix/bin/$(notdir $(TARGET)) \
	      $(CURDIR)/examples/crypto_hash_test.ess -o crypto_hash_test) && \
	  out="$$(cd $(BUILD_DIR)/lib_scratch && ./crypto_hash_test)" && \
	  test "$$out" = "$$expected" && \
	  rm -rf $(BUILD_DIR)/prefix $(BUILD_DIR)/lib_scratch && \
	  echo "Library test passed: prefix install resolves <prefix>/share/e-lang/lib"

# Zero-dependency unit testing: `test "..." { ... }` blocks, assert(...),
# and the essc --test runner. Normal builds must strip every test block.
test-unit: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) --test examples/unit_test_demo.ess -o $(BUILD_DIR)/ut_demo && \
	  out="$$($(BUILD_DIR)/ut_demo)" && \
	  expected="$$(printf '[PASS] crc32 known vectors\n[PASS] fnv1a_64 and djb2_64 of hello\n[PASS] struct field math\n[PASS] enum classify\n4 passed')" && \
	  test "$$out" = "$$expected" && \
	  echo "Unit test passed: --test runner (4 blocks, lib/hash.ess + struct/enum)"
	@printf 'test "failing assert" {\n    assert(0);\n}\n' \
	  > $(BUILD_DIR)/ut_fail.ess && \
	  ./$(TARGET) --test $(BUILD_DIR)/ut_fail.ess -o $(BUILD_DIR)/ut_fail && \
	  if $(BUILD_DIR)/ut_fail > $(BUILD_DIR)/ut_fail.out \
	    2> $(BUILD_DIR)/ut_fail.err; then \
	    echo "failing assert did not exit non-zero"; exit 1; \
	  fi && \
	  grep -q 'assert failed: test "failing assert", line 2' \
	    $(BUILD_DIR)/ut_fail.err && \
	  test ! -s $(BUILD_DIR)/ut_fail.out && \
	  echo "Unit test check: failing assert exits 1 with test name and line"
	@printf 'test "stripped in normal builds" {\n    assert(0);\n}\n\nfn main() -> u64 {\n    sys_write(1, "prod", 4);\n    ret 0;\n}\n' \
	  > $(BUILD_DIR)/ut_strip.ess && \
	  ./$(TARGET) $(BUILD_DIR)/ut_strip.ess -o $(BUILD_DIR)/ut_strip && \
	  out="$$($(BUILD_DIR)/ut_strip)" && \
	  test "$$out" = "prod" && \
	  echo "Unit test check: normal build strips test blocks cleanly"

# Lexer checks for C-style block comments.
test-comments: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@if ./$(TARGET) tests/fail_unclosed_comment.ess \
	  -o $(BUILD_DIR)/bad_comment > $(BUILD_DIR)/unclosed_comment.err 2>&1; then \
	  echo "unclosed block comment was not rejected"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/unclosed_comment.err)" -eq 1 && \
	  grep -q "line 2: unterminated block comment" $(BUILD_DIR)/unclosed_comment.err && \
	  echo "Lexer check passed: unterminated block comment rejected (one line)"
	@if ./$(TARGET) tests/fail_comment_line.ess \
	  -o $(BUILD_DIR)/bad_comment_line > $(BUILD_DIR)/comment_line.err 2>&1; then \
	  echo "line after block comment was not diagnosed"; exit 1; \
	fi && grep -q "line 6: undeclared 'ghost'" $(BUILD_DIR)/comment_line.err && \
	  echo "Lexer check passed: line numbers tracked across block comments"

# Native E// build system: `essc build` interprets build.ess and runs the
# manifest it declares.
test-build-sys: $(TARGET)
	@test -n "$(DEMO_BUILD)" || { echo "project_demo sources missing"; exit 1; }
	@rm -rf $(dir $(DEMO_BUILD))build
	@out="$$(./$(TARGET) build -f $(DEMO_BUILD))" && \
	  test "$$out" = "$$(printf '  build project_demo\n  run ./build/project_demo\n6 120')" && \
	  test -x $(DEMO_OUTPUT) && \
	  echo "Build system test passed: build.ess registered and built project_demo"
	@rm -rf demos/c_hybrid_demo/build
	@out="$$(./$(TARGET) build -f demos/c_hybrid_demo/build.ess)" && \
	  echo "$$out" | grep -q "c_hybrid_demo: preparing" && \
	  echo "$$out" | grep -q "c_app: 7" && \
	  echo "$$out" | grep -q "hello from E//" && \
	  echo "Build system test passed: C object, static library, C exe, E// exe"
	@out="$$(./$(TARGET) build -f demos/c_hybrid_demo/build.ess)" && \
	  echo "$$out" | grep -q "up-to-date helper" && \
	  echo "$$out" | grep -q "up-to-date main_ess" && \
	  echo "$$out" | grep -q "up-to-date c_app" && \
	  echo "Incremental build test passed: up-to-date targets skipped"

# Static safety auditor written in E//.
test-tools: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) tools/ess_audit.ess -o $(BUILD_DIR)/ess_audit
	@$(BUILD_DIR)/ess_audit examples/hello.ess > $(BUILD_DIR)/audit_clean.out 2>&1 && \
	  grep -q "ess_audit: clean" $(BUILD_DIR)/audit_clean.out && \
	  echo "Audit test passed: hello.ess is clean (exit 0)"
	@if $(BUILD_DIR)/ess_audit examples/hw_test.ess > $(BUILD_DIR)/audit_risky.out 2>&1; then \
	  echo "ess_audit did not flag examples/hw_test.ess"; exit 1; \
	fi && \
	  grep -q "raw machine code at line" $(BUILD_DIR)/audit_risky.out && \
	  grep -q "inline assembly at line" $(BUILD_DIR)/audit_risky.out && \
	  grep -q "2 finding(s)" $(BUILD_DIR)/audit_risky.out && \
	  echo "Audit test passed: hw_test.ess flagged raw/asm (non-zero exit)"

# extern fn + dynamic shared library (ELF check runs on Linux).
test-extern: $(TARGET)
	@if [ "$$(uname -s)" = "Linux" ]; then \
	  mkdir -p $(BUILD_DIR); \
	  $(CC) -shared -fPIC -o $(BUILD_DIR)/libhelper_fn.so tests/helper_fn.c && \
	  ./$(TARGET) examples/extern_fn_test.ess -L$(BUILD_DIR) -lhelper_fn \
	    -o $(BUILD_DIR)/extern_fn_test && \
	  LD_LIBRARY_PATH=$(BUILD_DIR) $(BUILD_DIR)/extern_fn_test | grep -q "extern ok" && \
	  echo "Extern fn test passed: dynamic shared-library call"; \
	else \
	  echo "extern fn test: skipped (ELF shared-library check runs on Linux)"; \
	fi

# SDL2 demo is optional: build it only when SDL2 is available.
test-sdl: $(TARGET)
	@if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl2; then \
	  rm -rf demos/sdl_demo/build; \
	  ./$(TARGET) build -f demos/sdl_demo/build.ess && \
	  test -x demos/sdl_demo/build/sdl_demo && \
	  echo "SDL2 demo built: demos/sdl_demo/build/sdl_demo"; \
	else \
	  echo "SDL2 demo: skipped (SDL2 not installed)"; \
	fi

# Direct machine-code output: no nasm, no ld.
test-no-nasm: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) -nn examples/hello.ess -o $(BUILD_DIR)/hello_nn && \
	  test "$$($(BUILD_DIR)/hello_nn)" = "Hello World!" && \
	  echo "No-NASM test passed: hello (ELF64 direct)"
	@./$(TARGET) -nn examples/fn_calls_test.ess -o $(BUILD_DIR)/fn_calls_nn && \
	  expected="$$(printf '30 55 3628800 7 18446744073709551615 1 0')" && \
	  actual="$$($(BUILD_DIR)/fn_calls_nn)" && \
	  test "$$actual" = "$$expected" && \
	  echo "No-NASM test passed: functions/recursion"
	@./$(TARGET) -nn examples/structs_arrays_test.ess -o $(BUILD_DIR)/structs_nn && \
	  expected="$$(printf '30 42 49 99 7 16 8 32 173 \nE//')" && \
	  actual="$$($(BUILD_DIR)/structs_nn)" && \
	  test "$$actual" = "$$expected" && \
	  echo "No-NASM test passed: structs/arrays"
	@./$(TARGET) -nn examples/enum_const_switch_test.ess -o $(BUILD_DIR)/enum_nn && \
	  expected="$$(printf '20 20 90 99 3 1 ')" && \
	  actual="$$($(BUILD_DIR)/enum_nn)" && \
	  test "$$actual" = "$$expected" && \
	  echo "No-NASM test passed: const/enum/switch"
	@./$(TARGET) -nn --target=win64 examples/hello.ess -o $(BUILD_DIR)/hello_nn.exe && \
	  test "$$(od -An -tx1 -N2 $(BUILD_DIR)/hello_nn.exe | tr -d ' \n')" = "4d5a" && \
	  echo "No-NASM test passed: win64 PE32+ (MZ signature)"
	@if ./$(TARGET) -nn --target=arm32 examples/hello.ess -o $(BUILD_DIR)/bad_nn > $(BUILD_DIR)/bad_nn.err 2>&1; then \
	  echo "-nn was accepted on arm32"; exit 1; \
	fi && grep -q "only supported for x86_64-linux and win64" $(BUILD_DIR)/bad_nn.err && \
	  echo "No-NASM check: unsupported target rejected (one line)"

# Direct-run: compile and execute in memory without writing output files.
test-direct-run: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@out="$$(./$(TARGET) -dr examples/hello.ess)" && \
	  test "$$out" = "Hello World!" && \
	  echo "Direct-run test passed: hello (@low syscalls, no output file)"
	@out="$$(./$(TARGET) -dr examples/structs_arrays_test.ess)" && \
	  expected="$$(printf '30 42 49 99 7 16 8 32 173 \nE//')" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: structs/arrays"
	@out="$$(./$(TARGET) -dr examples/enum_const_switch_test.ess)" && \
	  expected="$$(printf '20 20 90 99 3 1 ')" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: const/enum/switch"
	@out="$$(./$(TARGET) -dr examples/cli_wordcount.ess 'the quick brown fox')" && \
	  expected="$$(printf 'wordcount v1\nlines=1\nwords=4\nchars=19\nlongest=5')" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: argv forwarding (@high sessions)"
	@out="$$(./$(TARGET) -dr -- examples/cli_wordcount.ess 'the quick brown fox')" && \
	  expected="$$(printf 'wordcount v1\nlines=1\nwords=4\nchars=19\nlongest=5')" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: -- argument separator"
	@status=0; ./$(TARGET) -dr examples/cli_wordcount.ess >/dev/null 2>&1 || status=$$?; \
	  test "$$status" -eq 1 && \
	  echo "Direct-run test passed: child exit status forwarded"
	@cp examples/hello.ess $(BUILD_DIR)/dr_probe.ess && \
	  rm -f $(BUILD_DIR)/dr_probe $(BUILD_DIR)/dr_probe.asm $(BUILD_DIR)/dr_probe.o && \
	  out="$$(./$(TARGET) -dr $(BUILD_DIR)/dr_probe.ess)" && \
	  test "$$out" = "Hello World!" && \
	  test ! -e $(BUILD_DIR)/dr_probe && \
	  test ! -e $(BUILD_DIR)/dr_probe.asm && \
	  test ! -e $(BUILD_DIR)/dr_probe.o && \
	  rm -f $(BUILD_DIR)/dr_probe.ess && \
	  echo "Direct-run test passed: no compiled files left on disk"
	@{ printf '#!/usr/bin/env -S essc -dr\n'; cat examples/hello.ess; } > $(BUILD_DIR)/dr_shebang.ess && \
	  out="$$(./$(TARGET) -dr $(BUILD_DIR)/dr_shebang.ess)" && \
	  test "$$out" = "Hello World!" && \
	  rm -f $(BUILD_DIR)/dr_shebang.ess && \
	  echo "Direct-run test passed: shebang line skipped"
	@out="$$(./$(TARGET) -dr examples/endian_test.ess)" && \
	  echo "$$out" | grep -q "endian test passed" && \
	  echo "Direct-run test passed: assembler/linker fallback"
	@out="$$(./$(TARGET) -dr examples/use_test.ess)" && \
	  test "$$out" = "use ok" && \
	  echo "Direct-run test passed: use include resolution"
	@out="$$(./$(TARGET) -dr examples/crypto_hash_test.ess)" && \
	  expected="$$(printf '$(CRYPTO_EXPECTED)')" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: lib/hash.ess + lib/crypto.ess vectors"
	@expected="$$(printf 'wordcount v1\nlines=1\nwords=1\nchars=6\nlongest=6')" && \
	  out="$$(./$(TARGET) -dr examples/cli_wordcount.ess --help)" && \
	  test "$$out" = "$$expected" && \
	  out="$$(./$(TARGET) -dr examples/cli_wordcount.ess -- --flag)" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: flags after the input reach the program"
	@out="$$(./$(TARGET) -dr examples/cli_wordcount.ess -o)" && \
	  expected="$$(printf 'wordcount v1\nlines=1\nwords=1\nchars=2\nlongest=2')" && \
	  test "$$out" = "$$expected" && \
	  echo "Direct-run test passed: -o after the input is not intercepted"
	@printf 'fn main() -> u64 { ret 3; }\n' > $(BUILD_DIR)/dr_exit.ess && \
	  status=0; ./$(TARGET) -dr $(BUILD_DIR)/dr_exit.ess >/dev/null 2>&1 || status=$$?; \
	  rm -f $(BUILD_DIR)/dr_exit.ess; \
	  test "$$status" -eq 3 && \
	  echo "Direct-run test passed: exact child exit code propagated"
	@printf '#!/usr/bin/env -S essc -dr\n// comment\nfn main() -> u64 { ret nosuch; }\n' \
	  > $(BUILD_DIR)/dr_lines.ess && \
	  status=0; ./$(TARGET) -dr $(BUILD_DIR)/dr_lines.ess \
	    > $(BUILD_DIR)/dr_lines.out 2>&1 || status=$$?; \
	  rm -f $(BUILD_DIR)/dr_lines.ess; \
	  test "$$status" -eq 1 && \
	  grep -q "line 3: undeclared 'nosuch'" $(BUILD_DIR)/dr_lines.out && \
	  echo "Direct-run test passed: shebang keeps diagnostic line numbers"
	@rm -rf $(BUILD_DIR)/dr_no_tmpdir && \
	  out="$$(TMPDIR=$(CURDIR)/$(BUILD_DIR)/dr_no_tmpdir \
	    ./$(TARGET) -dr examples/hello.ess)" && \
	  test "$$out" = "Hello World!" && \
	  test ! -e $(BUILD_DIR)/dr_no_tmpdir && \
	  echo "Direct-run test passed: in-RAM execution needs no temporary directory"
	@rm -rf $(BUILD_DIR)/dr_tmpdir && mkdir -p $(BUILD_DIR)/dr_tmpdir && \
	  out="$$(TMPDIR=$(CURDIR)/$(BUILD_DIR)/dr_tmpdir \
	    ./$(TARGET) -dr examples/endian_test.ess)" && \
	  echo "$$out" | grep -q "endian test passed" && \
	  test -z "$$(ls -A $(BUILD_DIR)/dr_tmpdir)" && \
	  echo "Direct-run test passed: fallback cleans its temporary directory"
	@mkdir -p $(BUILD_DIR)/dr_scratch && rm -rf $(BUILD_DIR)/dr_scratch/* && \
	  before="$$(ls -A $(BUILD_DIR)/dr_scratch)" && \
	  out="$$(cd $(BUILD_DIR)/dr_scratch && \
	    TMPDIR=$(CURDIR)/$(BUILD_DIR)/dr_tmpdir \
	    $(CURDIR)/$(TARGET) -dr $(CURDIR)/examples/hello.ess)" && \
	  test "$$out" = "Hello World!" && \
	  out="$$(cd $(BUILD_DIR)/dr_scratch && \
	    TMPDIR=$(CURDIR)/$(BUILD_DIR)/dr_tmpdir \
	    $(CURDIR)/$(TARGET) -dr $(CURDIR)/examples/endian_test.ess)" && \
	  echo "$$out" | grep -q "endian test passed" && \
	  test "$$before" = "$$(ls -A $(BUILD_DIR)/dr_scratch)" && \
	  test -z "$$(ls -A $(BUILD_DIR)/dr_tmpdir)" && \
	  test -z "$$(ls -d $${TMPDIR:-/tmp}/essc-dr-* 2>/dev/null)" && \
	  echo "Direct-run test passed: no files left in the working directory or /tmp"
	@if [ "$$(uname -s)" = "Linux" ]; then \
	  $(CC) $(CFLAGS) -shared -fPIC -o $(BUILD_DIR)/fail_execve.so \
	    tests/fail_execve.c && \
	  out="$$(LD_PRELOAD=$(CURDIR)/$(BUILD_DIR)/fail_execve.so \
	    ./$(TARGET) -dr examples/hello.ess)" && \
	  test "$$out" = "Hello World!" && \
	  rm -rf $(BUILD_DIR)/dr_no_tmpdir && \
	  if TMPDIR=$(CURDIR)/$(BUILD_DIR)/dr_no_tmpdir \
	      LD_PRELOAD=$(CURDIR)/$(BUILD_DIR)/fail_execve.so \
	      ./$(TARGET) -dr examples/hello.ess \
	      > $(BUILD_DIR)/dr_exec.err 2>&1; then \
	    echo "direct-run ignored a refused in-memory exec"; exit 1; \
	  fi; \
	  grep -q "cannot create temporary directory" $(BUILD_DIR)/dr_exec.err && \
	  echo "Direct-run test passed: refused in-memory exec falls back to disk"; \
	fi
	@if [ "$$(uname -s)" = "Linux" ]; then \
	  $(CC) -shared -fPIC -o $(BUILD_DIR)/libhelper_fn.so tests/helper_fn.c && \
	  out="$$(LD_LIBRARY_PATH=$(CURDIR)/$(BUILD_DIR) \
	    ./$(TARGET) -dr -L$(BUILD_DIR) -lhelper_fn examples/extern_fn_test.ess)" && \
	  test "$$out" = "extern ok" && \
	  echo "Direct-run test passed: extern fn through the assembler/linker fallback"; \
	fi
	@for flag in --emit-asm --emit-bytecode --vm; do \
	  if ./$(TARGET) -dr $$flag examples/hello.ess \
	      > $(BUILD_DIR)/dr_bad.err 2>&1; then \
	    echo "direct-run accepted $$flag"; exit 1; \
	  fi; \
	  test "$$(wc -l < $(BUILD_DIR)/dr_bad.err)" -eq 1 || exit 1; \
	  grep -q "cannot be combined" $(BUILD_DIR)/dr_bad.err || exit 1; \
	done; \
	rm -f $(BUILD_DIR)/dr_bad_out; \
	if ./$(TARGET) -dr -o $(BUILD_DIR)/dr_bad_out examples/hello.ess \
	    > $(BUILD_DIR)/dr_bad.err 2>&1; then \
	  echo "direct-run accepted -o"; exit 1; \
	fi; \
	test "$$(wc -l < $(BUILD_DIR)/dr_bad.err)" -eq 1 && \
	test ! -e $(BUILD_DIR)/dr_bad_out && \
	grep -q "cannot be combined" $(BUILD_DIR)/dr_bad.err && \
	echo "Direct-run check: incompatible flags rejected (one line)"
	@if ./$(TARGET) -dr --target=arm32 examples/hello.ess > $(BUILD_DIR)/dr_target.err 2>&1; then \
	  echo "direct-run accepted arm32"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/dr_target.err)" -eq 1 && \
	  grep -q "direct-run is not supported for target 'arm32'" $(BUILD_DIR)/dr_target.err && \
	  echo "Direct-run check: non-host target rejected (one line)"

# Core language + bootstrap checks.
test: $(TARGET) $(VM_TARGET) bootstrap test-apps test-comments test-use test-lib test-unit test-build-sys test-tools test-extern test-sdl test-no-nasm test-direct-run
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) examples/hello.ess -o $(BUILD_DIR)/hello && \
	  output="$$($(BUILD_DIR)/hello)" && \
	  test "$$output" = "Hello World!" && \
	  echo "Hello test passed: 'Hello World!', exit 0"
	@rm -rf $(BUILD_DIR)/nested && \
	  ./$(TARGET) examples/hello.ess -o $(BUILD_DIR)/nested/dir/test_out && \
	  test -d $(BUILD_DIR)/nested/dir && \
	  test -x $(BUILD_DIR)/nested/dir/test_out && \
	  test "$$($(BUILD_DIR)/nested/dir/test_out)" = "Hello World!" && \
	  ./$(TARGET) --emit-bytecode -o $(BUILD_DIR)/nested/vm/prog.essb \
	    examples/hello.ess && \
	  test -f $(BUILD_DIR)/nested/vm/prog.essb && \
	  rm -rf $(BUILD_DIR)/nested && \
	  echo "Output test passed: missing parent directories created for -o"
	@touch $(BUILD_DIR)/blocked && \
	  if ./$(TARGET) examples/hello.ess -o $(BUILD_DIR)/blocked/prog \
	    2> $(BUILD_DIR)/blocked.err; then \
	    echo "output path over a regular file was not rejected"; exit 1; \
	  fi && \
	  grep -q "a file with that name already exists" $(BUILD_DIR)/blocked.err && \
	  rm -f $(BUILD_DIR)/blocked $(BUILD_DIR)/blocked.err && \
	  echo "Output check: output path over a regular file rejected (one line)"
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
	@./$(TARGET) examples/fn_calls_test.ess -o $(BUILD_DIR)/fn_calls_test && \
	  expected="$$(printf '30 55 3628800 7 18446744073709551615 1 0')" && \
	  actual="$$($(BUILD_DIR)/fn_calls_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Function test passed: parameters, nested calls, recursion, unary operators"
	@./$(TARGET) examples/structs_arrays_test.ess -o $(BUILD_DIR)/structs_arrays_test && \
	  expected="$$(printf '30 42 49 99 7 16 8 32 173 \nE//')" && \
	  actual="$$($(BUILD_DIR)/structs_arrays_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Struct/array test passed: sizeof, fields, arena ptr<Struct>, scaled arrays"
	@./$(TARGET) examples/enum_const_switch_test.ess -o $(BUILD_DIR)/enum_const_switch_test && \
	  expected="$$(printf '20 20 90 99 3 1 ')" && \
	  actual="$$($(BUILD_DIR)/enum_const_switch_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Const/enum/switch test passed: array sizes, enum values, switch dispatch"
	@./$(TARGET) examples/aggregate_init_test.ess -o $(BUILD_DIR)/aggregate_init_test && \
	  expected="$$(printf '171 20 3 9 ')" && \
	  actual="$$($(BUILD_DIR)/aggregate_init_test)" && \
	  test "$$actual" = "$$expected" && \
	  echo "Aggregate init test passed: struct/array literals, nested and partial"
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

# Native artifact verification for every --target. --emit-asm keeps the text
# even for a target whose toolchain is not installed on the host.
test-targets: $(TARGET)
	@mkdir -p $(BUILD_DIR)/targets
	@for t in x86_64-linux x86_64-freestanding x86_32 x86_16 arm32 riscv64; do \
	  ./$(TARGET) --target=$$t --emit-asm examples/hello.ess \
	    -o $(BUILD_DIR)/targets/hello_$$t || exit 1; \
	  test -s $(BUILD_DIR)/targets/hello_$$t.asm || exit 1; \
	  test -s $(BUILD_DIR)/targets/hello_$$t || exit 1; \
	  echo "Target $$t: assembly and artifact generated"; \
	done
	@./$(BUILD_DIR)/targets/hello_x86_32 | grep -q 'Hello World!' && \
	  echo "x86_32 test passed: 32-bit ELF executed via int 0x80"

test-x86-16: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) --target=x86_16 --boot examples/boot_ibm_pc.ess \
	  -o $(BUILD_DIR)/boot_ibm_pc.bin
	@test "$$(stat -c %s $(BUILD_DIR)/boot_ibm_pc.bin)" -eq 512 && \
	  test "$$(od -An -tx1 -j 510 -N 2 $(BUILD_DIR)/boot_ibm_pc.bin | tr -d ' \n')" = "55aa" && \
	  echo "x86_16 test passed: 512-byte boot sector with 55 AA signature"
	@./$(TARGET) --target=x86_16 examples/hello.ess \
	  -o $(BUILD_DIR)/hello_x86_16.com && \
	  file $(BUILD_DIR)/hello_x86_16.com | grep -q 'DOS executable' && \
	  echo "x86_16 test passed: .COM flat binary"

test-arm32: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) --target=arm32 examples/bare_arm32.ess \
	  -o $(BUILD_DIR)/bare_arm32
	@arm-none-eabi-readelf -h $(BUILD_DIR)/bare_arm32 | grep -q 'Machine:.*ARM' && \
	  echo "arm32 test passed: ARM ELF assembled and linked"
	@if command -v qemu-system-arm >/dev/null 2>&1; then \
	  timeout 10 qemu-system-arm -M versatilepb -cpu arm1176 -m 128M \
	    -kernel $(BUILD_DIR)/bare_arm32 -nographic -monitor none \
	    -serial stdio -no-reboot > $(BUILD_DIR)/bare_arm32.out 2>&1 || true; \
	  grep -q 'ARM32 bare metal' $(BUILD_DIR)/bare_arm32.out && \
	    echo "arm32 test passed: UART output under QEMU"; \
	else \
	  echo "arm32: QEMU not installed, link check only"; \
	fi

test-riscv64: $(TARGET)
	@mkdir -p $(BUILD_DIR)
	@./$(TARGET) --target=riscv64 examples/bare_riscv64.ess \
	  -o $(BUILD_DIR)/bare_riscv64
	@riscv64-elf-readelf -h $(BUILD_DIR)/bare_riscv64 | grep -q 'Machine:.*RISC-V' && \
	  echo "riscv64 test passed: RV64 ELF assembled and linked"
	@if command -v qemu-system-riscv64 >/dev/null 2>&1; then \
	  timeout 10 qemu-system-riscv64 -M virt -m 128M -bios none \
	    -kernel $(BUILD_DIR)/bare_riscv64 -nographic -monitor none \
	    -serial stdio -no-reboot > $(BUILD_DIR)/bare_riscv64.out 2>&1 || true; \
	  grep -q 'RISC-V bare metal' $(BUILD_DIR)/bare_riscv64.out && \
	    echo "riscv64 test passed: UART output under QEMU"; \
	else \
	  echo "riscv64: QEMU not installed, link check only"; \
	fi

test-mips-ppc-asm: $(TARGET)
	@mkdir -p $(BUILD_DIR)/targets
	@for t in mips32 mips64 ppc32 ppc64; do \
	  out=$(BUILD_DIR)/targets/hello_$$t; \
	  rm -f $$out.asm; \
	  if ./$(TARGET) --target=$$t --emit-asm examples/hello.ess \
	    -o $$out; then :; fi; \
	  test -s $$out.asm || exit 1; \
	  echo "Target $$t: GNU assembly generated"; \
	done
	@out=$(BUILD_DIR)/targets/bare_mips32; rm -f $$out.asm; \
	  if ./$(TARGET) --target=mips32 --emit-asm examples/bare_mips32.ess \
	    -o $$out; then :; fi; \
	  test -s $$out.asm && \
	  grep -q 'move $$s2' $$out.asm && \
	  grep -q 'nop' $$out.asm && \
	  grep -q 'Lswap' $$out.asm && \
	  echo "mips32 check passed: assembly + reg + little-endian swap"
	@out=$(BUILD_DIR)/targets/bare_ppc32; rm -f $$out.asm; \
	  if ./$(TARGET) --target=ppc32 --emit-asm examples/bare_ppc32.ess \
	    -o $$out; then :; fi; \
	  test -s $$out.asm && \
	  grep -q 'mr r10' $$out.asm && \
	  grep -q 'nop' $$out.asm && \
	  grep -q 'Lswap' $$out.asm && \
	  echo "ppc32 check passed: assembly + reg + little-endian swap"
	@if ./$(TARGET) --target=mips32 tests/fail_wrong_register.ess \
	  -o $(BUILD_DIR)/bad_mips_register > $(BUILD_DIR)/bad_mips_register.err 2>&1; then \
	  echo "x86 register was accepted on mips32"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/bad_mips_register.err)" -eq 1 && \
	  grep -q "register 'rax' is not available on target 'mips32'" \
	    $(BUILD_DIR)/bad_mips_register.err
	@if ./$(TARGET) --target=ppc32 tests/fail_wrong_register.ess \
	  -o $(BUILD_DIR)/bad_ppc_register > $(BUILD_DIR)/bad_ppc_register.err 2>&1; then \
	  echo "x86 register was accepted on ppc32"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/bad_ppc_register.err)" -eq 1 && \
	  grep -q "register 'rax' is not available on target 'ppc32'" \
	    $(BUILD_DIR)/bad_ppc_register.err


# Windows PE targets. Assembly is always checked; object/PE linking runs
# through the target's `ld` when a Windows (MSYS2/MinGW) or matching
# cross binutils toolchain is available.
test-win32: $(TARGET)
	@mkdir -p $(BUILD_DIR)/targets
	@./$(TARGET) --target=win32 --emit-asm examples/hello.ess \
	  -o $(BUILD_DIR)/targets/hello_win32
	@test -s $(BUILD_DIR)/targets/hello_win32.exe
	@file $(BUILD_DIR)/targets/hello_win32.exe | grep -q 'PE32 executable'
	@test -s $(BUILD_DIR)/targets/hello_win32.exe.asm
	@grep -q '_GetStdHandle@4' $(BUILD_DIR)/targets/hello_win32.exe.asm
	@grep -q '_WriteFile@20' $(BUILD_DIR)/targets/hello_win32.exe.asm
	@grep -q '_ExitProcess@4' $(BUILD_DIR)/targets/hello_win32.exe.asm
	@./$(TARGET) --target=win32 --emit-asm examples/arena_test.ess \
	  -o $(BUILD_DIR)/targets/arena_win32
	@test -s $(BUILD_DIR)/targets/arena_win32.exe.asm
	@grep -q '_VirtualAlloc@16' $(BUILD_DIR)/targets/arena_win32.exe.asm
	@grep -q '_VirtualFree@12' $(BUILD_DIR)/targets/arena_win32.exe.asm
	@if command -v wine >/dev/null 2>&1; then \
	  out=$$(timeout 25 wine $(BUILD_DIR)/targets/hello_win32.exe 2>/dev/null); \
	  test "$$out" = "Hello World!" && \
	    echo "win32 test passed: builtin PE linker + Wine execution"; \
	else \
	  echo "win32 test passed: builtin PE linker (Wine not installed)"; \
	fi

test-win64: $(TARGET)
	@mkdir -p $(BUILD_DIR)/targets
	@./$(TARGET) --target=win64 --emit-asm examples/hello.ess \
	  -o $(BUILD_DIR)/targets/hello_win64
	@test -s $(BUILD_DIR)/targets/hello_win64.exe
	@file $(BUILD_DIR)/targets/hello_win64.exe | grep -q 'PE32+ executable'
	@test -s $(BUILD_DIR)/targets/hello_win64.exe.asm
	@grep -q 'GetStdHandle' $(BUILD_DIR)/targets/hello_win64.exe.asm
	@grep -q 'WriteFile' $(BUILD_DIR)/targets/hello_win64.exe.asm
	@grep -q 'ExitProcess' $(BUILD_DIR)/targets/hello_win64.exe.asm
	@grep -q 'sub rsp, 32' $(BUILD_DIR)/targets/hello_win64.exe.asm
	@./$(TARGET) --target=win64 --emit-asm examples/arena_test.ess \
	  -o $(BUILD_DIR)/targets/arena_win64
	@test -s $(BUILD_DIR)/targets/arena_win64.exe.asm
	@grep -q 'VirtualAlloc' $(BUILD_DIR)/targets/arena_win64.exe.asm
	@grep -q 'VirtualFree' $(BUILD_DIR)/targets/arena_win64.exe.asm
	@if command -v wine >/dev/null 2>&1; then \
	  out=$$(timeout 25 wine $(BUILD_DIR)/targets/hello_win64.exe 2>/dev/null); \
	  test "$$out" = "Hello World!" && \
	    echo "win64 test passed: builtin PE linker + Wine execution"; \
	else \
	  echo "win64 test passed: builtin PE linker (Wine not installed)"; \
	fi

test-mips-ppc: test-mips-ppc-asm

# Structs and arrays exercise 64-bit fields, so this cross check runs on the
# targets whose value model supports 64-bit memory access. 32/16-bit targets
# keep their documented 64-bit restrictions.
test-structs-cross: $(TARGET)
	@mkdir -p $(BUILD_DIR)/targets
	@for f in structs_arrays_test aggregate_init_test crypto_hash_test; do \
	  for t in x86_64-linux x86_64-freestanding riscv64 mips64 ppc64 win64; do \
	    out=$(BUILD_DIR)/targets/$${f}_$$t; \
	    rm -f $$out.asm $$out.exe.asm; \
	    if ./$(TARGET) --target=$$t --emit-asm examples/$$f.ess \
	      -o $$out; then :; fi; \
	    if [ -s $$out.asm ] || [ -s $$out.exe.asm ]; then \
	      echo "Target $$t ($$f): aggregate assembly generated"; \
	    else \
	      echo "Target $$t ($$f): aggregate assembly missing"; exit 1; \
	    fi; \
	  done; \
	done

# const/enum/switch exercise 64-bit values too.
test-switch-cross: $(TARGET)
	@mkdir -p $(BUILD_DIR)/targets
	@for t in x86_64-linux x86_64-freestanding riscv64 mips64 ppc64 win64; do \
	  out=$(BUILD_DIR)/targets/switch_$$t; \
	  rm -f $$out.asm $$out.exe.asm; \
	  if ./$(TARGET) --target=$$t --emit-asm examples/enum_const_switch_test.ess \
	    -o $$out; then :; fi; \
	  if [ -s $$out.asm ] || [ -s $$out.exe.asm ]; then \
	    echo "Target $$t: const/enum/switch assembly generated"; \
	  else \
	    echo "Target $$t: const/enum/switch assembly missing"; exit 1; \
	  fi; \
	done

test-cross: test-targets test-win32 test-win64 test-x86-16 test-arm32 test-riscv64 test-mips-ppc-asm test-structs-cross test-switch-cross
	@if ./$(TARGET) --target=arm32 tests/fail_wrong_register.ess \
	  -o $(BUILD_DIR)/bad_register > $(BUILD_DIR)/bad_register.err 2>&1; then \
	  echo "x86 register was accepted on arm32"; exit 1; \
	fi && test "$$(wc -l < $(BUILD_DIR)/bad_register.err)" -eq 1 && \
	  grep -q "register 'rax' is not available on target 'arm32'" \
	    $(BUILD_DIR)/bad_register.err && \
	  echo "Target check passed: foreign register rejected with one line"

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(VM_TARGET)
