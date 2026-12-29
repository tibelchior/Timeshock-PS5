#!/usr/bin/env python3
"""Turns the addresses in a PS5 ts.log crash report into function names.
usage: tools/symbolize.py <ts.log> [dist/ts.symbols.txt]
The symbol map is written by ./build.sh title for the exact build that produced the log (keep one per build you test).
f_XXXXXXXX are lifted guest functions (XXXXXXXX = guest address in the original exe/DLL); other names are runtime/shim code (c++filt-style
mangled names are left as they are unless c++filt is installed)."""
import bisect, re, subprocess, sys

log = open(sys.argv[1], errors='replace').read()
symfile = sys.argv[2] if len(sys.argv) > 2 else 'dist/ts.symbols.txt'
syms = []
for line in open(symfile):
    p = line.split()
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]

def demangle(n):
    try:
        return subprocess.run(['c++filt', n], capture_output=True, text=True, timeout=5).stdout.strip() or n
    except Exception:
        return n

m = re.search(r'crash_handler is at ([0-9a-f]+)', log)
if not m:
    sys.exit('no "crash_handler is at" line in the log: nothing to resolve')
runtime = int(m.group(1), 16)
static = [a for a, n in syms if 'crash_handler' in n and 'rt' in n]
if not static:
    static = [a for a, n in syms if 'crash_handler' in n]
if not static:
    sys.exit('crash_handler not in the symbol map (wrong build?)')
delta = runtime - static[0]
print(f'load delta {delta:#x} (runtime {runtime:#x}, static {static[0]:#x})')

def name(addr):
    a = addr - delta
    i = bisect.bisect_right(addrs, a) - 1
    if i < 0:
        return '?'
    n = syms[i][1]
    return f'{demangle(n) if n.startswith("_Z") else n} +{a - syms[i][0]:#x}'

for m in re.finditer(r'crash at rip ([0-9a-f]+), rsp ([0-9a-f]+)', log):
    print('crash rip   ', name(int(m.group(1), 16)))
m = re.search(r'code addresses on the stack:([ 0-9a-f]+)', log)
if m:
    print('stack (innermost first, return addresses in the title):')
    for tok in m.group(1).split():
        v = int(tok, 16)
        print(f'  {tok:>10}  {name(v)}')
for m in re.finditer(r'CRASH \(thread \d+\): (.*)', log):
    print('report:', m.group(1))
