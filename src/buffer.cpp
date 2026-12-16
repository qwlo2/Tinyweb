#include "buffer.h"
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <sys/types.h>
#include <sys/uio.h>
Buffer::Buffer(int initBuffersize):buffer_(initBuffersize),readPos_(0),writePos_(0){

}
// Buffer::~Buffer(){

// }
//这3个可读写,预添加的Bytes
size_t Buffer::WritableBytes() const{
    return buffer_.size()-writePos_;
}      
size_t Buffer::ReadableBytes() const{
    return writePos_-readPos_;
}
size_t Buffer::PrependableBytes() const{
     return  readPos_;//添加在头部的数据
}

const char* Buffer::Peek() const{
      return  BeginPtr_()+readPos_;
}

void Buffer::EnsureWriteable(size_t len){
      if(WritableBytes()<len){
        MakeSpace_(len);
      }
      assert(WritableBytes()>=len);
}

//has write
void Buffer::HasWritten(size_t len){
     writePos_+=len;
}

//读取len个，或者读到end
void Buffer::Retrieve(size_t len){
    assert(len<=ReadableBytes());
    readPos_+=len;
    if (readPos_==writePos_) {
       readPos_=writePos_=0;
    }
}
void Buffer::RetrieveUntil(const char* end){
    assert(Peek()<=end);
    Retrieve(end-Peek());
} 
//读取all，或读到str
void Buffer::RetrieveAll(){
   // bzero(buffer_.data(),buffer_.size());
    readPos_=0;
    writePos_=0;
}
std::string Buffer::RetrieveAllToStr(){
    std::string str(Peek(),ReadableBytes());
    RetrieveAll();
      return str;
}
//获取写开始的指针
const char* Buffer::BeginWriteConst() const{
    return BeginPtr_()+writePos_;
}
char* Buffer::BeginWrite(){
     return BeginPtr_()+writePos_;
}
//统一接口，以char*的为核心接口
void Buffer::Append(const char* str, size_t len){
    assert(str);
    EnsureWriteable(len);
    std::copy(str,str+len,BeginWrite());
     HasWritten(len);
}
void Buffer::Append(const std::string& str){
    Append(str.data(), str.size());
}
void Buffer::Append(const void* data, size_t len){
     assert(data);
    Append(static_cast<const char*>(data),len);
}
void Buffer::Append(const Buffer& buff){
    Append(buff.Peek(),buff.ReadableBytes());
}
ssize_t Buffer::ReadFd(int fd, int* saveErrno) {
    // 同步 readv 结束后立即复制溢出部分，每个读线程复用一块暂存区。
    constexpr size_t read_limit = 200000;
    static thread_local auto overflow = std::make_unique_for_overwrite<char[]>(read_limit);
    const size_t writable = WritableBytes();
    const size_t extra = read_limit - std::min(read_limit, buffer_.size());
    iovec buffers[] = {{BeginWrite(), writable}, {overflow.get(), extra}};
    ssize_t n;
    do {
        n = ::readv(fd, buffers, extra ? 2 : 1);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        *saveErrno = errno;
        return n;
    }

    const size_t received = static_cast<size_t>(n);
    HasWritten(std::min(received, writable));
    if (received > writable) {
        Append(overflow.get(), received - writable);
    }
    return n;
}

ssize_t Buffer::WriteFd(int fd, size_t len) {
    size_t written = 0;
    while (written < len) {
        const ssize_t n = ::write(fd, Peek() + written, len - written);
        if (n > 0) {
            written += n;
        } else if (n == 0 || errno != EINTR) {
            break;
        }
    }
    return written;
}
char* Buffer::BeginPtr_(){
    //return  &*buffer_.begin();
    return buffer_.data();
}
const char* Buffer::BeginPtr_() const{
   return  buffer_.data();
}
void Buffer::MakeSpace_(size_t len) {
    if (WritableBytes() + PrependableBytes() < len) {
        buffer_.resize(writePos_ + len);
    } else {
        adjust_pos();
    }
}

void Buffer::adjust_pos() {
    if (readPos_ == 0) {
        return;
    }
    const size_t remaining = ReadableBytes();
    std::memmove(buffer_.data(), Peek(), remaining);
    readPos_ = 0;
    writePos_ = remaining;
}

std::string::size_type Buffer::find(const std::string& target){
    if (target.empty()) {
        return 0;
    }

    const size_t readable = ReadableBytes();
    const size_t target_size = target.size();
    if (readable < target_size) {
        return std::string::npos;
    }

    const char* const begin = Peek();
    const char* current = begin;
    // 只搜索剩余空间足以容纳完整目标的起点，避免 memcmp 越界。
    const char* const candidate_end = begin + readable - target_size + 1;
    while (current < candidate_end) {
        const char* candidate = static_cast<const char*>(std::memchr(
            current,
            static_cast<unsigned char>(target.front()),
            static_cast<size_t>(candidate_end - current)
        ));
        if (candidate == nullptr) {
            return std::string::npos;
        }
        if (std::memcmp(candidate, target.data(), target_size) == 0) {
            return static_cast<size_t>(candidate - begin);
        }
        current = candidate + 1;
    }
    return std::string::npos;
}
std::string::size_type Buffer::find(const char* target,int len){
    if (!target) {
        return 0;
    }
   //find(std::string(target,len));
    const char* begin = Peek();
    const char* end = BeginWriteConst();

    const char* pos = std::search(
        begin,
        end,
        target,
        target+len
    );

    if (pos == end) {
        return std::string::npos;
    }

    return static_cast<size_t>(pos - begin);
}
