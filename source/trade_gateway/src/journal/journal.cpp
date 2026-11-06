#include "trade_gateway/journal/journal.hpp"

#include <fstream>
namespace lumin::trade_gateway {
void Journal::append(Event event, uint64_t id, OrderStatus status)
{
    records_.push_back({event, id, status});
}
namespace {
constexpr uint32_t kMagic = 0x4c544a31;
struct DiskRecord {
    uint32_t magic;
    uint8_t event;
    uint8_t status;
    uint16_t reserved;
    uint64_t id;
};
}  // namespace
FileJournal::FileJournal(std::string path) : path_(std::move(path))
{
    load();
}
void FileJournal::load()
{
    std::ifstream input(path_, std::ios::binary);
    if (!input) return;
    DiskRecord d{};
    while (input.read(reinterpret_cast<char*>(&d), sizeof(d))) {
        if (d.magic != kMagic || d.event > 2 || d.status > 7) {
            healthy_ = false;
            break;
        }
        records_.push_back({static_cast<Event>(d.event), d.id, static_cast<OrderStatus>(d.status)});
    }
    if (!input.eof()) healthy_ = false;
}
void FileJournal::append(Event event, uint64_t id, OrderStatus status)
{
    if (!healthy_) return;
    DiskRecord d{kMagic, static_cast<uint8_t>(event), static_cast<uint8_t>(status), 0, id};
    std::ofstream output(path_, std::ios::binary | std::ios::app);
    if (!output || !output.write(reinterpret_cast<const char*>(&d), sizeof(d))) {
        healthy_ = false;
        return;
    }
    output.flush();
    Journal::append(event, id, status);
}
}  // namespace lumin::trade_gateway
