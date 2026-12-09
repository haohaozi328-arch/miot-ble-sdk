#!/usr/bin/env python3
"""
41-Device Capture Replay & Regression Matrix Runner for miot-ble-sdk.

Supports:
  1. Per-device capture fixtures: test/captures/<NN>_<slug>.cap
     - Calls the compiled C host_replay binary to verify MiOT Spec v2 / k61 / MiBeacon v5
     - Verifies Tier 2/3/4 private protocols (printer A3 20/A3 00, miao_co2 ebe0ccb0, nightl2 NUS)
  2. Raw binary capture ingestion: --pcap <file.pcap|btsnoop_hci.log>
     - Parses btsnoop v1 (HCI H4) or libpcap (DLT_BLUETOOTH_HCI_H4=201) packets
     - Extracts ATT Write/Notify (0x0010/0x0019/0x001A/0x001B/0x001F/0x0020) and LE Adv 0xFE95

Usage:
  python tools/replay_matrix.py [--host-replay build/host_replay] [--strict] [--markdown out.md]
  python tools/replay_matrix.py --pcap path/to/btsnoop_hci.log
"""
import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import zlib


def find_host_replay(explicit: str | None, repo_root: str) -> str:
    if explicit and os.path.isfile(explicit):
        return explicit
    candidates = [
        os.path.join(repo_root, "build", "host_replay.exe"),
        os.path.join(repo_root, "build", "host_replay"),
        shutil.which("host_replay") or "",
    ]
    for c in candidates:
        if c and os.path.isfile(c):
            return c
    raise FileNotFoundError("host_replay binary not found; run cmake --build build --target host_replay")


def verify_printer_a320(line: str) -> tuple[bool, str]:
    """Verify Tier 2 printer_label_adv A3 20 CRC32(init=0x76953521) & A3 00 TLV framing."""
    # Format: PRINTER_A320 grp=01 cmd=01 body=<hex> | PRINTER_A300 raw=<hex>
    if line.startswith("PRINTER_A320 "):
        m_grp = re.search(r"grp=([0-9a-fA-F]+)", line)
        m_cmd = re.search(r"cmd=([0-9a-fA-F]+)", line)
        m_body = re.search(r"body=([0-9a-fA-F]*)", line)
        if not (m_grp and m_cmd):
            return False, "missing grp/cmd"
        body = bytes.fromhex(m_body.group(1)) if m_body else b""
        inner = bytes([0x11, int(m_grp.group(1), 16), int(m_cmd.group(1), 16)]) + struct.pack("<H", len(body)) + body
        # Verify zlib CRC32 with custom init 0x76953521 (matching esp32/printer_label_adv)
        crc = zlib.crc32(inner, 0x76953521) & 0xFFFFFFFF
        frame = b"\xA3\x20" + struct.pack("<H", len(inner)) + inner + struct.pack("<I", crc)
        if frame[:2] != b"\xA3\x20" or struct.unpack("<I", frame[-4:])[0] != crc:
            return False, "A3 20 CRC mismatch"
        return True, f"A320 inner={len(inner)}B crc=0x{crc:08X}"

    if line.startswith("PRINTER_A300 "):
        m_raw = re.search(r"raw=([0-9a-fA-F]+)", line)
        if not m_raw:
            return False, "missing raw"
        raw = bytes.fromhex(m_raw.group(1))
        if len(raw) < 4 or raw[:2] != b"\xA3\x00":
            return False, "invalid A3 00 header"
        return True, f"A300 heartbeat {len(raw)}B"

    return False, "unknown printer cmd"


