#!/usr/bin/env python3
"""Unpack an (unencrypted) WeChat MiniProgram .wxapkg into a directory."""
import os, struct, sys

def unpack(path, out):
    data = open(path, 'rb').read()
    magic, _info, idx_len, data_len, end = struct.unpack('>BIIIB', data[:14])
    assert magic == 0xBE and end == 0xED, 'not a plain wxapkg (encrypted iOS/PC package?)'
    count, = struct.unpack('>I', data[14:18])
    p = 18
    for _ in range(count):
        n, = struct.unpack('>I', data[p:p+4]); p += 4
        name = data[p:p+n].decode(); p += n
        off, size = struct.unpack('>II', data[p:p+8]); p += 8
        dst = os.path.join(out, name.lstrip('/'))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, 'wb') as f:
            f.write(data[off:off+size])
        print(f'{size:9d}  {name}')

if __name__ == '__main__':
    unpack(sys.argv[1], sys.argv[2])
