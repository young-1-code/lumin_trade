#include "trade_gateway/business/stock/ldp/ldp.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include "HSSecuTradeApi.h"

namespace lumin::trade_gateway {
namespace {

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

class LdpAdapter final : public IStockAdapter, private CHSSecuTradeSpi {
 public:
    LdpAdapter(FundAccountKey account, StockRuntimeConfig config)
        : account_(account), config_(std::move(config))
    {
        api_ = NewSecuTradeApi(config_.runtime_path.c_str());
        if (api_ != nullptr) api_->RegisterSpi(this);
    }

    ~LdpAdapter() override
    {
        if (api_ != nullptr) api_->ReleaseApi();
    }

    const FundAccountKey& account() const override { return account_; }
    AdapterState state() const override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    LoginResult login(const StockLoginRequest& request) override
    {
        if (api_ == nullptr) return error(AdapterResultCode::kRuntimeUnavailable, 0, "LDP API creation failed");
        if (request.account != account_ || request.password.empty() || request.server.empty())
            return error(AdapterResultCode::kInvalidRequest, 0, "LDP login parameters are incomplete");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ == AdapterState::kConnected) return error(AdapterResultCode::kAlreadyLoggedIn);
            password_ = request.password;
            account_id_ = std::to_string(account_.fund_account_id);
            login_done_ = false;
            login_requested_ = false;
            login_result_ = error(AdapterResultCode::kTimeout, 0, "LDP login timeout");
        }
        const int front_rc = api_->RegisterFront(request.server.c_str());
        if (front_rc != 0) return error(AdapterResultCode::kRejected, static_cast<uint32_t>(front_rc), "LDP register front failed");
        const int init_rc = api_->Init("", "", "", "", "");
        if (init_rc != 0) return error(AdapterResultCode::kRejected, static_cast<uint32_t>(init_rc), "LDP init failed");
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, std::chrono::seconds(15), [this] { return login_done_; })) return login_result_;
        return login_result_;
    }

    LogoutResult logout() override
    {
        CHSSecuTradeApi* api = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kNotLoggedIn);
            // This LDP revision has no user-logout request. Releasing the API
            // object is the SDK-defined account-session logout operation.
            state_ = AdapterState::kDisconnected;
            api = api_;
            api_ = nullptr;
        }
        if (api != nullptr) api->ReleaseApi();
        return ok();
    }

    SubmitResult place_order(const StockOrderRequest& request) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kUnavailable);
        if (request.account != account_ || request.internal_order_id == 0 || request.symbol.empty() ||
            request.quantity <= 0 || request.price_e4 <= 0) return error(AdapterResultCode::kInvalidRequest);
        CHSSecuReqOrderInsertField input{};
        const std::string exchange = request.symbol.rfind("6", 0) == 0 ? "1" : "2";
        copy_field(input.ExchangeID, exchange);
        copy_field(input.StockCode, request.symbol);
        input.OrderCommand = HS_CT_Limit;
        input.Direction = request.side == Side::kBuy ? HS_OD_Buy : HS_OD_Sell;
        input.OrderPrice = static_cast<double>(request.price_e4) / 10000.0;
        input.OrderVolume = request.quantity;
        copy_field(input.StockAccount, account_id_);
        const std::string order_ref = std::to_string(request.internal_order_id);
        copy_field(input.OrderRef, order_ref);
        input.ClientOrderID = static_cast<HSClientOrderID>(request.internal_order_id);
        copy_field(input.ExtOrderRef, order_ref);
        const int request_id = ++request_id_;
        const int rc = api_->ReqOrderInsert(&input, request_id);
        if (rc != 0) return error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "LDP order insert rejected");
        StockOrderRecord pending;
        pending.account = account_;
        pending.internal_order_id = request.internal_order_id;
        pending.symbol = request.symbol;
        pending.side = request.side;
        pending.price_e4 = request.price_e4;
        pending.quantity = request.quantity;
        pending.status = 1;
        pending_orders_[request.internal_order_id] = std::move(pending);
        order_refs_[request.internal_order_id] = order_ref;
        request_orders_[request_id] = request.internal_order_id;
        return ok();
    }

    SubmitResult cancel_order(const StockCancelRequest& request) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kUnavailable);
        if (request.account != account_ || request.internal_order_id == 0) return error(AdapterResultCode::kInvalidRequest);
        CHSSecuReqOrderActionField action{};
        const auto ref = order_refs_.find(request.internal_order_id);
        copy_field(action.OrderRef, ref == order_refs_.end() ? std::to_string(request.internal_order_id) : ref->second);
        if (!request.vendor_order_id.empty()) copy_field(action.BrokerOrderID, request.vendor_order_id);
        action.ClientOrderID = static_cast<HSClientOrderID>(request.internal_order_id);
        const int request_id = ++request_id_;
        const int rc = api_->ReqOrderAction(&action, request_id);
        if (rc == 0) cancel_requests_[request_id] = request.internal_order_id;
        return rc == 0 ? ok() : error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "LDP order cancel rejected");
    }

    QuerySubmitResult query_orders(const StockOrderQueryRequest& request) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != AdapterState::kConnected) return error(AdapterResultCode::kUnavailable);
        if (request.account != account_) return error(AdapterResultCode::kInvalidRequest);
        active_query_id_ = request.query_id;
        if (query_handler_) query_handler_(StockQueryEvent{StockQueryEventType::kStarted, account_, request.query_id, {}, ok()});
        CHSSecuReqQryOrderField query{};
        std::memset(query.OrderRef, 0, sizeof(query.OrderRef));
        const int rc = api_->ReqQryOrder(&query, ++request_id_);
        if (rc != 0) return error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "LDP order query rejected");
        return ok();
    }

    void set_order_push_handler(StockOrderPushHandler handler) override { order_handler_ = std::move(handler); }
    void set_trade_push_handler(StockTradePushHandler handler) override { trade_handler_ = std::move(handler); }
    void set_query_handler(StockQueryHandler handler) override { query_handler_ = std::move(handler); }

 private:
    void OnFrontConnected() override
    {
        std::string account_id;
        std::string password;
        int request_id = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (login_requested_ || state_ == AdapterState::kConnected || api_ == nullptr) return;
            login_requested_ = true;
            account_id = account_id_;
            password = password_;
            request_id = ++request_id_;
        }
        CHSSecuReqUserLoginField request{};
        copy_field(request.AccountID, account_id);
        copy_field(request.Password, password);
        const int rc = api_->ReqUserLogin(&request, request_id);
        if (rc != 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            login_done_ = true;
            login_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(rc), "LDP login request rejected");
            cv_.notify_all();
        }
    }

    void OnFrontDisconnected(int reason) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == AdapterState::kConnected) state_ = AdapterState::kDisconnected;
        if (!login_done_) {
            login_done_ = true;
            login_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(reason), "LDP front disconnected");
            cv_.notify_all();
        }
    }

    void OnRspUserLogin(CHSSecuRspUserLoginField*, CHSSecuRspInfoField* info, int, bool last) override
    {
        if (!last) return;
        std::lock_guard<std::mutex> lock(mutex_);
        login_done_ = true;
        if (info != nullptr && info->ErrorID != 0) {
            login_result_ = error(AdapterResultCode::kRejected, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
        } else {
            state_ = AdapterState::kConnected;
            login_result_ = ok();
        }
        cv_.notify_all();
    }

    void OnRspOrderInsert(CHSSecuRspOrderInsertField* response, CHSSecuRspInfoField* info, int request_id,
                          bool last) override
    {
        if (!last || info == nullptr || info->ErrorID == 0) return;
        uint64_t internal = response == nullptr
                                ? 0
                                : response->ClientOrderID != 0
                                      ? static_cast<uint64_t>(response->ClientOrderID)
                                      : parse_order_ref(response->OrderRef);
        const auto request = request_orders_.find(request_id);
        if (internal == 0 && request != request_orders_.end()) internal = request->second;
        emit_order_error(internal, 4, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
    }

    void OnRspOrderAction(CHSSecuRspOrderActionField* response, CHSSecuRspInfoField* info, int request_id,
                          bool last) override
    {
        if (!last || info == nullptr || info->ErrorID == 0) return;
        uint64_t internal = response == nullptr ? 0 : static_cast<uint64_t>(response->OrigClientOrderID);
        const auto request = cancel_requests_.find(request_id);
        if (internal == 0 && request != cancel_requests_.end()) internal = request->second;
        emit_order_error(internal, 5, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg);
    }

    uint64_t internal_order(const CHSSecuOrderField& source) const
    {
        if (source.ClientOrderID != 0) return static_cast<uint64_t>(source.ClientOrderID);
        return parse_order_ref(source.ExtOrderRef);
    }

    static uint64_t parse_order_ref(const char* value)
    {
        if (value == nullptr || *value == '\0') return 0;
        try { return std::stoull(value); } catch (...) { return 0; }
    }

    StockOrderRecord convert(const CHSSecuOrderField& source) const
    {
        StockOrderRecord order;
        order.account = account_;
        order.internal_order_id = internal_order(source);
        order.vendor_order_id = field(source.BrokerOrderID);
        order.symbol = field(source.StockCode);
        order.side = source.Direction == HS_OD_Buy ? Side::kBuy : Side::kSell;
        order.price_e4 = static_cast<int64_t>(source.OrderPrice * 10000.0);
        order.quantity = source.OrderVolume;
        order.filled_quantity = source.TradeVolume;
        order.status = source.OrderStatus == HS_OS_Traded
                           ? 2
                           : source.OrderStatus == HS_OS_Canceled || source.OrderStatus == HS_OS_CanceledWithPartsTraded
                                 ? 3
                                 : source.OrderStatus == HS_OS_CancelFailed
                                       ? 5
                                       : source.OrderStatus == HS_OS_Abandoned ? 4 : 1;
        return order;
    }

    void emit_order(const CHSSecuOrderField& source, bool query = false)
    {
        const auto order = convert(source);
        if (query && query_handler_) {
            StockQueryEvent event;
            event.type = StockQueryEventType::kItem;
            event.account = account_;
            event.query_id = active_query_id_;
            event.order = order;
            event.result = ok();
            query_handler_(event);
            return;
        }
        if (!order_handler_) return;
        StockOrderPush push;
        push.account = account_;
        push.internal_order_id = order.internal_order_id;
        push.vendor_order_id = order.vendor_order_id;
        push.order = order;
        push.report_seq = ++report_seq_;
        push.vendor_error_code = static_cast<uint32_t>(source.ErrorNo);
        push.message = field(source.ErrorMsg);
        order_handler_(push);
    }

    void emit_order_error(uint64_t internal, uint8_t status, uint32_t vendor_code, const char* message)
    {
        if (internal == 0 || !order_handler_) return;
        StockOrderRecord order;
        const auto pending = pending_orders_.find(internal);
        if (pending != pending_orders_.end()) {
            order = pending->second;
            pending_orders_.erase(pending);
        } else {
            order.account = account_;
            order.internal_order_id = internal;
        }
        order.status = status;
        StockOrderPush push;
        push.account = account_;
        push.internal_order_id = internal;
        push.vendor_order_id = order.vendor_order_id;
        push.order = std::move(order);
        push.report_seq = ++report_seq_;
        push.vendor_error_code = vendor_code;
        push.message = message == nullptr ? std::string{} : message;
        order_handler_(push);
    }

    void OnRtnOrder(CHSSecuOrderField* order) override { if (order != nullptr) emit_order(*order); }
    void OnRspQryOrder(CHSSecuOrderField* order, CHSSecuRspInfoField* info, int, bool last) override
    {
        if (info != nullptr && info->ErrorID != 0 && query_handler_) {
            query_handler_(StockQueryEvent{StockQueryEventType::kFinished, account_, active_query_id_, {},
                                            error(AdapterResultCode::kRejected, static_cast<uint32_t>(info->ErrorID), info->ErrorMsg)});
            return;
        }
        if (order != nullptr) emit_order(*order, true);
        if (last && query_handler_)
            query_handler_(StockQueryEvent{StockQueryEventType::kFinished, account_, active_query_id_, {}, ok()});
    }

    void OnRtnTrade(CHSSecuTradeField* trade) override
    {
        if (trade == nullptr || !trade_handler_) return;
        StockTradePush push;
        push.account = account_;
        push.internal_order_id = trade->ClientOrderID != 0 ? static_cast<uint64_t>(trade->ClientOrderID) : 0;
        push.vendor_order_id = field(trade->BrokerOrderID);
        push.vendor_trade_id = field(trade->TradeID);
        push.price_e4 = static_cast<int64_t>(trade->TradePrice * 10000.0);
        push.quantity = trade->TradeVolume;
        push.report_seq = ++report_seq_;
        trade_handler_(push);
    }

    FundAccountKey account_;
    StockRuntimeConfig config_;
    CHSSecuTradeApi* api_{nullptr};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    AdapterState state_{AdapterState::kDisconnected};
    bool login_done_{false};
    bool login_requested_{false};
    LoginResult login_result_;
    int request_id_{0};
    uint64_t report_seq_{0};
    uint64_t active_query_id_{0};
    std::string account_id_;
    std::string password_;
    std::unordered_map<uint64_t, std::string> order_refs_;
    std::unordered_map<int, uint64_t> request_orders_;
    std::unordered_map<int, uint64_t> cancel_requests_;
    std::unordered_map<uint64_t, StockOrderRecord> pending_orders_;
    StockOrderPushHandler order_handler_;
    StockTradePushHandler trade_handler_;
    StockQueryHandler query_handler_;
};

}  // namespace

InitResult LdpRuntime::init(const StockRuntimeConfig& config)
{
    if (config.vendor != Vendor::kLdp)
        return error(AdapterResultCode::kInvalidRequest, 0, "LDP runtime vendor is invalid");
    if (initialized_) {
        if (config.sdk_version != config_.sdk_version || config.runtime_path != config_.runtime_path)
            return error(AdapterResultCode::kRuntimeConfigConflict, 0, "LDP runtime configuration conflict");
        return ok();
    }
    config_ = config;
    initialized_ = true;
    return ok();
}

std::unique_ptr<IStockAdapter> LdpRuntime::create_adapter(const FundAccountKey& account)
{
    if (!initialized_) return nullptr;
    return std::make_unique<LdpAdapter>(account, config_);
}

ShutdownResult LdpRuntime::shutdown()
{
    if (initialized_) ReleaseApiStaticResource();
    initialized_ = false;
    config_ = StockRuntimeConfig{};
    return ok();
}

}  // namespace lumin::trade_gateway
