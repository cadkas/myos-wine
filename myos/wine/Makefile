# Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
# ============================================================================
# Wine Integration Build System for MyOS
# ============================================================================
#
# Builds ntdll.dll, win32u_myos.dll, and selected Wine PE DLLs from source.
# All other Wine DLLs (kernel32, kernelbase, msvcrt, etc.) are pre-built
# binaries in diskfiles/WINE/ — we do NOT build them.
#
# ntdll.dll is built from:
#   - Wine PE source files (Rtl*, CRT, Heap, Strings, etc.)
#   - ntdll_myos backend (Nt* implementations → MyOS syscalls)
#   - Stubs for unimplemented functions
#
# win32u_myos.dll is built from:
#   - Wine win32u GDI source files (gdiobj, dc, bitmap, etc.)
#   - MyOS server shim (replaces wineserver)
#   - MyOS display driver (framebuffer + input)
#
# Usage:
#   make all          — build ntdll.dll + win32u_myos.dll + opengl32.dll + test programs
#   make ntdll        — build ntdll.dll only
#   make win32u       — build win32u_myos.dll only
#   make tests        — build test programs only
#   make clean        — remove build artifacts (preserves pre-built Wine DLLs)
# ============================================================================

# Cross-compiler (same MinGW as MyOS userland)
# ARCH=x86_64 (default) or ARCH=arm64 (llvm-mingw; outputs under build-arm64/ and
# ../diskfiles/ARM64/WINDOWS/SYSTEM32 = C:\ARM64\WINDOWS\SYSTEM32 on MyOS)
ARCH ?= x86_64
# ARCH=arm64ec: the system DLLs of x86-64 processes on the ARM kernel (ARM64EC code, x64 ABI;
# x64 program code runs in FEX's xtajit64.dll).  Outputs under build-arm64ec/ and
# ../diskfiles/ARM64/X64/WINDOWS/SYSTEM32.
ifeq ($(ARCH),arm64ec)
LLVM_MINGW ?= $(lastword $(sort $(wildcard $(HOME)/llvm-mingw-*/bin)))
CC = $(LLVM_MINGW)/arm64ec-w64-mingw32-clang
DLLTOOL = $(LLVM_MINGW)/arm64ec-w64-mingw32-dlltool
STRIP = $(LLVM_MINGW)/arm64ec-w64-mingw32-strip
NM = $(LLVM_MINGW)/llvm-nm
LIBGCC =
WINE_ARCH_SIGNAL = signal_arm64ec
WINE_ARCH_EXTRA_SRC = wine_src/dlls/ntdll/unwind.c
MYOS_SIGNAL_SRC = ntdll_myos/ntdll_myos_signal_arm64ec.c
ZW_ALIASES_SRC = ntdll_myos/ntdll_myos_zw_aliases_arm64ec.S
ARCH_CFLAGS = -DMYOS_ARM64EC -DLTC_NO_ASM -DLTC_NO_BSWAP -fno-math-errno -funwind-tables -fasynchronous-unwind-tables -Wno-incompatible-function-pointer-types -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-unused-but-set-variable -Wimplicit-function-declaration
else ifeq ($(ARCH),arm64)
LLVM_MINGW ?= $(lastword $(sort $(wildcard $(HOME)/llvm-mingw-*/bin)))
CC = $(LLVM_MINGW)/aarch64-w64-mingw32-gcc
DLLTOOL = $(LLVM_MINGW)/aarch64-w64-mingw32-dlltool
STRIP = $(LLVM_MINGW)/aarch64-w64-mingw32-strip
NM = $(LLVM_MINGW)/llvm-nm
LIBGCC =
WINE_ARCH_SIGNAL = signal_arm64
WINE_ARCH_EXTRA_SRC = wine_src/dlls/ntdll/unwind.c wine_src/dlls/ntdll/myos_wow64.c
MYOS_SIGNAL_SRC = ntdll_myos/ntdll_myos_signal_arm64.c
ZW_ALIASES_SRC = ntdll_myos/ntdll_myos_zw_aliases_arm64.S
ARCH_CFLAGS = -DMYOS_HAS_WOW64 -fno-math-errno -funwind-tables -fasynchronous-unwind-tables -Wno-incompatible-function-pointer-types -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-unused-but-set-variable -Wno-implicit-function-declaration
else
CC = x86_64-w64-mingw32-gcc
DLLTOOL = x86_64-w64-mingw32-dlltool
STRIP = x86_64-w64-mingw32-strip
NM = x86_64-w64-mingw32-nm
LIBGCC = -lgcc
WINE_ARCH_SIGNAL = signal_x86_64
WINE_ARCH_EXTRA_SRC = wine_src/dlls/ntdll/myos_wow64.c
MYOS_SIGNAL_SRC = ntdll_myos/ntdll_myos_signal.c
ZW_ALIASES_SRC = ntdll_myos/ntdll_myos_zw_aliases.S
ARCH_CFLAGS = -DMYOS_HAS_WOW64
endif
# Functions with more than 4 KB of locals touch their stack page by page (libgcc's ___chkstk_ms), as every Windows program and
# DLL does: a stack a program has made itself (Cygwin / MSYS2) grows by its guard page, and a frame that jumps over it faults.
# Without it on ARM (no such programs there, and the runtime that is linked has no helper).
ifeq ($(ARCH),x86_64)
STACK_PROBE =
else
STACK_PROBE = -mno-stack-arg-probe
endif

# Paths
ifeq ($(ARCH),arm64ec)
WINE_BUILD = build-arm64ec
DISKFILES = ../diskfiles/ARM64/X64/WINDOWS/SYSTEM32
USERLAND = ../userland
LIBDIR = ../build/arm64ec/user
else ifeq ($(ARCH),arm64)
WINE_BUILD = build-arm64
DISKFILES = ../diskfiles/ARM64/WINDOWS/SYSTEM32
USERLAND = ../userland
LIBDIR = ../build/arm64/user
else
WINE_BUILD = build
DISKFILES = ../diskfiles/WINDOWS/SYSTEM32
USERLAND = ../userland
LIBDIR = ../userland
endif
WIN32SRV_PROTO = $(USERLAND)/win32srv_proto.h
GFXSRV_PROTO = $(USERLAND)/gfxsrv_proto.h

# Common LDFLAGS
# --allow-multiple-definition: Wine PE files provide better Rtl* implementations
# that overlap with simplified ones in ntdll_myos backend files.
# Wine PE objects are linked first, so their definitions take priority.
LDFLAGS = -shared -nostdlib -Wl,--no-seh -Wl,--enable-auto-import -Wl,--allow-multiple-definition

# Import library for myos.dll (from main userland build)
LIBMYOS = $(LIBDIR)/libmyos.a
BACKEND_STAMP = $(WINE_BUILD)/.server-backend

# The ARM builds make their own import library from userland/myos.def (x86-64: the main Makefile does, where there is one);
# without this rule a new syscall in myos.def left them with a stale library (undefined myos_gpu_ctl).
ifneq ($(ARCH) $(wildcard ../Makefile),x86_64 ../Makefile)
$(LIBMYOS): ../userland/myos.def
	mkdir -p $(dir $@)
	$(DLLTOOL) -d $< -l $@
endif

