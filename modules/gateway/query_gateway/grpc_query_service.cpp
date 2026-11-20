#include "gateway/query_gateway/grpc_query_service.h"

#include <chrono>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace lumin::gw {

namespace {

bool has_service_token(const grpc::ServerContext* context, const std::string& expected)
{
    if (expected.empty()) return true;
    if (context == nullptr) return false;
    const auto metadata = context->client_metadata();
    const auto it = metadata.find("x-lumin-service-token");
    return it != metadata.end() && std::string(it->second.data(), it->second.size()) == expected;
}

std::string t0_event_key(const wire::T0EventMsg& event)
{
    // The wire record is a frozen POD and is zero-initialized by producers;
    // retaining all bytes distinguishes signal/exposure updates with the same
    // instance id while remaining stable across ReportStream polling passes.
    return std::string(reinterpret_cast<const char*>(&event), sizeof(event));
}

std::string hex_signal_id(const uint8_t* value, size_t size)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        result.push_back(kHex[(value[i] >> 4) & 0x0f]);
        result.push_back(kHex[value[i] & 0x0f]);
    }
    return result;
}

}  // namespace

bool QueryGatewayReportService::authorized(const grpc::ServerContext* context) const
{
    return has_service_token(context, auth_token_);
}

bool QueryGatewayQueryService::authorized(const grpc::ServerContext* context) const
{
    return has_service_token(context, auth_token_);
}

grpc::Status QueryGatewayReportService::Subscribe(
    grpc::ServerContext* context, const lumin::trading::v1::ReportSub* request,
    grpc::ServerWriter<lumin::trading::v1::ReportEvent>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || writer == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "missing stream context");
    }
    const uint64_t account_id = request == nullptr ? 0 : request->account_id();

    uint64_t report_epoch = 0;
    uint64_t observed_version = app_.report_version();
    uint64_t last_sent_seq = 0;
    std::unordered_map<uint64_t, wire::ParentStateMsg> sent_states;
    std::unordered_map<uint64_t, wire::ProgressSnapshotMsg> sent_progress;
    std::unordered_map<uint64_t, wire::CtrlAck> sent_ctrl_acks;
    std::unordered_set<std::string> sent_t0_events;
    std::unordered_map<uint64_t, wire::ResvEvent> sent_reservations;
    while (!context->IsCancelled()) {
        const QueryGwApp::ReportSnapshot snapshot = app_.reports_snapshot(account_id);
        if (snapshot.epoch != report_epoch) {
            report_epoch = snapshot.epoch;
            last_sent_seq = 0;
            sent_states.clear();
            sent_progress.clear();
            sent_ctrl_acks.clear();
            sent_t0_events.clear();
            sent_reservations.clear();
        }
        for (const auto& state : snapshot.parent_states) {
            const auto found = sent_states.find(state.parent_id);
            if (found != sent_states.end() && std::memcmp(&found->second, &state, sizeof(state)) == 0) continue;
            if (!writer->Write(to_parent_event(state))) return grpc::Status::OK;
            sent_states[state.parent_id] = state;
        }
        for (const auto& progress : snapshot.progress_snapshots) {
            const auto found = sent_progress.find(progress.parent_id);
            if (found != sent_progress.end() && std::memcmp(&found->second, &progress, sizeof(progress)) == 0) continue;
            if (!writer->Write(to_progress_event(progress))) return grpc::Status::OK;
            sent_progress[progress.parent_id] = progress;
        }
        for (const auto& ack : snapshot.ctrl_acks) {
            const auto found = sent_ctrl_acks.find(ack.ctrl_id);
            if (found != sent_ctrl_acks.end() && std::memcmp(&found->second, &ack, sizeof(ack)) == 0) continue;
            if (!writer->Write(to_ctrl_ack_event(ack))) return grpc::Status::OK;
            sent_ctrl_acks[ack.ctrl_id] = ack;
        }
        for (const auto& event : snapshot.t0_events) {
            const auto key = t0_event_key(event);
            if (!sent_t0_events.insert(key).second) continue;
            if (!writer->Write(to_t0_event(event))) return grpc::Status::OK;
        }
        for (const auto& event : snapshot.reservation_events) {
            const uint64_t key = event.parent_id ^ (static_cast<uint64_t>(event.kind) << 56);
            const auto found = sent_reservations.find(key);
            if (found != sent_reservations.end() && std::memcmp(&found->second, &event, sizeof(event)) == 0) continue;
            if (!writer->Write(to_reservation_event(event))) return grpc::Status::OK;
            sent_reservations[key] = event;
        }
        for (const auto& report : snapshot.reports) {
            // report_seq is the ordered idempotency key defined by the wire
            // contract. The epoch resets on either a fresh gateway boot or a
            // RESYNC_BEGIN, allowing sequence numbers to restart safely.
            if (report.report_seq == 0 || report.report_seq <= last_sent_seq) {
                continue;
            }
            if (!writer->Write(to_report_event(report))) {
                return grpc::Status::OK;
            }
            last_sent_seq = report.report_seq;
        }
        const uint64_t current_version = app_.report_version();
        if (current_version > observed_version) {
            observed_version = current_version;
            continue;
        }
        app_.wait_for_report(observed_version, std::chrono::milliseconds(100));
        observed_version = app_.report_version();
    }
    return grpc::Status::OK;
}

