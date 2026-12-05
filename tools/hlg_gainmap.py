#!/usr/bin/env python3
"""Merge a LUMIX DC-S5D LUT JPEG (SDR base) + in-camera HLG photo (.HSP) into an Ultra HDR JPEG.

Base image  = the lut17 JPEG (colours/look preserved everywhere).
Gain map    = per-pixel luminance ratio HDR/SDR from the HLG main image (BT.2100 HLG, 1000-nit OOTF),
              stored as an Adobe/Google hdrgm v1.0 gain map (JPEG + XMP + MPF), viewable as HDR in
              Chrome, Android Ultra HDR, recent iOS/macOS.

How the gain map is built (DC-S5D findings, 2026-12):
  * The HLG main image is the FULL frame resampled to 5984 px wide (not a crop of the 6000 px JPEG);
    a residual integer shift (typically 2 px vertically) is found by phase correlation.
  * Gain is headroom-only: pixels below SDR reference white (203 nit) keep the LUT JPEG exactly, only
    highlights brighter than that are lifted towards the HLG brightness (up to ~1000 nit, 4.9x).

Usage:
  python3 tools/hlg_gainmap.py P1190299.JPG P1190299.HSP P1190299_HDR.JPG
  python3 tools/hlg_gainmap.py /Volumes/SD/DCIM/119_PANA          # batch -> <folder>/HDR/*_HDR.JPG
Needs ffmpeg/ffprobe (HEVC Main10 decode), numpy and Pillow.
"""
from __future__ import annotations

import argparse
import io
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

SDR_WHITE_NITS = 203.0      # BT.2408 reference white (HLG 75%)
HLG_PEAK_NITS = 1000.0
OFFSET = 1.0 / 64.0          # hdrgm OffsetSDR / OffsetHDR


def hsp_hevc(path: Path) -> bytes:
    """Return the HEVC main-image bitstream inside a Panasonic .HSP (TIFF IFD0 StripOffsets)."""
    d = path.read_bytes()
    le = d[:2] == b"II"
    e = "<" if le else ">"
    ifd = struct.unpack(e + "I", d[4:8])[0]
    n = struct.unpack(e + "H", d[ifd:ifd + 2])[0]
    off = None
    for i in range(n):
        tag, typ, cnt, val = struct.unpack(e + "HHII", d[ifd + 2 + 12 * i: ifd + 14 + 12 * i])
        if tag == 0x0111:  # StripOffsets
            off = val if typ == 4 else val & 0xFFFF
    if off is None:
        raise SystemExit("HSP: no StripOffsets in IFD0")
    if d[off:off + 4] != b"\x00\x00\x00\x01":
        raise SystemExit("HSP: main image is not an Annex-B HEVC stream")
    return d[off:]


def decode_hlg(hevc: bytes, w: int, h: int) -> np.ndarray:
    """Decode HEVC Main10 (BT.2020 HLG, limited range) to HLG-encoded RGB float [0,1] at w x h."""
    cmd = ["ffmpeg", "-v", "error", "-f", "hevc", "-i", "pipe:0", "-frames:v", "1",
           "-vf", f"scale={w}:{h}:flags=area:in_color_matrix=bt2020:in_range=tv,format=rgb48le",
           "-f", "rawvideo", "pipe:1"]
    raw = subprocess.run(cmd, input=hevc, capture_output=True, check=True).stdout
    return np.frombuffer(raw, dtype="<u2").reshape(h, w, 3).astype(np.float32) / 65535.0


def hlg_to_display_nits_709(e: np.ndarray) -> np.ndarray:
    """BT.2100 HLG inverse OETF + OOTF (1000 nit, gamma 1.2), then BT.2020 -> BT.709 linear, in nits."""
    a, b, c = 0.17883277, 0.28466892, 0.55991073
    e = np.clip(e, 0.0, 1.0)
    scene = np.where(e <= 0.5, (e * e) / 3.0, (np.exp((e - c) / a) + b) / 12.0)
    ys = 0.2627 * scene[..., 0] + 0.6780 * scene[..., 1] + 0.0593 * scene[..., 2]
    disp = HLG_PEAK_NITS * scene * (np.maximum(ys, 1e-9) ** 0.2)[..., None]
    m = np.array([[1.6605, -0.5876, -0.0728],
                  [-0.1246, 1.1329, -0.0083],
                  [-0.0182, -0.1006, 1.1187]], dtype=np.float32)
    return np.clip(disp @ m.T, 0.0, None)


