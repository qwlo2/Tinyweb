#include "upload.h"
#include "log.h"
#include "buffer.h"
#include "sqlconnpool.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <iomanip>
#include <ios>
#include <memory>
#include <openssl/evp.h>
#include <openssl/types.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

std::mutex& ObjectMutex(std::string_view hash) {
    static std::array<std::mutex, 256> locks;
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    return locks[16 * digit(hash[0]) + digit(hash[1])];
}


bool SyncFileData(int fd) {
    int result;
    do {
        //只会同步file-data和必要的元数据，非必要并不会立即同步
        result = ::fdatasync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}

bool SyncDirectory(const std::filesystem::path& directory) {
    const int dir_fd = ::open(
        directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd == -1) {
        return false;
    }

    int sync_result;
    do {
        sync_result = ::fsync(dir_fd);
    } while (sync_result == -1 && errno == EINTR);
    const int sync_errno = errno;

    const int close_result = ::close(dir_fd);
    if (sync_result == -1) {
        errno = sync_errno;
        return false;
    }
    return close_result == 0;
}

void LogCleanupError(const char* operation, const std::filesystem::path& path, int error) {
    if (Log::Instance()->IsOpen()) {
        LOG_ERROR("%s: %s, errno=%d", operation, path.c_str(), error);
    } else {
        std::fprintf(stderr, "%s: %s, errno=%d\n", operation, path.c_str(), error);
    }
}

bool RemoveFileIfExists(const std::filesystem::path& path) {
    int result;
    do {
        result = ::unlink(path.c_str());
    } while (result == -1 && errno == EINTR);
    return result == 0 || errno == ENOENT;
}

}  // namespace


void UploadFile::parase_filed(){
     int i=1;
     std::string key;
      for (auto& it : file_filed) {
           if (i%2) {
               key=it;
           }else {
               fileds.emplace(key,it);
           }
           ++i;
      }
}
void UploadFile::init(){
  user_id = 0;
  boundary = {};
  file_part_init();
}
void UploadFile::file_part_init(){
   sta = {MultipartState::PartHeaders};
  file_id = 0;
  part_init=false;
  has_part=false;
  ready_rece_data = false;
  writed_size = 0;
  ready_write_size = 0;
  fileds = {};
  file_filed = {};
  inited = false;
  release_part();
}

bool UploadFile::release_part() {
    bool closed = true;
    if (file_fd >= 0) {
        closed = ::close(std::exchange(file_fd, -1)) == 0;
    }
    EVP_MD_CTX_free(std::exchange(hash_ctx_, nullptr));
    if (!temp_path.empty()) {
        if (!RemoveFileIfExists(temp_path)) {
            LogCleanupError("cannot remove upload temporary file", temp_path, errno);
            return false;
        }
        temp_path.clear();
    }
    return closed;
}

