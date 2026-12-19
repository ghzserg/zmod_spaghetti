// (C) 2026 ghzserg https://github.com/ghzserg/zmod
// SPDX-License-Identifier: AGPL-3.0-only
#include "net.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"
#include "jpeg_source.h"
#include "detectors.h"
#include <memory>
#ifdef SPAGHETTI_CASCADE
#include <regex>
#endif

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// Билинейный фильтр с антиалиасингом и округлением Pillow.
// Сразу считаем центральный crop без лишних пикселей. Для Light 293→256:
// округление 18.5 до чётного даёт 18, как в PrintGuard.
struct filter {
    int start;
    std::vector<int> weights;
};

static std::vector<filter> filters(int side, int resized, int cropped)
{
    const double scale = (double)side / resized, support = std::max(1.0, scale);
    const int precision = 1 << 22;
    const int offset = (resized - cropped) / 2;
    std::vector<filter> result(cropped);
    for (int i = 0; i < cropped; ++i) {
        const double center = (i + offset + 0.5) * scale;
        const int start = std::max(0, (int)(center - support + 0.5));
        const int end = std::min(side, (int)(center + support + 0.5));
        double sum = 0;
        std::vector<double> coefficients;
        for (int j = start; j < end; ++j) {
            double weight = std::max(0.0, 1.0 - std::abs((j - center + 0.5) / support));
            coefficients.push_back(weight);
            sum += weight;
        }
        result[i].start = start;
        for (double weight : coefficients)
            result[i].weights.push_back((int)(weight / sum * precision + 0.5));
    }
    return result;
}

static int preprocess(const unsigned char* rgb, int width, int tx, int ty, int side, int resized, ncnn::Mat& input)
{
    const int cropped = input.w;
    const auto kernel = filters(side, resized, cropped);
    const float mean[] = {0.485f, 0.456f, 0.406f};
    const float stddev[] = {0.229f, 0.224f, 0.225f};
    // Pillow округляет до uint8 после каждого прохода.
    std::vector<unsigned char> horizontal((size_t)side * cropped * 3);
    for (int y = 0; y < side; ++y) {
        const unsigned char* row = rgb + ((size_t)(ty + y) * width + tx) * 3;
        for (int x = 0; x < cropped; ++x) {
            const filter& f = kernel[x];
            for (int c = 0; c < 3; ++c) {
                int sum = 1 << 21;
                for (size_t j = 0; j < f.weights.size(); ++j)
                    sum += row[(f.start + j) * 3 + c] * f.weights[j];
                horizontal[((size_t)y * cropped + x) * 3 + c] =
                    (unsigned char)std::min(255, sum >> 22);
            }
        }
    }
    for (int c = 0; c < 3; ++c) {
        ncnn::Mat plane = input.channel(c);
        for (int y = 0; y < cropped; ++y) {
            const filter& f = kernel[y];
            float* dst = plane.row(y);
            for (int x = 0; x < cropped; ++x) {
                int sum = 1 << 21;
                for (size_t j = 0; j < f.weights.size(); ++j)
                    sum += horizontal[((size_t)(f.start + j) * cropped + x) * 3 + c] * f.weights[j];
                dst[x] = (std::min(255, sum >> 22) / 255.f - mean[c]) / stddev[c];
            }
        }
    }
    return 0;
}

struct printguard {
    ncnn::Net net;
    int size, resized;
    std::vector<const char*> in, out;
};