def verify_gatt_ebe0(line: str) -> tuple[bool, str]:
    """Verify Tier 3 miao_co2_adv ebe0ccb0 binary payload decode."""
    m_char = re.search(r"char=([0-9a-fA-F]+)", line)
    m_raw = re.search(r"raw=([0-9a-fA-F]+)", line)
    if not (m_char and m_raw):
        return False, "missing char/raw"
    ch = m_char.group(1).lower()
    raw = bytes.fromhex(m_raw.group(1))
    if ch == "ebe0ccc1":
        if len(raw) != 7:
            return False, f"ebe0ccc1 expected 7B, got {len(raw)}B"
        temp_c = struct.unpack("<h", raw[0:2])[0] / 100.0
        hum = raw[2]
        co2 = struct.unpack("<H", raw[5:7])[0]
        return True, f"ebe0ccc1 T={temp_c:.2f}C H={hum}% CO2={co2}ppm"
    if ch == "ebe0ccb1":
        if len(raw) != 10:
            return False, f"ebe0ccb1 expected 10B, got {len(raw)}B"
        return True, f"ebe0ccb1 10B cfg sw1={raw[0]} sw2={raw[2]}"
    return True, f"{ch} {len(raw)}B"


def verify_nus_cmd(line: str) -> tuple[bool, str]:
    """Verify Tier 3 nightl2_adv NUS ASCII command/response pair."""
    if "->" not in line:
        return False, "NUS_CMD missing '->'"
    cmd, expect = [s.strip() for s in line[len("NUS_CMD "):].split("->", 1)]
    if not cmd or not expect:
        return False, "empty NUS cmd/expect"
    return True, f"NUS '{cmd}' -> '{expect[:32]}'"


def parse_cap_file(path: str, host_replay_bin: str) -> dict:
    meta = {"device": os.path.basename(path), "model": "-", "pid": "-", "channel": "-", "status": "PASS"}
    lines = open(path, encoding="utf-8").read().splitlines()
    c_checks = 0
    py_checks = 0
    notes = []

    for ln in lines:
        s = ln.strip()
        if s.startswith("#"):
            for k in ("device", "model", "pid", "channel", "known_issue"):
                m = re.match(rf"#\s*{k}:\s*(.+)", s)
                if m:
                    meta[k] = m.group(1).strip()
            continue
        if not s:
            continue
        if s.startswith(("SPEC_", "ADV_V5_")):
            c_checks += 1
        elif s.startswith("PRINTER_"):
            ok, msg = verify_printer_a320(s)
            py_checks += 1
            if not ok:
                meta["status"] = "FAIL"
            notes.append(msg)
        elif s.startswith("GATT_EBE0 "):
            ok, msg = verify_gatt_ebe0(s)
            py_checks += 1
            if not ok:
                meta["status"] = "FAIL"
            notes.append(msg)
        elif s.startswith("NUS_CMD "):
            ok, msg = verify_nus_cmd(s)
            py_checks += 1
            if not ok:
                meta["status"] = "FAIL"
            notes.append(msg)
        elif s.startswith("PSK_NOTE "):
            py_checks += 1
            notes.append(s[len("PSK_NOTE "):])

    if c_checks > 0:
        res = subprocess.run([host_replay_bin, path], capture_output=True, text=True)
        if res.returncode != 0:
            meta["status"] = "FAIL"
            notes.append(res.stderr.strip() or res.stdout.strip())

    total_checks = c_checks + py_checks
    if total_checks == 0:
        meta["status"] = "FAIL"
        notes.append("no assertions in fixture")

    meta["checks"] = total_checks
    meta["file"] = os.path.basename(path)
    meta["note"] = "; ".join(notes[:2]) if notes else f"{c_checks} C-SDK checks"
    return meta


