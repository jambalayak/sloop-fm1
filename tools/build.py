#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
"""Build Felucca: the app, the update loader and an installable .fwsc package.

  tools/build.py [--release X.Y[-suffix]]

Outputs in build/: felucca.bin (app), loader/ota.bin (update loader),
felucca.fwsc (package). See BUILDING.md for the toolchain and the SDK.

The JieLi toolchain is Linux x86-64 only. JIELI_TOOLCHAIN points at it; on
macOS (or with JIELI_DOCKER=1) each tool runs in a linux/amd64 container.
"""
import argparse
import hashlib
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

SRC = Path(__file__).resolve().parents[1]
FW = SRC / "firmware"
OUT = SRC / "build"
GEN = OUT / "gen"
LDR = OUT / "loader"
sys.path.insert(0, str(SRC / "tools"))
import fm1pkg_make  # noqa: E402
import lz4blk  # noqa: E402

APP_XIP = 0x02000120                # app.bin offset 0 in the XIP map; the SPL jumps here
APP_SLOT = fm1pkg_make.APP_SLOT
LOADER_LOAD = 0x01C0A800
LOADER_NAME = b"usb_hid_ota.bin"    # the file name the SPL looks for
DOCKER_IMAGE = os.environ.get("JIELI_DOCKER_IMAGE", "debian:bookworm-slim")
CFLAGS = ["-Os", "-ffunction-sections", "-fdata-sections", "-fno-builtin", "-Wall", "-Wno-unused-function"]
# Plaits is C++ and uses the AC79 single-precision FPU. Opt-in until the
# HORATIO adapter is present and its flash/RAM budget is verified.
CXXFLAGS = ["-mcpu=r3", "-mfprev1", "-O2", "-std=gnu++11", "-DTEST",
            "-fno-math-errno", "-fno-exceptions", "-fno-rtti",
            "-fno-threadsafe-statics", "-fno-use-cxa-atexit", "-nostdinc++", "-include", "stdio.h",
            "-ffunction-sections", "-fdata-sections", "-Wall",
            "-Wno-unused-function", "-Wno-unused-variable",
            "-Ifirmware/cxx", "-Ifirmware/src", "-Ithird_party", "-Ithird_party/eurorack"]
