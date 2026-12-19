#include "httpresponse.h"
#include "log.h"

#include <cassert>
#include <string>
#include <unordered_map>
#include <utility>

namespace {
void AppendHeader(Buffer& buff, std::string_view prefix, std::string_view value) {
    buff.Append(prefix);
    buff.Append(value);
    buff.Append("\r\n");
}
}

const std::unordered_map<std::string_view, std::string_view> HttpResponse::SUFFIX_TYPE = {
    { ".html",  "text/html" },
    { ".xml",   "text/xml" },
    { ".xhtml", "application/xhtml+xml" },
    { ".txt",   "text/plain" },
    { ".rtf",   "application/rtf" },
    { ".pdf",   "application/pdf" },
    { ".word",  "application/nsword" },
    { ".png",   "image/png" },
    { ".gif",   "image/gif" },
    { ".jpg",   "image/jpeg" },
    { ".jpeg",  "image/jpeg" },
    { ".au",    "audio/basic" },
    { ".mpeg",  "video/mpeg" },
    { ".mpg",   "video/mpeg" },
    { ".avi",   "video/x-msvideo" },
    { ".gz",    "application/x-gzip" },
    { ".tar",   "application/x-tar" },
    { ".css",   "text/css"},
    { ".js",    "text/javascript"},
    { ".ico",   "image/vnd.microsoft.icon" },
{ ".woff",  "font/woff" },
{ ".woff2", "font/woff2" },
{ ".ttf",   "font/ttf" },
{ ".eot",   "application/vnd.ms-fontobject" },
{ ".svg",   "image/svg+xml" },
{ ".mp4",   "video/mp4" },
};
const std::unordered_map<int,std::string> HttpResponse::CODE_STATUS{
     {200,"OK"},
    {400,"Bad Request"},
     {403,"Forbidden"},
     {404,"Not Found"},
     {413,"Payload Too Large"},
     {500 ,"Internal Server Error"},
     {401 ,"Unauthorized"},
     {206, "Partial Content"},
   {416, "Range Not Satisfiable"}
};
const std::unordered_map<int,std::string> HttpResponse::CODE_PATH{
     {404,"/404.html"},
     {401,"/401.html"},
     {403,"/403.html"},
     {400,"/400.html"},
     {413,"/413.html"},
     {500,"/500.html"},
         {416,"/416.html"}
};
HttpResponse::HttpResponse()
    : code_(-1), isKeepAlive_(false), rootLength_(0) {}

HttpResponse::~HttpResponse() = default;

void HttpResponse::Init(std::string_view srcDir, const std::string& path,
                        bool isKeepAlive, int code) {
    assert(!srcDir.empty());
    UnmapFile();
    isKeepAlive_ = isKeepAlive;
    code_ = code;
    rootLength_ = srcDir.size();
    fullPath_.reserve(srcDir.size() + path.size());
    fullPath_ = srcDir;
    fullPath_ += path;
}
void HttpResponse::set_filed(std::string name, std::string value) {
    fileds.emplace(std::move(name), std::move(value));
}
 std::string HttpResponse::get_filed(const std::string& name){
    const auto it = fileds.find(name);
    return it == fileds.end() ? std::string{} : it->second;
}
void HttpResponse::UnmapFile() {
    file_.reset();
}

char* HttpResponse::getFile() {
    
    return file_
        ? const_cast<char*>(file_->Data())
        : nullptr;
}

size_t HttpResponse::getFileLen() const {
    return file_ ? file_->Size() : 0;
}

void HttpResponse::MakeResponse(Buffer& buff,responseResult sta) {
    if (sta != responseResult::Download && sta != responseResult::Json) {
        LoadFile_();
    }
    AddHeader_(buff, sta);
    AddContent_(buff, sta);
    fileds.clear();
}