UploadFile::~UploadFile() {
    release_part();
}
size_t& UploadFile::get_user_id(){
     return  user_id;
}
std::string& UploadFile::get_filename(){
      return  fileds["file"];
}
void UploadFile::incr_writed_size(size_t num){
     writed_size+=num;
}
void UploadFile::incr_ready_write_size(size_t num){
     ready_write_size+=num;
}
std::string& UploadFile::get_boundary(){
     return boundary;
 }
  bool UploadFile::ParseFileBody(const std::string& line){
     //Content-Disposition: form-data; name="url"
//http://127.0.0.1:1316/file(resume)
// ------TinyWebBoundary
// Content-Disposition: form-data; name="file"; filename="hello.txt"
// Content-Type: text/plain
//只有三种情况，boundary被我跳过了
//一是part——data，也就是resume;二是Content-Disposition: form-data; name="file"; filename="hello.txt"这种类型;
//三是Content-Type: text/plain
    auto pos=line.find(":");
    //  if (pos==std::string::npos) {
         //此时是part——data
    //     file_filed.emplace_back(line);
    // }else
    if ( std::string tmp(ToLower_(line.substr(0,pos)));tmp=="content-type") {
        //此时是Content-Type
        file_filed.emplace_back(line.substr(0,pos));
          file_filed.emplace_back(Trim_(line.substr(pos+1)));
           ready_rece_data=true;
    }else if (std::string (ToLower_(line.substr(0,pos)))=="content-disposition") {
       //此时是Content-Disposition
       pos=line.find_first_of("=");
       if (pos==std::string::npos) {
            return false;
       }
       //区分普通的Content-Disposition和最后带文件名的部分
       auto pos_=line.find_last_of(";");
       ready_rece_data=true;
       if (pos_==std::string::npos) {
        //普通的(只有一个k=v)
           auto tmp=std::move(Trim_(line.substr(pos+1)));
           //要去掉双引号
           file_filed.emplace_back(tmp.substr(1,tmp.size()-3));
       }else {
           //带文件名的
           auto tmp=std::move(Trim_(line.substr(pos+1,pos_-pos)));
           file_filed.emplace_back(tmp.substr(1,tmp.size()-3));
           
           pos=line.find_last_of("=");
           tmp=std::move(Trim_(line.substr(pos+1)));
           file_filed.emplace_back(tmp.substr(1,tmp.size()-2));
       }
    }else {
          //此时是part——data
          //非文件字段，可能有：。也可能没有，因此只要不是Content-Disposition和content-type全部加入filde
        file_filed.emplace_back(line);
    }
     return true;
  }
 Upload UploadFile::upload_file(int file_fd,Buffer& readBuff_){
       //因为结束符不一定是连贯的
       //\r\n--boundary-- \r\n
       //因为可能有粘包，因此只能找到/r/n，并保留它之后的所有
      

     const std::string end_boundary =
        "\r\n--" + boundary;
   while (true) {
    const size_t readable = readBuff_.ReadableBytes();

    if (readable == 0) {
        return Upload::NeedRead;
    }
    auto pos = readBuff_.find(end_boundary);

    size_t safe_size = 0;
    bool is_end = false;
       
    if (pos != std::string::npos) {
        safe_size = pos;
        is_end = true;
    }else {
        //三种情况，不含，含部分，全部
        //此时为部分或不含
        //部分是最多为end_boundary.size() - 1
        const size_t reserve = end_boundary.size() - 1;

        if (readable <= reserve) {
            return Upload::NeedRead;
        }
        safe_size = readable - reserve;
    }

       int saveErrno=0;
       //hash的data和len
       auto datas=readBuff_.Peek();
      
       ssize_t ret=readBuff_.WriteFd(file_fd, safe_size);
       writed_size+=ret;
        ready_write_size += ret;
       readBuff_.Retrieve(ret);
        
       if (ret!=safe_size) {
           return  Upload::UploadError;
       }
       //进行增量hash
       if (!chunkhash(datas,safe_size)) {
             return Upload::UploadError;
       }
       if (is_end) {
         //不够
         if (readBuff_.ReadableBytes()<end_boundary.size()+4) {
            return Upload::NeedRead;
         }
         //\r\n--boundary-- \r\n或者\r\n--boundary/r/n
         std::string line(readBuff_.Peek(),end_boundary.size()+4);
         
         if (line.starts_with(end_boundary+"\r\n")) {
            //下一个文件
            has_part=true;
         }else if (!line.starts_with(end_boundary+"--")) {
            //此时不一定是错误，可能是文件数据
             datas=readBuff_.Peek();
            safe_size = end_boundary.size() + 1;
            ret = readBuff_.WriteFd(file_fd, safe_size);
            writed_size += ret;
            ready_write_size += ret;
            readBuff_.Retrieve(ret);
            if (ret != safe_size) {
              return Upload::UploadError;
            }
            // 进行增量hash
            if (!chunkhash(datas, safe_size)) {
              return Upload::UploadError;
            }
            continue;
         }
          readBuff_.Retrieve(end_boundary.size()+2);
         //--boundary--后面还有\r\n因此要一次性读取4个，但这里只需+2
           return Upload::ReadyWrite;
       }
          //文件没有上传完成
          return  Upload::NeedRead;
   }
 }
 //页缓存是内核维护的、可回写和可回收的中间缓冲。当磁盘跟不上时，
 // 内核会让 write() 变慢，从而把压力逐层传回网络端。因此即便 write() 后数据暂时还在内存中，整个上传依然是流式的。
