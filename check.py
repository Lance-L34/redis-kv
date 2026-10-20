"""Run against a freshly compiled ./kv on Linux."""
import argparse
import contextlib
import pathlib
import socket
import subprocess
import tempfile
import time


def frame(*args):
    parts = [v if isinstance(v, bytes) else str(v).encode() for v in args]
    return b"*%d\r\n" % len(parts) + b"".join(
        b"$%d\r\n" % len(v) + v + b"\r\n" for v in parts
    )


def expect(sock, wanted):
    received = bytearray()
    while len(received) < len(wanted):
        chunk = sock.recv(len(wanted) - len(received))
        if not chunk:
            raise AssertionError("server closed before the full reply")
        received.extend(chunk)
    assert received == wanted, (received, wanted)


@contextlib.contextmanager
def running(port, log):
    proc = subprocess.Popen(["./kv", str(port), str(log)], stdout=subprocess.PIPE)
    try:
        if not proc.stdout.readline().startswith(b"Listening"):
            raise RuntimeError("server failed to start")
        yield
    finally:
        proc.terminate()
        proc.wait(timeout=5)
        proc.stdout.close()


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=10)


def check(port, log):
    value = b"a\x00b\r\nc"
    with running(port, log), connect(port) as s:
        request = frame("set", "k", value)
        s.sendall(request[:-1])
        with connect(port) as other:
            other.sendall(frame("PING"))
            expect(other, b"+PONG\r\n")
        s.sendall(request[-1:] + frame("GET", "k"))
        expect(s, b"+OK\r\n$6\r\na\x00b\r\nc\r\n")
        for key in ("soon", "keep", "gone"):
            s.sendall(frame("SET", key, "v") + frame("EXPIRE", key, 1))
            expect(s, b"+OK\r\n:1\r\n")
        s.sendall(frame("SET", "keep", "new") + frame("DEL", "gone", "gone"))
        expect(s, b"+OK\r\n:1\r\n")
        s.sendall(frame("EXPIRE", "k", "x") + frame("GET", "missing"))
        expect(s, b"-ERR invalid expire time\r\n$-1\r\n")
        s.sendall(frame("SET", "temp", "") + frame("EXPIRE", "temp", 0)
                  + frame("GET", "temp") + frame("EXPIRE", "temp", 3))
        expect(s, b"+OK\r\n:1\r\n$-1\r\n:0\r\n")
        s.sendall(b"*1\r\n!1\r\n")
        expect(s, b"-ERR protocol error\r\n")
        assert s.recv(1) == b""
    with log.open("ab") as f:
        f.write(frame("SET", "partial", "x")[:-1])
    time.sleep(1.1)
    with running(port, log), connect(port) as s:
        for key in ("soon", "gone", "partial"):
            s.sendall(frame("GET", key))
            expect(s, b"$-1\r\n")
        s.sendall(frame("GET", "k") + frame("GET", "keep"))
        expect(s, b"$6\r\na\x00b\r\nc\r\n$3\r\nnew\r\n")
        s.sendall(frame("SET", "after", "repair"))
        expect(s, b"+OK\r\n")
    with running(port, log), connect(port) as s:
        s.sendall(frame("GET", "after"))
        expect(s, b"$6\r\nrepair\r\n")


def connections(port, count):
    with running(port, "-"), contextlib.ExitStack() as stack:
        clients = [stack.enter_context(connect(port)) for _ in range(count)]
        for s in clients:
            s.sendall(frame("PING"))
        for s in clients:
            expect(s, b"+PONG\r\n")
        print(f"{count:,} simultaneous connections each returned PONG")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--connections", type=int, default=0)
    parser.add_argument("--port", type=int, default=16379)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        check(options.port, pathlib.Path(directory) / "test.aof")
    print("Command, framing, expiry and restart checks passed")
    if options.connections > 0:
        connections(options.port, options.connections)
