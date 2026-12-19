#pragma once
#include <memory>
#include <mysql/mysql.h>

#include <queue>
#include <string_view>
#include <mutex>
#include <semaphore.h>
class SqlConnPool {//数据库连接池
public:
    static SqlConnPool *Instance();

    // Each checked-out connection exclusively owns its statement handles.
    struct Connection {
        using Statement = std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)>;
        std::unique_ptr<MYSQL, decltype(&mysql_close)> db{nullptr, mysql_close};
        Statement download{nullptr, mysql_stmt_close};
        Statement listFiles{nullptr, mysql_stmt_close};
        Statement insertFile{nullptr, mysql_stmt_close};

        MYSQL_STMT* prepare(Statement& slot, std::string_view sql);
    };
    std::shared_ptr<Connection> Acquire();
    std::shared_ptr<MYSQL> GetConn();
    int GetFreeConnCount();

    void Init(const char* host, int port,
              const char* user,const char* pwd, 
              const char* dbName, int connSize);//datebase

private:
    SqlConnPool();
    ~SqlConnPool();

    bool is_inited{false};
    std::queue<std::unique_ptr<Connection>> connQue_;
    std::mutex mutex_;
    sem_t semId_;
};
