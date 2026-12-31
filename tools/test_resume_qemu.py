#!/usr/bin/env python3
"""Fast wake (sdk/src/s5_resume.c) QEMU test: Core and start-up store kept in RAM while DRAM is in self-refresh.

Every scenario starts from a cold boot off the virtual card. A session arms the next fast start only
after its heartbeat has compared the store with the card.
  1. Unchanged card: three starts from RAM without reading a single byte from the card; same hooks;
     every code site is back to stock while powered off; the start waits (at most 700 ms)
     until the camera has set up postboot1 (and postboot3 if it is read from NAND again); without any key the heartbeat starts it.
  2. Damaged RAM: Core image -> loader; one stored file -> only that file is read; store table -> all are.
  3. Changed card (Core, plugin, LUT, plugin list): this start runs the old content, the next one the new.
  4. No card / card without Luminol: runs once from RAM and writes nothing; the next start is stock;
     card back: Luminol back.
  5. Boot-loop breaker: one failed start -> loader; two -> safe mode, nothing starts.
  6. Soft key first: the loader starts the Core and both call sites are put back.
  7. Plugins that need the store's memory get it; starts still work (from the card).
  8. Powered off before the check finished: the next start reads the card.
  9. Settings saved in a RAM session are what the next RAM start uses.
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
HEARTBEAT, TICK = 0x06475E62, 0x08AB6394
ENV, GUARD, RESUME, STUB, HB_STUB, STORE = 0x070FC000, 0x07202000, 0x070FE000, 0x070FE800, 0x070FE880, 0x07140000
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
                for pc in [SOFT_GATE + 4, KEY_GATE + 4, HEARTBEAT + 4, 0x0685942E, *self.h]:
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

            def beat(self, n=1, ms=100):
                for _ in range(n):
                    t = struct.unpack("<I", self.g.rmem(TICK, 4))[0] + ms
                    self.g.wmem(TICK, struct.pack("<I", t))
                    k = self.c["orig_ui_heartbeat"]
                    vq.run_thumb(self.g, HEARTBEAT, STACK, {HEARTBEAT + 4}, self.h)
                    assert self.c["orig_ui_heartbeat"] == k + 1, "stock heartbeat not called exactly once"
                return self

            def checked(self, same=True):
                self.beat(80)
                log = vq.read_ring_log(self.g)
                assert ("card checked: same" in log) == same and ("card changed" in log) != same, log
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
                self.c["images_ready"] = 0  # the camera clears these flags at every start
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

        def fresh(cam):
            cam.key().ok("sd")
            return cam.checked()

        def off_armed(cam):
            cam.off()
            assert cam.armed() and cam.g.rmem(HEARTBEAT, 4) == bl_word(HEARTBEAT, HB_STUB)
            return cam

        def ram(cam, n=len(PLUGINS)):
            finds = cam.c["fs_find"]
            line = cam.key().ok("ram", n)
            assert not any(cam.c["read_bytes"].values()) and cam.c["fs_find"] == finds, cam.c["read_bytes"]
            a, b = line.split("kept=")[1].split()[0].split("/")
            assert a == b and int(a) > 5, line
            return line

        def t1():
            with Cam("t1") as cam:
                fresh(cam)
                assert lut_in_ram(cam) == "One"
                for turn in range(3):
                    hooked = cam.g.rmem(KEY_GATE, 4), cam.g.rmem(HEARTBEAT, 4)
                    off_armed(cam)
                    img = bytearray(cam.g.rmem(BASE, code_end))
                    for a in (KEY_GATE, HEARTBEAT):
                        img[a - BASE:a - BASE + 4] = prog[a - BASE:a - BASE + 4]
                    diff = [hex(BASE + i) for i in range(0, code_end, 4) if img[i:i + 4] != prog[i:i + 4]]
                    assert not diff, diff[:20]
                    cam.beat(3)
                    assert not cam.loaded()  # images not set up yet
                    if turn == 2:            # ready once, then switched off and on again before the start
                        cam.c["images_ready"] = 0x02
                        cam.g.wmem(TICK, struct.pack("<I", 100))
                        cam.beat(1, 10)
                        assert not cam.loaded()
                        cam.c["images_ready"] = 0
                        cam.beat(3)
                        assert not cam.loaded(), "used the ready note of the previous boot"
                    cam.c["images_ready"] = 0x02    # postboot1 only; the rest comes later
                    cam.c["images_kept"] = turn != 1  # turn 1: postboot3 will be read from NAND again
                    d, finds = cam.c["dly_tsk"], cam.c["fs_find"]
                    if turn == 2:            # no key at all (shutter held down): the heartbeat starts it
                        cam.clear()
                        cam.beat(1)
                        line = cam.ok("ram")
                        assert not any(cam.c["read_bytes"].values()) and cam.c["fs_find"] == finds
                    else:                    # turn 1: never ready -> waits 700 ms, then starts
                        line = ram(cam)
                    waited = cam.c["dly_tsk"] - d
                    assert waited >= 70 if turn == 1 else waited < 10, waited
                    w = [int(x) for x in line.split("wake=")[1].split()[0].split(",")]
                    assert w[0] and w[3] >= w[2] >= w[0] and (w[1] == 0) == (turn == 1) and w[4] == (turn == 2), line
                    cam.beat(3)
                    assert "stages=" not in vq.read_ring_log(cam.g)
                    cam.c["images_ready"] = 0x7FFFFFFF
                    cam.beat(3)
                    st = [int(x, 16) for x in vq.read_ring_log(cam.g).split("stages=")[1].split()[0].split(",")]
                    assert all(st) and st[3] > st[0], st
                    assert lut_in_ram(cam) == "One" and cam.g.rmem(RESUME, 4) == bytes(4)
                    assert (cam.g.rmem(KEY_GATE, 4), cam.g.rmem(HEARTBEAT, 4)) == hooked
                    cam.checked()
                print("[PASS] 1. unchanged card: 3 starts from RAM, 0 bytes read from the card, code stock while off")

        def t2():
            with Cam("t2") as cam:
                fresh(cam)
                off_armed(cam).g.wmem(0x07104000, bytes([cam.g.rmem(0x07104000, 1)[0] ^ 1]))
                cam.key().ok("sd")
                cam.checked()
                off_armed(cam)
                n, used = struct.unpack("<II", cam.g.rmem(STORE + 8, 8))
                ents = [struct.unpack("<IiIIIII", cam.g.rmem(STORE + 24 + 28 * i, 28)) for i in range(n)]
                big = max(ents, key=lambda e: e[2])
                a = STORE + 2048 + big[4] + 5000
                cam.g.wmem(a, bytes([cam.g.rmem(a, 1)[0] ^ 1]))
                cam.key().ok("ram")
                assert sum(v > 0 for v in cam.c["read_bytes"].values()) == 1, cam.c["read_bytes"]
                cam.checked()
                off_armed(cam)
                ram(cam)
                cam.checked()
                off_armed(cam).g.wmem(STORE + 8, b"\xff\xff\xff\xff")
                cam.key().ok("ram")
                assert all(cam.rd(f) > 0 for f in files), cam.c["read_bytes"]
                cam.checked()
                print("[PASS] 2. damaged Core image / stored file / table: the damaged part comes from the card")

        def t3():
            with Cam("t3") as cam:
                vp = "A:\\MODS\\timelaps.s5p"

                def turn(change):
                    fresh(cam)
                    off_armed(cam)
                    change()
                    ram(cam)                       # old content
                    cam.checked(same=False).off()
                    assert not cam.armed()
                    cam.key()                      # new content, from the card

                def new_core():
                    cam.sd[CORE] = core2
                turn(new_core)
                cam.ok("sd")
                assert b"VIA=RAM" in cam.g.rmem(0x07100000, len(core2) - 32)

                def new_lut():
                    cam.sd[LUT] = lut2
                    vq.FILE_TIMES[LUT] = (2026, 12, 2, 3, 4, 6)
                cam.off()
                turn(new_lut)
                assert lut_in_ram(cam) == "Two"

                def new_plugin():
                    cam.sd[vp] = s5p(b"\x00\x20\x70\x47" + bytes(len(cam.sd[vp]) - 36))
                    vq.FILE_TIMES[vp] = (2026, 12, 2, 3, 4, 5)
                cam.off()
                turn(new_plugin)
                assert cam.rd(vp) == len(cam.sd[vp])

                def new_list():
                    cam.sd[LIST] = b"lut17.s5p\n"
                cam.off()
                turn(new_list)
                cam.ok("sd", 1)
                # rewritten by the Core itself (USB): next start reads the card
                cam.checked()
                new = s5p(b"\x00\x20\x70\x47" + b"\x55" * (len(cam.sd[vp]) - 36))
                cam.g.wmem(STR_BUF, vp.encode() + b"\0")
                cam.g.wmem(0x0A010000, new)
                _, rc = vq.run_thumb(cam.g, int(syms["s5_file_write_all"], 16) | 1, STACK, {TRAP}, cam.h,
                                     r0=STR_BUF, r1=0x0A010000, r2=len(new), lr=TRAP)
                assert rc == 0 and cam.sd[vp] == new
                cam.off()
                assert not cam.armed()
                print("[PASS] 3. new Core / LUT / plugin / list: old content once, new content on the next start")

        def t4():
            with Cam("t4") as cam:
                fresh(cam)
                full = dict(cam.sd)
                for other in ({}, {"A:\\DCIM\\X.JPG": b"x"}):
                    off_armed(cam)
                    cam.sd.clear()
                    cam.sd.update(other)
                    cam.key().ok("ram")
                    rc = vq.run_thumb(cam.g, int(syms["s5_kv_flush"], 16) | 1, STACK, {TRAP}, cam.h, lr=TRAP)[1]
                    assert rc != 0
                    cam.checked(same=False).off()
                    assert cam.sd == other, "wrote to a card without Luminol"
                    assert not cam.armed()
                    cam.key().key()
                    assert not cam.loaded()
                    cam.sd.clear()
                    cam.sd.update(full)
                    fresh(cam)
                off_armed(cam)
                ram(cam)
                print("[PASS] 4. no card / no Luminol on the card: once from RAM, nothing written, then stock")

        def t5():
            with Cam("t5") as cam:
                fresh(cam)
                off_armed(cam).g.wmem(GUARD + 4, struct.pack("<I", 1))
                cam.key().ok("sd")
                cam.checked()
                off_armed(cam).g.wmem(GUARD + 4, struct.pack("<I", 2))
                cam.key().key()
                assert cam.g.rmem(ENV + 12, 2) == b"\x00\x01" and cam.g.rmem(KEY_GATE, 4) == loader_bl
                assert cam.g.rmem(HEARTBEAT, 4) == prog[HEARTBEAT - BASE:HEARTBEAT - BASE + 4]
                print("[PASS] 5. earlier failed start: loader; two: safe mode, nothing starts")

        def t6():
            with Cam("t6") as cam:
                fresh(cam)
                off_armed(cam).beat(2).soft_key().ok("sd")
                assert cam.g.rmem(RESUME, 4) == bytes(4)
                cam.checked()
                off_armed(cam)
                ram(cam)
                old = ROOT.parent / "oncam_1231" / "SD" / "S5_DK.BIN"  # a Core without this feature, when at hand
                if old.is_file():
                    cam.checked()
                    off_armed(cam).sd[CORE] = old.read_bytes()
                    cam.soft_key()
                    assert cam.loaded()
                    cam.off().key()
                    assert cam.loaded() and cam.rd(CORE) >= old.stat().st_size, cam.c["read_bytes"]
                print(f"[PASS] 6. soft key first (older Core on the card tested: {old.is_file()})")

        def t7():
            with Cam("t7") as cam:
                cam.sd["A:\\MODS\\big1.s5p"] = s5p(b"\x00\x20\x70\x47", 380 * 1024)
                cam.sd["A:\\MODS\\big2.s5p"] = s5p(b"\x00\x20\x70\x47", 400 * 1024)
                cam.sd[LIST] += b"big1.s5p\nbig2.s5p\n"
                for _ in range(3):
                    cam.key().ok("sd", 5)
                    cam.beat(60).off()
                    assert not cam.armed()
                print("[PASS] 7. large plugins take the space; starts work from the card")

        def t8():
            with Cam("t8") as cam:
                cam.key().ok("sd")
                cam.beat(5).off()
                assert not cam.armed()
                fresh(cam)
                off_armed(cam)
                ram(cam)
                cam.off()
                assert not cam.armed()
                cam.key().ok("sd")
                print("[PASS] 8. off before the check: the next start reads the card")

        def t9():
            with Cam("t9") as cam:
                fresh(cam)
                off_armed(cam)
                ram(cam)
                cam.checked()
                rc = vq.run_thumb(cam.g, int(syms["s5_kv_flush"], 16) | 1, STACK, {TRAP}, cam.h, lr=TRAP)[1]
                assert rc == 0
                kv = {k: v for k, v in cam.sd.items() if "S5_UD" in k}
                assert kv
                off_armed(cam)
                ram(cam)
                cam.checked()
                rc = vq.run_thumb(cam.g, int(syms["s5_kv_flush"], 16) | 1, STACK, {TRAP}, cam.h, lr=TRAP)[1]
                gen = [struct.unpack("<I", v[8:12])[0] for k, v in cam.sd.items() if "S5_UD" in k]
                assert rc == 0 and max(gen) == max(struct.unpack("<I", v[8:12])[0] for v in kv.values()) + 1, gen
                off_armed(cam)
                ram(cam)
                print("[PASS] 9. settings saved in a RAM session carry over to the next RAM start")

        tests = [t1, t2, t3, t4, t5, t6, t7, t8, t9]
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
