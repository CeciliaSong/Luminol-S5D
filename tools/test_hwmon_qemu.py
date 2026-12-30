#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for hwmon.s5p (device monitor page).

Runs the real S5_DK.BIN + hwmon.s5p against stock MC801 V2.90 03/05/07, then drives the
plugin's format callbacks with values written to the stock locations: pack voltage 0x062A9200,
RTOS tick 0x08AB6394, NTC ADC 0x08C9A3FC / 0x08C9A42A / 0x08C9A42C, battery kelvin 0x062A9226.

  1. Boot: fingerprints pass, log line, page registered.
  2. Curve points: 8.40 V = 100 %, 7.68 V = 50 %, 7.38 V = 10 %, 6.80 V = 0 %, between points
     interpolated; voltage row prints "8.29 V".
  3. Out-of-range voltage shows "--".
  4. Smoothing: a 0.40 V step moves the estimate 1/8 of the way per 1 s sample, and calls within
     the same second do not resample.
  5. The shown value follows drops at once, ignores rises below 3 %, and steps up once a rise
     reaches 3 % (so it can stay up to 2 % below the curve while the voltage recovers).
  6. A gap over 30 s restarts from the raw voltage.
  7. Temperatures use the stock NTC table at 0x06F48D84 (main board, higher of the two body
     channels, battery kelvin), out-of-range readings show "--".
  8. Photos since the last charge: stock still counter 0x062BF004 minus a KV baseline. First run
     starts at 0; the 10 s heartbeat keeps the lowest smoothed voltage and saves it (Core KV flush)
     after a 0.10 V drop, never while recording or right after a shot; at power-on a resting
     voltage >= 0.30 V above it (or a counter below the baseline) restarts the count, a smaller
     rise keeps the saved baseline.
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
BUF = 0x0A120000
VA_V, VA_TICK = 0x062A9200, 0x08AB6394


def elf_sym_offset(elf_path: Path, sym_name: str, thumb: bool = True) -> int:
    with elf_path.open("rb") as f:
        for s in ELFFile(f).get_section_by_name(".symtab").iter_symbols():
            if s.name == sym_name:
                return s["st_value"] & ~1 if thumb else s["st_value"]
    raise KeyError(sym_name)


