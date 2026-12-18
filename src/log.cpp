#include "log.h"
#include "file_router.h"
#include <cerrno>
#include <cstdarg>
#include <ctime>
#include <fcntl.h>
#include <stdexcept>
#include <system_error>
#include <sys/time.h>
#include <unistd.h>

Log::Log() = default;

Log::~Log() {
    if (writeThread_ && writeThread_->joinable()) {
        while (!deque_->empty()) {
            deque_->flush();
        }
        deque_->Close();
        writeThread_->join();
    }
    if (fp_) {
        std::fclose(fp_);
    }
}

void Log::init(int level, int maxQueueCapacity) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    ::localtime_r(&now, &local);
    char day[16]{};
    std::strftime(day, sizeof(day), "%Y_%m_%d", &local);

    std::lock_guard<std::mutex> lock(mutex_);
    path_ = FileRouter::Instance().LogDir();
    std::filesystem::create_directories(path_);
    FILE* file = OpenLogFile_(day, 0);
    if (!file) {
        throw std::runtime_error("cannot initialize logs in " + path_.string());
    }
    if (fp_) {
        std::fclose(fp_);
    }
    fp_ = file;
    level_ = level;
    day_ = day;
    lineCount_ = 0;
    fileDay_ = day;
    fileSegment_ = 0;
    if (maxQueueCapacity > 0 && !deque_) {
        deque_ = std::make_unique<BlockDeque<LogLine>>(maxQueueCapacity);
        writeThread_ = std::make_unique<std::thread>(FlushLogThread);
        isAsync_ = true;
    }
    isOpen_ = true;
}

FILE* Log::OpenLogFile_(const char* day, int segment) const {
    std::string name(day);
    if (segment > 0) {
        name += "-" + std::to_string(segment);
    }
    const auto path = path_ / (name + ".log");
    const int fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (fd >= 0) {
        if (FILE* file = ::fdopen(fd, "a")) {
            return file;
        }
        const int error = errno;
        ::close(fd);
        errno = error;
    }
    const auto error = std::error_code(errno, std::generic_category());
    std::fprintf(stderr, "Cannot open log file %s: %s\n", path.c_str(), error.message().c_str());
    return nullptr;
}

void Log::WriteLine_(const char* day, int segment, const char* text) {
    if (fileDay_ != day || fileSegment_ != segment) {
        FILE* file = OpenLogFile_(day, segment);
        if (!file) {
            return;
        }
        std::fclose(fp_);
        fp_ = file;
        fileDay_ = day;
        fileSegment_ = segment;
    }
    std::fputs(text, fp_);
}

void Log::write(int level, const char* format, ...) {
    std::lock_guard<std::mutex> lock(mutex_);
    timeval now{};
    ::gettimeofday(&now, nullptr);
    std::tm local{};
    ::localtime_r(&now.tv_sec, &local);
    char day[16]{};
    std::strftime(day, sizeof(day), "%Y_%m_%d", &local);

    const int prefix = std::snprintf(buff_.BeginWrite(), 128, "%d-%02d-%02d %02d:%02d:%02d.%06ld ",
        local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
        local.tm_hour, local.tm_min, local.tm_sec, now.tv_usec);
    buff_.HasWritten(prefix);
    AppendLogLevelTitle_(level);

    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(buff_.BeginWrite(), buff_.WritableBytes(), format, args);
    va_end(args);
    if (length < 0) {
        buff_.RetrieveAll();
        return;
    }
    if (static_cast<std::size_t>(length) >= buff_.WritableBytes()) {
        buff_.EnsureWriteable(static_cast<std::size_t>(length) + 1);
        va_start(args, format);
        std::vsnprintf(buff_.BeginWrite(), buff_.WritableBytes(), format, args);
        va_end(args);
    }
    buff_.HasWritten(length);
    buff_.Append("\n\0", 2);

    if (day_ != day) {
        day_ = day;
        lineCount_ = 0;
    }
    const int segment = lineCount_++ / MAX_LINES;
    if (isAsync_ && !deque_->full()) {
        deque_->push_back(LogLine{day, segment, buff_.RetrieveAllToStr()});
    } else {
        WriteLine_(day, segment, buff_.Peek());
        buff_.RetrieveAll();
    }
}

void Log::AppendLogLevelTitle_(int level){
    switch (level) {
      case 0:
        buff_.Append("[debug]: ", 9);
        break;
    case 1:
        buff_.Append("[info] : ", 9);
        break;
    case 2:
        buff_.Append("[warn] : ", 9);
        break;
    case 3:
        buff_.Append("[error]: ", 9);
        break;
    default:
        buff_.Append("[info] : ", 9);
        break;
    }
}
 Log* Log::Instance(){
    static Log log;
    return &log;
    //单例模式，保证log唯一
}
void Log::FlushLogThread(){
      Log::Instance()->AsyncWrite_();
}
void Log::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (isAsync_) {
        deque_->flush();
    }
    std::fflush(fp_);
}

int Log::GetLevel() {
    std::lock_guard<std::mutex> lock(mutex_);
    return level_;
}

void Log::SetLevel(int level) {
    std::lock_guard<std::mutex> lock(mutex_);
    level_ = level;
}

void Log::AsyncWrite_() {
    LogLine line;
    while (deque_->pop(line)) {
        std::lock_guard<std::mutex> lock(mutex_);
        WriteLine_(line.day.c_str(), line.segment, line.text.c_str());
    }
}
