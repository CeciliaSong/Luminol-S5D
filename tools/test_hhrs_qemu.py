#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for hhrs.s5p v3 (High Resolution: handheld + exposure range).

Runs the real S5_DK.BIN + hhrs.s5p against stock MC801 V2.90 03/05/07 and drives the real
Luminol menu through the stock physical key gate 0x06642F5C:

  1. Boot: fingerprints pass, 8 hooks installed, exposure limits extended (default ON), and a
     leftover hidden 16-frame handheld setting (store 0x062AFD48 / mirror 0x08CC57C8) is cleared.
  2. Handheld OFF: the hooked IBIS gate (call 0x066866F8 -> stock 0x066866D0) still blocks IBIS
     in High Resolution (stock behaviour).
  3. Handheld ON (menu): IBIS allowed only for the stock 8-frame plan (0x501/0x20000/8) and the
     cold-boot empty plan; blocked for 0x502/16 frames, other routes, or IBIS off.
  4. MODE2: menu getter reports MODE2, setter ignored; frame command and fusion request get MODE2.
  5. Handheld OFF again: stock gate + stock menu getter.
  6. Exposure OFF/ON via menu restores/extends every limit site.
  7. Hot unload restores all eight call sites, every limit site and the 16-frame mirror.
  8. Core heartbeat re-syncs the AF-ON zoom mirror 0x08CC57E1 from 0x062AFD61.
  9. 16-frame experiment (RAM only): the plan selector sees mirror 0x08CC57C8 = 1 only inside High
     Resolution, the persistent store 0x062AFD48 is never written, OFF / leaving HRS / unload restore.
