#!/usr/bin/env python3
# (C) 2026 ghzserg https://github.com/ghzserg/zmod
# SPDX-License-Identifier: AGPL-3.0-only
"""Сравнение FP32 NCNN с оригинальным ONNX на тензорах и JPEG."""
import re
import sys
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import subprocess
import tempfile
from pathlib import Path
import urllib.request

import numpy as np
from PIL import Image
from standard_reference import Standard, BASE, blob_sha

MODELS = Path("models")
BENCH = "build/bench-host/spaghetti-bench"
SNAPSHOT = "build/bench-host/spaghetti-snapshot"
MONITOR = "build/bench-host/spaghetti-standard"
DETECTOR = sys.argv[1] if len(sys.argv) > 1 else "standard"
assert DETECTOR in ("standard", "light")
LIGHT = ["--light"] if DETECTOR == "light" else []
SELECT = ["--light", "1"] if LIGHT else []
WEIGHTS = [str(MODELS / f"{DETECTOR}.param"), str(MODELS / f"{DETECTOR}.bin")]


def score(command, field):
    output = subprocess.check_output(command, text=True)
    match = re.search(r"\b" + field + r"=(\d+\.\d+)", output)
    if not match:
        raise ValueError(output)
    return float(match[1])


def compare(expected, actual, tolerance, name):
    delta = abs(expected - actual)
    print(f"{name}: onnx={expected:.9f} ncnn={actual:.9f} delta={delta:.9f}", flush=True)
    if delta > tolerance or (expected >= .75) != (actual >= .75):
        raise ValueError(f"Расхождение {name}")


