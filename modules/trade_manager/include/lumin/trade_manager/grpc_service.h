// trade-manager 北向 gRPC 适配器。
//
// 服务只负责把请求映射成 TradeManagerCore 命令并返回持久化/outbox 状态；
// 不在 RPC 线程直接写 byte_channel，也不把 MySQL ACK 解释为柜台 ACK。实例
// 由调用方持有，内部 mutex 保护命令 ID 分配和 repository 调用。

#pragma once

#include <mutex>
#include <string>

#include <grpcpp/grpcpp.h>

#include "lumin/trade_manager/manager.h"
#include "trading.grpc.pb.h"

namespace lumin::trade_manager {

class TradeManagerGrpcService final : public lumin::trading::v1::TradeCommandService::Service {
public:
    explicit TradeManagerGrpcService(TradeManagerCore& core, std::string auth_token = {});

    grpc::Status PlaceOrder(grpc::ServerContext* context,
                            const lumin::trading::v1::TradePlaceOrderReq* request,
                            lumin::trading::v1::TradeCommandAck* response) override;
    grpc::Status CancelOrder(grpc::ServerContext* context,
                             const lumin::trading::v1::TradeCancelOrderReq* request,
                             lumin::trading::v1::TradeCommandAck* response) override;
    grpc::Status CreateParent(grpc::ServerContext* context,
                              const lumin::trading::v1::TradeCreateParentReq* request,
                              lumin::trading::v1::TradeCommandAck* response) override;
    grpc::Status ParentAction(grpc::ServerContext* context,
                              const lumin::trading::v1::TradeParentActionReq* request,
                              lumin::trading::v1::TradeCommandAck* response) override;
    grpc::Status CreateT0(grpc::ServerContext* context,
                          const lumin::trading::v1::TradeCreateT0Req* request,
                          lumin::trading::v1::TradeCommandAck* response) override;
    grpc::Status T0Action(grpc::ServerContext* context,
                          const lumin::trading::v1::TradeT0ActionReq* request,
                          lumin::trading::v1::TradeCommandAck* response) override;

private:
    static uint64_t hash_key(const std::string& value);
    uint64_t allocate_scoped_id(uint32_t account_id,
                                const std::string& idempotency_key,
                                uint8_t id_namespace) const;
    static grpc::Status fill_response(const CommandAck& ack,
                                      const std::string& request_id,
                                      const std::string& idempotency_digest,
                                      lumin::trading::v1::TradeCommandAck& response);
    static bool valid_side(lumin::trading::v1::Side side);
    bool authorized(const grpc::ServerContext* context) const;

    TradeManagerCore& core_;
    std::string auth_token_;
    std::mutex mutex_;
};

class TradeHistoryGrpcService final : public lumin::trading::v1::TradeHistoryService::Service {
public:
    explicit TradeHistoryGrpcService(std::shared_ptr<TradeRepository> repository, std::string auth_token = {});

    grpc::Status GetOrders(grpc::ServerContext* context,
                           const lumin::trading::v1::TradeOrderQuery* request,
                           grpc::ServerWriter<lumin::trading::v1::TradeOrderRow>* writer) override;
    grpc::Status GetFills(grpc::ServerContext* context,
                          const lumin::trading::v1::TradeFillQuery* request,
                          grpc::ServerWriter<lumin::trading::v1::TradeFillRow>* writer) override;

private:
    bool authorized(const grpc::ServerContext* context) const;

    std::shared_ptr<TradeRepository> repository_;
    std::string auth_token_;
};

class TradeAccountQueryGrpcService final : public lumin::trading::v1::TradeAccountQueryService::Service {
public:
    explicit TradeAccountQueryGrpcService(std::shared_ptr<TradeRepository> repository, std::string auth_token = {});

    grpc::Status GetPositions(grpc::ServerContext* context,
                              const lumin::trading::v1::TradeAccountQuery* request,
                              grpc::ServerWriter<lumin::trading::v1::TradePositionRow>* writer) override;
    grpc::Status GetFunds(grpc::ServerContext* context,
                          const lumin::trading::v1::TradeAccountQuery* request,
                          lumin::trading::v1::TradeFundsRow* response) override;
    grpc::Status GetMarginDebt(grpc::ServerContext* context,
                               const lumin::trading::v1::TradeAccountQuery* request,
                               lumin::trading::v1::TradeMarginDebtRow* response) override;

private:
    bool authorized(const grpc::ServerContext* context) const;

    std::shared_ptr<TradeRepository> repository_;
    std::string auth_token_;
};

class TradeOperationalQueryGrpcService final : public lumin::trading::v1::TradeOperationalQueryService::Service {
public:
    explicit TradeOperationalQueryGrpcService(std::shared_ptr<TradeRepository> repository, std::string auth_token = {});

    grpc::Status GetT0Instances(grpc::ServerContext* context,
                                const lumin::trading::v1::TradeT0Query* request,
                                grpc::ServerWriter<lumin::trading::v1::TradeT0Row>* writer) override;
    grpc::Status GetT0Detail(grpc::ServerContext* context,
                             const lumin::trading::v1::TradeT0DetailQuery* request,
                             lumin::trading::v1::TradeT0DetailRsp* response) override;
    grpc::Status GetRiskAlerts(grpc::ServerContext* context,
                               const lumin::trading::v1::TradeAccountQuery* request,
                               grpc::ServerWriter<lumin::trading::v1::TradeRiskAlertRow>* writer) override;
    grpc::Status GetAuditLogs(grpc::ServerContext* context,
                              const lumin::trading::v1::TradeAccountQuery* request,
                              grpc::ServerWriter<lumin::trading::v1::TradeAuditLogRow>* writer) override;

private:
    bool authorized(const grpc::ServerContext* context) const;

    std::shared_ptr<TradeRepository> repository_;
    std::string auth_token_;
};

}  // namespace lumin::trade_manager
