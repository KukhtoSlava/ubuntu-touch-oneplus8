# qtmir: device scale for the streamed desktop

qtmir's display policy gives every output that is not the phone panel scale 1.
Apps take the scale of the last output they are told about, so with
deskstream's virtual desktop present every app, on the phone too, rendered at
1/2.625 size. `patch-virtual-scale.py` changes three instructions in
`libqt5mir1server.so.1` so such outputs keep form factor "monitor" but get the
device's default scale. The desktop is rendered at 3200x1800 so that the same
scale still gives a laptop-sized desktop in the browser.

The script refuses any other build than qtmir
0.7.2+0~20260902145802.6+ubports24.04.2 (md5 checked). The patched library is
installed by the device overlay
(`overlay/system/usr/lib/aarch64-linux-gnu/libqt5mir1server.so.1`): re-run the
patch on the new library when qtmir is updated.