"""

from __future__ import annotations

import argparse
import json
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
DEVKIT_ROOT = TOOLS_DIR.parent
sys.path.insert(0, str(TOOLS_DIR))

import verify_qemu as vq  # noqa: E402

RET_TRAP = 0x0A003F00
SCRATCH = 0x0A120000
VA_HANDHELD = 0x08CC57C8   # hidden handheld mirror (0x502 / 16 frames)
VA_HH_STORE = 0x062AFD48   # hidden handheld store
VA_MOTION_STORE = 0x062AFD47
VA_HRS_ACTIVE = 0x08CC57C2
VA_IBIS_REQ = 0x08CC1831
VA_PLAN = 0x08CD0940
CS_GATE, CS_MOTION_GET, CS_MOTION_SET = 0x066866F8, 0x065DBF18, 0x068AB4FE
CS_FRAME_CMD, CS_FUSION = 0x067C37EA, 0x0679E712
CS_PLAN_A, CS_PLAN_B, STOCK_PLAN_SEL = 0x06819230, 0x0681949A, 0x0681901A
CALL_SITES = [CS_GATE, CS_MOTION_GET, CS_MOTION_SET, CS_FRAME_CMD, CS_FUSION, CS_PLAN_A, CS_PLAN_B]
VA_SHUTTER_MIRROR = 0x06782F7E
STOCK_MOTION_SET, STOCK_FRAME_CMD, STOCK_FUSION = 0x064666EE, 0x067C4E42, 0x06665684
LIMIT_SITES = [0x064AE3BC, 0x06453076, 0x06453264, 0x06453268, 0x0645334E, 0x06453352,
               0x06457AA4, 0x06457AAC, 0x0645ED10, 0x067843D0]
K_SET, K_UP, K_DOWN, K_LEFT, K_Q = 0x10, 0x04, 0x08, 0x01, 0x2000


def main() -> None:
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description="hhrs.s5p QEMU E2E"))
    args = ap.parse_args()
    t0 = time.perf_counter()
    qemu_bin = vq.resolve_qemu_bin(args.qemu)
    mod_man = json.loads(args.mod_manifest.read_text(encoding="utf-8"))
    exp = mod_man["exported_symbols"]
    ledger_addr = int(exp["g_plugin_ledger"], 16)
    unload_fn = int(exp["s5_plugin_unload"], 16) | 1

    with tempfile.TemporaryDirectory(prefix="s5-hhrs-qemu-") as td:
        td_path = Path(td)
        unpack_dir = td_path / "unpacked"
        subprocess.run([
            "node", str(DEVKIT_ROOT / "tools" / "pack_from_safe_updater.mjs"),
            "--unpack", "--in", str(args.firmware), "--out-dir", str(unpack_dir), "--indices", "3,5,7",
        ], check=True)
        prog = (unpack_dir / "03_program.bin").read_bytes()
        loads = [
            (unpack_dir / "03_program.bin", 0x06280000),
            (unpack_dir / "05_postboot1.bin", 0x07267000),
            (unpack_dir / "07_postboot3.bin", 0x07707000),
        ]
        sd = {
            "A:\\S5_DK.BIN": args.mod_bin.read_bytes(),
            "A:\\MODS\\LIST.TXT": b"hhrs.s5p\n",
            "A:\\MODS\\hhrs.s5p": (args.mods_dir / "hhrs.s5p").read_bytes(),
        }

        def stock32(va: int) -> int:
            return struct.unpack_from("<I", prog, va - 0x06280000)[0]

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.bp(RET_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)
            vg = vq.OpenVGCanvas(960, 640)
            h, _counts, _canvas = vq.make_hle(sd, vg)
            calls = {"motion_set": 0, "frame_cmd": 0, "fusion": 0}

            def hle_count(name: str, ret: int = 0):
                def _f(gg) -> None:
                    calls[name] += 1
                    gg.wreg(0, ret)
                return _f

            h[STOCK_MOTION_SET] = hle_count("motion_set")
            h[STOCK_FRAME_CMD] = hle_count("frame_cmd")
            h[STOCK_FUSION] = hle_count("fusion")
            seen_mirror: list[int] = []

            def hle_plan_sel(gg) -> None:
                m = gg.rmem(VA_HANDHELD, 1)[0]
                seen_mirror.append(m)
                gg.wreg(0, 0x502 if m == 1 else 0x501)

            h[STOCK_PLAN_SEL] = hle_plan_sel
            for a in list(h) + [0x064759CA, 0x06642F60, 0x0685942E, 0x06475E66]:
                g.bp(a)

            g.wmem(VA_HH_STORE, b"\x01")   # leftover from a v2 test build
            g.wmem(VA_HANDHELD, b"\x01")
            g.wmem(VA_HRS_ACTIVE, b"\x00")
            # Stock keeps the capture callback slot set while idle in HRS (DC-S5D boot straight into HRS):
            # it must NOT count as busy, or the plugin refuses to start.
            g.wmem(0x08AA7EF8, struct.pack("<I", 0x067FC1B7))
            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1 and led["records"][0]["name"] == "hhrs.s5p", f"load failed: {led}"
            assert "R" in led["trace"], f"boot trace: {led}"

            def r8(va: int) -> int:
                return g.rmem(va, 1)[0]

            def r16(va: int) -> int:
                return struct.unpack("<H", g.rmem(va, 2))[0]

            def r32(va: int) -> int:
                return struct.unpack("<I", g.rmem(va, 4))[0]

            def bl_target(cs: int) -> int:
                hw1, hw2 = r16(cs), r16(cs + 2)
                assert (hw1 & 0xF800) == 0xF000 and (hw2 & 0xD000) == 0xD000, f"no BL at 0x{cs:08X}"
                s_ = (hw1 >> 10) & 1
                i1 = 1 ^ (((hw2 >> 13) & 1) ^ s_)
                i2 = 1 ^ (((hw2 >> 11) & 1) ^ s_)
                imm = (s_ << 24) | (i1 << 23) | (i2 << 22) | ((hw1 & 0x3FF) << 12) | ((hw2 & 0x7FF) << 1)
                if s_:
                    imm -= 1 << 25
                return cs + 4 + imm

            def call(cs: int, r0: int = 0, r1: int = 0, r2: int = 0) -> int:
                _, rc = vq.run_thumb(g, bl_target(cs) | 1, 0x0A002FF0, {RET_TRAP}, h,
                                     r0=r0, r1=r1, r2=r2, lr=RET_TRAP)
                return rc

            def key(b0: int = 0) -> None:
                pkt = bytearray(0x58)
                struct.pack_into("<I", pkt, 4, b0)
                g.wmem(0x0A002FF0 + 0x48, bytes(pkt))
                vq.run_thumb(g, 0x06642F5C, 0x0A002FF0, {0x06642F60}, h)

            def press(*keys: int) -> None:
                for k in keys:
                    key(k)
                    key(0)

            def limits_extended() -> bool:
                return (r32(0x064AE3BC) == 0xFFFFFA00 and r32(0x067843D0) == 0xFFFFFA00 and
                        r16(0x06453076) == 0x2C2A and r16(0x06453268) == 0x242A and
                        r16(0x06457AA4) == 0x2C24 and r16(0x0645ED10) == 0x2C24)

            def limits_stock() -> bool:
                return all(r32(va) == stock32(va) for va in LIMIT_SITES)

            def plan(mode: int, route: int, frames: int) -> None:
                g.wmem(VA_PLAN, struct.pack("<6I", mode, route, 0, 0, 0, frames))

            # 1. boot
            assert (r8(VA_HH_STORE), r8(VA_HANDHELD)) == (0, 0), "leftover 16-frame handheld flag not cleared"
            for cs in CALL_SITES:
                assert r32(cs) != stock32(cs), f"call site 0x{cs:08X} not hooked"
            assert r32(VA_SHUTTER_MIRROR) != stock32(VA_SHUTTER_MIRROR), "shutter mirror not hooked"
            assert limits_extended(), "exposure limits not extended at boot"
            print("[PASS] Test 1 (boot: 8 hooks, limits extended, hidden 0x502 flag cleared)")

            # 2. handheld OFF: stock gate blocks IBIS in High Resolution
            g.wmem(VA_HRS_ACTIVE, b"\x01")
            g.wmem(VA_IBIS_REQ, b"\x01")
            plan(0x501, 0x20000, 8)
            assert call(CS_GATE) == 1, "handheld OFF must keep the stock IBIS block"
            print("[PASS] Test 2 (handheld OFF: stock IBIS block in High Resolution)")

            # 3. handheld ON via the menu
            vq.run_thumb(g, 0x0685942A, 0x0A002FF0, {0x0685942E}, h, r0=0, r1=1)
            key(0)
            press(K_SET)               # root -> 高分辨率 page
            press(K_SET, K_UP, K_SET)  # row 0 drawer -> 开启 -> confirm
            assert call(CS_GATE) == 0, "8-frame plan: IBIS should be allowed"
            plan(0, 0, 0)
            assert call(CS_GATE) == 0, "cold boot empty plan: IBIS should be allowed"
            plan(0x100, 0x20000, 0)
            assert call(CS_GATE) == 0, "entry refresh before the 8-frame plan: IBIS should be allowed"
            plan(0x502, 0x20000, 16)
            assert call(CS_GATE) == 1, "16-frame 0x502 plan must stay blocked"
            plan(0x501, 0x10000, 8)
            assert call(CS_GATE) == 1, "foreign capture route must stay blocked"
            plan(0x501, 0x20000, 8)
            g.wmem(VA_IBIS_REQ, b"\x00")
            assert call(CS_GATE) == 1, "IBIS switched off in the camera must stay off"
            g.wmem(VA_IBIS_REQ, b"\x01")
            g.wmem(VA_HRS_ACTIVE, b"\x00")
            assert call(CS_GATE) == 0, "outside High Resolution the stock gate passes"
            g.wmem(VA_HRS_ACTIVE, b"\x01")
            print("[PASS] Test 3 (handheld ON: IBIS only for the stock 8-frame plan)")

            # 4. MODE2
            assert call(CS_MOTION_GET) == 1, "menu getter should report MODE2"
            n = calls["motion_set"]
            call(CS_MOTION_SET, r0=0)
            assert calls["motion_set"] == n, "stock motion setter must be skipped while handheld is on"
            g.wmem(SCRATCH, bytes(16))
            call(CS_FRAME_CMD, r0=SCRATCH, r1=7, r2=0)
            assert calls["frame_cmd"] >= 1 and r16(SCRATCH + 4) == 1, "frame command not set to MODE2"
            g.wmem(SCRATCH + 0x200, struct.pack("<I", 0x501))
            g.wmem(SCRATCH + 0x100, struct.pack("<IIIB3x", SCRATCH + 0x200, 0, 0, 0))
            call(CS_FUSION, r0=1, r1=0x0679DFEB, r2=SCRATCH + 0x100)
            assert calls["fusion"] >= 1 and r8(SCRATCH + 0x10C) == 1, "fusion request not set to MODE2"
            print("[PASS] Test 4 (MODE2: menu getter, setter skipped, frame command, fusion request)")

            # 5. handheld OFF
            press(K_SET, K_DOWN, K_SET)
            assert call(CS_GATE) == 1, "handheld OFF must restore the stock IBIS block"
            g.wmem(VA_MOTION_STORE, b"\x00")
            assert call(CS_MOTION_GET) == 0, "handheld OFF must report the stock motion setting"
            n = calls["motion_set"]
            call(CS_MOTION_SET, r0=1)
            assert calls["motion_set"] == n + 1, "handheld OFF must forward the stock setter"
            g.wmem(SCRATCH + 0x100, struct.pack("<IIIB3x", SCRATCH + 0x200, 0, 0, 0))
            call(CS_FUSION, r0=1, r1=0x0679DFEB, r2=SCRATCH + 0x100)
            assert r8(SCRATCH + 0x10C) == 0, "handheld OFF must keep the stock MODE1 fusion"
            print("[PASS] Test 5 (handheld OFF: stock gate, menu and fusion)")

            # 6. exposure range toggle (row 1)
            g.wmem(VA_HRS_ACTIVE, b"\x00")
            press(K_DOWN, K_SET, K_DOWN, K_SET)
            assert limits_stock(), "exposure OFF did not restore every limit site"
            press(K_SET, K_UP, K_SET)
            assert limits_extended(), "exposure ON did not extend the limits"
            print("[PASS] Test 6 (exposure range OFF/ON restores/extends every site)")

            # 9. 16-frame experiment (row 2, RAM only); cursor is on row 1 after test 6
            g.wmem(VA_HRS_ACTIVE, b"\x01")
            assert call(CS_PLAN_A) == 0x501 and r8(VA_HANDHELD) == 0, "experiment OFF must keep the 8-frame plan"
            press(K_DOWN, K_SET, K_UP, K_SET)
            assert call(CS_PLAN_A) == 0x502 and seen_mirror[-1] == 1, "selector A did not see the 16-frame mirror"
            assert call(CS_PLAN_B) == 0x502, "selector B did not see the 16-frame mirror"
            assert r8(VA_HH_STORE) == 0, "persistent store 0x062AFD48 must never be written"
            g.wmem(SCRATCH + 0x200, struct.pack("<I", 0x502))
            g.wmem(SCRATCH + 0x100, struct.pack("<IIIB3x", SCRATCH + 0x200, 0, 0, 0))
            call(CS_FUSION, r0=1, r1=0x0679DFEB, r2=SCRATCH + 0x100)
            assert r8(SCRATCH + 0x10C) == 0, "stock handheld fusion request must not be modified"
            g.wmem(VA_HRS_ACTIVE, b"\x00")
            assert call(CS_PLAN_A) == 0x501 and r8(VA_HANDHELD) == 0, "leaving HRS must restore the mirror"
            g.wmem(VA_HRS_ACTIVE, b"\x01")
            assert call(CS_PLAN_A) == 0x502, "re-entering HRS must select 16 frames again"
            press(K_SET, K_DOWN, K_SET)
            assert r8(VA_HANDHELD) == 0, "switching the experiment OFF must restore the mirror at once"
            assert call(CS_PLAN_A) == 0x501, "experiment OFF must select the 8-frame plan"
            press(K_SET, K_UP, K_SET)
            assert call(CS_PLAN_B) == 0x502 and r8(VA_HANDHELD) == 1
            assert r8(VA_HH_STORE) == 0, "persistent store 0x062AFD48 must never be written"
            print("[PASS] Test 9 (16-frame experiment: RAM mirror only in HRS, store untouched, OFF restores)")

            # 7. hot unload (experiment still ON: the mirror must go back to the store value)
            press(K_LEFT, K_Q)
            g.wmem(SCRATCH + 0x400, b"hhrs.s5p\x00")
            _, rc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=SCRATCH + 0x400, lr=RET_TRAP)
            assert rc == 0, f"unload rc={rc}"
            for cs in CALL_SITES + [VA_SHUTTER_MIRROR]:
                assert r32(cs) == stock32(cs), f"unload left 0x{cs:08X} patched"
            assert limits_stock(), "unload did not restore the limits"
            assert (r8(VA_HANDHELD), r8(VA_HH_STORE)) == (0, 0), "unload did not restore the handheld mirror"
            print("[PASS] Test 7 (hot unload restores 8 call sites, all limits and the 16-frame mirror)")

            # 8. Core: AF-ON zoom mirror 0x08CC57E1 is re-synced from its store 0x062AFD61 (stock setter
            #    semantics) by the uiTSK heartbeat, ~2.5 Hz.
            g.wmem(0x062AFD61, b"\x01")
            g.wmem(0x08CC57E1, b"\x00")
            t_ms = 1000
            for _ in range(24):
                t_ms += 60
                g.wmem(0x08AB6394, struct.pack("<I", t_ms))
                vq.run_thumb(g, 0x06475E62, 0x0A002FF0, {0x06475E66}, h)
            assert g.rmem(0x08CC57E1, 1)[0] == 1, "Core did not re-sync the AF-ON mirror"
            # Second AF-ON gate: function-ID mirrors 0x08CC5538/553A/561A stuck at 0x8b after a cold boot
            g.wmem(0x062AFAB8, struct.pack("<HH", 0x1C, 0xF1))
            g.wmem(0x062AFB9A, struct.pack("<H", 0x51))
            g.wmem(0x08CC5538, struct.pack("<HH", 0x8B, 0x8B))
            g.wmem(0x08CC561A, struct.pack("<H", 0x8B))
            for _ in range(24):
                t_ms += 60
                g.wmem(0x08AB6394, struct.pack("<I", t_ms))
                vq.run_thumb(g, 0x06475E62, 0x0A002FF0, {0x06475E66}, h)
            assert struct.unpack("<HHH", g.rmem(0x08CC5538, 4) + g.rmem(0x08CC561A, 2)) == (0x1C, 0xF1, 0x51), \
                "Core did not re-sync the AF-ON function-ID mirrors"
            print("[PASS] Test 8 (Core heartbeat re-syncs AF-ON mirrors 0x08CC57E1 and function IDs 5538/553A/561A)")

    print(f"[DONE] ALL 9/9 hhrs.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
