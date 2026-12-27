# Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
# Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later.
"""Generate the public PE stubs while leaving ntdll's internal calls intact."""

import argparse
from pathlib import Path


def read_services(path):
    services = {}
    numbers = set()
    for line in path.read_text(encoding="ascii").splitlines():
        line = line.partition("#")[0].strip()
        if not line:
            continue
        number, name = line.split()
        number = int(number, 16)
        if not 0 <= number < 0x1000 or name in services or number in numbers:
            raise ValueError(f"invalid or duplicate NT service: {line}")
        services[name] = number
        numbers.add(number)
    return services


def read_direct(path):
    """Functions win32u calls past a program's patches (win32u_myos/nt_direct.h)."""
    names = []
    for line in path.read_text(encoding="utf-8").splitlines():
        words = line.split()
        if len(words) == 3 and words[0] == "#define" and words[2] == "__myos_direct_" + words[1]:
            names.append(words[1])
    return names


def write_stubs(path, services):
    with path.open("w", encoding="ascii") as out:
        print('.section .ntstubs,"xr"', file=out)
        for name, number in sorted(services.items(), key=lambda kv: kv[1]):
            print(f"""
    .p2align 5
    .globl myos_stub_{name}
    .def myos_stub_{name}; .scl 2; .type 32; .endef
myos_stub_{name}:
    .byte 0x4c, 0x8b, 0xd1             /* mov r10, rcx */
    movl ${number:#x}, %eax
    testb $1, 0x7ffe0308              /* KUSER_SHARED_DATA.SystemCall */
    jne 1f
    syscall
    ret
1:  int $0x2e
    ret
    .fill 8, 1, 0x90
""", file=out)

        count = max(services.values()) + 1
        print(f"""
    .text
    .p2align 4
    .globl __myos_nt_service_dispatcher
    .def __myos_nt_service_dispatcher; .scl 2; .type 32; .endef
__myos_nt_service_dispatcher:
    /* The kernel restores the x64 call arguments and returns the service in EAX.
       Keep the caller's stack intact, including home space and stack args. */
    cmpl $0, myos_ntsys_trace(%rip)
    jne 3f
1:  cmpq ${count}, %rax
    jae 2f
    leaq nt_service_rvas(%rip), %r11
    movl (%r11,%rax,4), %r10d
    testl %r10d, %r10d
    jz 2f
    leaq __ImageBase(%rip), %r11
    addq %r10, %r11
    jmp *%r11
3:  /* MYOS_NTSYS_TRACE=1: log entry without disturbing args or caller stack */
    pushq %rbp
    movq %rsp, %rbp
    andq $-16, %rsp
    subq $96, %rsp
    movq %rax, 48(%rsp)
    movq %rcx, 56(%rsp)
    movq %rdx, 64(%rsp)
    movq %r8,  72(%rsp)
    movq %r9,  80(%rsp)
    /* myos_ntsys_log(svc=rax, a0=rcx, a1=rdx, a2=r8, a3=r9, missing=0) */
    movq $0, 40(%rsp)
    movq %r9, 32(%rsp)
    movq %r8, %r9
    movq %rdx, %r8
    movq %rcx, %rdx
    movq %rax, %rcx
    call myos_ntsys_log
    movq 48(%rsp), %rax
    movq 56(%rsp), %rcx
    movq 64(%rsp), %rdx
    movq 72(%rsp), %r8
    movq 80(%rsp), %r9
    movq %rbp, %rsp
    popq %rbp
    jmp 1b
2:  cmpl $0, myos_ntsys_trace(%rip)
    je 4f
    pushq %rbp
    movq %rsp, %rbp
    andq $-16, %rsp
    subq $64, %rsp
    movq $1, 40(%rsp)
    movq %r9, 32(%rsp)
    movq %r8, %r9
    movq %rdx, %r8
    movq %rcx, %rdx
    movq %rax, %rcx
    call myos_ntsys_log
    movq %rbp, %rsp
    popq %rbp
4:  movl $0xc000001c, %eax             /* STATUS_INVALID_SYSTEM_SERVICE */
    ret

    .section .rdata,"dr"
    .p2align 2
nt_service_rvas:""", file=out)
        by_number = {number: name for name, number in services.items()}
        for number in range(count):
            if number in by_number:
                print(f"    .rva {by_number[number]}", file=out)
            else:
                print("    .long 0", file=out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("table", type=Path)
    parser.add_argument("symbols", type=Path)
    parser.add_argument("definition", type=Path)
    parser.add_argument("assembly", type=Path)
    parser.add_argument("direct", type=Path, nargs="?")
    args = parser.parse_args()

    lines = args.symbols.read_text(encoding="ascii").splitlines()
    exports = {line.strip() for line in lines[2:]}
    all_services = read_services(args.table)
    services = {name: number for name, number in all_services.items()
                if name in exports}
    if not services:
        raise ValueError("no NT services found in ntdll export list")

    aliases = {name: f"myos_stub_{name}" for name in services}
    aliases.update({"Zw" + name[2:]: target for name, target in aliases.items()})
    emitted = set()
    with args.definition.open("w", encoding="ascii") as out:
        for line in lines:
            name = line.strip()
            if name in aliases:
                print(f"    {name}={aliases[name]}", file=out)
                emitted.add(name)
            else:
                print(line, file=out)
        for name, target in sorted(aliases.items()):
            if name not in emitted:
                print(f"    {name}={target}", file=out)
        for name in read_direct(args.direct) if args.direct else []:
            if name not in services:
                raise ValueError(f"{name} (nt_direct.h) is no exported NT service")
            print(f"    __myos_direct_{name}={name}", file=out)
        print("    __myos_nt_service_dispatcher PRIVATE", file=out)
    write_stubs(args.assembly, services)


if __name__ == "__main__":
    main()
