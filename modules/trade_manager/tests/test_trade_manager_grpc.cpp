#include "lumin/trade_manager/grpc_service.h"

#include <cassert>
#include <memory>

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

    lumin::trading::v1::TradeParentActionReq action;
    action.set_request_id("action-1");
    action.set_idempotency_key("action-idem");
    action.set_parent_id(create_response.parent_id());
    action.set_action(2);
    lumin::trading::v1::TradeCommandAck action_response;
    assert(service.ParentAction(nullptr, &action, &action_response).ok());
    assert(action_response.parent_id() == create_response.parent_id());

    lumin::trading::v1::TradeParentActionReq create_action;
    create_action.set_request_id("action-create");
    create_action.set_idempotency_key("action-create-idem");
    create_action.set_parent_id(create_response.parent_id());
    create_action.set_action(1);  // Create is not a parent action.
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
}

}  // namespace

int main()
{
    test_place_and_duplicate();
    test_parent_and_action();
    return 0;
}
