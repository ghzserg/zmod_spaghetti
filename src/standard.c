// (C) 2026 ghzserg https://github.com/ghzserg/zmod
// SPDX-License-Identifier: AGPL-3.0-only
#define _POSIX_C_SOURCE 200809L
#include "detectors.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { JPEG_MAX = 8 * 1024 * 1024 };

struct options {
    const char *printer, *camera, *video, *pg_dir, *save_dir, *moonraker, *gcode;
    double interval, threshold;
    int consecutive, custom_roi, light;
    struct roi roi;
};

static volatile sig_atomic_t stop, ignore_requested, reload_requested;
static const char *service_log;
static const char default_config[] = "/opt/config/mod_data/spaghetti/spaghetti.conf";
static const char default_pid[] = "/run/spaghetti.pid";

enum { LOG_LIMIT = 1024 * 1024, LOG_FILES = 5 };
#if defined(__arm__) || defined(__aarch64__)
#define DEFAULT_INTERVAL 10
#define DEFAULT_INTERVAL_TEXT "10"
#else
#define DEFAULT_INTERVAL 3
#define DEFAULT_INTERVAL_TEXT "3"
#endif

static void on_signal(int signal_number)
{
    if (signal_number == SIGUSR1) ignore_requested = 1;
    else if (signal_number == SIGHUP) reload_requested = 1;
    else stop = 1;
}

static double monotonic(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1e9;
}

// Один текущий журнал и четыре архивных. Ротация по размеру, не по часам.
static int open_log(void)
{
    int fd = open(service_log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    int rc = dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0;
    if (fd > STDERR_FILENO) close(fd);
    return rc ? -1 : 0;
}

static int rotate_log(void)
{
    if (!service_log) return 0;
    struct stat st;
    if (fflush(stdout) || fflush(stderr) || fstat(STDOUT_FILENO, &st)) return -1;
    if (st.st_size < LOG_LIMIT) return 0;
    char from[PATH_MAX], to[PATH_MAX];
    if (strlen(service_log) + 3 >= sizeof(from)) { errno = ENAMETOOLONG; return -1; }
    for (int i = LOG_FILES - 1; i > 0; --i) {
        snprintf(to, sizeof(to), "%s.%d", service_log, i);
        if (i == 1) snprintf(from, sizeof(from), "%s", service_log);
        else snprintf(from, sizeof(from), "%s.%d", service_log, i - 1);
        if (rename(from, to) && errno != ENOENT) return -1;
    }
    return open_log();
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) ++s;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

// Формат прежнего сервиса: key = value, комментарии с #.
static int read_config(const char *path, char **args, int capacity)
{
    FILE *file = fopen(path, "r");
    if (!file) { perror(path); return -1; }
    char *line = NULL;
    size_t length = 0;
    int argc = 2, number = 0, invalid = 0;
    args[1] = strdup("auto");
    if (!args[1]) { fclose(file); return -1; }
    while (getline(&line, &length, file) >= 0) {
        ++number;
        char *key = trim(line);
        if (!*key || *key == '#') continue;
        char *value = strchr(key, '=');
        if (!value || argc + 2 > capacity) { invalid = 1; break; }
        *value++ = 0;
        key = trim(key);
        value = trim(value);
        if ((!*value && strcmp(key, "gcode")) || !*key || *key == '-' || !strcmp(key, "video")) {
            invalid = 1; break;
        }
        // Старый параметр игнорируется для совместимости при обновлении.
        if (!strcmp(key, "printer")) continue;
        args[argc] = malloc(strlen(key) + 3);
        args[argc + 1] = strdup(value);
        if (!args[argc] || !args[argc + 1]) { invalid = 1; break; }
        sprintf(args[argc], "--%s", key);
        argc += 2;
    }
    if (ferror(file)) invalid = 1;
    fclose(file);
    free(line);
    if (!invalid && args[1]) return argc;
    fprintf(stderr, "%s:%d: invalid configuration\n", path, number);
    return -1;
}

static void log_time(void)
{
    if (rotate_log()) { perror("log rotation"); exit(1); }
    time_t wall = time(NULL);
    struct tm local;
    char stamp[40];
    localtime_r(&wall, &local);
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S%z", &local);
    printf("time=%s monotonic=%.3f ", stamp, monotonic());
}

static int join_path(char *dest, size_t size, const char *dir, const char *file)
{
    int n = snprintf(dest, size, "%s/%s", dir, file);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}

static void save_alert(const char *dir, unsigned long number,
                       const unsigned char *jpeg, size_t size)
{
    if (mkdir(dir, 0755) && errno != EEXIST) {
        perror(dir);
        return;
    }
    char path[PATH_MAX], name[96], stamp[32];
    time_t wall = time(NULL);
    struct tm local;
    if (!localtime_r(&wall, &local) ||
        !strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local)) return;
    snprintf(name, sizeof(name), "%s-%ld-%06lu.jpg", stamp, (long)getpid(), number);
    if (join_path(path, sizeof(path), dir, name)) return;
    FILE *out = fopen(path, "wb");
    if (!out) {
        perror(path);
        return;
    }
    int error = fwrite(jpeg, 1, size, out) != size;
    error |= fclose(out) != 0;
    if (error) {
        perror(path);
        unlink(path);
    }
}

