#include <unistd.h>
#include <cstdlib>
#include <exception>
#include <iostream>
#include "file_router.h"
#include "webserver.h"

int main() {
    /* 守护进程 后台运行 */
    //daemon(1, 0); 
    //线程池先关闭了
    try {
        FileRouter::Instance();
        WebServer server(
            1316, 1, 60000, 4,false,"127.0.0.1",          /* 端口 ET模式 timeoutMs 优雅退出  */
            3306, "tinyweb", "123456", "tinyweb","MYSQL", /* Mysql配置 */
            {.sqlConnections = 4, .redisConnections = 2,
             .ioThreads = 4, .dbThreads = 4, .fileThreads = 4},
            false, 1, 1024);                    /* 日志开关 日志等级 日志异步队列容量 */
        server.Start();
    } catch (const std::exception& error) {
        std::cerr << "Tinywebserver: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
