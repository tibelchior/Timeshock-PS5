#!/usr/bin/env python3
# Lists imports of the lifted modules that have no shim yet (weak "missing import" stubs in generated/*/src/imports.c
# that are not overridden by a cross-module trampoline or a symbol defined in shims/).
import re,glob,os,sys
R=os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
tramp=set(re.findall(r'void (imp_\w+)\(X86\* c\) \{ f_',open(R+'/generated/xmod_imports.c').read()))
defined=set()
for f in glob.glob(R+'/shims/**/*.cpp',recursive=True)+glob.glob(R+'/shims/*.h')+glob.glob(R+'/runtime/**/*.cpp',recursive=True):
    t=open(f,errors='ignore').read()
    for m in re.finditer(r'SHIM_DEFINE\((\w+)',t): defined.add(m.group(1))
    for m in re.finditer(r'\b(?:STDCALL|CDECL|THISCALL|SHIM\w*)\(\s*(\w+)\s*,\s*(\w+)',t): defined.add(m.group(1)+'|'+m.group(2))
miss={}
for f in sorted(glob.glob(R+'/generated/*/src/imports.c')):
    mod=f.split('/')[-3]
    for l in open(f):
        r=re.match(r'__attribute__\(\(weak\)\) void (\w+)\(X86\* c\) \{ recomp_missing_import\(c, "([^"]+)", "([^"]*)", (\d+)',l)
        if r and r.group(1) not in tramp and r.group(1) not in defined and (os.path.splitext(r.group(2))[0].lower()+'|'+r.group(3)) not in defined:
            miss.setdefault(r.group(2).lower(),{}).setdefault(r.group(3) or '#'+r.group(4),set()).add(mod)
LIFTED={'newtoolsr.dll','bgl3dr.dll','bglddr.dll','bglwinr.dll','3denginer.dll','d3dengr.dll','eng3d.dll','engwlib.dll'}  # resolved by the loader from the module's export table (data exports too)
for dll,d in sorted(miss.items()):
    if dll in LIFTED: continue
    print(f'== {dll}: {len(d)}')
    for n,m in sorted(d.items()): print('  ',n,' '.join(sorted(m)))
