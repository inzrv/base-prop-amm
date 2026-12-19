"""A single local WebSocket connection for deterministic bookTicker messages."""

import base64
import hashlib
from http.client import parse_headers
import json
import socket


class QuoteFeed:
    def __init__(self, timeout, symbol):
        self.symbol = symbol
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(timeout)
        self.port = self.listener.getsockname()[1]
        self.connection = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.connection is not None:
            self.connection.close()
        self.listener.close()

    def connect(self):
        self.connection, _ = self.listener.accept()
        self.connection.settimeout(self.listener.gettimeout())
        with self.connection.makefile("rb") as request:
            line = request.readline(4096).decode("ascii").strip()
            if line != f"GET /ws/{self.symbol.lower()}@bookTicker HTTP/1.1":
                raise RuntimeError(f"Unexpected Binance request: {line}")
            headers = parse_headers(request)
        key = headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        accept = base64.b64encode(hashlib.sha1(key.encode()).digest()).decode()
        self.connection.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                 "Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept +
                                 "\r\n\r\n").encode())

    def send(self, update, midpoint):
        # The listener queues the connection while MM establishes its Base subscription.
        if self.connection is None:
            self.connect()
        payload = json.dumps({"u": update, "s": self.symbol, "b": str(midpoint - 1), "B": "1",
                              "a": str(midpoint + 1), "A": "1"}, separators=(",", ":")).encode()
        if len(payload) >= 126:
            raise ValueError("The test feed only sends short WebSocket frames")
        self.connection.sendall(bytes([0x81, len(payload)]) + payload)
