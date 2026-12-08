#pragma once

#include <memory>

#include "trade_gateway/adapter/futures/futures.hpp"
#include "trade_gateway/core/account_manager.hpp"

namespace lumin::trade_gateway {

class CtpRuntime final : public IFuturesRuntime {
 public:
    InitResult init(const FuturesRuntimeConfig&) override;
    bool initialized() const override { return initialized_; }
    std::unique_ptr<IFuturesAdapter> create_adapter(const FundAccountKey&) override;
    ShutdownResult shutdown() override;

 private:
    bool initialized_{false};
    FuturesRuntimeConfig config_;
};

inline AdapterResult register_ctp_runtime(AccountAdapterManager& manager)
{
    return manager.register_futures_runtime(Vendor::kCtp, std::make_shared<CtpRuntime>());
}

}  // namespace lumin::trade_gateway