Upload UploadFile::handle_upload_file(Buffer& readBuff_){
       const char CRLF[]="\r\n";
       while (true ) {
          if (sta==MultipartState::PartHeaders) {
            const char* lineend=std::search(readBuff_.Peek(),readBuff_.BeginWriteConst(),CRLF,CRLF+2);
               if (lineend==readBuff_.BeginWrite()) {
                  return  Upload::NeedRead;
               }
              //最后一个/r/n和peek重合，因此为empty
            std::string line(readBuff_.Peek(),lineend-readBuff_.Peek());
            //把剩下2个去除
            readBuff_.RetrieveUntil(lineend+2);
            if (line.empty()||line=="--"+boundary) {
                if (ready_rece_data) {
                    sta=MultipartState::PartBody;
                }
               continue;
            }
          auto ret=std::move(ParseFileBody(line));
             if(!ret){
                return Upload::UploadError;
            }
            continue;
           sta=MultipartState::Finished;
         }
         if (sta==MultipartState::PartBody) {
           if (!part_init) {
              parase_filed();
              if (!init_fileds()) {
                  return Upload::UploadError;
              }
              part_init=true;
           }

           auto ret = std::move(upload_file(file_fd, readBuff_));
           // 将剩余的移动到前方，防止缓冲区无线扩大
           readBuff_.adjust_pos();
           // 上传完毕
           if (ret == Upload::ReadyWrite) {
              sta=MultipartState::Finished;
              continue;
           }
           return  ret;
         }
        if (sta==MultipartState::Finished) {
              //rename,sync
          std::string hash_hex;
           if ( !finishHash(hash_hex)) {
            //    EVP_MD_CTX_free(hash_ctx_);
            //   close(file_fd);
              return Upload::UploadError;
           }
          {
              std::lock_guard lock(ObjectMutex(hash_hex));
              const auto object = FileRouter::Instance().PrepareObject(hash_hex);
              if (!object || !rename_file(*object)) {
                  return Upload::UploadError;
              }
          }
          if (has_part) {
             file_part_init();
             sta=MultipartState::PartHeaders;
             continue;
          }
          //结束的\r\n
          readBuff_.Retrieve(2);
          return Upload::ReadyWrite;
         }

       }
 }
 bool UploadFile::init_fileds(){
    // A failed unlink leaves this part responsible for the old path.
    if (!temp_path.empty()) {
        return false;
    }
    auto path = FileRouter::Instance().UploadTempPath(get_user_id(), get_filename());
    if (path.empty()) {
        return false;
    }

    hash_ctx_ = EVP_MD_CTX_new();
    if (!hash_ctx_ || EVP_DigestInit_ex(hash_ctx_, EVP_sha256(), nullptr) != 1) {
        return false;
    }

    file_fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (file_fd < 0) {
        return false;
    }
    temp_path = std::move(path);
    return true;
 }
 //增连hash
 bool  UploadFile::chunkhash(const char* data,size_t len){
        if (EVP_DigestUpdate(hash_ctx_, data, len)!=1) {
        //   EVP_MD_CTX_free(hash_ctx_);
        //      close(file_fd);
             return false;
        }
        return true;
 }
 bool  UploadFile::finishHash(std::string& hash_hex){
     if (!hash_ctx_) {
         return false;
     }
      unsigned char digest[EVP_MAX_MD_SIZE];
      unsigned int digest_len=0;
      if (EVP_DigestFinal_ex(
            hash_ctx_,
            digest,
            &digest_len
        ) != 1) {
        return false;
    }

    hash_hex = ToHex(digest, digest_len);
    return true;
 }
 std::string UploadFile::ToHex( const unsigned char* digest,unsigned int length) {
     std::ostringstream ost;
     //设定规则将输入到ost的都转化为16进制并补0
     ost<<std::hex<<std::setfill('0');
     for (int i=0;i<length;++i) {
          //输出流对字符类型通常会按照“字符”处理，而不是按照数字处理
         // 原因是 std::hex 只影响整数数值格式化重载,字符不会进行转换
        ost<<std::setw(2)<<static_cast<unsigned int>(digest[i]);
     }
     return  ost.str();
 }
 bool UploadFile::rename_file(const FileRouter::ObjectLocation& object){
    const auto& path = object.path;
    if (object.created_shards &&
        (!SyncDirectory(FileRouter::Instance().ObjectDir()) ||
         !SyncDirectory(path.parent_path().parent_path()))) {
        // Roll back the newly created empty leaf so a retry syncs both parents.
        if (::rmdir(path.parent_path().c_str()) != 0) {
            LogCleanupError("cannot remove unsynced shard", path.parent_path(), errno);
        }
        return false;
    }

    struct stat status{};
    if (::lstat(path.c_str(), &status) == 0) {
        return S_ISREG(status.st_mode) && release_part() && add_or_increment_object(object, false);
    }
    if (errno != ENOENT || !SyncFileData(file_fd) ||
        ::close(std::exchange(file_fd, -1)) != 0) {
        return false;
    }
    if (::syscall(SYS_renameat2, AT_FDCWD, temp_path.c_str(), AT_FDCWD,
                  path.c_str(), RENAME_NOREPLACE) != 0) {
        return false;
    }
    temp_path.clear();
    if (!SyncDirectory(path.parent_path()) ||
        !SyncDirectory(FileRouter::Instance().TempDir())) {
        if (!RemoveFileIfExists(path)) {
            LogCleanupError("cannot remove unsynced object", path, errno);
        }
        return false;
    }
    return add_or_increment_object(object, true);
 }

 // 在同一事务中增加物理对象引用，并建立用户逻辑文件记录。
 bool UploadFile::add_or_increment_object(const FileRouter::ObjectLocation& object, bool published){
    const auto log_retained = [&](const char* stage, const char* reason) {
        if (published) {
            if (Log::Instance()->IsOpen()) {
                LOG_ERROR("published object retained after %s: %s (%s)", stage, object.path.c_str(), reason);
            } else {
                std::fprintf(stderr, "published object retained after %s: %s (%s)\n",
                             stage, object.path.c_str(), reason);
            }
        }
    };
    auto mysql_ = SqlConnPool::Instance()->GetConn();
    if (!mysql_ || user_id == static_cast<size_t>(-1)) {
        log_retained("upload setup", mysql_ ? "invalid user" : "no database connection");
        return false;
    }

    MYSQL* connection = mysql_.get();
    const std::string content_hash = object.path.filename().string();
    const std::string& storage_path = object.key;
    const std::string file_name = get_filename();

    if (mysql_query(connection, "START TRANSACTION") != 0) {
        log_retained("START TRANSACTION", mysql_error(connection));
        return false;
    }

    const std::string object_sql =
        "INSERT INTO object "
        "(content_hash, file_size, storage_path, ref_count) "
        "VALUES ('" + content_hash + "', " +
        std::to_string(writed_size) + ", '" + storage_path + "', 1) "
        "ON DUPLICATE KEY UPDATE "
        "object_id = LAST_INSERT_ID(object_id), "
        "ref_count = ref_count + 1";
   //object_id = LAST_INSERT_ID(object_id)会将LAST_INSERT_ID设置object_id
   //随后返回object_id，这样mysql_insert_id就可以获得当前的会将LAST_INSERT_ID设置object_id
    if (mysql_query(connection, object_sql.c_str()) != 0) {
        log_retained("object upsert", mysql_error(connection));
        mysql_rollback(connection);
        return false;
    }

    const bool inserted = mysql_affected_rows(connection) == 1;
    // 新对象返回自增 ID；重复对象通过 LAST_INSERT_ID(object_id)
    // 返回已有对象的 ID。
    std::uint64_t object_id =
        static_cast<std::uint64_t>(mysql_insert_id(connection));
    const std::string file_sql =
        "INSERT INTO `file` (user_id, file_name, object_id) "
        "VALUES (" + std::to_string(user_id) + ", ?, " +
        std::to_string(object_id) + ")";

    std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> file_stmt(
        mysql_stmt_init(connection), mysql_stmt_close);

    unsigned long file_name_len =
        static_cast<unsigned long>(file_name.size());

    MYSQL_BIND file_param{};
    file_param.buffer_type = MYSQL_TYPE_STRING;
    file_param.buffer = const_cast<char*>(file_name.data());
    file_param.buffer_length = file_name_len;
    file_param.length = &file_name_len;

    const bool file_ok = object_id != 0 && file_stmt &&
        mysql_stmt_prepare(file_stmt.get(), file_sql.c_str(), file_sql.size()) == 0 &&
        mysql_stmt_bind_param(file_stmt.get(), &file_param) == 0 &&
        mysql_stmt_execute(file_stmt.get()) == 0;

    if (!file_ok) {
        if (mysql_rollback(connection) != 0) {
            log_retained("rollback", mysql_error(connection));
        } else if (published && inserted &&
            !RemoveFileIfExists(object.path)) {
            LogCleanupError("cannot remove rolled-back object", object.path, errno);
        }
        return false;
    }
    if (mysql_commit(connection) != 0) {
        log_retained("commit", mysql_error(connection));
        mysql_rollback(connection);
        return false;
    }

    return true;
 }

