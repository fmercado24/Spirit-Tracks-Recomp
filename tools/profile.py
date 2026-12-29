#!/usr/bin/env python3
"""Summarise a profile written by ST_PROFILE=file (Linux build).

    python3 tools/profile.py build/cmake/spirit-tracks prof.txt [top_n]

Resolves the sampled addresses with `nm` and prints the time per component
(recompiled game code, melonDS ARM7 interpreter, 3D, sound...) and per function.
"""
import bisect, collections, subprocess, sys

exe, path = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
lines = open(path).read().split()
base = int(lines[0], 16)
pcs = [int(x, 16) - base for x in lines[1:]]

syms = []
for ln in subprocess.run(['nm', '-C', '--defined-only', '-n', exe], capture_output=True, text=True).stdout.splitlines():
    parts = ln.split(' ', 2)
    if len(parts) == 3 and parts[1].lower() in ('t', 'w'):
        syms.append((int(parts[0], 16), parts[2]))
addrs = [a for a, _ in syms]

def name(off):
    i = bisect.bisect_right(addrs, off) - 1
    return syms[i][1] if i >= 0 and off - addrs[i] < 1 << 20 else '(fuera del ejecutable: libc, OpenGL, SDL...)'

def component(n):
    if n.startswith('f_') or n in ('rt_poll', 'rt_call') or n.startswith('rt_'): return 'juego (ARM9 recompilado + runtime)'
    if 'ARMv4' in n or 'ARMInterpreter' in n or 'ARM7' in n or 'ARMv5' in n or n.startswith('melonDS::ARM'): return 'ARM7 (intérprete de melonDS)'
    if 'GPU3D' in n or 'SoftRenderer' in n or 'Renderer3D' in n or 'GLRenderer' in n or 'ComputeRenderer' in n or 'Texcache' in n: return 'vídeo 3D'
    if 'GPU2D' in n or 'GPU::' in n or 'GLCompositor' in n: return 'vídeo 2D'
    if 'SPU' in n: return 'sonido (SPU)'
    if n.startswith('rt::') or 'Machine' in n: return 'runtime (rt::)'
    if 'melonDS' in n: return 'resto de melonDS'
    if n.startswith('('): return n
    return 'otros: ' + n.split('(')[0][:40]

funcs = collections.Counter(name(p) for p in pcs)
comps = collections.Counter()
for f, c in funcs.items(): comps[component(f)] += c
total = len(pcs)
print(f'{total} muestras ({total / 1000:.1f} s de CPU del hilo del juego)\n')
for c, n in comps.most_common(): print(f'{100 * n / total:5.1f}%  {c}')
print()
for f, n in funcs.most_common(top): print(f'{100 * n / total:5.1f}%  {f[:110]}')
