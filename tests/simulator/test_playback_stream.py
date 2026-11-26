"""Exercise the real playback facade with an isolated HTTP/WebSocket fixture."""

import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading


def read_exact(stream, count):
    data = stream.read(count)
    if len(data) != count:
        raise EOFError("Client closed")
    return data


def read_message(stream):
    opcode, length = read_exact(stream, 2)
    masked = length & 0x80
    length &= 0x7f
    if length == 126:
        length = struct.unpack("!H", read_exact(stream, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", read_exact(stream, 8))[0]
    mask = read_exact(stream, 4) if masked else bytes(4)
    payload = read_exact(stream, length)
    if opcode & 0x0f == 8:
        return None
    assert opcode == 0x81
    decoded = bytes(value ^ mask[i % 4] for i, value in enumerate(payload))
    assert decoded.startswith(b"{"), (opcode, length, masked, decoded)
    return json.loads(decoded)


def send_message(stream, message):
    data = json.dumps(message, separators=(",", ":")).encode()
    prefix = bytes((0x81, len(data))) if len(data) < 126 else b"\x81\x7e" + struct.pack("!H", len(data))
    stream.write(prefix + data)
    stream.flush()


class PlaybackFixture(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def do_GET(self):
        try:
            if self.path == "/scenarios/test/network":
                body = self.server.network_snapshot
                self.send_response(200)
                self.send_header("Content-Type", "application/vnd.dtcity.network+flatbuffers")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            assert self.path == "/ws"
            key = self.headers["Sec-WebSocket-Key"]
            accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
            self.send_response(101)
            self.send_header("Upgrade", "websocket")
            self.send_header("Connection", "Upgrade")
            self.send_header("Sec-WebSocket-Accept", accept)
            self.end_headers()
            self.connection.settimeout(15)
            while (message := read_message(self.rfile)) is not None:
                if message["msg_id"] == 1:
                    send_message(self.wfile, {"msg_id": 1, "scenarios": [
                        {"name": "test", "timestamp_start": 10, "timestamp_end": 12}]})
                    continue
                assert message["msg_id"] == 3
                index = len(self.server.requests)
                assert index < (5 if self.server.complete else 3), message
                assert message["playback"] == 10 + 0.5 * index, message
                assert message["period"] == 0.5
                assert message["network_revision"] == "f123abcd"
                assert message["replay_from_start"] == (index == 0)
                assert not self.server.requests or message["request_id"] > self.server.requests[-1]["request_id"]
                self.server.requests.append(message)
                types = (["entered link", None, "travelled", None, "vehicle leaves traffic"]
                         if self.server.complete else ["entered link", "personMoney", "unsupported"])
                event = {"event_id": index + 1, "time": message["playback"],
                         "event_type": types[index],
                         "vehicle_id": "a", "person_id": None, "link_id": "road",
                         "relative_position": None, "freeflow_speed": 10}
                if event["event_type"] == "travelled":
                    event.update(vehicle_id=None, person_id="person", link_id=None, freeflow_speed=None)
                reply = {"msg_id": 4, "scenario": "test", "network_revision": "f123abcd",
                         "request_id": message["request_id"], "replay_from_start": index == 0,
                         "stream": [event] if types[index] else []}
                if index == 0:
                    # An old reply must not reach replay or advance coverage.
                    stale = dict(reply, request_id=0, stream=[dict(event, event_type="stale")])
                    send_message(self.wfile, stale)
                send_message(self.wfile, reply)
        except (EOFError, ConnectionResetError, BrokenPipeError):
            pass
        except Exception as error:
            self.server.errors.append(error)


def run_case(executable, complete, network_snapshot):
    with ThreadingHTTPServer(("127.0.0.1", 0), PlaybackFixture) as server:
        server.complete = complete
        server.network_snapshot = network_snapshot
        server.requests = []
        server.errors = []
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            environment = dict(os.environ, DTCITY_TEST_PLAYBACK_URL=f"http://127.0.0.1:{server.server_port}")
            test_case = "Playback facade advances*" if complete else "Playback facade consumes*"
            result = subprocess.run([executable, "--no-skip", f"--test-case={test_case}"],
                                    env=environment, timeout=20)
        finally:
            server.shutdown()
            worker.join()
        if server.errors:
            raise server.errors[0]
        assert len(server.requests) == (5 if complete else 3), server.requests
        return result.returncode


def main():
    executable = str(Path(sys.argv[1]).resolve())
    # Use the C++ schema builder so this fixture needs no Python FlatBuffers package.
    with tempfile.TemporaryDirectory(prefix="dtcity-playback-") as directory:
        network_file = Path(directory) / "network.dtnw"
        environment = dict(os.environ, DTCITY_TEST_NETWORK_FIXTURE=str(network_file))
        result = subprocess.run([executable, "--no-skip", "--test-case=Export playback network fixture"],
                                env=environment, timeout=20)
        if result.returncode:
            return result.returncode
        network_snapshot = network_file.read_bytes()
        return run_case(executable, False, network_snapshot) or run_case(executable, True, network_snapshot)


if __name__ == "__main__":
    sys.exit(main())
