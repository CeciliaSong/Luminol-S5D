#!/usr/bin/env python3
"""Fast wake (sdk/src/s5_resume.c) QEMU test: Core, plugins and LUT kept in RAM while DRAM is in self-refresh.

Every scenario starts from a cold boot off the virtual card, then power-off -> change something -> first key.
  1. Unchanged card: started from RAM (only the 32-byte Core header is read), three times in a row,
     same hooks and same .data every time; every code site is back to stock while powered off.
  2. Damaged RAM: Core image, one kept file, or the kept-file table -> that part comes from the card.
  3. Changed card: new Core build, plugin with a new directory time, LUT with a new directory time,
     plugin rewritten by the Core itself with the same size and time -> the new content runs.
  4. No card, or a card without Luminol: nothing starts; the original card brings it back from RAM.
  5. Boot-loop breaker: one failed start -> loader; two -> safe mode, nothing starts.
  6. Soft key first: the loader starts the Core and the key gate is put back, also with another Core
     build on the card, and a power-off / first key afterwards works.
  7. A plugin that needs the space gets it; the next start still works.
"""
import argparse
import json
import multiprocessing
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib

import bake_s5l
import verify_qemu as vq

ROOT = Path(__file__).resolve().parents[1]
STACK, TRAP, STR_BUF, SOFT_EV = 0x0A002FF0, 0x0A003F00, 0x0A003100, 0x0A003000
BASE = 0x06280000
KEY_GATE, SOFT_GATE, POWER_OFF = 0x06642F5C, 0x064759C6, 0x0644F9BE
ENV, GUARD, RESUME, STUB, KEEP = 0x070FC000, 0x07202000, 0x070FE000, 0x070FE800, 0x07160000
CORE, LIST = "A:\\S5_DK.BIN", "A:\\MODS\\LIST.TXT"
PLUGINS = ("lut17.s5p", "v_patch.s5p", "timelaps.s5p")
LUT = "A:\\LUT\\001.S5L"


def s5p(payload: bytes, bss: int = 0) -> bytes:
    return struct.pack("<8I", 0x31503553, 2, 1, len(payload), bss, 0, zlib.crc32(payload), 0) + payload


def with_core_string(core: bytes, old: bytes, new: bytes) -> bytes:
    assert len(old) == len(new) and core.count(old) == 1
    body = core[32:].replace(old, new)
    hdr = list(struct.unpack("<8I", core[:32]))
    hdr[6] = zlib.crc32(body)
    return struct.pack("<8I", *hdr) + body


