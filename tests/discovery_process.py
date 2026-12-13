import os
import subprocess
import sys
import tempfile
import time

executable = sys.argv[1:]
with tempfile.TemporaryDirectory() as directory:
    processes = []
    try:
        for number, name in enumerate(("Discovery-A", "Discovery-B")):
            path = os.path.join(directory, name)
            with open(path, "wb") as output:
                process = subprocess.Popen(
                    [*executable, "--discover", name, str(45679 + number)],
                    stdout=output, stderr=subprocess.STDOUT,
                )
            processes.append((path, process))
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            with open(processes[0][0], "rb") as left, open(processes[1][0], "rb") as right:
                if b"Discovery-B " in left.read() and b"Discovery-A " in right.read():
                    print("两个进程在 5 秒内互相发现")
                    break
            time.sleep(0.05)
        else:
            for path, _ in processes:
                with open(path, "rb") as output:
                    print(os.path.basename(path), output.read())
            raise SystemExit("两个进程未在 5 秒内互相发现")
    finally:
        for _, process in processes:
            process.terminate()
        for _, process in processes:
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