def srgb_to_linear(v: np.ndarray) -> np.ndarray:
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def luma709(rgb: np.ndarray) -> np.ndarray:
    return 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]


def phase_shift(a: np.ndarray, b: np.ndarray) -> tuple[int, int]:
    """Integer (dy, dx) such that a ~= roll(b, (dy, dx)); searched within +-8 px."""
    A = np.fft.rfft2(a - a.mean())
    B = np.fft.rfft2(b - b.mean())
    R = A * np.conj(B)
    r = np.fft.irfft2(R / (np.abs(R) + 1e-9), s=a.shape)
    r = np.roll(r, (8, 8), axis=(0, 1))[:17, :17]
    y, x = np.unravel_index(int(r.argmax()), r.shape)
    return int(y) - 8, int(x) - 8


def box_blur(x: np.ndarray, r: int) -> np.ndarray:
    if r <= 0:
        return x
    for ax in (0, 1):
        p = np.pad(x, [(r + 1, r) if i == ax else (0, 0) for i in range(2)], mode="edge")
        c = np.cumsum(p, axis=ax)
        hi = np.take(c, range(2 * r + 1, c.shape[ax]), axis=ax)
        lo = np.take(c, range(0, c.shape[ax] - 2 * r - 1), axis=ax)
        x = (hi - lo) / (2 * r + 1)
    return x


def app_segment(marker: int, payload: bytes) -> bytes:
    if len(payload) + 2 > 0xFFFF:
        raise SystemExit("APP segment too large")
    return struct.pack(">BBH", 0xFF, marker, len(payload) + 2) + payload


XMP_NS = b"http://ns.adobe.com/xap/1.0/\x00"


def xmp_primary(gm_len: int) -> bytes:
    x = ('<x:xmpmeta xmlns:x="adobe:ns:meta/" x:xmptk="Luminol gainmap_merge">'
         '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
         '<rdf:Description rdf:about="" xmlns:Container="http://ns.google.com/photos/1.0/container/" '
         'xmlns:Item="http://ns.google.com/photos/1.0/container/item/" '
         'xmlns:hdrgm="http://ns.adobe.com/hdr-gain-map/1.0/" hdrgm:Version="1.0">'
         '<Container:Directory><rdf:Seq>'
         '<rdf:li rdf:parseType="Resource"><Container:Item Item:Semantic="Primary" Item:Mime="image/jpeg"/></rdf:li>'
         f'<rdf:li rdf:parseType="Resource"><Container:Item Item:Semantic="GainMap" Item:Mime="image/jpeg" Item:Length="{gm_len}"/></rdf:li>'
         '</rdf:Seq></Container:Directory></rdf:Description></rdf:RDF></x:xmpmeta>')
    return XMP_NS + x.encode()


def xmp_gainmap(gmin: float, gmax: float) -> bytes:
    x = ('<x:xmpmeta xmlns:x="adobe:ns:meta/" x:xmptk="Luminol gainmap_merge">'
         '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
         '<rdf:Description rdf:about="" xmlns:hdrgm="http://ns.adobe.com/hdr-gain-map/1.0/" '
         f'hdrgm:Version="1.0" hdrgm:GainMapMin="{gmin:.6f}" hdrgm:GainMapMax="{gmax:.6f}" '
         f'hdrgm:Gamma="1.0" hdrgm:OffsetSDR="{OFFSET:.6f}" hdrgm:OffsetHDR="{OFFSET:.6f}" '
         f'hdrgm:HDRCapacityMin="0.0" hdrgm:HDRCapacityMax="{gmax:.6f}" hdrgm:BaseRenditionIsHDR="False"/>'
         '</rdf:RDF></x:xmpmeta>')
    return XMP_NS + x.encode()


