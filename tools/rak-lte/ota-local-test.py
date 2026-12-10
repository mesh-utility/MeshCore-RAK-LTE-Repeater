#!/usr/bin/env python3
"""Bench-upload firmware.bin to a RAK4631 repeater over USB CDC and optionally flash it.

No pyserial: termios + os only. Does not open the port until --port is given.
The USB CDC baud rate is irrelevant; 115200 is set anyway.

Flow:
  lte ufs rm ota.bin
  wait until `lte update status` is idle, done, or err
  lte ufs put ota.bin <size>
  on `ufs: CONNECT` send 1024-byte blocks and wait for each 'A'
  on `ufs: CONNECT noack` send 256-byte blocks with a short sleep
  check `ufs: done <size> <xor16hex>`
  unless --no-flash: `lte update local <sha256>` (retries `Err - lte busy`
  for up to 30 s) and follows status until the flasher resets the chip.
  After the port vanishes, any /dev/ttyACM* is polled for up to 10 min,
  `lte update status` is printed once, and the script stops.

Commands are sent with CR only. A stray `Unknown command` from an empty
line is printed and ignored. Every other received line is printed.
"""

import argparse
import glob
import hashlib
import os
import select
import sys
import termios
import time

# GUESS: Quectel +QFUPL checksum is the XOR of 16-bit big-endian words,
# with an odd trailing byte padded by a 0 in the low position. A mismatch
# is only a warning. The size field is the real check.


def quectel_xor16(data):
    x = 0
    i = 0
    n = len(data)
    while i + 1 < n:
        x ^= (data[i] << 8) | data[i + 1]
        i += 2
    if i < n:
        x ^= data[i] << 8
    return x & 0xFFFF


class PortGone(Exception):
    pass


class Port:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        self.attrs = termios.tcgetattr(self.fd)
        a = termios.tcgetattr(self.fd)
        a[0] = 0
        a[1] = 0
        a[2] |= termios.CLOCAL | termios.CREAD
        a[2] &= ~(termios.PARENB | termios.CSTOPB | termios.CSIZE)
        a[2] |= termios.CS8
        a[3] = 0
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        speed = termios.B115200
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        # cfset* needs the attribute list from tcgetattr after the raw setup.
        a = termios.tcgetattr(self.fd)
        a[4] = speed
        a[5] = speed
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.buf = b""

    def close(self):
        if self.fd is not None:
            termios.tcsetattr(self.fd, termios.TCSANOW, self.attrs)
            os.close(self.fd)
            self.fd = None

    def write(self, data):
        view = data if isinstance(data, (bytes, bytearray)) else data.encode("ascii")
        off = 0
        while off < len(view):
            try:
                n = os.write(self.fd, view[off:])
            except OSError as e:
                raise SystemExit("port write failed: %s" % e)
            if n <= 0:
                raise SystemExit("port write returned 0")
            off += n

    def read_some(self, timeout):
        try:
            r, _, _ = select.select([self.fd], [], [], timeout)
        except OSError as e:
            raise PortGone("port disappeared: %s" % e)
        if not r:
            return b""
        try:
            chunk = os.read(self.fd, 4096)
        except OSError as e:
            raise PortGone("port disappeared: %s" % e)
        if chunk == b"":
            raise PortGone("port closed")
        return chunk

    def lines(self, timeout):
        """Yield complete text lines available within timeout seconds total."""
        deadline = time.time() + timeout
        while True:
            remain = deadline - time.time()
            if remain <= 0 and not self.buf:
                return
            chunk = b""
            if remain > 0:
                chunk = self.read_some(min(0.2, remain))
            if chunk:
                self.buf += chunk
            while True:
                cut = None
                for i, b in enumerate(self.buf):
                    if b in (10, 13):
                        cut = i
                        break
                if cut is None:
                    break
                raw = self.buf[:cut]
                self.buf = self.buf[cut + 1 :]
                if self.buf.startswith(b"\n") or self.buf.startswith(b"\r"):
                    self.buf = self.buf[1:]
                if not raw:
                    continue
                try:
                    text = raw.decode("utf-8", "replace")
                except Exception:
                    text = repr(raw)
                print(text, flush=True)
                # A blank CR is an empty CLI line and comes back as this.
                if "Unknown command" in text:
                    continue
                yield text
            if time.time() >= deadline:
                return


