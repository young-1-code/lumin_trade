#include "lumin/t0_strategy/runtime.hpp"

#include <bit>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <iterator>
#include <sstream>
#include <type_traits>
#include <unistd.h>

#include "lumin/t0_strategy/wire_adapter.hpp"

namespace lumin::t0 {

namespace {
std::string hex_encode(const void* data, size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::string output;
    output.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        output.push_back(digits[bytes[i] >> 4]);
        output.push_back(digits[bytes[i] & 0x0f]);
    }
    return output;
}
int hex_value(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}
bool hex_decode(std::string_view encoded, void* output, size_t size) {
    if (encoded.size() != size * 2) return false;
    auto* bytes = static_cast<unsigned char*>(output);
    for (size_t i = 0; i < size; ++i) {
        const int high = hex_value(encoded[i * 2]);
        const int low = hex_value(encoded[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        bytes[i] = static_cast<unsigned char>((high << 4) | low);
    }
    return true;
}
template <typename T>
bool parse_integer(std::string_view value, T& output) {
    try {
        size_t used = 0;
        const std::string text(value);
        if constexpr (std::is_signed_v<T>) output = static_cast<T>(std::stoll(text, &used));
        else output = static_cast<T>(std::stoull(text, &used));
        return used == text.size();
    } catch (...) { return false; }
}
std::vector<std::string> split(std::string_view value, char separator) {
    std::vector<std::string> result;
    size_t start = 0;
    while (start <= value.size()) {
        const size_t end = value.find(separator, start);
        result.emplace_back(value.substr(start, end == std::string_view::npos ? value.size() - start : end - start));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return result;
}
bool replay_text(std::string_view text, const std::function<void(uint64_t, const std::string&, int64_t)>& handler) {
    size_t start = 0;
    while (start < text.size()) {
        const size_t end = text.find('\n', start);
        const bool final_fragment = end == std::string_view::npos;
        const std::string line(text.substr(start, final_fragment ? text.size() - start : end - start));
        start = final_fragment ? text.size() : end + 1;
        if (line.empty()) continue;
        std::istringstream stream(line);
        uint64_t id = 0;
        int64_t ts = 0;
        std::string event;
        if (!(stream >> id >> ts >> event)) {
            // A Redis SET can be interrupted between the payload and its
            // trailing newline. It is safe to drop only that final fragment;
            // malformed complete records in the middle remain fatal.
            if (final_fragment) return true;
            return false;
        }
        handler(id, event, ts);
    }
    return true;
}
}  // namespace

bool encode_event(const Event& event, std::string& encoded) {
    std::ostringstream output;
    output << "v1|";
    switch (event.type) {
        case EventType::ExecutionReport: output << "R|" << hex_encode(&event.report, sizeof(event.report)); break;
        case EventType::ReservationEvent: output << "V|" << hex_encode(&event.reservation, sizeof(event.reservation)); break;
        case EventType::EntityControl: output << "C|" << hex_encode(&event.control, sizeof(event.control)); break;
        case EventType::Availability: output << "A|" << event.availability.t0_instance_id << '|' << event.availability.available_trade_qty << '|' << event.availability.snapshot_seq << '|' << event.availability.effective_ts_ns << '|' << event.availability.trading_day; break;
        case EventType::Market: output << "M|" << hex_encode(event.market.symbol.data(), event.market.symbol.size()) << '|' << event.market.md_seq << '|' << event.market.ts_ns << '|' << event.market.recv_ts_ns << '|' << event.market.last_e4; break;
        case EventType::Signal: output << "S|" << hex_encode(event.signal.symbol.data(), event.signal.symbol.size()) << '|' << event.signal.ts_ns << '|' << event.signal.direction << '|' << event.signal.confidence_ppm << '|' << std::bit_cast<uint32_t>(event.signal.score) << '|' << hex_encode(event.signal.model_version.data(), event.signal.model_version.size()) << '|' << hex_encode(event.signal.signal_id.data(), event.signal.signal_id.size()); break;
        case EventType::Timer: output << "T"; break;
        case EventType::ResyncBegin: output << "B|" << hex_encode(&event.resync, sizeof(event.resync)); break;
        case EventType::ResyncEnd: output << "E|" << hex_encode(&event.resync, sizeof(event.resync)); break;
        default: return false;
    }
    encoded = output.str();
    return true;
}

bool decode_event(std::string_view encoded, Event& event) {
    const auto fields = split(encoded, '|');
    if (fields.size() < 2 || fields[0] != "v1") return false;
    event = Event{};
    if (fields[1] == "B" || fields[1] == "E") {
        if (fields.size() != 3 || !hex_decode(fields[2], &event.resync, sizeof(event.resync))) return false;
        event.type = fields[1] == "B" ? EventType::ResyncBegin : EventType::ResyncEnd;
        return true;
    }
    if (fields[1] == "R" || fields[1] == "V" || fields[1] == "C") {
        if (fields.size() != 3) return false;
        if (fields[1] == "R") { event.type = EventType::ExecutionReport; if (!hex_decode(fields[2], &event.report, sizeof(event.report))) return false; event.t0_instance_id = event.report.parent_id; }
        else if (fields[1] == "V") { event.type = EventType::ReservationEvent; if (!hex_decode(fields[2], &event.reservation, sizeof(event.reservation))) return false; event.t0_instance_id = event.reservation.parent_id; }
        else { event.type = EventType::EntityControl; if (!hex_decode(fields[2], &event.control, sizeof(event.control))) return false; event.t0_instance_id = event.control.entity_id; }
        // Ordinary reports have parent_id=0 but still contribute to the
        // shared stream's RESYNC record count. Only controls require an id.
        return fields[1] != "C" || event.t0_instance_id != 0;
    }
    if (fields[1] == "A" && fields.size() == 7) {
        if (!parse_integer(fields[2], event.availability.t0_instance_id) || !parse_integer(fields[3], event.availability.available_trade_qty) || !parse_integer(fields[4], event.availability.snapshot_seq) || !parse_integer(fields[5], event.availability.effective_ts_ns) || !parse_integer(fields[6], event.availability.trading_day)) return false;
        event.type = EventType::Availability; event.t0_instance_id = event.availability.t0_instance_id; return true;
    }
    if (fields[1] == "M" && fields.size() == 7) {
        std::string symbol(fields[2].size() / 2, '\0');
        if (!hex_decode(fields[2], symbol.data(), symbol.size()) || !parse_integer(fields[3], event.market.md_seq) || !parse_integer(fields[4], event.market.ts_ns) || !parse_integer(fields[5], event.market.recv_ts_ns) || !parse_integer(fields[6], event.market.last_e4)) return false;
        event.type = EventType::Market; event.market.symbol = std::move(symbol); event.now_ns = event.market.recv_ts_ns; return true;
    }
    if (fields[1] == "S" && fields.size() == 9) {
        std::string symbol(fields[2].size() / 2, '\0'); std::string model(fields[7].size() / 2, '\0'); uint32_t score = 0;
        if (!hex_decode(fields[2], symbol.data(), symbol.size()) || !parse_integer(fields[3], event.signal.ts_ns) || !parse_integer(fields[4], event.signal.direction) || !parse_integer(fields[5], event.signal.confidence_ppm) || !parse_integer(fields[6], score) || !hex_decode(fields[7], model.data(), model.size()) || !hex_decode(fields[8], event.signal.signal_id.data(), event.signal.signal_id.size())) return false;
        event.type = EventType::Signal; event.signal.symbol = std::move(symbol); event.signal.model_version = std::move(model); event.signal.score = std::bit_cast<float>(score); return true;
    }
    return fields[1] == "T" && (fields.size() == 2 || (fields.size() == 3 && fields[2].empty()));
}

void IntentSender::enqueue(const Intent& intent, const Config& config) {
    orders_.push_back(encode_child_order(intent, config));
}

std::vector<lumin::wire::ChildOrderMsg> IntentSender::drain_orders() {
    std::vector<lumin::wire::ChildOrderMsg> result;
    result.swap(orders_);
    return result;
}

void IntentSender::requeue_orders(std::vector<lumin::wire::ChildOrderMsg> orders) {
    if (orders.empty()) return;
    orders.insert(orders.end(), std::make_move_iterator(orders_.begin()),
                  std::make_move_iterator(orders_.end()));
    orders_.swap(orders);
}

void EventPump::push(Event event) { queue_.push_back(std::move(event)); }

bool EventPump::dispatch_one(const std::function<void(const Event&)>& handler) {
    if (queue_.empty()) return false;
    Event event = std::move(queue_.front());
    queue_.pop_front();
    handler(event);
    return true;
}

bool T0Runtime::add(std::unique_ptr<T0Instance> instance) {
    if (!instance || instance->config().t0_instance_id == 0) return false;
    const uint64_t id = instance->config().t0_instance_id;
    return instances_.emplace(id, std::move(instance)).second;
}

bool T0Runtime::create(std::unique_ptr<T0Instance> instance) {
    return add(std::move(instance));
}

std::vector<T0Instance*> T0Runtime::instances_for_symbol(std::string_view symbol) {
    std::vector<T0Instance*> result;
    for (auto& item : instances_) {
        if (item.second->config().symbol == symbol) result.push_back(item.second.get());
    }
    return result;
}

std::vector<T0Instance*> T0Runtime::instances() {
    std::vector<T0Instance*> result;
    result.reserve(instances_.size());
    for (auto& item : instances_) result.push_back(item.second.get());
    return result;
}

T0Instance* T0Runtime::find(uint64_t t0_instance_id) {
    const auto it = instances_.find(t0_instance_id);
    return it == instances_.end() ? nullptr : it->second.get();
}

bool T0Runtime::submit(Event event) {
    if (event.type == EventType::Market || event.type == EventType::Signal) {
        const std::string& symbol = event.type == EventType::Market ? event.market.symbol : event.signal.symbol;
        bool accepted = false;
        for (const auto& item : instances_) {
            if (item.second->config().symbol != symbol) continue;
            Event routed = event;
            routed.t0_instance_id = item.first;
            pump_.push(std::move(routed));
            accepted = true;
        }
        return accepted;
    }
    return find(event.t0_instance_id) != nullptr && (pump_.push(std::move(event)), true);
}

size_t T0Runtime::dispatch_all() {
    size_t count = 0;
    while (pump_.dispatch_one([this](const Event& event) { handle(event); })) ++count;
    return count;
}

void T0Runtime::handle(const Event& event) {
    T0Instance* instance = find(event.t0_instance_id);
    if (instance == nullptr) return;
    switch (event.type) {
        case EventType::Market: instance->on_market(event.market, event.now_ns); break;
        case EventType::Signal: instance->on_signal(event.signal); break;
        case EventType::Availability: instance->on_availability(event.availability); break;
        case EventType::ExecutionReport: instance->on_execution_report(event.report); break;
        case EventType::ReservationEvent:
            instance->set_reservation_result(event.reservation.request_id, event.reservation.err_code == 0, event.now_ns);
            break;
        case EventType::EntityControl:
            // Controls are consumed by T0Process, where acknowledgements and
            // cancel/reservation outputs can be emitted through the process
            // transport.  Keep this branch for forward-compatible transports.
            break;
        case EventType::Timer:
        case EventType::ResyncBegin:
        case EventType::ResyncEnd: break;
    }
}

size_t T0Runtime::decide_all(int64_t now_ns) {
    size_t count = 0;
    for (auto& pair : instances_) {
        for (const Intent& intent : pair.second->decide(now_ns)) {
            sender_.enqueue(intent, pair.second->config());
            ++count;
        }
    }
    return count;
}

std::vector<lumin::wire::ChildOrderMsg> T0Runtime::drain_orders() { return sender_.drain_orders(); }

void T0Runtime::requeue_orders(std::vector<lumin::wire::ChildOrderMsg> orders) {
    sender_.requeue_orders(std::move(orders));
}

bool Journal::append(uint64_t t0_instance_id, const std::string& event, int64_t ts_ns) {
    const std::filesystem::path path(path_);
    if (path.has_parent_path()) {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) return false;
    }
    std::ofstream output(path_, std::ios::app);
    if (!output) return false;
    output << t0_instance_id << '\t' << ts_ns << '\t' << event << '\n';
    output.flush();
    if (!output) return false;
    // flush() only transfers bytes to the kernel. Force the append to stable
    // storage before acknowledging the input event so a host crash cannot
    // lose a command that the process has already consumed.
    const int fd = ::open(path_.c_str(), O_WRONLY | O_APPEND);
    if (fd < 0) return false;
    const int result = ::fsync(fd);
    (void)::close(fd);
    return result == 0;
}

bool Journal::replay(const std::function<void(uint64_t, const std::string&, int64_t)>& handler) const {
    std::ifstream input(path_);
    if (!input) return true;
    std::string line;
    while (std::getline(input, line)) {
        if (input.eof()) break;  // ignore a partially written final line
        std::istringstream stream(line);
        uint64_t id = 0;
        int64_t ts = 0;
        std::string event;
        if (!(stream >> id >> ts >> event)) {
            // append() always writes a newline, so an unterminated final line
            // is a torn record. Ignore that tail while rejecting corruption
            // in any complete record.
            if (input.eof()) break;
            return false;
        }
        handler(id, event, ts);
    }
    return true;
}

bool RedisJournal::append(uint64_t t0_instance_id, const std::string& event, int64_t ts_ns) {
    // RedisCache::get returns false both for a missing key and for a failed
    // command.  Probe the connection first and again after a failed read so a
    // transient outage cannot make us overwrite the durable journal with a
    // newly created empty value.
    if (!cache_.ping()) return false;
    std::string current;
    if (!cache_.get(key_, current) && !cache_.ping()) return false;
    std::ostringstream line;
    line << t0_instance_id << '\t' << ts_ns << '\t' << event << '\n';
    current += line.str();
    return cache_.put_sync(key_, current);
}

bool RedisJournal::replay(const std::function<void(uint64_t, const std::string&, int64_t)>& handler) const {
    std::string current;
    if (!cache_.get(key_, current)) {
        // An absent journal is a valid first start, but an unavailable Redis
        // store must fail recovery closed.
        return cache_.ping();
    }
    return replay_text(current, handler);
}

}  // namespace lumin::t0
