#include "trade_gateway/trade_gateway.hpp"

#include <cassert>
#include <cstdio>
#include <memory>

using namespace lumin::trade_gateway;

static OrderRequest request(const char* key) {
  return OrderRequest{1, key, 7, "600000", Side::Buy, 100000, 100};
}

int main() {
  const char* journal_path = "/tmp/lumin_trade_gateway_test.wal";
  std::remove(journal_path);
  {
    FileJournal journal(journal_path);
    journal.append(Journal::Event::Accepted, 42, OrderStatus::Unreported);
    assert(journal.healthy());
  }
  {
    FileJournal journal(journal_path);
    assert(journal.healthy());
    assert(journal.records().size() == 1);
    assert(journal.records()[0].cl_ord_id == 42);
  }

  auto adapter = std::make_shared<MockAdapter>();
  auto journal = std::make_shared<Journal>();
  auto risk = std::make_shared<BasicRiskChecker>();
  GatewayCore gateway(adapter, journal, risk);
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

  risk->set_kill_switch(true);
  const auto killed = gateway.place(request("killed"));
  assert(gateway.find(killed)->status == OrderStatus::Rejected);

  risk->set_kill_switch(false);
  adapter->set_cancel_rejected(true);
  adapter->set_place_mode(MockAdapter::PlaceMode::Ack);
  const auto cancel_rejected = gateway.place(request("cancel-rejected"));
  assert(gateway.cancel(cancel_rejected));
  assert(gateway.find(cancel_rejected)->status == OrderStatus::CancelRejected);
  gateway.stop();
}
