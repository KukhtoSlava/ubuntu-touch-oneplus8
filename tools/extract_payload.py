#!/usr/bin/env python3
"""Extract partition images from a full (non-delta) A/B OTA payload.bin.

Usage: extract_payload.py <payload.bin> <out_dir> [partition ...]
Needs PYTHONPATH with protobuf and system/update_engine/scripts.
"""
import bz2
import hashlib
import lzma
import os
import sys

from update_payload import Payload
import update_metadata_pb2 as um

OP = um.InstallOperation


def main():
    payload_path, out_dir = sys.argv[1], sys.argv[2]
    wanted = set(sys.argv[3:])
    os.makedirs(out_dir, exist_ok=True)
    with open(payload_path, 'rb') as f:
        p = Payload(f)
        p.Init()
        bs = p.manifest.block_size
        base = p.data_offset
        for part in p.manifest.partitions:
            name = part.partition_name
            if wanted and name not in wanted:
                continue
            out_path = os.path.join(out_dir, name + '.img')
            with open(out_path, 'wb') as out:
                out.truncate(part.new_partition_info.size)
                for op in part.operations:
                    f.seek(base + op.data_offset)
                    data = f.read(op.data_length)
                    if op.type == OP.REPLACE:
                        pass
                    elif op.type == OP.REPLACE_XZ:
                        data = lzma.decompress(data)
                    elif op.type == OP.REPLACE_BZ:
                        data = bz2.decompress(data)
                    elif op.type in (OP.ZERO, OP.DISCARD):
                        data = None
                    else:
                        sys.exit('%s: unsupported op %d (delta payload?)'
                                 % (name, op.type))
                    for ext in op.dst_extents:
                        n = ext.num_blocks * bs
                        out.seek(ext.start_block * bs)
                        out.write(data[:n] if data is not None else b'\0' * n)
                        if data is not None:
                            data = data[n:]
            h = hashlib.sha256()
            with open(out_path, 'rb') as chk:
                for chunk in iter(lambda: chk.read(1 << 20), b''):
                    h.update(chunk)
            ok = h.digest() == part.new_partition_info.hash
            print('%-14s %12d  hash %s' % (name, part.new_partition_info.size,
                                           'OK' if ok else 'MISMATCH'))
            if not ok:
                sys.exit(1)


if __name__ == '__main__':
    main()
