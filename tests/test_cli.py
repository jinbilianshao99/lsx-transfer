"""CLI contract tests: temporary profiles, loopback only, no device discovery."""
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import json
import os
from pathlib import Path
import select
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

if sys.platform.startswith("linux"):
    import fcntl
    import termios


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def test(executable, root):
    env = dict(os.environ, XDG_DATA_HOME=str(root), HOME=str(root), APPDATA=str(root),
               USERPROFILE=str(root), LSX_TRANSFER_CONFIG=str(root / "client.ini"))

    def run(*args, data=b"", expect=0, output=subprocess.PIPE, input_fd=None):
        result = subprocess.run([executable, *args], input=data if input_fd is None else None,
                                stdin=input_fd, cwd=root, env=env,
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

    def check_probe(result, status, stage, code, *private):
        require(result.stdout.endswith(b"\n") and len(result.stdout.splitlines()) == 1,
                "expected one connection-result JSON line")
        actual = json.loads(result.stdout.decode("utf-8"))
        require(set(actual) == {"version", "kind", "ok", "status", "stage", "code", "message", "hint"}
                and type(actual["version"]) is int and actual["version"] == 1
                and actual["kind"] == "connection" and actual["ok"] is (status == "ok")
                and actual["status"] == status and actual["stage"] == stage and actual["code"] == code
                and all(isinstance(actual[k], str) and actual[k] for k in ("message", "hint")),
                "unexpected connection diagnostic")
        for secret in (str(root).encode(), b"127.0.0.1", *private):
            require(secret not in result.stdout + result.stderr, "private data in connection diagnostic")
        return actual

    for args in ((), ("private-address", "1234"), ("127.0.0.1", "0"), ("127.0.0.1", "65536"),
                 ("127.0.0.1", "1234", "--json"), ("127.0.0.1", "1234", "private-address")):
        check_probe(run("--test-connection", *args, "--json", expect=2),
                    "invalid_arguments", "target", "invalid_endpoint", b"private-address")
    # Keep the port reserved, but never listen. No system service is contacted.
    with socket.socket() as unused:
        unused.bind(("127.0.0.1", 0))
        closed = str(unused.getsockname()[1])
        check_probe(run("--json", "--test-connection", "127.0.0.1", closed, expect=1),
                    "failed", "connect", "refused")
        human = run("--test-connection", "127.0.0.1", closed, expect=1)
        require(b"[connect/refused]" in human.stdout and "提示".encode() in human.stdout,
                "missing user-facing connection failure advice")
    require(not any(root.iterdir()), "standalone connection test touched profile or history")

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
                 ("--json", "--send", "127.0.0.1", "1234", "--"),
                 ("--send", "127.0.0.1", "1234", "--json", "--framed")):
        check_json(run(*args, expect=1), "files", "invalid_arguments", None, None)
    duplicate = run("--send", "--json", "127.0.0.1", "1234", "--json", "file", expect=1)
    check_json(duplicate, "files", "invalid_arguments", None, None)
    require(b"--json" in duplicate.stderr, "missing duplicate flag diagnostic")
    bad_port = run("--json", "--clipboard", "127.0.0.1", "0", expect=1)
    check_json(bad_port, "clipboard", "invalid_arguments", None, None)
    require(b"65535" in bad_port.stderr and b"--json" not in bad_port.stderr, "misleading port diagnostic")
    require(not (root / "client.ini").exists(), "invalid command touched settings")
    usage = run("--help").stdout
    require(b"--loopback-only" in usage and b"--json" in usage
            and b"--test-connection IP PORT" in usage, "missing help option")
    require(run("--version").stdout.startswith(b"lsx-transfer "), "version")
    require(b"Self-test OK" in run("--selftest").stdout, "selftest")
    unpaired = run("--clipboard", "127.0.0.1", "1234", "--json", expect=1)
    check_json(unpaired, "clipboard", "preflight_error", 0, None)
    require(b"[prepare/missing_key]" in unpaired.stderr and b"--set-key" in unpaired.stderr,
            "missing preflight advice")
    require(not any(root.rglob("*.db")), "unpaired send must not create history")
    require(not run("--history").stdout, "unpaired history command")
    if Path("/dev/full").exists():
        with open("/dev/full", "wb") as failed:
            result = run("--generate-key", output=failed, expect=1)
            require("已保存".encode() in result.stderr, "missing save warning")
    key = run("--generate-key").stdout.strip()
    require(len(base64.b64decode(key, validate=True)) == 32, "key length")
    run("--set-key", data=key)
    run("--set-key", data=key + b"\r\n")
    client = root / "client.ini"
    saved = client.read_bytes()
    for invalid in (key + b"\0\n", key + b"x" * 1024):
        result = run("--set-key", data=invalid, expect=1)
        require(key not in result.stdout + result.stderr and client.read_bytes() == saved,
                "invalid key leaked or changed credentials")
    require(not run("--history").stdout, "expected isolated empty history")
    with socket.socket() as unused:
        unused.bind(("127.0.0.1", 0))
        closed = str(unused.getsockname()[1])
        result = run("--clipboard", "127.0.0.1", closed, "--json", data=b"private", expect=1)
        check_json(result, "clipboard", "failed", 0, 7, key, b"private")
        require(b"[connect/refused]" in result.stderr and "提示".encode() in result.stderr,
                "failed send must provide a stage and hint without changing send JSON")
    if sys.platform.startswith("linux") and hasattr(termios, "FIONREAD"):
        # Start typing the old value, let another process change the key, then
        # finish typing. The first command must not claim to have set the old key.
        with subprocess.Popen([executable, "--set-key"], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=root) as writer:
            try:
                writer.stdin.write(key[:1])
                writer.stdin.flush()
                deadline = time.monotonic() + 5
                while struct.unpack("i", fcntl.ioctl(writer.stdin.fileno(), termios.FIONREAD, bytes(4)))[0]:
                    require(writer.poll() is None and time.monotonic() < deadline,
                            "first writer did not read input")
                    time.sleep(0.01)
                other = run("--generate-key").stdout.strip()
                concurrent = client.read_bytes()
                out, err = writer.communicate(input=key[1:] + b"\n", timeout=5)
                require(writer.returncode == 1 and not out and err and key not in err and other not in err,
                        "stale --set-key claimed success or disclosed a key")
                require(client.read_bytes() == concurrent, "stale --set-key overwrote a concurrent edit")
            finally:
                if writer.poll() is None:
                    writer.kill()
                writer.wait(timeout=5)
                client.write_bytes(saved)

    # A malformed *stored* key is repairable only via explicit, valid stdin.
    # Existing hand-edits, encoding, unrelated settings and file identity survive.
    broken = (b"\xef\xbb\xbf; note\r\n[Device]\r\nid = private-id\r\n"
              b"[Transfer]\r\nchunk_size = 4096\r\n[SECURITY]\r\n"
              b"shared_KEY_b64  =   placeholder  ; note\r\nrequire_encryption=true\r\n"
              b"[extras]\r\nshared_key_b64 = unrelated\r\n")
    try:
        client.write_bytes(broken)
        for cmd, value in (("--set-key", b"bad\n"), ("--generate-key", b""), ("--history", b"")):
            result = run(cmd, data=value, expect=1)
            require(not result.stdout and b"placeholder" not in result.stderr
                    and client.read_bytes() == broken, "bad profile repaired implicitly or disclosed")
        result = run("--send", "127.0.0.1", "1234", "--json", "dummy", expect=1)
        check_json(result, "files", "preflight_error", 1, None, b"placeholder", b"dummy")
        require(b"--set-key" in result.stderr, "missing repair advice")
        repaired = run("--set-key", data=key+b"\r\n")
        require(not repaired.stdout and not repaired.stderr
                and client.read_bytes() == broken.replace(b"placeholder", key),
                "repair must replace the key only, preserving CRLF, BOM and unknown fields")
        run("--history")
        invalid = broken.replace(b"4096", b"0")
        client.write_bytes(invalid)
        refused = run("--set-key", data=key+b"\n", expect=1)
        require(not refused.stdout and key not in refused.stderr and client.read_bytes() == invalid,
                "invalid unrelated settings must still block key repair")
    finally:
        client.write_bytes(saved)

    # --history is tab-separated display output, not raw database content.
    try:
        client.write_text("[device]\nid=table\n[history]\ndb_path=table.db\n", encoding="utf-8")
        require(not run("--history").stdout, "expected new table")
        with closing(sqlite3.connect(str(root / "table.db"))) as db:
            db.execute("INSERT INTO transfers(id,direction,peer_name,peer_ip,file_count,total_bytes,"
                       "status,error,started_at,finished_at) VALUES(?,?,?,?,?,?,?,?,?,?)",
                       ("1", "recv", "Desk\t测试", "127.0.0.1", 1, 2, "failed", "line1\nline2", 3, 4))
            db.commit()
        lines = run("--history").stdout.decode("utf-8").splitlines()
        require(lines == ["3\trecv\tfailed\tDesk 测试\t127.0.0.1\t1\t2\tline1 line2"],
                "one history record must stay on a single row with eight columns")
    finally:
        client.write_bytes(saved)

    check_json(run("--send", "127.0.0.1", "1234", "--json", str(root / "private-missing"), expect=1),
               "files", "failed", 1, None, key, b"private-missing")
    check_json(run("--clipboard", "127.0.0.1", "1234", "--json", data=b"private_" * 33000, expect=1),
               "clipboard", "failed", 0, None, key, b"private_")

    def check_file_reporting(port):
        # Keep this fixture's history and tiny chunks separate from other tests.
        client.write_text(
            "[device]\nid=script\nname=script\n[transfer]\nchunk_size=64\n"
            f"[security]\nshared_key_b64={key.decode('ascii')}\n[history]\ndb_path=script.db\n",
            encoding="utf-8")
        try:
            (root / "private-batch").write_bytes(b"z" * 16384)
            result = run("--json", "--send", "127.0.0.1", port, "private-batch")
            check_json(result, "files", "ok", 1, 16384, key, b"private")
            require(b"send 0/16384" in result.stderr and b"send 16384/16384" in result.stderr and
                    result.stderr.count(b"/16384") < 128, "missing or unbounded JSON progress")
            # Simulate a local history write failure, not a failed delivery.
            with closing(sqlite3.connect(str(root / "script.db"))) as db:
                db.execute("CREATE TRIGGER refuse BEFORE INSERT ON transfers "
                           "BEGIN SELECT RAISE(ABORT, 'private diagnostic'); END")
                db.commit()
            result = run("--send", "127.0.0.1", port, "--json", "private-name")
            check_json(result, "files", "ok", 1, 0, key, b"private")
            require(b"send ok" in result.stderr and "历史记录写入失败".encode() in result.stderr,
                    "history failure hid transfer result")
        finally:
            client.write_bytes(saved)

    profile = root / "receiver.ini"
    receiver_env = dict(env, LSX_TRANSFER_CONFIG=str(profile))

    def listen(payloads, framed=False, fail=False, send_file=False, lose_ack=False,
               unavailable_history=False, decline=False):
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = str(sock.getsockname()[1])
        history = "offline/history.db" if unavailable_history else "receiver.db"
        profile.write_text(
            f"[device]\nid=receiver\nname=receiver\ntcp_port={port}\n"
            f"[security]\nshared_key_b64={key.decode('ascii')}\n[history]\ndb_path={history}\n",
            encoding="utf-8")
        args = [executable, "--listen", "--loopback-only"]
        if send_file:
            # An existing plain file cannot be used as a destination directory.
            obstacle = root / "private-obstacle"
            obstacle.write_bytes(b"unchanged")
            env["LSX_TRANSFER_CONFIG"] = str(profile)
            try:
                failed = run(*args[1:], str(obstacle), expect=1)
                require(b"[listen/destination]" in failed.stderr and b"private" not in failed.stderr
                        and obstacle.read_bytes() == b"unchanged", "missing receive directory advice")
            finally:
                env["LSX_TRANSFER_CONFIG"] = str(client)
        if not decline:
            args.append("--accept")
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
                if decline:
                    check_probe(run("--test-connection", "127.0.0.1", port, "--json"),
                                "ok", "handshake", "challenge_ok", key)
                    result = run("--clipboard", "127.0.0.1", port, "--json", data=b"private", expect=1)
                    check_json(result, "clipboard", "failed", 0, 7, key, b"private")
                    require(b"[offer/declined]" in result.stderr and not target.read_bytes(),
                            "a reachable listener may still decline a request")
                    return
                if send_file:
                    # No client profile or key: a challenge is not confirmation of pairing.
                    isolated = root / "probe-no-profile.ini"
                    try:
                        env["LSX_TRANSFER_CONFIG"] = str(profile)
                        failed = run(*args[1:], expect=1)
                        require(b"[listen/start]" in failed.stderr, "missing overlapping listener advice")
                        env["LSX_TRANSFER_CONFIG"] = str(isolated)
                        response = check_probe(run("--test-connection", "127.0.0.1", port, "--json"),
                                               "ok", "handshake", "challenge_ok", key)
                        require("密钥" in response["hint"] and "HRUFT" in response["hint"],
                                "test must disclose its limits")
                        result = run("--test-connection", "127.0.0.1", port, data=b"private")
                        require(b"[handshake/challenge_ok]" in result.stdout and b"private" not in result.stdout,
                                "missing connection success summary")
                        require(not isolated.exists() and not (root / "receiver.db").exists()
                                and not any((root / "-inbox").iterdir()) and not target.read_bytes(),
                                "test touched profile/history or delivered content")
                        # Two independently initialized temporary profiles can reach
                        # each other but have yet to be paired.
                        other = run("--generate-key").stdout.strip()
                        result = run("--clipboard", "127.0.0.1", port, "--json", data=b"private", expect=1)
                        check_json(result, "clipboard", "failed", 0, 7, key, other, b"private")
                        require(b"[auth/auth_incomplete]" in result.stderr and not target.read_bytes(),
                                "missing authentication stage on unpaired profiles")
                        # The policy is local and throttled. Do not attribute an
                        # unverified peer identity to the receiver or its history.
                        run("--clipboard", "127.0.0.1", port, "--json", data=b"private", expect=1)
                        log_bytes = log_path.read_bytes()
                        require(log_bytes.count(b"[auth/auth_failed]") == 1
                                and "报文异常".encode() in log_bytes
                                and "拒绝传输连接：".encode() not in log_bytes
                                and not any(value in log_bytes for value in (key, other, b"private"))
                                and not (root / "receiver.db").exists(),
                                "receiver must emit one rate-limited, private auth diagnostic")
                    finally:
                        env["LSX_TRANSFER_CONFIG"] = str(client)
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
                        result = sent.result()
                        check_json(result, "clipboard", "unconfirmed", 0, len(data), key, b"private_")
                        require(b"[commit/unconfirmed]" in result.stderr, "missing uncertain commit advice")
                    return
                if framed and sys.platform.startswith("linux"):
                    # Reading a directory fails with EISDIR. It must not send
                    # an empty clipboard (a real EOF is tested separately).
                    fd = os.open(root, os.O_RDONLY)
                    try:
                        result = run("--clipboard", "127.0.0.1", port, "--json", input_fd=fd, expect=1)
                        check_json(result, "clipboard", "preflight_error", 0, None, key)
                    finally:
                        os.close(fd)
                for payload in payloads:
                    if framed or fail:
                        result = run("--clipboard", "127.0.0.1", port, "--json", data=payload, expect=int(fail))
                        check_json(result, "clipboard", "failed" if fail else "ok", 0, len(payload), key, payload)
                        if unavailable_history:
                            require(result.stderr.count("历史记录写入失败".encode()) == 1,
                                    "missing sender history warning")
                    else:
                        require(not run("--clipboard", "127.0.0.1", port, data=payload).stdout, "legacy clipboard")
                if fail:
                    require(receiver.wait(timeout=5) == 1, "write failure must stop listener")
                else:
                    expected = b"".join(struct.pack(">I", len(data)) + data if framed else data + b"\n"
                                        for data in payloads)
                    require(target.read_bytes() == expected, "diagnostics or missing bytes on stdout")
                if unavailable_history:
                    deadline = time.monotonic() + 5
                    while log_path.read_bytes().count(b"recv ok") < len(payloads):
                        require(receiver.poll() is None and time.monotonic() < deadline,
                                "missing receiver status")
                        time.sleep(0.02)
                    require(log_path.read_bytes().count("历史记录写入失败".encode()) == 1,
                            "expected a single receiver warning while history is unavailable")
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
                    check_file_reporting(port)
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
    listen([], decline=True)
    listen(texts + [b"private_" * 32768], framed=True)
    # Neither side can open this history path. Transfers are still acknowledged;
    # only an explicit database query should fail. No changes to the obstacle.
    try:
        (root / "offline").write_bytes(b"not a directory")
        client.write_text("[device]\nid=sender\n[history]\ndb_path=offline/history.db\n"
                          f"[security]\nshared_key_b64={key.decode('ascii')}\n", encoding="utf-8")
        require(not run("--history", expect=1).stdout, "unavailable history query succeeded")
        listen([b"first", b"second"], framed=True, unavailable_history=True)
        require((root / "offline").read_bytes() == b"not a directory", "history obstacle changed")
    finally:
        client.write_bytes(saved)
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
    require(b"HRUFT" in error or b"45678" in error, "missing transport preflight")
    check_json(run("--send", "127.0.0.1", "45678", "--json", "dummy", expect=1),
               "files", "preflight_error", 1, None, key, b"dummy")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        test(str(Path(sys.argv[1]).resolve()), Path(temp))
    print("CLI contracts and isolated loopback: OK")
