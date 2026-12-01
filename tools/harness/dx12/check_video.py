# check_video.py dds <folder>: writes video-last.dds and video-first.dds there,
#   128x128 R8G8B8A8_UNORM textures of the colours of the last and the first
#   frame of ../video/case/frames.mp4.
# check_video.py compare <video.bmp> <last.bmp> <first.bmp>: exits with 1 unless
#   the picture with the video texture is within 4 of the one with the last
#   frame's colour in every channel, and further than that from the one with
#   the first frame's colour.
import struct
import sys


def write_dds(path, rgba):
    width = height = 128
    header = struct.pack("<4sIIIIIII44x", b"DDS ", 124, 0x1 | 0x2 | 0x4 | 0x1000, height, width,
                         width * 4, 0, 1)
    pixel_format = struct.pack("<II4s20x", 32, 0x4, b"DX10")
    caps = struct.pack("<I16x", 0x1000)
    dx10 = struct.pack("<IIIII", 28, 3, 0, 1, 0)
    with open(path, "wb") as f:
        f.write(header + pixel_format + caps + dx10 + bytes(rgba) * (width * height))


def read_bmp(path):
    data = open(path, "rb").read()
    offset, = struct.unpack_from("<I", data, 10)
    width, height, _, bits = struct.unpack_from("<iiHH", data, 18)
    step = bits // 8
    pitch = (width * step + 3) & ~3
    rows = []
    for y in range(abs(height)):
        row = data[offset + y * pitch: offset + y * pitch + width * step]
        rows.append([row[x * step: x * step + 3] for x in range(width)])
    return rows


def max_difference(a, b):
    return max(abs(p - q) for ra, rb in zip(a, b) for pa, pb in zip(ra, rb) for p, q in zip(pa, pb))


if sys.argv[1] == "dds":
    write_dds(sys.argv[2] + "/video-last.dds", (236, 19, 128, 255))
    write_dds(sys.argv[2] + "/video-first.dds", (4, 251, 128, 255))
else:
    video, last, first = (read_bmp(p) for p in sys.argv[2:5])
    to_last, to_first = max_difference(video, last), max_difference(video, first)
    print("largest difference to the last frame's colour %d, to the first frame's %d" % (to_last, to_first))
    sys.exit(0 if to_last <= 4 and to_first > 4 else 1)
