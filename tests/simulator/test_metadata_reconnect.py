"""Run the real C++ transport against rejected and interrupted WebSocket sessions."""

import base64
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import threading


def read_exact(connection, count):
    result = bytearray()
    while len(result) < count:
        chunk = connection.recv(count - len(result))
        if not chunk:
            raise EOFError("Client closed before metadata request")
        result.extend(chunk)
    return result


def serve(listener, errors):
    try:
        # First reject the connection, then disconnect after a successful reply.
        for attempt in range(3):
            connection, _ = listener.accept()
            with connection:
                connection.settimeout(10)
                request = bytearray()
                while not request.endswith(b"\r\n\r\n"):
                    request.extend(read_exact(connection, 1))
                if attempt == 0:
                    connection.sendall(b"HTTP/1.1 503 Busy\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    continue
                headers = dict(line.split(":", 1) for line in request.decode().split("\r\n")[1:] if ":" in line)
                key = next(value.strip() for name, value in headers.items() if name.lower() == "sec-websocket-key")
                accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
                connection.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                   b"Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept + b"\r\n\r\n")
                opcode, length = read_exact(connection, 2)
                assert opcode == 0x81 and length & 0x80
                length &= 0x7f
                assert length < 126
                mask = read_exact(connection, 4)
                payload = read_exact(connection, length)
                message = json.loads(bytes(value ^ mask[i % 4] for i, value in enumerate(payload)))
                assert message == {"msg_id": 1}, message
                name = "connected" if attempt == 1 else "reconnected"
                payload = json.dumps({"msg_id": 1, "scenarios": [
                    {"name": name, "timestamp_start": 0, "timestamp_end": 2}
                ]}, separators=(",", ":")).encode()
                assert len(payload) < 126
                connection.sendall(bytes((0x81, len(payload))) + payload)
                # The first session receives an acknowledgement; the last waits
                # for client teardown. Neither needs timing-dependent sleeps.
                connection.recv(4096)
    except Exception as error:
        errors.append(error)


def main():
    executable = str(Path(sys.argv[1]).resolve())
    errors = []
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(15)
        worker = threading.Thread(target=serve, args=(listener, errors), daemon=True)
        worker.start()
        environment = dict(os.environ, DTCITY_TEST_WEBSOCKET_URL=f"ws://127.0.0.1:{listener.getsockname()[1]}/ws")
        result = subprocess.run([executable, "--no-skip", "--test-case=Scenario discovery survives*"],
                                env=environment, timeout=20)
        worker.join(timeout=2)
    if errors:
        raise errors[0]
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