LINE = re.compile(r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*\t(.*)$")

# SDK files of AC79NN_SDK_V1.2.1_2023-12-13 (the tested version)
SDK_SHA256 = {
    "uboot.boot": "4e3b4c220dc96641cb5a723f41e68ce41d5261ae9434bb33fbd7f2c59976ded4",
    "cfg_tool.bin": "276579954f076886a6a7694f65dc71c034a63a2c204b76749065c0ac7b010d1b",
    "cfg/eq_cfg_hw.bin": "41167491bffed4651750719c973d2758adeb9021a5670d02d6a53c85ed80ea7d",
}

PRODUCT = "FM-1_900"                # package identity; release builds are FM-1_9XY
VERSION = None                      # FELUCCA_VERSION for release builds (default: firmware/src/ui.c)


def toolchain():
    tc = os.environ.get("JIELI_TOOLCHAIN")
    if not tc or not (Path(tc) / "pi32v2" / "bin" / "clang").exists():
        raise SystemExit("JIELI_TOOLCHAIN must point at the JieLi Linux toolchain "
                         "(the directory with pi32v2/ and common/; see tools/get_toolchain.sh)")
    return Path(tc).resolve()


def use_docker():
    native = platform.system() == "Linux" and platform.machine() in ("x86_64", "AMD64")
    return os.environ.get("JIELI_DOCKER", "0" if native else "1") == "1"


LAST_ERR = ""                       # what the last failed toolchain call said (build_app: XIP overflowed)


def tc_path(rel):
    """A path inside the toolchain, including when tools run in Docker."""
    if use_docker():
        return "/opt/jieli/" + rel
    return str(toolchain() / rel)


def tc(tool, *args):
    """run a toolchain binary (pi32v2/bin/..., common/bin/...) with cwd SRC; paths relative to SRC"""
    rel = [str(Path(a).resolve().relative_to(SRC)) if isinstance(a, Path) else a for a in args]
    if tool == "cc":                # the toolchain's cc wrapper needs python3; call clang directly
        tool, rel = "pi32v2/bin/clang", ["-target", "pi32v2", *rel]
    if tool == "cxx":
        tool, rel = "pi32v2/bin/clang++", ["-target", "pi32v2", "-isystem",
                                         tc_path("pi32v2/include"), *rel]
    if use_docker():
        cmd = ["docker", "run", "--rm", "--platform", "linux/amd64", "-v", f"{SRC}:/work",
               "-v", f"{toolchain()}:/opt/jieli:ro", "-w", "/work", DOCKER_IMAGE, f"/opt/jieli/{tool}", *rel]
    else:
        cmd = [str(toolchain() / tool), *rel]
    r = subprocess.run(cmd, cwd=SRC, capture_output=True, text=True)
    if r.returncode:
        global LAST_ERR
        LAST_ERR = r.stdout + r.stderr
        sys.stderr.write(LAST_ERR)
        # Preserve useful linker diagnostics when a section overflows. The
        # map is especially important for the HORATIO POOL budget: it shows
        # which input objects contribute bytes to the output section.
        map_path = OUT / "felucca.map"
        if tool.endswith("/ld"):
            if map_path.exists():
                map_text = map_path.read_text(errors="replace")
                pool_lines = [line for line in map_text.splitlines()
                              if ".pool" in line or "POOL" in line]
                if pool_lines:
                    sys.stderr.write("\nPOOL linker map entries:\n")
                    sys.stderr.write("\n".join(pool_lines) + "\n")
            # Some JieLi linker builds do not leave a map when a region overflows.
            # In that case inspect the input objects directly; felucca.o contains
            # the amalgamated C sources and build/cxx holds the Plaits objects.
            objdump = "common/bin/objdump"
            objects = [OUT / "felucca.o", *sorted((OUT / "cxx").glob("*.o"))]
            for obj in objects:
                if not obj.exists():
                    continue
                try:
                    headers = tc(objdump, "-h", obj)
                    sections = []
                    for line in headers.splitlines():
                        m = re.match(r"^\s*\d+\s+(\.(?:pool|data|bss|lowram)\S*)\s+([0-9a-fA-F]+)\b", line)
                        if m and int(m.group(2), 16):
                            sections.append((m.group(1), int(m.group(2), 16)))
                    if sections:
                        sys.stderr.write("\nRAM input sections in " + str(obj.relative_to(SRC)) + ":\n")
                        for name, size in sections:
                            sys.stderr.write(f"  {name}: {size} B\n")
                        symbols = tc(objdump, "-t", obj)
                        ram_symbols = [line for line in symbols.splitlines()
                                       if re.search(r"\s\.(?:pool|data|bss|lowram)\S*\s", line)]
                        if ram_symbols:
                            sys.stderr.write("  RAM symbols:\n" + "\n".join(ram_symbols) + "\n")
                except (SystemExit, OSError):
                    pass
        raise SystemExit(f"build: {tool} failed")
    if r.stderr.strip():
        sys.stderr.write(r.stderr)
    return r.stdout


def tc_all(*cmds):
    if not cmds:
        return []
    with ThreadPoolExecutor(min(len(cmds), int(os.environ.get("JOBS", "8")))) as ex:
        return list(ex.map(lambda c: tc(*c), cmds))

def build_cxx(probe=False):
    """Compile Plaits/stmlib only for the opt-in HORATIO Plaits build."""
    if os.environ.get("HORATIO_PLAITS", "0") != "1":
        return []
    eurorack = SRC / "third_party" / "eurorack"
    if not (eurorack / "plaits" / "dsp" / "voice.h").exists():
        raise SystemExit("HORATIO_PLAITS=1 but third_party/eurorack is missing; initialise submodules")
    patch = subprocess.run([sys.executable, str(SRC / "tools" / "patch_plaits.py")],
                           cwd=SRC, capture_output=True, text=True)
    if patch.returncode:
        raise SystemExit(patch.stdout + patch.stderr)
    if patch.stdout:
        print(patch.stdout.strip())
    stmlib = SRC / "third_party" / "stmlib"
    if not (stmlib / "stmlib.h").exists():
        raise SystemExit("HORATIO Plaits stmlib dependency is missing")
    # Only compile synthesis DSP, never the upstream STM32 drivers or bootloader.
    sources = [*sorted((eurorack / "plaits" / "dsp").rglob("*.cc")),
               eurorack / "plaits" / "resources.cc",
               stmlib / "dsp" / "units.cc",
               stmlib / "utils" / "random.cc",
               FW / "cxx" / "runtime.cc",
               FW / "cxx" / "horatio_plaits.cc",
               FW / "cxx" / "horatio_beads_granular.cc"]
    if probe:
        sources.append(FW / "cxx" / "horatio_probe.cc")
    objdir = OUT / "cxx"
    objdir.mkdir(parents=True, exist_ok=True)
    objects, commands = [], []
    for source in sources:
        name = str(source.relative_to(SRC)).replace("/", "_").replace(".cc", "")
        obj, dep = objdir / (name + ".o"), objdir / (name + ".d")
        objects.append(obj)
        if not obj.exists() or not dep.exists() or source.stat().st_mtime > obj.stat().st_mtime:
            commands.append(("cxx", *CXXFLAGS, "-MMD", "-MF", dep, "-c", source, "-o", obj))
    if commands:
        print("c++: compiling " + str(len(commands)) + " of " + str(len(objects)) + " Plaits/stmlib files")
        tc_all(*commands)
    if probe:
        probe_obj = objdir / "firmware_cxx_horatio_probe.o"
        symbols = tc("common/bin/objdump", "-t", probe_obj)
        for line in symbols.splitlines():
            if "horatio_probe_" in line:
                print("Plaits memory probe: " + line.strip())
    return objects



def generate():
    """generated headers (fonts, icons, tables, samples)"""
    GEN.mkdir(parents=True, exist_ok=True)
    tools = SRC / "tools"
    cmds = [[tools / "gen_font.py", GEN / "felucca_font.h"],
            [tools / "gen_icons.py", GEN / "felucca_icons.h"],
            [tools / "gen_tables.py", GEN / "felucca_tables.h"],
            [tools / "gen_samples.py", GEN / "felucca_samples.h"],
            [tools / "gen_fm6_patches.py", GEN / "felucca_fm6.h"],
            [tools / "gen_logo.py", GEN / "sloop_logo.h"]]
    # HORATIO excludes the drum runtime at compile time, so it must not
    # spend build time generating the synthesised drum-kit header either.
    # SLOOP keeps the original generated kits and build path unchanged.
    if os.environ.get("HORATIO_PLAITS", "0") != "1":
        cmds.append([tools / "gen_drumkits.py", GEN / "felucca_drumkits.h"])
    procs = [subprocess.Popen([sys.executable, *map(str, c)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True) for c in cmds]
    failed = []
    for c, p in zip(cmds, procs):
        sys.stdout.write(p.communicate()[0])
        if p.returncode:
            failed.append(c[0].name)
    if failed:
        raise SystemExit(f"build: {', '.join(failed)} failed")


# ---- update loader

def crc16(d, c=0):
    for b in d:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) if c & 0x8000 else c << 1
        c &= 0xFFFF
    return c


def ldr_head(dcrc, a, b, attr, name):
    body = struct.pack("<HIIBBH16s", dcrc, a, b, attr, 0, 0, name)
    return struct.pack("<H", crc16(body)) + body


def ldr_wrap(image):
    """ota.bin = outer JLFS head (32 B) + inner head (32 B, load address) +
    blocks [clen u32][dlen u32][LZ4 block], dlen 4096 except the last"""
    blocks = bytearray()
    for i in range(0, len(image), 4096):
        raw = image[i:i + 4096]
        c = lz4blk.compress(raw)
        if len(c) > 4096 or lz4blk.decompress(c) != raw:
            raise SystemExit(f"loader: block {i // 4096} does not compress below 4096 B")
        blocks += struct.pack("<II", len(c), len(raw)) + c
    inner = ldr_head(crc16(image), len(image), LOADER_LOAD, 0, LOADER_NAME)
    body = inner + bytes(blocks)
    return ldr_head(crc16(body), 0x20, len(body), 0x41, LOADER_NAME) + body


def build_loader():
    LDR.mkdir(parents=True, exist_ok=True)
    src = FW / "loader"
    flags = [*CFLAGS, "-Ifirmware/hal", "-Ifirmware/src"]
    tc_all(("cc", "-c", src / "crt0_ldr.S", "-o", LDR / "crt0_ldr.o"),
           ("cc", *flags, "-c", src / "loader.c", "-o", LDR / "loader.o"))
    elf = LDR / "loader.elf"
    tc("pi32v2/bin/ld", "--gc-sections", "-e", "_start", "-T", src / "loader.ld",
       LDR / "crt0_ldr.o", LDR / "loader.o", "-o", elf)
    _, dis, hdr, syms = tc_all(("common/bin/objcopy", "-O", "binary", "-j", ".text", elf, LDR / "loader.bin"),
                               ("common/bin/objdump", "-d", elf),
                               ("common/bin/objdump", "-h", elf),
                               ("common/bin/objdump", "-t", elf))
    (LDR / "loader.dis").write_text(dis)
    for ln in hdr.splitlines():     # the loader rewrites the flash: nothing may run from XIP
        p = ln.split()
        if len(p) > 4 and p[1].startswith(".") and int(p[3], 16) >= 0x02000000 and int(p[2], 16):
            raise SystemExit(f"loader: section {p[1]} at {p[3]} is outside RAM")
    image = (LDR / "loader.bin").read_bytes()
    if not image or len(image) > 0x14000:
        raise SystemExit("loader: image empty or too big")
    ota = ldr_wrap(image)
    (LDR / "ota.bin").write_bytes(ota)
    bss = [int(ln.split()[0], 16) for ln in syms.splitlines() if ln.rstrip().endswith("_bss_end")]
    print(f"loader: image {len(image)} B at {LOADER_LOAD:#x}" + (f", bss end {bss[0]:#x}" if bss else ""))
    print(f"loader: ota.bin {len(ota)} B")
    return ota


# ---- app

def build_app():
    flags = [*CFLAGS, "-Ifirmware/hal", "-Ifirmware/src", "-Ibuild/gen"]
    for flag in ("FELUCCA_FLASH", "FELUCCA_OTA", "FELUCCA_OTA_DRYRUN", "FELUCCA_CDC", "FELUCCA_UART",
                 "FELUCCA_ICONS", "FELUCCA_SLICE", "FELUCCA_CPU1", "FELUCCA_LOGO_TEXT", "HORATIO_PLAITS"):
        v = os.environ.get(flag)    # unset: the default in firmware/src/felucca.c
        if v in ("0", "1"):
            flags.append(f"-D{flag}={v}")
    flags.append(f'-DFELUCCA_ID="{PRODUCT}"')
    if VERSION:
        flags.append(f'-DFELUCCA_VERSION="{VERSION}"')
    tc_all(("cc", "-c", FW / "crt0.S", "-o", OUT / "crt0.o"),
           ("cc", "-c", FW / "hal" / "fm1_vec.S", "-o", OUT / "fm1_vec.o"),
           ("cc", "-c", FW / "hal" / "fm1_isr.S", "-o", OUT / "fm1_isr.o"),
           ("cc", "-c", FW / "hal" / "fm1_cpu1.S", "-o", OUT / "fm1_cpu1.o"),
           ("cc", *flags, "-c", FW / "src" / "felucca.c", "-o", OUT / "felucca.o"))
    cxx_objs = build_cxx()
    elf = OUT / "felucca.elf"
    link = ["pi32v2/bin/ld", *(["--gc-sections"] if cxx_objs else []),
            "--print-memory-usage", "-Map=build/felucca.map", "-T", FW / "app.ld", OUT / "crt0.o", OUT / "fm1_vec.o", OUT / "fm1_isr.o",
            OUT / "fm1_cpu1.o", OUT / "felucca.o", *cxx_objs]
    if cxx_objs:
        link += ["--start-group", tc_path("pi32v2/lib/r3/libm.a"),
                 tc_path("pi32v2/lib/r3/libcompiler_rt.a"), "--end-group"]
    link += ["-o", elf]
    tc(*link)
    # Preserve provenance for suspicious generated-code addresses in CI diagnostics.
    map_path = OUT / "felucca.map"
    print(f"link-map diagnostic: {map_path} exists={map_path.exists()}")
    if map_path.exists():
        map_lines = map_path.read_text(errors="replace").splitlines()
        matches = [i for i, line in enumerate(map_lines)
                   if ".GJTIE477_2_2_" in line or "02023e62" in line.lower()
                   or "2023e62" in line.lower()]
        if matches:
            print("link-map context for HORATIO ROM diagnostic:")
            for i in matches[:3]:
                print("\\n".join(map_lines[max(0, i - 8):min(len(map_lines), i + 12)]))
        else:
            print("link-map relevant lines:")
            relevant = [line for line in map_lines
                        if ".text" in line or "felucca.o" in line or "horatio" in line.lower()]
            print("\\n".join(relevant[:80]))
    for sect in ("text.bin", "data.bin", "ramtext.bin", "c1text.bin"):
        (OUT / sect).unlink(missing_ok=True)
    *_, syms, dis, rt = tc_all(("common/bin/objcopy", "-O", "binary", "-j", ".text", elf, OUT / "text.bin"),
                               ("common/bin/objcopy", "-O", "binary", "-j", ".data", elf, OUT / "data.bin"),
                               ("common/bin/objcopy", "-O", "binary", "-j", ".ram_text", elf, OUT / "ramtext.bin"),
                               ("common/bin/objcopy", "-O", "binary", "-j", ".c1_text", elf, OUT / "c1text.bin"),
                               ("common/bin/objdump", "-t", elf),
                               ("common/bin/objdump", "-d", elf),
                               ("common/bin/objdump", "-d", "-j", ".ram_text", elf))
    (OUT / "felucca.dis").write_text(dis)

    def symv(name):
        return int(re.search(r"^([0-9a-f]+) .*\s" + name + r"$", syms, re.M).group(1), 16)
    img = bytearray((OUT / "text.bin").read_bytes())
    # .ram_text, .c1_text (the second core's loop) and .data follow .text at their load addresses, in
    # that order; main.c copies them by words at boot
    for sect, lname in (("ramtext.bin", "_rt_load"), ("c1text.bin", "_c1_load"), ("data.bin", "_data_load")):
        load = symv(lname)
        if load % 4:
            raise SystemExit(f"{lname} {load:#x} is not word aligned")
        blob = (OUT / sect).read_bytes() if (OUT / sect).exists() else b""
        if blob:
            if load - APP_XIP < len(img):
                raise SystemExit(f"{lname} overlaps the image")
            img += b"\xff" * (load - APP_XIP - len(img))
            img += blob
    img += b"\xff" * (-len(img) % 4)
    (OUT / "felucca.bin").write_bytes(img)
    return bytes(img), syms, dis, rt


def check(img, syms, dis, rt):
    errors, notes = [], []
    m = re.search(r"^([0-9a-f]+) .*\s_start$", syms, re.M)
    if not m or int(m.group(1), 16) != APP_XIP:
        errors.append(f"_start is not at {APP_XIP:#x}")
    if img[:4] != bytes.fromhex("04818000"):
        errors.append(f"image starts with {img[:4].hex()}, not the entry stub")
    rt_calls = [ln for ln in rt.splitlines() if re.search(r"\bcall\b", ln)]
    if rt_calls:                    # RAM code runs with the flash off: no calls into XIP
        errors.append(f".ram_text contains calls: {rt_calls[:3]}")
    else:
        notes.append(f".ram_text: {len([ln for ln in rt.splitlines() if LINE.match(ln)])} insns, no calls")
    mc1 = [re.search(r"^([0-9a-f]+) .*\s" + n + r"$", syms, re.M) for n in ("_c1_start", "_c1_end")]
    if all(mc1):
        notes.append(f".c1_text: {int(mc1[1].group(1), 16) - int(mc1[0].group(1), 16)} B, the second core's loop in RAM")
    dis_lines = dis.splitlines()
    for i, ln in enumerate(dis_lines):     # nothing may call or load an address in the chip ROM
        mm = LINE.match(ln)
        if not mm:
            continue
        for v in re.findall(r"= (-?\d+) <|call -?\d+ <[^:>]*: ([0-9a-f]+) >", mm.group(3)):
            val = (int(v[0]) & 0xFFFFFFFF) if v[0] else int(v[1], 16) & 0xFFFFFFFF
            if 0xFFC00000 <= val < 0xFFD00000:
                # A ROM-window bit pattern is not a ROM reference when the
                # immediately following instruction consumes the loaded
                # register as an arithmetic divisor. Keep checking calls and
                # every other use conservatively.
                if v[0]:
                    dst = re.search(r"\b(r[0-9]+)\s*=\s*-?\d+\s*<", mm.group(3))
                    if dst:
                        # Some generated loops schedule unrelated branches
                        # between the constant load and its first use. Follow
                        # the destination until it is read or overwritten.
                        for later in dis_lines[i + 1:i + 32]:
                            use = LINE.match(later)
                            if not use or not re.search(r"\b" + re.escape(dst.group(1)) + r"\b", use.group(3)):
                                continue
                            if re.match(r"\s*" + re.escape(dst.group(1)) + r"\s*=", use.group(3)):
                                break
                            if re.search(r"/\s*" + re.escape(dst.group(1)) + r"\b", use.group(3)):
                                continue_rom_constant = True
                            else:
                                continue_rom_constant = False
                            break
                        else:
                            continue_rom_constant = False
                        if continue_rom_constant:
                            continue
                insn_addr = int(mm.group(1), 16)
                symbols = []
                for symbol_line in syms.splitlines():
                    fields = symbol_line.split()
                    if len(fields) < 3 or not re.fullmatch(r"[0-9a-fA-F]+", fields[0]):
                        continue
                    section = next((field for field in fields[1:] if field == ".text" or field.startswith(".text.")), None)
                    if section:
                        addr = int(fields[0], 16)
                        if addr <= insn_addr:
                            symbols.append((addr, fields[-1]))
                owner = max(symbols, default=(0, "<unknown symbol>"))
                context = " | ".join(x.strip() for x in dis_lines[max(0, i - 20):i + 101])
                sample = " || ".join(x.strip() for x in syms.splitlines() if ".text" in x)[:700]
                errors.append(f"reference to ROM address {val:#010x} at {insn_addr:#x}, nearest .text symbol {owner[1]} ({owner[0]:#x}); .text symbol entries: {len(symbols)}; sample: {sample}; instruction: {context}")
    if len(img) > APP_SLOT:
        errors.append(f"image {len(img)} B exceeds the app slot")

    def sym(name):
        mm = re.search(r"^([0-9a-f]+) .*\s" + name + r"$", syms, re.M)
        return int(mm.group(1), 16) if mm else 0
    bss = sym("_bss_end") - 0x01C08000
    pool = sym("_pool_end") - sym("_pool_start")
    lowram = sym("_lr_end") - sym("_lr_start")    # the SRAM below the RAM region (app.ld .lowram), up to 0x01C07F00
    notes.append(f"image {len(img)} B; RAM .data+.bss {bss} B of 98304; lowram {lowram} B of "
                 f"{0x01C07F00 - sym('_lr_start')}; pool {pool} B of {0x54000}")
    if bss > 96 * 1024:
        errors.append("RAM region overflow")
    if 0x54000 - pool < 8192:                     # keep >= 8 KiB of the pool spare
        errors.append(f"pool headroom {0x54000 - pool} B < 8192 B")
    return errors, notes


# Every hardware register access lives in hal/. In src/ and loader/ (comments stripped):
#  - no volatile pointer cast, except of a C object's address (`*(volatile T *)&x`: a read-once
#    of a RAM flag shared with an ISR, e.g. usb.c ota_wire_send);
#  - no literal in a register or reserved window (core SFRs 0x10000-0x13FFF, SFC 0x40000-0x43FFF,
#    GPIO/IOMAP 0x50000-0x51FFF, CPU 0x1EE0000-0x1EEFFFF, RAM top 0x01C7F000- (boot info,
#    mailbox, vectors), XIP 0x02000000-0x020FFFFF);
#  - no inline asm, except the empty compiler barrier RING_PUBLISH() (emits no instruction);
#  - no HAL register macro (a hal/ #define that is, or expands to, a volatile access).
# Linker symbols (_bss_start[], _rt_load[], ...) are plain C objects and pass.
MMIO_LIT = re.compile(r"\b0x0*(1[0-3][0-9a-f]{3}|4[0-3][0-9a-f]{3}|5[01][0-9a-f]{3}|1ee[0-9a-f]{4}|"
                      r"1c7f[0-9a-f]{3}|20[0-9a-f]{5})u?l?\b", re.I)
MMIO_CAST = re.compile(r"\(\s*(?:const\s+)?volatile\b[^()]*\*\s*\)(?!\s*&)")
MMIO_ASM = re.compile(r"\b(?:__asm__|asm)\b(?!\s+volatile\s*\(\s*\"\"\s*:::\s*\"memory\"\s*\))")


def mmio_check():
    def strip(s):
        s = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), s, flags=re.S)
        return re.sub(r"//[^\n]*", "", s)
    defs = {}
    for h in sorted((FW / "hal").glob("*.h")):
        for m in re.finditer(r"^#define\s+(\w+)(?:\([^)]*\))?\s+(.*)$", strip(h.read_text()), re.M):
            defs[m.group(1)] = m.group(2)
    regs = {n for n, b in defs.items() if re.search(r"\bvolatile\b", b)}
    while True:                                   # macros built on register macros (FM1_WR_LIMIT_H -> FM1_X2)
        more = {n for n, b in defs.items() if n not in regs and set(re.findall(r"\w+", b)) & regs}
        if not more:
            break
        regs |= more
    errors = []
    for f in sorted([*(FW / "src").glob("*.[ch]"), *(FW / "loader").glob("*.c")]):
        for no, ln in enumerate(strip(f.read_text()).splitlines(), 1):
            where = f"{f.relative_to(FW)}:{no}"
            for rx, what in ((MMIO_LIT, "register/window address"), (MMIO_CAST, "volatile pointer cast"),
                             (MMIO_ASM, "inline asm")):
                m = rx.search(ln)
                if m:
                    errors.append(f"{where}: {what} outside hal/ ({m.group(0).strip()}); add a hal/ helper")
            used = set(re.findall(r"\b[A-Z_][A-Z0-9_]*\b", ln)) & regs
            if used:
                errors.append(f"{where}: HAL register macro {sorted(used)[0]} outside hal/; use a hal/ helper")
    return errors


