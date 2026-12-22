#!/usr/bin/env python3
"""In-camera plugin switch (Luminol -> Plugin List) QEMU test.

Three boots of the real Core against one virtual SD card:
  0. lvcnd.s5p enabled; Core's own KV writer stores a setting for it.
  1. LIST.TXT has lut17 + timelaps enabled and "# lvcnd.s5p  # note" commented out:
     the commented plugin is listed as OFF, not loaded, and keeps its saved setting.
     Switching timelaps OFF hot-unloads it from the key-poll gate (its three stock call
     sites go back to the original BL); switching lvcnd ON is "on at next power-on";
     the menu-close save rewrites only those two lines of LIST.TXT.
  2. The rewritten LIST.TXT loads lut17 + lvcnd and leaves timelaps off.
"""

import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import verify_qemu as vq

ROOT = Path(__file__).resolve().parents[1]
STACK = 0x0A002FF0
TRIGGER = 0x0A003000
TRAP = 0x0A003F00
STR_BUF = 0x0A004000
PROGRAM_BASE = 0x06280000
TL_HOOK_SITES = (0x066AB30C, 0x066ABF9A, 0x0671051A)  # timelaps.s5p BL sites
KEY_GATE, KEY_GATE_RET = 0x06642F5C, 0x06642F60

S5_PLG_OK, S5_PLG_UNLOADED = 0, 7
LIST_OFF, LIST_ON, LIST_ON_NEXT, LIST_OFF_NEXT = 0, 1, 2, 3

LIST_BOOT1 = b"# header comment\nlut17.s5p\ntimelaps.s5p\n# lvcnd.s5p  # Live ND note\n"
LIST_BOOT2 = b"# header comment\nlut17.s5p\n# timelaps.s5p\nlvcnd.s5p  # Live ND note\n"


