#include "trade_gateway/adapter/stock/stock.hpp"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace lumin::trade_gateway {
namespace {

AdapterResult result(AdapterResultCode code, std::string message = {})
{
    return AdapterResult{code, 0, std::move(message)};
}

class FakeStockAdapter final : public IStockAdapter {
 public:
    FakeStockAdapter(FundAccountKey account, FakeStockRuntime::PlaceMode place_mode, bool cancel_rejected)
        : account_(account), place_mode_(place_mode), cancel_rejected_(cancel_rejected)
    {}

    const FundAccountKey& account() const override { return account_; }
    AdapterState state() const override { return state_; }

    LoginResult login(const StockLoginRequest& request) override
    {
        if (request.account != account_ || request.user_id.empty() || request.password.empty())
            return result(AdapterResultCode::kInvalidRequest, "stock login credentials are incomplete");
        if (state_ == AdapterState::kConnected) return result(AdapterResultCode::kAlreadyLoggedIn);
        state_ = AdapterState::kConnected;
        return result(AdapterResultCode::kOk);
    }

    LogoutResult logout() override
    {
        if (state_ != AdapterState::kConnected) return result(AdapterResultCode::kNotLoggedIn);
        state_ = AdapterState::kDisconnected;
        return result(AdapterResultCode::kOk);
    }

    SubmitResult place_order(const StockOrderRequest& request) override
    {
        if (state_ != AdapterState::kConnected) return result(AdapterResultCode::kUnavailable);
        if (request.account != account_ || request.internal_order_id == 0 || request.symbol.empty() ||
            request.quantity <= 0 || request.price_e4 <= 0) {
            return result(AdapterResultCode::kInvalidRequest, "invalid stock order");
        }
        if (orders_.find(request.internal_order_id) != orders_.end())
            return result(AdapterResultCode::kRejected, "duplicate internal order id");

        StockOrderRecord order;
        order.account = account_;
        order.internal_order_id = request.internal_order_id;
        order.vendor_order_id = "FAKE-STOCK-" + std::to_string(++vendor_order_seq_);
        order.symbol = request.symbol;
        order.side = request.side;
        order.price_e4 = request.price_e4;
        order.quantity = request.quantity;
        if (place_mode_ == FakeStockRuntime::PlaceMode::kReject) {
            order.status = 4;  // rejected
            orders_.emplace(order.internal_order_id, order);
            emit_order(order, "fake stock reject");
            return result(AdapterResultCode::kRejected, "fake stock reject");
        }
        order.status = 1;  // accepted/reported
        orders_.emplace(order.internal_order_id, order);
        emit_order(order, {});

        if (place_mode_ == FakeStockRuntime::PlaceMode::kFill ||
            place_mode_ == FakeStockRuntime::PlaceMode::kPartialFill) {
            const int64_t fill_quantity = place_mode_ == FakeStockRuntime::PlaceMode::kFill
                                              ? order.quantity
                                              : std::max<int64_t>(1, order.quantity / 2);
            order.filled_quantity = fill_quantity;
            order.status = fill_quantity == order.quantity ? 2 : 1;
            orders_[order.internal_order_id] = order;
            emit_trade(order, fill_quantity, order.price_e4);
            if (fill_quantity == order.quantity) emit_order(order, {});
        }
        return result(AdapterResultCode::kOk);
    }

    SubmitResult cancel_order(const StockCancelRequest& request) override
    {
        if (state_ != AdapterState::kConnected) return result(AdapterResultCode::kUnavailable);
        if (request.account != account_) return result(AdapterResultCode::kInvalidRequest);
        const auto i = orders_.find(request.internal_order_id);
        if (i == orders_.end()) return result(AdapterResultCode::kNotFound);
        if (i->second.filled_quantity >= i->second.quantity)
            return result(AdapterResultCode::kRejected, "stock order already filled");
        if (cancel_rejected_) {
            i->second.status = 5;
            emit_order(i->second, "fake stock cancel reject");
            // The SDK accepted the cancel request; the asynchronous push is
            // the authoritative cancel rejection.
            return result(AdapterResultCode::kOk);
        }
        i->second.status = 3;  // cancelled
        emit_order(i->second, {});
        return result(AdapterResultCode::kOk);
    }

