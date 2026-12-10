#include "upload.h"
#include "buffer.h"
#include "sqlconnpool.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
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

bool SyncFileData(int fd) {
    int result;
    do {
        //只会同步file-data和必要的元数据，非必要并不会立即同步
        result = ::fdatasync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}

bool SyncParentDirectory(const std::filesystem::path& file_path) {
    const std::filesystem::path parent_path = file_path.parent_path();
    const int dir_fd = ::open(
        parent_path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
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
  if (file_fd >= 0) {
    const int fd = std::exchange(file_fd, -1);
    ::close(fd);
  }
  inited = false;
  if (hash_ctx_) {
    EVP_MD_CTX_free(hash_ctx_);
  }
  hash_ctx_ = nullptr;
  if (!temp_path.empty()) {
    RemoveFileIfExists(temp_path);
  }
  temp_path.clear();
  
}
UploadFile::~UploadFile(){
  if (file_fd >= 0) {
     const int fd = std::exchange(file_fd, -1);
     ::close(fd);
  }

  if (hash_ctx_) {
       EVP_MD_CTX_free(hash_ctx_);
  }
  if (!temp_path.empty()) {
     RemoveFileIfExists(temp_path);
  }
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
          const auto object = FileRouter::Instance().PrepareObject(hash_hex);
          if (!object || !rename_file(*object)) {
              return Upload::UploadError;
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
    const auto& fina_path = object.path;
    auto close_temp_file = [this]() -> bool {
        if (file_fd < 0) {
            return true;
        }
        const int fd = std::exchange(file_fd, -1);
        // Linux 在 close() 返回错误时也已经释放了 fd，不能按原数字重试。
        return ::close(fd) == 0;
    };

    auto remove_temp_file = [this]() -> bool {
        if (temp_path.empty()) {
            return true;
        }
        if (!RemoveFileIfExists(temp_path)) {
            return false;
        }
        temp_path.clear();
        return true;
    };

    auto discard_temp_file = [&close_temp_file, &remove_temp_file]() -> bool {
        const bool close_ok = close_temp_file();
        const bool remove_ok = remove_temp_file();
        return close_ok && remove_ok;
    };

    struct stat final_stat {};
    int stat_result;
    do {
        stat_result = ::lstat(fina_path.c_str(), &final_stat);
    } while (stat_result == -1 && errno == EINTR);

     //存在
    if (stat_result == 0) {
        if (!S_ISREG(final_stat.st_mode)) {
            discard_temp_file();
            return false;
        }
        if (!discard_temp_file()) {
            return false;
        }
        // 无哈希锁时，这也覆盖另一个请求刚 rename、尚未同步目录的窗口。
        if (!SyncParentDirectory(fina_path)) {
            return false;
        }
        return add_or_increment_object(object);
    }

    const int stat_errno = errno;
    if (stat_errno != ENOENT) {
        discard_temp_file();
        errno = stat_errno;
        return false;
    }

    // 新对象必须先持久化内容，再对外发布最终路径。
    //避免了重复文件落盘，但是第一次并发上传由于要先落盘再rename，因此可能重复
    if (!SyncFileData(file_fd)) {
        const int sync_errno = errno;
        discard_temp_file();
        errno = sync_errno;
        return false;
    }
    if (!close_temp_file()) {
        remove_temp_file();
        return false;
    }

    const long rename_result = ::syscall(
        SYS_renameat2,
        AT_FDCWD,
        temp_path.c_str(),
        AT_FDCWD,
        fina_path.c_str(),
        RENAME_NOREPLACE);
    const int rename_errno = errno;

    if (rename_result == -1) {
        if (rename_errno != EEXIST) {
            remove_temp_file();
            errno = rename_errno;
            return false;
        }

        // 刷盘期间另一个请求已经发布了相同哈希对象。
        if (!remove_temp_file() ||
            ::lstat(fina_path.c_str(), &final_stat) != 0 ||
            !S_ISREG(final_stat.st_mode) ||
            !SyncParentDirectory(fina_path)) {
            return false;
        }
        return add_or_increment_object(object);
    }

    // rename 成功后旧临时路径已经不存在，避免析构时重复清理。
    temp_path.clear();
    if (!SyncParentDirectory(fina_path)) {
        return false;
    }

    // 无哈希锁时数据库失败不能直接删除最终对象，其他请求可能已经引用它。
    return add_or_increment_object(object);
 }

 // 在同一事务中增加物理对象引用，并建立用户逻辑文件记录。
 bool UploadFile::add_or_increment_object(const FileRouter::ObjectLocation& object){
    auto mysql_ = SqlConnPool::Instance()->GetConn();
    if (!mysql_ || user_id == static_cast<size_t>(-1)) {
        return false;
    }

    MYSQL* connection = mysql_.get();
    const std::string content_hash = object.path.filename().string();
    const std::string& storage_path = object.key;
    const std::string file_name = get_filename();

    if (mysql_query(connection, "START TRANSACTION") != 0) {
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
        mysql_rollback(connection);
        return false;
    }

    // 新对象返回自增 ID；重复对象通过 LAST_INSERT_ID(object_id)
    // 返回已有对象的 ID。
    std::uint64_t object_id =
        static_cast<std::uint64_t>(mysql_insert_id(connection));
    if (object_id == 0) {
        mysql_rollback(connection);
        return false;
    }

    const std::string file_sql =
        "INSERT INTO `file` (user_id, file_name, object_id) "
        "VALUES (" + std::to_string(user_id) + ", ?, " +
        std::to_string(object_id) + ")";

    MYSQL_STMT* file_stmt = mysql_stmt_init(connection);
    if (!file_stmt) {
        mysql_rollback(connection);
        return false;
    }

    unsigned long file_name_len =
        static_cast<unsigned long>(file_name.size());

    MYSQL_BIND file_param{};
    file_param.buffer_type = MYSQL_TYPE_STRING;
    file_param.buffer = const_cast<char*>(file_name.data());
    file_param.buffer_length = file_name_len;
    file_param.length = &file_name_len;

    const bool file_ok =
        mysql_stmt_prepare(file_stmt, file_sql.c_str(),
                           static_cast<unsigned long>(file_sql.size())) == 0 &&
        mysql_stmt_bind_param(file_stmt, &file_param) == 0 &&
        mysql_stmt_execute(file_stmt) == 0;
    mysql_stmt_close(file_stmt);

    if (!file_ok || mysql_commit(connection) != 0) {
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
        "SELECT f.file_id,f.object_id,o.storage_path,o.ref_count "
        "FROM `file` AS f JOIN object AS o ON o.object_id=f.object_id "
        "WHERE f.file_id=? AND f.user_id=? FOR UPDATE;";
    const auto make_statement = [connection]() {
        return std::shared_ptr<MYSQL_STMT>(
            mysql_stmt_init(connection), [](MYSQL_STMT* value) {
                if (value) {
                    mysql_stmt_close(value);
                }
            });
    };
    auto stmt = make_statement();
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

    std::uint64_t selected_file_id = 0;
    std::uint64_t object_id = 0;
    std::array<char, 513> storage_path_buffer{};
    unsigned long storage_path_length = 0;
    std::uint64_t ref_count = 0;
    MYSQL_BIND select_result[4]{};
    select_result[0].buffer_type = MYSQL_TYPE_LONGLONG;
    select_result[0].buffer = &selected_file_id;
    select_result[0].is_unsigned = true;
    select_result[1].buffer_type = MYSQL_TYPE_LONGLONG;
    select_result[1].buffer = &object_id;
    select_result[1].is_unsigned = true;
    select_result[2].buffer_type = MYSQL_TYPE_STRING;
    select_result[2].buffer = storage_path_buffer.data();
    select_result[2].buffer_length = storage_path_buffer.size();
    select_result[2].length = &storage_path_length;
    select_result[3].buffer_type = MYSQL_TYPE_LONGLONG;
    select_result[3].buffer = &ref_count;
    select_result[3].is_unsigned = true;
    if (mysql_stmt_bind_result(stmt.get(), select_result) != 0 ||
        mysql_stmt_store_result(stmt.get()) != 0 ||
        mysql_stmt_fetch(stmt.get()) != 0 ||
        storage_path_length > storage_path_buffer.size() ||
        selected_file_id != requested_file_id || ref_count == 0) {
        mysql_rollback(connection);
        return false;
    }
    const auto object_path = FileRouter::Instance().ResolveObject(
        std::string_view(storage_path_buffer.data(), storage_path_length));
    if (object_path.empty()) {
        mysql_rollback(connection);
        return false;
    }
    stmt.reset();

    const std::string delete_share_sql =
        "DELETE FROM share WHERE file_id=?;";
    stmt = make_statement();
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
    stmt = make_statement();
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
    stmt = make_statement();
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
    const unsigned long object_param_count = ref_count > 1 ? 2 : 1;
    if (mysql_stmt_prepare(stmt.get(), object_sql.data(),
                           static_cast<unsigned long>(object_sql.size())) != 0 ||
        mysql_stmt_bind_param(stmt.get(), object_params) != 0 ||
        mysql_stmt_param_count(stmt.get()) != object_param_count ||
        mysql_stmt_execute(stmt.get()) != 0 ||
        mysql_stmt_affected_rows(stmt.get()) != 1) {
        mysql_rollback(connection);
        return false;
    }

    if (mysql_commit(connection) != 0) {
        mysql_rollback(connection);
        return false;
    }
    if (ref_count == 1 && ::unlink(object_path.c_str()) != 0 &&
        errno != ENOENT) {
        return false;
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
