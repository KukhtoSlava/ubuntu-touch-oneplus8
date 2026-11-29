#!/usr/bin/env python3
"""Hardware H.264 encode test for the Venus encoder (msm_vidc, /dev/video/venus_enc).

Encodes N synthetic NV12 frames and writes an Annex-B H.264 stream.
msm_vidc only takes USERPTR buffers whose dma-buf fd sits in
planes[i].reserved[0], so the frames live in ION buffers.

Usage: venc-test.py [out.h264] [frames] [width] [height] [fps] [bitrate]
"""
import ctypes as C
import fcntl
import mmap
import os
import select
import sys
import time

OUT = sys.argv[1] if len(sys.argv) > 1 else "/tmp/venc.h264"
FRAMES = int(sys.argv[2]) if len(sys.argv) > 2 else 300
W = int(sys.argv[3]) if len(sys.argv) > 3 else 1920
H = int(sys.argv[4]) if len(sys.argv) > 4 else 1080
FPS = int(sys.argv[5]) if len(sys.argv) > 5 else 60
BITRATE = int(sys.argv[6]) if len(sys.argv) > 6 else 8_000_000
NBUF_IN, NBUF_OUT = 4, 4


def _ioc(d, t, nr, size):
    return (d << 30) | (size << 16) | (ord(t) << 8) | nr


def IOR(t, nr, st): return _ioc(2, t, nr, C.sizeof(st))
def IOW(t, nr, st): return _ioc(1, t, nr, C.sizeof(st))
def IOWR(t, nr, st): return _ioc(3, t, nr, C.sizeof(st))


def fourcc(s): return int.from_bytes(s.encode(), "little")


# --- V4L2 structures (arm64 layout) ---------------------------------------
class Capability(C.Structure):
    _fields_ = [("driver", C.c_char * 16), ("card", C.c_char * 32),
                ("bus_info", C.c_char * 32), ("version", C.c_uint32),
                ("capabilities", C.c_uint32), ("device_caps", C.c_uint32),
                ("reserved", C.c_uint32 * 3)]


class PlanePixFormat(C.Structure):
    _fields_ = [("sizeimage", C.c_uint32), ("bytesperline", C.c_uint32),
                ("reserved", C.c_uint16 * 6)]


class PixFormatMplane(C.Structure):
    _fields_ = [("width", C.c_uint32), ("height", C.c_uint32),
                ("pixelformat", C.c_uint32), ("field", C.c_uint32),
                ("colorspace", C.c_uint32), ("plane_fmt", PlanePixFormat * 8),
                ("num_planes", C.c_uint8), ("flags", C.c_uint8),
                ("ycbcr_enc", C.c_uint8), ("quantization", C.c_uint8),
                ("xfer_func", C.c_uint8), ("reserved", C.c_uint8 * 7)]


class FmtUnion(C.Union):
    _fields_ = [("pix_mp", PixFormatMplane), ("raw", C.c_uint8 * 200),
                ("_align", C.c_uint64)]


class Format(C.Structure):
    _fields_ = [("type", C.c_uint32), ("fmt", FmtUnion)]


class Fract(C.Structure):
    _fields_ = [("numerator", C.c_uint32), ("denominator", C.c_uint32)]


class OutputParm(C.Structure):
    _fields_ = [("capability", C.c_uint32), ("outputmode", C.c_uint32),
                ("timeperframe", Fract), ("extendedmode", C.c_uint32),
                ("writebuffers", C.c_uint32), ("reserved", C.c_uint32 * 4)]


class ParmUnion(C.Union):
    _fields_ = [("output", OutputParm), ("raw", C.c_uint8 * 200)]


class StreamParm(C.Structure):
    _fields_ = [("type", C.c_uint32), ("parm", ParmUnion)]


class RequestBuffers(C.Structure):
    _fields_ = [("count", C.c_uint32), ("type", C.c_uint32),
                ("memory", C.c_uint32), ("capabilities", C.c_uint32),
                ("reserved", C.c_uint32)]


class PlaneM(C.Union):
    _fields_ = [("mem_offset", C.c_uint32), ("userptr", C.c_ulong),
                ("fd", C.c_int32)]


class Plane(C.Structure):
    _fields_ = [("bytesused", C.c_uint32), ("length", C.c_uint32),
                ("m", PlaneM), ("data_offset", C.c_uint32),
                ("reserved", C.c_uint32 * 11)]


class Timeval(C.Structure):
    _fields_ = [("tv_sec", C.c_long), ("tv_usec", C.c_long)]


class Timecode(C.Structure):
    _fields_ = [("type", C.c_uint32), ("flags", C.c_uint32),
                ("frames", C.c_uint8), ("seconds", C.c_uint8),
                ("minutes", C.c_uint8), ("hours", C.c_uint8),
                ("userbits", C.c_uint8 * 4)]