def send_cmd(port, cmd):
    # CR only. LF would be a second, empty command ("Unknown command").
    print(">> " + cmd, flush=True)
    port.write(cmd.encode("ascii") + b"\r")


def wait_status(port, seconds):
    """Poll `lte update status` until the phase is idle, done, or err."""
    deadline = time.time() + seconds
    while time.time() < deadline:
        send_cmd(port, "lte update status")
        phase = None
        for line in port.lines(3):
            if "->" not in line:
                continue
            reply = line.split("->", 1)[1].strip()
            phase = reply.split("|", 1)[0].strip().split(" ", 1)[0]
        if phase in ("idle", "done", "err"):
            return phase
        time.sleep(0.4)
    raise SystemExit("timed out waiting for idle|done|err")


def wait_connect(port, seconds):
    deadline = time.time() + seconds
    while time.time() < deadline:
        for line in port.lines(0.5):
            if line.strip() == "ufs: CONNECT":
                return False
            if line.strip() == "ufs: CONNECT noack":
                return True
            if line.startswith("ufs: err"):
                raise SystemExit(line)
    raise SystemExit("no ufs: CONNECT")


def stream(port, blob, noack):
    n = len(blob)
    off = 0
    if noack:
        while off < n:
            chunk = blob[off : off + 256]
            port.write(chunk)
            off += len(chunk)
            time.sleep(0.02)
        return
    while off < n:
        chunk = blob[off : off + 1024]
        port.write(chunk)
        off += len(chunk)
        if len(chunk) < 1024:
            return
        # Full block: the modem acks with a single 'A', relayed raw.
        deadline = time.time() + 30
        while time.time() < deadline:
            got = port.read_some(0.2)
            if not got:
                continue
            # Show non-ack bytes as text; 'A' is the pacing token.
            shown = got.replace(b"A", b"")
            if shown.strip(b"\r\n"):
                sys.stdout.write(shown.decode("utf-8", "replace"))
                sys.stdout.flush()
            if b"A" in got:
                break
        else:
            raise SystemExit("no 'A' ack after %d bytes" % off)


def wait_done(port, size, xor_expect):
    deadline = time.time() + 60
    while time.time() < deadline:
        for line in port.lines(0.5):
            if line.startswith("ufs: err"):
                raise SystemExit(line)
            if not line.startswith("ufs: done "):
                continue
            parts = line.split()
            if len(parts) < 4:
                raise SystemExit("bad done line: " + line)
            try:
                got = int(parts[2])
                xorv = int(parts[3], 16)
            except ValueError:
                raise SystemExit("bad done line: " + line)
            if got != size:
                raise SystemExit("uploaded size %d != %d" % (got, size))
            if xorv != xor_expect:
                print(
                    "warning: xor16 mismatch modem=%04x local=%04x "
                    "(GUESS algorithm, size matched)" % (xorv, xor_expect),
                    flush=True,
                )
            return
    raise SystemExit("no ufs: done")


def reply_of(lines):
    last = None
    for line in lines:
        if "->" in line:
            last = line.split("->", 1)[1].strip()
    return last


def phase_of(reply):
    if not reply:
        return ""
    head = reply.split("|", 1)[0].strip()
    if not head:
        return ""
    return head.split(" ", 1)[0].lower()


