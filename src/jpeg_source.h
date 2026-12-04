// (C) 2026 ghzserg https://github.com/ghzserg/zmod
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

static bool snapshot(const std::string& url, std::vector<unsigned char>& data,
                     const char* accept = "image/jpeg", size_t limit = 8 * 1024 * 1024,
                     int timeout_seconds = 3, const std::string& post = "")
{
    if (url.compare(0, 7, "http://") != 0) {
        // Локальный JPEG для проверки снимков и кадров таймлапса.
        std::ifstream file(url.c_str(), std::ios::binary | std::ios::ate);
        if (!file) return false;
        const std::streamoff size = file.tellg();
        if (size <= 0 || size > 8 * 1024 * 1024) return false;
        data.resize((size_t)size);
        file.seekg(0);
        return (bool)file.read((char*)data.data(), (std::streamsize)size);
    }
    const size_t slash = url.find('/', 7);
    const std::string authority = url.substr(7, slash == std::string::npos ? std::string::npos : slash - 7);
    const size_t colon = authority.find(':');
    const std::string host = authority.substr(0, colon);
    const std::string port = colon == std::string::npos ? "80" : authority.substr(colon + 1);
    if (host.empty() || port.empty()) return false;
    const std::string path = slash == std::string::npos ? "/" : url.substr(slash);

    struct addrinfo hints = {}, *addresses = 0;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &addresses)) return false;
    int fd = -1;
    for (struct addrinfo* a = addresses; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        const struct timeval timeout = {timeout_seconds, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        if (!connect(fd, a->ai_addr, a->ai_addrlen)) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0) return false;

    const std::string req = (post.empty() ? "GET " : "POST ") + path + " HTTP/1.0\r\nHost: " + host +
                            "\r\nAccept: " + accept + "\r\nConnection: close\r\n" +
                            (post.empty() ? "" : "Content-Type: application/json\r\nContent-Length: " +
                             std::to_string(post.size()) + "\r\n") + "\r\n" + post;
    bool ok = true;
    for (size_t off = 0; off < req.size();) {
        const ssize_t n = send(fd, req.data() + off, req.size() - off, 0);
        if (n <= 0) { ok = false; break; }
        off += (size_t)n;
    }
    std::string reply;
    char buf[8192];
    while (ok && reply.size() < limit) {
        const ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0) { ok = false; break; }
        if (!n) break;
        reply.append(buf, (size_t)n);
    }
    close(fd);
    if (!ok || reply.size() >= limit) return false;
    const size_t end = reply.find("\r\n\r\n");
    if (end == std::string::npos || reply.compare(0, 9, "HTTP/1.0 ") && reply.compare(0, 9, "HTTP/1.1 "))
        return false;
    const size_t status = reply.find(" 200 ");
    if (status == std::string::npos || status > reply.find("\r\n")) return false;
    std::string headers = reply.substr(0, end);
    std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (headers.find("transfer-encoding: chunked") != std::string::npos) return false;
    const size_t start = end + 4;
    size_t length = reply.size() - start;
    const size_t cl = headers.find("content-length:");
    if (cl != std::string::npos) {
        const unsigned long declared = std::strtoul(headers.c_str() + cl + 15, 0, 10);
        if (!declared || declared > length) return false;
        length = declared;
    }
    data.assign(reply.begin() + start, reply.begin() + start + length);
    return !data.empty();
}