#ifdef SPAGHETTI_VIDEO
static FILE *video_open(const char *path, pid_t *pid)
{
    int fds[2];
    if (pipe(fds) < 0) return NULL;
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0) {
        close(fds[0]);
        close(fds[1]);
        return NULL;
    }
    *pid = fork();
    if (!*pid) {
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(1);
        if (fds[1] != STDOUT_FILENO) close(fds[1]);
        execlp("ffmpeg", "ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:v:0",
               "-fps_mode", "passthrough", "-threads", "1", "-q:v", "2", "-c:v", "mjpeg",
               "-f", "mpjpeg", "pipe:1", (char *)NULL);
        perror("ffmpeg");
        _exit(127);
    }
    close(fds[1]);
    if (*pid < 0) {
        close(fds[0]);
        return NULL;
    }
    FILE *file = fdopen(fds[0], "rb");
    if (!file) close(fds[0]);
    return file;
}

static int video_frame(FILE *video, unsigned char **jpeg, size_t *size)
{
    char line[256];
    for (;;) {
        if (!fgets(line, sizeof(line), video)) return ferror(video) ? -1 : 0;
        if (!strcmp(line, "--ffmpeg\r\n")) break;
        if (strcmp(line, "\r\n")) return -1;
    }

    *size = 0;
    while (fgets(line, sizeof(line), video)) {
        if (!strcmp(line, "\r\n")) break;
        if (!strncmp(line, "Content-length: ", 16)) {
            char *end;
            unsigned long n = strtoul(line + 16, &end, 10);
            if (end == line + 16 || strcmp(end, "\r\n") || !n || n > JPEG_MAX) return -1;
            *size = (size_t)n;
        }
    }
    if (!*size) return feof(video) ? 0 : -1;
    *jpeg = malloc(*size);
    if (!*jpeg) return -1;
    return fread(*jpeg, 1, *size, video) == *size ? 1 : -1;
}
#endif

static int parse_options(int argc, char **argv, int service_mode,
                         struct options *out, int *active, const char **log);