def mpf_payload(primary_len: int, gm_len: int, gm_offset_rel: int) -> bytes:
    """CIPA DC-007 MP Index IFD (big-endian) with 2 entries."""
    entries_off = 8 + 2 + 3 * 12 + 4
    ifd = struct.pack(">H", 3)
    ifd += struct.pack(">HHI4s", 0xB000, 7, 4, b"0100")
    ifd += struct.pack(">HHII", 0xB001, 4, 1, 2)
    ifd += struct.pack(">HHII", 0xB002, 7, 32, entries_off)
    ifd += struct.pack(">I", 0)
    ent = struct.pack(">IIIHH", 0x030000, primary_len, 0, 0, 0)
    ent += struct.pack(">IIIHH", 0x000000, gm_len, gm_offset_rel, 0, 0)
    return b"MPF\x00" + b"MM\x00\x2a" + struct.pack(">I", 8) + ifd + ent


def jpeg_bytes(img: Image.Image, quality: int, exif: bytes | None = None) -> bytes:
    bio = io.BytesIO()
    kw = {"quality": quality, "subsampling": 0 if img.mode == "RGB" else None}
    kw = {k: v for k, v in kw.items() if v is not None}
    if exif:
        kw["exif"] = exif
    img.save(bio, "JPEG", **kw)
    return bio.getvalue()


def insert_after_app1(jpg: bytes, segs: bytes) -> bytes:
    """Insert segments after SOI and any leading APP0/APP1 (EXIF) segments."""
    assert jpg[:2] == b"\xff\xd8"
    p = 2
    while jpg[p] == 0xFF and jpg[p + 1] in (0xE0, 0xE1):
        p += 2 + struct.unpack(">H", jpg[p + 2:p + 4])[0]
    return jpg[:p] + segs + jpg[p:]


