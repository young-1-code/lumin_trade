#pragma once
#include <string>
#include <vector>

#include "trade_gateway/domain/domain.hpp"
namespace lumin::trade_gateway {
class Journal {
 public:
    enum class Event { kAccepted, kReport, kCancelRequested };
    struct Record {
        Event event;
        uint64_t cl_ord_id;
        OrderStatus status;
    };
    virtual ~Journal() = default;
    virtual void append(Event, uint64_t, OrderStatus);
    const std::vector<Record>& records() const { return records_; }

 protected:
    std::vector<Record> records_;
};
class FileJournal final : public Journal {
 public:
    explicit FileJournal(std::string path);
    void append(Event, uint64_t, OrderStatus) override;
    bool healthy() const { return healthy_; }

 private:
    void load();
    std::string path_;
    bool healthy_{true};
};
}  // namespace lumin::trade_gateway
