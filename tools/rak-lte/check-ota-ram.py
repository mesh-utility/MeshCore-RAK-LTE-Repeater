#!/usr/bin/env python3
"""Fail if OTA RAM code can touch app flash.

Looks at ota_ram_* symbols in firmware.elf. Every one must live in RAM
(0x20000000..0x20040000). Branch/bl/blx targets and literal-pool words inside
those functions must not point at the app image 0x00026000..0x000ED000.
The constants 0x26000 and 0xFF000 are whitelisted. g_ota_persist must sit in
the 32-byte PERSISTENT_RAM window at 0x20006000.

Uses arm-none-eabi-nm / objdump from the PlatformIO GCC toolchain.
Python 3 stdlib only. Instruction encodings are not treated as addresses;
only branch targets, pc-relative ldr pools, .word lines, and movw/movt pairs.
"""

import glob
import os
import re
import struct
import subprocess
import sys

APP_LO = 0x00026000
APP_HI = 0x000ED000  # exclusive
RAM_LO = 0x20000000
RAM_HI = 0x20040000
PERSIST_LO = 0x20006000
PERSIST_HI = 0x20006020
WHITELIST = {0x00026000, 0x000FF000}

BRANCH_RE = re.compile(
    r"^\s*([0-9a-f]+):\s+[0-9a-f ]+\s+"
    r"(?:b(?:eq|ne|cs|cc|hs|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?|bl|blx|cbz|cbnz)"
    r"(?:\.w|\.n)?\s+([0-9a-f]+)\b",
    re.I,
)
LDR_RE = re.compile(
    r"^\s*([0-9a-f]+):\s+[0-9a-f ]+\s+ldr(?:\.w)?\s+r\d+\s*,\s*\[pc\s*,\s*#(-?0x[0-9a-f]+|-?\d+)\]"
    r"(?:\s*;\s*\(([0-9a-f]+))?",
    re.I,
)
WORD_RE = re.compile(r"^\s*[0-9a-f]+:\s+[0-9a-f ]+\s+\.word\s+0x([0-9a-f]+)", re.I)
MOVW_RE = re.compile(r"\bmovw\s+(r\d+)\s*,\s*#(-?0x[0-9a-f]+|-?\d+)", re.I)
MOVT_RE = re.compile(r"\bmovt\s+(r\d+)\s*,\s*#(-?0x[0-9a-f]+|-?\d+)", re.I)
NM_RE = re.compile(r"^([0-9a-f]+)\s+(?:([0-9a-f]+)\s+)?([A-Za-z])\s+(\S+)\s*$")


def die(msg):
    print("check-ota-ram: FAIL: " + msg, file=sys.stderr)
    sys.exit(1)


def toolchain_bin():
    roots = sorted(glob.glob(os.path.expanduser("~/.platformio/packages/toolchain-gccarmnoneeabi*/bin")))
    if not roots:
        die("no ~/.platformio/packages/toolchain-gccarmnoneeabi*/bin")
    best = None
    best_ver = ()
    for root in roots:
        gcc = os.path.join(root, "arm-none-eabi-gcc")
        if not os.path.isfile(gcc):
            continue
        proc = subprocess.run([gcc, "-dumpversion"], check=False, capture_output=True, text=True)
        parts = []
        for piece in (proc.stdout or "").strip().split("."):
            if piece.isdigit():
                parts.append(int(piece))
            else:
                break
        ver = tuple(parts)
        if best is None or ver > best_ver:
            best = root
            best_ver = ver
    if best is None:
        die("no arm-none-eabi-gcc under the PlatformIO toolchain")
    return best


def default_elf():
    here = os.path.dirname(os.path.abspath(__file__))
    names = [
        os.path.join(os.getcwd(), "mc/.pio/build/RAK_4631_repeater_lte/firmware.elf"),
        os.path.join(os.getcwd(), ".pio/build/RAK_4631_repeater_lte/firmware.elf"),
        os.path.join(here, "..", "mc", ".pio", "build", "RAK_4631_repeater_lte", "firmware.elf"),
        os.path.join(here, "..", "..", ".pio", "build", "RAK_4631_repeater_lte", "firmware.elf"),
    ]
    for n in names:
        if os.path.isfile(n):
            return os.path.abspath(n)
    die("firmware.elf not found; pass the path")


def parse_nm(text):
    syms = []
    for line in text.splitlines():
        m = NM_RE.match(line.strip())
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(2), 16) if m.group(2) else 0
        syms.append((addr, size, m.group(3), m.group(4)))
    return syms


def elf_sections(path):
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 1:
        die("not an ELF32: " + path)
    e_shoff = struct.unpack_from("<I", data, 32)[0]
    e_shentsize = struct.unpack_from("<H", data, 46)[0]
    e_shnum = struct.unpack_from("<H", data, 48)[0]
    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_addr, sh_offset, sh_size = struct.unpack_from("<III", data, off + 12)
        if sh_size:
            sections.append((sh_addr, sh_offset, sh_size))
    return data, sections


def read_word(data, sections, vma):
    for addr, off, size in sections:
        if addr <= vma and vma + 4 <= addr + size:
            file_off = off + (vma - addr)
            if file_off + 4 <= len(data):
                return struct.unpack_from("<I", data, file_off)[0]
    return None


