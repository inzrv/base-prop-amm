"""A local stand-in for the Binance bookTicker stream."""

import base64
import hashlib
import json
import socket
import struct
import threading


class QuoteFeed:
    """One local WebSocket connection, sending deterministic bookTicker messages."""

    def __init__(self, timeout, symbol="ETHUSDT"):
        self.symbol = symbol
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.timeout = timeout
        self.connected = threading.Event()
        self.stopped = threading.Event()
        self.connection = None
        self.error = None
        self.thread = threading.Thread(target=self.serve, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def serve(self):
        try:
            while not self.stopped.is_set():
                try:
                    connection, _ = self.listener.accept()
                    break
                except socket.timeout:
                    continue
            else:
                return
            with connection:
                self.connection = connection
                connection.settimeout(self.timeout)
                request = b""
                while b"\r\n\r\n" not in request:
                    chunk = connection.recv(4096)
                    if not chunk or len(request) + len(chunk) > 16384:
                        raise RuntimeError("Invalid quote feed handshake")
                    request += chunk
                headers = dict(line.split(":", 1) for line in request.decode("ascii").split("\r\n")[1:]
                               if ":" in line)
                headers = {key.lower(): value.strip() for key, value in headers.items()}
                accept = base64.b64encode(hashlib.sha1(
                    (headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()
                ).digest()).decode()
                connection.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                    "Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept +
                                    "\r\n\r\n").encode())
                self.connected.set()
                # The scenario stays shorter than the configured idle timeout. No
                # application messages are expected from this receive-only client.
                connection.settimeout(0.2)
                while not self.stopped.is_set():
                    try:
                        if not connection.recv(4096):
                            break
                    except socket.timeout:
                        continue
        except Exception as error:
            if not self.stopped.is_set():
                self.error = error
        finally:
            self.connected.set()

    def send(self, update, bid, ask):
        if not self.connected.wait(self.timeout) or self.error or self.connection is None:
            raise RuntimeError(f"Quote feed did not connect: {self.error}")
        payload = json.dumps({"u": update, "s": self.symbol, "b": bid, "B": "1",
                              "a": ask, "A": "1"}, separators=(",", ":")).encode()
        header = bytes([0x81, len(payload)]) if len(payload) < 126 else b"\x81\x7e" + struct.pack(
            "!H", len(payload))
        self.connection.sendall(header + payload)

    def __exit__(self, *_):
        self.stopped.set()
        if self.connection is not None:
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        self.listener.close()
        self.thread.join(timeout=self.timeout)
        if self.thread.is_alive():
            raise RuntimeError("Quote feed did not stop")
