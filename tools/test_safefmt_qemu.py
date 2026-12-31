#!/usr/bin/env python3
r"""Real Cortex-A7 QEMU E2E test for safefmt.s5p (camera "Format" keeps Luminol files).

Runs the real S5_DK.BIN + safefmt.s5p against stock MC801 V2.90 03/05/07. The hooked call site
0x063EAE94 (BL -> stock format worker 0x063EACFA) is called with a format job; the stock worker and
the FS helpers are HLE stubs that record their calls. FS_FIND_FIRST walks a virtual folder tree
and calls the plugin's real find callback in guest code for every entry.

  1. Boot: fingerprints pass, the call site is hooked, the item defaults to on.
  2. Card 1: folder scan, RMTREE \DCIM, MKDIR \DCIM, unlink CACHE.DAT, then the stock tail
     (unmount, remount, notify, progress 100, callback, ring done); the stock worker is not called.
  3. Card 2 uses its own drive context.
  4. A folder exactly 3 levels below \DCIM is fine; one 4 levels down aborts with 0xA407 before
     anything is deleted (the card is still remounted and the callback still runs).
  5. Falls through to the stock worker: write-protect, unreadable card, mode_flags != 0,
     internal slot, item off.
  6. FS_PARSE_PATH failure or a different drive returns 0xA401 and never runs the stock full format.
  7. Same slot already busy -> 0xA409, callback + ring done, no unmount.
  8. A failed remount is reported and notify is skipped.
  9. Hot unload restores the call site.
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

RET_TRAP, CB_TRAP = 0x0A003F00, 0x0A003F10
SCRATCH = 0x0A120000
JOB, RES, REC, INFO, USER_CB = SCRATCH + 0x100, SCRATCH + 0x200, SCRATCH + 0x300, SCRATCH + 0x400, 0x0A003E80
CS = 0x063EAE94
STOCK = 0x063EACFA
FN = {
    "check": 0x0668794A, "wp": 0x064272F0, "parse": 0x06426DA6, "rmtree": 0x065D3DCA,
    "mkdir": 0x065D3B3E, "unlink": 0x065D3984, "find": 0x065D3C72, "find_close": 0x065D3D62,
    "unmount": 0x06426F80, "remount": 0x063E374A, "notify": 0x063EA1EA, "ring_done": 0x063EA800,
}
CTX = [0x8C2C41C0 + s * 0x00120F10 + 0x00098ED8 for s in range(2)]
CACHE = "\\PRIVATE\\PANA_GRP\\PAVC\\LUMIX\\CACHE.DAT"


def elf_sym_offset(elf_path: Path, sym_name: str) -> int:
    with elf_path.open("rb") as f:
        for s in ELFFile(f).get_section_by_name(".symtab").iter_symbols():
            if s.name == sym_name:
                return s["st_value"] & ~1
    raise KeyError(sym_name)


def main() -> None:
    ap = vq.add_common_qemu_args(argparse.ArgumentParser(description="safefmt.s5p QEMU E2E"))
    args = ap.parse_args()
    t0 = time.perf_counter()
    qemu_bin = vq.resolve_qemu_bin(args.qemu)
    exp = json.loads(args.mod_manifest.read_text(encoding="utf-8"))["exported_symbols"]
    ledger_addr = int(exp["g_plugin_ledger"], 16)
    unload_fn = int(exp["s5_plugin_unload"], 16) | 1
    elf = DEVKIT_ROOT / "build" / "plg_safefmt.elf"
    n_pass = 0

    with tempfile.TemporaryDirectory(prefix="s5-safefmt-qemu-") as td:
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
            "A:\\MODS\\LIST.TXT": b"safefmt.s5p\n",
            "A:\\MODS\\safefmt.s5p": (args.mods_dir / "safefmt.s5p").read_bytes(),
        }

        with vq.QemuBox(qemu_bin, "3G", loads, td_path / "run") as qb:
            g = qb.gdb
            g.wmem(RET_TRAP, b"\x00\xbf\x00\xbf")
            g.wmem(CB_TRAP, b"\x00\xbf\x00\xbf")
            g.wmem(USER_CB, b"\x70\x47")
            g.bp(RET_TRAP)
            g.bp(CB_TRAP)
            vq.enable_normal_mmu(g, trap=RET_TRAP)
            h, _counts, _canvas = vq.make_hle(sd, vq.OpenVGCanvas(960, 640))
            orig_parse = h[FN["parse"]]

            st: dict = {}
            tree: dict[str, list[tuple[str, bool]]] = {}

            def reset(**kw) -> None:
                st.clear()
                st.update(wp=0, check=0, remount_rc=0, parse_drv=None, calls=[], stock=0, cb=0,
                          finds=0, closes=0)
                st.update(kw)

            def cstr(va: int) -> str:
                return g.rmem(va, 96).split(b"\x00", 1)[0].decode("ascii", "replace")

            def rec(name: str, *a) -> None:
                st["calls"].append((name, *a))

            def guest_call(fn: int, r0: int, r1: int) -> int:
                saved = [g.rreg(i) for i in range(16)] + [g.rreg(25)]
                _, rc = vq.run_thumb(g, fn, (saved[13] - 0x400) & ~7, {CB_TRAP}, h, r0=r0, r1=r1, lr=CB_TRAP)
                for i in range(16):
                    g.wreg(i, saved[i])
                g.wreg(25, saved[16])
                return rc

            def hle_find(gg) -> None:
                drv, spec_p, hnd_p = gg.rreg(0), gg.rreg(1), gg.rreg(2)
                pat_p, _flags, _mx, _rsv, cb, ctx = struct.unpack("<IHHIII", gg.rmem(spec_p, 20))
                pat = cstr(pat_p)
                if pat == "A:\\MODS\\*.*":  # Core at boot: sizes and times of the plugin files
                    gg.wreg(0, 0xA508)
                    return
                assert pat.endswith("\\*") and drv in CTX, f"find {pat!r} drv=0x{drv:08X}"
                st["finds"] += 1
                gg.wmem(hnd_p, struct.pack("<I", 0x55))
                d = pat[:-2]
                if d not in tree:
                    gg.wreg(0, 0xA404)
                    return
                stopped = False
                for name, is_dir in [(".", True), ("..", True)] + tree[d]:
                    r = bytearray(128)
                    short = name[:12].encode()
                    r[0:len(short)] = short
                    full = (d + "\\" + name).encode()[:60]
                    r[0x0D:0x0D + len(full)] = full
                    struct.pack_into("<I", r, 0x58, 0x10 if is_dir else 0x20)
                    gg.wmem(REC, bytes(r))
                    gg.wmem(INFO, struct.pack("<II", 0, ctx))
                    if guest_call(cb, REC, INFO) == 0:
                        stopped = True
                        break
                gg.wreg(0, 0 if stopped else 0xA508)

            def hle_parse(gg) -> None:
                p = cstr(gg.rreg(0))
                if p in ("A:\\DCIM", "B:\\DCIM"):
                    drv = CTX[0 if p[0] == "A" else 1] if st["parse_drv"] is None else st["parse_drv"]
                    gg.wmem(gg.rreg(1), struct.pack("<I", drv))
                    gg.wmem(gg.rreg(2), struct.pack("<I", gg.rreg(0) + 2))
                    gg.wreg(0, 0)
                    rec("parse", p)
                    return
                orig_parse(gg)

            def stub(name, ret=0, args_=1, strs=()):
                def f(gg) -> None:
                    a = [gg.rreg(i) for i in range(args_)]
                    for i in strs:
                        a[i] = cstr(a[i])
                    rec(name, *a)
                    gg.wreg(0, st[ret] if isinstance(ret, str) else ret)
                return f

            def hle_stock(gg) -> None:
                st["stock"] += 1

            def hle_close(gg) -> None:
                st["closes"] = st.get("closes", 0) + 1  # also called once at boot
                gg.wreg(0, 0)

            def hle_cb(gg) -> None:
                st["cb"] += 1

            h[STOCK] = hle_stock
            h[FN["find"]] = hle_find
            h[FN["find_close"]] = hle_close
            h[FN["parse"]] = hle_parse
            h[FN["wp"]] = stub("wp", "wp")
            h[FN["check"]] = stub("check", "check", 2)
            h[FN["rmtree"]] = stub("rmtree", 0, 2, (1,))
            h[FN["mkdir"]] = stub("mkdir", 0, 2, (1,))
            h[FN["unlink"]] = stub("unlink", 0, 2, (1,))
            h[FN["unmount"]] = stub("unmount")
            h[FN["remount"]] = stub("remount", "remount_rc", 2)
            h[FN["notify"]] = stub("notify")
            h[FN["ring_done"]] = stub("ring_done")
            h[USER_CB] = hle_cb
            for a in list(h) + [0x064759CA]:
                g.bp(a)

            g.wmem(0x0A003000, struct.pack("<II", 3, 1))
            vq.run_thumb(g, 0x064759C6, 0x0A002FF0, {0x064759CA}, h, r0=0x0A003000)
            led = vq.read_ledger(g, ledger_addr)
            assert led["loaded_count"] == 1 and led["records"][0]["name"] == "safefmt.s5p", f"load failed: {led}"
            base = led["records"][0]["load_base"]
            sym = lambda n: base + elf_sym_offset(elf, n)  # noqa: E731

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

            def ring_log() -> str:
                return g.rmem(0x07202050, 4096).replace(b"\x00", b"").decode("utf-8", "replace")

            def fmt(slot: int, mode_flags: int = 0) -> tuple[int, int]:
                g.wmem(JOB, struct.pack("<IIIIBB2x", 0, 0x77, slot, USER_CB | 1, mode_flags, 0))
                g.wmem(RES, b"\xEE" * 20)
                vq.run_thumb(g, bl_target(CS) | 1, 0x0A002FF0, {RET_TRAP}, h, r0=JOB, r1=RES, lr=RET_TRAP)
                return struct.unpack("<HH", g.rmem(RES, 4))

            def names() -> list[str]:
                return [c[0] for c in st["calls"]]

            # 1. boot
            assert r32(CS) != struct.unpack_from("<I", prog, CS - 0x06280000)[0], "call site not hooked"
            assert struct.unpack("<i", g.rmem(sym("s_on"), 4))[0] == 1, "default must be on"
            assert "[safefmt] format keeps Luminol files" in ring_log(), ring_log()[-400:]
            n_pass += 1
            print("[PASS] Test 1 (boot: fingerprints OK, call site hooked, default on)")

            # 2. card 1
            tree.clear()
            tree.update({"\\DCIM": [("100_PANA", True), ("101_PANA", True), ("X.TXT", False)],
                         "\\DCIM\\100_PANA": [("P1.JPG", False), ("P1.RW2", False)],
                         "\\DCIM\\101_PANA": []})
            reset()
            status, prog_ = fmt(0)
            assert (status, prog_) == (0, 100), (hex(status), prog_)
            assert st["stock"] == 0 and st["cb"] == 1, st
            assert names() == ["wp", "check", "parse", "rmtree", "mkdir", "unlink", "unmount", "remount",
                               "notify", "ring_done"], names()
            c = dict((x[0], x[1:]) for x in st["calls"])
            assert c["check"] == (CTX[0], 1) and c["rmtree"] == (CTX[0], "\\DCIM"), c
            assert c["mkdir"] == (CTX[0], "\\DCIM") and c["unlink"] == (CTX[0], CACHE), c
            assert c["unmount"] == (0,) and c["remount"] == (CTX[0], 0) and c["ring_done"] == (0x77,), c
            assert st["finds"] == 5 and st["closes"] == st["finds"], st
            assert "[safefmt] card 1: DCIM cleared, folders 2, rc=0x0000" in ring_log(), ring_log()[-400:]
            n_pass += 1
            print("[PASS] Test 2 (card 1: scan, RMTREE + MKDIR \\DCIM, CACHE.DAT, stock tail, no full format)")

            # 3. card 2
            reset()
            assert fmt(1) == (0, 100)
            c = dict((x[0], x[1:]) for x in st["calls"])
            assert c["parse"] == ("B:\\DCIM",) and c["rmtree"] == (CTX[1], "\\DCIM"), c
            assert c["remount"] == (CTX[1], 1) and c["notify"] == (1,) and st["stock"] == 0, c
            n_pass += 1
            print("[PASS] Test 3 (card 2 uses its own drive context)")

            # 4. depth limit
            tree.clear()
            tree.update({"\\DCIM": [("A", True)], "\\DCIM\\A": [("B", True)],
                         "\\DCIM\\A\\B": [("C", True)], "\\DCIM\\A\\B\\C": [("F.JPG", False)]})
            reset()
            assert fmt(0) == (0, 100) and "rmtree" in names(), names()
            tree["\\DCIM\\A\\B\\C"].append(("D", True))
            tree["\\DCIM\\A\\B\\C\\D"] = []
            reset()
            status, prog_ = fmt(0)
            assert (status, prog_) == (0xA407, 100), hex(status)
            assert not {"rmtree", "mkdir", "unlink"} & set(names()), names()
            assert names()[-4:] == ["unmount", "remount", "notify", "ring_done"] and st["cb"] == 1 and st["stock"] == 0
            assert "card 1: kept card as is, folders 3, rc=0xA407" in ring_log(), ring_log()[-400:]
            n_pass += 1
            print("[PASS] Test 4 (3 levels below \\DCIM OK; 4 levels -> 0xA407, nothing deleted)")

            # 5. stock fall-through
            tree.clear()
            tree.update({"\\DCIM": [("100_PANA", True)], "\\DCIM\\100_PANA": []})
            for label, kw, slot, mf in (("write-protect", {"wp": 1}, 0, 0), ("unreadable", {"check": 0xA411}, 0, 0),
                                        ("mode_flags", {}, 0, 1), ("internal", {}, 2, 0)):
                reset(**kw)
                fmt(slot, mf)
                assert st["stock"] == 1 and not {"rmtree", "unmount", "ring_done"} & set(names()), (label, st)
            g.wmem(sym("s_on"), struct.pack("<i", 0))
            reset()
            fmt(0)
            assert st["stock"] == 1 and names() == [], st
            g.wmem(sym("s_on"), struct.pack("<i", 1))
            n_pass += 1
            print("[PASS] Test 5 (stock format for write-protect, unreadable card, mode_flags, internal, item off)")

            # 6. parse failure never wipes
            reset(parse_drv=0x12345678)
            status, _ = fmt(0)
            assert status == 0xA401 and st["stock"] == 0 and "rmtree" not in names() and st["finds"] == 0, st
            n_pass += 1
            print("[PASS] Test 6 (wrong drive from FS_PARSE_PATH -> 0xA401, no full format, nothing deleted)")

            # 7. busy
            g.wmem(sym("s_busy"), struct.pack("<I", 1))
            reset()
            status, prog_ = fmt(0)
            assert (status, prog_) == (0xA409, 100) and names() == ["ring_done"] and st["cb"] == 1, (hex(status), st)
            g.wmem(sym("s_busy"), struct.pack("<I", 0))
            n_pass += 1
            print("[PASS] Test 7 (same slot busy -> 0xA409, callback + ring done only)")

            # 8. remount failure
            reset(remount_rc=0xA411)
            status, _ = fmt(0)
            assert status == 0xA411 and "notify" not in names() and st["cb"] == 1, (hex(status), names())
            n_pass += 1
            print("[PASS] Test 8 (failed remount reported, notify skipped)")

            # 9. unload
            g.wmem(SCRATCH + 0x800, b"safefmt.s5p\x00")
            _, rc = vq.run_thumb(g, unload_fn, 0x0A002FF0, {RET_TRAP}, h, r0=SCRATCH + 0x800, lr=RET_TRAP)
            assert rc == 0, f"unload rc={rc}"
            assert r32(CS) == struct.unpack_from("<I", prog, CS - 0x06280000)[0], "call site not restored"
            n_pass += 1
            print("[PASS] Test 9 (hot unload restores the call site)")

    print(f"[DONE] ALL {n_pass}/9 safefmt.s5p QEMU tests PASSED in {time.perf_counter() - t0:.1f}s")


if __name__ == "__main__":
    main()
