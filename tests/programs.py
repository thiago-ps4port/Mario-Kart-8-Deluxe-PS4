"""Tiny Switch programs for the tests, made here with clang and lld."""
import hashlib
import struct
import subprocess
import sys
from pathlib import Path

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLKIT))

import lz4.block  # noqa: E402

from nx2jaguar import build, exefs  # noqa: E402

SCRIPT = """
ENTRY(__module_start)
PHDRS { text PT_LOAD FLAGS(5); rodata PT_LOAD FLAGS(4); data PT_LOAD FLAGS(6); dynamic PT_DYNAMIC FLAGS(6); }
SECTIONS {
  . = 0;
  .text : { KEEP(*(.text.head)) *(.text .text.*) } :text
  .plt : { *(.plt .plt.*) } :text
  . = ALIGN(0x1000);
  .rodata : { *(.rodata .rodata.*) } :rodata
  .hash : { *(.hash) } :rodata
  .gnu.hash : { *(.gnu.hash) } :rodata
  .dynsym : { *(.dynsym) } :rodata
  .dynstr : { *(.dynstr) } :rodata
  .rela.dyn : { *(.rela.dyn) } :rodata
  .relr.dyn : { *(.relr.dyn) } :rodata
  .rela.plt : { *(.rela.plt) } :rodata
  . = ALIGN(0x1000);
  .data : { *(.data .data.*) *(.data.rel.ro .data.rel.ro.*) } :data
  .init_array : { *(.init_array .init_array.*) } :data
  .dynamic : { *(.dynamic) } :data :dynamic
  .got : { *(.got) *(.got.plt) } :data
  . = ALIGN(0x1000);
  __bss_start__ = .;
  .bss : { *(.bss .bss.*) *(COMMON) } :data
  . = ALIGN(0x1000);
  __bss_end__ = .;
  /DISCARD/ : { *(.comment) *(.note.*) *(.eh_frame*) *(.ARM.attributes) }
}
"""
START = """
    .section .text.head, "ax"
    .globl __module_start
__module_start:
    b __nx_entry
    .word __mod0 - __module_start
    .text
    .globl __nx_entry
    .type __nx_entry, %function
__nx_entry:
    b nx_start
    .section .rodata
    .p2align 2
__mod0:
    .ascii "MOD0"
    .word _DYNAMIC - __mod0, __bss_start__ - __mod0, __bss_end__ - __mod0, 0, 0, 0
"""
# Every module exports <name>_value(), a table with pointers into itself (RELATIVE), and its init function.
MODULE = """
#define PUBLIC __attribute__((visibility("default")))
static int numbers[4] = {1, 2, 3, NUMBER};
PUBLIC int *const NAME_table[] = {&numbers[3], &numbers[0], 0, &numbers[1], &numbers[2]};
int NAME_ready;
void module_init(void) { NAME_ready = 1; }
PUBLIC __attribute__((noinline)) int NAME_value(int x) { return *NAME_table[0] + NAME_ready + x; }
"""
MAIN = """
void nx_start(void) {
    int sum = main_value(1);
    CALLS
    SAYS
    __asm__ volatile("mov w0, %w0\\n svc #0x07" :: "r"(sum));
    __builtin_unreachable();
}
"""
SAY = """{
        register const char *text __asm__("x0") = "TEXT";
        register unsigned long size __asm__("x1") = sizeof "TEXT" - 1;
        __asm__ volatile("svc #0x27" : "+r"(text), "+r"(size) :: "memory");
    }"""
REST = "void nx_start(void) { }\n"
# The shape of an NVN driver: its procs' sorted names in one block, a table of their functions, what it answers.
DRIVER_PROCS = sorted(["DeviceGetInteger", "DeviceGetProcAddress",
                       *(f"{a}Proc{i}" for a in "AZ" for i in range(100, 220))])