# Central debug switch for the MyOS Wine port.
# Keep debug code compiled in, but route only filtered/slow-path diagnostics to
# serial by default. Completely dropping Wine debug writes still changes
# Salamander startup timing enough to trigger early failure.
MYOS_WINE_DEBUG ?= 1
MYOS_WINE_DBGPRINT_DEBUG ?= 0
MYOS_WINE_DEBUG_OUTPUT ?= 1
MYOS_WINE_EXCEPTION_DEBUG ?= 0
MYOS_WINE_NTCONTINUE_DEBUG ?= 0
MYOS_WINE_HOTPATH_DEBUG ?= 0
MYOS_WINE_CALLBACK_DEBUG ?= 0
MYOS_WINE_TRACE_OUTPUT ?= 0
MYOS_WINE_TRACE_ALL_OUTPUT ?= 0
MYOS_WINE_TRACE_NOISY_FILTER ?= 1
MYOS_WINE_TRACE_LINE_LIMIT ?= 512
MYOS_WINE_SLOW_WAIT_DEBUG ?= 0
MYOS_WINE_SLOW_WAIT_US ?= 1000000
MYOS_WINE_SLOW_TIMEOUT_US ?= 3000000
MYOS_WINE_WAIT_BEGIN_DEBUG ?= 0
MYOS_WINE_WAIT_PROBE_DEBUG ?= 0
MYOS_WINE_STARTUP_LOG ?= 0
MYOS_WINE_STARTUP_LOG_ALL ?= 0
MYOS_WINE_STARTUP_LOG_SLOW_MS ?= 1000
MYOS_WINE_GAP_LOG_MS ?= 1000
MYOS_WINE_YIELD_BACKOFF ?= 0
MYOS_WINE_DEBUG_PULSE ?= 0
MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL ?= 8
MYOS_WAITADDR_TRACE ?= 0
MYOS_WIN32SRV_TIMERS ?= 1
MYOS_WINE_SERVER_PROFILE ?= 0
MYOS_WINE_INPUT_HANG_DEBUG ?= 0
MYOS_WINE_DEBUG_CFLAGS = \
    -DMYOS_WINE_DEBUG=$(MYOS_WINE_DEBUG) \
    -DMYOS_WINE_DBGPRINT_DEBUG=$(MYOS_WINE_DBGPRINT_DEBUG) \
    -DMYOS_WINE_DEBUG_OUTPUT=$(MYOS_WINE_DEBUG_OUTPUT) \
    -DMYOS_WINE_EXCEPTION_DEBUG=$(MYOS_WINE_EXCEPTION_DEBUG) \
    -DMYOS_WINE_NTCONTINUE_DEBUG=$(MYOS_WINE_NTCONTINUE_DEBUG) \
    -DMYOS_WINE_HOTPATH_DEBUG=$(MYOS_WINE_HOTPATH_DEBUG) \
    -DMYOS_WINE_CALLBACK_DEBUG=$(MYOS_WINE_CALLBACK_DEBUG) \
    -DMYOS_WINE_TRACE_OUTPUT=$(MYOS_WINE_TRACE_OUTPUT) \
    -DMYOS_WINE_TRACE_ALL_OUTPUT=$(MYOS_WINE_TRACE_ALL_OUTPUT) \
    -DMYOS_WINE_TRACE_NOISY_FILTER=$(MYOS_WINE_TRACE_NOISY_FILTER) \
    -DMYOS_WINE_TRACE_LINE_LIMIT=$(MYOS_WINE_TRACE_LINE_LIMIT) \
    -DMYOS_WINE_SLOW_WAIT_DEBUG=$(MYOS_WINE_SLOW_WAIT_DEBUG) \
    -DMYOS_WINE_SLOW_WAIT_US=$(MYOS_WINE_SLOW_WAIT_US) \
    -DMYOS_WINE_SLOW_TIMEOUT_US=$(MYOS_WINE_SLOW_TIMEOUT_US) \
    -DMYOS_WINE_WAIT_BEGIN_DEBUG=$(MYOS_WINE_WAIT_BEGIN_DEBUG) \
    -DMYOS_WINE_WAIT_PROBE_DEBUG=$(MYOS_WINE_WAIT_PROBE_DEBUG) \
    -DMYOS_WINE_STARTUP_LOG=$(MYOS_WINE_STARTUP_LOG) \
    -DMYOS_WINE_STARTUP_LOG_ALL=$(MYOS_WINE_STARTUP_LOG_ALL) \
    -DMYOS_WINE_STARTUP_LOG_SLOW_MS=$(MYOS_WINE_STARTUP_LOG_SLOW_MS) \
    -DMYOS_WINE_GAP_LOG_MS=$(MYOS_WINE_GAP_LOG_MS) \
    -DMYOS_WINE_YIELD_BACKOFF=$(MYOS_WINE_YIELD_BACKOFF) \
    -DMYOS_WINE_DEBUG_PULSE=$(MYOS_WINE_DEBUG_PULSE) \
    -DMYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL=$(MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL) \
    -DMYOS_WAITADDR_TRACE=$(MYOS_WAITADDR_TRACE) \
    -DMYOS_WIN32SRV_TIMERS=$(MYOS_WIN32SRV_TIMERS) \
    -DMYOS_WINE_SERVER_PROFILE=$(MYOS_WINE_SERVER_PROFILE) \
    -DMYOS_WINE_INPUT_HANG_DEBUG=$(MYOS_WINE_INPUT_HANG_DEBUG)

WINE_SERVER_BACKEND ?= shim
ifeq ($(WINE_SERVER_BACKEND),shim)
MYOS_WINE_SERVER_BACKEND_CFLAGS = \
    -DMYOS_WINE_SERVER_BACKEND_SHIM=1 \
    -DMYOS_WINE_SERVER_BACKEND_WINESERVER=0
else ifeq ($(WINE_SERVER_BACKEND),wineserver)
MYOS_WINE_SERVER_BACKEND_CFLAGS = \
    -DMYOS_WINE_SERVER_BACKEND_SHIM=0 \
    -DMYOS_WINE_SERVER_BACKEND_WINESERVER=1
else
$(error Unsupported WINE_SERVER_BACKEND '$(WINE_SERVER_BACKEND)' (expected shim or wineserver))
endif

WIN32U_SERVER_BACKEND_SRC = win32u_myos/server_shim.c win32u_myos/server_transport_stub.c
WIN32U_SERVER_BACKEND_OBJ = $(WINE_BUILD)/w32u_server_shim.o $(WINE_BUILD)/w32u_server_transport_stub.o

# ============================================================================
# CFLAGS — Two sets: Wine PE files vs. ntdll_myos backend
# ============================================================================

# Wine PE source files use -nostdinc with our custom CRT headers
# to avoid symbol conflicts with MinGW's inline definitions
WINE_CFLAGS = -ffreestanding -nostdlib -fno-builtin $(STACK_PROBE) $(ARCH_CFLAGS) -O2 \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    $(MYOS_WINE_SERVER_BACKEND_CFLAGS) \
    -nostdinc \
    -Wno-attributes -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-missing-braces -Wno-implicit-function-declaration \
    -DMYOS_WINE \
    -Iinclude_overrides/crt \
    -Iinclude_overrides \
    -Iwine_src/include \
    -Iwine_src/dlls/ntdll \
    -Iwine_src/libs/tomcrypt/src/headers \
    -I$(USERLAND) \
    -D__WINESRC__ -D_NTSYSTEM_ -DDECLSPEC_IMPORT= -D__WINE_PE_BUILD

# ntdll_myos backend files use original CFLAGS (myos.h + ntdll_myos_helpers.h)
MYOS_CFLAGS = -ffreestanding -nostdlib -fno-builtin $(STACK_PROBE) $(ARCH_CFLAGS) \
    -O2 -Wall -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-missing-braces \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    $(MYOS_WINE_SERVER_BACKEND_CFLAGS) \
    -Intdll_myos \
    -Iinclude_overrides \
    -I$(USERLAND) \
    -I../bearssl/inc
ifeq ($(ARCH),arm64ec)
# an undeclared (so non-variadic) call of a variadic function corrupts memory on ARM64EC
WINE_CFLAGS += -Werror=implicit-function-declaration -include include_overrides/arm64ec_wine_decls.h
# The system calls Wine's signal_arm64ec.c wraps with a notification of the x86-64 emulator:
# the backend builds them as syscall_Nt*, the wrappers carry the public names.
ARM64EC_WRAPPED = NtAllocateVirtualMemory NtAllocateVirtualMemoryEx NtContinue NtContinueEx NtFlushInstructionCache NtFreeVirtualMemory NtGetContextThread NtMapViewOfSection NtMapViewOfSectionEx NtProtectVirtualMemory NtQuerySystemInformation NtRaiseException NtReadFile NtSetContextThread NtTerminateProcess NtTerminateThread NtUnmapViewOfSection NtUnmapViewOfSectionEx
EC_PREFIX = -include ntdll_myos/arm64ec_prefix.h
# what every ARM64EC module links besides its own objects (hybrid metadata + load configuration)
EC_MODULE_OBJ = $(WINECRT0_EC_OBJ) $(WINE_BUILD)/arm64ec_loadcfg.o
MYOS_CFLAGS += -include ntdll_myos/arm64ec_prefix.h $(foreach n,$(ARM64EC_WRAPPED),-D$(n)=syscall_$(n))
endif

# ============================================================================
# Top-level targets
# ============================================================================

.PHONY: all clean ntdll win32u opengl32 audio dirs tests FORCE printer

all: dirs ntdll win32u opengl32 audio tests
	@echo "=== Wine ntdll.dll + win32u_myos.dll + opengl32.dll + tests built ==="

dirs:
	@mkdir -p $(WINE_BUILD) $(DISKFILES) $(DISKFILES)/TESTS

FORCE:

$(BACKEND_STAMP): FORCE | dirs
	@old=""; \
	if [ -f "$@" ]; then old=$$(cat "$@"); fi; \
	if [ "$$old" != "$(WINE_SERVER_BACKEND)" ]; then \
		echo "Switching Wine server backend: $${old:-none} -> $(WINE_SERVER_BACKEND)"; \
		printf '%s\n' "$(WINE_SERVER_BACKEND)" > "$@"; \
	fi

clean:
	rm -rf $(WINE_BUILD)
	rm -f $(DISKFILES)/NTDLL.DLL
	rm -f $(DISKFILES)/WIN32U_MYOS.DLL
	rm -f $(DISKFILES)/OPENGL32.DLL
	rm -f $(DISKFILES)/MYOS.DLL

# ============================================================================
# ntdll.dll — Wine PE sources + MyOS Nt* backend
# ============================================================================

# --- Wine PE source files (compiled with WINE_CFLAGS) ---
# Stufe A: Pure computation, no Nt* calls
# Stufe B: Calls Nt* functions (implemented by ntdll_myos backend)
NTDLL_WINE_PE_SRC = \
    wine_src/dlls/ntdll/large_int.c \
    wine_src/dlls/ntdll/error.c \
    wine_src/dlls/ntdll/rtlbitmap.c \
    wine_src/dlls/ntdll/time.c \
    wine_src/dlls/ntdll/version.c \
    wine_src/dlls/ntdll/crypt.c \
    wine_src/dlls/ntdll/handletable.c \
    wine_src/dlls/ntdll/debugbuffer.c \
    wine_src/dlls/ntdll/string.c \
    wine_src/dlls/ntdll/wcstring.c \
    wine_src/dlls/ntdll/printf.c \
    wine_src/dlls/ntdll/rtl.c \
    wine_src/dlls/ntdll/rtlstr.c \
    wine_src/dlls/ntdll/sec.c \
    wine_src/dlls/ntdll/atom.c \
    wine_src/dlls/ntdll/sync.c \
    wine_src/dlls/ntdll/misc.c \
    wine_src/dlls/ntdll/myos_extra.c \
    wine_src/dlls/ntdll/path.c \
    wine_src/dlls/ntdll/env.c \
    wine_src/dlls/ntdll/reg.c \
    wine_src/dlls/ntdll/actctx.c \
    wine_src/dlls/ntdll/thread.c \
    wine_src/dlls/ntdll/process.c \
    wine_src/dlls/ntdll/threadpool.c \
    wine_src/dlls/ntdll/resource.c \
    wine_src/dlls/ntdll/heap.c \
    wine_src/dlls/ntdll/locale.c \
    wine_src/dlls/ntdll/exception.c \
    wine_src/dlls/ntdll/$(WINE_ARCH_SIGNAL).c $(WINE_ARCH_EXTRA_SRC)

