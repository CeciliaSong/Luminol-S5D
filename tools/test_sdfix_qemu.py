#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for sd_fix.s5p (lean ABI v2 port of LumiMod/Luminol PR #103).

Runs the real S5_DK.BIN + sd_fix.s5p against stock MC801 V2.90 03/05/07 with a seeded slot 1
(UHS-I SDR50 stuck at 200 mA, stale 0x41 mode cache) and an empty slot 2; SDD entry points are
HLE-stubbed. Test cases follow the upstream test_sdfix_qemu.py, minus the Wi-Fi policy hook.

  1. Boot: fingerprints OK, 0 SDD_Ioctl calls during init; the boot upgrade waits 3 s on the
     Core tick, then SDD_Ioctl(0x33) 3 -> 2 lands on 600 mA (0x24) and the cache goes 0x41 -> 0x21.
  2. Real stock 0x064BBE66..0x064BBEA2 group-4 code through the hook: 800 mA = 0x34,
     400 mA = 0x14, nothing supported = 0x04, UHS-II accepts 0x40 = 0x46.
  3. Slot 1 re-init hook (0x063CA3AE): the 0x41 the caller writes after the BL returns is put
     back to 0x21 on the next tick.
  4. Playback remount guard (0x064335AA): mode 2 skipped for UHS-I slot 1 and slot 2; mode 1,
     a real UHS-II card (OCR[29] = 1) and an unpopulated OCR pass through; 回放提速 OFF passes
     mode 2 through. The page renders with 0 OpenVG state leaks.
  5. Hot-unload: cache back to 0x41, all 3 stock BLs byte-exact, tick slot released.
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

from elftools.elf.elffile import ELFFile

TOOLS_DIR = Path(__file__).resolve().parent
DEVKIT_ROOT = TOOLS_DIR.parent
sys.path.insert(0, str(TOOLS_DIR))

import verify_qemu as vq  # noqa: E402

RET_TRAP = 0x0A003F00

VA_SDD_IOCTL        = 0x063BFE16
VA_SDDS_SET_FUNC    = 0x064BB53A
VA_FS_SET_BUS_MODE  = 0x06427E60
VA_HOOK_GRP4_ENTRY  = 0x064BBE66
VA_HOOK_GRP4_BL     = 0x064BBE6A
VA_HOOK_GRP4_EXIT   = 0x064BBEA2
VA_HOOK_S1_BL       = 0x063CA3AE
VA_HOOK_PB_BL       = 0x064335AA
VA_SLOT1_HANDLE     = 0x08AB07A4
VA_SLOT2_HANDLE     = 0x08AB076C
VA_SLOT1_CTX        = 0x08AF57C8
VA_SLOT2_CTX        = 0x08AF5BF0
VA_SLOT1_MODE_CACHE = 0x08AB07A0


def elf_sym(elf_path: Path, name: str) -> int:
    with elf_path.open("rb") as f:
        for s in ELFFile(f).get_section_by_name(".symtab").iter_symbols():
            if s.name == name:
                return s["st_value"] & ~1
    raise KeyError(name)


