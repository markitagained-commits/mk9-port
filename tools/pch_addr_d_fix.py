#!/usr/bin/env python3
"""ios-port (2026-11-30): define REX_ADDR_D in an already generated <game>_pch.h for the hosts with a physical-window
offset (Win32, Apple arm64: macOS and iOS). tools/float_loads.py's REX_LOAD_D_F32 expands to REX_ADDR_D, which older
pch templates defined only in the Android/Linux branch, so Apple arm64 builds failed with "use of undeclared
identifier 'REX_ADDR_D'". Idempotent; same text as sdk/resources/templates/codegen/pch_h.inja.

usage: pch_addr_d_fix.py app/generated/default/mk9_pch.h
"""
import re
import sys

LINE = '#define REX_ADDR_D(r, d) (base + (u32)((u32)(r) + (d)) + REX_PHYS_HOST_OFFSET((u32)(r) + (d)))\n'
ANCHOR = re.compile(r'^#define REX_STORE_D_U64\(r, d, y\) REX_STORE_U64\(\(u32\)\(r\) \+ \(d\), y\)\n', re.M)

path = sys.argv[1]
s = open(path, encoding='utf-8').read()
if LINE in s:
    print(f'{path}: REX_ADDR_D already defined for the offset branch')
    sys.exit(0)
m = ANCHOR.search(s)
if not m:
    sys.exit(f'{path}: anchor (offset-branch REX_STORE_D_U64) not found')
s = s[:m.end()] + LINE + s[m.end():]
open(path, 'w', encoding='utf-8').write(s)
print(f'{path}: REX_ADDR_D added to the offset branch')
