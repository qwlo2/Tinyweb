#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
struct ShareListItem {
     std::string file_name;
     std::string share_token;
     bool has_code;
     std::optional<std::string> expire_time;
     std::string created_at;
};
class File_shared{
   public:
     static  File_shared*  Instance();
     std::optional<std::pair<std::string, std::string>> share_file(
         bool has_code, std::size_t user_id, const std::string& filename, std::string_view time);
     // 成功时返回是否设置了提取码。未提供提取码时只为公开分享授权。
     std::optional<bool> access_share(const std::string& token,
                                      std::optional<std::string_view> code = std::nullopt);
     bool versity_doenload(std::size_t& file_id, const std::string& auth_hash);
     std::optional<std::vector<ShareListItem>> list_shares(std::size_t user_id);
     bool cancel_share(std::size_t user_id,
                       const std::string& filename,
                       const std::string& created_at);
};