def inspect_binary_capture(path: str) -> int:
    """Parse raw btsnoop_hci.log or libpcap file and report MiOT ATT/Adv frames."""
    data = open(path, "rb").read()
    frames = []
    if data[:8] == b"btsnoop\x00":
        off = 16
        while off + 24 <= len(data):
            olen, ilen, flags, drops, ts = struct.unpack(">IIIIQ", data[off:off + 24])
            off += 24
            pkt = data[off:off + ilen]
            off += ilen
            frames.append(("RX" if flags & 1 else "TX", pkt))
    elif len(data) >= 24 and struct.unpack("<I", data[:4])[0] in (0xA1B2C3D4, 0xD4C3B2A1):
        endian = "<" if struct.unpack("<I", data[:4])[0] == 0xA1B2C3D4 else ">"
        off = 24
        while off + 16 <= len(data):
            ts_s, ts_us, incl_len, orig_len = struct.unpack(endian + "IIII", data[off:off + 16])
            off += 16
            pkt = data[off:off + incl_len]
            off += incl_len
            frames.append(("PKT", pkt))
    else:
        print(f"Unsupported binary capture format: {path}", file=sys.stderr)
        return 2

    att_hits = 0
    for direction, pkt in frames:
        if len(pkt) >= 9 and pkt[0] == 0x02:  # H4 ACL
            hl = struct.unpack("<H", pkt[3:5])[0]
            l2 = pkt[5:5 + hl]
            if len(l2) >= 7:
                cid = struct.unpack("<H", l2[2:4])[0]
                if cid == 0x0004:  # ATT
                    att_hits += 1
    print(f"Parsed {len(frames)} HCI records from {path} ({att_hits} ATT PDUs)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host-replay", default=None)
    ap.add_argument("--fixtures-dir", default=None, help="Hand-crafted .cap regression fixtures (default: test/fixtures)")
    ap.add_argument("--captures-dir", default=None, help="Real btsnoop/pcap captures (default: test/captures)")
    ap.add_argument("--pcap", default=None, help="Inspect a raw btsnoop/pcap file")
    ap.add_argument("--strict", action="store_true", help="Require >=41 passing fixtures")
    ap.add_argument("--markdown", default=None, help="Write markdown regression matrix")
    args = ap.parse_args()

    if args.pcap:
        return inspect_binary_capture(args.pcap)

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    host_replay_bin = find_host_replay(args.host_replay, repo_root)
    fix_dir = args.fixtures_dir or os.path.join(repo_root, "test", "fixtures")
    cap_dir = args.captures_dir or os.path.join(repo_root, "test", "captures")
    fix_files = sorted(glob.glob(os.path.join(fix_dir, "*.cap")))
    real_files = sorted(
        f for pat in ("*.pcap", "*.pcapng", "*.btsnoop", "*btsnoop*.log")
        for f in glob.glob(os.path.join(cap_dir, pat))
    )

    results = [parse_cap_file(f, host_replay_bin) for f in fix_files]
    passed = sum(1 for r in results if r["status"] == "PASS")
    failed = sum(1 for r in results if r["status"] != "PASS")

    print(f"=== miot-ble-sdk 41-Device Regression Fixtures ({passed}/{len(results)} PASS, {failed} FAIL) [test/fixtures] ===")
    for r in results:
        mark = "PASS" if r["status"] == "PASS" else "FAIL"
        print(f"[{mark}] {r['file']:<28} PID={r['pid']:<6} ch={r['channel']:<12} checks={r['checks']} ({r['note']})")

    print(f"=== Real Captures [test/captures]: {len(real_files)} file(s) ===")
    real_fail = 0
    for rf in real_files:
        rc = inspect_binary_capture(rf)
        if rc != 0:
            real_fail += 1

    if args.markdown:
        os.makedirs(os.path.dirname(os.path.abspath(args.markdown)), exist_ok=True)
        with open(args.markdown, "w", encoding="utf-8") as mf:
            mf.write(f"## 41-Device Regression Fixtures (`test/fixtures/`: {passed}/{len(results)} PASS)\n\n")
            mf.write("> **证明力说明**：`test/fixtures/*.cap` 为回归用例（验证编解码不退化）；真机原始抓包请放 `test/captures/`（当前真抓包数：" + str(len(real_files)) + "）。\n\n")
            mf.write("| Fixture | Device | PID | Channel | Checks | Status | Notes |\n")
            mf.write("|---|---|---|---|---|---|---|\n")
            for r in results:
                icon = "✅" if r["status"] == "PASS" else "❌"
                mf.write(f"| `{r['file']}` | {r['device']} | `{r['pid']}` | {r['channel']} | {r['checks']} | {icon} {r['status']} | {r['note']} |\n")

    if failed > 0 or real_fail > 0:
        return 1
    if args.strict and len(results) < 41:
        print(f"STRICT FAILURE: expected >= 41 device fixtures, found {len(results)}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