def main() -> None:
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description="sd_fix.s5p QEMU E2E"))
    args = ap.parse_args()
    t0 = time.perf_counter()
    qemu_bin = vq.resolve_qemu_bin(args.qemu)
    exp = json.loads(args.mod_manifest.read_text(encoding="utf-8"))["exported_symbols"]
    ledger_addr = int(exp["g_plugin_ledger"], 16)
    unload_fn = int(exp["s5_plugin_unload"], 16) | 1
    elf = DEVKIT_ROOT / "build" / "plg_sd_fix.elf"

    with tempfile.TemporaryDirectory(prefix="s5-sdfix-qemu-") as td:
        td_path = Path(td)
        unpack_dir = td_path / "unpacked"
        subprocess.run([
            "node", str(DEVKIT_ROOT / "tools" / "pack_from_safe_updater.mjs"),
            "--unpack", "--in", str(args.firmware), "--out-dir", str(unpack_dir), "--indices", "3,5,7",
        ], check=True)
        prog = (unpack_dir / "03_program.bin").read_bytes()
        stock_bl = {va: prog[va - 0x06280000: va - 0x06280000 + 4]
                    for va in (VA_HOOK_GRP4_BL, VA_HOOK_S1_BL, VA_HOOK_PB_BL)}
        loads = [
            (unpack_dir / "03_program.bin", 0x06280000),
            (unpack_dir / "05_postboot1.bin", 0x07267000),
            (unpack_dir / "07_postboot3.bin", 0x07707000),
        ]
        sd = {
            "A:\\S5_DK.BIN": args.mod_bin.read_bytes(),
            "A:\\MODS\\LIST.TXT": b"sd_fix.s5p\n",
            "A:\\MODS\\sd_fix.s5p": (args.mods_dir / "sd_fix.s5p").read_bytes(),
        }

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.bp(RET_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)

            g.wmem(VA_SLOT1_HANDLE, struct.pack("<IBBBB", VA_SLOT1_CTX, 1, 0, 0, 0))
            g.wmem(VA_SLOT2_HANDLE, struct.pack("<IBBBB", VA_SLOT2_CTX, 2, 0, 0, 0))
            ctx1 = bytearray(0x420)
            struct.pack_into("<I", ctx1, 0x008, 124735488)
            ctx1[0x031] = 0xC1                         # ready + SDXC + S18A, OCR[29] = 0 (UHS-I)
            struct.pack_into("<I", ctx1, 0x0E8, 0x04)  # SDR50 at 200 mA
            g.wmem(VA_SLOT1_CTX, bytes(ctx1))
            g.wmem(VA_SLOT2_CTX, bytes(0x420))
            g.wmem(VA_SLOT1_MODE_CACHE, struct.pack("<I", 0x41))

            canvas_vg = vq.OpenVGCanvas(960, 640)
            h, _c, canvas = vq.make_hle(sd, canvas_vg)
            ioctl_calls: list[tuple[int, int, int]] = []
            max_lvl = [2]                              # card supports up to 600 mA

            def hle_ioctl(gdb: vq.GDB) -> None:
                hdl, cmd, a1 = gdb.rreg(0), gdb.rreg(1), gdb.rreg(2)
                ioctl_calls.append((hdl, cmd, a1))
                if cmd == 0x33:
                    ctx = struct.unpack("<I", gdb.rmem(hdl, 4))[0]
                    if a1 == 0 or a1 <= max_lvl[0]:
                        e8 = struct.unpack("<I", gdb.rmem(ctx + 0xE8, 4))[0]
                        gdb.wmem(ctx + 0xE8, struct.pack("<I", (e8 & ~0xF0) | ((a1 & 0xF) << 4)))
                        gdb.wreg(0, 0)
                    else:
                        gdb.wreg(0, 0x16)
                else:
                    gdb.wreg(0, 0)

            grp4_calls: list[int] = []
            grp4_ok: set[int] = set()

            def hle_set_func(gdb: vq.GDB) -> None:
                grp4_calls.append(gdb.rreg(1))
                gdb.wreg(0, 0 if gdb.rreg(1) in grp4_ok else 0x16)

            pb_calls: list[tuple[int, int]] = []

            def hle_bus_mode(gdb: vq.GDB) -> None:
                pb_calls.append((gdb.rreg(0), gdb.rreg(1)))
                gdb.wreg(0, 0)

            h[VA_SDD_IOCTL] = hle_ioctl
            h[VA_SDDS_SET_FUNC] = hle_set_func
            h[VA_FS_SET_BUS_MODE] = hle_bus_mode
            for a in list(h) + [0x064759CA, 0x0685942E, VA_HOOK_GRP4_EXIT, VA_HOOK_S1_BL + 4, VA_HOOK_PB_BL + 4]:
                g.bp(a)

            # Test 1: boot + delayed upgrade
            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1 and led["records"][0]["name"] == "sd_fix.s5p", f"load failed: {led}"
            base = led["records"][0]["load_base"]
            log = g.rmem(0x07202050, 4096).replace(b"\x00", b"").decode("utf-8", "replace")
            assert "[sd_fix] playback remount" in log, log[-300:]
            assert ioctl_calls == [], f"init must not call SDD_Ioctl: {ioctl_calls}"
            fn_tick = (base + elf_sym(elf, "sd_tick")) | 1
            fn_set_pb = (base + elf_sym(elf, "set_pb")) | 1

            def tick(now: int) -> None:
                vq.run_thumb(g, fn_tick, 0x0A002FF0, {RET_TRAP}, h, r0=0, r1=now, lr=RET_TRAP)

            tick(10_000)
            tick(12_000)
            assert ioctl_calls == [] and g.rmem(VA_SLOT1_MODE_CACHE, 1) == b"\x41", "upgrade ran before 3 s"
            tick(13_000)
            assert ioctl_calls == [(VA_SLOT1_HANDLE, 0x33, 3), (VA_SLOT1_HANDLE, 0x33, 2)], ioctl_calls
            assert struct.unpack("<I", g.rmem(VA_SLOT1_CTX + 0xE8, 4))[0] == 0x24
            assert struct.unpack("<I", g.rmem(VA_SLOT1_MODE_CACHE, 4))[0] == 0x21
            tick(20_000)
            assert len(ioctl_calls) == 2, "boot upgrade must run once"
            print("[PASS] Test 1 (boot: 0 ioctl in init, 3 s later 0x33 3->2 = 600 mA, cache 0x41->0x21, once)")

            # Test 2: real stock group-4 code through the hook
            def run_grp4(e8: int, ok: set[int]) -> tuple[list[int], int]:
                grp4_calls.clear(); grp4_ok.clear(); grp4_ok.update(ok)
                g.wmem(VA_SLOT1_CTX + 0xE8, struct.pack("<I", e8))
                g.wreg(4, VA_SLOT1_CTX); g.wreg(5, 0x40); g.wreg(8, VA_SLOT1_HANDLE)
                vq.run_thumb(g, VA_HOOK_GRP4_ENTRY, 0x0A002FE0, {VA_HOOK_GRP4_EXIT}, h)
                return list(grp4_calls), struct.unpack("<I", g.rmem(VA_SLOT1_CTX + 0xE8, 4))[0]

            assert run_grp4(0x04, {0x30, 0x20, 0x10}) == ([0x40, 0x30], 0x34)
            assert run_grp4(0x04, {0x10}) == ([0x40, 0x30, 0x20, 0x10], 0x14)
            assert run_grp4(0x24, set()) == ([0x40, 0x30, 0x20, 0x10], 0x04)
            assert run_grp4(0x06, {0x40}) == ([0x40], 0x46)
            print("[PASS] Test 2 (stock 0x064BBE66..A2 group 4: 800 mA 0x34, 400 mA 0x14, none 0x04, UHS-II 0x46)")

            # Test 3: slot 1 re-init -> cache fixed on the next tick
            vq.run_thumb(g, VA_HOOK_S1_BL, 0x0A002FE0, {VA_HOOK_S1_BL + 4}, h,
                         r0=VA_SLOT1_HANDLE, r1=6, r2=0x41, r3=0)
            g.wmem(VA_SLOT1_MODE_CACHE, struct.pack("<I", 0x41))   # caller writes 0x41 after the BL
            tick(20_100)
            assert struct.unpack("<I", g.rmem(VA_SLOT1_MODE_CACHE, 4))[0] == 0x21
            print("[PASS] Test 3 (slot 1 re-init hook: post-return 0x41 -> 0x21 on the next tick)")

            # Test 4: playback remount guard + UI render
            pb_calls.clear()
            vq.run_thumb(g, VA_HOOK_PB_BL, 0x0A002FE0, {VA_HOOK_PB_BL + 4}, h, r0=0, r1=2)
            vq.run_thumb(g, VA_HOOK_PB_BL, 0x0A002FE0, {VA_HOOK_PB_BL + 4}, h, r0=1, r1=2)
            assert pb_calls == [], pb_calls
            vq.run_thumb(g, VA_HOOK_PB_BL, 0x0A002FE0, {VA_HOOK_PB_BL + 4}, h, r0=0, r1=1)
            g.wmem(VA_SLOT1_CTX + 0x031, b"\xE1")                   # real UHS-II card
            vq.run_thumb(g, VA_HOOK_PB_BL, 0x0A002FE0, {VA_HOOK_PB_BL + 4}, h, r0=0, r1=2)
            g.wmem(VA_SLOT1_CTX + 0x031, b"\x00")                   # OCR not populated
            vq.run_thumb(g, VA_HOOK_PB_BL, 0x0A002FE0, {VA_HOOK_PB_BL + 4}, h, r0=0, r1=2)
            g.wmem(VA_SLOT1_CTX + 0x031, b"\xC1")
            assert pb_calls == [(0, 1), (0, 2), (0, 2)], pb_calls
            vq.run_thumb(g, fn_set_pb, 0x0A002FF0, {RET_TRAP}, h, r0=0, r1=0, lr=RET_TRAP)
            pb_calls.clear()
            vq.run_thumb(g, VA_HOOK_PB_BL, 0x0A002FE0, {VA_HOOK_PB_BL + 4}, h, r0=0, r1=2)
            assert pb_calls == [(0, 2)], "回放提速 OFF must pass mode 2 through"
            vq.run_thumb(g, fn_set_pb, 0x0A002FF0, {RET_TRAP}, h, r0=0, r1=1, lr=RET_TRAP)
            vq.run_thumb(g, 0x0685942A, 0x0A002FF0, {0x0685942E}, h, r0=0, r1=1)
            vg_pre = canvas.snapshot_vg_state()
            vq.run_thumb(g, 0x064C3CDA, 0x0A002FF0, {RET_TRAP}, h, r0=1, r1=2, lr=RET_TRAP)
            assert canvas.snapshot_vg_state() == vg_pre, "OpenVG state leak on sd_fix page"
            canvas.save_png(DEVKIT_ROOT / "out" / "sdfix_ui.png")
            print("[PASS] Test 4 (playback guard: UHS-I slot 1/slot 2 skipped, mode 1 / UHS-II / no OCR / OFF pass, 0 VG leaks)")

            # Test 5: hot-unload
            g.wmem(0x0A003100, b"sd_fix.s5p\x00")
            _, urc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=0x0A003100, lr=RET_TRAP)
            assert urc == 0, f"unload rc={urc}"
            assert struct.unpack("<I", g.rmem(VA_SLOT1_MODE_CACHE, 4))[0] == 0x41, "cache not restored"
            for va, b in stock_bl.items():
                assert g.rmem(va, 4) == b, f"BL @0x{va:08X} not restored"
            print("[PASS] Test 5 (hot-unload: cache 0x41 restored, 3 stock BLs byte-exact)")

    print(f"[DONE] ALL 5/5 sd_fix.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
