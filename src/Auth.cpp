#include "Auth.h"
#include "log.h"
#include "lsm.h"
#include "lsmconnpool.h"
#include "sqlconnpool.h"
#include "webserver.h"
#include <argon2.h>
#include <array>
#include <fstream>
#include <mysql/mysql.h>
#include <string_view>
#include <utility>


//生成salt
bool Auth::FillRandomBytes(unsigned char* data, size_t len) {
    //从"/dev/urandom"随机读取len个作为salt
    std::ifstream urandom("/dev/urandom", std::ios::in | std::ios::binary);
    if(!urandom) {
        return false;
    }
    //i读写，从文件读写入data
    //尝试从流中读取恰好 len 个字节，写到 data 指向的内存中。
    urandom.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(len));
    //用于判断流当前是否没有错误状态
    return urandom.good();
}
//salt和password通过Argon2id加密密码
bool Auth::HashPasswordArgon2id(const std::string& password, std::string& encoded) {
    std::array<unsigned char, ARGON2_SALT_LEN> salt{};
    if(!FillRandomBytes(salt.data(), salt.size())) {
        LOG_ERROR("Generate Argon2id salt failed");
        return false;
    }

    std::array<char, ARGON2_ENCODED_LEN> out{};
    int rc = argon2id_hash_encoded(ARGON2_TIME_COST, ARGON2_MEMORY_COST,
                                   ARGON2_PARALLELISM,
                                   password.data(), password.size(),
                                   salt.data(), salt.size(), ARGON2_HASH_LEN,
                                   out.data(), out.size());
    if(rc != ARGON2_OK) {
        LOG_ERROR("Argon2id hash failed: %d", rc);
        return false;
    }
    encoded.assign(out.data());
    // 这个字符串中已经包含：
    // 算法类型：argon2id
    // Argon2 版本
    // 内存成本
    // 时间成本
    // 并行度
    // 盐值
    // 最终哈希值
    return true;
}
bool Auth::Auth_ar_and_SqlQuary() {
    if (username.empty() || password.empty()) {
        return false;
    }
    if (islogin) {
        return SqlQuary() && VerifyPasswordArgon2id(ar_hash_pwd, password);
    }
    return HashPasswordArgon2id(password, ar_hash_pwd) && SqlQuary();
}
//不用salt，会自动从encoded中解析，再把salt带入，看是否相同
//数据库里面存储的是加密过后的，但不是直接将password用HashPasswordArgon2id加密然后比较
//而是调用argon2id_verify解析加密的encoded，从提取参数，在加密进行比较
bool Auth::VerifyPasswordArgon2id(const std::string& encoded, const std::string& password) {
    if (!encoded.starts_with("$argon2id$")) {
        return false;
    }
    return argon2id_verify(encoded.c_str(), password.data(), password.size()) == ARGON2_OK;
}

bool Auth::SqlQuary(){
       if (WebServer::db=="LSM") {
           return  quary_lsm();
        }else {
           return  quary_mysql();
        }
 }
bool Auth::quary_mysql() {
    auto sql = SqlConnPool::Instance()->GetConn();
    if (!sql) {
        return false;
    }
    const std::string_view query = islogin
        ? "SELECT password FROM user WHERE username=? LIMIT 1"
        : "INSERT INTO user(username, password) VALUES(?, ?)";
    SqlConnPool::Connection::Statement stmt(mysql_stmt_init(sql.get()), mysql_stmt_close);
    MYSQL_BIND params[2]{};
    params[0].buffer_type = MYSQL_TYPE_STRING;
    params[0].buffer = username.data();
    params[0].buffer_length = username.size();
    if (!islogin) {
        params[1].buffer_type = MYSQL_TYPE_STRING;
        params[1].buffer = ar_hash_pwd.data();
        params[1].buffer_length = ar_hash_pwd.size();
    }
    if (!stmt || mysql_stmt_prepare(stmt.get(), query.data(), query.size()) != 0 ||
        mysql_stmt_bind_param(stmt.get(), params) != 0 || mysql_stmt_execute(stmt.get()) != 0) {
        return false;
    }
    if (!islogin) {
        return true;
    }

    char password_buf[ARGON2_ENCODED_LEN]{};
    unsigned long password_len = 0;
    MYSQL_BIND result{};
    result.buffer_type = MYSQL_TYPE_STRING;
    result.buffer = password_buf;
    result.buffer_length = sizeof(password_buf) - 1;
    result.length = &password_len;
    if (mysql_stmt_bind_result(stmt.get(), &result) != 0 ||
        mysql_stmt_fetch(stmt.get()) != 0 || password_len >= sizeof(password_buf)) {
        return false;
    }
    ar_hash_pwd.assign(password_buf, password_len);
    return true;
}

 bool Auth::quary_lsm(){
        auto sql=lsmconnpool::Instance()->GetConn();
        if (!sql) {
           return false;
        }
        if (islogin) {
            bool ret=lsm::lsm_quary(sql.get(),{"hget","user",username});
            if (!ret) {
                LOG_ERROR("lsm quary error");
                return false;
            }
            LSM::lsm_result result;

            ret=lsm::lsm_result_store(sql.get(),result);
             if (!ret) {
                LOG_ERROR("lsm rece  error");
                return false;
            }
            // 失败返回 $-1，成功返回 $n 和密码哈希。
            if (lsm::lsm_fecth_row(result) == "$-1") {
                return false;
            }
            ar_hash_pwd = lsm::lsm_fecth_row(result);
            return true;
        } else {
        bool  ret =lsm::lsm_put(sql.get(),{"HSETNX","user",username,ar_hash_pwd});
            if (!ret) {
                LOG_ERROR("lsm quary error");
                return false;
            }
            LSM::lsm_result result;
            ret=lsm::lsm_result_store(sql.get(),result);
            if (!ret) {
               LOG_ERROR("lsm rece  error");
                return false;
            }
            auto ans=std::move(lsm::lsm_fecth_row(result));
            if (ans!=":1") {
                LOG_DEBUG("register error")
                return false;
            }
        }
        return true;
 }
 void Auth::init(){
         username={};
         password={};
        ar_hash_pwd={};
        islogin=false;
    }

void Auth::setCredentials(std::string name, std::string word, bool login) {
    username = std::move(name);
    password = std::move(word);
    islogin = login;
}
