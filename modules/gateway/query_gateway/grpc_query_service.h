#pragma once

#include <cstdint>

#include <grpcpp/grpcpp.h>

#include "gateway/query_gateway/query_gw_app.h"
#include "trading.grpc.pb.h"

namespace lumin::gw {

// Read-side ReportStream adapter. QueryGwApp owns the fanout consumer and
// exposes copied snapshots so the gRPC writer never touches ReplicaStore
// while the step loop is mutating it.
class QueryGatewayReportService final : public lumin::trading::v1::ReportStream::Service {
 public:
    explicit QueryGatewayReportService(QueryGwApp& app) : app_(app) {}

    grpc::Status Subscribe(grpc::ServerContext* context,
                           const lumin::trading::v1::ReportSub* request,
                           grpc::ServerWriter<lumin::trading::v1::ReportEvent>* writer) override;

 private:
    static lumin::trading::v1::ReportEvent to_proto(const wire::ExecutionReport& report);

    QueryGwApp& app_;
};

}  // namespace lumin::gw
