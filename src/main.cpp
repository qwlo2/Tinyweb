#include <unistd.h>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include "file_router.h"
#include "webserver.h"

namespace {

int ReadFileThreadCount() {
    const char* configured = std::getenv("TINYWEB_FILE_THREADS");
    if (!configured) {
        return 4;
    }

    const std::string_view value(configured);
    const char* end = value.data() + value.size();
    int threads = 0;
    const auto [ptr, error] = std::from_chars(value.data(), end, threads);
    if (error != std::errc{} || ptr != end || threads < 1 || threads > 32) {
        throw std::invalid_argument("TINYWEB_FILE_THREADS must be a decimal integer from 1 to 32");
    }
    return threads;
}

}  // namespace

int main() {
    /* 守护进程 后台运行 */
    //daemon(1, 0); 
    //线程池先关闭了
    try {
        const int fileThreads = ReadFileThreadCount();
        FileRouter::Instance();
        WebServer server(
            1316, 1, 60000, 4,false,"127.0.0.1",          /* 端口 ET模式 timeoutMs 优雅退出  */
            3306, "tinyweb", "123456", "tinyweb","MYSQL", /* Mysql配置 */
            {.sqlConnections = 4, .redisConnections = 2,
             .ioThreads = 4, .dbThreads = 4, .fileThreads = fileThreads},
            false, 1, 1024);                    /* 日志开关 日志等级 日志异步队列容量 */
        server.Start();
    } catch (const std::exception& error) {
        std::cerr << "Tinywebserver: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