class BufM(C.Union):
    _fields_ = [("offset", C.c_uint32), ("userptr", C.c_ulong),
                ("planes", C.POINTER(Plane)), ("fd", C.c_int32)]


class Buffer(C.Structure):
    _fields_ = [("index", C.c_uint32), ("type", C.c_uint32),
                ("bytesused", C.c_uint32), ("flags", C.c_uint32),
                ("field", C.c_uint32), ("timestamp", Timeval),
                ("timecode", Timecode), ("sequence", C.c_uint32),
                ("memory", C.c_uint32), ("m", BufM), ("length", C.c_uint32),
                ("reserved2", C.c_uint32), ("request_fd", C.c_int32)]


class Control(C.Structure):
    _fields_ = [("id", C.c_uint32), ("value", C.c_int32)]


class IonAlloc(C.Structure):
    _fields_ = [("len", C.c_uint64), ("heap_id_mask", C.c_uint32),
                ("flags", C.c_uint32), ("fd", C.c_uint32),
                ("unused", C.c_uint32)]


assert C.sizeof(Capability) == 104 and C.sizeof(Format) == 208
assert C.sizeof(Buffer) == 88 and C.sizeof(Plane) == 64

VIDIOC_QUERYCAP = IOR("V", 0, Capability)
VIDIOC_G_FMT = IOWR("V", 4, Format)
VIDIOC_S_FMT = IOWR("V", 5, Format)
VIDIOC_REQBUFS = IOWR("V", 8, RequestBuffers)
VIDIOC_QBUF = IOWR("V", 15, Buffer)
VIDIOC_DQBUF = IOWR("V", 17, Buffer)
VIDIOC_STREAMON = IOW("V", 18, C.c_int)
VIDIOC_STREAMOFF = IOW("V", 19, C.c_int)
VIDIOC_S_PARM = IOWR("V", 22, StreamParm)
VIDIOC_S_CTRL = IOWR("V", 28, Control)
ION_IOC_ALLOC = IOWR("I", 0, IonAlloc)

CAPTURE, OUTPUT = 9, 10          # *_MPLANE: CAPTURE = bitstream, OUTPUT = raw
USERPTR = 2
FLAG_KEYFRAME = 0x8
CID_BITRATE = 0x009909CF         # V4L2_CID_MPEG_VIDEO_BITRATE
CID_GOP = 0x009909CB             # V4L2_CID_MPEG_VIDEO_GOP_SIZE
CID_FRAME_RATE = 0x00992000 + 119      # V4L2_CID_MPEG_VIDC_VIDEO_FRAME_RATE
CID_OPERATING_RATE = 0x00992000 + 53   # ..._VIDEO_OPERATING_RATE
ION_SYSTEM_HEAP = 1 << 25


def ioctl(fd, req, arg):
    fcntl.ioctl(fd, req, arg)
    return arg


def align(x, a): return (x + a - 1) // a * a


ion = os.open("/dev/ion", os.O_RDONLY)


def ion_buf(size):
    a = IonAlloc(len=align(size, 4096), heap_id_mask=ION_SYSTEM_HEAP)
    ioctl(ion, ION_IOC_ALLOC, a)
    m = mmap.mmap(a.fd, a.len, mmap.MAP_SHARED,
                  mmap.PROT_READ | mmap.PROT_WRITE)
    return a.fd, a.len, m


dev = os.open("/dev/video/venus_enc", os.O_RDWR | os.O_NONBLOCK)
cap = ioctl(dev, VIDIOC_QUERYCAP, Capability())
print("device:", cap.driver.decode(), cap.card.decode(),
      hex(cap.device_caps))

# Bitstream (capture) format first, then the raw (output) format.
f = Format(type=CAPTURE)
f.fmt.pix_mp.width, f.fmt.pix_mp.height = W, H
f.fmt.pix_mp.pixelformat = fourcc("H264")
ioctl(dev, VIDIOC_S_FMT, f)
f = Format(type=OUTPUT)
f.fmt.pix_mp.width, f.fmt.pix_mp.height = W, H
f.fmt.pix_mp.pixelformat = fourcc("NV12")
ioctl(dev, VIDIOC_S_FMT, f)

fmts = {}
for t in (CAPTURE, OUTPUT):
    g = ioctl(dev, VIDIOC_G_FMT, Format(type=t))
    p = g.fmt.pix_mp
    planes = [(p.plane_fmt[i].sizeimage, p.plane_fmt[i].bytesperline)
              for i in range(p.num_planes)]
    fmts[t] = planes
    print("CAPTURE" if t == CAPTURE else "OUTPUT ", p.width, "x", p.height,
          "planes (size, bpl):", planes)