    QuerySubmitResult query_orders(const StockOrderQueryRequest& request) override
    {
        if (state_ != AdapterState::kConnected) return result(AdapterResultCode::kUnavailable);
        if (request.account != account_) return result(AdapterResultCode::kInvalidRequest);
        if (query_handler_) {
            query_handler_(StockQueryEvent{StockQueryEventType::kStarted, account_, request.query_id, {}, result(AdapterResultCode::kOk)});
            for (const auto& entry : orders_) {
                StockQueryEvent event;
                event.type = StockQueryEventType::kItem;
                event.account = account_;
                event.query_id = request.query_id;
                event.order = entry.second;
                event.result = result(AdapterResultCode::kOk);
                query_handler_(event);
            }
            query_handler_(StockQueryEvent{StockQueryEventType::kFinished, account_, request.query_id, {}, result(AdapterResultCode::kOk)});
        }
        return result(AdapterResultCode::kOk);
    }

    void set_order_push_handler(StockOrderPushHandler handler) override { order_handler_ = std::move(handler); }
    void set_trade_push_handler(StockTradePushHandler handler) override { trade_handler_ = std::move(handler); }
    void set_query_handler(StockQueryHandler handler) override { query_handler_ = std::move(handler); }

 private:
    void emit_order(const StockOrderRecord& order, std::string message)
    {
        if (!order_handler_) return;
        StockOrderPush push;
        push.account = account_;
        push.internal_order_id = order.internal_order_id;
        push.vendor_order_id = order.vendor_order_id;
        push.order = order;
        push.report_seq = ++report_seq_;
        push.message = std::move(message);
        order_handler_(push);
    }

    void emit_trade(const StockOrderRecord& order, int64_t quantity, int64_t price_e4)
    {
        if (!trade_handler_) return;
        StockTradePush push;
        push.account = account_;
        push.internal_order_id = order.internal_order_id;
        push.vendor_order_id = order.vendor_order_id;
        push.vendor_trade_id = "FAKE-STOCK-TRADE-" + std::to_string(++vendor_trade_seq_);
        push.price_e4 = price_e4;
        push.quantity = quantity;
        push.report_seq = ++report_seq_;
        trade_handler_(push);
    }

    FundAccountKey account_;
    FakeStockRuntime::PlaceMode place_mode_{FakeStockRuntime::PlaceMode::kAck};
    bool cancel_rejected_{false};
    AdapterState state_{AdapterState::kDisconnected};
    uint64_t vendor_order_seq_{0};
    uint64_t vendor_trade_seq_{0};
    uint64_t report_seq_{0};
    std::unordered_map<uint64_t, StockOrderRecord> orders_;
    StockOrderPushHandler order_handler_;
    StockTradePushHandler trade_handler_;
    StockQueryHandler query_handler_;
};

}  // namespace

InitResult FakeStockRuntime::init(const StockRuntimeConfig& config)
{
    if (config.vendor != Vendor::kMock && config.vendor != Vendor::kLdp &&
        config.vendor != Vendor::kAtp && config.vendor != Vendor::kMacli) {
        return result(AdapterResultCode::kInvalidRequest, "vendor is not a stock SDK");
    }
    if (initialized_) {
        if (config.vendor != config_.vendor || config.sdk_version != config_.sdk_version ||
            config.runtime_path != config_.runtime_path) {
            return result(AdapterResultCode::kRuntimeConfigConflict, "stock runtime configuration conflict");
        }
        return result(AdapterResultCode::kOk);
    }
    config_ = config;
    initialized_ = true;
    ++init_count_;
    return result(AdapterResultCode::kOk);
}

std::unique_ptr<IStockAdapter> FakeStockRuntime::create_adapter(const FundAccountKey& account)
{
    if (!initialized_) return nullptr;
    return std::make_unique<FakeStockAdapter>(account, place_mode_, cancel_rejected_);
}

ShutdownResult FakeStockRuntime::shutdown()
{
    initialized_ = false;
    config_ = StockRuntimeConfig{};
    return result(AdapterResultCode::kOk);
}

}  // namespace lumin::trade_gateway
