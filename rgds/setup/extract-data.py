#!/usr/bin/env python3
"""The game data wipeout-rewrite needs, from the player's own discs: the first start on the RG DS Plus.

  extract-data.py DISCS OUT STATUS

DISCS is the folder the player put their discs in: the PlayStation disc (CUE and BIN, or an ISO; its WIPEOUT folder,
and its CD audio as the music) and the PC disc (CUE and BIN, or an ISO; four files of its WIPEOUT/COMMON), or those
four files themselves. OUT/wipeout is made in OUT/wipeout.new and renamed when whole; music tracks are added one at a
time after that (each one complete or not there), so a rerun carries on. STATUS gets a line for the screen as it goes.
Exit 0 done, 3 no PlayStation disc, 4 no PC files, 1 anything else (said on stderr).
"""
import os
import re
import shutil
import struct
import subprocess
import sys

PC_FILES = ["LEEG.PRM", "LEEG.CMP", "MSDOS.PRM", "MSDOS.CMP"]


class Image:
    """a data track: 2048-byte ISO, or raw 2352-byte MODE1/MODE2 sectors"""

    def __init__(self, path, sector, offset):
        self.f = open(path, "rb")
        self.sector, self.offset = sector, offset

    def read(self, lba, size):
        out = bytearray()
        for i in range((size + 2047) // 2048):
            self.f.seek((lba + i) * self.sector + self.offset)
            out += self.f.read(2048)
        return bytes(out[:size])

    def walk(self):
        """{PATH/NAME: (lba, size)} of every file (ISO 9660, names as on the disc without ;1)"""
        pvd = self.read(16, 2048)
        if pvd[1:6] != b"CD001":
            raise ValueError("not ISO 9660")
        files = {}

        def directory(lba, size, prefix):
            data = self.read(lba, size)
            p = 0
            while p < len(data):
                n = data[p]
                if n == 0:
                    p = (p // 2048 + 1) * 2048
                    continue
                rec = data[p:p + n]
                p += n
                name = rec[33:33 + rec[32]]
                if name in (b"\x00", b"\x01"):
                    continue
                name = name.decode("ascii", "replace").split(";")[0]
                at, length = struct.unpack("<I", rec[2:6])[0], struct.unpack("<I", rec[10:14])[0]
                if rec[25] & 2:
                    directory(at, length, prefix + name + "/")
                else:
                    files[prefix + name] = (at, length)

        root = pvd[156:156 + 34]
        directory(struct.unpack("<I", root[2:6])[0], struct.unpack("<I", root[10:14])[0], "")
        return files


def parse_cue(path):
    """[(file, track number, mode, start sector in that file, where its pregap starts (INDEX 00, else the start))]"""
    tracks, cur, num, mode, pre = [], None, 0, "", None
    for line in open(path, errors="replace"):
        m = re.match(r'\s*FILE\s+"(.*)"', line) or re.match(r"\s*FILE\s+(\S+)", line)
        if m:
            cur = os.path.join(os.path.dirname(path), m.group(1))
            continue
        m = re.match(r"\s*TRACK\s+(\d+)\s+(\S+)", line)
        if m:
            num, mode, pre = int(m.group(1)), m.group(2).upper(), None
            continue
        m = re.match(r"\s*INDEX\s+(\d+)\s+(\d+):(\d+):(\d+)", line)
        if m and cur:
            idx, mm, ss, ff = map(int, m.groups())
            at = (mm * 60 + ss) * 75 + ff
            if idx == 0:
                pre = at
            elif idx == 1:
                tracks.append((cur, num, mode, at, at if pre is None else pre))
    return tracks


def open_data(path):
    """an image's first data track as an Image and its file list, or None"""
    try:
        if path.lower().endswith(".cue"):
            t = parse_cue(path)
            if not t or not os.path.exists(t[0][0]):
                return None
            f, _, mode, start, _ = t[0]
            off = 24 if mode.startswith("MODE2") else 16
            img = Image(f, 2352, off + start * 2352)
        else:
            img = Image(path, 2048, 0)
        return img, img.walk()
    except (OSError, ValueError, IndexError, struct.error):
        return None


def say(status, *lines):
    with open(status + ".new", "w") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(status + ".new", status)
    print(lines[0], flush=True)


def main():
    discs, out, status = sys.argv[1], os.path.abspath(sys.argv[2]), sys.argv[3]
    here = os.path.dirname(os.path.abspath(__file__))
    names = sorted(os.listdir(discs)) if os.path.isdir(discs) else []
    images = [os.path.join(discs, n) for n in names if n.lower().endswith((".cue", ".iso"))]
    psx = pc = None
    psx_cue = None
    for p in images:
        r = open_data(p)
        if not r:
            continue
        img, files = r
        if "WIPEOUT/COMMON/ALCOL.PRM" in files and "SYSTEM.CNF" in files and not psx:
            psx, psx_cue = r, (p if p.lower().endswith(".cue") else None)
        elif all("WIPEOUT/COMMON/" + n in files for n in PC_FILES) and not pc:
            pc = r
    loose = {n.upper(): os.path.join(discs, n) for n in names if n.upper() in PC_FILES}
    if not psx:
        sys.exit(3)
    if not pc and len(loose) < len(PC_FILES):
        sys.exit(4)

    dest = os.path.join(out, "wipeout")
    if not os.path.isfile(os.path.join(dest, "common", "leeg.prm")):
        new = dest + ".new"
        shutil.rmtree(new, ignore_errors=True)
        img, files = psx
        todo = sorted(k for k in files if k.startswith("WIPEOUT/"))
        for i, k in enumerate(todo):
            if i % 25 == 0:
                say(status, "Copying the game's files from the PlayStation disc", "(%d of %d)" % (i, len(todo)))
            t = os.path.join(new, k[len("WIPEOUT/"):].lower())
            os.makedirs(os.path.dirname(t), exist_ok=True)
            with open(t, "wb") as f:
                f.write(img.read(*files[k]))
        say(status, "Copying four files from the PC disc")
        for n in PC_FILES:
            t = os.path.join(new, "common", n.lower())
            if pc:
                img, files = pc
                with open(t, "wb") as f:
                    f.write(img.read(*files["WIPEOUT/COMMON/" + n]))
            else:
                shutil.copyfile(loose[n], t)
        os.replace(new, dest)

    # the music: the PlayStation disc's CD audio tracks (2 on) as music/track01.qoa on
    if psx_cue:
        tracks = parse_cue(psx_cue)
        audio = [t for t in tracks if t[2] == "AUDIO"]
        os.makedirs(os.path.join(dest, "music"), exist_ok=True)
        for i, (f, num, _, start, _) in enumerate(audio):
            q = os.path.join(dest, "music", "track%02d.qoa" % (i + 1))
            if os.path.exists(q):
                continue
            # it ends where the next track of the same file starts (its pregap), else at the file's end
            nxt = [t[4] for t in tracks if t[0] == f and t[3] > start]
            end = min(nxt) if nxt else os.path.getsize(f) // 2352
            say(status, "Converting the music", "(track %d of %d)" % (i + 1, len(audio)))
            r = subprocess.run([os.path.join(here, "cdda2qoa"), f, str(start), str(end - start), q + ".tmp"])
            if r.returncode != 0:
                sys.exit("the music of track %d couldn't be converted" % num)
            os.replace(q + ".tmp", q)
    return 0


if __name__ == "__main__":
    sys.exit(main())
