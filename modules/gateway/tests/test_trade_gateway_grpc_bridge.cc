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

}  // namespace

int main()
{
    test_reports_are_forwarded_in_order();
    return 0;
}
