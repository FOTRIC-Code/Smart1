import http.client
import http.server
import json
import os
import socket
import struct
import subprocess
import sys
import threading
import time


def scenario(number, condition):
    if not condition:
        raise AssertionError(f"scenario {number} failed")


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def fixed_text(text, size):
    raw = text.encode()
    return raw[:size] + b"\0" * (size - min(len(raw), size))


def alarm_frame(alarm_id=77):
    timestamp = 1710000000000000
    message = b"high temp"
    info = (
        struct.pack("<Q", timestamp)
        + fixed_text("192.168.1.10", 64)
        + struct.pack("<HI", 80, 101)
        + struct.pack("<ff", 85.25, 80.0)
        + struct.pack("<I", len(message))
        + message
    )
    body = (
        struct.pack("<I", 3)
        + fixed_text("SN1", 64)
        + fixed_text("Cube", 128)
        + struct.pack("<H", 80)
        + fixed_text("192.168.1.10", 128)
        + struct.pack("<I", len(info))
        + info
        + struct.pack("<I", alarm_id)
    )
    payload = (
        b"\x80\x60"
        + struct.pack(">HI", 7, (timestamp // 1000) & 0xFFFFFFFF)
        + struct.pack("<HHIQ", 2, 0, len(body), timestamp)
        + body
    )
    return b"\x24\x00\x00\x00" + struct.pack(">I", len(payload)) + payload


class AlarmServer:
    def __init__(self, port):
        self.port = port
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", port))
        self.listener.listen(1)
        self.listener.settimeout(0.2)
        self.stopping = threading.Event()
        self.connection = None
        self.thread = threading.Thread(target=self.run, daemon=True)

    def start(self):
        self.thread.start()

    def run(self):
        try:
            for attempt in range(2):
                while not self.stopping.is_set():
                    try:
                        connection, _ = self.listener.accept()
                        break
                    except socket.timeout:
                        continue
                else:
                    return
                self.connection = connection
                connection.settimeout(1)
                request = b""
                while b"\r\n\r\n" not in request:
                    chunk = connection.recv(4096)
                    if not chunk:
                        return
                    request += chunk
                if b"GET /session?role=alarm" not in request:
                    return
                connection.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n")
                frame = alarm_frame(77 + attempt)
                connection.sendall(frame[:20])
                time.sleep(0.05)
                connection.sendall(frame[20:])
                if attempt == 0:
                    time.sleep(0.1)
                    connection.close()
                    self.connection = None
                    continue
                while not self.stopping.is_set():
                    time.sleep(0.05)
        except OSError:
            pass
        finally:
            if self.connection is not None:
                self.connection.close()

    def stop(self):
        self.stopping.set()
        self.listener.close()
        if self.connection is not None:
            try:
                self.connection.close()
            except OSError:
                pass
        self.thread.join(timeout=2)


class Backend(http.server.BaseHTTPRequestHandler):
    seen = []

    def do_PUT(self):
        self._write_request()

    def do_POST(self):
        self._write_request()

    def _write_request(self):
        length = int(self.headers.get("Content-Length", "0"))
        request_body = self.rfile.read(length).decode()
        type(self).seen.append((self.command, self.path, request_body))
        self._success()

    def _success(self):
        body = json.dumps({"code": 0, "message": "OK", "data": {}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/system/device_info":
            payload = {"code": 0, "message": "OK", "data": {"id": "cube", "firmware": "test"}}
        elif self.path == "/streaming/channels/999/status":
            payload = {"code": -4, "message": "bad stream", "data": None}
        elif self.path == "/system/status":
            time.sleep(0.8)
            payload = {"code": 0, "message": "OK", "data": {"network": "ready"}}
        else:
            payload = {"code": -4, "message": "not found", "data": None}
        body = json.dumps(payload).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def request(port, method, params, modern=True, name=None, request_method="POST", authorized=True):
    body = {"jsonrpc": "2.0", "id": 1, "method": method, "params": params}
    headers = {"Host": f"127.0.0.1:{port}", "Content-Type": "application/json"}
    if authorized:
        headers["Authorization"] = "Bearer test-secret"
    if modern:
        headers["MCP-Protocol-Version"] = "2026-07-28"
        headers["Mcp-Method"] = method
        if name is not None:
            headers["Mcp-Name"] = name
    else:
        headers["MCP-Protocol-Version"] = "2025-11-25"
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    connection.request(request_method, "/mcp", json.dumps(body), headers)
    response = connection.getresponse()
    payload = response.read()
    result = (response.status, dict(response.getheaders()), json.loads(payload) if payload else None)
    connection.close()
    return result


def modern_meta(extra=None):
    params = {"_meta": {
        "io.modelcontextprotocol/protocolVersion": "2026-07-28",
        "io.modelcontextprotocol/clientCapabilities": {},
    }}
    if extra:
        params.update(extra)
    return params


def main():
    executable = os.path.abspath(sys.argv[1])
    backend_port = free_port()
    mcp_port = free_port()
    alarm_port = free_port()
    backend = http.server.ThreadingHTTPServer(("127.0.0.1", backend_port), Backend)
    backend_thread = threading.Thread(target=backend.serve_forever, daemon=True)
    backend_thread.start()
    alarm_server = AlarmServer(alarm_port)
    alarm_server.start()
    env = os.environ.copy()
    env.update({
        "NET_APP_MCP_HOST": "127.0.0.1",
        "NET_APP_MCP_PORT": str(mcp_port),
        "NET_APP_MCP_RTP_PORT": str(alarm_port),
        "NET_APP_MCP_BASE_URL": f"http://127.0.0.1:{backend_port}",
        "NET_APP_MCP_TOKEN": "test-secret",
    })
    process = subprocess.Popen([executable], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        for _ in range(100):
            if process.poll() is not None:
                raise AssertionError(process.stdout.read().decode(errors="replace"))
            try:
                status, _, _ = request(mcp_port, "server/discover", modern_meta())
                if status == 200:
                    break
            except (OSError, ValueError):
                time.sleep(0.05)
        else:
            raise AssertionError("MCP listener did not start")

        status, headers, payload = request(mcp_port, "server/discover", modern_meta())
        scenario(101, status == 200 and payload["result"]["resultType"] == "complete")
        scenario(102, payload["result"]["supportedVersions"] == ["2026-07-28", "2025-11-25"])
        scenario(103, "io.modelcontextprotocol/serverInfo" in payload["result"]["_meta"])
        scenario(104, "Mcp-Session-Id" not in headers)

        status, _, payload = request(mcp_port, "initialize", {
            "protocolVersion": "2024-11-05", "capabilities": {}
        }, modern=False)
        scenario(105, status == 200 and payload["result"]["protocolVersion"] == "2025-11-25")
        scenario(106, "resultType" not in payload["result"])

        status, _, payload = request(mcp_port, "tools/call", modern_meta({
            "name": "net_app_device_info", "arguments": {}
        }), name="net_app_device_info")
        scenario(107, status == 200 and payload["result"]["isError"] is False)
        scenario(108, payload["result"]["structuredContent"]["data"]["id"] == "cube")

        status, _, payload = request(mcp_port, "tools/list", modern_meta())
        scenario(125, status == 200 and len(payload["result"]["tools"]) == 66)

        status, _, payload = request(mcp_port, "tools/call", modern_meta({
            "name": "net_app_set_thermal_params", "arguments": {"value": {"emissivity": 0.95}}
        }), name="net_app_set_thermal_params")
        scenario(126, status == 200 and payload["result"]["isError"] is False)
        scenario(127, ("PUT", "/thermal/thermal_params", '{"emissivity":0.95}') in Backend.seen)

        status, _, payload = request(mcp_port, "tools/call", modern_meta({
            "name": "net_app_test_ftp", "arguments": {"value": {"ip": "127.0.0.1"}}
        }), name="net_app_test_ftp")
        scenario(128, status == 200 and payload["result"]["isError"] is False)
        scenario(129, ("POST", "/system/ftp/test", '{"ip":"127.0.0.1"}') in Backend.seen)

        status, _, payload = request(mcp_port, "tools/call", modern_meta({
            "name": "net_app_get_streaming_channel_status", "arguments": {"stream_id": 999}
        }), name="net_app_get_streaming_channel_status")
        scenario(109, payload["result"]["isError"] is True)
        scenario(110, payload["result"]["structuredContent"]["error"]["code"] == -4)

        status, _, payload = request(mcp_port, "resources/read", modern_meta({
            "uri": "net_app://missing"
        }), name="net_app://missing")
        scenario(111, status == 200 and payload["error"]["code"] == -32602)

        status, _, _ = request(mcp_port, "ping", {}, modern=False, request_method="GET")
        scenario(112, status == 405)

        status, headers, _ = request(mcp_port, "ping", {}, modern=False, authorized=False)
        scenario(113, status == 401)
        scenario(114, headers.get("WWW-Authenticate") == 'Bearer realm="net_app_mcp"')

        slow_result = {}

        def slow_backend_call():
            slow_result["response"] = request(
                mcp_port, "tools/call", modern_meta({
                    "name": "net_app_get_system_status", "arguments": {}
                }), name="net_app_get_system_status")

        slow_thread = threading.Thread(target=slow_backend_call)
        slow_thread.start()
        time.sleep(0.1)
        started = time.monotonic()
        status, _, payload = request(mcp_port, "tools/call", modern_meta({
            "name": "net_app_status", "arguments": {}
        }), name="net_app_status")
        elapsed = time.monotonic() - started
        scenario(115, status == 200 and payload["result"]["isError"] is False)
        scenario(116, elapsed < 0.5)
        slow_thread.join(timeout=3)
        scenario(117, not slow_thread.is_alive())
        scenario(118, slow_result["response"][0] == 200)
        scenario(119, slow_result["response"][2]["result"]["isError"] is False)

        alarm_payload = None
        for _ in range(80):
            status, _, alarm_payload = request(mcp_port, "tools/call", modern_meta({
                "name": "net_app_alarm_events",
                "arguments": {"after_event_id": 0, "limit": 10}
            }), name="net_app_alarm_events")
            alarm_events = alarm_payload["result"]["structuredContent"]["events"]
            if len(alarm_events) >= 2:
                break
            time.sleep(0.05)
        else:
            alarm_events = []
        if status != 200 or len(alarm_events) != 2:
            print(json.dumps(alarm_payload, indent=2), file=sys.stderr)
        scenario(120, status == 200 and len(alarm_events) == 2)
        scenario(121, alarm_events[0]["alarm_id"] == 77 and
            alarm_events[1]["alarm_id"] == 78 and
            alarm_events[1]["type"] == 3 and
            alarm_events[1]["message"] == "high temp")
        scenario(122, alarm_payload["result"]["structuredContent"]["next_cursor"] == 2)
        scenario(123, alarm_payload["result"]["structuredContent"]["stream"]["received"] == 2)
        scenario(124, alarm_payload["result"]["structuredContent"]["stream"]["reconnects"] >= 1)
        print("http integration scenarios passed")
    finally:
        process.terminate()
        try:
            process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
        alarm_server.stop()
        backend.shutdown()
        backend.server_close()
        backend_thread.join(timeout=2)


if __name__ == "__main__":
    main()
