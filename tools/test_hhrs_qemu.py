#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for hhrs.s5p (handheld High Resolution menu toggle).

Runs the real S5_DK.BIN + hhrs.s5p against stock MC801 V2.90 03/05/07 and drives the real
Luminol menu through the stock physical key gate 0x06642F5C:

  1. Boot: hhrs loads; default OFF leaves the hidden setting 0x08CC57C8 untouched.
  2. Menu ON (root -> page -> toggle drawer -> 开启): 0x08CC57C8 becomes 1.
  3. Menu OFF (drawer -> 关闭): the stock value is restored exactly.
  4. ON again, then hot unload: the stock value is restored by the deinit hook.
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
VA_HANDHELD = 0x08CC57C8
STOCK_VAL = 0x5A          # arbitrary sentinel: proves the exact stock byte is restored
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

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.bp(RET_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)
            vg = vq.OpenVGCanvas(960, 640)
            h, _counts, _canvas = vq.make_hle(sd, vg)
            for a in list(h) + [0x064759CA, 0x06642F60, 0x0685942E]:
                g.bp(a)

            g.wmem(VA_HANDHELD, bytes([STOCK_VAL]))
            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1 and led["records"][0]["name"] == "hhrs.s5p", f"load failed: {led}"
            assert "R" in led["trace"], f"boot trace: {led}"

            def hh() -> int:
                return g.rmem(VA_HANDHELD, 1)[0]

            def key(b0: int = 0) -> None:
                pkt = bytearray(0x58)
                struct.pack_into("<I", pkt, 4, b0)
                g.wmem(0x0A002FF0 + 0x48, bytes(pkt))
                vq.run_thumb(g, 0x06642F5C, 0x0A002FF0, {0x06642F60}, h)

            def press(*keys: int) -> None:
                for k in keys:
                    key(k)
                    key(0)

            # 1. default OFF
            assert hh() == STOCK_VAL, f"default OFF touched 0x08CC57C8: {hh():#x}"
            print("[PASS] Test 1 (boot, default OFF: 0x08CC57C8 untouched)")

            # 2. ON via the native sub-page menu
            vq.run_thumb(g, 0x0685942A, 0x0A002FF0, {0x0685942E}, h, r0=0, r1=1)
            key(0)
            press(K_SET)              # root -> 手持高像素 page
            press(K_SET, K_UP, K_SET)  # row 0 drawer -> 开启 -> confirm
            assert hh() == 1, f"ON did not set 0x08CC57C8: {hh():#x}"
            print("[PASS] Test 2 (menu ON -> 0x08CC57C8 = 1)")

            # 3. OFF restores the exact stock byte
            press(K_SET, K_DOWN, K_SET)  # drawer -> 关闭 -> confirm
            assert hh() == STOCK_VAL, f"OFF did not restore: {hh():#x}"
            print("[PASS] Test 3 (menu OFF -> stock value restored)")

            # 4. ON again, close menu, hot unload -> restored
            press(K_SET, K_UP, K_SET)
            assert hh() == 1
            press(K_LEFT, K_Q)
            g.wmem(SCRATCH + 0x400, b"hhrs.s5p\x00")
            _, rc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=SCRATCH + 0x400, lr=RET_TRAP)
            assert rc == 0, f"unload rc={rc}"
            assert hh() == STOCK_VAL, f"unload did not restore: {hh():#x}"
            print("[PASS] Test 4 (hot unload restores the stock value)")

    print(f"[DONE] ALL 4/4 hhrs.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