def parse_imm(text):
    text = text.strip().lower()
    if text.startswith("-"):
        return -parse_imm(text[1:])
    if text.startswith("0x"):
        return int(text, 16)
    return int(text, 10)


def forbidden(value):
    if value in WHITELIST:
        return False
    return APP_LO <= value < APP_HI


def check_value(where, value, fails):
    if forbidden(value):
        fails.append("%s -> 0x%08x (inside app flash)" % (where, value))


def thumb_pool(addr, imm):
    # Thumb literal LDR: address = Align(PC, 4) + imm, PC = instruction + 4.
    return ((addr + 4) & ~3) + imm


def scan_function(objdump, elf, elf_data, sections, name, addr, size, fails):
    if size <= 0:
        fails.append("%s has no size" % name)
        return 0
    proc = subprocess.run(
        [
            objdump,
            "-D",
            "-Mforce-thumb",
            "--start-address=0x%x" % addr,
            "--stop-address=0x%x" % (addr + size),
            elf,
        ],
        check=False,
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        fails.append("objdump %s: %s" % (name, proc.stderr.strip()[:200]))
        return 0
    lows = {}
    checked = 0
    for line in proc.stdout.splitlines():
        bm = BRANCH_RE.match(line)
        if bm:
            target = int(bm.group(2), 16)
            # Register-form blx has no immediate; the regex requires hex.
            check_value("%s branch @ %s" % (name, bm.group(1)), target, fails)
            checked += 1
        lm = LDR_RE.search(line)
        if lm:
            iaddr = int(lm.group(1), 16)
            imm = parse_imm(lm.group(2))
            pool = thumb_pool(iaddr, imm)
            comment = int(lm.group(3), 16) if lm.group(3) else None
            # A comment within 1 KB is the pool slot. A far comment is the
            # resolved value of the word (objdump prints the symbol address).
            if comment is not None and abs(comment - iaddr) > 0x400:
                check_value("%s ldr comment @ %s" % (name, lm.group(1)), comment, fails)
                checked += 1
            word = read_word(elf_data, sections, pool)
            if word is None and comment is not None and abs(comment - iaddr) <= 0x400:
                word = read_word(elf_data, sections, comment)
            if word is None:
                fails.append("%s ldr pool unreadable @ 0x%x" % (name, pool))
            else:
                check_value("%s literal @ %s" % (name, lm.group(1)), word, fails)
                checked += 1
        wm = WORD_RE.match(line)
        if wm:
            check_value("%s .word" % name, int(wm.group(1), 16), fails)
            checked += 1
        mw = MOVW_RE.search(line)
        if mw:
            lows[mw.group(1).lower()] = parse_imm(mw.group(2)) & 0xFFFF
        mt = MOVT_RE.search(line)
        if mt:
            reg = mt.group(1).lower()
            hi = parse_imm(mt.group(2)) & 0xFFFF
            lo = lows.get(reg, 0)
            check_value("%s movt %s" % (name, reg), (hi << 16) | lo, fails)
            checked += 1
    return checked


def main():
    elf = sys.argv[1] if len(sys.argv) > 1 else default_elf()
    if not os.path.isfile(elf):
        die("no such file: " + elf)
    bindir = toolchain_bin()
    nm = os.path.join(bindir, "arm-none-eabi-nm")
    objdump = os.path.join(bindir, "arm-none-eabi-objdump")
    if not os.path.isfile(nm) or not os.path.isfile(objdump):
        die("nm/objdump missing in " + bindir)

    proc = subprocess.run([nm, "-S", elf], check=False, capture_output=True, text=True)
    if proc.returncode != 0:
        die("nm failed: " + proc.stderr.strip()[:300])
    syms = parse_nm(proc.stdout)
    ram_fns = [(a, s, n) for a, s, _t, n in syms if n.startswith("ota_ram_")]
    if not ram_fns:
        die("no ota_ram_* symbols in " + elf)

    fails = []
    for addr, size, name in ram_fns:
        if not (RAM_LO <= addr < RAM_HI):
            fails.append("%s at 0x%08x is not in RAM" % (name, addr))
        elif addr + max(size, 1) > RAM_HI:
            fails.append("%s extends past RAM" % name)

    persist = [s for s in syms if s[3] == "g_ota_persist"]
    if not persist:
        fails.append("g_ota_persist missing")
    else:
        addr, size, _t, _n = persist[0]
        end = addr + (size or 16)
        if not (PERSIST_LO <= addr < PERSIST_HI) or end > PERSIST_HI:
            fails.append("g_ota_persist at 0x%08x size %d is outside 0x20006000..0x20006020" % (addr, size))

    elf_data, sections = elf_sections(elf)
    checked = 0
    for addr, size, name in ram_fns:
        if RAM_LO <= addr < RAM_HI and size > 0:
            checked += scan_function(objdump, elf, elf_data, sections, name, addr, size, fails)

    if fails:
        for f in fails:
            print("check-ota-ram: FAIL: " + f, file=sys.stderr)
        sys.exit(1)
    print(
        "check-ota-ram: OK %d ram functions, %d branch/literal checks, persist 0x%08x (%s)"
        % (len(ram_fns), checked, persist[0][0], elf)
    )


if __name__ == "__main__":
    main()
