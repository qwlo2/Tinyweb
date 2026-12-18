#include "session.h"
#include "log.h"
#include "sha256.h"
#include "sqlconnpool.h"
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <memory>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdexcept>
#include <string_view>

std::string Session::getUser_id(const std::string& username) {
    auto sql = SqlConnPool::Instance()->GetConn();
    if (!sql) {
        return {};
    }
    SqlConnPool::Connection::Statement stmt(mysql_stmt_init(sql.get()), mysql_stmt_close);
    constexpr std::string_view query = "SELECT user_id FROM user WHERE username=? LIMIT 1";
    MYSQL_BIND param{};
    param.buffer_type = MYSQL_TYPE_STRING;
    param.buffer = const_cast<char*>(username.data());
    param.buffer_length = username.size();

    std::uint64_t id = 0;
    MYSQL_BIND result{};
    result.buffer_type = MYSQL_TYPE_LONGLONG;
    result.is_unsigned = true;
    result.buffer = &id;
    if (!stmt || mysql_stmt_prepare(stmt.get(), query.data(), query.size()) != 0 ||
        mysql_stmt_bind_param(stmt.get(), &param) != 0 ||
        mysql_stmt_execute(stmt.get()) != 0 ||
        mysql_stmt_bind_result(stmt.get(), &result) != 0 ||
        mysql_stmt_fetch(stmt.get()) != 0 || id == 0) {
        return {};
    }
    return std::to_string(id);
}

// 会话、分享链接和提取码都使用无填充的 Base64URL。
std::string Session::RandomToken(int bytes) {
    std::string random(bytes, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(random.data()), bytes) != 1) {
        LOG_ERROR("token generation failed");
        return {};
    }
    std::string token(4 * ((bytes + 2) / 3) + 1, '\0');
    EVP_EncodeBlock(reinterpret_cast<unsigned char*>(token.data()),
                    reinterpret_cast<const unsigned char*>(random.data()), bytes);
    token.resize((bytes * 8 + 5) / 6);
    std::replace(token.begin(), token.end(), '+', '-');
    std::replace(token.begin(), token.end(), '/', '_');
    return token;
}

std::optional<std::string> Session::gettoken(const std::string& username) {
    const auto userid = getUser_id(username);
    if (userid.empty()) {
        return std::nullopt;
    }
    auto cookie = RandomToken(32);
    if (cookie.empty()) {
        return std::nullopt;
    }
    const std::string key = "session:" + sha256_hex(cookie);
    auto redis = GetConn();
    if (!redis) {
        return std::nullopt;
    }
    std::unique_ptr<redisReply, decltype(&freeReplyObject)> reply(
        static_cast<redisReply*>(redisCommand(redis.get(), "SET %b %b EX 1800 NX",
            key.data(), key.size(), userid.data(), userid.size())), freeReplyObject);
    if (!reply || reply->type != REDIS_REPLY_STATUS ||
        std::string_view(reply->str, reply->len) != "OK") {
        LOG_ERROR("session creation failed");
        return std::nullopt;
    }
    return cookie;
}

bool Session::versityToken(const std::string& cookie, size_t& user_id) {
    const std::string key = "session:" + sha256_hex(cookie);
    auto redis = GetConn();
    if (!redis) {
        return false;
    }
    std::unique_ptr<redisReply, decltype(&freeReplyObject)> reply(
        static_cast<redisReply*>(redisCommand(redis.get(), "GETEX %b EX 1800",
                                              key.data(), key.size())),
        freeReplyObject);
    redis.reset();

    if (!reply || reply->type != REDIS_REPLY_STRING) {
        return false;
    }
    const char* end = reply->str + reply->len;
    const auto [ptr, ec] = std::from_chars(reply->str, end, user_id);
    return ec == std::errc{} && ptr == end && user_id != 0;
}
bool Session::deleteToken(const std::string& token) {
    auto redis = GetConn();
    if (!redis) {
        return false;
    }

    const std::string key = "session:" + sha256_hex(token);
    auto reply = static_cast<redisReply*>(redisCommand(
        redis.get(),
        "DEL %b",
        key.data(),
        key.size()
    ));
    if (!reply) {
        return false;
    }

    const bool success =
        reply->type == REDIS_REPLY_INTEGER &&
        (reply->integer == 0 || reply->integer == 1);
    freeReplyObject(reply);
    return success;
}
 Session*  Session::Intense(){
     static Session session_;
     return  &session_;
 }

Session::~Session() {
    while (!connQue_.empty()) {
        redisFree(connQue_.front());
        connQue_.pop();
    }
    if (is_inited) {
        sem_destroy(&semId_);
    }
}

std::shared_ptr<redisContext> Session::GetConn() {
    while (sem_wait(&semId_) != 0) {
        if (errno != EINTR) {
            return {};
        }
    }
    redisContext* conn;
    {
        std::lock_guard lock(mutex_);
        conn = connQue_.front();
        connQue_.pop();
    }
    return {conn, [this](redisContext* item) { FreeConn(item); }};
}

void Session::FreeConn(redisContext* conn) {
    {
        std::lock_guard lock(mutex_);
        connQue_.push(conn);
    }
    sem_post(&semId_);
}

void Session::Init(const char* host, int port, int connSize) {
    assert(connSize > 0);
    for (int i = 0; i < connSize; ++i) {
        redisContext* conn = redisConnect(host, port);
        if (!conn || conn->err) {
            std::string message = conn ? conn->errstr : "allocation failed";
            if (conn) {
                redisFree(conn);
            }
            throw std::runtime_error("Redis connection failed: " + message);
        }
        connQue_.push(conn);
    }
    if (sem_init(&semId_, 0, connSize) != 0) {
        throw std::runtime_error("Redis semaphore initialization failed");
    }
    is_inited = true;
    LOG_INFO("Connecting Redis: host=%s, port=%d", host, port);
}
