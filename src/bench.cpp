// (C) 2026 ghzserg https://github.com/ghzserg/zmod
// SPDX-License-Identifier: AGPL-3.0-only
#include "net.h"

#include <sys/resource.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

static void print_memory()
{
    std::ifstream file("/proc/self/status");
    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, 6, "VmRSS:") == 0 ||
            line.compare(0, 6, "VmHWM:") == 0)
            std::puts(line.c_str());
    }
}

int main(int argc, char** argv)
{
    const bool light = argc > 1 && !std::strcmp(argv[1], "--light");
    if (light) { ++argv; --argc; }
    if (argc < 3 || argc > 5) {
        std::fprintf(stderr, "Usage: spaghetti-bench [--light] model.param model.bin [runs [tensor.f32]]\n");
        return 2;
    }

    const int runs = argc >= 4 ? std::atoi(argv[3]) : 20;
    if (runs < 1 || runs > 1000)
        return 2;

    ncnn::Net net;
    net.opt.use_vulkan_compute = false;
    net.opt.num_threads = 1;
    net.opt.use_fp16_storage = false;
    net.opt.use_fp16_packed = false;
    net.opt.use_fp16_arithmetic = false;
    if (net.load_param(argv[1]) != 0 || net.load_model(argv[2]) != 0) {
        std::fprintf(stderr, "Failed to load model\n");
        return 1;
    }

    const std::vector<const char*> inputs = net.input_names();
    const std::vector<const char*> outputs = net.output_names();
    if (inputs.size() != 1 || outputs.size() != 1) {
        std::fprintf(stderr, "Unexpected model I/O: %zu inputs, %zu outputs\n",
                     inputs.size(), outputs.size());
        return 1;
    }

    const int size = light ? 256 : 224;
    ncnn::Mat input(size, size, 3);
    if (input.empty()) return 1;
    input.fill(0.f);
    if (argc == 5) {
        std::ifstream tensor(argv[4], std::ios::binary);
        for (int c = 0; c < 3; ++c) {
            ncnn::Mat plane = input.channel(c);
            if (!tensor.read((char*)plane.data, size * size * sizeof(float))) return 1;
        }
        if (tensor.peek() != EOF) return 1;
    }

    print_memory();
    struct rusage cpu_start, cpu_end;
    const bool cpu_ok = getrusage(RUSAGE_SELF, &cpu_start) == 0;
    const auto start = std::chrono::steady_clock::now();
    size_t elements = 0;
    float risk = -1;

    for (int i = 0; i < runs; ++i) {
        ncnn::Extractor ex = net.create_extractor();
        if (ex.input(inputs[0], input) != 0) {
            std::fprintf(stderr, "Failed to set input\n");
            return 1;
        }

        ncnn::Mat output;
        if (ex.extract(outputs[0], output) != 0) {
            std::fprintf(stderr, "Inference failed\n");
            return 1;
        }

        // total() включает выравнивание памяти, а не только элементы тензора.
        elements = (size_t)output.w * output.h * output.d * output.c * output.elempack * output.n;
        const float* data = static_cast<const float*>(output.data);
        if (output.empty() || elements != 1 || output.elemsize != sizeof(float) ||
            !std::isfinite(data[0]) || data[0] < 0 || data[0] > 1) {
            std::fprintf(stderr, "Invalid probability: shape=%d,%d,%d,%d batch=%d pack=%d elemsize=%zu total=%zu value=%g\n",
                         output.w, output.h, output.d, output.c, output.n, output.elempack,
                         output.elemsize, output.total(), output.empty() || output.elemsize != sizeof(float) ? -1.0 : (double)data[0]);
            return 1;
        }
        risk = data[0];
    }

    const bool cpu_end_ok = getrusage(RUSAGE_SELF, &cpu_end) == 0;
    const double elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("runs=%d output_elements=%zu total_ms=%.2f mean_ms=%.2f\n",
                runs, elements, elapsed, elapsed / runs);
    if (cpu_ok && cpu_end_ok) {
        const double user_ms = (cpu_end.ru_utime.tv_sec - cpu_start.ru_utime.tv_sec) * 1000.0 +
                               (cpu_end.ru_utime.tv_usec - cpu_start.ru_utime.tv_usec) / 1000.0;
        const double system_ms = (cpu_end.ru_stime.tv_sec - cpu_start.ru_stime.tv_sec) * 1000.0 +
                                 (cpu_end.ru_stime.tv_usec - cpu_start.ru_stime.tv_usec) / 1000.0;
        std::printf("cpu_user_ms=%.2f cpu_sys_ms=%.2f cpu_total_ms=%.2f\n",
                    user_ms, system_ms, user_ms + system_ms);
    }
    std::printf("risk=%.9f\n", risk);
    print_memory();
    return elements == 1 ? 0 : 1;
}
