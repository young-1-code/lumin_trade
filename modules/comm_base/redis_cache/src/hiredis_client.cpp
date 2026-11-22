#include "lumin/redis/hiredis_client.hpp"

#include <hiredis/hiredis.h>

#include <cstdlib>

namespace lumin::redis {
struct HiredisClient::Impl {
    HiredisConfig config;
    redisContext* context = nullptr;
};

HiredisClient::HiredisClient(HiredisConfig config) : impl_(new Impl{std::move(config), nullptr}) {}
HiredisClient::~HiredisClient()
{
    if (impl_->context) redisFree(impl_->context);
}

static bool ensure(HiredisClient::Impl& impl)
{
    if (impl.context && !impl.context->err) return true;
    if (impl.context) redisFree(impl.context);
    timeval timeout{impl.config.connect_timeout_ms / 1000, (impl.config.connect_timeout_ms % 1000) * 1000};
    impl.context = redisConnectWithTimeout(impl.config.host.c_str(), impl.config.port, timeout);
    if (!impl.context || impl.context->err) return false;
    if (!impl.config.password.empty()) {
        auto* reply = static_cast<redisReply*>(
            redisCommand(impl.context, "AUTH %b", impl.config.password.data(), impl.config.password.size()));
        const bool ok = reply && reply->type == REDIS_REPLY_STATUS && std::string(reply->str, reply->len) == "OK";
        freeReplyObject(reply);
        if (!ok) return false;
    }
    if (impl.config.database != 0) {
        auto* reply = static_cast<redisReply*>(redisCommand(impl.context, "SELECT %d", impl.config.database));
        const bool ok = reply && reply->type == REDIS_REPLY_STATUS;
        freeReplyObject(reply);
        if (!ok) return false;
    }
    return true;
}

template <typename F>
static redisReply* command(HiredisClient::Impl& impl, F&& f)
{
    if (!ensure(impl)) return nullptr;
    auto* reply = f(impl.context);
    if (!reply || impl.context->err) {
        if (reply) freeReplyObject(reply);
        redisFree(impl.context);
        impl.context = nullptr;
        return nullptr;
    }
    return static_cast<redisReply*>(reply);
}

bool HiredisClient::ping()
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) { return redisCommand(c, "PING"); });
    const bool ok = r && r->type == REDIS_REPLY_STATUS && std::string(r->str, r->len) == "PONG";
    if (r) freeReplyObject(r);
    return ok;
}

