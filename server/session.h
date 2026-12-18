#pragma  once

#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <semaphore.h>
#include <string>
#include <hiredis/hiredis.h>  // redisContext、redisReply、redisCommand
class Session{
   private:
    void FreeConn(redisContext* conn);

   public:
    std::shared_ptr<redisContext> GetConn();
      static std::string RandomToken(int bytes);
      std::string getUser_id(const std::string& username);

      std::optional<std::string> gettoken( const std::string& uesename);

      bool versityToken(const std::string& cookies,size_t& user_id);
      bool deleteToken(const std::string& token);
       void Init(const char* host, int port, int connSize);//datebase
      static Session*  Intense();
   private:
    Session() = default;
    ~Session();
    bool is_inited{false};
    std::queue<redisContext*> connQue_;
    std::mutex mutex_;
    sem_t semId_;
};
