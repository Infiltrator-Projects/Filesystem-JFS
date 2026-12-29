# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarise the native metadata of a failed disposable JFS fixture."""
import struct
import sys


def u32(buf, offset):
    return struct.unpack_from("<I", buf, offset)[0]


def page(index):
    image.seek(index * 4096)
    data = image.read(4096)
    if len(data) != 4096:
        raise ValueError(f"invalid page {index}")
    return data


def words(tag, buf):
    print(tag, " ".join(f"{i}={u32(buf, i):x}" for i in range(0, len(buf), 4) if u32(buf, i)))


with open(sys.argv[1], "rb") as image:
    sb = page(8)
    if sb[:4] != b"JFS1" or u32(sb, 16) != 4096:
        raise ValueError("unexpected layout")
    for block in (8, 15, u32(sb, 76) + 1):
        words(f"header {block}", page(block)[:256])
    for block in (11, u32(sb, 52)):
        for num in (0, 1, 2, 3, 4, 16):
            buf = page(block + num // 8)
            start = num % 8 * 512
            words(f"aggregate {block}:{num}", buf[start:start + 288])
    fmap = u32(page(13), 268)
    for block in (9, u32(sb, 60), fmap):
        words(f"imap {block}", page(block))
        words(f"iag {block + 1}", page(block + 1))
    base = u32(page(fmap + 1), 3076)
    for num in range(8):
        words(f"fileset {base}:{num}", page(base)[num * 512:(num + 1) * 512])
    ctl = page(16)
    words("control", ctl[:1092])
    for group in range(min(64, u32(ctl, 20))):
        dmap = page(20 + group)
        if u32(dmap, 4) < u32(dmap, 0):
            words(f"dmap {group}", dmap[2048:3072])
