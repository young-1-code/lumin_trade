#pragma once

#include <memory>

#include "trade_gateway/adapter/stock/stock.hpp"
#include "trade_gateway/core/account_manager.hpp"

namespace lumin::trade_gateway {

class LdpRuntime final : public IStockRuntime {
 public:
    InitResult init(const StockRuntimeConfig&) override;
    bool initialized() const override { return initialized_; }
    std::unique_ptr<IStockAdapter> create_adapter(const FundAccountKey&) override;
    ShutdownResult shutdown() override;

 private:
    bool initialized_{false};
    StockRuntimeConfig config_;
};

inline AdapterResult register_ldp_runtime(AccountAdapterManager& manager)
{
    return manager.register_stock_runtime(Vendor::kLdp, std::make_shared<LdpRuntime>());
}

}  // namespace lumin::trade_gateway