def send_local(port, digest):
    """Retry while the modem hold or an AT session is still releasing."""
    deadline = time.time() + 30
    while True:
        send_cmd(port, "lte update local " + digest)
        last = reply_of(port.lines(4))
        if last and last.startswith("Err - lte busy"):
            if time.time() >= deadline:
                raise SystemExit("lte update local stayed busy")
            print("busy, retry in 2 s", flush=True)
            time.sleep(2)
            continue
        if not last:
            if time.time() >= deadline:
                raise SystemExit("no reply to lte update local")
            time.sleep(2)
            continue
        print("local reply: " + last, flush=True)
        if last.startswith("Err -"):
            raise SystemExit(last)
        return


def open_any_acm(old, seconds):
    deadline = time.time() + seconds
    while time.time() < deadline:
        found = sorted(glob.glob("/dev/ttyACM*"))
        order = [p for p in found if p != old] + [p for p in found if p == old]
        for path in order:
            try:
                return path, Port(path)
            except OSError:
                continue
        time.sleep(1)
    return None, None


def reconnect_status(old):
    print("port dropped; polling /dev/ttyACM* for up to 10 min", flush=True)
    path, port = open_any_acm(old, 600)
    if port is None:
        raise SystemExit("no /dev/ttyACM* within 10 min")
    try:
        final = None
        deadline = time.time() + 90
        while time.time() < deadline and not final:
            try:
                send_cmd(port, "lte update status")
                final = reply_of(port.lines(5))
            except PortGone:
                final = None
                break
            if not final:
                time.sleep(1)
        if not final:
            raise SystemExit("reconnected on %s but lte update status did not answer" % path)
        print(final, flush=True)
    finally:
        port.close()


def follow_status(port, path):
    """Poll until a terminal phase or the flasher drops the port, then stop."""
    deadline = time.time() + 30 * 60
    while time.time() < deadline:
        try:
            send_cmd(port, "lte update status")
            reply = reply_of(port.lines(3))
        except PortGone as e:
            print(str(e), flush=True)
            reconnect_status(path)
            return
        phase = phase_of(reply)
        if phase == "err" or (reply and "update: err" in reply):
            print(reply, flush=True)
            return
        if phase == "flashing" or (reply and "flashing" in reply):
            print("flasher entered; waiting for the port to drop", flush=True)
            drop_at = time.time() + 180
            while time.time() < drop_at:
                try:
                    for _line in port.lines(1):
                        pass
                except PortGone as e:
                    print(str(e), flush=True)
                    reconnect_status(path)
                    return
            continue
        if phase == "done":
            print(reply, flush=True)
            return
        time.sleep(1)
    print("still up after 30 min. re-open the port and run: lte update status", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", required=True, help="USB CDC, e.g. /dev/ttyACM0")
    p.add_argument("--bin", required=True, dest="bin_path")
    p.add_argument("--no-flash", action="store_true", help="upload only, do not lte update local")
    args = p.parse_args()

    with open(args.bin_path, "rb") as f:
        blob = f.read()
    if not blob:
        raise SystemExit("empty bin")
    digest = hashlib.sha256(blob).hexdigest()
    xor_expect = quectel_xor16(blob)
    print("bin %d bytes sha256 %s xor16 %04x" % (len(blob), digest, xor_expect), flush=True)

    port = Port(args.port)
    try:
        send_cmd(port, "lte ufs rm ota.bin")
        # The reply is immediate; the delete finishes in the background.
        for _line in port.lines(2):
            pass
        phase = wait_status(port, 90)
        print("rm phase: " + phase, flush=True)

        send_cmd(port, "lte ufs put ota.bin %d" % len(blob))
        noack = wait_connect(port, 60)
        stream(port, blob, noack)
        wait_done(port, len(blob), xor_expect)

        if args.no_flash:
            print("upload ok (--no-flash). sha256 %s" % digest, flush=True)
            return

        send_local(port, digest)
        follow_status(port, args.port)
    except PortGone as e:
        raise SystemExit(str(e))
    finally:
        port.close()


if __name__ == "__main__":
    main()