lumin::trading::v1::ReportEvent to_report_event(const wire::ExecutionReport& report)
{
    lumin::trading::v1::ReportEvent result;
    result.set_report_seq(report.report_seq);
    result.set_client_order_id(report.client_order_id);
    result.set_cl_ord_id(report.cl_ord_id);
    result.set_parent_id(report.parent_id);
    result.set_symbol(std::string(report.symbol, strnlen(report.symbol, sizeof(report.symbol))));
    result.set_account_id(report.acct_id);
    result.set_prod_id(report.prod_id);
    result.set_rpt_type(report.rpt_type);
    result.set_biz(report.biz);
    result.set_side(report.side);
    result.set_error_code(report.err_code);
    result.set_price_e4(report.price);
    result.set_quantity(report.qty);
    result.set_filled_qty(report.filled_qty);
    result.set_avg_fill_price_e4(report.avg_fill_price);
    result.set_fill_no(report.fill_no);
    result.set_ts_ns(report.ts_ns);
    result.set_event_kind(1);
    return result;
}

lumin::trading::v1::ReportEvent to_parent_event(const wire::ParentStateMsg& state)
{
    lumin::trading::v1::ReportEvent result;
    result.set_event_kind(2);
    result.set_parent_id(state.parent_id);
    result.set_parent_state(state.state);
    result.set_parent_term_reason(state.term_reason);
    result.set_parent_filled_qty(state.filled_qty);
    result.set_parent_avg_fill_price_e4(state.avg_fill_price);
    result.set_parent_ts_ns(state.ts_ns);
    return result;
}

lumin::trading::v1::ReportEvent to_progress_event(const wire::ProgressSnapshotMsg& progress)
{
    lumin::trading::v1::ReportEvent result;
    result.set_event_kind(3);
    result.set_parent_id(progress.parent_id);
    result.set_target_qty(progress.target_qty);
    result.set_progress_filled_qty(progress.filled_qty);
    result.set_progress_avg_fill_price_e4(progress.avg_fill_price);
    result.set_progress_ppm(progress.progress_ppm);
    result.set_progress_ts_ns(progress.ts_ns);
    return result;
}

lumin::trading::v1::ReportEvent to_ctrl_ack_event(const wire::CtrlAck& ack)
{
    lumin::trading::v1::ReportEvent result;
    result.set_event_kind(4);
    result.set_ctrl_id(ack.ctrl_id);
    result.set_parent_id(ack.entity_id);
    result.set_ctrl_accepted(ack.accepted != 0);
    result.set_ctrl_error_code(ack.err_code);
    return result;
}

lumin::trading::v1::ReportEvent to_t0_event(const wire::T0EventMsg& event)
{
    lumin::trading::v1::ReportEvent result;
    result.set_event_kind(5);
    result.set_parent_id(event.instance_id);
    result.set_symbol(std::string(event.symbol, strnlen(event.symbol, sizeof(event.symbol))));
    result.set_t0_event(event.evt);
    result.set_t0_signal_id(hex_signal_id(event.signal_id, sizeof(event.signal_id)));
    result.set_t0_direction(event.direction);
    result.set_t0_deviation_qty(event.deviation_qty);
    result.set_t0_carry_qty(event.carry_qty);
    result.set_t0_confidence_ppm(event.confidence_ppm);
    result.set_t0_armed_mask(event.armed_mask);
    result.set_t0_ts_ns(event.ts_ns);
    return result;
}

lumin::trading::v1::ReportEvent to_reservation_event(const wire::ResvEvent& event)
{
    lumin::trading::v1::ReportEvent result;
    result.set_event_kind(6);
    result.set_parent_id(event.parent_id);
    result.set_reservation_kind(event.kind);
    result.set_reservation_event(event.evt);
    result.set_reservation_delta(event.delta);
    result.set_reservation_balance(event.balance);
    result.set_reservation_error_code(event.err_code);
    result.set_reservation_request_id(event.request_id);
    result.set_reservation_ts_ns(event.ts_ns);
    return result;
}

grpc::Status QueryGatewayQueryService::GetFills(
    grpc::ServerContext* context, const lumin::trading::v1::FillQueryReq* request,
    lumin::trading::v1::FillQueryRsp* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || response == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "missing query context");
    }
    constexpr uint32_t kDefaultLimit = 100;
    constexpr uint32_t kMaxLimit = 1000;
    const uint32_t requested_limit = request->limit() == 0 ? kDefaultLimit : request->limit();
    if (requested_limit > kMaxLimit) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "fill query limit exceeds 1000");
    }

    const QueryGwApp::ReportSnapshot snapshot = app_.reports_snapshot(request->account_id());
    const bool cursor_matches_epoch = request->epoch() == 0 || request->epoch() == snapshot.epoch;
    const uint64_t after_seq = cursor_matches_epoch ? request->after_report_seq() : 0;
    uint32_t returned = 0;
    bool has_more = false;
    for (const auto& report : snapshot.reports) {
        if (report.rpt_type != static_cast<uint8_t>(wire::RptType::kFill) ||
            report.report_seq == 0 || report.report_seq <= after_seq) {
            continue;
        }
        if (returned >= requested_limit) {
            has_more = true;
            break;
        }
        *response->add_fills() = to_report_event(report);
        ++returned;
    }
    response->set_boot_id(snapshot.boot_id);
    response->set_epoch(snapshot.epoch);
    response->set_has_more(has_more);
    return grpc::Status::OK;
}

}  // namespace lumin::gw
