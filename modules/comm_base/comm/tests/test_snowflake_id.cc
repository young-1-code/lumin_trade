#include <cassert>
#include <cstdint>
#include <set>

#include "comm/snowflake_id.h"

int main()
{
    using lumin::comm::SnowflakeIdGenerator;
    SnowflakeIdGenerator parent(17);
    std::set<uint64_t> ids;
    for (int i = 0; i < 10'000; ++i) {
        const uint64_t id = parent.next();
        assert(id != 0);
        assert((id >> 63) == 0);
        assert(((id >> 12) & SnowflakeIdGenerator::kMaxWorkerId) == 17);
        assert(ids.insert(id).second);
    }

    SnowflakeIdGenerator child(18);
    const uint64_t child_id = child.next();
    assert(ids.count(child_id) == 0);
    assert(((child_id >> 12) & SnowflakeIdGenerator::kMaxWorkerId) == 18);
    child.observe(child_id);
    assert(child.next() > child_id);
    return 0;
}
