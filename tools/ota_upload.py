#!/usr/bin/env python3
"""
LIT-5V Over-The-Air (OTA) Firmware Uploader for Raspberry Pi Pico 2 W (RP2350)

Streams a compiled .uf2 firmware image over TCP (port 4242) to the turntable's
on-demand OTA server, writing to the inactive RP2350 A/B partition and rebooting
into the new image upon completion.

Usage:
    python3 tools/ota_upload.py <pico_ip> [path/to/lit5v.uf2] [--port 4242]
"""

import argparse
import os
import socket
import struct
import sys
import time

UF2_BLOCK_SIZE = 512
UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END = 0x0AB16F30


RP2350_ARM_S_FAMILY_ID = 0xE48BFF59
UF2_FLAG_FAMILY_ID_PRESENT = 0x00002000


def read_line(sock: socket.socket) -> str:
    buf = bytearray()
    while True:
        chunk = sock.recv(1)
        if not chunk:
            raise ConnectionError("Connection closed unexpectedly by device")
        if chunk == b"\n":
            return buf.decode("ascii", errors="replace").strip()
        buf.extend(chunk)


def upload_uf2(host: str, port: int, uf2_path: str) -> int:
    if not os.path.isfile(uf2_path):
        print(f"[ERROR] File not found: {uf2_path}", file=sys.stderr)
        return 1

    file_size = os.path.getsize(uf2_path)
    if file_size == 0 or (file_size % UF2_BLOCK_SIZE) != 0:
        print(
            f"[ERROR] Invalid UF2 file size ({file_size} bytes); must be a multiple of 512.",
            file=sys.stderr,
        )
        return 1

    num_blocks = file_size // UF2_BLOCK_SIZE
    with open(uf2_path, "rb") as f:
        data = f.read()

    # Filter for valid RP2350 partition payload blocks
    blocks = []
    for i in range(num_blocks):
        offset = i * UF2_BLOCK_SIZE
        blk = data[offset : offset + UF2_BLOCK_SIZE]
        magic0, magic1, flags, target_addr, payload_size, block_no, total_blks, family_id = struct.unpack_from("<IIIIIIII", blk, 0)
        (magic_end,) = struct.unpack_from("<I", blk, UF2_BLOCK_SIZE - 4)
        if magic0 != UF2_MAGIC_START0 or magic1 != UF2_MAGIC_START1 or magic_end != UF2_MAGIC_END:
            print(f"[ERROR] Invalid UF2 block magic at block {i}", file=sys.stderr)
            return 1
        if (flags & UF2_FLAG_FAMILY_ID_PRESENT) and family_id != RP2350_ARM_S_FAMILY_ID:
            # Skip non-partition blocks (such as absolute metadata tags)
            continue
        blocks.append(blk)

    if not blocks:
        print(f"[ERROR] No valid RP2350 ARM-S firmware blocks found in '{uf2_path}'.", file=sys.stderr)
        return 1

    # Check if Wireless CLI (port 4243) is active; if so, trigger OTA mode automatically
    try:
        with socket.create_connection((host, 4243), timeout=2.0) as cli_sock:
            print(f"Detected live Wireless CLI on {host}:4243. Requesting OTA mode...")
            cli_sock.recv(256)
            cli_sock.sendall(b"\nota\n")
            time.sleep(0.5)
            resp = cli_sock.recv(256)
            print(f"CLI Response: {resp.decode('ascii', errors='replace').strip()}")
            time.sleep(1.5)
    except Exception as e:
        print(f"CLI trigger notice: {e}")

    print(f"Connecting to LIT-5V OTA server at {host}:{port}...")
    sock = None
    start_conn = time.monotonic()
    while time.monotonic() - start_conn < 20.0:
        try:
            sock = socket.create_connection((host, port), timeout=5.0)
            break
        except (ConnectionRefusedError, socket.timeout, OSError):
            time.sleep(0.5)

    if not sock:
        print(f"\n[ERROR] Could not connect to OTA server at {host}:{port} within 20s.", file=sys.stderr)
        return 1

    try:
        with sock:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            print(f"Connected! Uploading '{uf2_path}' ({len(blocks)} blocks, {len(blocks) * UF2_BLOCK_SIZE / 1024:.1f} KB)...")

            start_time = time.monotonic()
            for i, block in enumerate(blocks):
                sock.sendall(block)

                resp = read_line(sock)
                if resp != "OK":
                    print(f"\n[ERROR] Device rejected block {i + 1}/{len(blocks)}: '{resp}'", file=sys.stderr)
                    return 1

                pct = ((i + 1) * 100.0) / len(blocks)
                bar_len = 30
                filled = int(bar_len * (i + 1) // len(blocks))
                bar = "=" * filled + "-" * (bar_len - filled)
                sys.stdout.write(f"\r  [{bar}] {pct:5.1f}% ({i + 1}/{len(blocks)} blocks)")
                sys.stdout.flush()

            print("\nFinalizing update and requesting reboot...")
            sock.sendall(b"DONE")
            resp = read_line(sock)
            elapsed = time.monotonic() - start_time
            if resp == "BOOT":
                print(f"Success! Uploaded {len(blocks)} blocks in {elapsed:.1f}s. Device is rebooting into new firmware.")
                return 0
            else:
                print(f"[WARNING] Unexpected final response: '{resp}'", file=sys.stderr)
                return 1

    except Exception as exc:
        print(f"\n[ERROR] OTA upload failed: {exc}", file=sys.stderr)
        return 1


def main() -> int:
    parser = argparse.ArgumentParser(description="Upload UF2 firmware over Wi-Fi to LIT-5V (Pico 2 W).")
    parser.add_argument("host", help="IP address or hostname of the Pico 2 W")
    parser.add_argument(
        "uf2_file",
        nargs="?",
        default="build_pico2_w/src/lit5v.uf2",
        help="Path to .uf2 firmware image (default: build_pico2_w/src/lit5v.uf2)",
    )
    parser.add_argument("--port", type=int, default=4242, help="OTA TCP port (default: 4242)")
    args = parser.parse_args()
    return upload_uf2(args.host, args.port, args.uf2_file)


if __name__ == "__main__":
    sys.exit(main())
