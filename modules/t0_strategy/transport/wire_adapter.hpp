#pragma once

#include "comm/wire/engine_gateway_msgs.h"
#include "t0_strategy/strategy/types.hpp"

namespace lumin::t0 {

lumin::wire::ChildOrderMsg encode_child_order(const Intent& intent, const Config& config);
lumin::wire::ResvRequest encode_reservation(uint64_t t0_instance_id, int64_t amount,
                                             int64_t price_ref, uint64_t request_id, int64_t ts_ns);

}  // namespace lumin::t0
