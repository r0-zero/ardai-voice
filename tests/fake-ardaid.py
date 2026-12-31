#!/usr/bin/env python3
"""A stand-in for ardaid's socket: answers each ask with a streamed answer.

usage: fake-ardaid.py SOCKET LOG [MODE]
MODE: answer (default) | busy (first ask is busy, the retry with conv 0 answers)
      | approval (asks for an approval, then answers)
Every request line is appended to LOG as received.
"""
import json, os, socket, sys, time

path, log = sys.argv[1], sys.argv[2]
mode = sys.argv[3] if len(sys.argv) > 3 else "answer"
try:
    os.unlink(path)
except FileNotFoundError:
    pass
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(4)
req = 0
answered_busy = False


def send(c, o):
    c.sendall((json.dumps(o, ensure_ascii=False) + "\n").encode())


def event(c, t, r, data):
    send(c, {"type": t, "req": r, "ts": int(time.time() * 1000), "data": data})


while True:
    c, _ = srv.accept()
    f = c.makefile("r", encoding="utf-8")
    for line in f:
        with open(log, "a") as lf:
            lf.write(line)
        m = json.loads(line)
        if m.get("op") == "stop":
            send(c, {"type": "ok"})
            continue
        if m.get("op") != "ask":
            send(c, {"type": "error", "msg": "unknown op"})
            continue
        if mode == "busy" and not answered_busy and m.get("conv") != 0:
            answered_busy = True
            send(c, {"type": "busy", "msg": "this conversation is still answering"})
            continue
        req += 1
        send(c, {"type": "accepted", "req": req, "conv": 1})
        if mode == "approval":
            event(c, "approval", req, {"id": 7, "kind": "sudo", "title": "pacman -Syu"})
        for piece in ["Disk ", "yüzde ", "kırk ", "dolu. ", "Başka bir ", "şey yok."]:
            event(c, "text", req, {"t": piece})
            time.sleep(0.02)
        event(c, "done", req, {})
    c.close()
