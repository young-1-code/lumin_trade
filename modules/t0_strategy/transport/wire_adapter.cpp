#include "t0_strategy/transport/wire_adapter.hpp"

#include <algorithm>
#include <cstring>

namespace lumin::t0 {

lumin::wire::ChildOrderMsg encode_child_order(const Intent& intent, const Config& config) {
    lumin::wire::ChildOrderMsg message{};
    message.parent_id = intent.t0_instance_id;
    message.intent_id = 0;
    message.client_order_id = intent.client_order_id;
    message.acct_id = config.acct_id;
    message.prod_id = config.prod_id;
    std::strncpy(message.symbol, intent.symbol.c_str(), sizeof(message.symbol) - 1);
    message.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    message.side = intent.side;
    message.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
    message.source = static_cast<uint8_t>(intent.source);
    message.price = intent.price_e4;
    message.qty = intent.quantity;
    std::copy(intent.signal_id.begin(), intent.signal_id.end(), message.signal_id);
    message.signal_ts_ns = intent.signal_ts_ns;
    return message;
}

lumin::wire::ResvRequest encode_reservation(uint64_t t0_instance_id, int64_t amount,
                                             int64_t price_ref, uint64_t request_id, int64_t ts_ns) {
    lumin::wire::ResvRequest request{};
    request.parent_id = t0_instance_id;
    request.request_id = request_id;
    request.kind = 1;
    request.op = 1;
    request.reason = 1;
    request.amount = amount;
    request.price_ref = price_ref;
    request.ts_ns = ts_ns;
    return request;
}

}  // namespace lumin::t0
