"""Exercise legacy/strict reconnects or in-session UDP -> TCP -> UDP routing."""
import contextlib
import os
import random
import select
import socket
import socketserver
import subprocess
import sys
import threading
import time


class Trace:
    """One monotonic gateway clock for UDP drops, stream traffic and route events."""

    def __init__(self, outages):
        self.outages = outages
        self.start = None
        self.connections = 0
        self.bytes = [[0, 0] for _ in outages]
        self.probes = [[[], []] for _ in outages]
        self.changes = {"host": [], "viewer": []}
        self.readers = []

    def observe(self, name, pipe):
        def read():
            with pipe:
                for line in pipe:
                    now = time.monotonic()
                    if line.startswith(b"route-change "):
                        fields = line.split()
                        self.changes[name].append((now, int(fields[1]), int(fields[2])))
                    print(name, line.decode(errors="replace").rstrip(), flush=True)

        thread = threading.Thread(target=read, daemon=True)
        thread.start()
        self.readers.append(thread)

    def traffic(self, direction, size=0):
        if self.start is None:
            return
        elapsed = time.monotonic() - self.start
        for index, (lo, hi) in enumerate(self.outages):
            if lo <= elapsed < hi:
                if size:
                    self.bytes[index][direction] += size
                else:
                    self.probes[index][direction].append(elapsed)

    def verify(self):
        for thread in self.readers:
            thread.join(timeout=3)
            assert not thread.is_alive()
        print("Standby TCP connections", self.connections, flush=True)
        assert self.start is not None and self.connections
        for name, changes in self.changes.items():
            assert len(changes) == len(self.outages) * 2, (name, changes)
        for index, (lo, hi) in enumerate(self.outages):
            print(f"outage {index + 1}: TCP bytes host/viewer {self.bytes[index]}", flush=True)
            # Standby keepalives alone are not a media stream.
            assert self.bytes[index][0] > 65536 and self.bytes[index][1] > 0
            for direction, name in enumerate(("host", "viewer")):
                times = self.probes[index][direction]
                gaps = [b - a for a, b in zip([lo] + times, times + [hi])]
                entered, back = self.changes[name][index * 2:index * 2 + 2]
                switch = entered[0] - self.start - lo
                restore = back[0] - self.start - hi
                print(f"{name} TCP after {switch * 1000:.0f} ms, UDP after {restore * 1000:.0f} ms, "
                      f"UDP probes {len(times)}, peak interval {max(gaps) * 1000:.0f} ms", flush=True)
                assert entered[1:] == (index * 2 + 1, 4) and back[1:] == (index * 2 + 2, 0)
                assert 0 <= switch < hi - lo and 0 <= restore < 3
                assert len(times) >= 10 and max(gaps) < 1


@contextlib.contextmanager
def tcp_gateway(address, target, trace, strict):
    """Bridge opaque loopback traffic, or catch accidental TCP attempts in strict mode."""
    if trace is None and not strict:
        yield
        return

    attempted = threading.Event()

    class Relay(socketserver.BaseRequestHandler):
        def handle(self):
            if strict:
                attempted.set()
                return
            client = self.request
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as host:
                for stream in (host, client):
                    stream.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    stream.settimeout(3)
                host.connect(target)
                trace.connections += 1
                while not stop.is_set():
                    ready, _, _ = select.select([host, client], [], [], .2)
                    for source in ready:
                        try:
                            data = source.recv(65536)
                            if not data:
                                return
                            (client if source is host else host).sendall(data)
                            trace.traffic(0 if source is host else 1, len(data))
                        except ConnectionError:
                            return

    stop = threading.Event()
    with socketserver.ThreadingTCPServer(address, Relay) as server:
        thread = threading.Thread(target=server.serve_forever, args=(.1,))
        thread.start()
        try:
            yield
        finally:
            stop.set()
            server.shutdown()
            thread.join()
    assert not attempted.is_set(), "UDP-only viewer attempted a TCP connection"


def main():
    duration = int(sys.argv[1]) if len(sys.argv) > 1 else 35
    assert 28 <= duration <= 3600
    routed = os.getenv("LUMA_SUSTAIN_ROUTED") == "1"
    strict = os.getenv("LUMA_SUSTAIN_STRICT") == "1"
    expire = "LUMA_SUSTAIN_EXPIRE" in os.environ
    if routed and (strict or expire):
        sys.exit("ROUTED cannot be combined with STRICT or EXPIRE")
    edge = int(os.getenv("LUMA_SUSTAIN_EDGE", "3840" if routed else "1920"))
    assert edge in (1920, 2560, 3840)
    suffix = "" if edge == 1920 else f"-{edge}"
    port = random.randrange(51000, 57000)
    a, b = ("127.0.0.1", port), ("127.0.0.1", port + 1)
    address = ("127.0.0.1", port + 2)
    args = [str(port), str(random.randrange(10000000, 99999999)), str(duration), "2"]
    if routed or strict:
        args.append("routed" if routed else "strict")
    later = 310 if duration >= 330 else duration - 12
    outage = 6.0 if expire else 4.32
    windows = [(3.2, 3.255), (6., 6. + outage), (later - .92, later - .85), (later, later + outage)]
    trace = Trace(windows[1::2]) if routed else None

    def launch(name, command):
        process = subprocess.Popen(command + args, stdout=subprocess.PIPE if trace else None)
        if trace:
            trace.observe(name, process.stdout)
        return process

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as gateway, tcp_gateway(address, a, trace, strict):
        gateway.bind(address)
        gateway.settimeout(.05)
        host = launch("host", [f"target/sustain-host{suffix}"])
        view = None
        try:
            time.sleep(.3)
            view = launch("viewer", [os.environ["WINE"], f"target/sustain-win{suffix}.exe"])
            start = time.monotonic()
            first = None
            total = blocked = 0
            while time.monotonic() < start + duration + 25:
                if host.poll() is not None and view.poll() is not None:
                    break
                if host.poll() or view.poll():
                    break
                try:
                    payload, peer = gateway.recvfrom(65536)
                except socket.timeout:
                    continue
                if peer not in (a, b):
                    continue
                now = time.monotonic()
                if first is None and peer == b:
                    first = now
                    if trace:
                        trace.start = now
                elapsed = 0 if first is None else now - first
                total += 1
                if any(lo <= elapsed < hi for lo, hi in windows):
                    blocked += 1
                    if trace and payload.startswith(b"\x00LDpath8"):
                        trace.traffic(0 if peer == a else 1)
                    continue
                gateway.sendto(payload, b if peer == a else a)
            print("Loopback datagrams", total, "intentionally dropped", blocked, flush=True)
            assert host.wait(timeout=5) == 0
            assert view.wait(timeout=5) == 0
            if trace:
                trace.verify()
        finally:
            for process in (host, view):
                if process and process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()


if __name__ == "__main__":
    main()