NTDLL_WINE_PE_OBJ = $(patsubst wine_src/dlls/ntdll/%.c,$(WINE_BUILD)/ntdll_wine_%.o,$(NTDLL_WINE_PE_SRC))
ifeq ($(ARCH),arm64ec)
# ARM64EC run-time support of a module (load config with the hybrid metadata, call checkers)
WINECRT0_EC_OBJ = $(WINE_BUILD)/winecrt0_arm64ec.o
EC_LOADCFG_OBJ = $(WINE_BUILD)/arm64ec_loadcfg.o $(WINE_BUILD)/arm64ec_setjmp.o
NTDLL_WINE_PE_OBJ += $(WINECRT0_EC_OBJ) $(EC_LOADCFG_OBJ)
$(WINECRT0_EC_OBJ): wine_src/libs/winecrt0/arm64ec.c | dirs
	$(CC) $(WINE_CFLAGS) -c -o $@ $<
endif
NTDLL_WINE_LOADER_SRC = wine_src/dlls/ntdll/loader.c
NTDLL_WINE_LOADER_OBJ = $(WINE_BUILD)/ntdll_wine_loader.o

# --- ntdll_myos backend (compiled with MYOS_CFLAGS) ---
NTDLL_MYOS_SRC = \
    ntdll_myos/ntdll_myos_file.c \
    ntdll_myos/ntdll_myos_process.c \
    ntdll_myos/ntdll_myos_job.c \
    ntdll_myos/ntdll_myos_debug.c \
    ntdll_myos/ntdll_myos_transaction.c \
    ntdll_myos/ntdll_myos_thread.c \
    ntdll_myos/ntdll_myos_sync.c \
    ntdll_myos/ntdll_myos_port.c \
    ntdll_myos/ntdll_myos_alpc.c \
    ntdll_myos/ntdll_myos_virtual.c \
    ntdll_myos/ntdll_myos_registry.c \
    ntdll_myos/ntdll_myos_security.c \
    ntdll_myos/ntdll_myos_misc.c \
    ntdll_myos/ntdll_myos_env.c \
    $(MYOS_SIGNAL_SRC) \
    ntdll_myos/ntdll_myos_unixlib.c \
    ntdll_myos/ntdll_myos_stubs.c \
    ntdll_myos/ntdll_myos_syscalls.c \
    ntdll_myos/ntdll_myos_wine_shim.c \
    ntdll_myos/ntdll_myos_arm64ec.c \
    ntdll_myos/ntdll_myos_console.c \
    ntdll_myos/ntdll_myos_clib.c \
    ntdll_myos/ntdll_myos_missing.c \
    ntdll_myos/ntdll_myos_gfxsrv.c \
    ntdll_myos/ntdll_myos_win32srv.c \
    ntdll_myos/ntdll_myos_wineserver.c \
    ntdll_myos/ntdll_myos_afd.c \
    ntdll_myos/ntdll_myos_nsi.c \
    ntdll_myos/ntdll_myos_device.c \
    ntdll_myos/ntdll_myos_schannel.c \
    ntdll_myos/ntdll_myos_crypt32.c \
    ntdll_myos/ntdll_myos_winspool.c \
    ntdll_myos/ntdll_myos_qcap.c \
    ntdll_myos/ntdll_myos_media.c \
    ntdll_myos/ntdll_myos_bcrypt.c \
    ntdll_myos/ntdll_myos_dwrite.c \
    ntdll_myos/ntdll_myos_wow64_unix.c

NTDLL_MYOS_OBJ = $(patsubst ntdll_myos/%.c,$(WINE_BUILD)/%.o,$(NTDLL_MYOS_SRC))

