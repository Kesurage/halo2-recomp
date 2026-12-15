#!/usr/bin/env python3
"""Joins port/part1..6.c into vk_backend.c. With --lines, #line markers so errors name the part."""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
out = []
for i in range(1, 7):
    p = os.path.join(here, f'part{i}.c')
    if '--lines' in sys.argv:
        out.append(f'#line 1 "part{i}.c"\n')
    out.append(open(p, encoding='utf-8').read())
dst = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith('--') else os.path.join(here, '..', 'vk_backend.c')
open(dst, 'w', encoding='utf-8', newline='\n').write(''.join(out))
