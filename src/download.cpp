#include "download.h"
#include "file_router.h"
#include "log.h"
#include "sqlconnpool.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <mysql/field_types.h>
#include <sys/sendfile.h>
#include <mysql/mysql.h>
#include <string>
#include <unistd.h>

void Download::parase_filed(std::list<std::string>& list){
    // path=/file/a.txt
    // 已经在para_down_File解决
    filename=list.front();
    if (list.size() > 1) {
       range_header= list.back();
       range_valid=true;
    }
    // if (list.size()>1) {
    //     auto tmp=list.back();
    //     //range:byte=start-
    //     //range:byte=start-end
    //     auto pos=tmp.find_first_of("=");
    //    //b=1-
    //    offset=std::stoi(tmp.substr(pos+1,tmp.size()-pos-2));
    // }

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
            range_valid=false;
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
         //适配range
        file_size =static_cast<size_t>(file_size_db);
       remaining=file_size;
        range_end = file_size == 0 ? 0 : file_size - 1;

        if (range_valid) {
            auto pos1=range_header.find_first_of("-");
            auto pos2=range_header.find_first_of("=");
            auto tmp=range_header.data();
            if (pos1+1==range_header.size()) {
                // Range: bytes=100-
                
                std::from_chars(tmp+pos2+1,tmp+pos1,offset);
               // offset=std::stoi(range_header.substr(pos2+1,pos1-pos2-1));   
                //sendfile和range的offset都是下标偏移量，数组index
                range_end=remaining-1;
            }else if (pos2+1==pos1) {
                 // Range: bytes=-500,最后500字节
                 size_t off=0;
                 std::from_chars(tmp+pos1+1,tmp+range_header.size(),off);
                 //请求最后n字节，超过即为0
                //  if (file_size<off ) {
                //      off=0;
                //  }else {
                //      offset=static_cast<size_t>(file_size_db)-off;
                //  }
                 offset = off > file_size ? 0 : file_size - off;
                 range_end=remaining-1;
            }else {
               // Range: bytes=100-500
             //  offset=std::stoi(range_header.substr(pos2+1,pos1-pos2-1));
               std::from_chars(tmp+pos2+1,tmp+pos1,offset);
                std::from_chars(tmp+pos1+1,tmp+range_header.size(),range_end);
              // range_end=std::stoi(range_header.substr(pos1+1));
            }
            if (file_size<=offset) {
                      return DownloadResult::RangeError;
                }
              //与上面一样，进行截断
             if (range_end>=file_size) {
                range_end=file_size-1;
             }
             if (offset>range_end) {
                 return DownloadResult::RangeError;
             }
             remaining= range_end-offset+1;
             //0-0就是发生第一个字节
            // remaining=range_end==0&&range_start==0?0:range_end-offset+1;
             range_start=offset;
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
  return range_valid;
 }
std::string Download::get_filename(){
    return filename;
}
bool Download::share_init(size_t& file_id){
           auto sql=SqlConnPool::Instance()->GetConn();
                  const std::string order = "SELECT user_id ,file_name from file where file_id="+std::to_string(file_id);
                    
              bool sussecc=mysql_query(sql.get(), order.c_str());
              if (sussecc) {
                  LOG_ERROR("share down_init select error");
                  return false;
              }
              MYSQL_RES* res=mysql_store_result(sql.get());
              if (!res) {
               LOG_ERROR(" MYSQL_RES create error");
                  return false;
              }
                MYSQL_ROW row = mysql_fetch_row(res);
               if (!row) {
                 // SELECT 成功，但没有查询到记录
                  LOG_DEBUG("share_download fetch error")
                 mysql_free_result(res);
                 return false;
               }
                unsigned long* len=mysql_fetch_lengths(res);//len[n]每一列的长度
                   
                user_id=std::stoi(std::string(row[0],len[0]));
                filename=std::string(row[1],len[1]);
              mysql_free_result(res);
              return true;
}