# --- BearSSL (TLS engine for the schannel backend, ntdll_myos_schannel.c) ---
BEARSSL_NTDLL_SRC = $(wildcard ../bearssl/src/aead/*.c) $(wildcard ../bearssl/src/codec/*.c) \
    $(wildcard ../bearssl/src/ec/*.c) $(wildcard ../bearssl/src/hash/*.c) \
    $(wildcard ../bearssl/src/int/*.c) $(wildcard ../bearssl/src/kdf/*.c) \
    $(wildcard ../bearssl/src/mac/*.c) $(wildcard ../bearssl/src/rand/*.c) \
    $(wildcard ../bearssl/src/rsa/*.c) $(wildcard ../bearssl/src/ssl/*.c) \
    $(wildcard ../bearssl/src/symcipher/*.c) $(wildcard ../bearssl/src/x509/*.c) \
    ../bearssl/src/settings.c
BEARSSL_NTDLL_OBJ = $(patsubst ../bearssl/src/%.c,$(WINE_BUILD)/bearssl/%.o,$(BEARSSL_NTDLL_SRC))
BEARSSL_NTDLL_CFLAGS = $(MYOS_CFLAGS) -w -I../bearssl/inc -I../bearssl/src \
    -isystem $(USERLAND)/tls/sysinclude -include ntdll_myos/bearssl_ntdll_config.h

$(WINE_BUILD)/bearssl/%.o: ../bearssl/src/%.c ntdll_myos/bearssl_ntdll_config.h | dirs
	@mkdir -p $(dir $@)
	$(CC) $(BEARSSL_NTDLL_CFLAGS) -c -o $@ $<

# --- Zw* aliases (assembly JMP thunks) ---
NTDLL_ZW_SRC = $(ZW_ALIASES_SRC)
NTDLL_ZW_OBJ = $(WINE_BUILD)/ntdll_myos_zw_aliases.o

# Export definition (auto-generated from compiled .o files)
# ARM64EC objects define a function as '#name' (the x86-64 callable 'name' is a weak alias).
ifeq ($(ARCH),arm64ec)
NM_EXPORT_FILTER = sed -n -e 's/.* T \#//p' -e 's/.* [DB] //p'
# names that are other functions on ARM64EC: the C run-time jump functions an x86-64 program
# imports from ntdll, and Zw* = Nt* (the other architectures have assembly jumps for those)
NTDLL_DEF_EXTRA = echo "    _setjmp=myos_ec_setjmp1"; echo "    _setjmpex=NTDLL__setjmpex"; echo "    longjmp=NTDLL_longjmp"; echo "    __chkstk=myos_ec_x64_ret DATA"; \
	sed -n 's/^Zw\(.*\):$$/    Zw\1=Nt\1/p' ntdll_myos/ntdll_myos_zw_aliases_arm64.S;
else
NTDLL_DEF_EXTRA = true;
NM_EXPORT_FILTER = grep ' [TDB] ' | sed 's/.* [TDB] //'
endif
NTDLL_DEF = $(WINE_BUILD)/ntdll_auto.def
NTDLL_SYMBOLS = $(NTDLL_DEF)
ifeq ($(ARCH),x86_64)
NTDLL_SYMBOLS = $(WINE_BUILD)/ntdll_symbols.def
NTDLL_SERVICE_ASM = $(WINE_BUILD)/ntdll_services.S
NTDLL_SERVICE_OBJ = $(WINE_BUILD)/ntdll_services.o
NTDLL_SERVICE_TABLE = ntdll_myos/nt_services_x64.txt

$(NTDLL_DEF) $(NTDLL_SERVICE_ASM) &: $(NTDLL_SYMBOLS) $(NTDLL_SERVICE_TABLE) ntdll_myos/gen_x64_syscalls.py win32u_myos/nt_direct.h
	python3 ntdll_myos/gen_x64_syscalls.py $(NTDLL_SERVICE_TABLE) $(NTDLL_SYMBOLS) $(NTDLL_DEF) $(NTDLL_SERVICE_ASM) win32u_myos/nt_direct.h

$(NTDLL_SERVICE_OBJ): $(NTDLL_SERVICE_ASM)
	$(CC) -c -o $@ $<
endif
# NM is set per ARCH above

# --- Compile rules ---

# Wine PE .c → .o (with Wine headers, -nostdinc)
$(WINE_BUILD)/ntdll_wine_%.o: wine_src/dlls/ntdll/%.c $(BACKEND_STAMP) | dirs
	$(CC) $(WINE_CFLAGS) -c -o $@ $<

$(NTDLL_WINE_LOADER_OBJ): $(NTDLL_WINE_LOADER_SRC) $(BACKEND_STAMP) | dirs
	$(CC) $(WINE_CFLAGS) -c -o $@ $<

# ntdll_myos .c → .o (with myos.h, standard MinGW headers)
$(WINE_BUILD)/%.o: ntdll_myos/%.c $(BACKEND_STAMP) | dirs
	$(CC) $(MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/ntdll_myos_bcrypt.o: ntdll_myos/ntdll_myos_bcrypt.c ntdll_myos/bearssl_ntdll_config.h | dirs
	$(CC) $(MYOS_CFLAGS) -isystem $(USERLAND)/tls/sysinclude -include ntdll_myos/bearssl_ntdll_config.h -c -o $@ $<

$(WINE_BUILD)/ntdll_myos_dwrite.o: ntdll_myos/ntdll_myos_dwrite.c | dirs
	$(CC) $(MYOS_CFLAGS) -isystem $(USERLAND)/freetype/sysinclude -I../freetype/include -DFT2_BUILD_LIBRARY -c -o $@ $<

$(WINE_BUILD)/ntdll_myos_schannel.o: ntdll_myos/ntdll_myos_schannel.c ntdll_myos/bearssl_ntdll_config.h | dirs
	$(CC) $(MYOS_CFLAGS) -isystem $(USERLAND)/tls/sysinclude -include ntdll_myos/bearssl_ntdll_config.h -c -o $@ $<

$(WINE_BUILD)/ntdll_myos_win32srv.o: ntdll_myos/ntdll_myos_win32srv.h $(WIN32SRV_PROTO) ../kernel/job_policy.h
$(WINE_BUILD)/ntdll_myos_wineserver.o: ntdll_myos/ntdll_myos_wineserver.h
$(WINE_BUILD)/ntdll_myos_job.o $(WINE_BUILD)/ntdll_myos_process.o $(WINE_BUILD)/ntdll_myos_stubs.o \
$(WINE_BUILD)/w32u_sysparams.o $(WINE_BUILD)/w32u_server_shim.o: ../kernel/job_policy.h
$(WINE_BUILD)/ntdll_myos_gfxsrv.o: ntdll_myos/ntdll_myos_gfxsrv.h $(GFXSRV_PROTO)
$(WINE_BUILD)/ntdll_myos_file.o: ntdll_myos/ntdll_myos_gfxsrv.h $(GFXSRV_PROTO)
$(WINE_BUILD)/ntdll_myos_process.o: ntdll_myos/ntdll_myos_gfxsrv.h $(GFXSRV_PROTO) ntdll_myos/ntdll_myos_arch.h ../kernel/syscall_abi.h
$(WINE_BUILD)/ntdll_myos_signal.o $(WINE_BUILD)/ntdll_myos_signal_arm64.o $(WINE_BUILD)/ntdll_myos_signal_arm64ec.o: ntdll_myos/ntdll_myos_arch.h ../kernel/syscall_list.h ../kernel/syscall_abi.h

# Zw* aliases .S → .o (assembly)
$(NTDLL_ZW_OBJ): $(NTDLL_ZW_SRC) $(BACKEND_STAMP) | dirs
	$(CC) $(MYOS_CFLAGS) -c -o $@ $<

# Auto-generate .def from all compiled .o files (export all global T/D symbols)
$(NTDLL_SYMBOLS): $(NTDLL_WINE_PE_OBJ) $(NTDLL_WINE_LOADER_OBJ) $(NTDLL_MYOS_OBJ) $(NTDLL_ZW_OBJ)
	@echo "Generating $@ from $(words $^) object files..."
	@{ echo "LIBRARY ntdll"; echo "EXPORTS"; \
	   $(NM) $^ 2>/dev/null | $(NM_EXPORT_FILTER) | \
	   grep '^[A-Za-z_]' | \
	   grep -Fxv 'ntdll_snapshot_file_handles' | \
	   grep -Ev '^(__wine_unix_call_(wow64_)?funcs|ntdll_(keyed_event|iocp)_(close_handle|get_nt_name|handle_in_range|make_temporary)|ntdll_(job_get_wait_handle|(job|debug)_make_temporary)|ntdll_transaction_make_temporary|ntdll_wait_packet_(close_handle|duplicate_handle|get_handle_inherit|get_nt_name|handle_in_range|make_temporary|set_handle_inherit)|ntdll_(debug_(attach_process|get_granted_access|inherit_child_process|notify_(thread_(create|exit)|exception|load_dll|unload_dll)|resume_delayed_thread_events|wait_for_exception)|win32srv_duplicate_handle|win32srv_handle_release|sync_(close_named_handle|duplicate_named_handle|get_nt_name|make_temporary)|timer_(close_handle|duplicate_handle|get_handle_count|get_nt_name|is_handle|make_temporary|notify_wait_consumed))|ntdll_gfxsrv_(d3dkmt_shared_handle_in_range|d3dkmt_release_handle|process_exit)|ntdll_myos_(collect_debug_threads|copy_handle_security|debug_dispatch_exception_record|debug_mark_process_flags|forget_handle_security|get_thread_suspend_count|query_handle_security|query_process_image_base|set_handle_security|set_thread_suspend_count)|ntdll_wrap_fd_handle)$$' | \
	   sort -u | \
	   while IFS= read -r sym; do echo "    $$sym"; done; \
	   $(NTDLL_DEF_EXTRA) \
	} > $@
	@echo "  -> $$(grep -c '^    ' $@) exports"

# --- Link ---
NTDLL_RES_OBJ = $(WINE_BUILD)/ntdll_version_res.o
$(NTDLL_RES_OBJ): ntdll_myos/ntdll_version.rc ../lib/myos_winver.h | dirs
	$(patsubst %clang,%windres,$(patsubst %gcc,%windres,$(CC))) -O coff -i $< -o $@

$(WINE_BUILD)/ntdll.dll: $(NTDLL_WINE_PE_OBJ) $(NTDLL_WINE_LOADER_OBJ) $(NTDLL_MYOS_OBJ) $(BEARSSL_NTDLL_OBJ) $(NTDLL_ZW_OBJ) $(NTDLL_SERVICE_OBJ) $(NTDLL_RES_OBJ) $(NTDLL_DEF) $(LIBMYOS) | dirs
	$(CC) $(LDFLAGS) \
	    -o $@ $(NTDLL_WINE_PE_OBJ) $(NTDLL_WINE_LOADER_OBJ) $(NTDLL_MYOS_OBJ) $(BEARSSL_NTDLL_OBJ) $(NTDLL_ZW_OBJ) $(NTDLL_SERVICE_OBJ) $(NTDLL_RES_OBJ) $(NTDLL_DEF) \
	    -L$(LIBDIR) -lmyos $(LIBGCC)
	cp $@ $(DISKFILES)/NTDLL.DLL

$(WINE_BUILD)/libntdll_wine.a: $(NTDLL_DEF)
	$(DLLTOOL) -d $(NTDLL_DEF) -l $@

ntdll: $(WINE_BUILD)/ntdll.dll $(WINE_BUILD)/libntdll_wine.a

# ============================================================================
# win32u_myos.dll — Wine GDI/User sources + MyOS shim layer
# ============================================================================

# Wine win32u source directory
WIN32U_SRC = wine_src/dlls/win32u

# CFLAGS for win32u Wine sources (similar to WINE_CFLAGS but with win32u paths)
WIN32U_CFLAGS = -ffreestanding -nostdlib -fno-builtin $(STACK_PROBE) $(ARCH_CFLAGS) -O2 \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    $(MYOS_WINE_SERVER_BACKEND_CFLAGS) \
    -nostdinc \
    -Wno-attributes -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-missing-braces -Wno-implicit-function-declaration \
    -Wno-int-conversion -Wno-pointer-to-int-cast -Wno-incompatible-pointer-types \
    -DWINE_UNIX_LIB -D__WINESRC__ -DDECLSPEC_IMPORT= \
    -DHAVE_FT2BUILD_H -DSONAME_LIBFREETYPE=\"FREETYPE.DLL\" \
    -Iwin32u_myos \
    -Iinclude_overrides/crt \
    -Iinclude_overrides \
    -I../freetype/include \
    -Iwine_src/include \
    -I$(WIN32U_SRC) \
    -I$(USERLAND)

# CFLAGS for win32u_myos shim files (same -nostdinc as Wine sources)
WIN32U_MYOS_CFLAGS = -ffreestanding -nostdlib -fno-builtin $(STACK_PROBE) $(ARCH_CFLAGS) \
    -O2 -nostdinc \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    $(MYOS_WINE_SERVER_BACKEND_CFLAGS) \
    -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-missing-braces \
    -DWINE_UNIX_LIB -D__WINESRC__ -DDECLSPEC_IMPORT= \
    -Iwin32u_myos \
    -Iinclude_overrides/crt \
    -Iinclude_overrides \
    -Iwine_src/include \
    -I$(WIN32U_SRC) \
    -I$(USERLAND)

ifeq ($(ARCH),x86_64)
# its calls into ntdll go past what a program patched there (ARM: exports are the functions themselves)
WIN32U_CFLAGS += -include win32u_myos/nt_direct.h
WIN32U_MYOS_CFLAGS += -include win32u_myos/nt_direct.h
endif
ifeq ($(ARCH),arm64ec)
WIN32U_CFLAGS += $(EC_PREFIX) -DMYOS_EC_NO_BACKEND_DECLS -Werror=implicit-function-declaration -include include_overrides/arm64ec_wine_decls.h
WIN32U_MYOS_CFLAGS += $(EC_PREFIX) -DMYOS_EC_NO_BACKEND_DECLS -Werror=implicit-function-declaration -include include_overrides/arm64ec_wine_decls.h
endif

# --- Wine win32u source files ---
# Phase 1: GDI core (19 files)
# Phase 2-4: USER + misc (19 files)
WIN32U_GDI_SRC = \
    $(WIN32U_SRC)/gdiobj.c \
    $(WIN32U_SRC)/dc.c \
    $(WIN32U_SRC)/bitmap.c \
    $(WIN32U_SRC)/brush.c \
    $(WIN32U_SRC)/pen.c \
    $(WIN32U_SRC)/palette.c \
    $(WIN32U_SRC)/mapping.c \
    $(WIN32U_SRC)/clipping.c \
    $(WIN32U_SRC)/painting.c \
    $(WIN32U_SRC)/path.c \
    $(WIN32U_SRC)/region.c \
    $(WIN32U_SRC)/bitblt.c \
    $(WIN32U_SRC)/dib.c \
    $(WIN32U_SRC)/driver.c \
    $(WIN32U_SRC)/dibdrv/dc.c \
    $(WIN32U_SRC)/dibdrv/bitblt.c \
    $(WIN32U_SRC)/dibdrv/graphics.c \
    $(WIN32U_SRC)/dibdrv/objects.c \
    $(WIN32U_SRC)/dibdrv/primitives.c \
    $(WIN32U_SRC)/sysparams.c \
    $(WIN32U_SRC)/window.c \
    $(WIN32U_SRC)/message.c \
    $(WIN32U_SRC)/input.c \
    $(WIN32U_SRC)/class.c \
    $(WIN32U_SRC)/dce.c \
    $(WIN32U_SRC)/defwnd.c \
    $(WIN32U_SRC)/hook.c \
    $(WIN32U_SRC)/clipboard.c \
    $(WIN32U_SRC)/cursoricon.c \
    $(WIN32U_SRC)/menu.c \
    $(WIN32U_SRC)/scroll.c \
    $(WIN32U_SRC)/imm.c \
    $(WIN32U_SRC)/rawinput.c \
    $(WIN32U_SRC)/spy.c \
    $(WIN32U_SRC)/winstation.c \
    $(WIN32U_SRC)/emfdrv.c \
    $(WIN32U_SRC)/printdrv.c \
    $(WIN32U_SRC)/systray.c \
    $(WIN32U_SRC)/font.c \
    $(WIN32U_SRC)/freetype.c \
    $(WIN32U_SRC)/opentype.c \
    $(WIN32U_SRC)/vertical.c \
    $(WIN32U_SRC)/opengl.c \
    $(WIN32U_SRC)/d3dkmt.c

WIN32U_GDI_OBJ = \
    $(WINE_BUILD)/w32u_gdiobj.o \
    $(WINE_BUILD)/w32u_dc.o \
    $(WINE_BUILD)/w32u_bitmap.o \
    $(WINE_BUILD)/w32u_brush.o \
    $(WINE_BUILD)/w32u_pen.o \
    $(WINE_BUILD)/w32u_palette.o \
    $(WINE_BUILD)/w32u_mapping.o \
    $(WINE_BUILD)/w32u_clipping.o \
    $(WINE_BUILD)/w32u_painting.o \
    $(WINE_BUILD)/w32u_path.o \
    $(WINE_BUILD)/w32u_region.o \
    $(WINE_BUILD)/w32u_bitblt.o \
    $(WINE_BUILD)/w32u_dib.o \
    $(WINE_BUILD)/w32u_driver.o \
    $(WINE_BUILD)/w32u_dibdrv_dc.o \
    $(WINE_BUILD)/w32u_dibdrv_bitblt.o \
    $(WINE_BUILD)/w32u_dibdrv_graphics.o \
    $(WINE_BUILD)/w32u_dibdrv_objects.o \
    $(WINE_BUILD)/w32u_dibdrv_primitives.o \
    $(WINE_BUILD)/w32u_sysparams.o \
    $(WINE_BUILD)/w32u_window.o \
    $(WINE_BUILD)/w32u_message.o \
    $(WINE_BUILD)/w32u_input.o \
    $(WINE_BUILD)/w32u_class.o \
    $(WINE_BUILD)/w32u_dce.o \
    $(WINE_BUILD)/w32u_defwnd.o \
    $(WINE_BUILD)/w32u_hook.o \
    $(WINE_BUILD)/w32u_clipboard.o \
    $(WINE_BUILD)/w32u_cursoricon.o \
    $(WINE_BUILD)/w32u_menu.o \
    $(WINE_BUILD)/w32u_scroll.o \
    $(WINE_BUILD)/w32u_imm.o \
    $(WINE_BUILD)/w32u_rawinput.o \
    $(WINE_BUILD)/w32u_spy.o \
    $(WINE_BUILD)/w32u_winstation.o \
    $(WINE_BUILD)/w32u_emfdrv.o \
    $(WINE_BUILD)/w32u_printdrv.o \
    $(WINE_BUILD)/w32u_systray.o \
    $(WINE_BUILD)/w32u_font.o \
    $(WINE_BUILD)/w32u_freetype.o \
    $(WINE_BUILD)/w32u_opentype.o \
    $(WINE_BUILD)/w32u_vertical.o \
    $(WINE_BUILD)/w32u_opengl.o \
    $(WINE_BUILD)/w32u_d3dkmt.o

# --- MyOS shim files ---
WIN32U_SHIM_SRC = \
    $(WIN32U_SERVER_BACKEND_SRC) \
    win32u_myos/myos_driver.c \
    win32u_myos/myos_pdf_dc.c \
    win32u_myos/win32u_myos_init.c \
    win32u_myos/d3dkmt_myos.c \
    win32u_myos/dxghost.c

WIN32U_SHIM_OBJ = \
    $(WIN32U_SERVER_BACKEND_OBJ) \
    $(WINE_BUILD)/w32u_myos_driver.o \
    $(WINE_BUILD)/w32u_myos_pdf_dc.o \
    $(WINE_BUILD)/w32u_myos_init.o \
    $(WINE_BUILD)/w32u_d3dkmt_myos.o \
    $(WINE_BUILD)/w32u_dxghost.o \
    $(WINE_BUILD)/w32u_stubs.o

# --- CRT support (memset/memcpy/malloc/abs/math from crt_support.c) ---
WIN32U_CRT_OBJ = $(WINE_BUILD)/w32u_crt_support.o

# --- Export definition ---
WIN32U_DEF = $(WINE_BUILD)/win32u_myos_auto.def
WINE_SERVER_HEADERS = include_overrides/wine/server.h \
                      wine_src/include/wine/server_protocol.h

# --- Compile rules for win32u ---

# (Until 2026-12-25 eighteen patches - wine/patches/myos-00NN - were put into copies of our own sources while building: every edit near one of
# them failed the build, and what one read was not what was compiled.  They are part of the sources now.)

# Wine win32u .c → .o (top-level files)
$(WINE_BUILD)/w32u_%.o: $(WIN32U_SRC)/%.c $(WINE_SERVER_HEADERS) $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_CFLAGS) -c -o $@ $<

# the parts of win32u that are headers of ours
$(WINE_BUILD)/w32u_dibdrv_graphics.o: win32u_myos/sharp_dib.h win32u_myos/sharptext.h win32u_myos/stretch32.h
$(WINE_BUILD)/w32u_dibdrv_primitives.o $(WINE_BUILD)/w32u_dce.o: win32u_myos/stretch32.h
$(WINE_BUILD)/w32u_message.o: win32u_myos/coreport.h win32u_myos/inputsink.h

# Wine win32u dibdrv/ .c → .o
$(WINE_BUILD)/w32u_dibdrv_%.o: $(WIN32U_SRC)/dibdrv/%.c $(WINE_SERVER_HEADERS) $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_CFLAGS) -c -o $@ $<

# MyOS shim .c → .o
$(WINE_BUILD)/w32u_server_shim.o: win32u_myos/server_shim.c win32u_myos/d3dkmt_myos.h ntdll_myos/ntdll_myos_win32srv.h $(WIN32SRV_PROTO) $(WINE_SERVER_HEADERS) $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/w32u_server_transport_stub.o: win32u_myos/server_transport_stub.c ntdll_myos/ntdll_myos_wineserver.h ntdll_myos/ntdll_myos_win32srv.h $(WIN32SRV_PROTO) $(WINE_SERVER_HEADERS) $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

# myos_driver.c is built as it is.  Until 2026-11-30 two patches (surface lock order, layered blend) were
# applied to a copy at build time with fuzz 0: every edit near one of their hunks failed the build.  They
# are part of the file now.
$(WINE_BUILD)/w32u_myos_driver.o: win32u_myos/myos_driver.c $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/w32u_myos_pdf_dc.o: win32u_myos/myos_pdf_dc.c $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/w32u_myos_init.o: win32u_myos/win32u_myos_init.c $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/w32u_d3dkmt_myos.o: win32u_myos/d3dkmt_myos.c win32u_myos/d3dkmt_myos.h $(GFXSRV_PROTO) $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/w32u_dxghost.o: win32u_myos/dxghost.c myosdxg/kmt_proto.h $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/w32u_stubs.o: win32u_myos/win32u_stubs.c ../kernel/syscall_list.h ../kernel/syscall_abi.h $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

# CRT support file (memset/memcpy/malloc/abs/math for freestanding build)
$(WIN32U_CRT_OBJ): win32u_myos/crt_support.c $(BACKEND_STAMP) | dirs
	$(CC) $(WIN32U_MYOS_CFLAGS) -c -o $@ $<

# Auto-generate .def from compiled objects
$(WIN32U_DEF): $(WIN32U_GDI_OBJ) $(WIN32U_SHIM_OBJ) $(WIN32U_CRT_OBJ)
	@echo "Generating $@ from $(words $^) win32u object files (GDI+shim+CRT)..."
	@{ echo "LIBRARY win32u_myos"; echo "EXPORTS"; \
	   $(NM) $^ 2>/dev/null | $(NM_EXPORT_FILTER) | \
	   grep '^[A-Za-z_]' | sort -u | \
	   while IFS= read -r sym; do echo "    $$sym"; done; \
	} > $@
	@echo "  -> $$(grep -c '^    ' $@) exports"

# --- Link ---
$(WINE_BUILD)/win32u_myos.dll: $(WIN32U_GDI_OBJ) $(WIN32U_SHIM_OBJ) $(WIN32U_CRT_OBJ) $(WIN32U_DEF) $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) $(EC_MODULE_OBJ) | dirs
	$(CC) $(LDFLAGS) -Wl,--entry,DllMain \
	    -o $@ $(WIN32U_SHIM_OBJ) $(WIN32U_GDI_OBJ) $(WIN32U_CRT_OBJ) $(EC_MODULE_OBJ) $(WIN32U_DEF) \
	    -L$(WINE_BUILD) -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC)
	cp $@ $(DISKFILES)/WIN32U_MYOS.DLL
	@if [ "$(DISKFILES)" = ../diskfiles/WINDOWS/SYSTEM32 ] && [ -f $(DISKFILES)/WIN32U.DLL ]; then python3 ../build/win32u_stubs.py $(DISKFILES)/WIN32U.DLL; fi

$(WINE_BUILD)/libwin32u_myos.a: $(WIN32U_DEF)
	$(DLLTOOL) -d $(WIN32U_DEF) -l $@

# ============================================================================
# opengl32.dll — Wine PE-side OpenGL with in-DLL unix thunk dispatch
# ============================================================================

OPENGL32_SRC = wine_src/dlls/opengl32

OPENGL32_PE_CFLAGS = -ffreestanding -nostdlib -fno-builtin -mno-stack-arg-probe -O2 \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    -nostdinc \
    -Wno-attributes -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-missing-braces -Wno-implicit-function-declaration \
    -Wno-int-conversion -Wno-pointer-to-int-cast -Wno-incompatible-pointer-types \
    -D__WINESRC__ -DDECLSPEC_IMPORT= -D_OPENGL32_ \
    -Iinclude_overrides/crt \
    -Iinclude_overrides \
    -Iwine_src/include \
    -I$(OPENGL32_SRC) \
    -I$(USERLAND)

OPENGL32_UNIX_CFLAGS = $(OPENGL32_PE_CFLAGS) -DWINE_UNIX_LIB

OPENGL32_OBJ = \
    $(WINE_BUILD)/ogl32_wgl.o \
    $(WINE_BUILD)/ogl32_thunks.o \
    $(WINE_BUILD)/ogl32_unix_wgl.o \
    $(WINE_BUILD)/ogl32_unix_thunks.o \
    $(WINE_BUILD)/ogl32_myos_stubs.o

OPENGL32_DEF = $(WINE_BUILD)/opengl32_auto.def

$(WINE_BUILD)/ogl32_wgl.o: $(OPENGL32_SRC)/wgl.c | dirs
	$(CC) $(OPENGL32_PE_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/ogl32_thunks.o: $(OPENGL32_SRC)/thunks.c | dirs
	$(CC) $(OPENGL32_PE_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/ogl32_unix_wgl.o: $(OPENGL32_SRC)/unix_wgl.c | dirs
	$(CC) $(OPENGL32_UNIX_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/ogl32_unix_thunks.o: $(OPENGL32_SRC)/unix_thunks.c | dirs
	$(CC) $(OPENGL32_UNIX_CFLAGS) -c -o $@ $<

$(WINE_BUILD)/ogl32_myos_stubs.o: opengl32_myos_stubs.c | dirs
	$(CC) $(OPENGL32_UNIX_CFLAGS) -c -o $@ $<

$(OPENGL32_DEF): $(OPENGL32_OBJ)
	@echo "Generating $@ from $(words $^) opengl32 object files..."
	@{ echo "LIBRARY opengl32"; echo "EXPORTS"; \
	   $(NM) $^ 2>/dev/null | $(NM_EXPORT_FILTER) | \
	   grep '^[A-Za-z_]' | sort -u | \
	   while IFS= read -r sym; do echo "    $$sym"; done; \
	} > $@
	@echo "  -> $$(grep -c '^    ' $@) exports"

$(WINE_BUILD)/opengl32.dll: $(OPENGL32_OBJ) $(OPENGL32_DEF) $(WINE_BUILD)/libntdll_wine.a $(WINE_BUILD)/libwin32u_myos.a | dirs
	$(CC) $(LDFLAGS) -Wl,--entry,DllMain -Wl,--image-base,0x7a800000 \
	    -o $@ $(OPENGL32_OBJ) $(OPENGL32_DEF) \
	    -L$(WINE_BUILD) -lwin32u_myos -lntdll_wine \
	    -L$(LIBDIR) -lmyos -lkernel32 -luser32 -lgdi32 -ladvapi32 -lucrtbase $(LIBGCC)
	if [ ! -f $(DISKFILES)/libgallium_wgl.dll ]; then cp $@ $(DISKFILES)/OPENGL32.DLL; fi

$(WINE_BUILD)/libopengl32_wine.a: $(OPENGL32_DEF)
	$(DLLTOOL) -d $(OPENGL32_DEF) -l $@

$(WINE_BUILD)/opengl32_icd.dll: opengl32_icd/opengl32_icd.c opengl32_icd/gl_thunks.S opengl32_icd/opengl32.def | dirs
	$(CC) -shared -static-libgcc -O2 -Wall -Wextra -o $@ opengl32_icd/opengl32_icd.c opengl32_icd/gl_thunks.S opengl32_icd/opengl32.def -luser32 -lkernel32 -Wl,--enable-stdcall-fixup
	if [ -f $(DISKFILES)/libgallium_wgl.dll ]; then cp $@ $(DISKFILES)/OPENGL32.DLL; fi

# the same for 32-bit programs (C:\WINDOWS\SYSWOW64); -static-libgcc: a 64-bit division would need a DLL no program has
GCC32 ?= i686-w64-mingw32-gcc
$(WINE_BUILD)/opengl32_icd32.dll: opengl32_icd/opengl32_icd.c opengl32_icd/gl_thunks32.S opengl32_icd/opengl32.def | dirs
	$(GCC32) -shared -static-libgcc -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -Wno-attributes -o $@ opengl32_icd/opengl32_icd.c opengl32_icd/gl_thunks32.S opengl32_icd/opengl32.def -lgdi32 -luser32 -lkernel32 -Wl,--enable-stdcall-fixup -Wl,--kill-at
	if [ -f ../diskfiles/WINDOWS/SYSWOW64/libgallium_wgl.dll ]; then cp $@ ../diskfiles/WINDOWS/SYSWOW64/OPENGL32.DLL; fi

# ============================================================================
# winemyos.drv — mmdevapi audio driver on the kernel's HDA stream
# (dlls/mmdevapi loads "wine<name>.drv" as a unix library; see winemyos_drv/)
# ============================================================================

WINEMYOS_DRV_CFLAGS = -ffreestanding -nostdlib -fno-builtin $(STACK_PROBE) -O2 \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    -nostdinc \
    -Wno-attributes -Wno-unused-parameter -Wno-unused-variable \
    -Wno-unused-function -Wno-missing-braces \
    -D__WINESRC__ -DDECLSPEC_IMPORT= -DWINE_UNIX_LIB \
    -Iinclude_overrides/crt \
    -Iinclude_overrides \
    -Iwine_src/include \
    -Iwinemyos_drv \
    -I$(USERLAND)

WINEMYOS_DRV_OBJ = $(WINE_BUILD)/winemyos_drv.o
WINEMYOS_DRV_DEF = $(WINE_BUILD)/winemyos_drv_auto.def

$(WINEMYOS_DRV_OBJ): winemyos_drv/winemyos.c winemyos_drv/winemyos_unixlib.h winemyos_drv/winemyos_wow64.h | dirs
	$(CC) $(WINEMYOS_DRV_CFLAGS) -c -o $@ $<

$(WINEMYOS_DRV_DEF): $(WINEMYOS_DRV_OBJ)
	@{ echo "LIBRARY winemyos.drv"; echo "EXPORTS"; \
	   $(NM) $^ 2>/dev/null | grep ' [TDBR] ' | sed 's/.* [TDBR] //' | \
	   grep '^__wine_unix_call_funcs$$\|^__wine_unix_call_wow64_funcs$$\|^DllMain$$' | sort -u | \
	   while IFS= read -r sym; do echo "    $$sym"; done; \
	} > $@

$(WINE_BUILD)/winemyos.drv: $(WINEMYOS_DRV_OBJ) $(WINEMYOS_DRV_DEF) $(WINE_BUILD)/libntdll_wine.a | dirs
	$(CC) $(LDFLAGS) -Wl,--entry,DllMain -Wl,--image-base,0x7a400000 \
	    -o $@ $(WINEMYOS_DRV_OBJ) $(WINEMYOS_DRV_DEF) \
	    -L$(WINE_BUILD) -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC)
	cp $@ $(DISKFILES)/winemyos.drv

audio: $(WINE_BUILD)/winemyos.drv

# ============================================================================
# wineps.drv - the printer driver of the Wine tier: prints to PDF (myospdf/).
# It replaces Wine's PostScript driver of the same name (winspool.drv and gdi32
# know only that module name) in system32, the driver directory and the print
# processor directory.
# ============================================================================

ifeq ($(ARCH),arm64)
PRINT_ENV = arm64
else
PRINT_ENV = x64
endif
MYOSPDF_OBJ = $(WINE_BUILD)/wineps_pdf.o
MYOSPDF_DEF = $(WINE_BUILD)/wineps_pdf.def
MYOSPDF_EXPORTS = wine_driver_open_dc myos_pdf_driver DrvDeviceCapabilities DrvDocumentPropertySheets EnumPrintProcessorDatatypesW \
                  OpenPrintProcessor PrintDocumentOnPrintProcessor ControlPrintProcessor ClosePrintProcessor
MYOSPDF_CFLAGS = -O2 -ffreestanding -nostdlib -fno-builtin -mno-stack-arg-probe -Wall -Wno-unused-parameter -Wno-unused-function

$(MYOSPDF_OBJ): myospdf/wineps_pdf.c | dirs
	$(CC) $(MYOSPDF_CFLAGS) $(ARCH_CFLAGS) -c -o $@ $<

$(MYOSPDF_DEF): Makefile | dirs
	@{ echo "LIBRARY wineps.drv"; echo "EXPORTS"; for sym in $(MYOSPDF_EXPORTS); do echo "    $$sym"; done; } > $@

$(WINE_BUILD)/wineps.drv: $(MYOSPDF_OBJ) $(MYOSPDF_DEF) $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a | dirs
	$(CC) $(LDFLAGS) -Wl,--entry,DllMain \
	    -o $@ $(MYOSPDF_OBJ) $(MYOSPDF_DEF) \
	    -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC)
	mkdir -p $(DISKFILES)/spool/drivers/$(PRINT_ENV)/3 $(DISKFILES)/spool/prtprocs/$(PRINT_ENV)
	cp $@ $(DISKFILES)/wineps.drv
	cp $@ $(DISKFILES)/spool/drivers/$(PRINT_ENV)/3/wineps.drv
	cp $@ $(DISKFILES)/spool/prtprocs/$(PRINT_ENV)/wineps.drv

printer: $(WINE_BUILD)/wineps.drv

# the 32-bit driver (WoW64): syswow64 for gdi32's LoadLibrary, system32\spool for
# winspool / localspl (the spool tree is not redirected)
ifneq ($(ARCH),arm64)
LLVM_MINGW32 ?= $(lastword $(sort $(wildcard $(HOME)/llvm-mingw-*/bin)))
$(WINE_BUILD)/wineps32.drv: myospdf/wineps_pdf.c | dirs
	$(LLVM_MINGW32)/i686-w64-mingw32-gcc $(MYOSPDF_CFLAGS) -shared \
	    -o $@ $< -lkernel32 -lclang_rt.builtins-i386 -Wl,--entry,_DllMain@12 -Wl,--kill-at
	mkdir -p ../diskfiles/WINDOWS/SYSWOW64 $(DISKFILES)/spool/drivers/w32x86/3 $(DISKFILES)/spool/prtprocs/w32x86
	cp $@ ../diskfiles/WINDOWS/SYSWOW64/wineps.drv
	cp $@ $(DISKFILES)/spool/drivers/w32x86/3/wineps.drv
	cp $@ $(DISKFILES)/spool/prtprocs/w32x86/wineps.drv

