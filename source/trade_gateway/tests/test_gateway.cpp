#include "trade_gateway/trade_gateway.hpp"

#include <cassert>
#include <memory>

using namespace lumin::trade_gateway;

static OrderRequest request(const char* key) {
  return OrderRequest{1, key, 7, "600000", Side::Buy, 100000, 100};
}

int main() {
  auto adapter = std::make_shared<MockAdapter>();
  auto journal = std::make_shared<Journal>();
  GatewayCore gateway(adapter, journal);
  gateway.start();

  adapter->set_place_mode(MockAdapter::PlaceMode::PartialFill);
  const auto id = gateway.place(request("a"));
  assert(gateway.find(id)->status == OrderStatus::PartFilled);
  assert(gateway.find(id)->cum_qty == 50);
  assert(gateway.cancel(id));
  assert(gateway.find(id)->status == OrderStatus::PartFilledCancel);

  assert(gateway.place(request("a")) == id);
  adapter->emit_duplicate_last_report();
  assert(gateway.find(id)->cum_qty == 50);

  adapter->set_place_mode(MockAdapter::PlaceMode::Fill);
  const auto filled = gateway.place(request("b"));
  assert(gateway.find(filled)->status == OrderStatus::Filled);

  auto bad = request("bad");
  bad.quantity = 0;
  const auto rejected = gateway.place(bad);
  assert(gateway.find(rejected)->status == OrderStatus::Rejected);
  gateway.stop();
}
