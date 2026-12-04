#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for hhrs.s5p (handheld High Resolution menu toggle).

Runs the real S5_DK.BIN + hhrs.s5p against stock MC801 V2.90 03/05/07 and drives the real
Luminol menu through the stock physical key gate 0x06642F5C:

  1. Boot: hhrs loads, verifies the stock setter 0x06466660; default OFF calls nothing
     (store 0x062AFD48, mirror 0x08CC57C8 and the rec-param dirty flag stay untouched).
  2. Menu ON (root -> page -> toggle drawer -> 开启): the REAL stock setter runs ->
     store = mirror = 1 and the dirty flag *(0x08CA8078+0x48C) is raised.
  3. Menu OFF (drawer -> 关闭): setter(0) -> store = mirror = 0 (stock S5 value).
  4. ON again, then hot unload: the deinit hook restores store + mirror to 0 in RAM.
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
VA_HANDHELD = 0x08CC57C8   # mirror
VA_HH_STORE = 0x062AFD48   # persistent store
VA_DIRTY = 0x08CA8078 + 0x48C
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
            # The setter tail-calls the settings-change notifier 0x0645CED6, which walks live mode
            # tables only the real boot populates: HLE it as a counted no-op (the byte writes and the
            # dirty flag before it run as real stock code).
            notify = [0]

            def hle_notify(_g) -> None:
                notify[0] += 1

            h[0x0645CED6] = hle_notify
            for a in list(h) + [0x064759CA, 0x06642F60, 0x0685942E, 0x06475E66]:
                g.bp(a)

            g.wmem(VA_HANDHELD, b"\x00")
            g.wmem(VA_HH_STORE, b"\x00")
            g.wmem(VA_DIRTY, b"\x00")
            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1 and led["records"][0]["name"] == "hhrs.s5p", f"load failed: {led}"
            assert "R" in led["trace"], f"boot trace: {led}"

            def hh() -> int:
                return g.rmem(VA_HANDHELD, 1)[0]

            def store() -> int:
                return g.rmem(VA_HH_STORE, 1)[0]

            def dirty() -> int:
                return g.rmem(VA_DIRTY, 1)[0]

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
            assert (hh(), store(), dirty(), notify[0]) == (0, 0, 0, 0), \
                f"default OFF touched the setting: {hh()}/{store()}/{dirty()}/{notify[0]}"
            print("[PASS] Test 1 (boot, default OFF: store/mirror/dirty untouched)")

            # 2. ON via the native sub-page menu
            vq.run_thumb(g, 0x0685942A, 0x0A002FF0, {0x0685942E}, h, r0=0, r1=1)
            key(0)
            press(K_SET)              # root -> 手持高像素 page
            press(K_SET, K_UP, K_SET)  # row 0 drawer -> 开启 -> confirm
            assert (store(), hh()) == (1, 1), f"ON did not run the stock setter: store={store()} mirror={hh()}"
            assert dirty() == 1, "stock setter did not raise the rec-param dirty flag"
            assert notify[0] == 1, f"stock setter did not reach the change notifier: {notify[0]}"
            print("[PASS] Test 2 (menu ON -> real stock setter: store = mirror = 1, dirty flag raised)")

            # 3. OFF restores the exact stock byte
            press(K_SET, K_DOWN, K_SET)  # drawer -> 关闭 -> confirm
            assert (store(), hh()) == (0, 0), f"OFF did not restore: store={store()} mirror={hh()}"
            print("[PASS] Test 3 (menu OFF -> setter(0): store = mirror = 0)")

            # 4. ON again, close menu, hot unload -> restored
            press(K_SET, K_UP, K_SET)
            assert (store(), hh()) == (1, 1)
            press(K_LEFT, K_Q)
            g.wmem(SCRATCH + 0x400, b"hhrs.s5p\x00")
            _, rc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=SCRATCH + 0x400, lr=RET_TRAP)
            assert rc == 0, f"unload rc={rc}"
            assert (store(), hh()) == (0, 0), f"unload did not restore: store={store()} mirror={hh()}"
            print("[PASS] Test 4 (hot unload restores store + mirror)")

            # 5. Core: AF-ON zoom mirror 0x08CC57E1 is re-synced from its store 0x062AFD61 (stock setter
            #    semantics) by the uiTSK heartbeat, ~2.5 Hz.
            g.wmem(0x062AFD61, b"\x01")
            g.wmem(0x08CC57E1, b"\x00")
            t_ms = 1000
            for _ in range(24):
                t_ms += 60
                g.wmem(0x08AB6394, struct.pack("<I", t_ms))
                vq.run_thumb(g, 0x06475E62, 0x0A002FF0, {0x06475E66}, h)
            assert g.rmem(0x08CC57E1, 1)[0] == 1, "Core did not re-sync the AF-ON mirror"
            print("[PASS] Test 5 (Core heartbeat re-syncs AF-ON mirror 0x08CC57E1 from 0x062AFD61)")

    print(f"[DONE] ALL 5/5 hhrs.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