# msm_vidc has no S_PARM: frame and operating rate are Q16 vendor controls.
for cid, val in ((CID_FRAME_RATE, FPS << 16), (CID_OPERATING_RATE, FPS << 16),
                 (CID_BITRATE, BITRATE), (CID_GOP, FPS * 2)):
    try:
        ioctl(dev, VIDIOC_S_CTRL, Control(cid, val))
    except OSError as e:
        print("ctrl", hex(cid), "failed:", e)

bufs = {}
for t, n in ((CAPTURE, NBUF_OUT), (OUTPUT, NBUF_IN)):
    rb = ioctl(dev, VIDIOC_REQBUFS, RequestBuffers(count=n, type=t,
                                                   memory=USERPTR))
    bufs[t] = [[ion_buf(size) for size, _ in fmts[t]]
               for _ in range(rb.count)]
    print("type", t, "buffers:", rb.count)


def qbuf(t, i, bytesused=None, ts_us=0):
    planes = (Plane * len(bufs[t][i]))()
    for j, (fd, length, _) in enumerate(bufs[t][i]):
        planes[j].length = length
        planes[j].m.userptr = fd
        planes[j].reserved[0] = fd
        planes[j].bytesused = bytesused[j] if bytesused else 0
    b = Buffer(index=i, type=t, memory=USERPTR, length=len(planes))
    b.m.planes = planes
    b.timestamp = Timeval(ts_us // 1_000_000, ts_us % 1_000_000)
    ioctl(dev, VIDIOC_QBUF, b)


def dqbuf(t):
    planes = (Plane * len(bufs[t][0]))()
    b = Buffer(type=t, memory=USERPTR, length=len(planes))
    b.m.planes = planes
    try:
        ioctl(dev, VIDIOC_DQBUF, b)
    except BlockingIOError:
        return None
    return b, planes


ysize, bpl = fmts[OUTPUT][0][0], fmts[OUTPUT][0][1]
scan = H  # filled below from the plane size when the driver pads rows
# Luma rows are bpl apart; chroma starts after the padded luma plane.
# VENUS_NV12: scanlines aligned to 32 (or 512 for NV12_512).
for s in (32, 64, 128, 512):
    if align(H, s) * bpl <= ysize:
        scan = align(H, s)
        break


def fill(m, n):
    # Moving bars: a cheap synthetic image that changes every frame.
    row = bytes(((x + 4 * n) & 0xFF) for x in range(W))
    for y in range(0, H, 1):
        m[y * bpl:y * bpl + W] = row
    uv = bytes([128]) * W
    off = bpl * scan
    for y in range(H // 2):
        m[off + y * bpl:off + y * bpl + W] = uv


# Pre-render a few distinct frames; re-filling 1080p in Python is slow.
for i, planes in enumerate(bufs[OUTPUT]):
    fill(planes[0][2], i * 20)

for i in range(len(bufs[CAPTURE])):
    qbuf(CAPTURE, i)
ioctl(dev, VIDIOC_STREAMON, C.c_int(OUTPUT))
ioctl(dev, VIDIOC_STREAMON, C.c_int(CAPTURE))

out = open(OUT, "wb")
free_in = list(range(len(bufs[OUTPUT])))
sent = got = total = 0
lat = []
sent_at = {}
t0 = time.monotonic()
deadline = t0 + 30
while got < FRAMES and time.monotonic() < deadline:
    while free_in and sent < FRAMES:
        i = free_in.pop()
        ts = sent * 1_000_000 // FPS
        sent_at[ts] = time.monotonic()
        qbuf(OUTPUT, i, [fmts[OUTPUT][0][0]] +
             [0] * (len(bufs[OUTPUT][i]) - 1), ts)
        sent += 1
    select.select([dev], [dev], [], 1.0)
    r = dqbuf(OUTPUT)
    while r:
        free_in.append(r[0].index)
        r = dqbuf(OUTPUT)
    r = dqbuf(CAPTURE)
    while r:
        b, planes = r
        n = planes[0].bytesused
        off = planes[0].data_offset
        if n:
            m = bufs[CAPTURE][b.index][0][2]
            out.write(m[off:off + n])
            total += n
            ts = b.timestamp.tv_sec * 1_000_000 + b.timestamp.tv_usec
            if ts in sent_at:
                lat.append(time.monotonic() - sent_at.pop(ts))
            got += 1
        qbuf(CAPTURE, b.index)
        r = dqbuf(CAPTURE)
dt = time.monotonic() - t0
for t in (OUTPUT, CAPTURE):
    ioctl(dev, VIDIOC_STREAMOFF, C.c_int(t))
out.close()
print(f"encoded {got}/{FRAMES} frames in {dt:.2f}s = {got / dt:.1f} fps, "
      f"{total / 1024:.0f} KiB, {total * 8 / dt / 1e6:.1f} Mbit/s")
if lat:
    lat.sort()
    print(f"encode latency ms: median {lat[len(lat) // 2] * 1000:.1f}, "
          f"p95 {lat[int(len(lat) * .95)] * 1000:.1f}")
