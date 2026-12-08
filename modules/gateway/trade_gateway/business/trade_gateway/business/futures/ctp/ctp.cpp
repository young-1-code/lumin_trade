#include "trade_gateway/business/futures/ctp/ctp.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include "ThostFtdcTraderApi.h"

namespace lumin::trade_gateway {
namespace {

using namespace ctp_sopt;

AdapterResult ok() { return AdapterResult{}; }
AdapterResult error(AdapterResultCode code, uint32_t vendor_code = 0, std::string message = {})
{
    return AdapterResult{code, vendor_code, std::move(message)};
}

template <size_t N>
void copy_field(char (&dst)[N], const std::string& value)
{
    std::memset(dst, 0, N);
    std::strncpy(dst, value.c_str(), N - 1);
}

template <size_t N>
std::string field(const char (&value)[N])
{
    return std::string(value, strnlen(value, N));
}

class CtpAdapter final : public IFuturesAdapter, private CThostFtdcTraderSpi {
    struct OrderMeta {
        std::string order_ref;
        std::string contract;
        std::string exchange_id;
        int front_id{};
        int session_id{};
    };

 public:
    CtpAdapter(FundAccountKey account, FuturesRuntimeConfig config)
        : account_(account), config_(std::move(config))
    {
        api_ = CThostFtdcTraderApi::CreateFtdcTraderApi(config_.runtime_path.c_str());
        if (api_ != nullptr) api_->RegisterSpi(this);
    }

    ~CtpAdapter() override
    {
        if (api_ != nullptr) api_->Release();
    }

    const FundAccountKey& account() const override { return account_; }
    AdapterState state() const override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    LoginResult login(const FuturesLoginRequest& request) override
    {
        if (api_ == nullptr) return error(AdapterResultCode::kRuntimeUnavailable, 0, "CTP API creation failed");
        if (request.account != account_ || request.user_id.empty() || request.password.empty() ||
            request.broker_id.empty() || request.server.empty()) {
            return error(AdapterResultCode::kInvalidRequest, 0, "CTP login parameters are incomplete");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ == AdapterState::kConnected) return error(AdapterResultCode::kAlreadyLoggedIn);
            broker_id_ = request.broker_id;
            user_id_ = request.user_id;
            investor_id_ = request.user_id;
            password_ = request.password;
            login_done_ = false;
            session_requested_ = true;
            login_result_ = error(AdapterResultCode::kTimeout, 0, "CTP login timeout");
        }
        front_address_ = request.server;
        api_->RegisterFront(front_address_.data());
        api_->SubscribePrivateTopic(THOST_TERT_QUICK);
        api_->SubscribePublicTopic(THOST_TERT_QUICK);
        // CTP's Init() is asynchronous and returns void. Connection and
        // login failures are delivered through the SPI callbacks below.
        api_->Init();
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!cv_.wait_for(lock, std::chrono::seconds(15), [this] { return login_done_; })) {
                session_requested_ = false;
                state_ = AdapterState::kDisconnected;
                return login_result_;
            }
            if (!login_result_.ok()) return login_result_;
            settlement_done_ = false;
            settlement_result_ = error(AdapterResultCode::kTimeout, 0, "CTP settlement confirmation timeout");
        }

