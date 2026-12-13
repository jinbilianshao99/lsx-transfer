"""CLI contract tests: temporary profiles, loopback only, no device discovery."""
import base64
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time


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

    for args in (("--version", "extra"), ("--help", "-v"), ("--selftest", "extra"),
                 ("--listen", "--unknown"), ("--listen", "--accept", "--accept"),
                 ("--listen", "a", "b"), ("--set-key", "extra"), ("--generate-key", "extra"),
                 ("--history", "extra"), ("--discover", "--bad"),
                 ("--clipboard", "127.0.0.1", "0"), ("--clipboard", "127.0.0.1", "65536"),
                 ("--send", "127.0.0.1", "+20", "x"), ("--send", "127.0.0.1", "1234", "--"),
                 ("--send", "127.0.0.1", "1234", "--bad"), ("--unknown",)):
        run(*args, expect=1)
    require(not (root / "client.ini").exists(), "invalid command touched settings")
    require(b"--loopback-only" in run("--help").stdout, "missing loopback option")
    require(run("--version").stdout.startswith(b"lsx-transfer "), "version")
    require(b"Self-test OK" in run("--selftest").stdout, "selftest")
    if Path("/dev/full").exists():
        with open("/dev/full", "wb") as failed:
            result = run("--generate-key", output=failed, expect=1)
            require("已保存".encode() in result.stderr, "missing save warning")
    key = run("--generate-key").stdout.strip()
    require(len(base64.b64decode(key, validate=True)) == 32, "key length")
    run("--set-key", data=key + b"\r\n")
    require(not run("--history").stdout, "expected isolated empty history")

    profile = root / "receiver.ini"
    receiver_env = dict(env, LSX_TRANSFER_CONFIG=str(profile))

    def listen(payloads, framed=False, fail=False, send_file=False):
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
                                        stdout=output, stderr=log)
            try:
                deadline = time.monotonic() + 5
                while f"Listening {port} ".encode() not in log_path.read_bytes():
                    require(receiver.poll() is None and time.monotonic() < deadline, "listen failed")
                    time.sleep(0.03)
                for payload in payloads:
                    run("--clipboard", "127.0.0.1", port, data=payload, expect=1 if fail else 0)
                if fail:
                    require(receiver.wait(timeout=5) == 1, "write failure must stop listener")
                else:
                    expected = b"".join(struct.pack(">I", len(data)) + data if framed else data + b"\n"
                                        for data in payloads)
                    require(target.read_bytes() == expected, "diagnostics or missing bytes on stdout")
                if send_file:
                    (root / "-example.txt").write_bytes(b"test")
                    run("--send", "127.0.0.1", port, "--", "-example.txt")
                    received = list((root / "-inbox").glob("*/-example.txt"))
                    require(len(received) == 1 and received[0].read_bytes() == b"test", "file delivery")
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


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        test(str(Path(sys.argv[1]).resolve()), Path(temp))
    print("CLI contracts and isolated loopback: OK")