static int run(struct options *opts, const char *config, int enabled)
{
    char pg_param[PATH_MAX], pg_weights[PATH_MAX];
    const char *detector = opts->light ? "light" : "standard";
    if (join_path(pg_param, sizeof(pg_param), opts->pg_dir, opts->light ? "light.param" : "standard.param") ||
        join_path(pg_weights, sizeof(pg_weights), opts->pg_dir, opts->light ? "light.bin" : "standard.bin"))
        return 2;
    struct printguard *pg = NULL;
    int last_state = -2, extruders = -2;
    struct roi roi = opts->roi;

    int result = 0;
#ifdef SPAGHETTI_VIDEO
    pid_t video_pid = 0;
    FILE *video = opts->video ? video_open(opts->video, &video_pid) : NULL;
    if (opts->video && !video) {
        perror("video");
        result = 1;
    }
#endif
    int streak = 0, ignored = 0;
    char *loaded_args[64] = {0};
    double next = monotonic();
    for (unsigned long number = 0; !stop && !result;) {
        if (reload_requested) {
            reload_requested = 0;
            char *args[64] = {0};
            struct options updated;
            int active;
            const char *log = "/opt/config/mod_data/log/spaghetti/spaghetti.log";
            int count = config ? read_config(config, args, 64) : -1;
            if (count >= 0 && service_log && !parse_options(count, args, 1, &updated, &active, &log) &&
                !strcmp(log, service_log) &&
                !join_path(pg_param, sizeof(pg_param), updated.pg_dir, updated.light ? "light.param" : "standard.param") &&
                !join_path(pg_weights, sizeof(pg_weights), updated.pg_dir, updated.light ? "light.bin" : "standard.bin") &&
                (!active || (!access(pg_param, R_OK) && !access(pg_weights, R_OK)))) {
#if defined(__arm__) || defined(__aarch64__)
                if (updated.interval < 5) updated.interval = DEFAULT_INTERVAL;
#endif
                if (updated.light != opts->light || strcmp(updated.pg_dir, opts->pg_dir) || !active) {
                    printguard_close(pg);
                    pg = NULL;
                }
                // Путь журнала остаётся неизменным, а параметры модели обновляются.
                for (int i = 1; i < 64; ++i) {
                    free(loaded_args[i]);
                    loaded_args[i] = args[i];
                    args[i] = NULL;
                }
                *opts = updated;
                enabled = active;
                detector = opts->light ? "light" : "standard";
                roi = opts->roi;
                extruders = -2;
                streak = 0;
                next = monotonic();
                log_time();
                printf("event=config_reloaded enabled=%d\n", enabled);
            } else {
                // Не меняем рабочие пути при отклонении нового конфига.
                join_path(pg_param, sizeof(pg_param), opts->pg_dir, opts->light ? "light.param" : "standard.param");
                join_path(pg_weights, sizeof(pg_weights), opts->pg_dir, opts->light ? "light.bin" : "standard.bin");
                log_time();
                printf("event=config_reload_error\n");
            }
            for (int i = 1; i < 64; ++i) free(args[i]);
            if (!enabled) break;
        }
        if (!opts->video) {
            const int state = moonraker_printing(opts->moonraker);
            if (state != last_state) {
                log_time();
                printf("event=%s\n", state < 0 ? "moonraker_error" :
                       state == 2 ? "printing_paused" : state == 1 ? "printing_started" : "waiting_for_print");
                last_state = state;
            }
            if (state == 0) ignored = 0;
            if (ignore_requested && state >= 0) {
                ignore_requested = 0;
                if (state == 1 || state == 2) {
                    ignored = 1;
                    log_time();
                    printf("event=print_ignored\n");
                }
            }
            if (state != 1 || ignored || !enabled) {
                if (pg) {
                    printguard_close(pg);
                    pg = NULL;
                    log_time();
                    printf("event=model_unloaded\n");
                }
                streak = 0;
                extruders = -2;
                next = monotonic();
                goto delay;
            }
            if (!strcmp(opts->printer, "auto") && extruders != 1
#if !defined(__arm__) && !defined(__aarch64__)
                && extruders != 4
#endif
            ) {
                int count = moonraker_extruders(opts->moonraker);
#if defined(__arm__) || defined(__aarch64__)
                const char *profile = count == 1 ? "ad5m" : NULL;
#else
                const char *profile = count == 1 ? "ad5x" : count == 4 ? "creator5" : NULL;
#endif
                if (count != extruders) {
                    log_time();
                    printf("event=%s extruders=%d printer=%s\n",
                           profile ? "printer_detected" : "printer_unknown",
                           count, profile ? profile : "unknown");
                    extruders = count;
                }
                if (!profile) {
                    next = monotonic();
                    goto delay;
                }
                if (!opts->custom_roi) printer_roi(profile, &roi);
            }
        }
        if (stop) break;
        if (!pg) {
            pg = printguard_open(pg_param, pg_weights, opts->light);
            if (!pg) { result = 1; break; }
            log_time();
            printf("event=model_loaded detector=%s pid=%ld\n", detector, (long)getpid());
            next = monotonic();
            // После загрузки весов состояние могло измениться.
            if (!opts->video && moonraker_printing(opts->moonraker) != 1)
                continue;
        }
        if (stop) break;
        if (!opts->video && ignore_requested) continue;
        ++number;
        unsigned char *jpeg = NULL;
        size_t size = 0;
#ifdef SPAGHETTI_VIDEO
        if (video) {
            int decoded = video_frame(video, &jpeg, &size);
            if (decoded <= 0) {
                free(jpeg);
                result = decoded < 0 || number == 1;
                break;
            }
        } else
#endif
        if (camera_jpeg(opts->camera, &jpeg, &size)) {
            log_time();
            printf("frame=%06lu event=capture_error\n", number);
        }

        if (!opts->video && (ignore_requested || reload_requested || stop)) {
            free(jpeg);
            continue;
        }
        double risk = -1;
        struct roi tile = {0};
        double started = monotonic();
        if (jpeg && printguard_score(pg, jpeg, size, roi, &risk, &tile)) risk = -1;
        if (risk >= opts->threshold) {
            if (streak <= opts->consecutive) ++streak;
        } else {
            streak = 0;
        }
        const int alert = streak == opts->consecutive;
        if (jpeg) {
            log_time();
            printf("frame=%06lu max_risk=%.9f printguard_ms=%.1f streak=%d event=%s "
                   "tile_roi=%.6f,%.6f,%.6f,%.6f\n", number, risk,
                   (monotonic() - started) * 1000, streak,
                   risk < 0 ? "printguard_error" : alert ? "would_pause" :
                   streak > opts->consecutive ? "alarm_active" : streak ? "suspicious" : "clear",
                   tile.x, tile.y, tile.w, tile.h);
            if (risk >= opts->threshold)
                save_alert(opts->save_dir, number, jpeg, size);
            if (alert && !ignore_requested) {
                if (!opts->video && opts->gcode && *opts->gcode && !stop) {
                    // После инференса печать могла завершиться. Не повторяем
                    // запрос при ошибке: команда могла уже выполниться.
                    int state = moonraker_printing(opts->moonraker);
                    int rc = state == 1 && !stop && !ignore_requested ? moonraker_gcode(opts->moonraker, opts->gcode) : -2;
                    log_time();
                    printf("frame=%06lu event=%s\n", number,
                           rc == 0 ? "gcode_sent" : rc == -2 ? "gcode_skipped" : "gcode_error");
                }
            }
        }
        free(jpeg);
        if (opts->video) {
            if (risk < 0) result = 1;
            continue;
        }

delay:
        next += opts->interval;
        double seconds = next - monotonic();
        if (seconds < 0) {
            // Если инференс дольше интервала, не сбрасываем серию успешных захватов.
            // Следующий снимок начинается сразу, без накопления очереди.
            log_time();
            printf("frame=%06lu event=overrun seconds=%.3f\n", number, -seconds);
            next = monotonic();
            seconds = 0;
        }
        if (seconds > 0 && !stop) {
            struct timespec delay = {(time_t)seconds, (long)((seconds - floor(seconds)) * 1e9)};
            while (!stop && !reload_requested && nanosleep(&delay, &delay) < 0 && errno == EINTR) {}
        }
    }

#ifdef SPAGHETTI_VIDEO
    if (video) fclose(video);
    if (video_pid > 0) {
        if (stop || result) kill(video_pid, SIGTERM);
        int status = 0;
        pid_t pid;
        do { pid = waitpid(video_pid, &status, 0); } while (pid < 0 && errno == EINTR);
        if (!stop && (pid < 0 || !WIFEXITED(status) || WEXITSTATUS(status))) result = 1;
    }
#endif
    printguard_close(pg);
    for (int i = 1; i < 64; ++i) free(loaded_args[i]);
    return stop ? 0 : result;
}

