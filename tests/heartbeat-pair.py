"""Verify the shared heartbeat between real Mac and Windows test runners."""
import json
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import time

TEST = "lan::responder::paired::renew_expire_and_restore"


def test_binary(manifest):
    with Path(manifest).open(encoding="utf8") as stream:
        candidates = [
            Path(item["executable"])
            for item in map(json.loads, stream)
            if item.get("executable") and item.get("profile", {}).get("test")
        ]
    path, = candidates
    if not path.is_file():
        raise RuntimeError("No test executable for the requested platform")
    return str(path)


def read_port(proc):
    deadline = time.monotonic() + 10
    output = bytearray()
    while time.monotonic() < deadline and len(output) < 8192:
        if not select.select([proc.stdout], [], [], 0.2)[0]:
            continue
        piece = os.read(proc.stdout.fileno(), 1024)
        if not piece:
            break
        output.extend(piece)
        match = re.search(rb"local_service_port=(\d+)\r?\n", output)
        if match:
            port = int(match[1])
            if 49152 <= port <= 65535 and not 49326 <= port <= 49337:
                return str(port)
            break
    raise RuntimeError(f"No ephemeral test port announced. {output[-400:]!r}")


def run_pair(host, viewer):
    args = ["--exact", TEST, "--ignored", "--nocapture", "--test-threads=1"]
    with subprocess.Popen(host + args, env=dict(os.environ, LUMA_TEST_PAIR="listen"),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        try:
            port = read_port(proc)
            view = subprocess.run(viewer + args, env=dict(os.environ, LUMA_TEST_PAIR=port),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=26)
            print(view.stdout.decode("utf8", "replace"), flush=True)
            view.check_returncode()
            logs, _ = proc.communicate(timeout=4)
            if proc.returncode or b"1 passed" not in logs or b"1 passed" not in view.stdout:
                raise RuntimeError(f"Heartbeat exchange failed. {logs[-400:]!r}")
        finally:
            if proc.poll() is None:
                proc.terminate()


if __name__ == "__main__":
    mac = [test_binary(sys.argv[1])]
    win = [os.environ["WINE"], test_binary(sys.argv[2])]
    for platform, service, viewer in (("Mac", mac, win), ("Windows", win, mac)):
        print(f"{platform} service, opposite desktop querying", flush=True)
        run_pair(service, viewer)
        print(f"PASS {platform} service renewal, expiry, recovery and mode change", flush=True)