void HttpResponse::LoadFile_() {
    StaticFileCache& cache = StaticFileCache::Instance();
    if (code_ < 400) {
        auto result = cache.Get(fullPath_);
        if (result) {
            file_ = std::move(result.file);
            code_ = 200;
            return;
        }
        code_ = result.status == StaticFileStatus::Forbidden ? 403
            : result.status == StaticFileStatus::NotFound ? 404 : 500;
    }
    if (auto it = CODE_PATH.find(code_); it != CODE_PATH.end()) {
        fullPath_.resize(rootLength_);
        fullPath_ += it->second;
    }
    file_ = cache.Get(fullPath_).file;
}

void HttpResponse::AddHeader_(Buffer& buff, responseResult sta) {
    buff.Append("HTTP/1.1 ");
    buff.Append(std::to_string(code_));
    buff.Append(" ");
    buff.Append(CODE_STATUS.at(code_));
    buff.Append(isKeepAlive_
        ? "\r\nConnection:keep-alive\r\nKeep-alive:max=6,timeout=120\r\n"
        : "\r\nConnection:close\r\n");
    if (sta == responseResult::Auth || sta == responseResult::ShareLogin) {
        buff.Append("Set-Cookie:session=");
        buff.Append(fileds["cookie"]);
        buff.Append("; Path=/; HttpOnly;  SameSite=Lax\r\n");
    }
    if (auto it = fileds.find("clear_session"); it != fileds.end() && it->second == "true") {
        buff.Append("Set-Cookie: session=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax\r\n");
    }
    if (sta == responseResult::Download) {
        buff.Append("Content-Type: application/octet-stream\r\n");
        AppendHeader(buff, "Accept-Ranges:", fileds["Accept-Ranges"]);
    } else if (sta == responseResult::Json) {
        buff.Append("Content-Type: application/json; charset=utf-8\r\n");
    } else {
        AppendHeader(buff, "Content-Type: ", GetFileType_());
    }
    if (sta == responseResult::ShareCreate) {
        AppendHeader(buff, "Share-Token: ", fileds["share_token"]);
        const auto& code = fileds["code"];
        if (!code.empty()) {
            AppendHeader(buff, "Code: ", code);
        }
    }
    if ((sta == responseResult::Download && code_ == 206) || sta == responseResult::RangeError) {
        AppendHeader(buff, "Content-Range:", fileds["Content-Range"]);
    }
}

void HttpResponse::AddContent_(Buffer& buff, responseResult sta) {
    if (sta == responseResult::Download) {
        AppendHeader(buff, "Content-Length: ", fileds["Content-Length: "]);
        buff.Append("Content-Disposition: attachment; filename=\"");
        buff.Append(fileds["filename"]);
        buff.Append("\"\r\n\r\n");
    } else if (sta == responseResult::Json) {
        const auto& body = fileds["body"];
        AppendHeader(buff, "Content-Length: ", std::to_string(body.size()));
        buff.Append("\r\n");
        buff.Append(body);
    } else if (file_) {
        LOG_DEBUG("File Name:%s", fullPath_.c_str());
        AppendHeader(buff, "Content-Length:", std::to_string(file_->Size()));
        buff.Append("\r\n");
    } else {
        ErrorContent(buff, "File NotFound");
    }
}

void HttpResponse::ErrorContent(Buffer& buff, std::string message){
    std::string body;
    const auto& statu_ = CODE_STATUS.at(code_);
    body+="<html><title>Error</title>";
    body+="<body style=\"background-color:#ffffff;\">";
    body+=std::to_string(code_)+":"+statu_+"\n";
    body+="<p>"+message+"</p>";
    body+="<hr><em>Tinywebserver</em></body><html>";
    AppendHeader(buff, "Content-Length: ", std::to_string(body.size()));
    buff.Append("\r\n");
    buff.Append(body);
}
std::string_view HttpResponse::GetFileType_() const {
    const auto dot = fullPath_.rfind('.');
    if (dot != std::string::npos && dot >= rootLength_) {
        const auto it = SUFFIX_TYPE.find(std::string_view(fullPath_).substr(dot));
        if (it != SUFFIX_TYPE.end()) return it->second;
    }
    return "text/plain";
}