static int analyze(printguard& model,
                   const unsigned char* jpeg, size_t size, struct roi roi,
                   double* score, struct roi* best_tile, const char* printer = nullptr, double snapshot_ms = 0)
{
    const auto t1 = std::chrono::steady_clock::now();
    int width = 0, height = 0, channels = 0;
    unsigned char* rgb = stbi_load_from_memory(jpeg, (int)size, &width, &height, &channels, 3);
    if (!rgb || width <= 0 || height <= 0) {
        stbi_image_free(rgb);
        std::fprintf(stderr, "Invalid JPEG\n");
        return 1;
    }
    const auto t2 = std::chrono::steady_clock::now();
    // Совпадает с crop_frame PrintGuard: округление вниз обеих границ.
    const int x = std::min(width - 1, (int)(roi.x * width / 100.0));
    const int y = std::min(height - 1, (int)(roi.y * height / 100.0));
    const int w = std::max(1, std::min(width, (int)((roi.x + roi.w) * width / 100.0)) - x);
    const int h = std::max(1, std::min(height, (int)((roi.y + roi.h) * height / 100.0)) - y);
    if (w <= 0 || h <= 0) { stbi_image_free(rgb); return 1; }

    // Обрабатываем только заданную область, широкую область разбиваем на квадраты.
    const int side = std::min(w, h);
    const int span = std::min(std::max(w, h), side * 4);
    const int margin = (std::max(w, h) - span) / 2;
    const int count = span <= 1.2 * side ? 1 : std::max(2, (int)std::ceil(((double)span / side - 0.2) / 0.8));
    ncnn::Mat input(model.size, model.size, 3);
    if (input.empty()) { stbi_image_free(rgb); return 1; }
    double maximum = -1;
    if (!score) std::printf("printer=%s jpeg=%dx%d bytes=%zu roi=%d,%d,%d,%d tiles=%d\n",
                printer, width, height, size, x, y, w, h, count);

    for (int i = 0; i < count; i++) {
        const int pos = margin + (count == 1 ? (span - side) / 2 :
                             (int)std::nearbyint(i * ((double)(span - side) / (count - 1))));
        const int tx = x + (w >= h ? pos : 0), ty = y + (h > w ? pos : 0);
        preprocess(rgb, width, tx, ty, side, model.resized, input);
        ncnn::Extractor ex = model.net.create_extractor();
        ncnn::Mat output;
        if (ex.input(model.in[0], input) || ex.extract(model.out[0], output)) {
            stbi_image_free(rgb);
            std::fprintf(stderr, "Inference failed\n");
            return 1;
        }
        // total() учитывает выравнивание памяти; проверяем логическую форму.
        if (output.empty() || output.w != 1 || output.h != 1 || output.d != 1 ||
            output.c != 1 || output.n != 1 || output.elempack != 1 || output.elemsize != sizeof(float)) {
            std::fprintf(stderr, "Unexpected output: shape=%d,%d,%d,%d batch=%d pack=%d elemsize=%zu total=%zu\n",
                         output.w, output.h, output.d, output.c, output.n, output.elempack,
                         output.elemsize, output.total());
            stbi_image_free(rgb);
            return 1;
        }
        // Обе модели уже возвращают калиброванную вероятность.
        const double tile_risk = ((const float*)output.data)[0];
        if (!std::isfinite(tile_risk) || tile_risk < 0 || tile_risk > 1) {
            std::fprintf(stderr, "Invalid probability: %g\n", tile_risk);
            stbi_image_free(rgb);
            return 1;
        }
        if (tile_risk > maximum) {
            maximum = tile_risk;
            if (best_tile)
                *best_tile = {100.f * tx / width, 100.f * ty / height,
                              100.f * side / width, 100.f * side / height};
        }
        if (!score) std::printf("tile=%d region=%d,%d,%d,%d risk=%.9f prediction=%s\n",
                    i + 1, tx, ty, side, side, tile_risk, tile_risk >= 0.5 ? "failure" : "success");
    }
    stbi_image_free(rgb);
    if (score) {
        *score = maximum;
        return 0;
    }
    const auto t3 = std::chrono::steady_clock::now();
    auto millis = [](std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    std::printf("snapshot_ms=%.2f decode_ms=%.2f analysis_ms=%.2f max_risk=%.9f\n",
                snapshot_ms, millis(t1, t2), millis(t2, t3), maximum);
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.compare(0, 6, "VmRSS:") == 0 || line.compare(0, 6, "VmHWM:") == 0)
            std::puts(line.c_str());
    return 0;
}

printguard* printguard_open(const char* param, const char* weights, int light)
{
    std::unique_ptr<printguard> model(new printguard);
    model->size = light ? 256 : 224;
    model->resized = light ? 293 : 256;
    model->net.opt.use_vulkan_compute = false;
    model->net.opt.num_threads = 1;
    model->net.opt.use_fp16_storage = false;
    model->net.opt.use_fp16_packed = false;
    model->net.opt.use_fp16_arithmetic = false;
    if (model->net.load_param(param) || model->net.load_model(weights)) {
        std::fprintf(stderr, "Cannot load PrintGuard model: %s, %s\n", param, weights);
        return nullptr;
    }
    model->in = model->net.input_names();
    model->out = model->net.output_names();
    if (model->in.size() != 1 || model->out.size() != 1) {
        std::fprintf(stderr, "Unexpected model inputs or outputs\n");
        return nullptr;
    }
    return model.release();
}

#ifdef SPAGHETTI_CASCADE
int moonraker_printing(const char* url)
{
    std::vector<unsigned char> data;
    if (std::strncmp(url, "http://", 7) ||
        !snapshot(url, data, "application/json", 4096, 1)) return -1;

    // Запрашиваем только print_stats.state. При ошибке или неизвестном
    // формате ответа не разрешаем захват. Порядок status/eventtime не важен.
    static const std::string state = R"json("status"\s*:\s*\{\s*"print_stats"\s*:\s*\{\s*"state"\s*:\s*"([a-z_]+)"\s*\}\s*\})json";
    static const std::string time = R"json("eventtime"\s*:\s*-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)json";
    static const std::regex response(
        R"json(^\s*\{\s*"result"\s*:\s*\{\s*(?:)json" + time + R"json(\s*,\s*)json" + state +
        "|" + state + R"json(\s*,\s*)json" + time + R"json()\s*\}\s*\}\s*$)json");
    const std::string body(data.begin(), data.end());
    std::smatch match;
    if (!std::regex_match(body, match, response)) return -1;
    const std::string current = match[1].matched ? match[1].str() : match[2].str();
    if (current == "printing") return 1;
    if (current == "paused") return 2;
    if (current == "standby" || current == "complete" ||
        current == "cancelled" || current == "error") return 0;
    return -1;
}