def main():
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description=__doc__))
    args = ap.parse_args()
    syms = json.loads(args.mod_manifest.read_text(encoding="utf-8"))["exported_symbols"]
    fn = {k: int(v, 16) | 1 for k, v in syms.items() if k.startswith("s5_")}
    qemu = vq.resolve_qemu_bin(args.qemu)

    with tempfile.TemporaryDirectory(prefix="s5-plgsw-") as tmp:
        tmp = Path(tmp)
        stock = tmp / "stock"
        subprocess.run(["node", str(ROOT / "tools" / "pack_from_safe_updater.mjs"),
                        "--unpack", "--in", str(args.firmware), "--out-dir", str(stock),
                        "--indices", "3,5,7"], check=True)
        program = stock / "03_program.bin"
        raw = program.read_bytes()
        stock_bls = {a: raw[a - PROGRAM_BASE:a - PROGRAM_BASE + 4] for a in TL_HOOK_SITES}
        loads = [(program, PROGRAM_BASE), (stock / "05_postboot1.bin", 0x07267000),
                 (stock / "07_postboot3.bin", 0x07707000)]
        sd = {"A:\\S5_DK.BIN": args.mod_bin.read_bytes()}
        for p in ("lut17.s5p", "timelaps.s5p", "lvcnd.s5p"):
            sd[f"A:\\MODS\\{p}"] = (args.mods_dir / p).read_bytes()

        def boot(run_dir, body):
            with vq.QemuBox(qemu, "3G", loads, tmp / run_dir) as box:
                g = box.gdb
                g.wmem(TRAP, b"\x00\xbf\x00\xbf")
                for pc in (TRAP, 0x064759CA, KEY_GATE_RET, 0x0685942E):
                    g.bp(pc)
                vq.enable_normal_mmu(g, trap=TRAP)
                h, _, _ = vq.make_hle(sd)
                for pc in h:
                    g.bp(pc)

                def call(name, r0=0, r1=0, r2=0):
                    return vq.run_thumb(g, fn[name], STACK, {TRAP}, h, r0=r0, r1=r1, r2=r2, lr=TRAP)[1]

                def cstr(s):
                    g.wmem(STR_BUF, s.encode("ascii") + b"\x00")
                    return STR_BUF

                def key_poll():
                    g.wmem(STACK + 0x48, bytes(0x58))
                    vq.run_thumb(g, KEY_GATE, STACK, {KEY_GATE_RET}, h)

                g.wmem(TRIGGER, struct.pack("<II", 3, 1))
                vq.run_thumb(g, 0x064759C6, STACK, {0x064759CA}, h, r0=TRIGGER)
                led = vq.read_ledger(g, int(syms["g_plugin_ledger"], 16))
                kv = vq.read_kv_state(g, int(syms["g_kv_state"], 16))
                body(g, call, cstr, key_poll, led, kv)

        # ---- Boot 0: seed a saved lvcnd setting with Core's KV writer ----
        sd["A:\\MODS\\LIST.TXT"] = b"lvcnd.s5p\n"

        def boot0(g, call, cstr, key_poll, led, kv):
            assert led["loaded_count"] == 1, led
            h = call("s5_kv_open_internal", cstr("lvcnd"), 0)
            assert h >= 0, h
            assert call("s5_kv_set_i32", h, cstr("plgsw"), 42) == 0
            assert call("s5_kv_flush") == 0
        boot("run0", boot0)
        assert "A:\\S5_UD_A.BIN" in sd or "A:\\S5_UD_B.BIN" in sd
        print("[PASS] 0. seeded a saved lvcnd setting through Core KV")

        # ---- Boot 1: parse, keep settings, hot-unload, write back ----
        sd["A:\\MODS\\LIST.TXT"] = LIST_BOOT1

        def boot1(g, call, cstr, key_poll, led, kv):
            names = [r["name"] for r in led["records"]]
            assert names == ["lut17.s5p", "timelaps.s5p"], names
            assert led["loaded_count"] == 2 and led["failed_count"] == 0, led
            assert call("s5_plugin_list_count") == 3
            assert [call("s5_plugin_list_state", i) for i in range(3)] == [LIST_ON, LIST_ON, LIST_OFF]
            assert kv["pruned_mods"] == 0, kv
            h = call("s5_kv_open_internal", cstr("lvcnd"), 0)
            g.wmem(STR_BUF + 0x100, b"\x00" * 4)
            assert call("s5_kv_get_i32", h, cstr("plgsw"), STR_BUF + 0x100) == 0
            assert struct.unpack("<i", g.rmem(STR_BUF + 0x100, 4))[0] == 42
            print("[PASS] 1a. commented plugin listed OFF, not loaded, saved setting kept")

            assert all(g.rmem(a, 4) != b for a, b in stock_bls.items())
            call("s5_plugin_list_set", 1, 0)                  # timelaps OFF
            assert call("s5_plugin_list_state", 1) == LIST_OFF_NEXT  # unload waits for the key poll
            key_poll()
            led2 = vq.read_ledger(g, int(syms["g_plugin_ledger"], 16))
            assert led2["records"][1]["status"] == S5_PLG_UNLOADED, led2["records"][1]
            assert led2["records"][0]["status"] == S5_PLG_OK
            assert call("s5_plugin_list_state", 1) == LIST_OFF
            for a, b in stock_bls.items():
                assert g.rmem(a, 4) == b, f"timelaps hook still at 0x{a:08X}"
            print("[PASS] 1b. OFF hot-unloads from the key-poll gate and restores all 3 stock call sites")

            call("s5_plugin_list_set", 2, 1)                  # lvcnd ON
            assert call("s5_plugin_list_state", 2) == LIST_ON_NEXT
            call("s5_plugin_list_set", 1, 1)                  # timelaps back ON: next power-on only
            assert call("s5_plugin_list_state", 1) == LIST_ON_NEXT
            call("s5_plugin_list_set", 1, 0)
            assert call("s5_plugin_list_save") == 0
            got = sd["A:\\MODS\\LIST.TXT"]
            assert got == LIST_BOOT2, got
            print("[PASS] 1c. ON is next power-on; save rewrites only the two switched lines")
        boot("run1", boot1)

        # ---- Boot 2: the rewritten list ----
        def boot2(g, call, cstr, key_poll, led, kv):
            names = [r["name"] for r in led["records"]]
            assert names == ["lut17.s5p", "lvcnd.s5p"], names
            assert led["loaded_count"] == 2 and led["failed_count"] == 0, led
            assert [call("s5_plugin_list_state", i) for i in range(3)] == [LIST_ON, LIST_OFF, LIST_ON]
            assert kv["pruned_mods"] == 0, kv
            for a, b in stock_bls.items():
                assert g.rmem(a, 4) == b
        boot("run2", boot2)
        print("[PASS] 2. rewritten LIST.TXT loads lut17 + lvcnd, timelaps stays off")

    print("[PASS] plugin switch: 5/5")


if __name__ == "__main__":
    main()
