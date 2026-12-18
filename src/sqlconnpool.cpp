#include "sqlconnpool.h"
#include "log.h"
#include <cerrno>
#include <stdexcept>
#include <utility>

SqlConnPool::SqlConnPool() = default;
SqlConnPool::~SqlConnPool() {
    while (!connQue_.empty()) {
        connQue_.pop();
    }
    if (is_inited) {
        sem_destroy(&semId_);
    }
    mysql_library_end();
}

SqlConnPool* SqlConnPool::Instance() {
    static SqlConnPool pool;
    return &pool;
}

MYSQL_STMT* SqlConnPool::Connection::prepare(Statement& slot, std::string_view sql) {
    if (!slot) {
        Statement stmt(mysql_stmt_init(db.get()), mysql_stmt_close);
        if (!stmt || mysql_stmt_prepare(stmt.get(), sql.data(), sql.size()) != 0) {
            return nullptr;
        }
        slot = std::move(stmt);
    }
    return slot.get();
}

std::shared_ptr<SqlConnPool::Connection> SqlConnPool::Acquire() {
    if (!is_inited) {
        return {};
    }
    while (sem_wait(&semId_) != 0) {
        if (errno != EINTR) {
            return {};
        }
    }
    std::unique_ptr<Connection> conn;
    {
        std::lock_guard lock(mutex_);
        conn = std::move(connQue_.front());
        connQue_.pop();
    }
    return {conn.release(), [this](Connection* item) {
        {
            std::lock_guard lock(mutex_);
            connQue_.emplace(item);
        }
        sem_post(&semId_);
    }};
}

std::shared_ptr<MYSQL> SqlConnPool::GetConn() {
    auto conn = Acquire();
    if (!conn) {
        return {};
    }
    MYSQL* db = conn->db.get();
    return {std::move(conn), db};
}

int SqlConnPool::GetFreeConnCount() {
    std::lock_guard lock(mutex_);
    return static_cast<int>(connQue_.size());
}

void SqlConnPool::Init(const char* host, int port, const char* user, const char* pwd,
                       const char* dbName, int connSize) {
    assert(connSize > 0);
    for (int i = 0; i < connSize; ++i) {
        auto conn = std::make_unique<Connection>();
        conn->db.reset(mysql_init(nullptr));
        if (!conn->db || !mysql_real_connect(conn->db.get(), host, user, pwd, dbName,
                                              port, nullptr, 0)) {
            throw std::runtime_error("MySQL connection failed");
        }
        connQue_.push(std::move(conn));
    }
    if (sem_init(&semId_, 0, connSize) != 0) {
        throw std::runtime_error("MySQL semaphore initialization failed");
    }
    is_inited = true;
    LOG_INFO("Connecting MySQL: host=%s, port=%d, user=%s, db=%s", host, port, user, dbName);
}
