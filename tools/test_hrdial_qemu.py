#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for hrdial.s5p (drive dial Burst position -> High Resolution Mode).

Runs the real S5_DK.BIN + hrdial.s5p against stock MC801 V2.90 03/05/07 and drives the real
0x06642F5C physical key gate with synthetic key packets:

  1. Boot: hrdial loads, registers a Core raw packet pre-filter; disabled by default it leaves the
     drive-dial nibble (pkt+0x30[7:4]) untouched.
  2. Enabled + Burst 2 (7): every packet is rewritten to SINGLE (0) before stock firmware sees it;
     after the settle window exactly one Fn4 press (held+trig -> held x4 -> release) is synthesized;
     once 0x08CC57C2 reads 1 (firmware entered HRS) no further presses happen.
  3. Handheld (experimental): 0x08CC57C8 is forced to 1 while on the burst position and restored.
  4. Leaving the position: no rewrite, one "off" press because the plugin turned HRS on itself.
  5. Fn not assigned (HRS never turns on): gives up after exactly 3 presses.
  6. Burst 1 (5) is passed through untouched while Burst 2 is the configured position.
  7. Hot unload removes the filter: Burst 2 passes through untouched, handheld byte restored.
"""

from __future__ import annotations

import argparse
import json
import struct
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
SCRATCH = 0x0A120000
PKT_VA = 0x0A002FF0 + 0x48
VA_HRS_ON = 0x08CC57C2
VA_HHELD = 0x08CC57C8
FN4 = 0x00400000
SETTLE = 40
HOLD = 4


def elf_sym_offset(elf_path: Path, sym_name: str) -> int:
    with elf_path.open("rb") as f:
        for s in ELFFile(f).get_section_by_name(".symtab").iter_symbols():
            if s.name == sym_name:
                return int(s["st_value"])
    raise KeyError(sym_name)


def main() -> None:
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description="hrdial.s5p QEMU E2E"))
    args = ap.parse_args()
    t0 = time.perf_counter()
    qemu_bin = vq.resolve_qemu_bin(args.qemu)
    mod_man = json.loads(args.mod_manifest.read_text(encoding="utf-8"))
    exp = mod_man["exported_symbols"]
    ledger_addr = int(exp["g_plugin_ledger"], 16)
    unload_fn = int(exp["s5_plugin_unload"], 16) | 1
    elf = DEVKIT_ROOT / "build" / "plg_hrdial.elf"

    import subprocess
    with tempfile.TemporaryDirectory(prefix="s5-hrdial-qemu-") as td:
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
            "A:\\MODS\\LIST.TXT": b"hrdial.s5p\n",
            "A:\\MODS\\hrdial.s5p": (args.mods_dir / "hrdial.s5p").read_bytes(),
        }

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.bp(RET_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)
            vg = vq.OpenVGCanvas(960, 640)
            h, _counts, _canvas = vq.make_hle(sd, vg)
            for a in list(h) + [0x064759CA, 0x06642F60]:
                g.bp(a)

            # Live View photo standby (same screen-state seed as the lut17 suite)
            g.wmem(0x08A9288C, struct.pack("<H", 0x1001))
            g.wmem(0x08AA1110, struct.pack("<I", 1))
            g.wmem(0x08AA1120, struct.pack("<I", 0))
            g.wmem(0x08A928B4, struct.pack("<I", 1))
            g.wmem(0x08AA0F96, b"\x01")
            g.wmem(0x08AA0FF8, struct.pack("<I", 0))
            g.wmem(0x08AA0CA7, b"\x01")
            g.wmem(VA_HRS_ON, b"\x00")
            g.wmem(VA_HHELD, b"\x00")

            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1, f"hrdial did not load: {led}"
            base = next(r["load_base"] for r in led["records"] if r["name"] == "hrdial.s5p")
            sym = lambda n: base + elf_sym_offset(elf, n)  # noqa: E731
            va_enable, va_handheld, va_presses = sym("s_enable"), sym("s_handheld"), sym("s_presses")

            def tick(dial: int, held: int = 0) -> list[int]:
                pkt = bytearray(0x58)
                struct.pack_into("<I", pkt, 0, held)
                pkt[0x30] = (dial & 0xF) << 4 | 0x3
                g.wmem(PKT_VA, bytes(pkt))
                vq.run_thumb(g, 0x06642F5C, 0x0A002FF0, {0x06642F60}, h)
                out = g.rmem(PKT_VA, 0x58)
                return [struct.unpack_from("<I", out, i * 4)[0] for i in range(4)] + [out[0x30]]

            def presses() -> int:
                return struct.unpack("<I", g.rmem(va_presses, 4))[0]

            def run_press(dial: int) -> None:
                """Expect: settle window, then edge -> hold -> release of Fn4."""
                seen = []
                for _ in range(SETTLE + HOLD + 4):
                    seen.append(tick(dial))
                edges = [i for i, p in enumerate(seen) if p[1] & FN4]
                rels = [i for i, p in enumerate(seen) if p[3] & FN4]
                helds = [i for i, p in enumerate(seen) if p[0] & FN4]
                assert len(edges) == 1 and len(rels) == 1, f"press shape wrong: edges={edges} rels={rels}"
                assert helds == list(range(edges[0], edges[0] + HOLD + 1)), f"hold window wrong: {helds}"
                assert rels[0] == helds[-1] + 1

            # 1. Disabled by default: untouched
            p = tick(7)
            assert p[4] >> 4 == 7 and (p[0] | p[1] | p[3]) == 0, "disabled hrdial touched the packet!"
            print("[PASS] Test 1 (Boot + disabled passthrough): Burst 2 nibble untouched, no keys synthesized")

            # 2 + 3. Enable (Burst 2 default, Fn4 default) + handheld
            g.wmem(va_enable, struct.pack("<i", 1))
            g.wmem(va_handheld, struct.pack("<i", 1))
            tick(0)
            p = tick(7)
            assert p[4] >> 4 == 0 and (p[4] & 0xF) == 0x3, f"Burst 2 not rewritten to Single: {p[4]:#x}"
            assert g.rmem(VA_HHELD, 1) == b"\x01", "handheld byte not set on entering the position"
            run_press(7)
            assert presses() == 1
            g.wmem(VA_HRS_ON, b"\x01")  # firmware reacted to the Fn press
            for _ in range(SETTLE * 2):
                p = tick(7)
                assert p[4] >> 4 == 0 and not (p[1] & FN4), "extra press while HRS is already on!"
            assert presses() == 1
            print("[PASS] Test 2/3 (Burst 2 -> Single rewrite, single Fn4 press, handheld 0x08CC57C8=1): OK")

            # 4. Leave -> one 'off' press, handheld restored
            p = tick(0)
            assert p[4] >> 4 == 0
            run_press(0)
            assert presses() == 2
            g.wmem(VA_HRS_ON, b"\x00")
            for _ in range(SETTLE + 2):
                tick(0)
            assert g.rmem(VA_HHELD, 1) == b"\x00", "handheld byte not restored after leaving"
            assert presses() == 2
            print("[PASS] Test 4 (leave position -> one off press, handheld restored): OK")

            # 5. Fn not assigned: HRS never turns on -> exactly 3 attempts
            for _ in range((SETTLE + HOLD + 3) * 5):
                tick(7)
            assert presses() == 5, f"expected 3 attempts (total 5), got {presses()}"
            print("[PASS] Test 5 (unassigned Fn -> gives up after 3 presses): OK")

            # 6. Burst 1 untouched while Burst 2 is configured
            p = tick(5)
            assert p[4] >> 4 == 5 and not (p[1] & FN4), "Burst 1 was rewritten!"
            print("[PASS] Test 6 (Burst 1 passthrough): OK")

            # 7. Hot unload
            tick(7)
            assert g.rmem(VA_HHELD, 1) == b"\x01"
            g.wmem(SCRATCH + 0x400, b"hrdial.s5p\x00")
            _, rc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=SCRATCH + 0x400, lr=RET_TRAP)
            assert rc == 0, f"unload rc={rc}"
            p = tick(7)
            assert p[4] >> 4 == 7 and (p[0] | p[1] | p[3]) == 0, "filter still active after unload!"
            assert g.rmem(VA_HHELD, 1) == b"\x00", "handheld byte not restored on unload"
            print("[PASS] Test 7 (hot unload: filter removed, handheld restored): OK")

    print(f"[DONE] ALL 7/7 hrdial.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
