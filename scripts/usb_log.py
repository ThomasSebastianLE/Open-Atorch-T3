#!/usr/bin/env python3
"""
Read live printf log and persistent exception crash dumps from T3 over USB EP0
(GET_STATUS wIndex=0x00FE, wValue=0x00C0..0x00DF for 2KB debug buffer, wValue=0x00F9 to clear+reboot).
"""
from __future__ import annotations

import argparse
import bisect
import pathlib
import re
import struct
import sys
import time

import libusb_package
import usb.core

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
SYMBOL_TBL = REPO_ROOT / "sdk" / "ac707n" / "SDK" / "cpu" / "br35" / "tools" / "symbol_tbl.txt"

T3_DBG_MAGIC = 0x54334442  # "T3DB"
T3_DBG_CRASH_MAGIC = 0x43525348  # "CRSH"
T3_DBG_LOG_CAP = 992
T3_DBG_EXCPT_CAP = 1024
HDR_FMT = "<IIIHHHHIII"


def find_t3() -> usb.core.Device:
    backend = libusb_package.get_libusb1_backend()
    for pid in (0x5B50, 0x5750):
        dev = usb.core.find(idVendor=0x0483, idProduct=pid, backend=backend)
        if dev is not None:
            return dev
    raise RuntimeError("Kein T3 USB-Geraet (0483:5B50 / 0483:5750) gefunden.")


def read_dbg_buffer(dev: usb.core.Device) -> bytes:
    out = bytearray()
    for chunk in range(32):
        blk = bytes(dev.ctrl_transfer(0x83, 0x00, 0x00C0 + chunk, 0x00FE, 64, timeout=1500))
        if len(blk) != 64:
            raise RuntimeError(f"Chunk {chunk} lieferte {len(blk)} statt 64 Bytes")
        out.extend(blk)
    return bytes(out)


def unwrap_ring(buf: bytes, head: int, length: int) -> bytes:
    if length == 0:
        return b""
    if length > T3_DBG_LOG_CAP:
        length = T3_DBG_LOG_CAP
    if length < T3_DBG_LOG_CAP and head == length:
        return buf[:length]
    start = head % T3_DBG_LOG_CAP
    if length < T3_DBG_LOG_CAP:
        start = (head - length) % T3_DBG_LOG_CAP
    out = bytearray(length)
    for i in range(length):
        out[i] = buf[(start + i) % T3_DBG_LOG_CAP]
    return bytes(out)


def load_symbols(path: pathlib.Path) -> tuple[list[int], list[tuple[int, str, str]]]:
    if not path.exists():
        return [], []
    entries: list[tuple[int, str, str]] = []
    line_re = re.compile(r"^([0-9a-fA-F]{8})\s+\S+\s+\S+\s+\S+\s+([0-9a-fA-F]{8})\s+(\S+)(?:\s+(.*))?$")
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = line_re.match(line.strip())
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(2), 16)
        name = m.group(3)
        src = (m.group(4) or "").strip()
        if addr == 0:
            continue
        if (0x00100000 <= addr < 0x00140000) or (0x0C000000 <= addr < 0x0C200000):
            entries.append((addr, name, src))
            if size > 0:
                pass
    entries.sort(key=lambda x: x[0])
    addrs = [e[0] for e in entries]
    return addrs, entries


def resolve_addr(addr: int, addrs: list[int], entries: list[tuple[int, str, str]]) -> str | None:
    if not addrs:
        return None
    idx = bisect.bisect_right(addrs, addr) - 1
    if idx < 0:
        return None
    sym_addr, name, src = entries[idx]
    off = addr - sym_addr
    if off > 0x10000:
        return None
    return f"{name}+0x{off:x}" + (f" ({src})" if src else "")


def annotate_addresses(text: str, addrs: list[int], entries: list[tuple[int, str, str]]) -> list[str]:
    if not addrs:
        return []
    found: list[str] = []
    seen: set[int] = set()
    for m in re.finditer(r"\b(?:0x)?(0[cC]0[0-9a-fA-F]{5}|001[0-3][0-9a-fA-F]{4})\b", text):
        val = int(m.group(1), 16)
        if val in seen:
            continue
        seen.add(val)
        sym = resolve_addr(val, addrs, entries)
        if sym:
            found.append(f"  0x{val:08x} -> {sym}")
    return found