std::optional<std::vector<FileListItem>> UploadFile::list_files(
    std::size_t current_user_id) {
    auto mysql = SqlConnPool::Instance()->GetConn();
    if (!mysql) {
        return std::nullopt;
    }

    const std::string sql =
        "SELECT f.file_id,f.file_name,o.file_size "
        "FROM `file` AS f JOIN object AS o ON o.object_id=f.object_id "
        "WHERE f.user_id=? ORDER BY f.file_id DESC;";
    std::shared_ptr<MYSQL_STMT> stmt(
        mysql_stmt_init(mysql.get()),
        [](MYSQL_STMT* value) {
            if (value) {
                mysql_stmt_close(value);
            }
        });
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

    std::uint64_t file_id_value = 0;
    std::array<char, 1021> file_name{};
    unsigned long file_name_length = 0;
    std::uint64_t file_size_value = 0;
    MYSQL_BIND result[3]{};
    result[0].buffer_type = MYSQL_TYPE_LONGLONG;
    result[0].buffer = &file_id_value;
    result[0].is_unsigned = true;
    result[1].buffer_type = MYSQL_TYPE_STRING;
    result[1].buffer = file_name.data();
    result[1].buffer_length = file_name.size();
    result[1].length = &file_name_length;
    result[2].buffer_type = MYSQL_TYPE_LONGLONG;
    result[2].buffer = &file_size_value;
    result[2].is_unsigned = true;

    if (mysql_stmt_bind_result(stmt.get(), result) != 0 ||
        mysql_stmt_store_result(stmt.get()) != 0) {
        return std::nullopt;
    }

    std::vector<FileListItem> files;
    for (;;) {
        const int fetch_result = mysql_stmt_fetch(stmt.get());
        if (fetch_result == MYSQL_NO_DATA) {
            break;
        }
        if (fetch_result != 0) {
            return std::nullopt;
        }
        files.push_back(FileListItem{
            file_id_value,
            std::string(file_name.data(), file_name_length),
            file_size_value});
    }
    return files;
}