def main():
    global PRODUCT, VERSION
    ap = argparse.ArgumentParser()
    ap.add_argument("--release", metavar="X.Y", help="release build: identity FM-1_9XY, version string X.Y")
    ap.add_argument("--sdk", type=Path, help="JieLi AC79 SDK checkout (default: $AC79_SDK)")
    ap.add_argument("--check-plaits-cxx", action="store_true",
                    help="compile the pinned Plaits/stmlib C++ sources only; do not build a firmware image")
    a = ap.parse_args()
    name = "felucca.fwsc"
    if a.release:                   # one digit each: the identity has room for two
        m = re.fullmatch(r"(\d)\.(\d)(-[A-Za-z0-9]+)?", a.release)
        if not m:
            raise SystemExit(f"--release {a.release}: use X.Y or X.Y-suffix, one digit each")
        PRODUCT = "FM-1_9" + m[1] + m[2]
        VERSION = a.release.upper() if "BETA" in a.release.upper() else a.release.upper() + " BETA"
        name = f"felucca-{a.release}.fwsc"
    fm1pkg_make.SDK = a.sdk
    for rel, sha in SDK_SHA256.items():          # fail early without the SDK
        if hashlib.sha256(fm1pkg_make.sdk_file(rel)).hexdigest() != sha:
            print(f"warning: SDK {rel} differs from AC79NN_SDK_V1.2.1; the package will not match the reference")
    OUT.mkdir(parents=True, exist_ok=True)
    if a.check_plaits_cxx:
        os.environ["HORATIO_PLAITS"] = "1"
        objects = build_cxx(probe=True)
        print("Plaits C++ compile check passed: " + str(len(objects)) + " object files")
        return 0
    with ThreadPoolExecutor(2) as ex:
        gen, ldr = ex.submit(generate), ex.submit(build_loader)
        gen.result()
        ota = ldr.result()
    try:
        img, syms, dis, rt = build_app()
    except SystemExit:
        # (2.7) the flash is full: the boot logo as text ("S" and "LOOP" in the tracks' colours, splash.c) gives 4.6 KB
        if ("overflow" not in LAST_ERR or os.environ.get("FELUCCA_LOGO_TEXT") == "1"
                or os.environ.get("HORATIO_PLAITS") == "1"):
            raise
        print("build: the flash is full: building again with the boot logo as text (FELUCCA_LOGO_TEXT=1, 4.6 KB less)")
        os.environ["FELUCCA_LOGO_TEXT"] = "1"
        img, syms, dis, rt = build_app()
    errors, notes = check(img, syms, dis, rt)
    hal_err = mmio_check()
    errors += hal_err
    if not hal_err:
        notes.append("register access: hal/ only (src/, loader/ clean)")
    for n in notes:
        print("  ok   ", n)
    for e in errors:
        print("  FAIL ", e)
    if errors:
        raise SystemExit("build: checks failed")
    pkg = fm1pkg_make.ufw(fm1pkg_make.flash_image(img, fm1pkg_make.KEY), ota, PRODUCT)
    (OUT / name).write_bytes(pkg)
    att = SRC / "assets" / "samples-cc0" / "ATTRIBUTION.txt"
    if att.exists():
        shutil.copy(att, OUT / "ATTRIBUTION.txt")
    print(f"app      {OUT / 'felucca.bin'}  {len(img)} B")
    print(f"loader   {LDR / 'ota.bin'}  {len(ota)} B")
    print(f"package  {OUT / name}  {len(pkg)} B, identity {PRODUCT}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
