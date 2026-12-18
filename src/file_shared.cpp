#include "file_shared.h"
#include "log.h"
#include "session.h"
#include "sha256.h"
#include "sqlconnpool.h"
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mysql/mysql.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Statement = SqlConnPool::Connection::Statement;
using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;

File_shared* File_shared::Instance() {
    static File_shared share;
    return &share;
}

std::optional<std::pair<std::string, std::string>> File_shared::share_file(
    bool has_code, std::size_t user_id, const std::string& filename, std::string_view time) {
    bool permanent = time == "null";
    unsigned int days = 0;
    if (!permanent) {
        const auto [end, error] = std::from_chars(time.data(), time.data() + time.size(), days);
        if (error != std::errc{} || end != time.data() + time.size()) {
            return std::nullopt;
        }
    }
    auto token = Session::RandomToken(16);
    auto code = has_code ? Session::RandomToken(4) : std::string{};
    if (token.empty() || (has_code && code.empty())) {
        return std::nullopt;
    }

    auto mysql = SqlConnPool::Instance()->GetConn();
    if (!mysql) {
        return std::nullopt;
    }
    Statement stmt(mysql_stmt_init(mysql.get()), mysql_stmt_close);
    constexpr std::string_view sql =
        "INSERT INTO share (share_token, file_id, code_hash, expire_time) "
        "SELECT ?, file_id, ?, DATE_ADD(NOW(), INTERVAL ? DAY) FROM file "
        "WHERE user_id = ? AND file_name = ?";
    MYSQL_BIND params[5]{};
    params[0].buffer_type = MYSQL_TYPE_STRING;
    params[0].buffer = token.data();
    params[0].buffer_length = token.size();
    params[1].buffer_type = has_code ? MYSQL_TYPE_STRING : MYSQL_TYPE_NULL;
    params[1].buffer = code.data();
    params[1].buffer_length = code.size();
    params[2].buffer_type = permanent ? MYSQL_TYPE_NULL : MYSQL_TYPE_LONG;
    params[2].buffer = &days;
    params[2].is_unsigned = true;
    std::uint64_t uid = user_id;
    params[3].buffer_type = MYSQL_TYPE_LONGLONG;
    params[3].buffer = &uid;
    params[3].is_unsigned = true;
    params[4].buffer_type = MYSQL_TYPE_STRING;
    params[4].buffer = const_cast<char*>(filename.data());
    params[4].buffer_length = filename.size();
    if (!stmt || mysql_stmt_prepare(stmt.get(), sql.data(), sql.size()) != 0 ||
        mysql_stmt_bind_param(stmt.get(), params) != 0 || mysql_stmt_execute(stmt.get()) != 0 ||
        mysql_stmt_affected_rows(stmt.get()) != 1) {
        return std::nullopt;
    }
    return std::make_pair(std::move(token), std::move(code));
}

std::optional<bool> File_shared::access_share(const std::string& token,
                                              std::optional<std::string_view> code) {
    // 路由已检查字符集。访问和验证沿用原有 32 字符上限。
    if (token.size() > 32) {
        return std::nullopt;
    }
    std::uint64_t share_id = 0;
    bool public_share = false;
    {
        auto mysql = SqlConnPool::Instance()->GetConn();
        if (!mysql) {
            return std::nullopt;
        }
        Statement stmt(mysql_stmt_init(mysql.get()), mysql_stmt_close);
        constexpr std::string_view sql =
            "SELECT share_id,code_hash FROM share WHERE share_token=? "
            "AND (expire_time IS NULL OR expire_time > NOW())";
        MYSQL_BIND param{};
        param.buffer_type = MYSQL_TYPE_STRING;
        param.buffer = const_cast<char*>(token.data());
        param.buffer_length = token.size();

        std::array<char, 6> stored_code;
        unsigned long length = 0;
        MYSQL_BIND result[2]{};
        result[0].buffer_type = MYSQL_TYPE_LONGLONG;
        result[0].buffer = &share_id;
        result[0].is_unsigned = true;
        result[1].buffer_type = MYSQL_TYPE_STRING;
        result[1].buffer = stored_code.data();
        result[1].buffer_length = stored_code.size();
        result[1].length = &length;
        result[1].is_null = &public_share;
        if (!stmt || mysql_stmt_prepare(stmt.get(), sql.data(), sql.size()) != 0 ||
            mysql_stmt_bind_param(stmt.get(), &param) != 0 ||
            mysql_stmt_execute(stmt.get()) != 0 ||
            mysql_stmt_bind_result(stmt.get(), result) != 0 || mysql_stmt_fetch(stmt.get()) != 0) {
            return std::nullopt;
        }
        if (!public_share) {
            if (!code) {
                return true;
            }
            if (*code != std::string_view(stored_code.data(), length)) {
                return std::nullopt;
            }
        }
    }

    const auto key = "share_auth:" + sha256_hex(token);
    const auto value = std::to_string(share_id);
    auto redis = Session::Intense()->GetConn();
    if (!redis) {
        return std::nullopt;
    }
    Reply reply(static_cast<redisReply*>(redisCommand(redis.get(), "SET %b %b EX 1800",
        key.data(), key.size(), value.data(), value.size())), freeReplyObject);
    if (!reply || reply->type != REDIS_REPLY_STATUS ||
        std::string_view(reply->str, reply->len) != "OK") {
        LOG_ERROR("share_auth creation failed");
        return std::nullopt;
    }
    return !public_share;
}

