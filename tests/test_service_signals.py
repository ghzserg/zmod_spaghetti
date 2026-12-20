#!/usr/bin/env python3
"""Проверка реального сервиса с имитацией Moonraker."""
import fcntl
import http.server
import json
import pathlib
import subprocess
import sys
import tempfile
import threading
import time

binary = str(pathlib.Path(sys.argv[1]).resolve())
state = "printing"
models = pathlib.Path(__file__).resolve().parents[1] / "models"
captures = 0

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        global captures
        if self.path.startswith("/camera"):
            captures += 1
            self.send_error(503)
            return
        if state == "offline":
            self.send_error(503)
            return
        body = json.dumps({"result": {"eventtime": 1.0,
                          "status": {"print_stats": {"state": state}}}}).encode()
        if self.path == "/printer/objects/list":
            body = json.dumps({"result": {"objects": ["extruder"]}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

with tempfile.TemporaryDirectory() as directory:
    root = pathlib.Path(directory)
    config = root / "spaghetti.conf"
    log = root / "service.log"
    pidfile = pathlib.Path(str(config) + ".pid")
    base = (f"moonraker = http://127.0.0.1:{server.server_port}/printer/objects/query?print_stats=state\n"
            f"pg-dir = {models}\ncamera = http://127.0.0.1:{server.server_port}/camera\n"
            f"service-log = {log}\nsave-dir = {root / 'alerts'}\ninterval = 0.1\n")

    def command(name):
        subprocess.run([binary, name, str(config)], check=True, timeout=20)

    def wait(event, offset=0):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if log.exists() and event in log.read_text()[offset:]:
                return
            time.sleep(0.05)
        raise AssertionError(f"Missing {event}: {log.read_text() if log.exists() else ''}")

    config.write_text(base + "enable = 1\n")
    try:
        command("start")
        wait("event=model_loaded")
        wait("event=capture_error")
        pid = pidfile.read_text()
        command("ignore")
        wait("event=print_ignored")
        wait("event=model_unloaded")
        before = captures
        state = "paused"
        wait("event=printing_paused")
        state = "offline"
        wait("event=moonraker_error")
        offset = len(log.read_text())
        config.write_text(base + "enable = 1\nthreshold = 0.8\n")
        command("reload")
        wait("event=config_reloaded enabled=1", offset)
        assert pidfile.read_text() == pid
        offset = len(log.read_text())
        config.write_text(base + "enable = invalid\n")
        command("reload")
        wait("event=config_reload_error", offset)
        assert pidfile.read_text() == pid
        state = "paused"
        wait("event=printing_paused", offset)
        offset = len(log.read_text())
        config.write_text(base + "enable = 1\n")
        command("reload")
        wait("event=config_reloaded enabled=1", offset)
        state = "printing"
        wait("event=printing_started", offset)
        time.sleep(0.5)
        assert log.read_text().count("event=model_loaded") == 1
        assert captures == before
        assert pidfile.read_text() == pid
        state = "complete"
        wait("event=waiting_for_print", offset)
        # Следующая печать снова загружает модель и захватывает кадры.
        offset = len(log.read_text())
        state = "printing"
        wait("event=model_loaded", offset)
        wait("event=capture_error", offset)
        assert captures > before
        offset = len(log.read_text())
        config.write_text(base + "enable = 0\n")
        command("reload")
        wait("event=config_reloaded enabled=0", offset)
        deadline = time.monotonic() + 15
        with pidfile.open() as lock:
            while True:
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    break
                except BlockingIOError:
                    assert time.monotonic() < deadline
                    time.sleep(0.05)
        before = captures
        command("reload")
        time.sleep(0.3)
        assert captures == before
        offset = len(log.read_text())
        config.write_text(base + "enable = 1\n")
        command("reload")
        wait("event=model_loaded", offset)
        wait("event=capture_error", offset)
        assert pidfile.read_text() != pid
    finally:
        command("stop")
        server.shutdown()
print("Service signal regression passed")
