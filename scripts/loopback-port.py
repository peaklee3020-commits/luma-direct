"""Select a disposable loopback port pair for a host and a punching viewer."""
import contextlib
import secrets
import socket


for _ in range(100):
    host = 50000 + secrets.randbelow(9000)
    try:
        with contextlib.ExitStack() as stack:
            for port in (host, host + 1):
                for kind in (socket.SOCK_STREAM, socket.SOCK_DGRAM):
                    sock = stack.enter_context(socket.socket(socket.AF_INET, kind))
                    sock.bind(("127.0.0.1", port))
            print(host)
            break
    except OSError:
        continue
else:
    raise SystemExit("No available loopback port pair for this test")
