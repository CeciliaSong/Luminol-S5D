#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for livend.s5p (stock Multiple Exposure auto-sequence = Live ND).

Runs the real S5_DK.BIN + livend.s5p against stock MC801 V2.90 03/05/07. The plugin is driven
only by the REAL hooked uiTSK heartbeat (BL @ 0x06475E62 -> Core tick service), and its stock key
presses are captured at the stock key-message handler 0x06642D22 (HLE). The multi-exposure state
0x08F80C30 (+0 u16 frames, +4 u8 active) is written by the test the way the firmware does.

  1. Boot: livend loads and registers a Core heartbeat tick; disabled by default it never presses.
  2. Enabled, 3 frames: after frame 1 -> SET ("Next") -> shutter (half+full), after frame 2 the
     same, after frame 3 -> DOWN, DOWN, SET (focus "Exit" + save); then silent.
  3. 4 frames (stock max): after frame 4 only SET (popup shows Retake/Exit with Exit focused).
  4. Retake (count goes back down): no press until the user's own frame is counted again.
  5. Shutter never fires: gives up after the shot timeout, no further presses.
  6. Hot unload: the tick is removed by owner; new frames cause no presses.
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
VA_ME = 0x08F80C30
SET, DOWN, SHUTTER = 0x10, 0x08, 0x300


def elf_sym_offset(elf_path: Path, sym_name: str) -> int:
    with elf_path.open("rb") as f:
        for s in ELFFile(f).get_section_by_name(".symtab").iter_symbols():
            if s.name == sym_name:
                return int(s["st_value"])
    raise KeyError(sym_name)