printer: $(WINE_BUILD)/wineps32.drv
endif

# --- myos.dll thunk DLL for Wine (provides MyOS syscall wrappers) ---
$(WINE_BUILD)/myos_wine.dll: win32u_myos/myos_thunks.c ../kernel/syscall_list.h ../kernel/syscall_abi.h $(EC_MODULE_OBJ) | dirs
	$(CC) $(EC_PREFIX) -ffreestanding -nostdlib -fno-builtin -mno-stack-arg-probe -O2 \
	    -shared -Wl,--no-seh -Wl,--entry,DllMain \
	    -o $@ $< $(EC_MODULE_OBJ) $(LIBGCC)
	rm -f $(DISKFILES)/MYOS.DLL

# --- Wine-compatible FreeType DLL (exports standard FT_* API for win32u) ---
FT_SRC_DIR = ../freetype/src
FT_WINE_SRC = \
    $(FT_SRC_DIR)/base/ftbase.c $(FT_SRC_DIR)/base/ftinit.c \
    $(FT_SRC_DIR)/base/ftsystem.c $(FT_SRC_DIR)/base/ftdebug.c \
    $(FT_SRC_DIR)/base/ftbitmap.c $(FT_SRC_DIR)/base/ftglyph.c \
    $(FT_SRC_DIR)/base/ftwinfnt.c \
    $(FT_SRC_DIR)/truetype/truetype.c $(FT_SRC_DIR)/sfnt/sfnt.c \
    $(FT_SRC_DIR)/smooth/smooth.c $(FT_SRC_DIR)/psnames/psnames.c \
    $(FT_SRC_DIR)/autofit/autofit.c \
    $(FT_SRC_DIR)/winfonts/winfnt.c \
    $(FT_SRC_DIR)/cff/cff.c $(FT_SRC_DIR)/psaux/psaux.c \
    $(FT_SRC_DIR)/pshinter/pshinter.c $(FT_SRC_DIR)/raster/raster.c