// Создаём конфиг только при первом запуске. Пользовательские настройки не заменяем.
static int create_config(const char *path)
{
    if (!access(path, F_OK)) return 0;
    if (errno != ENOENT) return -1;
    char dir[PATH_MAX], tmp[PATH_MAX];
    if (strlen(path) >= sizeof(dir)) return -1;
    strcpy(dir, path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        if (mkdir(dir, 0755) && errno != EEXIST) return -1;
    }
    if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= (int)sizeof(tmp)) return -1;
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    static const char contents[] =
        "# Z-Mod Spaghetti\n"
        "enable = 1\n"
        "light = 0\n"
        "interval = " DEFAULT_INTERVAL_TEXT "\n"
        "threshold = 0.75\n"
        "consecutive = 3\n"
        "gcode = _SPAGHETTI_DETECTED\n"
        "# roi = 8,12,88,78\n";
    int rc = fchmod(fd, 0644) || write(fd, contents, sizeof(contents) - 1) != sizeof(contents) - 1;
    if (close(fd)) rc = 1;
    if (!rc && link(tmp, path) && errno != EEXIST) rc = 1;
    unlink(tmp);
    return rc ? -1 : 0;
}

#if defined(__arm__) || defined(__aarch64__)
// Меняем только значение interval, остальные строки сохраняем побайтно.
// Временный файл в том же каталоге исключает потерю конфига при ошибке записи.
static int adjust_interval_config(const char *path)
{
    FILE *in = fopen(path, "r");
    if (!in) return -1;
    struct stat st;
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof(tmp) || fstat(fileno(in), &st)) {
        fclose(in);
        return -1;
    }
    int fd = mkstemp(tmp);
    if (fd < 0) { fclose(in); return -1; }
    FILE *out = fdopen(fd, "w");
    if (!out) { close(fd); fclose(in); unlink(tmp); return -1; }
    int error = fchmod(fd, st.st_mode & 0777) != 0;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length;
    while (!error && (length = getline(&line, &capacity, in)) >= 0) {
        char *key = line;
        while (isspace((unsigned char)*key)) ++key;
        char *eq = strchr(key, '=');
        char *endkey = eq;
        if (eq) {
            while (endkey > key && isspace((unsigned char)endkey[-1])) --endkey;
        }
        if (eq && endkey - key == 8 && !memcmp(key, "interval", 8)) {
            char *value = eq + 1, *end;
            while (isspace((unsigned char)*value)) ++value;
            double n = strtod(value, &end);
            if (end != value && n < 5) {
                size_t prefix = (size_t)(value - line);
                error = fwrite(line, 1, prefix, out) != prefix ||
                        fputs(DEFAULT_INTERVAL_TEXT, out) == EOF ||
                        fputs(end, out) == EOF;
                continue;
            }
        }
        error = fwrite(line, 1, (size_t)length, out) != (size_t)length;
    }
    if (ferror(in) || !feof(in)) error = 1;
    free(line);
    if (fclose(in)) error = 1;
    if (fflush(out) || fsync(fd)) error = 1;
    if (fclose(out)) error = 1;
    if (!error && rename(tmp, path)) error = 1;
    if (error) unlink(tmp);
    return error ? -1 : 0;
}
#endif

