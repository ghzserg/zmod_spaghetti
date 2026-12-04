# Сборка / Build

Среда / Environment: Debian 13.
Точные версии NCNN и PrintGuard / pinned versions: [ci/versions.sh](ci/versions.sh).
SDK: [Z-Mod SDK release](https://github.com/ghzserg/FF/releases/tag/R).
Контрольные суммы SDK проверяются в CI / SDK hashes are checked by CI.

```sh
apt-get update
apt-get install -y --no-install-recommends ca-certificates curl git make cmake gcc g++ binutils pkg-config protobuf-compiler libprotobuf-dev python3 python3-venv tar gzip zip unzip file ffmpeg
bash ci/build-host.sh
bash ci/build.sh /path/to/mipsel-zmod-ad5x.tar.gz mips
bash ci/build.sh /path/to/arm-zmod-ad5m.tar.gz arm
```

Сначала проверяются ONNX/NCNN обеих моделей и поведение сервиса на x86, затем собираются
два установочных ZIP. Независимый эталон ONNX использует метаданные и
не импортирует GPL-код PrintGuard. В релизе сохраняются NCNN FP32, имена ZIP,
release_info.json и путь /srv/spaghetti.

First run ONNX/NCNN and service regression tests for both models on x86, then build both
printer ZIPs. The independent ONNX reference does not import PrintGuard
application code. The printer packages retain the existing updater contract.

Source packages include detector code, build scripts, pinned NCNN source,
original ONNX, metadata and notices. SDKs and conversion-tool versions
are identified in the workflow and build scripts. Both models are obtained from the pinned upstream revision with the published
AGPL-3.0-only model license. Additional preferred model source, if required,
remains subject to upstream availability. Successful builds on main publish
a new VERSION automatically, with source and checksums; PRs never publish.

Исходный архив содержит код, скрипты, NCNN, ONNX, метаданные и лицензии.
Обе модели загружаются из зафиксированной ревизии с опубликованной лицензией AGPL.
При необходимости дополнительные исходники модели зависят от upstream.
После успешной сборки main автоматически публикуется новая версия из VERSION;
существующие релизы не заменяются, PR ничего не публикуют.

## Diagnostic tools / Диагностика

```sh
build/bench-host/spaghetti-bench --light models/light.param models/light.bin 20
build/bench-host/spaghetti-snapshot --light models/light.param models/light.bin ad5m frame.jpg
build/bench-host/spaghetti-standard ad5m --light 1 --pg-dir models --video timelapse.mp4
```
