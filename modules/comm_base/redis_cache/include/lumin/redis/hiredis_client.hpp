#pragma once

#include "lumin/redis/client.hpp"

#include <memory>
#include <mutex>

namespace lumin::redis {

struct HiredisConfig {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::string password;
    int database = 0;
    int connect_timeout_ms = 1000;
    int command_timeout_ms = 1000;
};

class HiredisClient final : public Client {
 public:
    explicit HiredisClient(HiredisConfig config = {});
    ~HiredisClient() override;
    HiredisClient(const HiredisClient&) = delete;
    HiredisClient& operator=(const HiredisClient&) = delete;

    bool ping() override;
    bool get(std::string_view, std::string&) override;
    bool set(std::string_view, std::string_view) override;
    bool del(std::string_view) override;
    bool exists(std::string_view) override;
    bool incr(std::string_view, std::int64_t, std::int64_t&) override;
    bool expire(std::string_view, std::int64_t) override;
    std::int64_t ttl(std::string_view) override;
    std::vector<std::pair<std::string, std::string>> scan(std::string_view) override;
    bool scan_checked(std::string_view,
                      std::vector<std::pair<std::string, std::string>>&) override;
    bool hget(std::string_view, std::string_view, std::string&) override;
    bool hset(std::string_view, std::string_view, std::string_view) override;
    bool hdel(std::string_view, std::string_view) override;
    bool hexists(std::string_view, std::string_view) override;
    bool hgetall(std::string_view, std::vector<std::pair<std::string, std::string>>&) override;
    bool hincrby(std::string_view, std::string_view, std::int64_t, std::int64_t&) override;

 public:
    struct Impl;

 private:
    std::unique_ptr<Impl> impl_;
    std::mutex mutex_;
};

}  // namespace lumin::redis
