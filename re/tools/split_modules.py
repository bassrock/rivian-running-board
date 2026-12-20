#!/usr/bin/env python3
"""Split app-service.js into its define("path", function(...){...}) modules."""
import os, re, sys
src = open(sys.argv[1], encoding='utf-8').read()
out = sys.argv[2]
starts = [(m.start(), m.group(1)) for m in re.finditer(r'define\("([^"]+)",\s*function', src)]
for i, (pos, name) in enumerate(starts):
    end = starts[i+1][0] if i+1 < len(starts) else len(src)
    dst = os.path.join(out, name)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, 'w', encoding='utf-8').write(src[pos:end])
    print(f'{end-pos:8d}  {name}')
