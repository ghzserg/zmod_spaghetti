# Z-Mod Spaghetti

English | [Русский](README-RU.md)

A [Z-Mod](https://zmod.link/) plugin that locally detects print failures ("spaghetti") using images from the printer camera.

Supported printers: Flashforge AD5X, Creator 5 and Creator 5 Pro (MIPS), and AD5M / AD5M Pro (ARM) with upgraded RAM. At least 200 MiB of physical RAM reported by the operating system is required on all models; standard 128 MiB AD5M/Pro cannot run the detector. Both models have been tested on an AD5M with 256 MB RAM. The detector uses [PrintGuard](https://github.com/oliverbravery/PrintGuard) Standard (ConvNeXt-Atto) or Light (MobileNetV4-Conv-Small), both FP32, with [NCNN](https://github.com/Tencent/ncnn). Inference runs on the printer, with no cloud processing or external frame uploads.

## Installation

Requires Z-Mod with Spaghetti support, plugin version v0.1.14 or later, running Moonraker and an enabled camera. Install Spaghetti using the PLUGINS menu and the Fluidd/Mainsail update manager. Use the stable update channel. The program and model files are installed in `/srv/spaghetti/`.

After installation, reboot the printer using Fluidd's power menu. The detector automatically creates its configuration and starts. The default is `enable = 1`. If physical RAM is below 200 MiB, the detector refuses to start and records `event=insufficient_memory` in its log; swap is not counted.

## How it works

- When the service is enabled, it checks print status through Moonraker. Frames are analyzed only while printing, not while idle or paused.
- The profile is detected automatically: on ARM, one extruder selects AD5M/Pro; on MIPS, one selects AD5X and four select Creator 5/Pro. Unknown configurations are not analyzed.
- A frame is captured every three seconds on MIPS and every ten seconds by default on ARM, independently of layer changes. On ARM, intervals below five seconds are adjusted to ten seconds. If processing takes longer, the next frame is captured immediately after completion; no frames are queued.
- An alarm requires three consecutive valid frames with a risk score of at least 0.75. On confirmation, the configured G-code is executed once; each above-threshold JPEG is saved, including isolated spikes. By default, printing is paused and standard Z-Mod notifications are sent.
- When printing stops, the model is unloaded and the alarm streak is reset. In-flight analysis may finish.

The detector is experimental: missed failures and false alarms are possible. It does not replace print supervision. For initial testing, disable the pause action or use logging and JPEG capture only.

## Configuration

In Fluidd, open Configuration → `mod_data/spaghetti/spaghetti.conf`.

```ini
enable = 1
light = 0
interval = 3
threshold = 0.75
consecutive = 3
gcode = _SPAGHETTI_DETECTED
# roi = 8,12,88,78
```

| Option | Description |
|---|---|
| enable | 0 — do not start the service; 1 — enable it. Missing option means enabled. |
| light | 0 — Standard (default, also if omitted); 1 — Light (v0.1.21+). Only the selected model is loaded. |
| interval | Capture interval in seconds (MIPS: 3; ARM: 10, minimum configurable value 5). |
| threshold | Risk threshold from 0 to 1 (default: 0.75). |
| consecutive | Required consecutive frames above the threshold, 1–30 (default: 3). |
| gcode | Command to execute on alarm. |
| roi | Optional region of interest in percent: x,y,width,height. Defaults: AD5M/Pro and AD5X 8,12,88,78; Creator 5/Pro 16,12,64,56. |

Light may produce more false alarms. Test it initially with notifications or logging only; the 200 MiB RAM requirement remains unchanged. Both models use the same configured threshold, consecutive count and interval.

After editing the configuration, save the file and run `SPAGHETTI DO=RELOAD` in the Fluidd/Mainsail console. No printer reboot is required.

### Alarm action

| gcode value | Action |
|---|---|
| _SPAGHETTI_DETECTED | Pause, notifications and dialog (default). |
| Empty value (`gcode =`) | Log and JPEG only. |
| Another command | Execute the specified G-code. |

When a failure is detected, printing pauses and a dialog appears:

- **OK** — close the dialog and keep detection enabled.
- **Ignore until the end of printing** — close the dialog and disable analysis until the current print completes or is cancelled. The model is unloaded and no frames are captured. Pausing, resuming, hot reload and temporary connection failures do not clear ignore.

Both buttons leave printing paused. Use the normal RESUME/CANCEL controls to continue or cancel. The `PAUSE=0` parameter is no longer supported.

Telegram and other notification channels require the corresponding Z-Mod plugins to be configured.

## Standard vs Light

Both models have been tested on a real AD5M with RAM upgraded to 256 MB. Preliminary measurements during printing:

| Metric | Standard | Light |
|---|---:|---:|
| Frame analysis time | ~4.4 s | ~2.0 s |
| Process memory (PSS) | 33.69 MiB | 25.28 MiB |
| Peak RSS | 36.45 MiB | 31.30 MiB |

Light is approximately 2.2 times as fast and uses 25% less memory (PSS). The Light analysis time is the average of nine frames after the first frame. Measurement conditions were not strictly identical; camera capture time is excluded. Both models still require at least 200 MiB of physical RAM.

Offline evaluation of 39 timelapses (17,654 frames), using the default regions of interest, a threshold of 0.75 and three consecutive frames:

| Result | Standard | Light |
|---|---:|---:|
| Failed recordings with an alarm | 5/6 | 5/6 |
| Successful recordings with a false alarm | 0/33 | 4/33 |
| Creator 5: failed recordings with an alarm | 1/2 | 2/2 |
| Creator 5: successful recordings with a false alarm | 0/9 | 0/9 |

Standard remains the default. Light reduces resource usage, particularly on RAM-upgraded AD5M/Pro, and showed promising results on Creator 5. Initially test Light without automatic pausing (`gcode =`). The sample is small and failure onset was not annotated; these results do not guarantee detection quality on other prints.

## Logs and images

Configuration is stored in `mod_data/spaghetti/`; logs and images are in `mod_data/log/spaghetti/`.

- `spaghetti.conf` — configuration.
- `spaghetti.log` and `spaghetti.log.1` … `spaghetti.log.4` — five log files including the current file, rotated at 1 MiB.
- `alerts/YYYYMMDD-HHMMSS-PID-FRAME.jpg` — snapshots named using the local alarm date and time. Log rotation does not remove JPEGs; monitor free storage.

Updating the program files in /srv/spaghetti does not overwrite these data.

## Service management and updates

Use the Fluidd/Mainsail console. Requires a Z-Mod version with the `SPAGHETTI` macro and the updated plugin.

| Command | Action |
|---|---|
| `SPAGHETTI DO=START` | Start detection if enable = 1. |
| `SPAGHETTI DO=STOP` | Stop detection. |
| `SPAGHETTI DO=RESTART` | Fully restart the detector. Allowed while paused, prohibited while printing. |
| `SPAGHETTI DO=RELOAD` | Reload configuration without restarting the running enabled service. Acts as START if the service is not running. |
| `SPAGHETTI DO=IGNORE` | Ignore the current print until completion or cancellation. |

To disable detection, set `enable = 0`, save the file and run `SPAGHETTI DO=RELOAD`: the process exits. To enable it, set `enable = 1` and repeat the command. If configuration reload fails, the running service retains its previous settings. A full stop or restart clears ignore.

Update the plugin using Fluidd's update manager only when not printing. Reboot after updating before starting another print.

To uninstall the plugin, use PLUGINS, save the settings and reboot the printer.

## Licenses and source

Z-Mod Spaghetti: (C) 2026 ghzserg https://github.com/ghzserg/zmod — AGPL-3.0-only.
PrintGuard Standard and Light weights: Copyright (C) 2026 Oliver Bravery, AGPL-3.0-only
with upstream attribution terms, from [the pinned upstream revision](https://github.com/oliverbravery/PrintGuard/tree/8cd2064540898eeeaa705072fa34c1156785dc3b/models).
The models are converted to NCNN FP32; the detector code is independently developed.
See [NOTICE](NOTICE), [LICENSE](LICENSE), and [third-party licenses](licenses/).

The source-only migration does not retroactively change the licensing of older
releases, which used PrintGuard Standard v3.0.1 under GPL-2.0-only.
New releases include a source archive with the detector, build scripts, NCNN
source, both original ONNX models and notices. See [build instructions](BUILD.md).
