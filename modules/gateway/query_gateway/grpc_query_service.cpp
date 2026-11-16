#include "gateway/query_gateway/grpc_query_service.h"

#include <chrono>
#include <cstring>
#include <string>

namespace lumin::gw {

grpc::Status QueryGatewayReportService::Subscribe(
    grpc::ServerContext* context, const lumin::trading::v1::ReportSub* request,
    grpc::ServerWriter<lumin::trading::v1::ReportEvent>* writer)
{
    if (context == nullptr || writer == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "missing stream context");
    }
    const uint64_t account_id = request == nullptr ? 0 : request->account_id();

    uint64_t report_epoch = 0;
    uint64_t observed_version = app_.report_version();
    uint64_t last_sent_seq = 0;
    while (!context->IsCancelled()) {
        const QueryGwApp::ReportSnapshot snapshot = app_.reports_snapshot(account_id);
        if (snapshot.epoch != report_epoch) {
            report_epoch = snapshot.epoch;
            last_sent_seq = 0;
        }
        for (const auto& report : snapshot.reports) {
            // report_seq is the ordered idempotency key defined by the wire
            // contract. The epoch resets on either a fresh gateway boot or a
            // RESYNC_BEGIN, allowing sequence numbers to restart safely.
            if (report.report_seq == 0 || report.report_seq <= last_sent_seq) {
                continue;
            }
            if (!writer->Write(to_proto(report))) {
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

lumin::trading::v1::ReportEvent QueryGatewayReportService::to_proto(const wire::ExecutionReport& report)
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
    return result;
}

}  // namespace lumin::gw