def main() -> None:
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description="livend.s5p QEMU E2E"))
    args = ap.parse_args()
    t0 = time.perf_counter()
    qemu_bin = vq.resolve_qemu_bin(args.qemu)
    mod_man = json.loads(args.mod_manifest.read_text(encoding="utf-8"))
    exp = mod_man["exported_symbols"]
    ledger_addr = int(exp["g_plugin_ledger"], 16)
    unload_fn = int(exp["s5_plugin_unload"], 16) | 1
    elf = DEVKIT_ROOT / "build" / "plg_livend.elf"

    import subprocess
    with tempfile.TemporaryDirectory(prefix="s5-livend-qemu-") as td:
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
            "A:\\MODS\\LIST.TXT": b"livend.s5p\n",
            "A:\\MODS\\livend.s5p": (args.mods_dir / "livend.s5p").read_bytes(),
        }

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.bp(RET_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)
            vg = vq.OpenVGCanvas(960, 640)
            h, _counts, _canvas = vq.make_hle(sd, vg)

            sent: list[tuple[int, int, int]] = []   # (held, trig, rel) of bank 0

            def cap_key_msg(gg) -> None:
                pkt = gg.rmem(gg.rreg(1), 0x10)
                held, trig, _rep, rel = struct.unpack("<4I", pkt)
                sent.append((held, trig, rel))
                gg.wreg(0, 0)

            h[0x06642D22] = cap_key_msg
            for a in list(h) + [0x064759CA, 0x06475E66]:
                g.bp(a)

            g.wmem(0x08A9288C, struct.pack("<H", 0x1001))
            g.wmem(0x08AA1110, struct.pack("<I", 1))
            g.wmem(0x08AA1120, struct.pack("<I", 0))
            g.wmem(0x08A928B4, struct.pack("<I", 1))
            g.wmem(0x08AA0F96, b"\x01")
            g.wmem(0x08AA0FF8, struct.pack("<I", 0))
            g.wmem(0x08AA0CA7, b"\x01")
            g.wmem(0x08CA967C, bytes(0x58))
            g.wmem(VA_ME, bytes(0x20))

            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1, f"livend did not load: {led}"
            base = next(r["load_base"] for r in led["records"] if r["name"] == "livend.s5p")
            sym = lambda n: base + elf_sym_offset(elf, n)  # noqa: E731
            va_enable, va_frames = sym("s_enable"), sym("s_frames")

            now = [0x00200000]

            def hb(dt: int = 20) -> None:
                now[0] += dt
                g.wmem(0x08AB6394, struct.pack("<I", now[0]))
                vq.run_thumb(g, 0x06475E62, 0x0A002FF0, {0x06475E66}, h)

            def run_ms(ms: int, dt: int = 20) -> None:
                for _ in range(ms // dt):
                    hb(dt)

            def me(count: int, active: int = 1) -> None:
                g.wmem(VA_ME, struct.pack("<HH", count, 0) + bytes([active]))

            def presses() -> list[int]:
                """Distinct presses = trig edges, as their masks; also checks edge->hold->release shape."""
                out = []
                for i, (_held, trig, _rel) in enumerate(sent):
                    if trig:
                        out.append(trig)
                        m = trig
                        rest = sent[i + 1:]
                        rel_at = next(j for j, w in enumerate(rest) if w[2] & m)
                        assert all(w[0] & m == m for w in rest[:rel_at]), f"press {m:#x} not held until release"
                return out

            # 1. disabled
            me(0, 1); hb(); me(1, 1)
            run_ms(4000)
            assert not sent, f"disabled livend pressed keys: {sent[:4]}"
            me(0, 0); hb()
            print("[PASS] Test 1 (boot + disabled: no presses while a multi-exposure frame is counted)")

            # 2. enabled, 3 frames
            g.wmem(va_enable, struct.pack("<i", 1))
            g.wmem(va_frames, struct.pack("<i", 1))
            me(0, 1); run_ms(200)
            assert not sent, "pressed before frame 1 (frame 1 is the user's own)"
            for n in (1, 2):
                sent.clear()
                me(n); hb()
                run_ms(1000)
                assert not sent, f"pressed before the review popup wait (frame {n})"
                run_ms(5000)
                assert presses() == [SET, SHUTTER], f"frame {n}: expected Next + shutter, got {[hex(x) for x in presses()]}"
                sh = [w for w in sent if w[0] & SHUTTER == SHUTTER]
                assert len(sh) >= 90, f"shutter held too briefly ({len(sh)} steps)"
            sent.clear()
            me(3); hb(); run_ms(4000)
            assert presses() == [DOWN, DOWN, SET], f"finish (3 < 4): {[hex(x) for x in presses()]}"
            sent.clear(); run_ms(4000)
            assert not sent, "pressed after finishing"
            me(3, 0); hb()
            print("[PASS] Test 2 (3 frames: Next+shutter after frames 1,2; DOWN,DOWN,SET exit after frame 3)")

            # 3. 4 frames
            g.wmem(va_frames, struct.pack("<i", 2))
            me(0, 1); hb()
            for n in (1, 2, 3):
                me(n); hb(); run_ms(6000)
            sent.clear()
            me(4); hb(); run_ms(4000)
            assert presses() == [SET], f"finish at stock max: {[hex(x) for x in presses()]}"
            me(4, 0); hb()
            print("[PASS] Test 3 (4 frames: after frame 4 only SET on the focused Exit)")

            # 4. retake
            me(0, 1); hb(); me(1); hb(); run_ms(6000)
            me(2); hb(); run_ms(300)
            sent.clear()
            me(1); hb()          # user picked Retake before the plugin reacted
            run_ms(4000)
            assert not sent, "pressed after Retake before the user's own frame"
            me(2); hb(); run_ms(6000)
            assert presses() == [SET, SHUTTER], f"after retake: {[hex(x) for x in presses()]}"
            print("[PASS] Test 4 (Retake: waits for the user's re-shot, then continues)")

            # 5. shutter never fires (frames stay at 2): timeout -> stop
            sent.clear()
            run_ms(200_000, 1000)
            assert not presses(), f"pressed while waiting for the shutter: {presses()}"
            run_ms(10_000)
            assert not sent
            me(2, 0); hb()
            print("[PASS] Test 5 (no frame after the shutter press: stops after the timeout)")

            # 6. hot unload
            g.wmem(SCRATCH + 0x400, b"livend.s5p\x00")
            _, rc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=SCRATCH + 0x400, lr=RET_TRAP)
            assert rc == 0, f"unload rc={rc}"
            sent.clear()
            me(0, 1); hb(); me(1); hb(); run_ms(4000)
            assert not sent, "tick still running after unload"
            print("[PASS] Test 6 (hot unload removes the heartbeat tick)")

    print(f"[DONE] ALL 6/6 livend.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
