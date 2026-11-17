#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <grpcpp/grpcpp.h>

#include "comm/wire/engine_gateway_msgs.h"
#include "gateway/trade_gateway/grpc_service.h"
#include "trade_gateway/adapter/adapter.hpp"
#include "trade_gateway/core/core.hpp"

namespace {

using lumin::gw::TradeGatewayGrpcService;
using lumin::trade_gateway::GatewayCore;
using lumin::trade_gateway::MockAdapter;
using lumin::wire::RptType;

void test_reports_are_forwarded_in_order()
{
    auto adapter = std::make_shared<MockAdapter>();
    GatewayCore core(adapter);
    core.start();

    std::vector<lumin::wire::ExecutionReport> forwarded;
    TradeGatewayGrpcService service(core, [&forwarded](const lumin::wire::ExecutionReport& report) {
        forwarded.push_back(report);
        return 0;
    });

    grpc::ServerContext context;
    lumin::trading::v1::PlaceOrderReq request;
    request.set_request_id("42");
    request.set_idempotency_key("bridge-ack");
    request.set_account_id(7);
    request.set_symbol("600000");
    request.set_side(lumin::trading::v1::BUY);
    request.set_price_e4(100000);
    request.set_quantity(100);
    lumin::trading::v1::PlaceOrderRsp response;
    assert(service.PlaceOrder(&context, &request, &response).ok());
    assert(response.accepted());
    assert(response.cl_ord_id() == 1);
    assert(forwarded.size() == 1);
    assert(forwarded[0].client_order_id == 1);
    assert(forwarded[0].cl_ord_id == 1);
    assert(forwarded[0].rpt_type == static_cast<uint8_t>(RptType::kAck));
    assert(forwarded[0].qty == 100);
    assert(forwarded[0].filled_qty == 0);
    assert(std::string(forwarded[0].symbol) == "600000");

    lumin::trading::v1::CancelReq cancel_request;
    cancel_request.set_cl_ord_id(response.cl_ord_id());
    lumin::trading::v1::CancelRsp cancel_response;
    assert(service.CancelOrder(&context, &cancel_request, &cancel_response).ok());
    assert(cancel_response.accepted());
    assert(forwarded.size() == 2);
    assert(forwarded[1].rpt_type == static_cast<uint8_t>(RptType::kCancelled));

    adapter->set_place_mode(MockAdapter::PlaceMode::kFill);
    request.set_idempotency_key("bridge-fill");
    request.set_request_id("43");
    lumin::trading::v1::PlaceOrderRsp fill_response;
    assert(service.PlaceOrder(&context, &request, &fill_response).ok());
    assert(fill_response.status() == "filled");
    assert(forwarded.size() == 4);
    assert(forwarded[2].rpt_type == static_cast<uint8_t>(RptType::kAck));
    assert(forwarded[2].filled_qty == 0);
    assert(forwarded[3].rpt_type == static_cast<uint8_t>(RptType::kFill));
    assert(forwarded[3].filled_qty == 100);
    assert(forwarded[3].fill_no != 0);
}

void test_parent_controls_forward_to_strategy_channel()
{
    auto adapter = std::make_shared<MockAdapter>();
    GatewayCore core(adapter);
    core.start();
    std::vector<lumin::wire::EntityCtrl> controls;
    TradeGatewayGrpcService service(core, {}, [&controls](const lumin::wire::EntityCtrl& control) {
        controls.push_back(control);
        return 0;
    });

    grpc::ServerContext context;
    lumin::trading::v1::CreateParentReq create;
    create.set_request_id("parent-1");
    create.set_idempotency_key("parent-key-1");
    create.set_account_id(7);
    create.set_symbol("600519");
    create.set_side(lumin::trading::v1::BUY);
    create.set_target_qty(1000);
    create.set_algo("twap");
    create.set_time_start_ns(1'000'000'000);
    create.set_time_end_ns(61'000'000'000);
    create.set_price_limit_e4(16880000);
    lumin::trading::v1::CreateParentRsp created;
    assert(service.CreateParent(&context, &create, &created).ok());
    assert(created.accepted());
    assert(created.parent_id() != 0);
    assert(controls.size() == 1);
    assert(controls.front().entity_id == created.parent_id());
    assert(controls.front().action == 1);
    assert(controls.front().total_qty == 1000);
    assert(controls.front().price_lo == 16880000);
    assert(controls.front().price_hi == 16880000);

    lumin::trading::v1::CreateParentRsp duplicate;
    assert(service.CreateParent(&context, &create, &duplicate).ok());
    assert(duplicate.parent_id() == created.parent_id());
    assert(controls.size() == 1);

    // The same client key is a separate idempotency namespace per account.
    create.set_account_id(8);
    lumin::trading::v1::CreateParentRsp other_account;
    assert(service.CreateParent(&context, &create, &other_account).ok());
    assert(other_account.parent_id() != created.parent_id());
    assert(controls.size() == 2);
    assert(controls.back().acct_id == 8);

    create.set_account_id(7);

    lumin::trading::v1::ParentActionReq action;
    action.set_parent_id(created.parent_id());
    action.set_action("start");
    action.set_idempotency_key("parent-action-1");
    action.set_account_id(7);
    lumin::trading::v1::ActionRsp action_response;
    assert(service.Action(&context, &action, &action_response).ok());
    assert(action_response.accepted());
    assert(controls.size() == 3);
    assert(controls.back().entity_id == created.parent_id());
    assert(controls.back().action == 2);

    // Retries with the same account/parent/key are acknowledged without
    // sending a second strategy control.
    lumin::trading::v1::ActionRsp duplicate_action;
    assert(service.Action(&context, &action, &duplicate_action).ok());
    assert(duplicate_action.accepted());
    assert(controls.size() == 3);

    // The same key is isolated by parent account ownership.
    action.set_account_id(8);
    lumin::trading::v1::ActionRsp forbidden_action;
    const auto forbidden_status = service.Action(&context, &action, &forbidden_action);
    assert(forbidden_status.error_code() == grpc::StatusCode::PERMISSION_DENIED);
    assert(controls.size() == 3);

    action.set_account_id(0);
    lumin::trading::v1::ActionRsp missing_account;
    const auto missing_account_status = service.Action(&context, &action, &missing_account);
    assert(missing_account_status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
    assert(controls.size() == 3);
}

}  // namespace

int main()
{
    test_reports_are_forwarded_in_order();
    test_parent_controls_forward_to_strategy_channel();
    return 0;
}
