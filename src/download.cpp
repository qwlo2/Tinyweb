#include "download.h"
#include "file_router.h"
#include "log.h"
#include "sqlconnpool.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <string_view>
#include <strings.h>
#include <fcntl.h>
#include <memory>
#include <mysql/field_types.h>
#include <sys/sendfile.h>
#include <mysql/mysql.h>
#include <string>
#include <unistd.h>

namespace {
bool ParseRangeNumber(std::string_view text, size_t& value) {
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && ptr == text.data() + text.size();
}
}

void Download::set_request(std::string name, std::optional<std::string> range) {
    filename = std::move(name);
    range_header = std::move(range);
}

 void Download::init(){
         inited = false;
         filename={};
          user_id=-1;
           file_size=0;
           offset=0; 
           if (fileFd>=0) {
              close(fileFd);
           }
           fileFd=-1;

            range_header={};
            range_start=0;
            range_end=0;
            remaining=0;
            //partial=false;
 }
  Download::~Download(){
      if (fileFd>=0) {
              close(fileFd);
           }
  }
size_t& Download::get_userid(){
   return user_id;
}
DownloadResult   Download::openfile(){
    auto conn = SqlConnPool::Instance()->Acquire();
    if (!conn) {
        return DownloadResult::Error;
    }
    auto* stmt = conn->prepare(conn->download,
        "SELECT o.file_size,o.storage_path FROM `file` f "
        "JOIN object o ON o.object_id=f.object_id WHERE f.user_id=? AND f.file_name=?");
    if (!stmt) {
        return DownloadResult::Error;
    }

    std::uint64_t uid = user_id;
    MYSQL_BIND params[2]{};
    params[0].buffer_type = MYSQL_TYPE_LONGLONG;
    params[0].is_unsigned = true;
    params[0].buffer = &uid;
    params[1].buffer_type = MYSQL_TYPE_STRING;
    params[1].buffer = filename.data();
    params[1].buffer_length = filename.size();

    std::uint64_t file_size_db = 0;
    std::array<char, 84> storage_key{};
    unsigned long storage_key_length = 0;
    MYSQL_BIND result[2]{};
    result[0].buffer_type = MYSQL_TYPE_LONGLONG;
    result[0].buffer = &file_size_db;
    result[0].is_unsigned = true;
    result[1].buffer_type = MYSQL_TYPE_STRING;
    result[1].buffer = storage_key.data();
    result[1].buffer_length = storage_key.size();
    result[1].length = &storage_key_length;

    if (mysql_stmt_bind_param(stmt, params) != 0 ||
        mysql_stmt_bind_result(stmt, result) != 0 ||
        mysql_stmt_execute(stmt) != 0) {
        return DownloadResult::Error;
    }
    const int fetched = mysql_stmt_fetch(stmt);
    if (mysql_stmt_free_result(stmt) != 0 || fetched != 0 ||
        storage_key_length > storage_key.size()) {
        return DownloadResult::Error;
    }
    conn.reset();
     const auto file_path = FileRouter::Instance().ResolveObject(
         std::string_view(storage_key.data(), storage_key_length));
     if (file_path.empty()) {
         return DownloadResult::Error;
     }
    file_size = file_size_db;
    remaining = file_size;
    if (range_header) {
        std::string_view range = *range_header;
        if (file_size == 0 || range.size() < 6 || strncasecmp(range.data(), "bytes=", 6) != 0) {
            return DownloadResult::RangeError;
        }
        range.remove_prefix(6);
        const auto dash = range.find('-');
        if (dash == std::string_view::npos) {
            return DownloadResult::RangeError;
        }
        const auto end = range.substr(dash + 1);
        range_end = file_size - 1;
        if (dash == 0) {
            size_t suffix;
            if (!ParseRangeNumber(end, suffix) || suffix == 0) {
                return DownloadResult::RangeError;
            }
            offset = file_size - std::min(suffix, file_size);
        } else {
            if (!ParseRangeNumber(range.substr(0, dash), offset) ||
                (!end.empty() && !ParseRangeNumber(end, range_end))) {
                return DownloadResult::RangeError;
            }
            range_end = std::min(range_end, file_size - 1);
            if (offset > range_end) {
                return DownloadResult::RangeError;
            }
        }
        range_start = offset;
        remaining = range_end - offset + 1;
    }
        fileFd=::open(file_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fileFd<0 ) {
           return DownloadResult::Error;
        }
         return DownloadResult::Finished;
//  mysql_stmt_prepare()
//         ↓
// mysql_stmt_bind_param()   // 绑定输入参数
//         ↓
// mysql_stmt_execute()
//         ↓
// mysql_stmt_bind_result()  // 绑定结果缓冲区
//         ↓
// mysql_stmt_store_result() // 可选：先把结果集缓存到客户端
//         ↓
// mysql_stmt_fetch()        // 一行一行取
}
DownloadResult Download::handle_down(int sockfd) {
    // 单轮最多发送 256 KiB，短写后只提交本轮剩余预算。
    constexpr size_t max_send = 256 * 1024;
    size_t budget = std::min(max_send, remaining);
    off_t position = static_cast<off_t>(offset);
    while (budget > 0) {
        const ssize_t sent = ::sendfile(sockfd, fileFd, &position, budget);
        if (sent > 0) {
            offset = static_cast<size_t>(position);
            remaining -= sent;
            budget -= sent;
            continue;
        }
        if (sent == 0) {
            return DownloadResult::Error;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return DownloadResult::NeedWrite;
        }
        return DownloadResult::Error;
    }
    return remaining == 0 ? DownloadResult::Finished : DownloadResult::NeedWrite;
}

size_t Download::get_content_length(){
    return  remaining;
}
size_t Download::get_file_size(){
  return  file_size;
}
size_t Download::get_range_start(){
  return  range_start;
}
size_t Download::get_range_end(){
  return  range_end;
}
 bool Download::get_range_valid(){
  return range_header.has_value();
 }
std::string Download::get_filename(){
    return filename;
}
bool Download::share_init(size_t file_id) {
    auto sql = SqlConnPool::Instance()->GetConn();
    const std::string query = "SELECT user_id,file_name FROM file WHERE file_id=" +
        std::to_string(file_id);
    if (!sql || mysql_query(sql.get(), query.c_str()) != 0) {
        return false;
    }
    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> result(
        mysql_store_result(sql.get()), mysql_free_result);
    MYSQL_ROW row = result ? mysql_fetch_row(result.get()) : nullptr;
    if (!row) {
        return false;
    }
    user_id = std::strtoull(row[0], nullptr, 10);
    filename.assign(row[1], mysql_fetch_lengths(result.get())[1]);
    return true;
}