bool File_shared::versity_doenload(std::size_t& file_id, const std::string& auth_hash) {
    std::uint64_t share_id = 0;
    {
        auto redis = Session::Intense()->GetConn();
        if (!redis) {
            return false;
        }
        Reply reply(static_cast<redisReply*>(redisCommand(redis.get(), "GET %b",
            auth_hash.data(), auth_hash.size())), freeReplyObject);
        if (!reply || reply->type != REDIS_REPLY_STRING) {
            return false;
        }
        const char* end = reply->str + reply->len;
        const auto [ptr, ec] = std::from_chars(reply->str, end, share_id);
        if (ec != std::errc{} || ptr != end || share_id == 0) {
            return false;
        }
    }

    // Redis 授权存续期间，分享可能已取消或过期。
    auto mysql = SqlConnPool::Instance()->GetConn();
    const std::string sql = "SELECT share_token,file_id FROM share WHERE share_id=" +
        std::to_string(share_id) + " AND (expire_time IS NULL OR expire_time > NOW())";
    if (!mysql || mysql_query(mysql.get(), sql.c_str()) != 0) {
        return false;
    }
    std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> result(
        mysql_store_result(mysql.get()), mysql_free_result);
    MYSQL_ROW row = result ? mysql_fetch_row(result.get()) : nullptr;
    if (!row || "share_auth:" + sha256_hex(row[0]) != auth_hash) {
        return false;
    }
    file_id = std::strtoull(row[1], nullptr, 10);
    return true;
}

std::optional<std::vector<ShareListItem>> File_shared::list_shares(
    std::size_t current_user_id) {
    auto mysql = SqlConnPool::Instance()->GetConn();
    if (!mysql) {
        return std::nullopt;
    }

    const std::string sql =
        "SELECT f.file_name,s.share_token,(s.code_hash IS NOT NULL),"
        "DATE_FORMAT(s.expire_time,'%Y-%m-%d %H:%i:%s'),"
        "DATE_FORMAT(s.created_at,'%Y-%m-%d %H:%i:%s') "
        "FROM share AS s JOIN `file` AS f ON f.file_id=s.file_id "
        "WHERE f.user_id=? ORDER BY s.created_at DESC;";
    Statement stmt(mysql_stmt_init(mysql.get()), mysql_stmt_close);
    if (!stmt) {
        return std::nullopt;
    }

    std::uint64_t user_id_value = current_user_id;
    MYSQL_BIND param{};
    param.buffer_type = MYSQL_TYPE_LONGLONG;
    param.buffer = &user_id_value;
    param.is_unsigned = true;
    if (mysql_stmt_prepare(stmt.get(), sql.data(),
                           static_cast<unsigned long>(sql.size())) != 0 ||
        mysql_stmt_bind_param(stmt.get(), &param) != 0 ||
        mysql_stmt_execute(stmt.get()) != 0) {
        return std::nullopt;
    }

    std::array<char, 1021> file_name{};
    unsigned long file_name_length = 0;
    std::array<char, 65> share_token{};
    unsigned long share_token_length = 0;
    unsigned char has_code_value = 0;
    std::array<char, 20> expire_time{};
    unsigned long expire_time_length = 0;
    bool expire_time_is_null = false;
    std::array<char, 20> created_at{};
    unsigned long created_at_length = 0;
    MYSQL_BIND result[5]{};
    result[0].buffer_type = MYSQL_TYPE_STRING;
    result[0].buffer = file_name.data();
    result[0].buffer_length = file_name.size();
    result[0].length = &file_name_length;
    result[1].buffer_type = MYSQL_TYPE_STRING;
    result[1].buffer = share_token.data();
    result[1].buffer_length = share_token.size();
    result[1].length = &share_token_length;
    result[2].buffer_type = MYSQL_TYPE_TINY;
    result[2].buffer = &has_code_value;
    result[2].is_unsigned = true;
    result[3].buffer_type = MYSQL_TYPE_STRING;
    result[3].buffer = expire_time.data();
    result[3].buffer_length = expire_time.size();
    result[3].length = &expire_time_length;
    result[3].is_null = &expire_time_is_null;
    result[4].buffer_type = MYSQL_TYPE_STRING;
    result[4].buffer = created_at.data();
    result[4].buffer_length = created_at.size();
    result[4].length = &created_at_length;

    if (mysql_stmt_bind_result(stmt.get(), result) != 0 ||
        mysql_stmt_store_result(stmt.get()) != 0) {
        return std::nullopt;
    }

    std::vector<ShareListItem> shares;
    for (;;) {
        const int fetch_result = mysql_stmt_fetch(stmt.get());
        if (fetch_result == MYSQL_NO_DATA) {
            break;
        }
        if (fetch_result != 0) {
            return std::nullopt;
        }
        ShareListItem item;
        item.file_name.assign(file_name.data(), file_name_length);
        item.share_token.assign(share_token.data(), share_token_length);
        item.has_code = has_code_value != 0;
        if (!expire_time_is_null) {
            item.expire_time = std::string(expire_time.data(),
                                           expire_time_length);
        }
        item.created_at.assign(created_at.data(), created_at_length);
        shares.push_back(std::move(item));
    }
    return shares;
}

