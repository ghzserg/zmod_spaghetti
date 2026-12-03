# Z-Mod Spaghetti

English | [Русский](README-RU.md)

A [Z-Mod](https://zmod.link/) plugin that locally detects print failures ("spaghetti") using images from the printer camera.

Supported printers: Flashforge AD5X, Creator 5 and Creator 5 Pro (Ingenic X2600, MIPS). AD5M and AD5M Pro are not supported. The detector uses [PrintGuard Standard](https://github.com/oliverbravery/PrintGuard) v3.0.1 (ConvNeXt-Atto, FP32) and [NCNN](https://github.com/Tencent/ncnn). Inference runs on the printer, with no cloud processing or external frame uploads.

## Installation

Requires a Z-Mod version with Spaghetti support (the S99spaghetti service and built-in _SPAGHETTI_DETECTED macro), running Moonraker and an accessible camera. Install Spaghetti using the PLUGINS menu and the Fluidd/Mainsail update manager. Use the stable update channel. The program and model files are installed in `/srv/spaghetti/`.

After installation, reboot the printer to create the configuration file. The detector is disabled by default. To enable it, set `enable = 1` and reboot or restart the service via SSH:

```sh
/etc/init.d/S99spaghetti restart
```

## How it works

- When the service is enabled, it checks print status through Moonraker. Frames are analyzed only while printing, not while idle or paused.
- The profile is detected automatically from the number of extruder objects: one for AD5X, four for Creator 5/Pro. Unknown configurations are not analyzed.
- A frame is captured every three seconds, independently of layer changes. If processing takes longer, the next frame is captured immediately after completion; no frames are queued.
- An alarm requires three consecutive valid frames with a risk score of at least 0.75. On confirmation, a JPEG is saved and the configured G-code is executed once. By default, printing is paused and standard Z-Mod notifications are sent.
- When printing stops, the model is unloaded and the alarm streak is reset. In-flight analysis may finish.

The detector is experimental: missed failures and false alarms are possible. It does not replace print supervision. For initial testing, disable the pause action or use logging and JPEG capture only.

## Configuration

File: `/opt/config/mod_data/spaghetti/spaghetti.conf` (in Fluidd/Mainsail, `mod_data/spaghetti/spaghetti.conf` in the configuration section).

```ini
enable = 0
camera = http://127.0.0.1:8080/?action=snapshot
moonraker = http://127.0.0.1:7125/printer/objects/query?print_stats=state
pg-dir = /srv/spaghetti
save-dir = /opt/config/mod_data/spaghetti/alerts
service-log = /opt/config/mod_data/spaghetti/spaghetti.log
interval = 3
threshold = 0.75
consecutive = 3
gcode = _SPAGHETTI_DETECTED
# roi = 8,12,88,78
```

| Option | Description |
|---|---|
| enable | 0 — do not start the service; 1 — enable it. Missing option means disabled. |
| camera | Local JPEG snapshot URL. |
| moonraker | Print status query URL. |
| pg-dir | Model files directory. |
| save-dir | Alarm JPEG directory. |
| service-log | Log file path. |
| interval | Capture interval in seconds (default: 3). |
| threshold | Risk threshold from 0 to 1 (default: 0.75). |
| consecutive | Required consecutive frames above the threshold, 1–30 (default: 3). |
| gcode | Command to execute on alarm. |
| roi | Optional region of interest in percent: x,y,width,height. Defaults: AD5X 8,12,88,78; Creator 5/Pro 16,12,64,56. |

The printer option is no longer needed. Old values are ignored. Restart the service after editing the configuration. Do not change internal paths or URLs unless necessary.

### Alarm action

| gcode value | Action |
|---|---|
| _SPAGHETTI_DETECTED | Pause and notifications (default). |
| _SPAGHETTI_DETECTED PAUSE=0 | Notifications only, without pausing. |
| Empty value (`gcode =`) | Log and JPEG only. |
| Another command | Execute the specified G-code. |

Telegram and other notification channels require the corresponding Z-Mod plugins to be configured.

## Logs and images

All persistent data is stored in `/opt/config/mod_data/spaghetti/`:

- `spaghetti.conf` — configuration.
- `spaghetti.log` and `spaghetti.log.1` … `spaghetti.log.4` — five log files including the current file, rotated at 1 MiB.
- `alerts/YYYYMMDD-HHMMSS-PID-FRAME.jpg` — snapshots named using the local alarm date and time. Log rotation does not remove JPEGs; monitor free storage.

Updating the program files in /srv/spaghetti does not overwrite these data.

## Service management and updates

```sh
/etc/init.d/S99spaghetti start
/etc/init.d/S99spaghetti stop
/etc/init.d/S99spaghetti restart
tail -F /opt/config/mod_data/spaghetti/spaghetti.log
```

Stop the service before updating, then start it again or reboot. When upgrading from earlier experimental versions, stop the old service first (`/srv/spaghetti/spaghetti stop` if used). Do not run two instances simultaneously. To disable autostart, set enable = 0 and restart the service.

## Licenses

PrintGuard — GPL-2.0; NCNN — BSD-3-Clause. License files are included in the installation archive.
