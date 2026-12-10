#pragma once
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include "blockqueue.h"
#include "buffer.h"

class Log {
public:
    void init(int level, int maxQueueCapacity = 1024);
    static Log* Instance();
    static void FlushLogThread();
    void write(int level, const char* format, ...);
    void flush();

    int GetLevel();
    void SetLevel(int level);
    bool IsOpen() { return isOpen_; }

private:
    struct LogLine {
        std::string day;
        int segment{};
        std::string text;
    };

    Log();
    virtual ~Log();
    void AppendLogLevelTitle_(int level);
    void AsyncWrite_();
    FILE* OpenLogFile_(const char* day, int segment) const;
    void WriteLine_(const char* day, int segment, const char* text);

    static const int MAX_LINES = 50000;
    std::filesystem::path path_;
    std::string day_;
    int lineCount_{0};
    std::string fileDay_;
    int fileSegment_{0};
    bool isOpen_{false};

    Buffer buff_;
    int level_;
    bool isAsync_{false};

    FILE* fp_{nullptr};
    std::unique_ptr<BlockDeque<LogLine>> deque_;
    std::unique_ptr<std::thread> writeThread_;
    std::mutex mutex_;
};

#define LOG_BASE(level, format, ...) \
    do {\
        Log* log = Log::Instance();\
        if (log->IsOpen() && log->GetLevel() <= level) {\
            log->write(level, format, ##__VA_ARGS__); \
            log->flush();\
        }\
    } while(0);

#define LOG_DEBUG(format, ...) do {LOG_BASE(0, format, ##__VA_ARGS__)} while(0);//##_VA_ARGS_代表可变参数，do，while时为了变成整体
#define LOG_INFO(format, ...) do {LOG_BASE(1, format, ##__VA_ARGS__)} while(0);
#define LOG_WARN(format, ...) do {LOG_BASE(2, format, ##__VA_ARGS__)} while(0);
#define LOG_ERROR(format, ...) do {LOG_BASE(3, format, ##__VA_ARGS__)} while(0);
