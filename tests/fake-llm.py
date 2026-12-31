#!/usr/bin/env python3
"""A stand-in for ardai-llm's llama-server (router mode): /models and a streamed
/v1/chat/completions. usage: fake-llm.py PORT MODE LOG, MODE answer | handoff | unloaded"""
import json, sys, time
from http.server import BaseHTTPRequestHandler, HTTPServer

port, mode, log = int(sys.argv[1]), sys.argv[2], sys.argv[3]


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        st = "unloaded" if mode == "unloaded" else "loaded"
        body = json.dumps({"data": [{"id": "qwen4-heretic", "status": {"value": st}}]})
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(body.encode())

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        req = self.rfile.read(n).decode()
        with open(log, "a") as f:
            f.write(req + "\n")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        pieces = ["[[ar", "dai]]"] if mode == "handoff" else ["Ankara ", "Türkiye'nin ", "başkenti."]
        for p in pieces:
            d = {"choices": [{"delta": {"content": p}}]}
            self.wfile.write(("data: " + json.dumps(d) + "\n\n").encode())
            self.wfile.flush()
            time.sleep(0.02)
        self.wfile.write(b"data: [DONE]\n\n")


HTTPServer(("127.0.0.1", port), H).serve_forever()