# its setjmp / longjmp (userland/freetype/sysinclude/setjmp.h)
FT_SETJMP = $(USERLAND)/setjmp.S
ifeq ($(ARCH),arm64)
FT_SETJMP = $(USERLAND)/setjmp_arm64.S
endif
ifeq ($(ARCH),arm64ec)
FT_SETJMP = ntdll_myos/arm64ec_setjmp.c
endif

FT_WINE_CFLAGS = -ffreestanding -nostdlib -fno-builtin $(STACK_PROBE) -O2 \
    $(MYOS_WINE_DEBUG_CFLAGS) \
    -isystem $(USERLAND)/freetype/sysinclude \
    -I../freetype/include -I$(USERLAND) \
    -DFT2_BUILD_LIBRARY -DMYOS_FT_FULL \
    -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function \
    -Wno-sign-compare -Wno-missing-braces

$(WINE_BUILD)/freetype_wine.dll: $(FT_WINE_SRC) $(FT_SETJMP) $(USERLAND)/freetype/sysinclude/setjmp.h ../freetype/include/freetype/config/ftmodule.h freetype_wine_main.c freetype_wine_crt.c freetype_wine.def ../kernel/syscall_list.h ../kernel/syscall_abi.h $(EC_MODULE_OBJ) | dirs
	$(CC) $(EC_PREFIX) $(FT_WINE_CFLAGS) \
	    -shared -Wl,--no-seh -Wl,--entry,DllMain \
	    -o $@ $(FT_WINE_SRC) $(FT_SETJMP) freetype_wine_main.c freetype_wine_crt.c \
	    freetype_wine.def $(EC_MODULE_OBJ) $(LIBGCC)
	cp $@ $(DISKFILES)/FREETYPE.DLL