def main():
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description=__doc__))
    args = ap.parse_args()
    ledger = int(json.loads(args.mod_manifest.read_text(encoding="utf-8"))["exported_symbols"]["g_plugin_ledger"], 16)
    syms = json.loads(args.mod_manifest.read_text(encoding="utf-8"))["exported_symbols"]
    qemu = vq.resolve_qemu_bin(args.qemu)
    core = args.mod_bin.read_bytes()
    core2 = with_core_string(core, b"via=ram", b"VIA=RAM")
    lut = bake_s5l.bake_s5l_bytes(bake_s5l.preset_teal_orange, "One", grid_size=33)
    lut2 = bake_s5l.bake_s5l_bytes(bake_s5l.preset_bw_trix, "Two", grid_size=33)

    with tempfile.TemporaryDirectory(prefix="s5-resume-") as tmp:
        tmp = Path(tmp)
        subprocess.run(["node", str(ROOT / "tools" / "pack_from_safe_updater.mjs"), "--unpack", "--in",
                        str(args.firmware), "--out-dir", str(tmp), "--indices", "3,5,7"], check=True,
                       stdout=subprocess.DEVNULL)
        prog = (tmp / "03_program.bin").read_bytes()
        loads = [(tmp / "03_program.bin", BASE), (tmp / "05_postboot1.bin", 0x07267000),
                 (tmp / "07_postboot3.bin", 0x07707000)]
        # Everything outside the DevKit caves and the key gate must be stock while powered off.
        code_end = 0x070D0000 - BASE

        class Cam:
            def __init__(self, name):
                vq.FILE_TIMES.clear()
                self.sd = {CORE: core, LIST: b"\n".join(p.encode() for p in PLUGINS) + b"\n", LUT: lut}
                for p in PLUGINS:
                    self.sd[f"A:\\MODS\\{p}"] = (args.mods_dir / p).read_bytes()
                self.name = name

            def __enter__(self):
                self.box = vq.QemuBox(qemu, "3G", loads, tmp / self.name).__enter__()
                g = self.g = self.box.gdb
                g.wmem(TRAP, b"\x00\xbf\x00\xbf")
                g.bp(TRAP)
                g.wmem(SOFT_EV, struct.pack("<II", 3, 1))
                vq.enable_normal_mmu(g, trap=TRAP)
                self.h, self.c, _ = vq.make_hle(self.sd)
                for pc in [SOFT_GATE + 4, KEY_GATE + 4, 0x0685942E, *self.h]:
                    g.bp(pc)
                return self

            def __exit__(self, *a):
                return self.box.__exit__(*a)

            def clear(self):
                self.c["read_bytes"].clear()
                self.g.wmem(0x07202040, bytes(16 + 4096))  # empty log, so old lines cannot be mistaken for new ones

            def key(self):
                self.clear()
                n = self.c["orig_phys"]
                vq.run_thumb(self.g, KEY_GATE, STACK, {KEY_GATE + 4}, self.h)
                assert self.c["orig_phys"] == n + 1, "stock key gate not called exactly once"
                return self

            def soft_key(self):
                self.clear()
                n = self.c["orig_key"]
                vq.run_thumb(self.g, SOFT_GATE, STACK, {SOFT_GATE + 4}, self.h, r0=SOFT_EV)
                assert self.c["orig_key"] == n + 1, "stock key dispatch not called exactly once"
                return self

            def off(self):
                n = self.c["power_off_dram_sleep"]
                vq.run_thumb(self.g, POWER_OFF, STACK, {TRAP}, self.h, lr=TRAP)
                assert self.c["power_off_dram_sleep"] == n + 1 and not self.loaded()
                return self

            def loaded(self):
                return self.g.rmem(ENV + 12, 1)[0]

            def armed(self):
                return self.g.rmem(RESUME, 4) == b"SRSM" and self.g.rmem(KEY_GATE, 4) == stub_bl

            def rd(self, path):
                return self.c["read_bytes"].get(path, 0)

            def ok(self, via, n=len(PLUGINS)):
                """Core runs, came from `via` (case-insensitive), all plugins up, breaker clear."""
                assert self.loaded() == 1, self.g.rmem(ENV, 32).hex()
                led = vq.read_ledger(self.g, ledger)
                assert [r["status"] for r in led["records"]] == [0] * n, led["records"]
                assert struct.unpack("<I", self.g.rmem(GUARD + 4, 4))[0] == 0
                assert struct.unpack("<I", self.g.rmem(ENV + 0x100, 4))[0] == 0, "loader lock left held"
                line = [x for x in vq.read_ring_log(self.g).lower().splitlines() if "via=" in x][-1]
                assert f"via={via}" in line, line
                if via == "ram":
                    assert self.rd(CORE) == 32, self.rd(CORE)
                return line

        def bl_word(pc, target):
            d = (target - pc - 4) & 0x1FFFFFF
            s = d >> 24
            j1, j2 = ((d >> 23) & 1) ^ 1 ^ s, ((d >> 22) & 1) ^ 1 ^ s
            return struct.pack("<HH", 0xF000 | s << 10 | (d >> 12) & 0x3FF, 0xD000 | j1 << 13 | j2 << 11 | (d >> 1) & 0x7FF)

        stub_bl = bl_word(KEY_GATE, STUB)
        loader_bl = prog[KEY_GATE - BASE:KEY_GATE - BASE + 4]
        files = [f"A:\\MODS\\{p}" for p in PLUGINS] + [LUT]

        def lut_in_ram(cam):
            """Which LUT the lut17 instance holds: search its arena image for the active title."""
            r = vq.read_ledger(cam.g, ledger)["records"][0]
            img = cam.g.rmem(r["load_base"], r["payload_size"] + r["bss_size"])
            return "Two" if b"Two\0" in img else ("One" if b"One\0" in img else None)

        def t1():
            with Cam("t1") as cam:
                line = cam.key().ok("sd")
                assert "kept=0/" in line and lut_in_ram(cam) == "One"
                sites = {}
                for turn in range(3):
                    before = cam.g.rmem(BASE, 16)
                    hooked = cam.g.rmem(KEY_GATE, 4)
                    cam.off()
                    assert cam.armed()
                    ram = bytearray(cam.g.rmem(BASE, code_end))
                    ram[KEY_GATE - BASE:KEY_GATE - BASE + 4] = loader_bl
                    diff = [BASE + i for i in range(0, code_end, 4) if ram[i:i + 4] != prog[i:i + 4]]
                    sites.setdefault("off", diff)
                    assert diff == sites["off"], [hex(x) for x in diff]
                    line = cam.key().ok("ram")
                    assert all(cam.rd(f) == 0 for f in files), cam.c["read_bytes"]
                    assert f"kept={len(files)}/{len(files)}" in line, line
                    assert lut_in_ram(cam) == "One" and cam.g.rmem(BASE, 16) == before
                    assert cam.g.rmem(KEY_GATE, 4) == hooked and cam.g.rmem(RESUME, 4) == bytes(4)
                assert not sites["off"], [hex(x) for x in sites["off"][:20]]
                total = sum(cam.c["read_bytes"].values())
                print(f"[PASS] 1. unchanged card: 3 starts from RAM, {total} bytes read from the card, code stock while off")

        def t2():
            with Cam("t2") as cam:
                cam.key().ok("sd")
                cam.off().g.wmem(0x07104000, bytes([cam.g.rmem(0x07104000, 1)[0] ^ 1]))
                cam.key().ok("sd")
                assert cam.rd(CORE) == 64 + len(core) - 32 and all(cam.rd(f) == 0 for f in files)
                cam.off().key().ok("ram")
                a = KEEP + 1024 + 5000  # inside the first kept file
                cam.off().g.wmem(a, bytes([cam.g.rmem(a, 1)[0] ^ 1]))
                cam.key().ok("ram")
                assert sum(cam.rd(f) > 0 for f in files) == 1, cam.c["read_bytes"]
                cam.off().key().ok("ram")
                assert all(cam.rd(f) == 0 for f in files)
                cam.off().g.wmem(KEEP + 20, b"\xff\xff\xff\xff")
                cam.key().ok("ram")
                assert all(cam.rd(f) > 0 for f in files)
                print("[PASS] 2. damaged Core image / kept file / table: only the damaged part is read from the card")

        def t3():
            with Cam("t3") as cam:
                cam.key().ok("sd")
                cam.off().sd[CORE] = core2
                cam.key().ok("sd")
                assert "VIA" in vq.read_ring_log(cam.g) or b"VIA=RAM" in cam.g.rmem(0x07100000, len(core2) - 32)
                cam.off().key().ok("ram")
                assert "VIA=RAM" in vq.read_ring_log(cam.g), "new build not the one restarted from RAM"
                # same name and size, new time
                vp = "A:\\MODS\\timelaps.s5p"
                cam.off().sd[vp] = s5p(b"\x00\x20\x70\x47" + bytes(len(cam.sd[vp]) - 36))
                vq.FILE_TIMES[vp] = (2026, 12, 2, 3, 4, 5)
                cam.sd[LUT] = lut2
                vq.FILE_TIMES[LUT] = (2026, 12, 2, 3, 4, 6)
                cam.key().ok("ram")
                assert cam.rd(vp) == len(cam.sd[vp]) and cam.rd("A:\\MODS\\v_patch.s5p") == 0
                assert lut_in_ram(cam) == "Two"
                # rewritten by the Core itself: same size, same time
                new = s5p(b"\x00\x20\x70\x47" + b"\x55" * (len(cam.sd[vp]) - 36))
                cam.g.wmem(STR_BUF, vp.encode() + b"\0")
                cam.g.wmem(0x0A010000, new)
                _, rc = vq.run_thumb(cam.g, int(syms["s5_file_write_all"], 16) | 1, STACK, {TRAP}, cam.h,
                                     r0=STR_BUF, r1=0x0A010000, r2=len(new), lr=TRAP)
                assert rc == 0 and cam.sd[vp] == new
                cam.off().key().ok("ram")
                assert cam.rd(vp) == len(new), "stale kept copy used after a rewrite"
                print("[PASS] 3. new Core / plugin / LUT on the card, or rewritten over USB: the new content runs")

        def t4():
            with Cam("t4") as cam:
                cam.key().ok("sd")
                cam.off()
                full = dict(cam.sd)
                cam.sd.clear()
                cam.key().key()
                assert not cam.loaded() and cam.armed()
                cam.sd["A:\\DCIM\\X.JPG"] = b"x"
                cam.soft_key()
                assert not cam.loaded()
                cam.sd.update(full)
                cam.key().ok("sd")  # the soft key ran the loader's search, so the loader decides
                cam.off()
                cam.sd.clear()
                cam.key()
                cam.sd.update(full)
                cam.key().ok("ram")
                print("[PASS] 4. no card / no Luminol on the card: stock; card back: Luminol back")

        def t5():
            with Cam("t5") as cam:
                cam.key().ok("sd")
                cam.off().g.wmem(GUARD + 4, struct.pack("<I", 1))
                cam.key().ok("sd")
                cam.off().g.wmem(GUARD + 4, struct.pack("<I", 2))
                cam.key().key()
                assert cam.g.rmem(ENV + 12, 2) == b"\x00\x01" and cam.g.rmem(KEY_GATE, 4) == loader_bl
                print("[PASS] 5. earlier failed start: loader; two: safe mode, nothing starts")

        def t6():
            with Cam("t6") as cam:
                cam.key().ok("sd")
                cam.off().soft_key().ok("sd")
                cam.off()
                assert cam.armed()
                cam.key().ok("ram")
                cam.off().sd[CORE] = core2
                cam.soft_key().ok("sd")
                cam.off().key().ok("ram")
                old = ROOT.parent / "oncam_1231" / "SD" / "S5_DK.BIN"  # a Core without this feature, when at hand
                if old.is_file():
                    cam.off().sd[CORE] = old.read_bytes()
                    cam.soft_key()
                    assert cam.loaded()
                    cam.off().key()
                    assert cam.loaded() and cam.rd(CORE) == old.stat().st_size, cam.c["read_bytes"]
                    cam.off().sd[CORE] = core
                    cam.key().ok("sd")
                    cam.off().key().ok("ram")
                print(f"[PASS] 6. soft key first, other build on the card (older Core tested: {old.is_file()})")

        def t7():
            with Cam("t7") as cam:
                cam.sd["A:\\MODS\\big1.s5p"] = s5p(b"\x00\x20\x70\x47", 380 * 1024)
                cam.sd["A:\\MODS\\big2.s5p"] = s5p(b"\x00\x20\x70\x47", 400 * 1024)
                cam.sd[LIST] += b"big1.s5p\nbig2.s5p\n"
                cam.key().ok("sd", 5)
                for _ in range(2):
                    cam.off().key().ok("ram", 5)
                print("[PASS] 7. large plugins take the space back; starts still work")

        tests = [t1, t2, t3, t4, t5, t6, t7]
        # Independent QEMU instances: run them in a few processes
        ctx = multiprocessing.get_context("fork")
        failed = []
        for i in range(0, len(tests), 4):
            procs = [ctx.Process(target=t, name=t.__name__) for t in tests[i:i + 4]]
            for p in procs:
                p.start()
            for p in procs:
                p.join()
                if p.exitcode != 0:
                    failed.append(p.name)
        assert not failed, f"failed: {failed}"

    print("[DONE] fast-wake tests passed")


if __name__ == "__main__":
    main()
