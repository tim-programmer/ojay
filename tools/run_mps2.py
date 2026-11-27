#!/usr/bin/env python3
"""Run an ojay-arm32 image linked with runtime/boards/mps2-an505-uart.ld under
`qemu-system-arm -M mps2-an505`, as it runs on the board without a debugger:
its console is UART0, and its exit status is what the runtime leaves in r1
(r0 = the "exited" value) when it ends in its final wfi loop, at the global
label __ojay_exited.

QEMU's UART0 is connected to the runner's pipes: what the program prints goes
to stdout, except stderr, which the runtime marks on the UART with the escapes
ESC[31m ... ESC[39m and the runner writes to its own stderr. The runner's
standard input is sent to the UART, followed by Ctrl-D (the end of the input).
The exit status is read through QEMU's gdbstub: a breakpoint at __ojay_exited.

(Images linked with mps2-an505.ld use semihosting instead; run those with
`qemu-system-arm -M mps2-an505 -semihosting-config enable=on,target=native
-kernel image.elf` directly.)

QEMU is `qemu-system-arm` on PATH, in ~/.local/xpack/*/bin, or $OJAY_QEMU_ARM.

Exit status: the program's exit status, or
  124  the program did not finish within --timeout seconds
  125  could not run QEMU or talk to its gdbstub
  126  the core stopped without the program exiting
"""
import argparse
import glob
import os
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from run_mcxn947 import split_streams, EXITED_MAGIC  # noqa: E402


def find_qemu():
    cands = [os.environ.get("OJAY_QEMU_ARM"), shutil.which("qemu-system-arm")]
    cands += sorted(glob.glob(os.path.expanduser("~/.local/xpack/*/bin/qemu-system-arm")), reverse=True)
    for c in cands:
        if c and os.access(c, os.X_OK):
            return c
    return None


def elf_symbol(path, name):
    """The value of symbol `name` in 32-bit little-endian ELF file `path`."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF" or data[4] != 1:
        raise ValueError("not a 32-bit ELF file")
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    sections = [struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    for sh in sections:
        if sh[1] != 2:  # SHT_SYMTAB
            continue
        strtab = sections[sh[6]]
        for off in range(sh[4], sh[4] + sh[5], 16):
            st_name, st_value = struct.unpack_from("<II", data, off)
            end = data.index(b"\0", strtab[4] + st_name)
            if data[strtab[4] + st_name:end] == name.encode():
                return st_value
    return None


class Gdb:
    """A minimal GDB remote protocol client."""

    def __init__(self, port, deadline):
        while True:
            try:
                self.sock = socket.create_connection(("127.0.0.1", port), timeout=1)
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.05)
        self.buf = b""

    def send(self, payload):
        data = payload.encode()
        self.sock.sendall(b"$" + data + b"#" + b"%02x" % (sum(data) & 0xFF))

    def receive(self, timeout):
        self.sock.settimeout(timeout)
        while True:
            start = self.buf.find(b"$")
            if start >= 0:
                end = self.buf.find(b"#", start)
                if end >= 0 and len(self.buf) >= end + 3:
                    packet = self.buf[start + 1:end].decode(errors="replace")
                    self.buf = self.buf[end + 3:]
                    self.sock.sendall(b"+")
                    return packet
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("gdbstub closed the connection")
            self.buf += chunk

    def command(self, payload, timeout=5):
        self.send(payload)
        return self.receive(timeout)

    def register(self, n):
        return struct.unpack("<I", bytes.fromhex(self.command(f"p{n:x}")[:8]))[0]


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("--timeout", type=float, default=30)
    args = ap.parse_args()

    qemu = find_qemu()
    if not qemu:
        print("run_mps2: qemu-system-arm not found (PATH, ~/.local/xpack, $OJAY_QEMU_ARM)", file=sys.stderr)
        return 125
    exited = elf_symbol(args.image, "__ojay_exited")
    if exited is None:
        print("run_mps2: the image has no __ojay_exited (not linked with the ojay runtime?)", file=sys.stderr)
        return 125
    stdin = b"" if sys.stdin.isatty() else sys.stdin.buffer.read()

    port = free_port()
    proc = subprocess.Popen([qemu, "-M", "mps2-an505", "-display", "none", "-monitor", "none",
                             "-serial", "stdio", "-S", "-gdb", f"tcp:127.0.0.1:{port}", "-kernel", args.image],
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    output = bytearray()

    def read_output():
        for chunk in iter(lambda: proc.stdout.read1(4096), b""):
            output.extend(chunk)

    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    deadline = time.monotonic() + args.timeout
    status = 126
    try:
        gdb = Gdb(port, time.monotonic() + 5)
        gdb.command("?")
        if gdb.command(f"Z0,{exited & ~1:x},2") != "OK":
            print("run_mps2: could not set a breakpoint at __ojay_exited", file=sys.stderr)
            return 125
        gdb.send("c")
        # The input (QEMU passes it on once the program enables the receiver).
        proc.stdin.write(stdin + b"\x04")
        proc.stdin.flush()
        try:
            stop = gdb.receive(max(0.1, deadline - time.monotonic()))
        except socket.timeout:
            print(f"run_mps2: timed out after {args.timeout} s", file=sys.stderr)
            status = 124
        else:
            if stop.startswith(("T", "S")) and gdb.register(15) & ~1 == exited & ~1:
                r0, r1 = gdb.register(0), gdb.register(1)
                if r0 == EXITED_MAGIC:
                    status = r1 & 0xFF
            else:
                print(f"run_mps2: the core stopped without the program exiting ({stop})", file=sys.stderr)
        try:
            gdb.send("k")
        except OSError:
            pass
    except (OSError, ConnectionError) as e:
        print(f"run_mps2: gdbstub: {e}", file=sys.stderr)
        status = 125
    finally:
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        reader.join(timeout=2)
    out, err = split_streams(bytes(output).replace(b"\r\n", b"\n"))
    sys.stdout.buffer.write(out)
    sys.stdout.flush()
    sys.stderr.buffer.write(err)
    q_err = proc.stderr.read()
    if q_err and status >= 124:
        sys.stderr.buffer.write(q_err)
    sys.stderr.flush()
    return status


if __name__ == "__main__":
    sys.exit(main())