win32u: $(WINE_BUILD)/win32u_myos.dll $(WINE_BUILD)/libwin32u_myos.a $(WINE_BUILD)/myos_wine.dll $(WINE_BUILD)/freetype_wine.dll

opengl32: $(WINE_BUILD)/opengl32.dll $(WINE_BUILD)/libopengl32_wine.a $(WINE_BUILD)/opengl32_icd.dll $(WINE_BUILD)/opengl32_icd32.dll

# ============================================================================
# Import libraries for pre-built Wine DLLs (for test programs)
# ============================================================================

$(WINE_BUILD)/libkernel32_wine.a: tests/kernel32_imports.def | dirs
	$(DLLTOOL) -d $< -l $@

$(WINE_BUILD)/libmsvcrt_wine.a: tests/msvcrt_imports.def | dirs
	$(DLLTOOL) -d $< -l $@

# ============================================================================
# Test programs
# ============================================================================

tests: $(WINE_BUILD)/wine_d3dprobe.exe $(WINE_BUILD)/wine_d3d11probe.exe $(WINE_BUILD)/wine_glprobe.exe $(WINE_BUILD)/ctordll.dll $(WINE_BUILD)/wine_test1.exe $(WINE_BUILD)/wine_test2.exe $(WINE_BUILD)/wine_test3.exe $(WINE_BUILD)/wine_test4.exe $(WINE_BUILD)/wine_test6.exe $(WINE_BUILD)/wine_ucrtprobe.exe $(WINE_BUILD)/wine_timeprobe.exe $(WINE_BUILD)/wine_shellexec.exe $(WINE_BUILD)/wine_stgprobe.exe $(WINE_BUILD)/wine_caprobe.exe $(WINE_BUILD)/wine_fwprobe.exe $(WINE_BUILD)/wine_trayhost.exe $(WINE_BUILD)/wine_trayprobe.exe $(WINE_BUILD)/wine_svchelp.exe $(WINE_BUILD)/wine_printprobe.exe $(WINE_BUILD)/wine_fontprobe.exe $(WINE_BUILD)/wine_iconprobe.exe $(WINE_BUILD)/wine_volprobe.exe $(WINE_BUILD)/wine_findprobe.exe $(WINE_BUILD)/wine_msgwinprobe.exe $(WINE_BUILD)/wine_paintprobe.exe $(WINE_BUILD)/wine_procwaitprobe.exe $(WINE_BUILD)/wine_ptyprobe.exe $(WINE_BUILD)/wine_nsiprobe.exe $(WINE_BUILD)/wine_pipeprobe.exe $(WINE_BUILD)/wine_stackprobe.exe $(WINE_BUILD)/wine_stdprobe.exe $(WINE_BUILD)/wine_exitprobe.exe $(WINE_BUILD)/wine_ecprobe.exe $(WINE_BUILD)/wine_ilprobe.exe