DRIVER = """
static void other(void) { }
static void get_integer(const void *device, int what, int *value) {
    switch (what) {
    case 0: *value = MAJOR; return;
    case 1: *value = MINOR; return;
    case 2: *value = 5; return;
    case 3: *value = ((const int *)device)[1]; return;
    }
}
PUBLIC const char driver_names[] = "\\0" NAMES;
PUBLIC void *const driver_procs[] = {0, PROCS};
"""
TARGET = ["--target=aarch64-none-elf", "-march=armv8-a", "-O2", "-fPIC", "-ffreestanding", "-fno-stack-protector",
          "-fvisibility=hidden"]


def nso(elf, compress=False):
    """The NSO file of a module linked with SCRIPT."""
    phoff, = struct.unpack_from("<Q", elf, 32)
    size, count = struct.unpack_from("<HH", elf, 54)
    segments = []
    for i in range(count):
        kind, _, off, mem, _, stored, whole = struct.unpack_from("<IIQQQQQ", elf, phoff + i * size)
        if kind == 1:
            segments.append((elf[off:off + stored], mem, whole))
    header, body = bytearray(0x100), b""
    header[:4] = b"NSO0"
    struct.pack_into("<I", header, 0xC, 0x3F if compress else 0x38)
    for i, (data, mem, whole) in enumerate(segments):
        stored = lz4.block.compress(data, store_size=False) if compress else data
        struct.pack_into("<III", header, 0x10 + 16 * i, 0x100 + len(body), mem, len(data))
        struct.pack_into("<I", header, 0x60 + 4 * i, len(stored))
        header[0xA0 + 32 * i:0xC0 + 32 * i] = hashlib.sha256(data).digest()
        body += stored
    struct.pack_into("<I", header, 0x3C, whole - len(data))
    header[0x40:0x54] = hashlib.sha1(b"".join(d for d, _, _ in segments)).digest()
    return bytes(header) + body


def program(folder, modules, link=(), calls=(), compress=False, more={}, says=""):
    """An ExeFS in `folder`: main calls the *_value function of every module and of `calls`, and prints `says`.
    more: {module: C code}."""
    work = folder.parent / (folder.name + "-work")
    work.mkdir(parents=True)
    folder.mkdir()
    (work / "nx.ld").write_text(SCRIPT)
    (work / "start.S").write_text(START)
    clang, lld = build.tool("clang"), build.tool("ld.lld")
    subprocess.run([clang, *TARGET, "-c", work / "start.S", "-o", work / "start.o"], check=True)
    for i, name in enumerate(modules):
        text = MODULE.replace("NAME", name).replace("NUMBER", str(10 * i))
        if name == "main":
            others = [*modules[1:], *calls]
            text += "".join(f"int {m}_value(int);\n" for m in others)
            text += MAIN.replace("CALLS", " ".join(f"sum = {m}_value(sum);" for m in others)).replace(
                "SAYS", SAY.replace("TEXT", says) if says else "")
        else:
            text += REST
        text += more.get(name, "")
        (work / f"{name}.c").write_text(text)
        subprocess.run([clang, *TARGET, "-c", work / f"{name}.c", "-o", work / f"{name}.o"], check=True)
        subprocess.run([lld, "-shared", "-Bsymbolic", "-z", "max-page-size=0x1000", "-init=module_init",
                        *(link or ["--hash-style=sysv"]), "-T", work / "nx.ld", "-o", work / f"{name}.elf",
                        work / "start.o", work / f"{name}.o"], check=True)
        (folder / name).write_bytes(nso((work / f"{name}.elf").read_bytes(), compress))
    npdm = bytearray(0x80)
    npdm[:4] = b"META"
    npdm[0xE] = 44
    struct.pack_into("<I", npdm, 0x1C, 0x100000)
    npdm[0x20:0x24] = b"tiny"
    (folder / "main.npdm").write_bytes(npdm)
    return folder


def project(folder, files):
    """A project for the ExeFS `files`."""
    modules = "".join(f'{h.name} = "{h.build_id}"\n' for h in exefs.scan(files)[0])
    folder.mkdir()
    (folder / "game.toml").write_text(f'[game]\nid = "tiny"\n\n[paths]\nexefs = "{files}"\n\n[modules]\n{modules}\n'
                                      '[ps4]\ntitle_id = "NXJP00001"\n')