// PID-файл остаётся на месте: блокировка действует до выхода процесса,
// в том числе при замене бинарника менеджером обновлений.
static int signal_service(const char *path, int sig)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? (sig == SIGTERM ? 0 : sig == SIGHUP ? 3 : 1) : 1;
    if (!flock(fd, LOCK_EX | LOCK_NB)) { close(fd); return sig == SIGTERM ? 0 : sig == SIGHUP ? 3 : 1; }
    if (errno != EWOULDBLOCK) { close(fd); return 1; }
    char buf[32] = {0}, *end;
    ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
    long pid = strtol(buf, &end, 10);
    if (n <= 0 || pid <= 1 || pid > INT_MAX || end == buf ||
        (*end != '\n' && *end != 0)) { close(fd); return 1; }
    if (kill((pid_t)pid, sig) && (sig != SIGTERM || errno != ESRCH)) { close(fd); return 1; }
    if (sig != SIGTERM) { close(fd); return 0; }
    for (int i = 0; i < 150; ++i) {
        if (!flock(fd, LOCK_EX | LOCK_NB)) { close(fd); return 0; }
        if (errno != EWOULDBLOCK) break;
        struct timespec delay = {0, 100000000};
        nanosleep(&delay, NULL);
    }
    close(fd);
    fprintf(stderr, "Spaghetti service did not stop\n");
    return 1;
}

