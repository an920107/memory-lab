#!/usr/bin/env python3
"""
Auto-reconnecting serial monitor for MSP-EXP430FR4133 backchannel UART (9600 8N1).
Uses only Python standard library (termios/select) so no external packages are needed.
Supports Linux (/dev/ttyACM* matched via sysfs "MSP Application UART") and macOS
(/dev/cu.usbmodem*). Automatically reconnects when the LaunchPad USB cable is
unplugged and plugged back in, making power-loss & FRAM recovery verification seamless.
"""

import glob
import os
import select
import sys
import termios
import time


def find_uart_port(explicit_port=None):
    if explicit_port:
        return explicit_port if os.path.exists(explicit_port) else None

    # Linux: match the eZ-FET backchannel UART interface via sysfs descriptor.
    for entry in sorted(glob.glob("/sys/class/tty/ttyACM*")):
        iface_path = os.path.join(entry, "device", "interface")
        try:
            with open(iface_path, "r", encoding="utf-8", errors="ignore") as f:
                if "MSP Application UART" in f.read():
                    return f"/dev/{os.path.basename(entry)}"
        except OSError:
            continue

    # Linux fallback: TI eZ-FET persistent symlink (if02 is typically Application UART).
    by_id_ports = sorted(glob.glob("/dev/serial/by-id/*Texas_Instruments*MSP*if02"))
    if by_id_ports:
        return by_id_ports[0]

    # macOS fallback: higher-numbered cu.usbmodem* is typically Application UART1.
    mac_ports = sorted(glob.glob("/dev/cu.usbmodem*"))
    if mac_ports:
        return mac_ports[-1]

    return None


def configure_serial(fd, baud=termios.B9600):
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0                                         # iflag: raw
    attrs[1] = 0                                         # oflag: raw
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0                                         # lflag: non-canonical, no echo
    attrs[4] = baud                                      # ispeed
    attrs[5] = baud                                      # ospeed
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 1
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


def main():
    explicit_port = sys.argv[1] if len(sys.argv) > 1 else None
    duration = float(sys.argv[2]) if len(sys.argv) > 2 else 0.0
    send_cmd = sys.argv[3] if len(sys.argv) > 3 else None
    start_time = time.time()
    cmd_sent = False

    print("[HOST] MSP430FR4133 FRAM Monitor started (Ctrl+C to quit)", flush=True)
    while True:
        if duration > 0 and (time.time() - start_time) >= duration:
            break

        port = find_uart_port(explicit_port)
        if not port:
            time.sleep(0.25)
            continue

        try:
            fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            configure_serial(fd)
            print(f"[HOST] Connected to {port} @ 9600 8N1", flush=True)
        except OSError:
            time.sleep(0.3)
            continue

        try:
            connect_time = time.time()
            while True:
                if duration > 0 and (time.time() - start_time) >= duration:
                    return
                if send_cmd and not cmd_sent and (time.time() - connect_time) >= 1.5:
                    os.write(fd, send_cmd.encode("ascii"))
                    cmd_sent = True

                rlist = [fd]
                if sys.stdin.isatty():
                    rlist.append(sys.stdin)

                ready, _, _ = select.select(rlist, [], [], 0.2)
                if fd in ready:
                    data = os.read(fd, 512)
                    if not data:
                        raise OSError("EOF / disconnected")
                    sys.stdout.write(data.decode("utf-8", errors="replace"))
                    sys.stdout.flush()
                if sys.stdin in ready:
                    line = sys.stdin.readline()
                    if line:
                        os.write(fd, line.strip().encode("ascii"))
        except OSError:
            print("\n[HOST] Disconnected (power lost / USB unplugged). Waiting for reconnect...", flush=True)
        finally:
            try:
                os.close(fd)
            except OSError:
                pass
        time.sleep(0.3)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n[HOST] Monitor stopped.")
