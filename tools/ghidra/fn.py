#!/usr/bin/env python3
"""Quick queries over the Ghidra export of the BLACK image.

Needs out/ghidra/decomp/all.c (tools/ghidra/export_all.sh) and
out/ghidra/black.exe (the PE made by xbe2pe.py; VA = file offset + 0x10000).

  tools/ghidra/fn.py f 0x001E4530 0x001CE1F0   # pseudo-C (with callers/callees)
  tools/ghidra/fn.py head 0x001E4530           # only the header lines
  tools/ghidra/fn.py grep '0x2d0d64' [-c]      # functions whose text matches (-c: count only)
  tools/ghidra/fn.py dw 0x0028EB34 16          # dwords of the image (vtables, tables)
  tools/ghidra/fn.py str 0x0029D9C0            # a C string of the image
  tools/ghidra/fn.py owner 0x001F126F          # which function contains an address
"""
import bisect
import os
import re
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
ALL = os.path.join(ROOT, "out/ghidra/decomp/all.c")
EXE = os.path.join(ROOT, "out/ghidra/black.exe")
BASE = 0x10000

_funcs = None


def funcs():
    global _funcs
    if _funcs is None:
        text = open(ALL, encoding="utf-8", errors="replace").read()
        parts = re.split(r"(?m)^(?=//==== )", text)
        _funcs = {}
        for p in parts:
            m = re.match(r"//==== (\S+) ([0-9a-fA-F]+) size=(\d+)", p)
            if m:
                _funcs[int(m.group(2), 16)] = (m.group(1), int(m.group(3)), p)
    return _funcs


def owner(addr):
    f = funcs()
    keys = sorted(f)
    i = bisect.bisect_right(keys, addr) - 1
    if i < 0:
        return None
    start = keys[i]
    name, size, _ = f[start]
    return start, name, size


def image():
    return open(EXE, "rb").read()


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    cmd, args = argv[1], argv[2:]
    if cmd in ("f", "head"):
        f = funcs()
        for a in args:
            addr = int(a, 16)
            if addr not in f:
                o = owner(addr)
                print(f"// {a}: not an entry; inside {o[1] if o else '?'}")
                if not o:
                    continue
                addr = o[0]
            text = f[addr][2]
            if cmd == "head":
                text = "\n".join(text.splitlines()[:3])
            print(text)
    elif cmd == "grep":
        count = "-c" in args
        pats = [re.compile(a, re.I) for a in args if a != "-c"]
        for start, (name, size, text) in sorted(funcs().items()):
            body = text.split("\n", 3)[-1]
            n = sum(len(p.findall(body)) for p in pats)
            if n and all(p.search(body) for p in pats):
                if count:
                    print(f"{name} {n}")
                else:
                    lines = [l.strip() for l in body.splitlines() if any(p.search(l) for p in pats)]
                    print(f"== {name} (size {size})")
                    for l in lines[:12]:
                        print("   ", l)
    elif cmd == "dw":
        d = image()
        addr = int(args[0], 16)
        n = int(args[1]) if len(args) > 1 else 16
        f = funcs()
        for i in range(n):
            a = addr + i * 4
            v = struct.unpack_from("<I", d, a - BASE)[0]
            note = f" {f[v][0]}" if v in f else ""
            print(f"{a:08X}: {v:08X}{note}")
    elif cmd == "str":
        d = image()
        a = int(args[0], 16) - BASE
        e = d.index(b"\0", a)
        print(d[a:e].decode("latin-1"))
    elif cmd == "owner":
        for a in args:
            o = owner(int(a, 16))
            print(f"{a}: {o[1]} +0x{int(a, 16) - o[0]:X} (size {o[2]})" if o else f"{a}: ?")
    else:
        print(__doc__)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