def decode_dump(raw: bytes) -> dict:
    magic, crash_magic, boot_count, log_head, log_len, excpt_len, flags, stage, _r0, _r1 = struct.unpack_from(
        HDR_FMT, raw, 0
    )
    log_raw = raw[32 : 32 + T3_DBG_LOG_CAP]
    excpt_raw = raw[32 + T3_DBG_LOG_CAP : 32 + T3_DBG_LOG_CAP + T3_DBG_EXCPT_CAP]
    log_bytes = unwrap_ring(log_raw, log_head, log_len) if magic == T3_DBG_MAGIC else b""
    excpt_bytes = excpt_raw[: min(excpt_len, T3_DBG_EXCPT_CAP)] if magic == T3_DBG_MAGIC else b""
    return {
        "magic": magic,
        "crash_magic": crash_magic,
        "boot_count": boot_count,
        "log_head": log_head,
        "log_len": log_len,
        "excpt_len": excpt_len,
        "flags": flags,
        "stage": stage,
        "log_text": log_bytes.decode("utf-8", errors="replace"),
        "excpt_text": excpt_bytes.decode("utf-8", errors="replace"),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Read T3 USB live log & crash dump")
    ap.add_argument("-f", "--follow", action="store_true", help="Continuously tail live log")
    ap.add_argument("--clear", action="store_true", help="Clear crash/log buffer and soft-reboot T3")
    args = ap.parse_args()

    dev = find_t3()
    print(f"[usb_log] Verbunden mit {dev.idVendor:04x}:{dev.idProduct:04x}")

    if args.clear:
        try:
            dev.ctrl_transfer(0x83, 0x00, 0x00F9, 0x00FE, 0, timeout=1000)
        except usb.core.USBError:
            pass
        print("[usb_log] Crash-Flag geloescht & Soft-Reset ausgeloest.")
        return 0

    addrs, entries = load_symbols(SYMBOL_TBL)
    raw = read_dbg_buffer(dev)
    d = decode_dump(raw)

    st = (d["stage"] >> 24) & 0xFF
    sub = (d["stage"] >> 16) & 0xFF
    prog = d["stage"] & 0xFFFF
    print(
        f"[usb_log] magic=0x{d['magic']:08x} crash=0x{d['crash_magic']:08x} "
        f"boots={d['boot_count']} flags=0x{d['flags']:04x} "
        f"stage={st}.{sub}.{prog} log={d['log_len']}B (head={d['log_head']}) excpt={d['excpt_len']}B"
    )
    if d["magic"] != T3_DBG_MAGIC:
        print("[usb_log] Debug-Header nicht initialisiert.")
        return 1

    print("\n--- LIVE / PRE-CRASH LOG ---")
    sys.stdout.write(d["log_text"])
    if d["log_text"] and not d["log_text"].endswith("\n"):
        sys.stdout.write("\n")

    if d["crash_magic"] == T3_DBG_CRASH_MAGIC or d["excpt_len"] > 0:
        print("\n--- EXCEPTION DUMP ---")
        sys.stdout.write(d["excpt_text"])
        if d["excpt_text"] and not d["excpt_text"].endswith("\n"):
            sys.stdout.write("\n")
        syms = annotate_addresses(d["excpt_text"], addrs, entries)
        if syms:
            print("\n--- SYMBOL RESOLUTION ---")
            for s in syms:
                print(s)

    if not args.follow:
        return 0

    last_head = d["log_head"]
    print("\n[usb_log] --follow aktiv (Ctrl+C zum Beenden)...")
    try:
        while True:
            time.sleep(0.25)
            try:
                raw = read_dbg_buffer(dev)
            except usb.core.USBError:
                time.sleep(0.5)
                continue
            d2 = decode_dump(raw)
            delta = (d2["log_head"] - last_head) & 0xFFFF
            if delta > 0:
                if delta >= T3_DBG_LOG_CAP:
                    sys.stdout.write(d2["log_text"])
                else:
                    log_raw = raw[32 : 32 + T3_DBG_LOG_CAP]
                    chunk = unwrap_ring(log_raw, d2["log_head"], delta)
                    sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                sys.stdout.flush()
                last_head = d2["log_head"]
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
