import sys, time, struct, serial, serial.tools.list_ports

APP_BASE = 0x08004000

def find_port():
    for _ in range(100):
        ports = [p.device for p in serial.tools.list_ports.comports() if '2E3C' in (p.hwid or '').upper()]
        if ports:
            return ports[0]
        time.sleep(0.25)
    raise RuntimeError("OpenND1 USB device (VID 2E3C) not found!")

def main():
    if len(sys.argv) < 2:
        print("Usage: python flash_usb.py <app.bin>")
        sys.exit(1)
    bin_path = sys.argv[1]
    data = open(bin_path, "rb").read()
    # Pad to even length
    if len(data) & 1:
        data += b"\xFF"
    pages = (len(data) + 2047) // 2048
    print(f"[OpenND1 USB Flasher] File: {bin_path} ({len(data)} bytes, {pages} pages)")

    port = find_port()
    print(f"[1/4] Connected to {port}")
    s = serial.Serial(port, 115200, timeout=1.5)
    time.sleep(0.1)
    s.reset_input_buffer()

    # Probe bootloader; if running App, send 'U' to reboot into Bootloader automatically!
    s.write(b"I")
    resp = s.readline().decode("ascii", "ignore").strip()
    if "OPENND1_BL_V1" not in resp:
        print("[*] Device is running App, sending 'U' to enter USB Bootloader...")
        s.write(b"\r\nU\r\n")
        time.sleep(0.2)
        s.close()
        time.sleep(2.0)
        port = find_port()
        s = serial.Serial(port, 115200, timeout=2.0)
        time.sleep(0.2)
        s.reset_input_buffer()
        s.write(b"I")
        resp = s.readline().decode("ascii", "ignore").strip()
        if "OPENND1_BL_V1" not in resp:
            raise RuntimeError(f"Expected OPENND1_BL_V1, got: {resp!r}")

    print(f"[2/4] Bootloader ready: {resp}")

    # Erase pages
    print(f"[3/4] Erasing {pages} pages @ 0x{APP_BASE:08X}...")
    s.write(b"E" + struct.pack("<I", pages))
    ack = s.read(1)
    if ack != b"K":
        raise RuntimeError(f"Erase failed, ack={ack!r}")

    # Write 256-byte chunks with sum32 verification
    t0 = time.time()
    chunk_sz = 256
    for off in range(0, len(data), chunk_sz):
        chunk = data[off:off+chunk_sz]
        addr = APP_BASE + off
        csum = sum(chunk) & 0xFFFFFFFF
        pkt = b"W" + struct.pack("<IH", addr, len(chunk)) + chunk + struct.pack("<I", csum)
        s.write(pkt)
        ack = s.read(1)
        if ack != b"K":
            raise RuntimeError(f"Write failed at 0x{addr:08X}, ack={ack!r}")
    dt = time.time() - t0
    print(f"[4/4] Flashed {len(data)} bytes in {dt:.2f}s ({len(data)/1024/max(dt,0.01):.1f} KB/s)! Rebooting into App...")
    s.write(b"G")
    s.read(1)
    s.close()
    print("[OK] Pure Type-C USB upgrade complete!")

if __name__ == "__main__":
    main()
