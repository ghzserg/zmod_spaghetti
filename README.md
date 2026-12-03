# Z-Mod Spaghetti

English | [Русский](README-RU.md)

A [Z-Mod](https://zmod.link/) plugin that locally detects print failures ("spaghetti") using images from the printer camera.

Supported printers: Flashforge AD5X, Creator 5 and Creator 5 Pro (MIPS), and AD5M / AD5M Pro (ARM) with upgraded RAM. At least 200 MiB of physical RAM reported by the operating system is required on all models; standard 128 MiB AD5M/Pro cannot run the detector. ARM support is experimental and has not yet been validated on hardware. The detector uses [PrintGuard Standard](https://github.com/oliverbravery/PrintGuard) v3.0.1 (ConvNeXt-Atto, FP32) and [NCNN](https://github.com/Tencent/ncnn). Inference runs on the printer, with no cloud processing or external frame uploads.

## Installation

Requires Z-Mod with Spaghetti support, plugin version v0.1.13 or later, running Moonraker and an enabled camera. Install Spaghetti using the PLUGINS menu and the Fluidd/Mainsail update manager. Use the stable update channel. The program and model files are installed in `/srv/spaghetti/`.

After installation, reboot the printer using Fluidd's power menu. The detector automatically creates its configuration and starts. The default is `enable = 1`. If physical RAM is below 200 MiB, the detector refuses to start and records `event=insufficient_memory` in its log; swap is not counted.

## How it works

- When the service is enabled, it checks print status through Moonraker. Frames are analyzed only while printing, not while idle or paused.
- The profile is detected automatically: on ARM, one extruder selects AD5M/Pro; on MIPS, one selects AD5X and four select Creator 5/Pro. Unknown configurations are not analyzed.
- A frame is captured every three seconds, independently of layer changes. If processing takes longer, the next frame is captured immediately after completion; no frames are queued.
- An alarm requires three consecutive valid frames with a risk score of at least 0.75. On confirmation, a JPEG is saved and the configured G-code is executed once. By default, printing is paused and standard Z-Mod notifications are sent.
- When printing stops, the model is unloaded and the alarm streak is reset. In-flight analysis may finish.

The detector is experimental: missed failures and false alarms are possible. It does not replace print supervision. For initial testing, disable the pause action or use logging and JPEG capture only.

## Configuration

In Fluidd, open Configuration → `mod_data/spaghetti/spaghetti.conf`.

```ini
enable = 1
interval = 3
threshold = 0.75
consecutive = 3
gcode = _SPAGHETTI_DETECTED
# roi = 8,12,88,78
```

| Option | Description |
|---|---|
| enable | 0 — do not start the service; 1 — enable it. Missing option means enabled. |
| interval | Capture interval in seconds (default: 3). |
| threshold | Risk threshold from 0 to 1 (default: 0.75). |
| consecutive | Required consecutive frames above the threshold, 1–30 (default: 3). |
| gcode | Command to execute on alarm. |
| roi | Optional region of interest in percent: x,y,width,height. Defaults: AD5X 8,12,88,78; Creator 5/Pro 16,12,64,56; AD5M/Pro 0,0,100,100 (initial, not yet calibrated). |

After editing the configuration, save the file and reboot the printer using Fluidd's power menu.

### Alarm action

| gcode value | Action |
|---|---|
| _SPAGHETTI_DETECTED | Pause and notifications (default). |
| _SPAGHETTI_DETECTED PAUSE=0 | Notifications only, without pausing. |
| Empty value (`gcode =`) | Log and JPEG only. |
| Another command | Execute the specified G-code. |

Telegram and other notification channels require the corresponding Z-Mod plugins to be configured.

## Logs and images

All persistent data is stored in `mod_data/spaghetti/` in Fluidd's Configuration section:

- `spaghetti.conf` — configuration.
- `spaghetti.log` and `spaghetti.log.1` … `spaghetti.log.4` — five log files including the current file, rotated at 1 MiB.
- `alerts/YYYYMMDD-HHMMSS-PID-FRAME.jpg` — snapshots named using the local alarm date and time. Log rotation does not remove JPEGs; monitor free storage.

Updating the program files in /srv/spaghetti does not overwrite these data.

## Service management and updates

To temporarily disable the detector, set `enable = 0`, save the file and reboot the printer through Fluidd. To enable it, set `enable = 1` and reboot. No background process starts while disabled.

Update the plugin using Fluidd's update manager only when not printing. Reboot after updating before starting another print.

To uninstall the plugin, use PLUGINS, save the settings and reboot the printer.

## Licenses

PrintGuard — GPL-2.0; NCNN — BSD-3-Clause. License files are included in the installation archive.
