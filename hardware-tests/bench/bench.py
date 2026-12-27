#!/usr/bin/env python3
"""Compares the GPU time of programs on the Vita.

  bench.py pack JOBS LIST       writes a job file for ../run.py
  bench.py show LIST RESULTS    prints the times

Each line of LIST: name, kind (pixels, opaque: pixels without blending, or vertices), and for each compiler
its name = program file. Behind `with` the other program of the pair, behind
`uniform` a name and its numbers (any count, any number of uniforms), behind `values` the four numbers of aValues. The first compiler is the reference.
"""
import random
import re
import statistics
import struct
import sys

WIDTH, HEIGHT, VERTICES = 960, 544, 65532


def entries(path):
    for line in open(path, encoding="utf-8"):
        w = line.split()
        if not w:
            continue
        e = {"name": w[0], "kind": w[1], "programs": [], "with": None, "uniforms": [], "values": [10.0, 20.0, 30.0, 3.0]}
        k = 2
        while k < len(w):
            if w[k] == "with":
                e["with"], k = w[k + 1], k + 2
            elif w[k] == "uniform":
                name, k = w[k + 1], k + 2
                numbers = []
                while k < len(w) and re.fullmatch(r"-?[0-9.]+(e-?[0-9]+)?", w[k]):
                    numbers.append(float(w[k]))
                    k += 1
                e["uniforms"].append((name, numbers))
            elif w[k] == "values":
                e["values"], k = [float(x) for x in w[k + 1:k + 5]], k + 5
            else:
                e["programs"].append(tuple(w[k].split("=", 1)))
                k += 1
        yield e


def block(b):
    return b + b"\0" * (-len(b) % 4)


def text(s):
    return s.encode().ljust(64, b"\0")


def pack(out, path):
    rnd = random.Random(5)
    jobs = []
    for e in entries(path):
        other = open(e["with"], "rb").read()
        for n, (compiler, file) in enumerate(e["programs"]):
            gxp = open(file, "rb").read()
            vertices = e["kind"] == "vertices"
            pair = (gxp, other) if vertices else (other, gxp)
            corners = b""
            for x, y in ((0, 0), (2, 0), (0, 2)):  # one triangle over the whole screen
                at = (0, 0, 0, 1) if vertices else (2 * x - 1, 1 - 2 * y, 0.5, 1)
                corners += struct.pack("<12f", *at, x * WIDTH / 256, y * HEIGHT / 256, x * WIDTH / 4096, y * HEIGHT / 4096, *e["values"])
            jobs.append(text(f"{e['name']}/{compiler}") + struct.pack("<I", len(e["uniforms"])) + b"".join(text(u) + struct.pack(f"<I{len(v)}f", len(v), *v) for u, v in e["uniforms"])
                        + struct.pack("<4I", ("pixels", "vertices", "opaque").index(e["kind"]), n > 0, len(pair[0]), len(pair[1])) + block(pair[0]) + block(pair[1]) + corners)
    data = b"VSC2" + struct.pack("<2I", len(jobs), 6)
    for unit, w, h in ((0, 256, 256), (1, 256, 512), (2, 256, 256), (3, 256, 256), (4, 256, 256), (5, 256, 256)):
        texels = bytearray(rnd.randbytes(w * h * 4))
        if unit == 0:  # every fourth block of 8 x 8 texels is transparent
            empty = {(x, y) for x in range(w // 8) for y in range(h // 8) if rnd.random() < 0.25}
            for y in range(h):
                for x in range(w):
                    texels[4 * (y * w + x)] = 0 if (x // 8, y // 8) in empty else max(1, texels[4 * (y * w + x)])
        data += struct.pack("<3I", unit, w, h) + bytes(texels)
    open(out, "wb").write(data + b"".join(jobs))
    print(len(jobs), "programs")


def show(path, results):
    found = {}
    for line in open(results, encoding="utf-8"):
        w = line.split()
        if w[0] == "clock":
            print("GPU clock:", w[1], "MHz")
            continue
        numbers = [int(x) for x in w[2:13]]
        found[w[0]] = (statistics.median(numbers[1:]), min(numbers[1:]), max(numbers[1:]), " ".join(w[13:]), int(w[1]))
    for e in entries(path):
        first = None
        for compiler, file in e["programs"]:
            r = found.get(f"{e['name']}/{compiler}")
            if not r:
                print(e["name"], compiler, "has no result")
                continue
            count = r[4] * (VERTICES if e["kind"] == "vertices" else WIDTH * HEIGHT)
            first = first or r[0]
            d = open(file, "rb").read()
            code = struct.unpack_from("<I", d, 0x3c)[0]
            print(f"{e['name']:11}{compiler:10}{r[0] / 1000:8.2f} ms ({r[1] / 1000:.2f} to {r[2] / 1000:.2f}) {r[4]} layers {r[0] * 1000 / count:7.2f} ns each {r[0] / first:6.2f} x, {code:3} instructions  {r[3]}")


if __name__ == "__main__":
    pack(*sys.argv[2:4]) if sys.argv[1] == "pack" else show(*sys.argv[2:4])
