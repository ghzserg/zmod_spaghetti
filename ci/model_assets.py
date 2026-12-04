# (C) 2026 ghzserg https://github.com/ghzserg/zmod
# SPDX-License-Identifier: AGPL-3.0-only
"""Загрузка зафиксированных весов и лицензий."""
import hashlib
from pathlib import Path
import urllib.request

REV = dict(line.split("=", 1) for line in
           (Path(__file__).with_name("versions.sh")).read_text().splitlines()
           if "=" in line and not line.startswith("#"))["PRINTGUARD_SHA"]
BASE = f"https://raw.githubusercontent.com/oliverbravery/PrintGuard/{REV}/"
ASSETS = {
    "model.onnx": ("models/standard/model.onnx", "c91b4ac86eb47829ce6e444518ea5e18db1990a4"),
    "metadata.json": ("models/standard/metadata.json", "e5047491c3bc0001fe60481df4ada87a9c70ea09"),
    "LICENSE.md": ("models/LICENSE.md", "b18f353ba5356ae6e018b3ca1e0798e88f05b326"),
    "AGPL-3.0.txt": ("models/AGPL-3.0.txt", "be3f7b28e564e7dd05eaf59d64adba1a4065ac0e"),
}


def blob_sha(data):
    return hashlib.sha1(f"blob {len(data)}\0".encode() + data).hexdigest()


def asset(directory, name):
    source, expected = ASSETS[name]
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / name
    if path.exists():
        data = path.read_bytes()
    else:
        with urllib.request.urlopen(BASE + source, timeout=120) as response:
            data = response.read()
    if blob_sha(data) != expected:
        raise ValueError(f"Контрольная сумма не совпала: {source}")
    if not path.exists():
        path.write_bytes(data)
    return path
