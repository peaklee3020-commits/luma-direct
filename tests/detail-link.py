"""Finite loopback QUIC/TCP queues. No system networking or display changes."""
import argparse
import asyncio
from collections import deque
from contextlib import ExitStack
import os
import random
import select
import socket
import subprocess
import time


def loopback_ports():
    # All three roles use fixed endpoints. A busy viewer port can otherwise
    # make QUIC fall back to a port the simulated route does not recognise.
    for _ in range(100):
        port = random.randrange(51000, 57000)
        try:
            with ExitStack() as sockets:
                for offset in range(3):
                    for kind in (socket.SOCK_STREAM, socket.SOCK_DGRAM):
                        probe = sockets.enter_context(socket.socket(socket.AF_INET, kind))
                        probe.bind(('127.0.0.1', port + offset))
            return port
        except OSError:
            continue
    raise OSError('No available loopback ports for the host, viewer and test route')


async def tcp_path(args, port, cmd):
    async def transfer(reader, writer, rate):
        # Preserve byte order, delays and backpressure on this stream.
        queue = asyncio.Queue(maxsize=1 + args.queue * args.uplink * 125 // 8192)

        async def read_chunks():
            available = 0
            while True:
                block = await reader.read(8192)
                available = max(time.monotonic(), available) + len(block)/rate
                await queue.put((available + args.rtt/2000, block))
                if not block:
                    return

        sender = asyncio.create_task(read_chunks())
        try:
            while True:
                due, block = await queue.get()
                if not block:
                    return
                await asyncio.sleep(max(0, due-time.monotonic()))
                writer.write(block)
                await writer.drain()
        except ConnectionError:
            pass
        finally:
            sender.cancel()
            await asyncio.gather(sender, return_exceptions=True)
            writer.close()

    async def connect(reader, writer):
        incoming, outgoing = await asyncio.open_connection('127.0.0.1', port)
        await asyncio.gather(transfer(reader, outgoing, 125000000),
                             transfer(incoming, writer, args.uplink * 125000))

    async with await asyncio.start_server(connect, '127.0.0.1', port+2):
        proc = await asyncio.create_subprocess_exec(*cmd)
        try:
            return await asyncio.wait_for(proc.wait(), args.duration+35)
        finally:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()


def measure(args):
    port = loopback_ports()
    a, b = ('127.0.0.1', port), ('127.0.0.1', port+1)
    delay = args.rtt / 2000
    rate = args.uplink * 125000
    assert 0 <= delay < 0.5 and rate > 0 and args.queue > 0
    cmd = [args.program, str(port), str(args.duration), str(args.hold), str(args.cap)]
    if args.rgb_hold:
        cmd.append(str(args.rgb_hold))
    if args.response:
        # The host and windowed Windows worker share no clock. The latter
        # measures from button-up to the first corresponding RGB submission.
        cmd = [args.program, '--response', '--run']
        os.environ['LUMA_RESPONSE_SHAPED'] = str(port)
    for option in ('video', 'mixed', 'tcp', 'border', 'article'):
        if getattr(args, option):
            os.environ['LUMA_DETAIL_'+option.upper()] = '1'
    if args.lead:
        assert 0 < args.lead < 360 and args.article and not (args.response or args.mixed)
        os.environ['LUMA_DETAIL_LEAD'] = str(args.lead)
    if args.tcp:
        return asyncio.run(tcp_path(args, port, cmd))
    queues = {a: deque(), b: deque()}
    dropped = 0
    peak = 0
    next_tx = 0
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(('127.0.0.1', port+2))
        sock.setblocking(False)
        proc = subprocess.Popen(cmd)
        try:
            deadline = time.monotonic() + args.duration + 35
            while proc.poll() is None:
                now = time.monotonic()
                if now > deadline:
                    raise TimeoutError("test session did not terminate")
                wake = now + .05
                for address, queue in queues.items():
                    while queue and queue[0][0] <= now:
                        sock.sendto(queue.popleft()[1], address)
                    if queue:
                        wake = min(wake, queue[0][0])
                if not select.select([sock], [], [], max(0, wake-time.monotonic()))[0]:
                    continue
                for _ in range(64):
                    try:
                        body, peer = sock.recvfrom(65536)
                    except BlockingIOError:
                        break
                    if peer not in queues:
                        continue
                    now = time.monotonic()
                    if peer == b:
                        queues[a].append((now+delay, body))
                    else:
                        due = max(next_tx, now) + len(body)/rate
                        if due-now > args.queue/1000:
                            dropped += 1
                            continue
                        next_tx = due
                        peak = max(peak, due-now)
                        queues[b].append((due+delay, body))
            print(f'path_rtt={args.rtt} Mbps={args.uplink} queue_peak_ms={peak*1000:.2f} drops={dropped}')
            return proc.returncode
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('program')
    parser.add_argument('--tcp', action='store_true')
    parser.add_argument('--border', action='store_true')
    parser.add_argument('--article', action='store_true')
    parser.add_argument('--lead', type=int, default=0, help='Advance the article by 0..359 ticks before connecting')
    parser.add_argument('--rgb-hold', type=int, default=0, metavar='MS',
                        help='Minimum viewer work per real RGB frame, independent of --hold for video (0..80 ms)')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--video', action='store_true')
    mode.add_argument('--mixed', action='store_true')
    mode.add_argument('--response', action='store_true')
    for name, value in [('rtt', 100), ('uplink', 20), ('queue', 250),
                        ('duration', 24), ('hold', 34), ('cap', 0)]:
        parser.add_argument('--'+name, type=int, default=value)
    args = parser.parse_args()
    if not 0 <= args.rgb_hold <= 80:
        parser.error('--rgb-hold must be between 0 and 80 ms')
    if args.rgb_hold and (args.response or args.video):
        parser.error('--rgb-hold requires the synthetic viewer with RGB enabled')
    raise SystemExit(measure(args))
