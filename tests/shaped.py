"""Loopback-only timing fixture. Both directions forward opaque TLS bytes."""
import asyncio
import math
import socket
import sys
import time

LOCAL = "127.0.0.1"


def reserve():
    sock = socket.socket()
    sock.bind((LOCAL, 0))
    return sock


async def relay(reader, writer, start):
    frames = asyncio.Queue(maxsize=256)

    async def produce():
        while True:
            chunk = await reader.read(65536)
            now = time.monotonic()
            t = now - start
            delay = .004 if t < 1.4 else .021 + .004 * math.sin(10 * t) + .002 * math.cos(16 * t)
            if t > 2 and t % 2.1 < .055:
                delay += .027
            await frames.put((now + delay, chunk))
            if not chunk:
                break

    task = asyncio.create_task(produce())
    try:
        while True:
            due, chunk = await frames.get()
            if not chunk:
                break
            if due > time.monotonic():
                await asyncio.sleep(due - time.monotonic())
            writer.write(chunk)
            await writer.drain()
    except ConnectionError:
        pass
    finally:
        task.cancel()
        writer.close()


async def main():
    held = [reserve() for _ in range(3)]
    host, reserved, viewer = [s.getsockname()[1] for s in held]

    async def connection(reader, writer):
        incoming, to_host = await asyncio.open_connection(LOCAL, host)
        start = time.monotonic()
        await asyncio.gather(relay(reader, to_host, start), relay(incoming, writer, start))

    async with await asyncio.start_server(connection, LOCAL, 0) as server:
        proxy = server.sockets[0].getsockname()[1]
        held[0].close()
        held[2].close()
        child = await asyncio.create_subprocess_exec(
            "target/shaped", str(host), str(reserved), str(proxy), str(viewer), *sys.argv[1:]
        )
        try:
            result = await asyncio.wait_for(child.wait(), timeout=int(sys.argv[1]) + 35)
        except asyncio.TimeoutError:
            child.kill()
            await child.wait()
            raise
    held[1].close()
    return result


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