# screen metrics through win32u (display cache check)
$(WINE_BUILD)/wine_test6.exe: tests/wine_test6.c $(WINE_BUILD)/libwin32u_myos.a $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) \
	    -Intdll_myos -I$(USERLAND) -Iinclude_overrides/crt -Iinclude_overrides -Iwine_src/include -D__WINESRC__ -D_NTSYSTEM_ -DDECLSPEC_IMPORT= -D__WINE_PE_BUILD -DMYOS_WINE \
	    -o $@ $< -L$(WINE_BUILD) -lwin32u_myos -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) \
	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTEST6.EXE

$(WINE_BUILD)/wine_test1.exe: tests/wine_test1.c $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) \
	    -Intdll_myos -I$(USERLAND) \
	    -o $@ $< -L$(WINE_BUILD) -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) \
	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTEST1.EXE

$(WINE_BUILD)/wine_test4.exe: tests/wine_test4.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) \
	    -Intdll_myos -I$(USERLAND) \
	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) \
	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTEST4.EXE

$(WINE_BUILD)/wine_ucrtprobe.exe: tests/ucrtprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTU.EXE

$(WINE_BUILD)/wine_stgprobe.exe: tests/stgprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTK.EXE

$(WINE_BUILD)/wine_caprobe.exe: tests/caprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTC.EXE

$(WINE_BUILD)/wine_shellexec.exe: tests/shellexec.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTS.EXE

$(WINE_BUILD)/wine_fwprobe.exe: tests/fwprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTF.EXE

$(WINE_BUILD)/wine_trayhost.exe: tests/trayhost.c $(USERLAND)/gui/trayproto.h $(USERLAND)/gui/wm_proto.h $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TRAYHOST.EXE

$(WINE_BUILD)/wine_trayprobe.exe: tests/trayprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTN.EXE

# volume information (GetVolumeInformationW, GetDriveTypeW, NtQueryVolumeInformationFile)
$(WINE_BUILD)/wine_volprobe.exe: tests/volprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTV.EXE

# directory enumeration the way NSIS' Locate does it (Mozilla installers' CopyFilesFromDir)
$(WINE_BUILD)/wine_findprobe.exe: tests/findprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTQ.EXE

# shell icons (SHGetFileInfo, shell32 resources)
$(WINE_BUILD)/wine_iconprobe.exe: tests/iconprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTI.EXE

# window classes across threads (Chromium MessageWindow pattern)
$(WINE_BUILD)/wine_msgwinprobe.exe: tests/msgwinprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTM.EXE

# threads, exception, child process, window: what an emulated x86-64 process on ARM must get right
$(WINE_BUILD)/wine_ecprobe.exe: tests/ecprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console
	cp $@ $(DISKFILES)/TESTS/WTESTE.EXE

# LoadLibraryEx of a .NET assembly the way coreclr does it (IL-only PE32 file in a 64-bit process)
$(WINE_BUILD)/wine_ilprobe.exe: tests/ilprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTL.EXE

# Direct3D 9 device + clear + present (wined3d on the system's OpenGL)
$(WINE_BUILD)/wine_d3dprobe.exe: tests/d3dprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTG.EXE

# Direct3D 11 device + swap chain, clear, HLSL triangle (d3dcompiler_47), read-back check
$(WINE_BUILD)/wine_d3d11probe.exe: tests/d3d11probe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTX.EXE

# OpenGL context + triangle + read-back: which opengl32 a program gets (Mesa or the 1.1 driver)
$(WINE_BUILD)/wine_glprobe.exe: tests/glprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTO.EXE

# painting into a window from another thread (Chromium software output device)
$(WINE_BUILD)/wine_paintprobe.exe: tests/paintprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTD.EXE

# network tables (GetAdaptersAddresses & co over \Device\Nsi, dnsapi's server list and queries, 2026-11-23)
$(WINE_BUILD)/wine_nsiprobe.exe: tests/nsiprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTA.EXE

# a pseudo console (CreatePseudoConsole) with cmd.exe in it: VS Code terminal / sshd (2026-11-22)
$(WINE_BUILD)/wine_ptyprobe.exe: tests/ptyprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTY.EXE

# waits on a process handle while the process lives (Chromium early exit watcher)
$(WINE_BUILD)/wine_procwaitprobe.exe: tests/procwaitprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTW.EXE

# a child's command line (argv[0] unchanged) and its stdin/stdout through inherited pipes
$(WINE_BUILD)/wine_pipeprobe.exe: tests/pipeprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTJ.EXE

# the main thread moved to a stack of its own (Cygwin / MSYS2 startup, fibers): the TEB keeps it
$(WINE_BUILD)/wine_stackprobe.exe: tests/stackprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTH.EXE

# std handles of a redirected program: a pipe, not the console; CONOUT$ stays the console (2026-11-23)
$(WINE_BUILD)/wine_stdprobe.exe: tests/stdprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTB.EXE

# the C runtime's buffers at exit(): flushed in DLL_PROCESS_DETACH (NtTerminateProcess(NULL), 2026-11-23)
$(WINE_BUILD)/wine_exitprobe.exe: tests/exitprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) -Intdll_myos -I$(USERLAND) -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTZ.EXE

# raster fonts at scaled sizes
$(WINE_BUILD)/wine_fontprobe.exe: tests/fontprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTR.EXE

# two pages on the default printer (the PDF printer)
$(WINE_BUILD)/wine_printprobe.exe: tests/printprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTP.EXE

# Settings > Services talks to the service manager through this Windows program
$(WINE_BUILD)/wine_svchelp.exe: tests/svchelp.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/SVCHELP.EXE

$(WINE_BUILD)/wine_timeprobe.exe: tests/timeprobe.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) 	    -Intdll_myos -I$(USERLAND) 	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) 	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTESTT.EXE

$(WINE_BUILD)/wine_test2.exe: tests/wine_test2.c $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) \
	    -Intdll_myos -I$(USERLAND) \
	    -o $@ $< -L$(WINE_BUILD) -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) \
	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTEST2.EXE

$(WINE_BUILD)/ctordll.dll: tests/ctordll.c | dirs
	$(CC) -shared -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) \
	    -o $@ $< -Wl,--entry,DllMain $(LIBGCC)
	cp $@ $(DISKFILES)/TESTS/CTORDLL.DLL

$(WINE_BUILD)/wine_test3.exe: tests/wine_test3.c $(WINE_BUILD)/libmsvcrt_wine.a $(WINE_BUILD)/libkernel32_wine.a $(WINE_BUILD)/libntdll_wine.a $(LIBMYOS) | dirs
	$(CC) -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe $(ARCH_CFLAGS) \
	    -Intdll_myos -I$(USERLAND) \
	    -o $@ $< -L$(WINE_BUILD) -lmsvcrt_wine -lkernel32_wine -lntdll_wine -L$(LIBDIR) -lmyos $(LIBGCC) \
	    -Wl,--entry,_start,--subsystem,console,--no-seh
	cp $@ $(DISKFILES)/TESTS/WTEST3.EXE

# --- WoW64: 32-bit test programs (i386 PE, llvm-mingw) -> C:\TESTS32 ---
ifneq ($(ARCH),arm64)
LLVM_MINGW32 ?= $(lastword $(sort $(wildcard $(HOME)/llvm-mingw-*/bin)))
CC32 = $(LLVM_MINGW32)/i686-w64-mingw32-gcc
TESTS32_DIR = ../diskfiles/TESTS32

$(WINE_BUILD)/w32test.exe: tests/wow32/w32test.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,_start32 -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32TEST.EXE

$(WINE_BUILD)/w32gui.exe: tests/wow32/w32gui.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -luser32 -lgdi32 -lkernel32 -Wl,--entry,_start32 -Wl,--subsystem,windows
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32GUI.EXE

$(WINE_BUILD)/w32spy.exe: tests/wow32/w32spy.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -luser32 -lkernel32 -Wl,--entry,_start32 -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32SPY.EXE

$(WINE_BUILD)/w32print.exe: tests/printprobe.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,__start -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32PRINT.EXE

$(WINE_BUILD)/w32d3d11.exe: tests/d3d11probe.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,__start -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32D3D11.EXE

$(WINE_BUILD)/w32d3d.exe: tests/d3dprobe.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,__start -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32D3D.EXE

$(WINE_BUILD)/w32gl.exe: tests/glprobe.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,__start -Wl,--subsystem,windows
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32GL.EXE

$(WINE_BUILD)/w32find.exe: tests/findprobe.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,__start -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32FIND.EXE

$(WINE_BUILD)/w32nsi.exe: tests/nsiprobe.c | dirs
	$(CC32) -O1 -ffreestanding -nostdlib -nostartfiles -fno-builtin -mno-stack-arg-probe \
	    -o $@ $< -lkernel32 -Wl,--entry,__start -Wl,--subsystem,console
	mkdir -p $(TESTS32_DIR) && cp $@ $(TESTS32_DIR)/W32NSI.EXE

wow32tests: $(WINE_BUILD)/w32nsi.exe $(WINE_BUILD)/w32find.exe $(WINE_BUILD)/w32gl.exe $(WINE_BUILD)/w32d3d.exe $(WINE_BUILD)/w32d3d11.exe $(WINE_BUILD)/w32test.exe $(WINE_BUILD)/w32gui.exe $(WINE_BUILD)/w32spy.exe $(WINE_BUILD)/w32print.exe
tests: wow32tests
.PHONY: wow32tests
endif
