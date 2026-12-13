"""CLI contract tests: temporary profiles, loopback only, no device discovery."""
import base64
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

if sys.platform.startswith("linux"):
    import fcntl


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def test(executable, root):
    env = dict(os.environ, XDG_DATA_HOME=str(root), HOME=str(root), APPDATA=str(root),
               USERPROFILE=str(root), LSX_TRANSFER_CONFIG=str(root / "client.ini"))

    def run(*args, data=b"", expect=0, output=subprocess.PIPE):
        result = subprocess.run([executable, *args], input=data, cwd=root, env=env,
                                stdout=output, stderr=subprocess.PIPE, timeout=10)
        require(result.returncode == expect, f"{args[0]}: expected {expect}, got {result.returncode}")
        return result

    def check_json(result, kind, status, count, total, *private):
        require(result.stdout.endswith(b"\n") and len(result.stdout.splitlines()) == 1,
                "expected exactly one JSON line")
        actual = json.loads(result.stdout.decode("utf-8"))
        confirmation = {"ok": "confirmed", "unconfirmed": "unknown"}.get(status, "none")
        expected = dict(version=1, kind=kind, ok=status == "ok", status=status,
                        confirmation=confirmation, file_count=count, total_bytes=total)
        # Compare serialized types too: 0 and false compare equal in Python.
        require(json.dumps(actual, sort_keys=True) == json.dumps(expected, sort_keys=True),
                f"incorrect {kind} result ({status})")
        require(result.stderr, "missing diagnostic or transfer status")
        for secret in (str(root).encode(), b"127.0.0.1", *private):
            require(not secret or secret not in result.stdout + result.stderr, "private data in output")

    for args in (("--version", "extra"), ("--help", "-v"), ("--selftest", "extra"),
                 ("--listen", "--unknown"), ("--listen", "--accept", "--accept"),
                 ("--listen", "a", "b"), ("--set-key", "extra"), ("--generate-key", "extra"),
                 ("--history", "extra"), ("--discover", "--bad"),
                 ("--clipboard", "127.0.0.1", "0"), ("--clipboard", "127.0.0.1", "65536"),
                 ("--send", "127.0.0.1", "+20", "x"), ("--send", "127.0.0.1", "1234", "--"),
                 ("--send", "127.0.0.1", "1234", "--bad"), ("--unknown",)):
        run(*args, expect=1)
    for args in (("--listen", "--loopback-only", "--json"), ("--listen", "--loopback-only", "--framed", "--json"),
                 ("--history", "--json"), ("--json", "--set-key"), ("--generate-key", "--json")):
        result = run(*args, expect=1)
        require(not result.stdout and b"--json" in result.stderr, "unsupported --json must fail cleanly")
    for args in (("--send", "127.0.0.1", "1234", "--json"),
                 ("--send", "--json", "127.0.0.1", "1234", "--json", "file")):
        check_json(run(*args, expect=1), "files", "invalid_arguments", None, None)
    check_json(run("--json", "--clipboard", "127.0.0.1", "0", expect=1),
               "clipboard", "invalid_arguments", None, None)
    require(not (root / "client.ini").exists(), "invalid command touched settings")
    usage = run("--help").stdout
    require(b"--loopback-only" in usage and b"--json" in usage, "missing help option")
    require(run("--version").stdout.startswith(b"lsx-transfer "), "version")
    require(b"Self-test OK" in run("--selftest").stdout, "selftest")
    check_json(run("--clipboard", "127.0.0.1", "1234", "--json", expect=1),
               "clipboard", "preflight_error", 0, None)
    if Path("/dev/full").exists():
        with open("/dev/full", "wb") as failed:
            result = run("--generate-key", output=failed, expect=1)
            require("已保存".encode() in result.stderr, "missing save warning")
    key = run("--generate-key").stdout.strip()
    require(len(base64.b64decode(key, validate=True)) == 32, "key length")
    run("--set-key", data=key + b"\r\n")
    require(not run("--history").stdout, "expected isolated empty history")
    check_json(run("--send", "127.0.0.1", "1234", "--json", str(root / "private-missing"), expect=1),
               "files", "failed", 1, None, key, b"private-missing")
    check_json(run("--clipboard", "127.0.0.1", "1234", "--json", data=b"private_" * 33000, expect=1),
               "clipboard", "failed", 0, None, key, b"private_")

    profile = root / "receiver.ini"
    receiver_env = dict(env, LSX_TRANSFER_CONFIG=str(profile))

    def listen(payloads, framed=False, fail=False, send_file=False, lose_ack=False):
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = str(sock.getsockname()[1])
        profile.write_text(
            f"[device]\nid=receiver\nname=receiver\ntcp_port={port}\n"
            f"[security]\nshared_key_b64={key.decode('ascii')}\n[history]\ndb_path=receiver.db\n",
            encoding="utf-8")
        args = [executable, "--listen", "--loopback-only", "--accept"]
        if framed:
            args.append("--framed")
        args.extend(["--", "-inbox"])
        log_path = root / "receiver.log"
        target = root / "clipboard.out"
        with log_path.open("wb") as log, open("/dev/full" if fail else target, "wb") as output:
            receiver = subprocess.Popen(args, cwd=root, env=receiver_env, stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE if lose_ack else output, stderr=log)
            try:
                deadline = time.monotonic() + 5
                while f"Listening {port} ".encode() not in log_path.read_bytes():
                    require(receiver.poll() is None and time.monotonic() < deadline, "listen failed")
                    time.sleep(0.03)
                if lose_ack:
                    # A small stdout pipe blocks the local receiver inside its
                    # clipboard callback, after input but before its final ACK.
                    # No protocol mocking, time-based race, or network proxy.
                    data = b"private_" * 32768
                    with receiver.stdout as pipe, ThreadPoolExecutor(1) as pool:
                        try:
                            if fcntl.fcntl(pipe, fcntl.F_GETPIPE_SZ) >= len(data):
                                if fcntl.fcntl(pipe, fcntl.F_SETPIPE_SZ, 4096) >= len(data):
                                    print("Skipping ACK-loss check: stdout pipe too large")
                                    return
                        except (OSError, AttributeError):
                            print("Skipping ACK-loss check: pipe sizing unavailable")
                            return
                        sent = pool.submit(run, "--clipboard", "127.0.0.1", port, "--json",
                                           data=data, expect=1)
                        require(select.select([pipe], [], [], 5)[0] and pipe.read(1) == data[:1],
                                "clipboard callback not reached")
                        receiver.kill()
                        check_json(sent.result(), "clipboard", "unconfirmed", 0, len(data), key, b"private_")
                    return
                for payload in payloads:
                    if framed or fail:
                        result = run("--clipboard", "127.0.0.1", port, "--json", data=payload, expect=int(fail))
                        check_json(result, "clipboard", "failed" if fail else "ok", 0, len(payload), key, payload)
                    else:
                        require(not run("--clipboard", "127.0.0.1", port, data=payload).stdout, "legacy clipboard")
                if fail:
                    require(receiver.wait(timeout=5) == 1, "write failure must stop listener")
                else:
                    expected = b"".join(struct.pack(">I", len(data)) + data if framed else data + b"\n"
                                        for data in payloads)
                    require(target.read_bytes() == expected, "diagnostics or missing bytes on stdout")
                if send_file:
                    (root / "-example.txt").write_bytes(b"test")
                    require(not run("--send", "127.0.0.1", port, "--", "-example.txt").stdout, "legacy file")
                    received = list((root / "-inbox").glob("*/-example.txt"))
                    require(len(received) == 1 and received[0].read_bytes() == b"test", "file delivery")
                    (root / "--json").write_bytes(b"private data")
                    (root / "private-name").write_bytes(b"")
                    result = run("--send", "127.0.0.1", port, "--json", "--", "--json", "private-name")
                    check_json(result, "files", "ok", 2, 12, key, b"private")
                    require(b"12/12" in result.stderr, "missing progress")
                    received = list((root / "-inbox").glob("*/--json"))
                    require(len(received) == 1 and received[0].read_bytes() == b"private data", "literal --json")
                    require(not run("--send", "127.0.0.1", port, "--", "--json").stdout, "-- ends flags")
                    if Path("/dev/full").exists():
                        with open("/dev/full", "wb") as failed:
                            result = run("--send", "127.0.0.1", port, "--json", "private-name",
                                         output=failed, expect=1)
                            require("传输已确认".encode() in result.stderr, "missing post-commit warning")
            finally:
                if receiver.poll() is None:
                    receiver.terminate()
                try:
                    receiver.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    receiver.kill()
                    receiver.wait(timeout=5)
                    raise

    texts = ["测试\n第二行".encode(), b"", b"abc\n"]
    listen(texts, send_file=True)
    listen(texts, framed=True)
    if sys.platform.startswith("linux") and hasattr(fcntl, "F_GETPIPE_SZ"):
        listen([], lose_ack=True)
    if Path("/dev/full").exists():
        listen([b"valid output"], fail=True)
        with open("/dev/full", "wb") as failed:
            run("--history", output=failed, expect=1)
    # Both non-UDT builds and UDT builds targeting a discovery-only port reject
    # this mode before any file access or network activity.
    (root / "client.ini").write_text(
        "[device]\nid=sender\nname=sender\n[transfer]\ntransport=hruft\n"
        f"[security]\nshared_key_b64={key.decode('ascii')}\n", encoding="utf-8")
    error = run("--send", "127.0.0.1", "45678", "dummy", expect=1).stderr
    # A non-UDT build fails on the transport; a UDT build must still refuse port 45678.
    if b"HRUFT" in error:
        require(b"45678" not in error, "transport preflight must precede the port check")
    else:
        require(b"45678" in error, "missing port preflight")
    check_json(run("--send", "127.0.0.1", "45678", "--json", "dummy", expect=1),
               "files", "preflight_error", 1, None, key, b"dummy")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        test(str(Path(sys.argv[1]).resolve()), Path(temp))
    print("CLI contracts and isolated loopback: OK")
