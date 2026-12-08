#include <chrono>
#include <iostream>
#include <string>
#include <thread>

#include "market_data/bar/bar_pipeline.h"
#include "market_data/replay/replay_source.h"

int main(int argc, char** argv)
{
    if (argc < 3 || argc > 4) {
        std::cerr << "usage: lumin-bar-replay snapshots.csv journal.jsonl [utc|shanghai-local]\n";
        return 2;
    }
    const std::string mode = argc == 4 ? argv[3] : "utc";
    if (mode != "utc" && mode != "shanghai-local") return 2;
    lumin::market_data::ReplaySource source;
    std::string error;
    if (source.load_snapshots(argv[1], &error) != 0) {
        std::cerr << error << '\n';
        return 1;
    }
    lumin::market_data::BarConfig config;
    config.journal_file = argv[2];
    config.legacy_local_timestamps = mode == "shanghai-local";
    lumin::market_data::BarPipeline pipeline;
    if (pipeline.init(config, &error) != 0) {
        std::cerr << error << '\n';
        return 1;
    }
    for (const auto& record : source.snapshots()) {
        // 离线工具可等待磁盘；生产 submit 仍保留队列满时显式失败的语义。
        while (pipeline.queued() >= 32'768 && !pipeline.failed()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!pipeline.submit(record.value)) {
            std::cerr << "bar pipeline full or failed; input was not silently dropped\n";
            return 1;
        }
    }
    if (!pipeline.finish()) return 1;
    std::cout << "replayed " << source.snapshots().size() << " snapshots through C++ 1m aggregator\n";
    return 0;
}
