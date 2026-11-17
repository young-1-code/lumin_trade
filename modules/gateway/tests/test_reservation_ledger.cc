#include <cassert>

#include "comm/wire/engine_gateway_msgs.h"
#include "gateway/trade_gateway/reservation_ledger.h"

using lumin::gw::ReservationLedger;
using lumin::wire::ResvEvent;
using lumin::wire::ResvRequest;

int main()
{
    ReservationLedger ledger;
    ledger.set_limits(42, 1, {1'000'000, 0});

    ResvRequest reserve{};
    reserve.parent_id = 42;
    reserve.request_id = 7;
    reserve.kind = 1;
    reserve.op = 1;
    reserve.reason = 1;
    reserve.amount = 800'000;
    ResvEvent event{};
    assert(ledger.apply(reserve, event) == 0);
    assert(event.evt == 1 && event.err_code == 0 && event.delta == 800'000 && event.balance == 800'000);

    ResvEvent duplicate{};
    assert(ledger.apply(reserve, duplicate) == 0);
    assert(duplicate.evt == event.evt && duplicate.balance == event.balance);

    ResvEvent consumed{};
    assert(ledger.consume(42, 1, 10, 300'000, consumed));
    assert(consumed.evt == 2 && consumed.delta == -300'000 && consumed.balance == 500'000);

    ResvRequest too_large = reserve;
    too_large.request_id = 8;
    too_large.amount = 600'000;
    assert(ledger.apply(too_large, event) == 0);
    assert(event.err_code == ReservationLedger::kErrInsufficient);

    ResvRequest release{};
    release.parent_id = 42;
    release.request_id = 9;
    release.kind = 1;
    release.op = 2;
    release.reason = 2;
    assert(ledger.apply(release, event) == 0);
    assert(event.evt == 3 && event.delta == -500'000 && event.balance == 0);

    ResvEvent invalid_consume{};
    assert(!ledger.consume(42, 1, 1, -1, invalid_consume));
    assert(invalid_consume.err_code == ReservationLedger::kErrInvalid);

    ResvEvent overflow{};
    assert(!ledger.release_consumed(42, 1, 0, 2'000'000, overflow));
    assert(overflow.err_code == ReservationLedger::kErrOverflow);

    // A process restart must preserve both balances and request idempotency.
    const std::string snapshot = ledger.serialize();
    ReservationLedger restored;
    assert(restored.restore(snapshot));
    ResvEvent duplicate_after_restart{};
    assert(restored.apply(reserve, duplicate_after_restart) == 0);
    assert(duplicate_after_restart.evt == 1 && duplicate_after_restart.balance == 800'000);
    ResvEvent release_after_restart{};
    ResvRequest release_again = release;
    release_again.request_id = 10;
    assert(restored.apply(release_again, release_after_restart) == 0);
    assert(release_after_restart.evt == 3 && release_after_restart.balance == 0);

    int persisted = 0;
    restored.set_persist_callback([&persisted] { ++persisted; });
    restored.set_limits(42, 1, {2'000'000, 0});
    assert(persisted == 1);
    return 0;
}