// Запрашиваем список объектов один раз при начале наблюдения.
int moonraker_extruders(const char* url)
{
    const std::string endpoint(url);
    if (endpoint.compare(0, 7, "http://")) return -1;
    const std::string base = endpoint.substr(0, endpoint.find('/', 7));
    std::vector<unsigned char> data;
    if (!snapshot(base + "/printer/objects/list", data, "application/json", 65536, 1)) return -1;
    const std::string body(data.begin(), data.end());
    static const std::regex response(R"json(^\s*\{\s*"result"\s*:\s*\{\s*"objects"\s*:\s*\[\s*((?:"[^"\\]*"\s*(?:,\s*"[^"\\]*"\s*)*)?)\]\s*\}\s*\}\s*$)json");
    std::smatch match;
    if (!std::regex_match(body, match, response)) return -1;
    static const std::regex extruder(R"json("(extruder(?:[0-9]+)?)")json");
    const std::string objects = match[1];
    unsigned count = 0;
    bool primary = false;
    for (std::sregex_iterator it(objects.begin(), objects.end(), extruder), end; it != end; ++it) {
        ++count;
        if ((*it)[1] == "extruder") primary = true;
    }
    return primary ? (int)count : -1;
}

int moonraker_gcode(const char* url, const char* script)
{
    const std::string endpoint(url);
    if (endpoint.compare(0, 7, "http://")) return -1;
    const std::string base = endpoint.substr(0, endpoint.find('/', 7));
    std::string post = "{\"script\":\"";
    for (const unsigned char* s = (const unsigned char*)script; *s; ++s) {
        if (*s < 32) return -1;
        if (*s == '"' || *s == '\\') post += '\\';
        post += (char)*s;
    }
    post += "\"}";
    std::vector<unsigned char> data;
    if (!snapshot(base + "/printer/gcode/script", data, "application/json", 4096, 3, post)) return -1;
    const std::string body(data.begin(), data.end());
    static const std::regex response(R"json(^\s*\{\s*"result"\s*:\s*"ok"\s*\}\s*$)json");
    return std::regex_match(body, response) ? 0 : -1;
}

void printguard_close(printguard* model)
{
    delete model;
}

int printguard_score(printguard* model, const unsigned char* jpeg, size_t size,
                  struct roi roi, double* score, struct roi* best_tile)
{
    return analyze(*model, jpeg, size, roi, score, best_tile);
}


int camera_jpeg(const char* source, unsigned char** jpeg, size_t* size)
{
    std::vector<unsigned char> data;
    if (!snapshot(source, data)) return -1;
    auto* copy = static_cast<unsigned char*>(std::malloc(data.size()));
    if (!copy) return -1;
    std::memcpy(copy, data.data(), data.size());
    *jpeg = copy;
    *size = data.size();
    return 0;
}

#else
int main(int argc, char** argv)
{
    const bool light = argc > 1 && !std::strcmp(argv[1], "--light");
    if (light) { ++argv; --argc; }
    if (argc < 4 || argc > 6) {
        std::fprintf(stderr, "Usage: spaghetti-snapshot [--light] model.param model.bin <ad5m|ad5x|creator5> [url|file.jpg] [ROI:x,y,w,h %%]\n");
        return 2;
    }
    const char* printer = argv[3];
    struct roi roi;
    if (printer_roi(printer, &roi)) {
        std::fprintf(stderr, "Unknown printer: %s\n", printer);
        return 2;
    }
    if (argc == 6) {
        char extra = 0;
        if (std::sscanf(argv[5], "%f,%f,%f,%f%c", &roi.x, &roi.y, &roi.w, &roi.h, &extra) != 4 ||
            !std::isfinite(roi.x) || !std::isfinite(roi.y) || !std::isfinite(roi.w) || !std::isfinite(roi.h) ||
            roi.x < 0 || roi.y < 0 || roi.w <= 0 || roi.h <= 0 ||
            roi.x + roi.w > 100 || roi.y + roi.h > 100) {
            std::fprintf(stderr, "Invalid ROI percentages\n");
            return 2;
        }
    }
    std::unique_ptr<printguard> model(printguard_open(argv[1], argv[2], light));
    if (!model) return 1;
    const std::string source = argc > 4 ? argv[4] : "http://127.0.0.1:8080/?action=snapshot";
    const auto started = std::chrono::steady_clock::now();
    std::vector<unsigned char> jpeg;
    if (!snapshot(source, jpeg)) {
        std::fprintf(stderr, "Cannot load JPEG: %s\n", source.c_str());
        return 1;
    }
    const double snapshot_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();
    return analyze(*model, jpeg.data(), jpeg.size(), roi, nullptr, nullptr, printer, snapshot_ms);
}
#endif