def check_print_state(directory):
    # Локальный Moonraker и камера: фиксируем состояние в момент каждого запроса.
    image = (directory / "healthy.jpg").read_bytes()
    state = {"value": "standby", "extruders": 4}
    scripts = []
    requests = []

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            current = state["value"]
            if self.path.startswith("/printer/objects/query"):
                requests.append(("status", current))
                if current == "offline":
                    self.send_error(503)
                    return
                if current == "malformed":
                    data = b'{"error":{"state":"printing"}}'
                else:
                    # Оба порядка полей допустимы.
                    payload = {"status": {"print_stats": {"state": current}}, "eventtime": 12.5}
                    if current == "printing":
                        payload = {"eventtime": 12.5, "status": payload["status"]}
                    data = json.dumps({"result": payload}).encode()
            elif self.path == "/printer/objects/list":
                requests.append(("objects", current))
                names = ["extruder"] + [f"extruder{i}" for i in range(1, state["extruders"])]
                data = json.dumps({"result": {"objects": names + ["extruder_stepper test", "heater_bed"]}}).encode()
            else:
                requests.append(("camera", current))
                data = image
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_POST(self):
            assert self.path == "/printer/gcode/script"
            script = json.loads(self.rfile.read(int(self.headers["Content-Length"])))["script"]
            scripts.append((state["value"], script))
            data = b'{"result":"ok"}'
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    base = f"http://127.0.0.1:{server.server_port}"
    logfile = directory / "state.log"
    config = directory / "spaghetti.conf"
    config.write_text(f"""# {DETECTOR}
enable = 1
{'light = 1' if LIGHT else '# light omitted: Standard default'}
pg-dir = {MODELS}
camera = {base}/camera
moonraker = {base}/printer/objects/query?print_stats=state
interval = 0.2
threshold = 0
consecutive = 3
service-log = {logfile}
save-dir = {directory / "state-alerts"}
gcode = _SPAGHETTI_DETECTED
""")
    enabled_config = config.read_text()
    state["value"] = "printing"
    config.write_text(enabled_config.replace("enable = 1", "enable = 0"))
    assert subprocess.run([MONITOR, "--check-config", str(config)]).returncode == 3
    subprocess.run([MONITOR, "--config", str(config)], check=True, timeout=5)
    subprocess.run([MONITOR, "start", str(config)], check=True, timeout=5)
    assert not requests and not scripts and not logfile.exists()
    assert not Path(str(config) + ".pid").exists()
    config.write_text(enabled_config.replace("enable = 1\n", ""))
    subprocess.run([MONITOR, "--check-config", str(config)], check=True)
    state["value"] = "standby"
    config.write_text(enabled_config)
    subprocess.run([MONITOR, "--check-config", str(config)], check=True)
    logfile.write_bytes(b"x" * (1024 * 1024))
    for i in range(1, 5):
        Path(f"{logfile}.{i}").write_text(str(i))
    with (directory / "startup.log").open("w") as log:
        proc = subprocess.Popen([MONITOR, "--config", str(config)],
                                stdout=log, stderr=subprocess.STDOUT)
        def until(predicate):
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline and proc.poll() is None:
                if predicate(logfile.read_text()):
                    return
                time.sleep(.02)
            raise AssertionError(logfile.read_text())

        try:
            until(lambda s: "event=waiting_for_print" in s)
            time.sleep(.5)
            assert not any(kind == "camera" for kind, _ in requests)
            assert "event=model_loaded" not in logfile.read_text()
            state["extruders"] = 2
            state["value"] = "printing"
            until(lambda s: "event=printer_unknown extruders=2" in s)
            assert not any(kind == "camera" for kind, _ in requests)
            state["extruders"] = 4
            until(lambda s: "event=gcode_sent" in s)
            assert "event=printer_detected extruders=4 printer=creator5" in logfile.read_text()
            state["value"] = "paused"
            until(lambda s: s.count("event=model_unloaded") == 1)
            count = sum(kind == "camera" for kind, _ in requests)
            for value in ("paused", "complete", "cancelled", "error", "offline", "malformed"):
                state["value"] = value
                until(lambda s: ("status", value) in requests)
                time.sleep(.25)
                assert sum(kind == "camera" for kind, _ in requests) == count
            state["extruders"] = 1
            state["value"] = "printing"
            until(lambda s: s.count("event=gcode_sent") == 2)
            assert "event=printer_detected extruders=1 printer=ad5x" in logfile.read_text()
            state["value"] = "complete"
            until(lambda s: s.count("event=model_unloaded") == 2)
        finally:
            proc.terminate()
            proc.wait(timeout=10)
            server.shutdown()
            server.server_close()
            worker.join(timeout=5)
    output = logfile.read_text()
    print(output)
    assert proc.returncode == 0
    startup = f"event=startup version={Path('VERSION').read_text().strip()}"
    assert output.count(startup) == 1
    assert output.index(startup) < output.index("event=waiting_for_print")
    assert output.count("event=model_loaded") == 2
    assert output.count(f"event=model_loaded detector={DETECTOR} ") == 2
    assert f"{startup} detector={DETECTOR}" in output
    assert scripts == [("printing", "_SPAGHETTI_DETECTED")] * 2
    assert output.count("event=moonraker_error") >= 1
    alerts = list((directory / "state-alerts").glob("*.jpg"))
    expected_frames = sorted(re.findall(r"frame=(\d+) max_risk=\S+ .* event=(?:suspicious|would_pause|alarm_active)\b", output))
    assert len(expected_frames) >= 6
    assert all(re.fullmatch(r"\d{8}-\d{6}-\d+-\d{6}\.jpg", f.name) for f in alerts)
    assert sorted(f.stem.rsplit("-", 1)[1] for f in alerts) == expected_frames
    assert all(f.read_bytes() == image for f in alerts)
    assert Path(f"{logfile}.1").stat().st_size == 1024 * 1024
    for i in range(2, 5):
        assert Path(f"{logfile}.{i}").read_text() == str(i - 1)
    assert len(list(directory.glob("state.log*"))) == 5
    # Штатный сервис: один процесс, restart/stop и выключение без запроса камеры.
    state["value"] = "standby"
    config.write_text(enabled_config)
    pidfile = Path(str(config) + ".pid")
    try:
        # Используем локальный JPEG/HTTP только в основном тесте выше; сервер
        # уже остановлен, демон должен безопасно ждать Moonraker.
        subprocess.run([MONITOR, "start", str(config)], check=True, timeout=5)
        pid = pidfile.read_text()
        subprocess.run([MONITOR, "start", str(config)], check=True, timeout=5)
        assert pidfile.read_text() == pid
        assert logfile.read_text().count(startup) == 2
        subprocess.run([MONITOR, "restart", str(config)], check=True, timeout=20)
        assert pidfile.read_text() != pid
        assert logfile.read_text().count(startup) == 3
        config.write_text(enabled_config.replace("enable = 1", "enable = 0"))
        subprocess.run([MONITOR, "restart", str(config)], check=True, timeout=20)
        assert logfile.read_text().count(startup) == 3
    finally:
        subprocess.run([MONITOR, "stop", str(config)], check=True, timeout=20)
    config.write_text("enable = 1\nprinter = creator5\ngcode =\n")
    subprocess.run([MONITOR, "--check-config", str(config)], check=True)
    for light in ("0", "1"):
        config.write_text(f"light = {light}\n")
        subprocess.run([MONITOR, "--check-config", str(config)], check=True)
    for invalid in ("threshold = 2\n", "enable = 2\n", "enable = 1\nenable = 0\n",
                    "light = 2\n", "light = true\n", "light = 0\nlight = 1\n"):
        config.write_text(invalid)
        assert subprocess.run([MONITOR, "--check-config", str(config)]).returncode == 2


