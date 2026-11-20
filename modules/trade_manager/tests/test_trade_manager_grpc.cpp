#include "lumin/trade_manager/grpc_service.h"

#include <cassert>
#include <memory>
#include <string>

#include "comm/id_registry.h"

namespace {

void test_place_and_duplicate()
{
    auto repository = std::make_shared<lumin::trade_manager::MemoryTradeRepository>();
    lumin::trade_manager::TradeManagerCore core(repository);
    lumin::trade_manager::TradeManagerGrpcService service(core);

    lumin::trading::v1::TradePlaceOrderReq request;
    request.set_request_id("req-1");
    request.set_idempotency_key("idem-1");
    request.set_account_id(7);
    request.set_product_id(1);
    request.set_symbol("600519");
    request.set_side(lumin::trading::v1::BUY);
    request.set_price_e4(1'688'000);
    request.set_quantity(100);
    request.set_order_type("limit");
    lumin::trading::v1::TradeCommandAck response;
    assert(service.PlaceOrder(nullptr, &request, &response).ok());
    assert(response.command_id() != 0);
    assert(response.state() == "DISPATCH_PENDING");
    const auto order_parts = lumin::comm::parse_id64(response.order_id());
    assert(order_parts.acct_id == 7);
    assert(order_parts.date_days != 0);
    assert(order_parts.seq != 0);
    assert((response.order_id() >> 63) == 0);

    auto oversized_account = request;
    oversized_account.set_request_id("req-oversized-account");
    oversized_account.set_idempotency_key("idem-oversized-account");
    oversized_account.set_account_id(4097);
    lumin::trading::v1::TradeCommandAck oversized_account_response;
    assert(service.PlaceOrder(nullptr, &oversized_account, &oversized_account_response).error_code() ==
           grpc::StatusCode::INVALID_ARGUMENT);

    lumin::trading::v1::TradeCommandAck duplicate;
    assert(service.PlaceOrder(nullptr, &request, &duplicate).ok());
    assert(duplicate.duplicate());
    assert(duplicate.command_id() == response.command_id());

    // A manager restart must not reset command/order allocators into an
    // existing repository row.  The gRPC adapter derives stable IDs from the
    // scoped idempotency key, so a fresh core can accept a new request.
    auto restarted_core = lumin::trade_manager::TradeManagerCore(repository);
    lumin::trade_manager::TradeManagerGrpcService restarted_service(restarted_core);
    request.set_request_id("req-2");
    request.set_idempotency_key("idem-2");
    lumin::trading::v1::TradeCommandAck restarted_response;
    assert(restarted_service.PlaceOrder(nullptr, &request, &restarted_response).ok());
    assert(restarted_response.command_id() != response.command_id());
    const auto restarted_parts = lumin::comm::parse_id64(restarted_response.order_id());
    assert(restarted_parts.acct_id == order_parts.acct_id);
    assert(restarted_parts.date_days == order_parts.date_days);
    assert(restarted_parts.seq > order_parts.seq);

    // A fresh service instance resolves the persisted allocator mapping rather
    // than consuming another number when the same idempotency key is retried.
    lumin::trading::v1::TradeCommandAck stable_retry;
    assert(restarted_service.PlaceOrder(nullptr, &request, &stable_retry).ok());
    assert(stable_retry.duplicate());
    assert(stable_retry.order_id() == restarted_response.order_id());

    lumin::trading::v1::TradeCancelOrderReq cancel;
    cancel.set_request_id("cancel-1");
    cancel.set_idempotency_key("cancel-idem");
    cancel.set_order_id(response.order_id());
    cancel.set_client_order_id(response.order_id());
    cancel.set_account_id(7);
    lumin::trading::v1::TradeCommandAck cancel_response;
    assert(restarted_service.CancelOrder(nullptr, &cancel, &cancel_response).ok());

    lumin::trading::v1::TradeCancelOrderReq wrong_account = cancel;
    wrong_account.set_request_id("cancel-wrong-account");
    wrong_account.set_idempotency_key("cancel-wrong-account-idem");
    wrong_account.set_account_id(8);
    lumin::trading::v1::TradeCommandAck wrong_account_response;
    assert(restarted_service.CancelOrder(nullptr, &wrong_account, &wrong_account_response).error_code() ==
           grpc::StatusCode::PERMISSION_DENIED);
}

void test_parent_and_action()
{
    auto repository = std::make_shared<lumin::trade_manager::MemoryTradeRepository>();
    lumin::trade_manager::TradeManagerCore core(repository);
    lumin::trade_manager::TradeManagerGrpcService service(core);

    lumin::trading::v1::TradeCreateParentReq create;
    create.set_request_id("parent-1");
    create.set_idempotency_key("parent-idem");
    create.set_account_id(7);
    create.set_product_id(1);
    create.set_symbol("600519");
    create.set_side(lumin::trading::v1::SELL);
    create.set_target_qty(100);
    create.set_algo(1);
    create.set_time_start_ns(1);
    create.set_time_end_ns(2);
    lumin::trading::v1::TradeCommandAck create_response;
    assert(service.CreateParent(nullptr, &create, &create_response).ok());
    assert(create_response.parent_id() != 0);
    const auto parent_parts = lumin::comm::parse_id64(create_response.parent_id());
    assert(parent_parts.acct_id == 7);
    assert(parent_parts.date_days != 0);
    assert(parent_parts.seq != 0);
    assert((create_response.parent_id() >> 63) == 0);

    for (const uint32_t algo : {3U, 4U}) {
        auto adaptive = create;
        adaptive.set_request_id("parent-adaptive-" + std::to_string(algo));
        adaptive.set_idempotency_key("parent-adaptive-idem-" + std::to_string(algo));
        adaptive.set_algo(algo);
        lumin::trading::v1::TradeCommandAck adaptive_response;
        assert(service.CreateParent(nullptr, &adaptive, &adaptive_response).ok());
        assert(adaptive_response.parent_id() != 0);
    }

    lumin::trading::v1::TradeParentActionReq action;
    action.set_request_id("action-1");
    action.set_idempotency_key("action-idem");
    action.set_parent_id(create_response.parent_id());
    action.set_action(2);
    action.set_account_id(7);
    lumin::trading::v1::TradeCommandAck action_response;
    assert(service.ParentAction(nullptr, &action, &action_response).ok());
    assert(action_response.parent_id() == create_response.parent_id());

    lumin::trading::v1::TradeParentActionReq create_action;
    create_action.set_request_id("action-create");
    create_action.set_idempotency_key("action-create-idem");
    create_action.set_parent_id(create_response.parent_id());
    create_action.set_action(1);  // Create is not a parent action.
    create_action.set_account_id(7);
    lumin::trading::v1::TradeCommandAck create_action_response;
    assert(service.ParentAction(nullptr, &create_action, &create_action_response).error_code() ==
           grpc::StatusCode::INVALID_ARGUMENT);

    lumin::trading::v1::TradeCreateParentReq invalid_algo = create;
    invalid_algo.set_request_id("parent-invalid-algo");
    invalid_algo.set_idempotency_key("parent-invalid-algo-idem");
    invalid_algo.set_algo(99);
    lumin::trading::v1::TradeCommandAck invalid_algo_response;
    assert(service.CreateParent(nullptr, &invalid_algo, &invalid_algo_response).error_code() ==
           grpc::StatusCode::INVALID_ARGUMENT);

    lumin::trading::v1::TradeParentActionReq wrong_account = action;
    wrong_account.set_request_id("action-wrong-account");
    wrong_account.set_idempotency_key("action-wrong-account-idem");
    wrong_account.set_account_id(8);
    lumin::trading::v1::TradeCommandAck wrong_account_response;
    assert(service.ParentAction(nullptr, &wrong_account, &wrong_account_response).error_code() ==
           grpc::StatusCode::PERMISSION_DENIED);

    lumin::trading::v1::TradePlaceOrderReq invalid_price;
    invalid_price.set_request_id("req-invalid-price");
    invalid_price.set_idempotency_key("idem-invalid-price");
    invalid_price.set_account_id(7);
    invalid_price.set_symbol("600519");
    invalid_price.set_side(lumin::trading::v1::BUY);
    invalid_price.set_order_type("limit");
    invalid_price.set_quantity(100);
    invalid_price.set_request_id("req-invalid-price");
    invalid_price.set_idempotency_key("idem-invalid-price");
    invalid_price.set_price_e4(0);
    lumin::trading::v1::TradeCommandAck invalid_price_response;
    assert(service.PlaceOrder(nullptr, &invalid_price, &invalid_price_response).error_code() ==
           grpc::StatusCode::INVALID_ARGUMENT);
}

void test_t0_create_and_action()
{
    auto repository = std::make_shared<lumin::trade_manager::MemoryTradeRepository>();
    lumin::trade_manager::TradeManagerCore core(repository);
    lumin::trade_manager::TradeManagerGrpcService service(core);

    lumin::trading::v1::TradeCreateT0Req create;
    create.set_request_id("t0-1");
    create.set_idempotency_key("t0-idem");
    create.set_account_id(7);
    create.set_product_id(1);
    create.set_symbol("600519");
    create.set_base_qty(10'000);
    create.set_buy_signal_ppm(600'000);
    create.set_sell_signal_ppm(600'000);
    create.set_qty_per_level(100);
    create.set_max_deviation_qty(300);
    create.set_band_step_ppm(10'000);
    create.set_band_levels(3);
    create.set_confidence_low_ppm(600'000);
    create.set_confidence_high_ppm(750'000);
    create.set_trading_day(20'000);
    create.set_anchor_e4(1'688'000);
    lumin::trading::v1::TradeCommandAck response;
    assert(service.CreateT0(nullptr, &create, &response).ok());
    assert(response.order_id() != 0);
    assert((response.order_id() >> 63) != 0);
    lumin::trade_manager::TradeOrder instance{};
    assert(repository->get_order(response.order_id(), instance));
    assert(instance.kind == lumin::trade_manager::OrderKind::kT0);
    assert(instance.acct_id == 7);

    lumin::trading::v1::TradeCreateT0Req duplicate_request = create;
    duplicate_request.set_request_id("t0-1-retry");
    lumin::trading::v1::TradeCommandAck duplicate;
    assert(service.CreateT0(nullptr, &duplicate_request, &duplicate).ok());
    assert(duplicate.duplicate());
    assert(duplicate.order_id() == response.order_id());

    // The durable sequence allocator is scoped by account, while the T0 ID
    // is used as a global routing key. Manager-created IDs therefore encode
    // the account in the reserved T0 segment to avoid cross-account clashes.
    auto other_account = create;
    other_account.set_request_id("t0-other-account");
    other_account.set_idempotency_key("t0-other-account-idem");
    other_account.set_account_id(8);
    lumin::trading::v1::TradeCommandAck other_account_response;
    assert(service.CreateT0(nullptr, &other_account, &other_account_response).ok());
    assert(other_account_response.order_id() != response.order_id());

    lumin::trading::v1::TradeT0ActionReq action;
    action.set_request_id("t0-action-1");
    action.set_idempotency_key("t0-action-idem");
    action.set_instance_id(response.order_id());
    action.set_action(2);
    action.set_account_id(7);
    action.set_price_limit_e4(1'688'000);
    lumin::trading::v1::TradeCommandAck action_response;
    assert(service.T0Action(nullptr, &action, &action_response).ok());
    assert(action_response.order_id() == response.order_id());

    auto wrong_account = action;
    wrong_account.set_request_id("t0-action-wrong-account");
    wrong_account.set_idempotency_key("t0-action-wrong-account-idem");
    wrong_account.set_account_id(8);
    lumin::trading::v1::TradeCommandAck wrong_account_response;
    assert(service.T0Action(nullptr, &wrong_account, &wrong_account_response).error_code() ==
           grpc::StatusCode::PERMISSION_DENIED);

    auto invalid = create;
    invalid.set_request_id("t0-invalid");
    invalid.set_idempotency_key("t0-invalid");
    invalid.set_anchor_e4(0);
    lumin::trading::v1::TradeCommandAck invalid_response;
    assert(service.CreateT0(nullptr, &invalid, &invalid_response).error_code() == grpc::StatusCode::INVALID_ARGUMENT);
}

}  // namespace

int main()
{
    test_place_and_duplicate();
    test_parent_and_action();
    test_t0_create_and_action();
    return 0;
}