bool HiredisClient::get(std::string_view key, std::string& value)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) { return redisCommand(c, "GET %b", key.data(), key.size()); });
    if (!r || r->type != REDIS_REPLY_STRING) {
        if (r) freeReplyObject(r);
        return false;
    }
    value.assign(r->str, r->len);
    freeReplyObject(r);
    return true;
}
bool HiredisClient::set(std::string_view k, std::string_view v)
{
    std::lock_guard l(mutex_);
    auto* r =
        command(*impl_, [&](auto* c) { return redisCommand(c, "SET %b %b", k.data(), k.size(), v.data(), v.size()); });
    bool ok = r && r->type == REDIS_REPLY_STATUS;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::del(std::string_view k)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) { return redisCommand(c, "DEL %b", k.data(), k.size()); });
    bool ok = r && r->type == REDIS_REPLY_INTEGER;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::exists(std::string_view k)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) { return redisCommand(c, "EXISTS %b", k.data(), k.size()); });
    bool ok = r && r->type == REDIS_REPLY_INTEGER && r->integer != 0;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::incr(std::string_view k, std::int64_t d, std::int64_t& v)
{
    std::lock_guard l(mutex_);
    auto* r =
        command(*impl_, [&](auto* c) { return redisCommand(c, "INCRBY %b %lld", k.data(), k.size(), (long long)d); });
    bool ok = r && r->type == REDIS_REPLY_INTEGER;
    if (ok) v = r->integer;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::expire(std::string_view k, std::int64_t s)
{
    std::lock_guard l(mutex_);
    auto* r =
        command(*impl_, [&](auto* c) { return redisCommand(c, "EXPIRE %b %lld", k.data(), k.size(), (long long)s); });
    bool ok = r && r->type == REDIS_REPLY_INTEGER && r->integer != 0;
    if (r) freeReplyObject(r);
    return ok;
}
std::int64_t HiredisClient::ttl(std::string_view k)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) { return redisCommand(c, "TTL %b", k.data(), k.size()); });
    auto v = r && r->type == REDIS_REPLY_INTEGER ? r->integer : -2;
    if (r) freeReplyObject(r);
    return v;
}
bool HiredisClient::hget(std::string_view k, std::string_view f, std::string& v)
{
    std::lock_guard l(mutex_);
    auto* r =
        command(*impl_, [&](auto* c) { return redisCommand(c, "HGET %b %b", k.data(), k.size(), f.data(), f.size()); });
    if (!r || r->type != REDIS_REPLY_STRING) {
        if (r) freeReplyObject(r);
        return false;
    }
    v.assign(r->str, r->len);
    freeReplyObject(r);
    return true;
}
bool HiredisClient::hset(std::string_view k, std::string_view f, std::string_view v)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) {
        return redisCommand(c, "HSET %b %b %b", k.data(), k.size(), f.data(), f.size(), v.data(), v.size());
    });
    bool ok = r && r->type == REDIS_REPLY_INTEGER;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::hdel(std::string_view k, std::string_view f)
{
    std::lock_guard l(mutex_);
    auto* r =
        command(*impl_, [&](auto* c) { return redisCommand(c, "HDEL %b %b", k.data(), k.size(), f.data(), f.size()); });
    bool ok = r && r->type == REDIS_REPLY_INTEGER && r->integer != 0;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::hexists(std::string_view k, std::string_view f)
{
    std::lock_guard l(mutex_);
    auto* r = command(
        *impl_, [&](auto* c) { return redisCommand(c, "HEXISTS %b %b", k.data(), k.size(), f.data(), f.size()); });
    bool ok = r && r->type == REDIS_REPLY_INTEGER && r->integer != 0;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::hincrby(std::string_view k, std::string_view f, std::int64_t d, std::int64_t& v)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) {
        return redisCommand(c, "HINCRBY %b %b %lld", k.data(), k.size(), f.data(), f.size(), (long long)d);
    });
    bool ok = r && r->type == REDIS_REPLY_INTEGER;
    if (ok) v = r->integer;
    if (r) freeReplyObject(r);
    return ok;
}
bool HiredisClient::hgetall(std::string_view k, std::vector<std::pair<std::string, std::string>>& out)
{
    std::lock_guard l(mutex_);
    auto* r = command(*impl_, [&](auto* c) { return redisCommand(c, "HGETALL %b", k.data(), k.size()); });
    if (!r || r->type != REDIS_REPLY_ARRAY) {
        if (r) freeReplyObject(r);
        return false;
    }
    out.clear();
    for (size_t i = 0; i + 1 < r->elements; i += 2)
        out.emplace_back(std::string(r->element[i]->str, r->element[i]->len),
                         std::string(r->element[i + 1]->str, r->element[i + 1]->len));
    freeReplyObject(r);
    return true;
}
std::vector<std::pair<std::string, std::string>> HiredisClient::scan(std::string_view prefix)
{
    std::vector<std::pair<std::string, std::string>> out;
    (void)scan_checked(prefix, out);
    return out;
}

bool HiredisClient::scan_checked(std::string_view prefix,
                                 std::vector<std::pair<std::string, std::string>>& out)
{
    std::lock_guard l(mutex_);
    out.clear();
    std::string cursor = "0";
    do {
        auto* r = command(*impl_, [&](auto* c) {
            return redisCommand(c, "SCAN %s MATCH %b* COUNT 256", cursor.c_str(), prefix.data(), prefix.size());
        });
        if (!r || r->type != REDIS_REPLY_ARRAY || r->elements < 2 || r->element[0] == nullptr ||
            r->element[1] == nullptr || r->element[1]->type != REDIS_REPLY_ARRAY) {
            if (r) freeReplyObject(r);
            out.clear();
            return false;
        }
        cursor.assign(r->element[0]->str, r->element[0]->len);
        for (size_t i = 0; i < r->element[1]->elements; i++) {
            auto* k = r->element[1]->element[i];
            if (k == nullptr || k->type != REDIS_REPLY_STRING) {
                freeReplyObject(r);
                out.clear();
                return false;
            }
            auto* value_reply = command(*impl_, [&](auto* c) { return redisCommand(c, "GET %b", k->str, k->len); });
            if (value_reply && value_reply->type == REDIS_REPLY_STRING)
                out.emplace_back(std::string(k->str, k->len), std::string(value_reply->str, value_reply->len));
            else if (value_reply != nullptr && value_reply->type != REDIS_REPLY_NIL) {
                freeReplyObject(value_reply);
                freeReplyObject(r);
                out.clear();
                return false;
            } else if (value_reply == nullptr) {
                freeReplyObject(r);
                out.clear();
                return false;
            }
            if (value_reply) freeReplyObject(value_reply);
        }
        freeReplyObject(r);
    } while (cursor != "0");
    return true;
}
}  // namespace lumin::redis