bool File_shared::cancel_share(std::size_t current_user_id,
                               const std::string& filename,
                               const std::string& created_at) {
    auto mysql = SqlConnPool::Instance()->GetConn();
    if (!mysql) {
        return false;
    }

    const std::string select_sql =
        "SELECT s.share_id "
        "FROM share AS s JOIN `file` AS f ON f.file_id=s.file_id "
        "WHERE f.user_id=? AND f.file_name=? "
        "AND DATE_FORMAT(s.created_at,'%Y-%m-%d %H:%i:%s')=? "
        "LIMIT 2;";
    Statement select_stmt(mysql_stmt_init(mysql.get()), mysql_stmt_close);
    if (!select_stmt) {
        return false;
    }

    std::uint64_t user_id_value = current_user_id;
    unsigned long filename_length =
        static_cast<unsigned long>(filename.size());
    unsigned long created_at_length =
        static_cast<unsigned long>(created_at.size());
    MYSQL_BIND select_params[3]{};
    select_params[0].buffer_type = MYSQL_TYPE_LONGLONG;
    select_params[0].buffer = &user_id_value;
    select_params[0].is_unsigned = true;
    select_params[1].buffer_type = MYSQL_TYPE_STRING;
    select_params[1].buffer = const_cast<char*>(filename.data());
    select_params[1].buffer_length = filename_length;
    select_params[1].length = &filename_length;
    select_params[2].buffer_type = MYSQL_TYPE_STRING;
    select_params[2].buffer = const_cast<char*>(created_at.data());
    select_params[2].buffer_length = created_at_length;
    select_params[2].length = &created_at_length;

    if (mysql_stmt_prepare(select_stmt.get(), select_sql.data(),
                           static_cast<unsigned long>(select_sql.size())) != 0 ||
        mysql_stmt_bind_param(select_stmt.get(), select_params) != 0 ||
        mysql_stmt_execute(select_stmt.get()) != 0 ||
        mysql_stmt_store_result(select_stmt.get()) != 0 ||
        mysql_stmt_num_rows(select_stmt.get()) != 1) {
        return false;
    }

    std::uint64_t share_id = 0;
    MYSQL_BIND select_result{};
    select_result.buffer_type = MYSQL_TYPE_LONGLONG;
    select_result.buffer = &share_id;
    select_result.is_unsigned = true;
    if (mysql_stmt_bind_result(select_stmt.get(), &select_result) != 0 ||
        mysql_stmt_fetch(select_stmt.get()) != 0 || share_id == 0) {
        return false;
    }
    select_stmt.reset();

    const std::string delete_sql =
        "DELETE FROM share WHERE share_id=?;";
    Statement delete_stmt(mysql_stmt_init(mysql.get()), mysql_stmt_close);
    if (!delete_stmt) {
        return false;
    }

    MYSQL_BIND delete_param{};
    delete_param.buffer_type = MYSQL_TYPE_LONGLONG;
    delete_param.buffer = &share_id;
    delete_param.is_unsigned = true;
    return mysql_stmt_prepare(delete_stmt.get(), delete_sql.data(),
                              static_cast<unsigned long>(delete_sql.size())) == 0 &&
           mysql_stmt_bind_param(delete_stmt.get(), &delete_param) == 0 &&
           mysql_stmt_execute(delete_stmt.get()) == 0 &&
           mysql_stmt_affected_rows(delete_stmt.get()) == 1;
}
