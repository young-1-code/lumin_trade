#include "market_data/replay_source.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>

namespace lumin::market_data {
namespace {

std::vector<std::string> split_csv(const std::string& line)
{
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (c == ',' && !quoted) {
            fields.push_back(field);
            field.clear();
        } else {
            field.push_back(c);
        }
    }
    fields.push_back(field);
    return fields;
}

std::string trim(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool parse_double(const std::string& text, double& value)
{
    try {
        size_t consumed = 0;
        value = std::stod(trim(text), &consumed);
        return consumed == trim(text).size() && std::isfinite(value);
    } catch (...) {
        return false;
    }
}

bool parse_i64(const std::string& text, int64_t& value)
{
    try {
        size_t consumed = 0;
        const auto clean = trim(text);
        value = std::stoll(clean, &consumed);
        return consumed == clean.size();
    } catch (...) {
        return false;
    }
}

bool parse_integer_number(const std::string& text, int64_t& value)
{
    if (parse_i64(text, value)) return true;
    double number = 0.0;
    if (!parse_double(text, number) || number < static_cast<double>(std::numeric_limits<int64_t>::min()) ||
        number > static_cast<double>(std::numeric_limits<int64_t>::max())) {
        return false;
    }
    value = static_cast<int64_t>(std::llround(number));
    return true;
}

// Python fetcher emits epoch ns. Accept YYYY-MM-DD too, which makes hand-made
// fixtures convenient and matches the date column returned by AkShare.
bool parse_timestamp(const std::string& text, int64_t& value)
{
    if (parse_i64(text, value)) return true;
    const auto clean = trim(text);
    if (clean.size() != 10 || clean[4] != '-' || clean[7] != '-') return false;
    int y = 0, m = 0, d = 0;
    try {
        y = std::stoi(clean.substr(0, 4));
        m = std::stoi(clean.substr(5, 2));
        d = std::stoi(clean.substr(8, 2));
    } catch (...) {
        return false;
    }
    if (y < 1 || m < 1 || m > 12 || d < 1) return false;
    const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
    constexpr int days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int max_day = days_in_month[m - 1] + (m == 2 && leap ? 1 : 0);
    if (d > max_day) return false;
    // Howard Hinnant's civil-date conversion, UTC midnight.
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int>(doe) - 719468;
    value = days * 86'400'000'000'000LL;
    return true;
}

bool fixed_price(const std::string& text, int64_t& value)
{
    double price = 0.0;
    if (!parse_double(text, price) || price < 0.0 || price > 9.0e12) return false;
    const double scaled = std::round(price * 10'000.0);
    if (scaled > static_cast<double>(std::numeric_limits<int64_t>::max())) return false;
    value = static_cast<int64_t>(scaled);
    return true;
}

bool optional_fixed_price(const std::string& text, int64_t& value)
{
    const auto clean = trim(text);
    if (clean.empty()) {
        value = 0;
        return true;
    }
    return fixed_price(clean, value);
}

bool optional_integer_number(const std::string& text, int64_t& value)
{
    const auto clean = trim(text);
    if (clean.empty()) {
        value = 0;
        return true;
    }
    return parse_integer_number(clean, value);
}

std::string json_value(const std::string& line, const std::string& key)
{
    const std::string needle = "\"" + key + "\"";
    const auto pos = line.find(needle);
    if (pos == std::string::npos) return {};
    const auto colon = line.find(':', pos + needle.size());
    if (colon == std::string::npos) return {};
    size_t begin = colon + 1;
    while (begin < line.size() && std::isspace(static_cast<unsigned char>(line[begin]))) ++begin;
    if (begin < line.size() && line[begin] == '"') {
        ++begin;
        const auto end = line.find('"', begin);
        return end == std::string::npos ? std::string{} : line.substr(begin, end - begin);
    }
    size_t end = begin;
    while (end < line.size() && line[end] != ',' && line[end] != '}') ++end;
    return trim(line.substr(begin, end - begin));
}

bool parse_hex_id(const std::string& text, uint8_t out[16])
{
    if (text.size() != 32) return false;
    for (size_t i = 0; i < 16; ++i) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        const int hi = nibble(text[i * 2]);
        const int lo = nibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool header(const std::vector<std::string>& fields, const char* expected)
{
    return !fields.empty() && trim(fields[0]) == expected;
}

int fail(std::string* error, size_t line, const char* reason)
{
    if (error != nullptr) {
        *error = "line " + std::to_string(line) + ": " + reason;
    }
    return 1;
}

}  // namespace

int ReplaySource::load_snapshots(const std::string& path, std::string* error)
{
    snapshots_.clear();
    std::ifstream input(path);
    if (!input) {
        if (error != nullptr) *error = "cannot open replay file: " + path;
        return 1;
    }
    std::string line;
    size_t line_number = 0;
    bool first = true;
    std::map<std::string, int64_t> previous_close;
    while (std::getline(input, line)) {
        ++line_number;
        if (trim(line).empty()) continue;
        const auto fields = split_csv(line);
        if (first) {
            first = false;
            if (header(fields, "symbol")) continue;
        }
        if (fields.size() < 7) return fail(error, line_number, "expected at least 7 CSV columns");
        SnapshotRecord record{};
        auto& out = record.value;
        // Nine-column rows are the original AkShare-compatible format.
        // Extended rows place limits before volume/amount, then add ten
        // bid/ask levels and status_flags.
        const bool extended = fields.size() >= 31;
        const std::string symbol = trim(fields[0]);
        if (symbol.empty() || symbol.size() >= sizeof(out.symbol)) return fail(error, line_number, "invalid symbol");
        std::memcpy(out.symbol, symbol.data(), symbol.size());
        if (!parse_timestamp(fields[1], out.ts_ns)) return fail(error, line_number, "invalid ts_ns/date");
        if (!fixed_price(fields[2], out.open) || !fixed_price(fields[3], out.high) ||
            !fixed_price(fields[4], out.low) || !fixed_price(fields[5], out.last)) {
            return fail(error, line_number, "invalid price");
        }
        size_t index = 6;
        if (fields.size() > index && !trim(fields[index]).empty()) {
            if (!fixed_price(fields[index], out.pre_close)) return fail(error, line_number, "invalid pre_close");
        } else {
            out.pre_close = previous_close[symbol];
        }
        ++index;
        if (extended) {
            if (!optional_fixed_price(fields[index], out.upper_limit) ||
                !optional_fixed_price(fields[index + 1], out.lower_limit)) {
                return fail(error, line_number, "invalid limit price");
            }
            index += 2;
        }
        if (fields.size() > index && !trim(fields[index]).empty() && !parse_integer_number(fields[index], out.total_volume)) {
            return fail(error, line_number, "invalid total_volume");
        }
        ++index;
        if (fields.size() > index && !trim(fields[index]).empty() && !parse_integer_number(fields[index], out.total_amount)) {
            return fail(error, line_number, "invalid total_amount");
        }
        ++index;
        if (extended) {
            for (auto& level : out.bids) {
                if (!optional_fixed_price(fields[index], level.price) ||
                    !optional_integer_number(fields[index + 1], level.qty)) {
                    return fail(error, line_number, "invalid bid level");
                }
                index += 2;
            }
            for (auto& level : out.asks) {
                if (!optional_fixed_price(fields[index], level.price) ||
                    !optional_integer_number(fields[index + 1], level.qty)) {
                    return fail(error, line_number, "invalid ask level");
                }
                index += 2;
            }
            if (fields.size() > index && !trim(fields[index]).empty()) {
                int64_t status = 0;
                if (!parse_integer_number(fields[index], status) || status < 0 || status > 0xFFFF) {
                    return fail(error, line_number, "invalid status_flags");
                }
                out.status_flags = static_cast<uint16_t>(status);
            }
        }
        out.md_seq = 1;
        for (const auto& prior : snapshots_) {
            if (std::strncmp(prior.value.symbol, out.symbol, sizeof(out.symbol)) == 0) out.md_seq = prior.value.md_seq + 1;
        }
        out.recv_ts_ns = out.ts_ns;
        previous_close[symbol] = out.last;
        snapshots_.push_back(record);
    }
    return snapshots_.empty() ? fail(error, 0, "replay file contains no rows") : 0;
}

int ReplaySource::load_signals(const std::string& path, std::string* error)
{
    signals_.clear();
    std::ifstream input(path);
    if (!input) {
        if (error != nullptr) *error = "cannot open signal file: " + path;
        return 1;
    }
    std::string line;
    size_t line_number = 0;
    bool first = true;
    while (std::getline(input, line)) {
        ++line_number;
        const auto clean = trim(line);
        if (clean.empty()) continue;
        SignalRecord record{};
        auto& out = record.value;
        if (clean.front() == '{') {
            const auto id = json_value(clean, "signal_id");
            const auto symbol = json_value(clean, "symbol");
            const auto ts = json_value(clean, "ts_ns");
            const auto direction = json_value(clean, "direction");
            const auto confidence = json_value(clean, "confidence_ppm");
            const auto score = json_value(clean, "score");
            const auto model = json_value(clean, "model_version");
            // `signal_source` is the canonical proto/JSON field. Keep
            // accepting the original offline fixture's `source` alias so
            // existing replay files remain readable during the migration.
            const auto signal_source = json_value(clean, "signal_source");
            const auto source_alias = json_value(clean, "source");
            const auto source = signal_source.empty() ? source_alias : signal_source;
            int64_t direction_value = 0;
            if (!parse_hex_id(id, out.signal_id) || symbol.empty() || symbol.size() >= sizeof(out.symbol) ||
                !parse_timestamp(ts, out.ts_ns) || !parse_i64(direction, direction_value) ||
                direction_value < -1 || direction_value > 1) {
                return fail(error, line_number, "invalid signal JSON");
            }
            int64_t confidence_value = 0;
            double score_value = 0.0;
            if (!parse_i64(confidence, confidence_value) || !parse_double(score, score_value) ||
                confidence_value < 0 || confidence_value > 1'000'000 || model.size() >= sizeof(out.model_version)) {
                return fail(error, line_number, "invalid signal confidence/score/model");
            }
            std::memcpy(out.symbol, symbol.data(), symbol.size());
            out.direction = static_cast<int32_t>(direction_value);
            out.confidence_ppm = static_cast<uint32_t>(confidence_value);
            out.score = static_cast<float>(score_value);
            std::memcpy(out.model_version, model.data(), model.size());
            if (source != "timing" && source != "cross" && source != "1" && source != "2") {
                return fail(error, line_number, "invalid signal_source");
            }
            out.source = source == "cross" || source == "2" ? 2 : 1;
            out.recv_ts_ns = out.ts_ns;
        } else {
            const auto fields = split_csv(clean);
            if (first && header(fields, "signal_id")) {
                first = false;
                continue;
            }
            first = false;
            if (fields.size() < 8) return fail(error, line_number, "expected 8 signal CSV columns");
            int64_t direction_value = 0;
            if (!parse_hex_id(trim(fields[0]), out.signal_id) || trim(fields[1]).empty() || trim(fields[1]).size() >= sizeof(out.symbol) ||
                !parse_timestamp(fields[2], out.ts_ns) || !parse_i64(fields[3], direction_value) ||
                direction_value < -1 || direction_value > 1) {
                return fail(error, line_number, "invalid signal CSV");
            }
            int64_t confidence_value = 0;
            double score_value = 0.0;
            if (!parse_i64(fields[4], confidence_value) || !parse_double(fields[5], score_value) ||
                confidence_value < 0 || confidence_value > 1'000'000 || trim(fields[6]).size() >= sizeof(out.model_version)) {
                return fail(error, line_number, "invalid signal CSV values");
            }
            const auto symbol = trim(fields[1]);
            std::memcpy(out.symbol, symbol.data(), symbol.size());
            out.direction = static_cast<int32_t>(direction_value);
            out.confidence_ppm = static_cast<uint32_t>(confidence_value);
            out.score = static_cast<float>(score_value);
            std::memcpy(out.model_version, trim(fields[6]).data(), trim(fields[6]).size());
            out.source = trim(fields[7]) == "cross" || trim(fields[7]) == "2" ? 2 : 1;
            out.recv_ts_ns = out.ts_ns;
        }
        signals_.push_back(record);
    }
    return signals_.empty() ? fail(error, 0, "signal file contains no rows") : 0;
}

}  // namespace lumin::market_data
