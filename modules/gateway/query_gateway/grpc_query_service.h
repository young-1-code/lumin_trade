#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include <grpcpp/grpcpp.h>

#include "gateway/query_gateway/query_gw_app.h"
#include "trading.grpc.pb.h"

namespace lumin::gw {

lumin::trading::v1::ReportEvent to_report_event(const wire::ExecutionReport& report);
lumin::trading::v1::ReportEvent to_parent_event(const wire::ParentStateMsg& state);
lumin::trading::v1::ReportEvent to_progress_event(const wire::ProgressSnapshotMsg& progress);
lumin::trading::v1::ReportEvent to_ctrl_ack_event(const wire::CtrlAck& ack);
lumin::trading::v1::ReportEvent to_t0_event(const wire::T0EventMsg& event);
lumin::trading::v1::ReportEvent to_reservation_event(const wire::ResvEvent& event);

// Read-side ReportStream adapter. QueryGwApp owns the fanout consumer and
// exposes copied snapshots so the gRPC writer never touches ReplicaStore
// while the step loop is mutating it.
class QueryGatewayReportService final : public lumin::trading::v1::ReportStream::Service {
 public:
    explicit QueryGatewayReportService(QueryGwApp& app, std::string auth_token = {})
        : app_(app), auth_token_(std::move(auth_token)) {}

    grpc::Status Subscribe(grpc::ServerContext* context,
                           const lumin::trading::v1::ReportSub* request,
                           grpc::ServerWriter<lumin::trading::v1::ReportEvent>* writer) override;

 private:
    bool authorized(const grpc::ServerContext* context) const;

    QueryGwApp& app_;
    std::string auth_token_;
};

// Unary read-side adapter for bounded fill history. The service returns a
// copied snapshot, so RPC workers never touch ReplicaStore concurrently with
// the fanout consumer.
class QueryGatewayQueryService final : public lumin::trading::v1::QueryService::Service {
 public:
    explicit QueryGatewayQueryService(QueryGwApp& app, std::string auth_token = {})
        : app_(app), auth_token_(std::move(auth_token)) {}

    grpc::Status GetFills(grpc::ServerContext* context,
                          const lumin::trading::v1::FillQueryReq* request,
                          lumin::trading::v1::FillQueryRsp* response) override;

 private:
    bool authorized(const grpc::ServerContext* context) const;

    QueryGwApp& app_;
    std::string auth_token_;
};

}  // namespace lumin::gw
