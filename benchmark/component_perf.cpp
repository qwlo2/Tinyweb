// Local CPU/heap benchmark for requests, responses and object keys. No network I/O.
#include "file_router.h"
#include "httprequest.h"
#include "httpresponse.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string_view>
#include <sys/resource.h>
#include <vector>

namespace {
bool count_allocations = false;
std::size_t allocations = 0, allocated_bytes = 0;
}

// Run allocation counting separately from the timed samples.
void* operator new(std::size_t size) {
    if (count_allocations) {
        ++allocations;
        allocated_bytes += size;
    }
    if (auto* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
using Clock = std::chrono::steady_clock;
constexpr std::string_view kKeep = "GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n";
constexpr std::string_view kClose = "GET /index.html HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
constexpr std::string_view kList = "GET /file HTTP/1.1\r\nHost: localhost\r\nCookie: session=0123456789abcdef0123456789abcdef\r\n\r\n";
constexpr std::string_view kRange = "GET /file/seed.bin HTTP/1.1\r\nHost: localhost\r\nCookie: session=0123456789abcdef0123456789abcdef\r\nRange: bytes=131072-262143\r\n\r\n";
constexpr std::string_view kBrowser = "GET /index.html HTTP/1.1\r\nHost: localhost\r\n"
    "User-Agent: Mozilla/5.0 (X11; Linux x86_64) Gecko/20100101 Firefox/137.0\r\n"
    "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n"
    "Accept-Encoding: gzip, deflate\r\nAccept-Language: zh-CN,zh;q=0.9,en;q=0.8\r\n\r\n";

void Check(bool pass, const char* field) {
    if (!pass) throw std::runtime_error(field);
}
void Append(Buffer& buffer, std::string_view bytes) { buffer.Append(bytes.data(), bytes.size()); }
void Verify() {
    Buffer buffer(32);
    HttpRequest request;
    Append(buffer, kList.substr(0, 19));
    Check(request.parse(buffer) == ParseResult::Incomplete, "partial line");
    Append(buffer, kList.substr(19, 40));
    Check(request.parse(buffer) == ParseResult::Incomplete, "partial header");
    Append(buffer, kList.substr(59));
    Append(buffer, kClose);
    Check(request.parse(buffer) == ParseResult::Complete, "list parsed");
    Check(request.route() == RouteType::FileList && request.IsKeepAlive(), "list route and keepalive");
    const std::string session = "0123456789abcdef0123456789abcdef";
    Check(request.get_cookie("session") == session, "cookie value");
    Check(buffer.ReadableBytes() == kClose.size(), "pipeline remainder");
    request.Init();
    Check(request.parse(buffer) == ParseResult::Complete && !request.IsKeepAlive(), "close parsed");
    Append(buffer, kRange);
    request.Init();
    Check(request.parse(buffer) == ParseResult::Complete && request.route() == RouteType::Download, "range route");
    Check(request.Getheader("range") == "bytes=131072-262143", "range header");

    auto parse = [&](std::string_view bytes) {
        buffer.RetrieveAll();
        request.Init();
        Append(buffer, bytes);
        return request.parse(buffer);
    };
    Check(parse("GET / HTTP/1.0\r\nHOST:\t first \t\r\nhost: second\r\nConnection: KEEP-ALIVE\r\n\r\n")
              == ParseResult::Complete, "trim and duplicate ordinary field");
    Check(request.Getheader("host") == "second" && request.IsKeepAlive() && request.getpath() == "/index.html",
          "duplicate/header case/default path");
    Check(parse("POST /login.html HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                "Content-Length: 17\r\n\r\nusername=ab&pwd=x") == ParseResult::Complete, "form parsed");
    Check(request.GetPost("username") == "ab" && request.GetPost("pwd") == "x", "form content");
    Check(parse("POST /file HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=tinyweb-fixture\r\n"
                "Content-Length: 3\r\n\r\nabc") == ParseResult::Complete, "upload header parsed");
    Check(request.route() == RouteType::Upload && request.Getheader("content-type") == "multipart/form-data"
          && request.Getheader("boundary") == "tinyweb-fixture" && buffer.ReadableBytes() == 3, "upload delegation");
    Check(parse("GET / HTTP/1.1\r\nBad Name: value\r\n\r\n") == ParseResult::BadRequest, "header-name check");
    Check(parse("GET / HTTP/1.1\r\nContent-Length: x\r\n\r\n") == ParseResult::BadRequest, "length parsing");

    constexpr std::string_view share_token = "Abcd_1234";
    const auto check_route = [&](std::string_view method, std::string_view path,
                                 RouteType route, std::string_view token = {}) {
        const auto message = std::string(method) + " " + std::string(path) + " HTTP/1.1\r\n\r\n";
        Check(parse(message) == ParseResult::Complete, "share request parsed");
        Check(request.route() == route && request.route_token() == token, "share route and token");
    };
    check_route("GET", "/share", RouteType::ShareList);
    check_route("POST", "/share", RouteType::ShareCreate);
    check_route("GET", "/share/", RouteType::Normal);
    check_route("POST", "/share/", RouteType::Normal);
    check_route("GET", "/share/Abcd_1234", RouteType::ShareAccess, share_token);
    check_route("GET", "/share/Abcd_1234/download", RouteType::ShareDownload, share_token);
    check_route("POST", "/share/Abcd_1234/verify", RouteType::ShareVerify, share_token);
    check_route("GET", "/share/Abcd_1234/verify", RouteType::Normal);
    check_route("GET", "/share/Abcd_1234/", RouteType::Normal);

    const std::string identifier = "abcd" + std::string(60, '0');
    Check(FileRouter::ObjectKey(identifier) == "data/object/ab/cd/" + identifier, "canonical object key");
    Check(FileRouter::ObjectKey(std::string(64, 'A')).empty(), "identifier validation");
}

template <typename Operation>
void Measure(const char* name, Operation operation, unsigned batches, unsigned batch_size) {
    unsigned long long checksum = 0;
    for (unsigned i = 0; i < batch_size * 16; ++i) checksum += operation(i);
    std::vector<double> samples;
    samples.reserve(batches);
    rusage start_cpu{}, end_cpu{};
    getrusage(RUSAGE_SELF, &start_cpu);
    const auto all_start = Clock::now();
    for (unsigned i = 0; i < batches; ++i) {
        const auto start = Clock::now();
        for (unsigned j = 0; j < batch_size; ++j) checksum += operation(i * batch_size + j);
        samples.push_back(std::chrono::duration<double, std::nano>(Clock::now() - start).count() / batch_size);
    }
    const auto elapsed = std::chrono::duration<double>(Clock::now() - all_start).count();
    getrusage(RUSAGE_SELF, &end_cpu);
    const auto seconds = [](timeval t) { return t.tv_sec + t.tv_usec / 1000000.0; };
    const auto cpu = seconds(end_cpu.ru_utime) + seconds(end_cpu.ru_stime)
                   - seconds(start_cpu.ru_utime) - seconds(start_cpu.ru_stime);
    allocations = allocated_bytes = 0;
    count_allocations = true;
    for (unsigned i = 0; i < batch_size * 16; ++i) checksum += operation(i);
    count_allocations = false;
    std::sort(samples.begin(), samples.end());
    const auto pct = [&](std::size_t p) { return samples[(p * samples.size() + 99) / 100 - 1]; };
    const double operations = static_cast<double>(batches) * batch_size;
    std::printf("%s,%.1f,%.1f,%.1f,%.0f,%.1f,%.1f,%ld,%.2f,%.2f,%llu\n",
        name, pct(50), pct(95), pct(99), operations / elapsed, cpu / operations * 1e9,
        cpu / elapsed * 100, end_cpu.ru_maxrss, allocations / (batch_size * 16.0),
        allocated_bytes / (batch_size * 16.0), checksum);
}
}  // namespace

int main(int argc, char** argv) {
    Verify();
    HttpResponse response;
    Buffer output;
    std::string homepagePath = "/index.html", emptyPath;
    const auto homepage = [&](unsigned) {
        output.RetrieveAll();
        response.Init(BENCH_RESOURCES, homepagePath, true, 200);
        response.MakeResponse(output, responseResult::Complete);
        return output.ReadableBytes();
    };
    const auto json = [&](unsigned) {
        output.RetrieveAll();
        response.Init(BENCH_RESOURCES, emptyPath, false, 200);
        response.set_filed("body", std::string(1024, 'x'));
        response.MakeResponse(output, responseResult::Json);
        return output.ReadableBytes();
    };
    const auto range = [&](unsigned) {
        output.RetrieveAll();
        response.Init(BENCH_RESOURCES, emptyPath, true, 206);
        response.set_filed("filename", "seed.bin");
        response.set_filed("Accept-Ranges", "bytes");
        response.set_filed("Content-Range", "bytes 131072-262143/262144");
        response.set_filed("Content-Length: ", "131072");
        response.MakeResponse(output, responseResult::Download);
        return output.ReadableBytes();
    };
    homepage(0);
    Check(response.getFileLen() > 0 && output.RetrieveAllToStr() ==
          "HTTP/1.1 200 OK\r\nConnection:keep-alive\r\nKeep-alive:max=6,timeout=120\r\n"
          "Content-Type: text/html\r\nContent-Length:" + std::to_string(response.getFileLen()) + "\r\n\r\n",
          "static response");
    json(0);
    Check(response.getFileLen() == 0 && output.RetrieveAllToStr() ==
          "HTTP/1.1 200 OK\r\nConnection:close\r\nContent-Type: application/json; charset=utf-8\r\n"
          "Content-Length: 1024\r\n\r\n" + std::string(1024, 'x'), "body response");
    range(0);
    Check(output.RetrieveAllToStr() ==
          "HTTP/1.1 206 Partial Content\r\nConnection:keep-alive\r\nKeep-alive:max=6,timeout=120\r\n"
          "Content-Type: application/octet-stream\r\nAccept-Ranges:bytes\r\n"
          "Content-Range:bytes 131072-262143/262144\r\nContent-Length: 131072\r\n"
          "Content-Disposition: attachment; filename=\"seed.bin\"\r\n\r\n", "range response");
    std::string missing = "/missing/file.css";
    response.Init(BENCH_RESOURCES, missing, false, 200);
    response.MakeResponse(output, responseResult::Complete);
    Check(response.getFileLen() > 0 && output.RetrieveAllToStr() ==
          "HTTP/1.1 404 Not Found\r\nConnection:close\r\nContent-Type: text/html\r\nContent-Length:" +
          std::to_string(response.getFileLen()) + "\r\n\r\n", "missing static file");
    response.Init(BENCH_RESOURCES, emptyPath, false, 416);
    response.set_filed("Content-Range", "bytes */262144");
    response.MakeResponse(output, responseResult::RangeError);
    Check(output.RetrieveAllToStr().starts_with(
          "HTTP/1.1 416 Range Not Satisfiable\r\nConnection:close\r\nContent-Type: text/html\r\n"
          "Content-Range:bytes */262144\r\nContent-Length:"), "invalid range");
    std::array<std::string, 256> identifiers;
    constexpr std::string_view hex = "0123456789abcdef";
    for (unsigned i = 0; i < identifiers.size(); ++i) {
        auto& identifier = identifiers[i];
        identifier.resize(64);
        unsigned state = i + 1;
        for (char& ch : identifier) {
            state = state * 1664525u + 1013904223u;
            ch = hex[(state >> 24) & 15];
        }
    }
    for (const auto& identifier : identifiers) {
        const auto expected = "data/object/" + identifier.substr(0, 2) + "/" + identifier.substr(2, 2) + "/" + identifier;
        Check(FileRouter::ObjectKey(identifier) == expected, "object-key corpus");
    }
    if (argc == 2 && std::strcmp(argv[1], "--verify") == 0) {
        std::puts("component correctness checks passed");
        return 0;
    }
    std::puts("scenario,p50_ns_batch_per_op,p95_ns_batch_per_op,p99_ns_batch_per_op,ops_per_s,cpu_ns_per_op,cpu_pct,rss_hwm_kib,allocs_per_op,alloc_bytes_per_op,checksum");
    HttpRequest request;
    Buffer buffer(1024);
    const auto run = [&](std::string_view message) {
        return [&, message](unsigned) {
            request.Init();
            Append(buffer, message);
            Check(request.parse(buffer) == ParseResult::Complete && buffer.ReadableBytes() == 0, "timed parse");
            return request.getpath().size() + static_cast<unsigned>(request.route());
        };
    };
    Measure("keep", run(kKeep), 1024, 512);
    Measure("close", run(kClose), 1024, 512);
    Measure("list_cookie", run(kList), 1024, 512);
    Measure("download_range", run(kRange), 1024, 512);
    Measure("browser_headers", run(kBrowser), 1024, 512);
    Measure("response_home", homepage, 1024, 512);
    Measure("response_body_1k", json, 1024, 512);
    Measure("response_range", range, 1024, 512);

    Measure("object_key", [&](unsigned i) {
        const auto key = FileRouter::ObjectKey(identifiers[i % identifiers.size()]);
        return key.size() + static_cast<unsigned char>(key.front());
    }, 1024, 512);
}
