#!/usr/bin/env python3
"""Interactive serial monitor for BK7258."""

import argparse
import datetime
import sys
import time

import serial
from serial.tools import list_ports, miniterm

BK_REBOOT_PKT = b"\x01\xe0\xfc\x05\xfe\x95\x27\x95\x27"


class MonitorTransform(miniterm.Transform):
    """Handle direct Ctrl+R/Ctrl+T shortcuts and optional RX line timestamps."""

    def __init__(self, monitor: "BKMonitor") -> None:
        self.monitor = monitor
        self.at_line_start = True

    def tx(self, text: str) -> str:
        if text == "\x12":  # Ctrl+R
            self.monitor.reset_target()
            return ""
        if text == "\x14":  # Ctrl+T
            self.monitor.toggle_timestamps()
            return ""
        return text

    def rx(self, text: str) -> str:
        out = []
        for ch in text:
            if self.at_line_start and ch not in ("\r", "\n"):
                if self.monitor.timestamps:
                    out.append(datetime.datetime.now().strftime("[%H:%M:%S.%f")[:-3] + "] ")
                self.at_line_start = False
            elif ch == "\n":
                self.at_line_start = True
            out.append(ch)
        return "".join(out)


class BKMonitor(miniterm.Miniterm):
    """Miniterm without menu, with direct reset and timestamp shortcuts."""

    def __init__(self, *args, timestamps: bool = False, **kwargs) -> None:
        self.timestamps = timestamps
        super().__init__(*args, **kwargs)

    def reset_target(self) -> None:
        try:
            self.serial.dtr = False
            self.serial.rts = True
            time.sleep(0.1)
            self.serial.rts = False
        except (OSError, serial.SerialException):
            pass
        self.serial.write(BK_REBOOT_PKT + b"\rreboot\r")
        self.serial.flush()
        sys.stderr.write("\n--- Resetting target (RTS + cmd) ---\n")

    def toggle_timestamps(self) -> None:
        self.timestamps = not self.timestamps
        sys.stderr.write(f"\n--- Timestamps {'ON' if self.timestamps else 'OFF'} ---\n")

    def update_transformations(self) -> None:
        super().update_transformations()
        tr = MonitorTransform(self)
        self.tx_transformations.append(tr)
        self.rx_transformations.insert(0, tr)


def resolve_port(port_arg: str | None) -> str:
    if port_arg:
        return port_arg
    all_ports = sorted(list_ports.comports(), key=lambda x: x.device)
    ports = [p.device for p in all_ports if p.hwid and p.hwid != "n/a"] or [p.device for p in all_ports]
    if len(ports) == 1:
        return ports[0]
    if len(ports) > 1:
        raise SystemExit(f"Multiple serial ports: {', '.join(ports)}. Specify PORT=/dev/ttyxx.")
    raise SystemExit("No serial port found. Specify PORT=/dev/ttyxx.")


def main() -> int:
    parser = argparse.ArgumentParser(prog="bk_monitor", description="Interactive serial monitor for BK7258.")
    parser.add_argument("-p", "--port", help="Serial port (auto-detect if omitted)")
    parser.add_argument("-b", "--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--eol", choices=["CR", "LF", "CRLF"], default="CRLF", help="Enter EOL (default: CRLF)")
    parser.add_argument("--reset", action="store_true", help="Reset target on connect")
    parser.add_argument("-t", "--timestamps", action="store_true", help="Prefix lines with timestamps")
    parser.add_argument("-e", "--echo", action="store_true", help="Enable local echo")
    args = parser.parse_args()

    ser = serial.Serial()
    ser.port = resolve_port(args.port)
    ser.baudrate = args.baud
    ser.rts = False
    ser.dtr = False
    ser.open()

    term = BKMonitor(ser, echo=args.echo, eol=args.eol.lower(), filters=("default",), timestamps=args.timestamps)
    term.menu_character = ""
    term.set_rx_encoding("UTF-8")
    term.set_tx_encoding("UTF-8")
    if args.reset:
        term.reset_target()

    sys.stderr.write(f"--- bk_monitor on {ser.port} {args.baud} (EOL={args.eol}) ---\n")
    sys.stderr.write("--- Quit: Ctrl+] | Reset: Ctrl+R | Timestamp: Ctrl+T ---\n")
    term.start()
    try:
        term.join(True)
    except KeyboardInterrupt:
        pass
    finally:
        term.stop()
        term.console.cleanup()
        sys.stderr.write("\n--- exit ---\n")
        term.join()
        term.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