        CThostFtdcSettlementInfoConfirmField settlement{};
        copy_field(settlement.BrokerID, broker_id_);
        copy_field(settlement.InvestorID, investor_id_);
        const int settlement_request_id = [&] {
            std::lock_guard<std::mutex> lock(mutex_);
            return ++request_id_;
        }();
        const int settlement_rc = api_->ReqSettlementInfoConfirm(&settlement, settlement_request_id);
        if (settlement_rc != 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            session_requested_ = false;
            state_ = AdapterState::kDisconnected;
            return error(AdapterResultCode::kRejected, static_cast<uint32_t>(settlement_rc),
                         "CTP settlement confirmation rejected");
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, std::chrono::seconds(15), [this] { return settlement_done_; })) {
            session_requested_ = false;
            state_ = AdapterState::kDisconnected;
            return settlement_result_;
        }
        return settlement_result_;
    }

    LogoutResult logout() override
    {
        int rc = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kNotLoggedIn);
            CThostFtdcUserLogoutField request{};
            copy_field(request.BrokerID, broker_id_);
            copy_field(request.UserID, user_id_);
            logout_done_ = false;
            session_requested_ = false;
            logout_result_ = error(AdapterResultCode::kTimeout, 0, "CTP logout timeout");
            rc = api_->ReqUserLogout(&request, ++request_id_);
        }
        if (rc != 0) {
            std::lock_guard<std::mutex> restore_lock(mutex_);
            session_requested_ = true;
            return error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "CTP logout request rejected");
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, std::chrono::seconds(5), [this] { return logout_done_; })) return logout_result_;
        return logout_result_;
    }

    SubmitResult place_order(const FuturesOrderRequest& request) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kUnavailable);
        if (request.account != account_ || request.internal_order_id == 0 || request.contract.empty() ||
            request.quantity <= 0 || request.price_e4 <= 0) return error(AdapterResultCode::kInvalidRequest);
        CThostFtdcInputOrderField input{};
        copy_field(input.BrokerID, broker_id_);
        copy_field(input.InvestorID, investor_id_);
        copy_field(input.UserID, user_id_);
        copy_field(input.InstrumentID, request.contract);
        const std::string order_ref = std::to_string(request.internal_order_id);
        copy_field(input.OrderRef, order_ref);
        copy_field(input.BusinessUnit, order_ref);
        input.OrderPriceType = THOST_FTDC_OPT_LimitPrice;
        input.Direction = request.side == Side::kBuy ? THOST_FTDC_D_Buy : THOST_FTDC_D_Sell;
        input.CombOffsetFlag[0] = request.offset == FuturesOffset::kOpen
                                      ? THOST_FTDC_OF_Open
                                      : request.offset == FuturesOffset::kCloseToday
                                            ? THOST_FTDC_OF_CloseToday
                                            : request.offset == FuturesOffset::kCloseYesterday ? THOST_FTDC_OF_CloseYesterday
                                                                                               : THOST_FTDC_OF_Close;
        input.CombHedgeFlag[0] = request.hedge == FuturesHedge::kHedge
                                     ? THOST_FTDC_HF_Hedge
                                     : request.hedge == FuturesHedge::kArbitrage ? THOST_FTDC_HF_Arbitrage
                                                                                 : THOST_FTDC_HF_Speculation;
        input.LimitPrice = static_cast<double>(request.price_e4) / 10000.0;
        input.VolumeTotalOriginal = static_cast<int>(request.quantity);
        input.TimeCondition = THOST_FTDC_TC_GFD;
        input.VolumeCondition = THOST_FTDC_VC_AV;
        input.MinVolume = 1;
        input.ContingentCondition = THOST_FTDC_CC_Immediately;
        input.ForceCloseReason = THOST_FTDC_FCC_NotForceClose;
        const int request_id = ++request_id_;
        input.RequestID = request_id;
        order_refs_[request.internal_order_id] = OrderMeta{order_ref, request.contract, {}, 0, 0};
        request_orders_[request_id] = request.internal_order_id;
        pending_orders_[request.internal_order_id] = FuturesOrderRecord{
            account_, request.internal_order_id, {}, request.contract, request.side, request.offset,
            request.price_e4, request.quantity, 0, 1};
        const int rc = api_->ReqOrderInsert(&input, request_id);
        if (rc != 0) {
            request_orders_.erase(request_id);
            pending_orders_.erase(request.internal_order_id);
            order_refs_.erase(request.internal_order_id);
            return error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "CTP order insert rejected");
        }
        return ok();
    }

    SubmitResult cancel_order(const FuturesCancelRequest& request) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kUnavailable);
        if (request.account != account_ || request.internal_order_id == 0) return error(AdapterResultCode::kInvalidRequest);
        CThostFtdcInputOrderActionField action{};
        copy_field(action.BrokerID, broker_id_);
        copy_field(action.InvestorID, investor_id_);
        copy_field(action.UserID, user_id_);
        const auto ref = order_refs_.find(request.internal_order_id);
        const std::string order_ref = ref == order_refs_.end() ? std::to_string(request.internal_order_id) : ref->second.order_ref;
        const OrderMeta meta = ref == order_refs_.end() ? OrderMeta{} : ref->second;
        copy_field(action.OrderRef, order_ref);
        action.FrontID = meta.front_id != 0 ? meta.front_id : front_id_;
        action.SessionID = meta.session_id != 0 ? meta.session_id : session_id_;
        copy_field(action.ExchangeID, meta.exchange_id);
        copy_field(action.InstrumentID, meta.contract);
        if (!request.vendor_order_id.empty()) copy_field(action.OrderSysID, request.vendor_order_id);
        action.ActionFlag = THOST_FTDC_AF_Delete;
        action.RequestID = ++request_id_;
        cancel_requests_[action.RequestID] = request.internal_order_id;
        const int rc = api_->ReqOrderAction(&action, action.RequestID);
        if (rc != 0) cancel_requests_.erase(action.RequestID);
        return rc == 0 ? ok() : error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "CTP order cancel rejected");
    }

    QuerySubmitResult query_orders(const FuturesOrderQueryRequest& request) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kUnavailable);
        if (request.account != account_) return error(AdapterResultCode::kInvalidRequest);
        active_query_id_ = request.query_id;
        if (query_handler_) query_handler_(FuturesQueryEvent{FuturesQueryEventType::kStarted, account_, request.query_id, {}, ok()});
        CThostFtdcQryOrderField query{};
        copy_field(query.BrokerID, broker_id_);
        copy_field(query.InvestorID, investor_id_);
        const int rc = api_->ReqQryOrder(&query, ++request_id_);
        if (rc != 0) return error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "CTP order query rejected");
        return ok();
    }

    void set_order_push_handler(FuturesOrderPushHandler handler) override { order_handler_ = std::move(handler); }
    void set_trade_push_handler(FuturesTradePushHandler handler) override { trade_handler_ = std::move(handler); }
    void set_query_handler(FuturesQueryHandler handler) override { query_handler_ = std::move(handler); }

 private:
    void OnFrontDisconnected(int reason) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = AdapterState::kDisconnected;
        session_requested_ = false;
        if (!login_done_) {
            login_done_ = true;
            login_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(reason), "CTP front disconnected");
        }
        if (!logout_done_) {
            logout_done_ = true;
            logout_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(reason), "CTP front disconnected");
        }
        if (!settlement_done_) {
            settlement_done_ = true;
            settlement_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(reason),
                                       "CTP front disconnected during settlement confirmation");
        }
        cv_.notify_all();
    }

    void OnFrontConnected() override
    {
        std::string broker_id;
        std::string user_id;
        std::string password;
        int request_id = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (api_ == nullptr || state_ == AdapterState::kConnected || !session_requested_) return;
            broker_id = broker_id_;
            user_id = user_id_;
            password = password_;
            request_id = ++request_id_;
        }
        CThostFtdcReqUserLoginField request{};
        copy_field(request.BrokerID, broker_id);
        copy_field(request.UserID, user_id);
        copy_field(request.Password, password);
        const int rc = api_->ReqUserLogin(&request, request_id);
        if (rc != 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            login_done_ = true;
            login_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "CTP login request rejected");
            cv_.notify_all();
        }
    }

    void OnRspUserLogin(CThostFtdcRspUserLoginField* login, CThostFtdcRspInfoField* info, int, bool last) override
    {
        if (!last) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!session_requested_) return;
        login_done_ = true;
        if (info != nullptr && info->ErrorID != 0) {
            session_requested_ = false;
            login_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
        } else {
            if (login != nullptr) {
                front_id_ = login->FrontID;
                session_id_ = login->SessionID;
            }
            state_ = AdapterState::kDisconnected;
            login_result_ = ok();
        }
        cv_.notify_all();
    }

    void OnRspSettlementInfoConfirm(CThostFtdcSettlementInfoConfirmField*, CThostFtdcRspInfoField* info,
                                    int, bool last) override
    {
        if (!last) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!session_requested_) return;
        settlement_done_ = true;
        if (info != nullptr && info->ErrorID != 0) {
            session_requested_ = false;
            state_ = AdapterState::kDisconnected;
            settlement_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
        } else {
            state_ = AdapterState::kConnected;
            settlement_result_ = ok();
        }
        cv_.notify_all();
    }

    void OnRspUserLogout(CThostFtdcUserLogoutField*, CThostFtdcRspInfoField* info, int, bool last) override
    {
        if (!last) return;
        std::lock_guard<std::mutex> lock(mutex_);
        logout_done_ = true;
        if (info != nullptr && info->ErrorID != 0) {
            session_requested_ = true;
            logout_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
        } else {
            state_ = AdapterState::kDisconnected;
            session_requested_ = false;
            logout_result_ = ok();
        }
        cv_.notify_all();
    }

    void OnRspOrderInsert(CThostFtdcInputOrderField* input, CThostFtdcRspInfoField* info, int request_id,
                          bool last) override
    {
        if (!last || info == nullptr || info->ErrorID == 0) return;
        uint64_t internal = input == nullptr ? 0 : internal_order(input->OrderRef);
        const auto request = request_orders_.find(request_id);
        if (internal == 0 && request != request_orders_.end()) internal = request->second;
        emit_order_error(internal, 4, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
    }

    void OnRspOrderAction(CThostFtdcInputOrderActionField* input, CThostFtdcRspInfoField* info, int request_id,
                          bool last) override
    {
        if (!last || info == nullptr || info->ErrorID == 0) return;
        uint64_t internal = input == nullptr ? 0 : internal_order(input->OrderRef);
        const auto request = cancel_requests_.find(request_id);
        if (internal == 0 && request != cancel_requests_.end()) internal = request->second;
        emit_order_error(internal, 5, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
    }

    void OnErrRtnOrderInsert(CThostFtdcInputOrderField* input, CThostFtdcRspInfoField* info) override
    {
        if (input == nullptr || info == nullptr) return;
        emit_order_error(internal_order(input->OrderRef), 4, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
    }

    void OnErrRtnOrderAction(CThostFtdcOrderActionField* action, CThostFtdcRspInfoField* info) override
    {
        if (action == nullptr || info == nullptr) return;
        emit_order_error(internal_order(action->OrderRef), 5, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
    }

    uint64_t internal_order(const char* ref) const
    {
        if (ref == nullptr || *ref == '\0') return 0;
        try { return std::stoull(ref); } catch (...) { return 0; }
    }

    void emit_order(const CThostFtdcOrderField& source, uint64_t query_id = 0, bool query = false)
    {
        const uint64_t internal = internal_order(source.OrderRef);
        if (internal != 0) {
            auto& meta = order_refs_[internal];
            if (meta.order_ref.empty()) meta.order_ref = source.OrderRef;
            if (meta.contract.empty()) meta.contract = source.InstrumentID;
            if (meta.exchange_id.empty()) meta.exchange_id = source.ExchangeID;
            if (meta.front_id == 0) meta.front_id = source.FrontID;
            if (meta.session_id == 0) meta.session_id = source.SessionID;
        }
        FuturesOrderRecord order;
        order.account = account_;
        order.internal_order_id = internal;
        order.vendor_order_id = source.OrderSysID;
        order.contract = source.InstrumentID;
        order.side = source.Direction == THOST_FTDC_D_Buy ? Side::kBuy : Side::kSell;
        order.offset = source.CombOffsetFlag[0] == THOST_FTDC_OF_CloseToday
                           ? FuturesOffset::kCloseToday
                           : source.CombOffsetFlag[0] == THOST_FTDC_OF_CloseYesterday ? FuturesOffset::kCloseYesterday
                                                                                     : source.CombOffsetFlag[0] == THOST_FTDC_OF_Open ? FuturesOffset::kOpen
                                                                                                                                       : FuturesOffset::kClose;
        order.price_e4 = static_cast<int64_t>(source.LimitPrice * 10000.0);
        order.quantity = source.VolumeTotalOriginal;
        order.filled_quantity = source.VolumeTraded;
        order.status = source.OrderSubmitStatus == THOST_FTDC_OSS_InsertRejected
                           ? 4
                           : source.OrderSubmitStatus == THOST_FTDC_OSS_CancelRejected
                                 ? 5
                                 : source.OrderStatus == THOST_FTDC_OST_AllTraded
                                       ? 2
                                       : source.OrderStatus == THOST_FTDC_OST_Canceled ||
                                             source.OrderStatus == THOST_FTDC_OST_PartTradedNotQueueing ||
                                             source.OrderStatus == THOST_FTDC_OST_NoTradeNotQueueing
                                           ? 3
                                           : 1;
        if (query && query_handler_) {
            FuturesQueryEvent event;
            event.type = FuturesQueryEventType::kItem;
            event.account = account_;
            event.query_id = query_id;
            event.order = order;
            event.result = ok();
            query_handler_(event);
        } else if (order_handler_) {
            FuturesOrderPush push;
            push.account = account_;
            push.internal_order_id = internal;
            push.vendor_order_id = order.vendor_order_id;
            push.order = order;
            push.report_seq = ++report_seq_;
            push.message = source.StatusMsg;
            order_handler_(push);
        }
    }

    void emit_order_error(uint64_t internal, uint8_t status, uint32_t vendor_code, const char* message)
    {
        if (internal == 0 || !order_handler_) return;
        FuturesOrderRecord order;
        const auto pending = pending_orders_.find(internal);
        if (pending != pending_orders_.end()) {
            order = pending->second;
            pending_orders_.erase(pending);
        } else {
            order.account = account_;
            order.internal_order_id = internal;
        }
        order.status = status;
        FuturesOrderPush push;
        push.account = account_;
        push.internal_order_id = internal;
        push.vendor_order_id = order.vendor_order_id;
        push.order = std::move(order);
        push.report_seq = ++report_seq_;
        push.vendor_error_code = vendor_code;
        push.message = message == nullptr ? std::string{} : message;
        order_handler_(push);
    }

    void OnRtnOrder(CThostFtdcOrderField* order) override { if (order != nullptr) emit_order(*order); }
    void OnRspQryOrder(CThostFtdcOrderField* order, CThostFtdcRspInfoField* info, int, bool last) override
    {
        if (info != nullptr && info->ErrorID != 0 && query_handler_) {
            query_handler_(FuturesQueryEvent{FuturesQueryEventType::kFinished, account_, active_query_id_, {},
                                             error(AdapterResultCode::kRejected, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg)});
            return;
        }
        if (order != nullptr) emit_order(*order, active_query_id_, true);
        if (last && query_handler_)
            query_handler_(FuturesQueryEvent{FuturesQueryEventType::kFinished, account_, active_query_id_, {}, ok()});
    }

    void OnRtnTrade(CThostFtdcTradeField* trade) override
    {
        if (trade == nullptr || !trade_handler_) return;
        FuturesTradePush push;
        push.account = account_;
        push.internal_order_id = internal_order(trade->OrderRef);
        push.vendor_order_id = trade->OrderSysID;
        push.vendor_trade_id = trade->TradeID;
        push.price_e4 = static_cast<int64_t>(trade->Price * 10000.0);
        push.quantity = trade->Volume;
        push.report_seq = ++report_seq_;
        trade_handler_(push);
    }

    FundAccountKey account_;
    FuturesRuntimeConfig config_;
    CThostFtdcTraderApi* api_{nullptr};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    AdapterState state_{AdapterState::kDisconnected};
    bool login_done_{false};
    bool logout_done_{false};
    bool session_requested_{false};
    bool settlement_done_{false};
    LoginResult login_result_;
    LogoutResult logout_result_;
    LoginResult settlement_result_;
    int request_id_{0};
    uint64_t report_seq_{0};
    uint64_t active_query_id_{0};
    int front_id_{0};
    int session_id_{0};
    std::string broker_id_;
    std::string user_id_;
    std::string investor_id_;
    std::string password_;
    std::string front_address_;
    std::unordered_map<uint64_t, OrderMeta> order_refs_;
    std::unordered_map<int, uint64_t> request_orders_;
    std::unordered_map<int, uint64_t> cancel_requests_;
    std::unordered_map<uint64_t, FuturesOrderRecord> pending_orders_;
    FuturesOrderPushHandler order_handler_;
    FuturesTradePushHandler trade_handler_;
    FuturesQueryHandler query_handler_;
};

}  // namespace

InitResult CtpRuntime::init(const FuturesRuntimeConfig& config)
{
    if (config.vendor != Vendor::kCtp)
        return error(AdapterResultCode::kInvalidRequest, 0, "CTP runtime vendor is invalid");
    if (initialized_) {
        if (config.sdk_version != config_.sdk_version || config.runtime_path != config_.runtime_path)
            return error(AdapterResultCode::kRuntimeConfigConflict, 0, "CTP runtime configuration conflict");
        return ok();
    }
    config_ = config;
    initialized_ = true;
    return ok();
}

std::unique_ptr<IFuturesAdapter> CtpRuntime::create_adapter(const FundAccountKey& account)
{
    if (!initialized_) return nullptr;
    return std::make_unique<CtpAdapter>(account, config_);
}

ShutdownResult CtpRuntime::shutdown()
{
    initialized_ = false;
    config_ = FuturesRuntimeConfig{};
    return ok();
}

}  // namespace lumin::trade_gateway
