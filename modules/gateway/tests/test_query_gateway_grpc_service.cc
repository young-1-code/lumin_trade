#include <cassert>
#include <cstdint>
#include <cstring>

#include <grpcpp/grpcpp.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/codec/time.h"
#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/topics.h"
#include "gateway/query_gateway/grpc_query_service.h"
#include "gateway/query_gateway/query_gw_app.h"

namespace {

using lumin::comm::MsgType;
using lumin::comm::kSrcGateway;
using lumin::gw::QueryGatewayQueryService;
using lumin::gw::QueryGwApp;
using lumin::gw::QueryGwConfig;
using lumin::gw::to_parent_event;
using lumin::gw::to_progress_event;
using lumin::gw::to_ctrl_ack_event;
using lumin::wire::ExecutionReport;
using lumin::wire::ParentStateMsg;
using lumin::wire::ProgressSnapshotMsg;
using lumin::wire::RptType;

constexpr int kCapacity = 1 << 16;

template <typename Pub>
void push_frame(Pub& pub, const ExecutionReport& report, uint64_t seq)
{
    const auto hdr = lumin::wire::make_header(MsgType::kExecReport, sizeof(report), kSrcGateway, seq);
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    size_t frame_len = 0;
    auto checksum = hdr;
    lumin::wire::finalize_crc32(checksum, &report);
    assert(lumin::wire::encode_frame(frame, sizeof(frame), checksum, &report, &frame_len) == 0);
    assert(pub.try_push(frame, static_cast<int>(frame_len)) == channel_status::kOk);
}

ExecutionReport fill(uint64_t seq, uint32_t account)
{
    ExecutionReport report{};
    report.report_seq = seq;
    report.cl_ord_id = seq + 100;
    report.client_order_id = seq + 100;
    report.acct_id = account;
    report.rpt_type = static_cast<uint8_t>(RptType::kFill);
    report.qty = 100;
    report.filled_qty = 100;
    std::strncpy(report.symbol, "600519", sizeof(report.symbol) - 1);
    return report;
}

void test_fill_query_pagination_and_account_filter()
{
    Pulisher fanout;
    assert(fanout.create(kCapacity, "query-grpc-service", MemoryType::Thread) == channel_status::kOk);

    QueryGwApp app;
    app.attach_fanout(fanout.shared_memory());
    QueryGwConfig config;
    config.type = MemoryType::Thread;
    assert(app.init(config) == 0);

    const auto first = fill(1, 7);
    const auto second = fill(2, 7);
    auto ack = fill(3, 7);
    ack.rpt_type = static_cast<uint8_t>(RptType::kAck);
    const auto other_account = fill(4, 8);
    push_frame(fanout, first, 1);
    push_frame(fanout, second, 2);
    push_frame(fanout, ack, 3);
    push_frame(fanout, other_account, 4);
    assert(app.step(get_ns_monotonic()) == 0);

    QueryGatewayQueryService service(app);
    grpc::ServerContext context;
    lumin::trading::v1::FillQueryReq request;
    request.set_account_id(7);
    request.set_limit(1);
    lumin::trading::v1::FillQueryRsp response;
    assert(service.GetFills(&context, &request, &response).ok());
    assert(response.fills_size() == 1);
    assert(response.fills(0).report_seq() == 1);
    assert(response.has_more());
    assert(response.fills(0).account_id() == 7);

    // A configured service token must fail closed when the caller omits it.
    QueryGatewayQueryService secured_service(app, "query-secret");
    grpc::ServerContext unauthenticated_context;
    lumin::trading::v1::FillQueryRsp unauthenticated_response;
    const auto unauthenticated = secured_service.GetFills(
        &unauthenticated_context, &request, &unauthenticated_response);
    assert(unauthenticated.error_code() == grpc::StatusCode::UNAUTHENTICATED);

    lumin::trading::v1::FillQueryReq next;
    next.set_account_id(7);
    next.set_after_report_seq(1);
    next.set_epoch(response.epoch());
    lumin::trading::v1::FillQueryRsp next_response;
    assert(service.GetFills(&context, &next, &next_response).ok());
    assert(next_response.fills_size() == 1);
    assert(next_response.fills(0).report_seq() == 2);
    assert(!next_response.has_more());

    // A cursor from a prior epoch is stale and must restart from the new
    // snapshot instead of hiding all rows behind an old sequence number.
    lumin::trading::v1::FillQueryReq stale;
    stale.set_account_id(7);
    stale.set_after_report_seq(1000);
    stale.set_epoch(response.epoch() + 1);
    lumin::trading::v1::FillQueryRsp stale_response;
    assert(service.GetFills(&context, &stale, &stale_response).ok());
    assert(stale_response.fills_size() == 2);

    lumin::trading::v1::FillQueryReq too_large;
    too_large.set_limit(1001);
    lumin::trading::v1::FillQueryRsp too_large_response;
    const auto status = service.GetFills(&context, &too_large, &too_large_response);
    assert(status.error_code() == grpc::StatusCode::INVALID_ARGUMENT);
}

void test_parent_event_mapping()
{
    ParentStateMsg state{};
    state.parent_id = 77;
    state.state = 2;
    state.term_reason = 1;
    state.filled_qty = 250;
    state.avg_fill_price = 16990000;
    state.ts_ns = 1730000000000000000LL;
    const auto state_event = to_parent_event(state);
    assert(state_event.event_kind() == 2);
    assert(state_event.parent_id() == 77);
    assert(state_event.parent_state() == 2);
    assert(state_event.parent_term_reason() == 1);
    assert(state_event.parent_filled_qty() == 250);
    assert(state_event.parent_avg_fill_price_e4() == 16990000);
    assert(state_event.parent_ts_ns() == state.ts_ns);

    ProgressSnapshotMsg progress{};
    progress.parent_id = 77;
    progress.target_qty = 1000;
    progress.filled_qty = 250;
    progress.avg_fill_price = 16990000;
    progress.progress_ppm = 250000;
    progress.ts_ns = state.ts_ns;
    const auto progress_event = to_progress_event(progress);
    assert(progress_event.event_kind() == 3);
    assert(progress_event.parent_id() == 77);
    assert(progress_event.target_qty() == 1000);
    assert(progress_event.progress_filled_qty() == 250);
    assert(progress_event.progress_avg_fill_price_e4() == 16990000);
    assert(progress_event.progress_ppm() == 250000);
    assert(progress_event.progress_ts_ns() == progress.ts_ns);
}

void test_ctrl_ack_event_mapping()
{
    lumin::wire::CtrlAck ack{};
    ack.ctrl_id = 123;
    ack.entity_id = 77;
    ack.accepted = 0;
    ack.err_code = 40003;
    const auto event = to_ctrl_ack_event(ack);
    assert(event.event_kind() == 4);
    assert(event.ctrl_id() == 123);
    assert(event.parent_id() == 77);
    assert(!event.ctrl_accepted());
    assert(event.ctrl_error_code() == 40003);
}

}  // namespace

int main()
{
    test_fill_query_pagination_and_account_filter();
    test_parent_event_mapping();
    test_ctrl_ack_event_mapping();
    return 0;
}