def model_pct(v10: int) -> int:
    mv = [840, 822, 804, 788, 773, 757, 742, 727, 712, 694, 676, 656]
    pc = [100,  90,  80,  70,  60,  50,  40,  30,  20,  12,   5,   0]
    v16 = v10 * 16
    if v16 >= mv[0] * 16:
        return 100
    for i in range(1, len(mv)):
        lo, hi = mv[i] * 16, mv[i - 1] * 16
        if v16 >= lo:
            return pc[i] + ((v16 - lo) * (pc[i - 1] - pc[i]) + (hi - lo) // 2) // (hi - lo)
    return 0


def main() -> None:
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description="hwmon.s5p QEMU E2E"))
    args = ap.parse_args()
    t0 = time.perf_counter()
    qemu_bin = vq.resolve_qemu_bin(args.qemu)
    exp = json.loads(args.mod_manifest.read_text(encoding="utf-8"))["exported_symbols"]
    ledger_addr = int(exp["g_plugin_ledger"], 16)
    elf = DEVKIT_ROOT / "build" / "plg_hwmon.elf"
    n_pass = 0

    with tempfile.TemporaryDirectory(prefix="s5-hwmon-qemu-") as td:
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
            "A:\\MODS\\LIST.TXT": b"hwmon.s5p\n",
            "A:\\MODS\\hwmon.s5p": (args.mods_dir / "hwmon.s5p").read_bytes(),
        }

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.bp(RET_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)
            h, _c, _v = vq.make_hle(sd, vq.OpenVGCanvas(960, 640))
            for a in list(h) + [0x064759CA]:
                g.bp(a)
            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1 and led["records"][0]["name"] == "hwmon.s5p", f"load failed: {led}"
            base = led["records"][0]["load_base"]
            fn_pct = (base + elf_sym_offset(elf, "fmt_pct")) | 1
            fn_volt = (base + elf_sym_offset(elf, "fmt_volt")) | 1
            log = g.rmem(0x07202050, 4096).replace(b"\x00", b"").decode("utf-8", "replace")
            assert "[hwmon] device monitor ready" in log, log[-300:]
            n_pass += 1
            print("[PASS] Test 1 (boot: fingerprints OK, page registered)")

            tick = [1000]

            def setv(v10: int) -> None:
                g.wmem(VA_V, struct.pack("<H", v10))

            def adv(ms: int) -> None:
                tick[0] += ms
                g.wmem(VA_TICK, struct.pack("<I", tick[0]))

            def call(fn: int) -> str:
                g.wmem(BUF, b"\x00" * 64)
                vq.run_thumb(g, fn, 0x0A002FF0, {RET_TRAP}, h, r0=0, r1=BUF, r2=48, lr=RET_TRAP)
                return g.rmem(BUF, 48).split(b"\x00", 1)[0].decode("utf-8")

            def pct() -> int | None:
                s = call(fn_pct)
                return None if s == "--" else int(s.replace("~", "").rstrip("%"))

            # 2. curve points (ROM 0x063194C0): a 31 s gap before each read restarts from the raw value
            for v10, want in ((840, 100), (850, 100), (804, 80), (773, 60), (757, 50), (742, 40), (712, 20), (676, 5), (656, 0), (640, 0)):
                setv(v10); adv(31000)
                assert pct() == want, (v10, want)
            for v10 in range(650, 860, 3):
                setv(v10); adv(31000)
                assert pct() == model_pct(v10), (v10, model_pct(v10))
            setv(829); adv(31000)
            assert call(fn_volt) == "8.29 V", call(fn_volt)
            n_pass += 1
            print("[PASS] Test 2 (ROM 0x063194C0 curve: 8.40V 100%, 8.04V 80%, 7.73V 60%, 7.42V 40%, 7.12V 20%, 6.76V 5%, 6.56V 0%; 8.29 V)")

            # 3. out of range
            setv(0); adv(1000)
            assert call(fn_pct) == "--" and call(fn_volt) == "--"
            setv(4000); adv(1000)
            assert call(fn_pct) == "--"
            n_pass += 1
            print("[PASS] Test 3 (out-of-range voltage -> \"--\")")

            # 4. smoothing: 8.00 V -> 7.60 V step
            setv(800); adv(31000)
            assert pct() == model_pct(800)
            setv(760)
            ema = 800 * 16
            for _ in range(6):
                adv(1000)
                got = pct()
                d = 760 * 16 - ema
                ema += (d - 7) // 8 if d < 0 else (d + 7) // 8
                want_v = ema / 16
                assert got == model_pct(int(want_v)) or abs(got - model_pct(int(round(want_v)))) <= 1, (got, want_v)
            s1 = pct()
            adv(200)
            assert pct() == s1, "resampled within 1 s"
            n_pass += 1
            print("[PASS] Test 4 (smoothing 1/8 per 1 s sample; no resample within the same second)")

            # 5. hysteresis (ROM 0x063194C0: 773 -> 60%, 776 -> 62%, 781 -> 65%)
            setv(773); adv(31000)
            assert pct() == 60
            setv(776)
            for _ in range(40):
                adv(1000); p = pct()
            assert p == 60, f"rise of 2 % must not show, got {p}"
            setv(781)
            for _ in range(40):
                adv(1000); p = pct()
            assert 63 <= p <= 65, f"rise of 3 % or more must show (within 2 % of 65), got {p}"
            setv(765)                       # drops follow the smoothed voltage with no extra hold
            seen = []
            for _ in range(40):
                adv(1000); seen.append(pct())
            assert seen[-1] == model_pct(765), seen
            assert all(b <= a for a, b in zip([p] + seen, seen)), seen
            n_pass += 1
            print("[PASS] Test 5 (drops follow the smoothed voltage; rises below 3 % ignored, then steps up)")

            # 6. restart after a gap
            setv(840); adv(31000)
            assert pct() == 100
            setv(740); adv(31000)
            assert pct() == model_pct(740)
            n_pass += 1
            print("[PASS] Test 6 (gap over 30 s restarts from the raw voltage)")

            # 7. temperatures
            prog = (unpack_dir / "03_program.bin").read_bytes()
            tbl = [struct.unpack_from("<4h", prog, 0x06F48D84 - 0x06280000 + 8 * i) for i in range(8)]

            def ntc(adc: int) -> int | None:
                if adc < 1 or adc > 1022:
                    return None
                for lo, hi, sl, off in tbl:
                    if lo < adc <= hi:
                        q = adc * sl
                        dc = (abs(q) // 100) * (1 if q >= 0 else -1) + off * 10 - 2730
                        c = (dc + 5) // 10 if dc >= 0 else -((-dc + 5) // 10)
                        return c if -30 <= c <= 125 else None
                return None

            fn = {n: (base + elf_sym_offset(elf, n)) | 1 for n in ("fmt_main", "fmt_body", "fmt_batt_t", "fmt_shots", "hw_tick")}

            def w16(a: int, v: int) -> None:
                g.wmem(a, struct.pack("<H", v))

            for adc in (50, 104, 200, 300, 357, 418, 450, 500, 650, 800, 900, 1000, 0, 1023):
                w16(0x08C9A3FC, adc)
                want = ntc(adc)
                assert call(fn["fmt_main"]) == ("--" if want is None else f"{want}°C"), (adc, call(fn["fmt_main"]))
            w16(0x08C9A42C, 461); w16(0x08C9A42A, 418)
            assert call(fn["fmt_body"]) == f"{max(ntc(461), ntc(418))}°C"
            w16(0x08C9A42C, 1023)
            assert call(fn["fmt_body"]) == f"{ntc(418)}°C", "one body channel open -> the other"
            w16(0x08C9A42A, 0)
            assert call(fn["fmt_body"]) == "--"
            for k, want in ((305, "32°C"), (263, "-10°C"), (100, "--"), (1000, "--")):
                w16(0x062A9226, k)
                assert call(fn["fmt_batt_t"]) == want, (k, call(fn["fmt_batt_t"]))
            n_pass += 1
            print("[PASS] Test 7 (temperatures via stock NTC table: main, body max, battery K; out of range \"--\")")

            # 8. photos since the last charge
            sym = lambda n: base + elf_sym_offset(elf, n, thumb=False)  # noqa: E731  (data symbols)

            def r32(a: int) -> int:
                return struct.unpack("<I", g.rmem(a, 4))[0]

            def setcnt(n: int) -> None:
                g.wmem(0x062BF004, struct.pack("<I", n))

            def tick(now: int) -> None:
                vq.run_thumb(g, fn["hw_tick"], 0x0A002FF0, {RET_TRAP}, h, r0=0, r1=now, lr=RET_TRAP)

            def power_on() -> None:          # what a fresh init leaves behind
                g.wmem(sym("s_cnt_ready"), b"\x00"); g.wmem(sym("s_started"), b"\x00")
                g.wmem(sym("s_dirty"), b"\x00")

            def shots() -> str:
                return call(fn["fmt_shots"])

            g.wmem(0x0B3939D8, b"\x00")
            setcnt(500); setv(800)
            power_on()
            assert shots() == "--"
            tick(100_000)                     # first heartbeat only arms the 5 s check
            assert shots() == "--"
            tick(105_000)
            assert shots() == "0 shots" and r32(sym("s_base")) == 500 and r32(sym("s_vmin")) == 800
            assert g.rmem(sym("s_dirty"), 1) == b"\x00", "first-run baseline must be saved"
            log = g.rmem(0x07202050, 4096).replace(b"\x00", b"").decode("utf-8", "replace")
            assert "[hwmon] first run: shot count starts" in log
            setcnt(512)
            assert shots() == "12 shots"
            # a shot just now blocks saving; recording blocks saving
            t = 115_000
            setv(780)
            g.wmem(0x0B3939D8, b"\x01")
            for _ in range(30):
                tick(t); t += 10_000
            assert r32(sym("s_vmin")) <= 790 and g.rmem(sym("s_dirty"), 1) == b"\x01", "no save while recording"
            g.wmem(0x0B3939D8, b"\x00")
            setcnt(513); tick(t); t += 10_000
            assert g.rmem(sym("s_dirty"), 1) == b"\x01", "no save right after a shot"
            tick(t); t += 10_000
            assert g.rmem(sym("s_dirty"), 1) == b"\x00", "saved once idle"
            assert r32(sym("s_vmin_saved")) == r32(sym("s_vmin")) == 780
            # power on with a small rise (0.20 V): baseline kept from KV
            g.wmem(sym("s_base"), struct.pack("<I", 0)); g.wmem(sym("s_vmin"), struct.pack("<I", 0))
            setv(800); power_on()
            tick(t); tick(t + 5_000); t += 20_000
            assert r32(sym("s_base")) == 500 and r32(sym("s_vmin")) == 780 and shots() == "13 shots", shots()
            # power on after a charge (+0.40 V): count restarts
            setv(820); power_on()
            tick(t); tick(t + 5_000); t += 20_000
            assert r32(sym("s_base")) == 513 and shots() == "0 shots"
            log = g.rmem(0x07202050, 4096).replace(b"\x00", b"").decode("utf-8", "replace")
            assert "[hwmon] charge detected: shot count restarts" in log
            # counter below the baseline (counter reset) restarts too
            setcnt(3); setv(820); power_on()
            tick(t); tick(t + 5_000)
            assert r32(sym("s_base")) == 3 and shots() == "0 shots"
            n_pass += 1
            print("[PASS] Test 8 (photos since charge: KV baseline, vmin tracking/saving, charge detection at power-on)")

    print(f"[DONE] ALL {n_pass}/8 hwmon.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