bool UploadFile::delete_file(std::size_t current_user_id,
                             std::uint64_t requested_file_id) {
    std::string hash;
    {
        auto lookup = SqlConnPool::Instance()->GetConn();
        const std::string query =
            "SELECT o.content_hash FROM object o JOIN file f ON f.object_id=o.object_id "
            "WHERE f.file_id=" + std::to_string(requested_file_id) +
            " AND f.user_id=" + std::to_string(current_user_id);
        if (!lookup || mysql_query(lookup.get(), query.c_str()) != 0) {
            return false;
        }
        std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> result(
            mysql_store_result(lookup.get()), mysql_free_result);
        MYSQL_ROW row = result ? mysql_fetch_row(result.get()) : nullptr;
        if (!row || !row[0]) {
            return false;
        }
        hash.assign(row[0], mysql_fetch_lengths(result.get())[0]);
    }
    std::lock_guard lock(ObjectMutex(hash));
    auto mysql = SqlConnPool::Instance()->GetConn();
    if (!mysql) {
        return false;
    }
    MYSQL* connection = mysql.get();
    if (mysql_query(connection, "START TRANSACTION") != 0) {
        return false;
    }

    std::uint64_t user_id_value = current_user_id;
    const std::string select_sql =
        "SELECT f.object_id,o.storage_path,o.ref_count "
        "FROM `file` AS f JOIN object AS o ON o.object_id=f.object_id "
        "WHERE f.file_id=? AND f.user_id=? FOR UPDATE;";
    std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> stmt(
        mysql_stmt_init(connection), mysql_stmt_close);
    if (!stmt) {
        mysql_rollback(connection);
        return false;
    }

    MYSQL_BIND select_params[2]{};
    select_params[0].buffer_type = MYSQL_TYPE_LONGLONG;
    select_params[0].buffer = &requested_file_id;
    select_params[0].is_unsigned = true;
    select_params[1].buffer_type = MYSQL_TYPE_LONGLONG;
    select_params[1].buffer = &user_id_value;
    select_params[1].is_unsigned = true;
    if (mysql_stmt_prepare(stmt.get(), select_sql.data(),
                           static_cast<unsigned long>(select_sql.size())) != 0 ||
        mysql_stmt_bind_param(stmt.get(), select_params) != 0 ||
        mysql_stmt_execute(stmt.get()) != 0) {
        mysql_rollback(connection);
        return false;
    }

    std::uint64_t object_id = 0;
    std::array<char, 513> storage_path_buffer{};
    unsigned long storage_path_length = 0;
    std::uint64_t ref_count = 0;
    MYSQL_BIND select_result[3]{};
    select_result[0].buffer_type = MYSQL_TYPE_LONGLONG;
    select_result[0].buffer = &object_id;
    select_result[0].is_unsigned = true;
    select_result[1].buffer_type = MYSQL_TYPE_STRING;
    select_result[1].buffer = storage_path_buffer.data();
    select_result[1].buffer_length = storage_path_buffer.size();
    select_result[1].length = &storage_path_length;
    select_result[2].buffer_type = MYSQL_TYPE_LONGLONG;
    select_result[2].buffer = &ref_count;
    select_result[2].is_unsigned = true;
    if (mysql_stmt_bind_result(stmt.get(), select_result) != 0 ||
        mysql_stmt_store_result(stmt.get()) != 0 ||
        mysql_stmt_fetch(stmt.get()) != 0 ||
        storage_path_length > storage_path_buffer.size() ||
        ref_count == 0) {
        mysql_rollback(connection);
        return false;
    }
    const auto object_path = FileRouter::Instance().ResolveObject(
        std::string_view(storage_path_buffer.data(), storage_path_length));
    if (object_path.empty() || object_path.filename() != hash) {
        mysql_rollback(connection);
        return false;
    }
    stmt.reset();

    const std::string delete_share_sql =
        "DELETE FROM share WHERE file_id=?;";
    stmt.reset(mysql_stmt_init(connection));
    if (!stmt) {
        mysql_rollback(connection);
        return false;
    }
    MYSQL_BIND file_id_param{};
    file_id_param.buffer_type = MYSQL_TYPE_LONGLONG;
    file_id_param.buffer = &requested_file_id;
    file_id_param.is_unsigned = true;
    if (mysql_stmt_prepare(stmt.get(), delete_share_sql.data(),
                           static_cast<unsigned long>(delete_share_sql.size())) != 0 ||
        mysql_stmt_bind_param(stmt.get(), &file_id_param) != 0 ||
        mysql_stmt_execute(stmt.get()) != 0) {
        mysql_rollback(connection);
        return false;
    }
    stmt.reset();

    const std::string delete_file_sql =
        "DELETE FROM `file` WHERE file_id=? AND user_id=?;";
    stmt.reset(mysql_stmt_init(connection));
    if (!stmt) {
        mysql_rollback(connection);
        return false;
    }
    MYSQL_BIND delete_file_params[2]{};
    delete_file_params[0] = file_id_param;
    delete_file_params[1].buffer_type = MYSQL_TYPE_LONGLONG;
    delete_file_params[1].buffer = &user_id_value;
    delete_file_params[1].is_unsigned = true;
    if (mysql_stmt_prepare(stmt.get(), delete_file_sql.data(),
                           static_cast<unsigned long>(delete_file_sql.size())) != 0 ||
        mysql_stmt_bind_param(stmt.get(), delete_file_params) != 0 ||
        mysql_stmt_execute(stmt.get()) != 0 ||
        mysql_stmt_affected_rows(stmt.get()) != 1) {
        mysql_rollback(connection);
        return false;
    }
    stmt.reset();

    std::string object_sql;
    if (ref_count > 1) {
        object_sql =
            "UPDATE object SET ref_count=ref_count-1 "
            "WHERE object_id=? AND ref_count=?;";
    } else {
        object_sql =
            "DELETE FROM object WHERE object_id=? AND ref_count=1;";
    }
    stmt.reset(mysql_stmt_init(connection));
    if (!stmt) {
        mysql_rollback(connection);
        return false;
    }
    MYSQL_BIND object_params[2]{};
    object_params[0].buffer_type = MYSQL_TYPE_LONGLONG;
    object_params[0].buffer = &object_id;
    object_params[0].is_unsigned = true;
    object_params[1].buffer_type = MYSQL_TYPE_LONGLONG;
    object_params[1].buffer = &ref_count;
    object_params[1].is_unsigned = true;
    if (mysql_stmt_prepare(stmt.get(), object_sql.data(),
                           static_cast<unsigned long>(object_sql.size())) != 0 ||
        mysql_stmt_bind_param(stmt.get(), object_params) != 0 ||
        mysql_stmt_execute(stmt.get()) != 0 ||
        mysql_stmt_affected_rows(stmt.get()) != 1) {
        mysql_rollback(connection);
        return false;
    }

    if (mysql_commit(connection) != 0) {
        mysql_rollback(connection);
        return false;
    }
    if (ref_count == 1 && !RemoveFileIfExists(object_path)) {
        // Logical deletion has committed; report the orphan for manual cleanup.
        LogCleanupError("delete committed, cannot unlink", object_path, errno);
    }
    return true;
}
std::string UploadFile::Trim_(const std::string& str){
 size_t begin=0;
    while(begin<str.size()&&std::isspace(static_cast<unsigned char>(str[begin]))){
        ++begin;
    }
    size_t end=str.size();
    while(end>begin&&std::isspace(static_cast<unsigned char>(str[end-1]))){
        --end;
    }
    //如“  aa  ”“，把左右的空格去掉
    return str.substr(begin,end-begin);
 }
 std::string UploadFile::ToLower_(std::string str){
// std::transform(str.begin(),str.end(),str.begin(),[](unsigned char ch){
    //     return static_cast<char>(std::tolower(ch));
    // });
    // return str;
    //把所有大写变小写
    for (char& ch : str) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return str;
 }
