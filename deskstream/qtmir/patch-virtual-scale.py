#!/usr/bin/env python3
"""Give non-panel outputs the device's scale in qtmir's display policy.

qtmir::DisplayConfigurationPolicy::apply_to (libqt5mir1server.so.1 from
qtmir 0.7.2+0~20260902145802.6+ubports24.04.2) sets scale 1 on every output
that is not the phone panel. With deskstream's virtual desktop next to the
panel that made every app (they take the scale of the last output) and the
desktop render at 1/2.625 size. The patch keeps form factor "monitor" for
such outputs but stores the default scale instead, by jumping into the
neighbouring branch that does exactly that:

    7324c  mov  w0, #3          ->  mov  w2, #3
    73250  str  w0, [x3]        ->  str  w2, [x3]        (form_factor = monitor)
    73254  fmov s0, #1.0        ->  b    0x7322c         (scale = default scale)

The bytes are checked first; any other build of the library is refused.
Usage: patch-virtual-scale.py IN OUT
"""
import hashlib
import sys

ORIG_MD5 = "06346413e7582cbae6ee82d426838ff0"
OFF = 0x7324C
OLD = bytes.fromhex("60008052" "600000b9" "00102e1e")
NEW = bytes.fromhex("62008052" "620000b9" "f6ffff17")

data = bytearray(open(sys.argv[1], "rb").read())
if hashlib.md5(data).hexdigest() != ORIG_MD5 or data[OFF:OFF + 12] != OLD:
    sys.exit("unexpected libqt5mir1server.so.1: not patching")
data[OFF:OFF + 12] = NEW
open(sys.argv[2], "wb").write(data)
print("patched", sys.argv[2])
