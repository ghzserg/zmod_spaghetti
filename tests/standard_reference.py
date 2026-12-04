# (C) 2026 ghzserg https://github.com/ghzserg/zmod
# SPDX-License-Identifier: AGPL-3.0-only
"""Эталон ONNX на основе метаданных и реализации Z-Mod, без GPL-кода PrintGuard."""
import json
import math
import sys
from pathlib import Path

import numpy as np
import onnxruntime as ort
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "ci"))
from model_assets import asset, blob_sha

# Контрольные JPEG исходного набора.
BASE = "https://raw.githubusercontent.com/oliverbravery/PrintGuard/b45ff6096e994936a72129e05b851bd18635758c/"


class Standard:
    def __init__(self, directory, threads):
        metadata = json.loads(asset(directory, "metadata.json").read_text())
        size = {"standard": 224, "light": 256}[directory.name]
        if metadata["output"] != "probability" or metadata["input"]["shape"] != [1, 3, size, size]:
            raise ValueError("Неожиданный формат модели")
        config = metadata["preprocessing"]
        self.resize = config["resize_shortest_edge_px"]
        self.size = config["center_crop_px"]
        self.mean = np.asarray(config["normalise_mean"], dtype=np.float32)
        self.std = np.asarray(config["normalise_std"], dtype=np.float32)
        opts = ort.SessionOptions()
        opts.intra_op_num_threads = threads
        opts.inter_op_num_threads = 1
        self.session = ort.InferenceSession(str(asset(directory, "model.onnx")),
                                           sess_options=opts, providers=["CPUExecutionProvider"])
        self.input = self.session.get_inputs()[0].name

    @staticmethod
    def crop(rgb, region):
        h, w = rgb.shape[:2]
        x, y, width, height = region
        left = min(w - 1, int(x * w / 100))
        top = min(h - 1, int(y * h / 100))
        right = max(left + 1, min(w, int((x + width) * w / 100)))
        bottom = max(top + 1, min(h, int((y + height) * h / 100)))
        return rgb[top:bottom, left:right]

    @staticmethod
    def tiles(rgb):
        h, w = rgb.shape[:2]
        side = min(w, h)
        long = max(w, h)
        span = min(long, 4 * side)
        margin = (long - span) // 2
        count = 1 if span <= 1.2 * side else max(2, math.ceil((span / side - .2) / .8))
        for i in range(count):
            pos = margin + ((span - side) // 2 if count == 1
                            else round(i * ((span - side) / (count - 1))))
            yield rgb[:, pos:pos + side] if w >= h else rgb[pos:pos + side, :]

    def tensor(self, tile):
        image = Image.fromarray(tile).resize((self.resize, self.resize), Image.Resampling.BILINEAR)
        offset = round((self.resize - self.size) / 2)
        image = image.crop((offset, offset, offset + self.size, offset + self.size))
        rgb = np.asarray(image, dtype=np.float32) / np.float32(255)
        return np.ascontiguousarray(((rgb - self.mean) / self.std).transpose(2, 0, 1)[None])

    def score(self, rgb):
        scores = []
        for tile in self.tiles(rgb):
            output = self.session.run(None, {self.input: self.tensor(tile)})[0]
            if output.size != 1 or not 0 <= float(output.reshape(-1)[0]) <= 1:
                raise ValueError("Некорректная вероятность ONNX")
            scores.append(float(output.reshape(-1)[0]))
        return max(scores)