def main():
    model = Standard(MODELS / DETECTOR, 1)
    rng = np.random.default_rng(42)
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        for name, sha in (
            ("healthy", "ddefa241848f5914729d2d31bdbf49218b814f6b"),
            ("defect", "c822569cbf52013f25235630aec4eb27dd7913ff"),
        ):
            with urllib.request.urlopen(BASE + f"web/screenshots/frames/{name}.jpg", timeout=60) as response:
                data = response.read()
            if blob_sha(data) != sha:
                raise ValueError("Контрольная сумма JPEG не совпала")
            (directory / f"{name}.jpg").write_bytes(data)
        # Проверяем также уменьшение с антиалиасингом и увеличение небольшого кадра.
        for name, shape in (("wide", (480, 960, 3)), ("small", (120, 171, 3))):
            Image.fromarray(rng.integers(0, 256, shape, dtype=np.uint8)).save(directory / f"{name}.jpg")
        for path in sorted(directory.glob("*.jpg")):
            with Image.open(path) as image:
                rgb = np.asarray(image.convert("RGB"))
            for name, region in (("full", None), ("ad5x", (8,12,88,78)), ("creator5", (16,12,64,56))):
                cropped = rgb if region is None else model.crop(rgb, region)
                for i, tile in enumerate(model.tiles(cropped)):
                    tensor = model.tensor(tile)
                    output = model.session.run(None, {model.input: tensor})[0]
                    expected = float(output.reshape(-1)[0])
                    tensor.tofile(directory / "tensor.f32")
                    actual = score([BENCH, *LIGHT, *WEIGHTS, "1", str(directory / "tensor.f32")], "risk")
                    compare(expected, actual, .001, f"{path.stem}/{name}/tensor{i}")
                expected = model.score(cropped)
                args = ["ad5x", str(path), "0,0,100,100"] if region is None else [name, str(path)]
                actual = score([SNAPSHOT, *LIGHT, *WEIGHTS, *args], "max_risk")
                # JPEG-декодеры Pillow и stb могут отличаться на несколько уровней RGB.
                compare(expected, actual, .02, f"{path.stem}/{name}/jpeg")
                if name == "ad5x":
                    arm_profile = score([SNAPSHOT, *LIGHT, *WEIGHTS, "ad5m", str(path)], "max_risk")
                    assert arm_profile == actual, "AD5M и AD5X должны использовать одинаковый ROI"
        video = directory / "test.mp4"
        subprocess.run(["ffmpeg", "-v", "error", "-loop", "1", "-i", str(directory / "healthy.jpg"),
                        "-frames:v", "5", "-vf", "scale=trunc(iw/2)*2:trunc(ih/2)*2",
                        "-c:v", "libx264", "-pix_fmt", "yuv420p", str(video)], check=True)
        output = subprocess.check_output([MONITOR, "ad5x", *SELECT, "--video", str(video), "--pg-dir", str(MODELS),
                                          "--threshold", "0", "--save-dir", str(directory / "alerts")], text=True)
        print(output)
        assert f"event=model_loaded detector={DETECTOR} " in output
        assert output.count("event=would_pause") == 1
        assert "frame=000003" in next(l for l in output.splitlines() if "event=would_pause" in l)
        alerts = list((directory / "alerts").glob("*.jpg"))
        assert sorted(f.stem.rsplit("-", 1)[1] for f in alerts) == [f"{i:06d}" for i in range(1, 6)]
        # Не допускаем тихий переход на другую модель при отсутствии выбранных весов.
        missing = directory / "missing-model"
        missing.mkdir()
        other = "standard" if LIGHT else "light"
        for suffix in ("param", "bin"):
            (missing / f"{other}.{suffix}").symlink_to((MODELS / f"{other}.{suffix}").resolve())
        failed = subprocess.run([MONITOR, "ad5x", *SELECT, "--video", str(video),
                                 "--pg-dir", str(missing)], capture_output=True, text=True, timeout=10)
        assert failed.returncode == 1 and f"{DETECTOR}.param" in failed.stderr
        assert "event=model_loaded" not in failed.stdout
        check_print_state(directory)


if __name__ == "__main__":
    main()