def merge_pair(sdr_path: Path, hsp_path: Path, out_path: Path, a: argparse.Namespace) -> str:
    """Build one Ultra HDR JPEG; returns a one-line summary."""
    sdr_img = Image.open(sdr_path)
    exif = sdr_img.info.get("exif")
    sdr_img = sdr_img.convert("RGB")
    W, H = sdr_img.size

    hevc = hsp_hevc(hsp_path)
    probe = subprocess.run(["ffprobe", "-v", "error", "-f", "hevc", "-show_entries", "stream=width,height",
                            "-of", "csv=p=0", "pipe:0"], input=hevc, capture_output=True, check=True)
    hw, hh = (int(x) for x in probe.stdout.decode().strip().split(",")[:2])

    s = a.gm_scale
    # The HLG main image is the FULL frame resampled to hw x hh (6000 -> 5984 wide), not a crop.
    # Work at half resolution, register the residual integer shift, then pool into the gain map grid.
    ww, wh = W // 2, H // 2
    hdr_l = luma709(hlg_to_display_nits_709(decode_hlg(hevc, ww, wh)) / SDR_WHITE_NITS)
    sdr_l = luma709(srgb_to_linear(np.asarray(sdr_img.resize((ww, wh), Image.Resampling.BOX),
                                              dtype=np.float32) / 255.0))
    dy, dx = phase_shift(np.log2(hdr_l + OFFSET), np.log2(sdr_l + OFFSET))
    hdr_l = np.roll(hdr_l, (-dy, -dx), axis=(0, 1))
    hdr_l, sdr_l = box_blur(hdr_l, a.blur), box_blur(sdr_l, a.blur)

    # Headroom-only gain: boost only where the HLG scene exceeds SDR reference white, so mid-tones and
    # shadows keep the LUT look exactly; highlights get the HLG brightness.  Scaled by how bright the
    # SDR base already is there (a highlight the LUT rendered dim is not pushed to full HDR).
    head = np.maximum(hdr_l, 1.0)
    lg = np.log2((head + OFFSET) / (1.0 + OFFSET)) * np.clip(sdr_l / 0.5, 0.0, 1.0)
    k = s // 2
    gh_, gw_ = wh // k, ww // k
    lg = lg[:gh_ * k, :gw_ * k].reshape(gh_, k, gw_, k).mean(axis=(1, 3))
    gmin = 0.0                                    # never darken the LUT look
    gmax = float(min(a.max_stops, max(0.5, float(lg.max()))))
    lg = np.clip(lg, gmin, gmax)
    gm8 = np.round((lg - gmin) / (gmax - gmin) * 255.0).astype(np.uint8)
    gm_jpg = jpeg_bytes(Image.fromarray(gm8, "L"), 90)
    gm_full = insert_after_app1(gm_jpg, app_segment(0xE1, xmp_gainmap(gmin, gmax)))

    base = jpeg_bytes(sdr_img, a.quality, exif)
    # Two passes: MPF needs final primary length and the MPF header position.
    xmp_seg = app_segment(0xE1, xmp_primary(len(gm_full)))
    mpf_dummy = app_segment(0xE2, mpf_payload(0, 0, 0))
    prim = insert_after_app1(base, xmp_seg + mpf_dummy)
    mpf_pos = prim.find(b"MPF\x00") + 4                 # MP header (TIFF) start
    primary_len = len(prim)
    mpf_real = app_segment(0xE2, mpf_payload(primary_len, len(gm_full), primary_len - mpf_pos))
    assert len(mpf_real) == len(mpf_dummy)
    prim = prim.replace(mpf_dummy, mpf_real, 1)
    out_path.write_bytes(prim + gm_full)

    return (f"{out_path.name}: SDR {W}x{H}, HLG {hw}x{hh}, shift dy={dy} dx={dx}, "
            f"gain max x{2 ** gmax:.1f} ({gmax:.2f} stops), {len(prim) + len(gm_full):,} B")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="+", help="SDR.JPG PHOTO.HSP OUT.JPG, or one folder (batch)")
    ap.add_argument("--out-dir", type=Path, help="batch output folder (default: <folder>/HDR)")
    ap.add_argument("--gm-scale", type=int, default=4, help="gain map downscale factor (even)")
    ap.add_argument("--max-stops", type=float, default=3.0, help="clamp HDR headroom (log2)")
    ap.add_argument("--quality", type=int, default=95, help="JPEG quality of the re-encoded base image")
    ap.add_argument("--blur", type=int, default=2, help="box-blur radius (half-res px) before the ratio")
    a = ap.parse_args()
    if a.gm_scale < 2 or a.gm_scale % 2:
        ap.error("--gm-scale must be an even number >= 2")

    if len(a.inputs) == 3:
        print(merge_pair(Path(a.inputs[0]), Path(a.inputs[1]), Path(a.inputs[2]), a))
        return 0
    if len(a.inputs) != 1 or not Path(a.inputs[0]).is_dir():
        ap.error("give SDR.JPG PHOTO.HSP OUT.JPG, or a single folder")

    src = Path(a.inputs[0])
    out_dir = a.out_dir or (src / "HDR")
    out_dir.mkdir(parents=True, exist_ok=True)
    hsps = sorted(p for p in src.iterdir() if p.suffix.upper() == ".HSP")
    done = 0
    for hsp in hsps:
        jpg = next((p for p in src.iterdir() if p.stem == hsp.stem and p.suffix.upper() in (".JPG", ".JPEG")), None)
        if jpg is None:
            print(f"{hsp.name}: no matching JPEG (shoot RAW+JPEG or JPEG with HLG photo on), skipped")
            continue
        try:
            print(merge_pair(jpg, hsp, out_dir / f"{hsp.stem}_HDR.JPG", a))
            done += 1
        except (subprocess.CalledProcessError, SystemExit, ValueError) as e:
            print(f"{hsp.name}: failed ({e})")
    print(f"{done}/{len(hsps)} HLG photos merged -> {out_dir}")
    return 0 if done or not hsps else 1


if __name__ == "__main__":
    sys.exit(main())