static void usage(FILE *out)
{
    fputs("Usage: spaghetti-standard start|stop|restart|reload|ignore [CONFIG]\n"
          "       spaghetti-standard --config FILE | --check-config FILE\n"
          "       spaghetti-standard <auto|ad5m|ad5x|creator5> [--camera URL] [--moonraker QUERY_URL]"
#ifdef SPAGHETTI_VIDEO
          " [--video FILE]"
#endif
          "\n       [--pg-dir DIR] [--save-dir DIR] [--interval SECONDS]\n"
          "       [--light 0|1] [--threshold SCORE] [--consecutive COUNT] [--gcode SCRIPT]\n", out);
}

static int parse_options(int argc, char **argv, int service_mode,
                         struct options *out, int *active, const char **log)
{
    struct options opts = {
        .camera = "http://127.0.0.1:8080/?action=snapshot",
        .moonraker = "http://127.0.0.1:7125/printer/objects/query?print_stats=state",
        .pg_dir = service_mode ? "/srv/spaghetti" : ".",
        .save_dir = service_mode ? "/opt/config/mod_data/log/spaghetti/alerts" : "spaghetti-alerts",
        .gcode = service_mode ? "_SPAGHETTI_DETECTED" : NULL,
        .interval = DEFAULT_INTERVAL, .threshold = 0.75, .consecutive = 3
    };
    if (argc < 2 || (strcmp(argv[1], "auto") && printer_roi(argv[1], &opts.roi)) || argc % 2) {
        usage(stderr);
        return 2;
    }
    opts.printer = argv[1];
    int custom_camera = 0, enabled = 1, enable_seen = 0, light_seen = 0;
    for (int i = 2; i < argc; i += 2) {
        const char *option = argv[i], *value = argv[i + 1];
        if (!strcmp(option, "--camera")) {
            opts.camera = value;
            custom_camera = 1;
        }
#ifdef SPAGHETTI_VIDEO
        else if (!strcmp(option, "--video")) opts.video = value;
#endif
        else if (!strcmp(option, "--moonraker")) {
            if (strncmp(value, "http://", 7)) { usage(stderr); return 2; }
            opts.moonraker = value;
        }
        else if (!strcmp(option, "--pg-dir")) opts.pg_dir = value;
        else if (!strcmp(option, "--save-dir")) opts.save_dir = value;
        else if (service_mode && !strcmp(option, "--service-log")) *log = value;
        else if (service_mode && !strcmp(option, "--enable")) {
            if (enable_seen++ || (strcmp(value, "0") && strcmp(value, "1"))) {
                fprintf(stderr, "enable must be specified once, as 0 or 1\n");
                return 2;
            }
            enabled = !strcmp(value, "1");
        }
        else if (!strcmp(option, "--light")) {
            if (light_seen++ || (strcmp(value, "0") && strcmp(value, "1"))) {
                fprintf(stderr, "light must be specified once, as 0 or 1\n");
                return 2;
            }
            opts.light = !strcmp(value, "1");
        }
        else if (!strcmp(option, "--gcode")) opts.gcode = value;
        else if (!strcmp(option, "--roi")) {
            opts.custom_roi = 1;
            struct roi *r = &opts.roi;
            char extra;
            if (sscanf(value, "%f,%f,%f,%f%c", &r->x, &r->y, &r->w, &r->h, &extra) != 4 ||
                !isfinite(r->x) || !isfinite(r->y) || !isfinite(r->w) || !isfinite(r->h) ||
                r->x < 0 || r->y < 0 || r->w <= 0 || r->h <= 0 ||
                r->x + r->w > 100 || r->y + r->h > 100) {
                fprintf(stderr, "Invalid ROI: %s\n", value);
                return 2;
            }
        }
        else {
            char *end;
            double n = strtod(value, &end);
            if (end == value || *end || !isfinite(n) || n < 0) {
                usage(stderr);
                return 2;
            }
            if (!strcmp(option, "--interval") && n >= 0.01 && n <= INT_MAX)
                opts.interval = n;
            else if (!strcmp(option, "--threshold") && n <= 1) opts.threshold = n;
            else if (!strcmp(option, "--consecutive") && n >= 1 && n <= 30 && floor(n) == n)
                opts.consecutive = (int)n;
            else {
                usage(stderr);
                return 2;
            }
        }
    }
    if (opts.video && (custom_camera || !strcmp(opts.printer, "auto"))) {
        usage(stderr);
        return 2;
    }
    *out = opts;
    *active = enabled;
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        usage(stdout);
        return 0;
    }
    char *config_args[64] = {argv[0]};
    const int start = argc >= 2 && argc <= 3 && !strcmp(argv[1], "start");
    const int restart = argc >= 2 && argc <= 3 &&
        !strcmp(argv[1], "restart");
    const int reloading = argc >= 2 && argc <= 3 && !strcmp(argv[1], "reload");
    const int stopping = argc >= 2 && argc <= 3 && !strcmp(argv[1], "stop");
    const int ignoring = argc >= 2 && argc <= 3 && !strcmp(argv[1], "ignore");
    const int daemon_mode = start || restart || reloading;
    const char *config = argc == 3 ? argv[2] : default_config;
    char test_pid[PATH_MAX];
    const char *pid_path = default_pid;
    if ((daemon_mode || stopping || ignoring || reloading) && strcmp(config, default_config)) {
        if (snprintf(test_pid, sizeof(test_pid), "%s.pid", config) >= (int)sizeof(test_pid)) return 2;
        pid_path = test_pid;
    }
    if (ignoring) return signal_service(pid_path, SIGUSR1);
    if (reloading) {
        int rc = signal_service(pid_path, SIGHUP);
        if (rc != 3) return rc;
    }
    if (stopping || restart) {
        int rc = signal_service(pid_path, SIGTERM);
        if (stopping || rc) return rc;
    }
    const int check_config = argc == 3 && !strcmp(argv[1], "--check-config");
    const int service_mode = daemon_mode || check_config || (argc == 3 && !strcmp(argv[1], "--config"));
    if (service_mode) {
        if (daemon_mode && create_config(config)) { perror(config); return 1; }
        argc = read_config(config, config_args, 64);
        if (argc < 0) return 2;
        argv = config_args;
        service_log = "/opt/config/mod_data/log/spaghetti/spaghetti.log";
    }
    struct options opts;
    int enabled;
    if (parse_options(argc, argv, service_mode, &opts, &enabled, &service_log)) return 2;
    if (check_config || !enabled) {
        for (int i = 1; i < argc; ++i) free(config_args[i]);
        // Код 3: конфигурация корректна, но сервис выключен.
        return check_config && !enabled ? 3 : 0;
    }
    // При заданных пользователем путях не создаём системный каталог логов.
    if (service_mode && (!strcmp(service_log, "/opt/config/mod_data/log/spaghetti/spaghetti.log") ||
                         !strcmp(opts.save_dir, "/opt/config/mod_data/log/spaghetti/alerts")) &&
        mkdir("/opt/config/mod_data/log/spaghetti", 0755) && errno != EEXIST) {
        perror("/opt/config/mod_data/log/spaghetti");
        return 1;
    }
    // Общая физическая RAM, не свободная память и не swap.
    // При неизвестном объёме также не запускаем детектор.
    unsigned long total_kib = 0;
    FILE *meminfo = fopen("/proc/meminfo", "r");
    if (meminfo) {
        if (fscanf(meminfo, "MemTotal: %lu kB", &total_kib) != 1) total_kib = 0;
        fclose(meminfo);
    }
    if (total_kib < 200UL * 1024) {
        if (service_log && !open_log()) log_time();
        else fprintf(stdout, "Spaghetti: ");
        printf("event=insufficient_memory MemTotal=%lu kB required=204800 kB version=%s\n",
               total_kib, SPAGHETTI_VERSION);
        fflush(stdout);
        return 1;
    }
    int pid_fd = -1;
    if (daemon_mode) {
        pid_fd = open(pid_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (pid_fd < 0) { perror(pid_path); return 1; }
        if (flock(pid_fd, LOCK_EX | LOCK_NB)) {
            int rc = errno == EWOULDBLOCK ? 0 : 1;
            close(pid_fd);
            return rc;
        }
    }
    if (service_log && open_log()) { perror(service_log); return 1; }
    if (service_log) {
        log_time();
        printf("event=startup version=%s detector=%s\n", SPAGHETTI_VERSION,
               opts.light ? "light" : "standard");
        fflush(stdout);
    }
#if defined(__arm__) || defined(__aarch64__)
    if (service_mode && opts.interval < 5) {
        double old = opts.interval;
        opts.interval = DEFAULT_INTERVAL;
        int persisted = adjust_interval_config(config) == 0;
        log_time();
        printf("event=interval_adjusted old=%g new=%g reason=arm_minimum persisted=%d\n",
               old, opts.interval, persisted);
        fflush(stdout);
    }
#endif
    const struct sigaction action = {.sa_handler = on_signal};
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGUSR1, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    if (daemon_mode) {
        int ready[2];
        if (pipe(ready)) return 1;
        pid_t child = fork();
        if (child < 0) return 1;
        if (child) {
            close(ready[1]);
            close(pid_fd);
            char ok;
            ssize_t n = read(ready[0], &ok, 1);
            close(ready[0]);
            return n == 1 && ok == '1' ? 0 : 1;
        }
        close(ready[0]);
        if (setsid() < 0 || setpriority(PRIO_PROCESS, 0, 19) ||
            ftruncate(pid_fd, 0) || dprintf(pid_fd, "%ld\n", (long)getpid()) < 0) _exit(1);
        int nullfd = open("/dev/null", O_RDONLY);
        if (nullfd < 0 || dup2(nullfd, STDIN_FILENO) < 0) _exit(1);
        if (nullfd > STDERR_FILENO) close(nullfd);
        if (write(ready[1], "1", 1) != 1) _exit(1);
        close(ready[1]);
    }
    int result = run(&opts, service_mode ? config : NULL, enabled);
    if (pid_fd >= 0) close(pid_fd);
    if (service_mode)
        for (int i = 1; i < argc; ++i) free(config_args[i]);
    return result;
}
