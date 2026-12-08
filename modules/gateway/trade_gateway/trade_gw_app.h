// trade_gateway 应用骨架(锚《通信数据结构设计》§2.4 通道拓扑、§2.5 恢复):
// 三通道接线 + 引擎事件到 fanout 的线级投影 + 引擎 boot 变化触发 RESYNC。
// 业务桥接通过队列接入通道平面;本文件仍负责通道平面与恢复协议。
// 子单、撤单和预占请求由宿主注入业务 handler，在 step() 线程内执行并把回执
// 发布到 reports/fanout，保证 SPSC producer 只有一个归属者。
//
// 线程模型:单线程 step() 驱动 —— 排空 eng.evt、排空 md.snapshot、补两路
// 心跳;生产者 push 为短自旋(拥塞超时 51002),消费为两段式零等待。
// Thread/Shared 只影响建通道与接线方式:Shared 按 topic 订阅(重试直至
// 生产者出现),Thread 由测试注入 shm 指针。

#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include <flux/log.hpp>
#include <flux/macros.hpp>

// byte_channel 是只读依赖(独立仓库):-Wsign-compare 静默圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/codec/time.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "comm/wire/trade_manager_msgs.h"
#include "gateway/common/boot.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/frame_subscriber.h"
#include "gateway/common/topics.h"

namespace lumin::gw {

struct TradeGwConfig {
    MemoryType type = MemoryType::Shared;
    std::string topic_suffix;  // Shared 测试防串台(主进程留空)
    bool demo_mode = false;    // MVP: inject one parent order and fill child orders
    bool t0_enabled = false;   // subscribe to standalone T0 engine event stream
    // Re-sequence reports queued by business bridges at this single gateway
    // ingress so reports/fanout expose one monotonic report sequence.
    bool resequence_external_reports = false;
    Timing timing;
};

class TradeGwApp {
 public:
    // The process smoke and local portal fixture expose the first cash account
    // as A1001. Keep the built-in mock account aligned with that northbound
    // identifier so a real parent order can traverse the same child bridge and
    // receive fills during an end-to-end run.
    static constexpr uint32_t kDemoAccountId = 1001;

    using ChildOrderHandler = std::function<int(const wire::ChildOrderMsg&)>;
    using ChildCancelHandler = std::function<int(const wire::ChildCancelMsg&)>;
    using ReservationHandler = std::function<int(const wire::ResvRequest&, wire::ResvEvent&)>;
    using AccountLoginHandler =
        std::function<int(const wire::TradeAccountLoginCommand&, wire::GatewayAccountSessionReport&)>;
    using AccountLogoutHandler =
        std::function<int(const wire::TradeAccountLogoutCommand&, wire::GatewayAccountSessionReport&)>;

    // Thread 模式必须先 attach_engine/attach_md;Shared 模式按 topic 订阅,
    // 引擎/行情未启动时阻塞重试(锚 §2.5「重试直至出现」),返回 0。
    int init(const TradeGwConfig& cfg)
    {
        cfg_ = cfg;
        const std::string reports_topic = std::string(kTopicGwReports) + cfg.topic_suffix;
        const std::string fanout_topic = std::string(kTopicGwFanout) + cfg.topic_suffix;
        const std::string engine_topic = std::string(kTopicEngEvt) + cfg.topic_suffix;
        const std::string t0_engine_topic = std::string(kTopicT0Evt) + cfg.topic_suffix;
        const std::string md_topic = std::string(kTopicMdSnapshot) + cfg.topic_suffix;
        const std::string trade_manager_topic = std::string(kTopicTmGatewayCmd) + cfg.topic_suffix;

        // 同进程两个生产者共享一个 boot_id(boot.h 约定),心跳才能被对端
        // 一致识别为同一次网关启动。
        const uint64_t boot = generate_boot_id();
        reports_.set_boot_id(boot);
        fanout_.set_boot_id(boot);

        int result = reports_.create_or_recover(kCapGwReports, reports_topic, cfg.type, cfg.timing);
        if (result != 0) {
            return result;
        }
        result = fanout_.create_or_recover(kCapGwFanout, fanout_topic, cfg.type, cfg.timing);
        if (result != 0) {
            return result;
        }

        if (cfg.type == MemoryType::Thread) {
            if (engine_shm_ == nullptr || md_shm_ == nullptr) {
                return comm::kErrInvalidSubscription;
            }
            result = engine_.attach(engine_shm_, PopMode::kCopy, cfg.timing);
            if (result != 0) {
                return result;
            }
            result = md_.attach(md_shm_, PopMode::kPopLock, cfg.timing);
            if (result != 0) return result;
            if (trade_manager_shm_ != nullptr) {
                result = trade_manager_.attach(trade_manager_shm_, PopMode::kCopy, cfg.timing);
                if (result != 0) return result;
                trade_manager_ready_ = true;
            }
            return 0;
        }
        result = engine_.subscribe_retry(engine_topic, PopMode::kCopy, cfg.timing);
        if (result != 0) {
            return result;
        }
        if (cfg.t0_enabled) {
            result = t0_engine_.subscribe_retry(t0_engine_topic, PopMode::kCopy, cfg.timing);
            if (result != 0) return result;
        }
        result = md_.subscribe_retry(md_topic, PopMode::kPopLock, cfg.timing);
        if (result != 0) {
            return result;
        }
        result = trade_manager_.subscribe_retry(trade_manager_topic, PopMode::kCopy, cfg.timing);
        if (result == 0) trade_manager_ready_ = true;
        return result;
    }

    // Thread 模式注入口(init 前调用):测试用生产者 shm 指针直接接线。
    void attach_engine(void* shm) { engine_shm_ = shm; }
    void attach_md(void* shm) { md_shm_ = shm; }
    void attach_trade_manager(void* shm) { trade_manager_shm_ = shm; }

    void* reports_shm() const { return reports_.shm(); }
    void* fanout_shm() const { return fanout_.shm(); }

    // 单轮驱动:排空引擎事件/行情快照 → 发布外部回报 → 补两路心跳。
    // Child handlers enqueue reports while draining eng.evt; publishing the
    // queue afterwards keeps the child-order path observable in this step.
    // 帧校验/订阅类致命码(51xxx)上抛,调用方停循环并拒绝继续(锚 §2.5)。
    int step(uint64_t now_mono_ns)
    {
        int result = drain_engine();
        if (result != 0) {
            return result;
        }
        result = drain_md();
        if (result != 0) {
            return result;
        }
        result = drain_trade_manager_commands();
        if (result != 0) {
            return result;
        }
        result = drain_external_controls();
        if (result != 0) {
            return result;
        }
        result = drain_external_reports();
        if (result != 0) {
            return result;
        }
        result = reports_.send_heartbeat_if_due(now_mono_ns);
        if (result != 0) {
            return result;
        }
        return fanout_.send_heartbeat_if_due(now_mono_ns);
    }

    uint64_t engine_boot_id() const { return engine_.boot_id(); }
    bool engine_boot_changed() const { return engine_boot_changes_ > 0; }
    uint64_t fanout_last_seq() const { return fanout_.last_seq(); }
    uint64_t reports_last_seq() const { return reports_.last_seq(); }
    uint64_t engine_msg_count() const { return engine_msg_count_; }
    uint64_t md_frame_count() const { return md_frame_count_; }
    uint64_t fanout_congestion() const { return fanout_.congestion_count(); }
    bool md_silent(uint64_t now_mono_ns) const { return md_.silent(now_mono_ns); }
    uint64_t demo_order_count() const { return demo_order_count_; }
    uint64_t demo_report_count() const { return demo_report_count_; }
    uint64_t reservation_event_count() const { return reservation_event_count_; }
    uint64_t resync_epoch() const { return resync_epoch_; }
    uint32_t last_resync_record_count() const { return last_resync_record_count_; }

    // The strategy engine emits child orders on the same single-consumer step
    // loop. The business bridge is injected by the process host so this
    // channel-plane class remains independent from GatewayCore.
    void set_child_order_handler(ChildOrderHandler handler) { child_order_handler_ = std::move(handler); }
    void set_child_cancel_handler(ChildCancelHandler handler) { child_cancel_handler_ = std::move(handler); }
    void set_reservation_handler(ReservationHandler handler) { reservation_handler_ = std::move(handler); }
    void set_account_login_handler(AccountLoginHandler handler) { account_login_handler_ = std::move(handler); }
    void set_account_logout_handler(AccountLogoutHandler handler) { account_logout_handler_ = std::move(handler); }

    int publish_account_session_report(const wire::GatewayAccountSessionReport& report)
    {
        int result = reports_.push(static_cast<uint16_t>(comm::MsgType::kGatewayAccountSessionReport),
                                   comm::kSrcGateway, &report, sizeof(report));
        if (result != 0) return result;
        return fanout_.push(static_cast<uint16_t>(comm::MsgType::kGatewayAccountSessionReport),
                            comm::kSrcGateway, &report, sizeof(report));
    }

    int publish_reservation_event(const wire::ResvEvent& event)
    {
        // Keep the latest ledger event even if a downstream channel is
        // temporarily congested. The event is authoritative once accepted
        // and will be replayed at RESYNC.
        reservation_events_[std::make_pair(event.parent_id, event.kind)] = event;
        int result = reports_.push(static_cast<uint16_t>(comm::MsgType::kResvEvent), comm::kSrcGateway,
                                   &event, sizeof(event));
        if (result != 0) return result;
        result = fanout_.push(static_cast<uint16_t>(comm::MsgType::kResvEvent), comm::kSrcGateway,
                              &event, sizeof(event));
        if (result == 0) ++reservation_event_count_;
        return result;
    }

    // Control producers enqueue EntityCtrl here; the step thread is the sole
    // producer of the SPSC reports channel and publishes controls in order.
    int enqueue_entity_control(const wire::EntityCtrl& control)
    {
        std::lock_guard<std::mutex> lock(external_reports_mutex_);
        external_controls_.push_back(control);
        return 0;
    }

    // 业务桥接线程不能直接操作 reports_ 的 SPSC producer。先入队，再由
    // step() 所在线程统一发布两路回报。
    int enqueue_external_report(const wire::ExecutionReport& report)
    {
        std::lock_guard<std::mutex> lock(external_reports_mutex_);
        ExternalReport pending{report, false};
        if (cfg_.resequence_external_reports) {
            pending.report.report_seq = ++external_report_seq_;
            if (pending.report.rpt_type == static_cast<uint8_t>(wire::RptType::kFill)) {
                pending.report.fill_no = pending.report.report_seq;
            }
        } else if (pending.report.report_seq > external_report_seq_) {
            external_report_seq_ = pending.report.report_seq;
        }
        if (cfg_.demo_mode &&
            (pending.report.rpt_type == static_cast<uint8_t>(wire::RptType::kAck) ||
             pending.report.rpt_type == static_cast<uint8_t>(wire::RptType::kFill))) {
            ++demo_report_count_;
        }
        external_reports_.push_back(std::move(pending));
        return 0;
    }

    // MVP-only control injection. The gateway is the sole producer of the
    // reports channel, so the demo order enters the same path as a future BFF
    // EntityCtrl request without introducing a second producer.
    int start_demo(uint64_t now_epoch_ns)
    {
        if (!cfg_.demo_mode || demo_started_) return 0;
        wire::EntityCtrl create{};
        create.ctrl_id = 1;
        create.entity_id = 1001;
        create.acct_id = kDemoAccountId;
        create.prod_id = 1;
        std::strncpy(create.symbol, "600519", sizeof(create.symbol) - 1);
        create.entity = 1;
        create.action = 1;  // create
        create.biz = static_cast<uint8_t>(wire::Biz::kSpot);
        create.side = static_cast<uint8_t>(wire::Side::kBuy);
        create.algo = 1;  // TWAP
        create.total_qty = 100;
        create.time_start_ns = static_cast<int64_t>(now_epoch_ns - 1'000'000'000ULL);
        create.time_end_ns = static_cast<int64_t>(now_epoch_ns + 60'000'000'000ULL);
        create.params[0] = {static_cast<uint16_t>(comm::ParamKey::kSliceInterval), 1, 0, 1};
        create.params[1] = {static_cast<uint16_t>(comm::ParamKey::kMaxOrderPerSlice), 1, 0, 1};
        if (enqueue_entity_control(create) != 0) return comm::kErrChannelUnavailable;
        wire::EntityCtrl start = create;
        start.ctrl_id = 2;
        start.action = 2;  // start
        if (enqueue_entity_control(start) != 0) return comm::kErrChannelUnavailable;
        demo_started_ = true;
        return 0;
    }

 private:
    template <typename Msg>
    struct SnapshotRecord {
        uint32_t src_id = comm::kSrcEngine;
        Msg msg{};
    };

    int drain_external_reports()
    {
        std::lock_guard<std::mutex> lock(external_reports_mutex_);
        while (!external_reports_.empty()) {
            ExternalReport& pending = external_reports_.front();
            if (!pending.reports_sent) {
                const int result = reports_.push(static_cast<uint16_t>(comm::MsgType::kExecReport),
                                                 comm::kSrcGateway, &pending.report, sizeof(pending.report));
                if (result != 0) {
                    return result;
                }
                // Keep the item until fanout succeeds. This prevents a
                // transient fanout stall from dropping the engine report;
                // the flag also prevents duplicate reports on retry.
                pending.reports_sent = true;
            }
            const int result = fanout_.push(static_cast<uint16_t>(comm::MsgType::kExecReport),
                                            comm::kSrcGateway, &pending.report, sizeof(pending.report));
            if (result != 0) {
                return result;
            }
            remember_execution_report(pending.report);
            external_reports_.pop_front();
        }
        return 0;
    }

    int drain_trade_manager_commands()
    {
        // Thread-mode unit tests inject only engine/md channels. The command
        // channel is a Shared-mode deployment dependency and is intentionally
        // absent from that in-process fixture.
        if (!trade_manager_ready_) return 0;
        for (;;) {
            Frame frame{};
            const int result = trade_manager_.pop_frame(frame);
            if (result == channel_status::kWouldBlock) return 0;
            if (result != 0) return result;
            switch (static_cast<comm::MsgType>(frame.hdr.msg_type)) {
                case comm::MsgType::kTradeAccountLoginCommand: {
                    if (frame.body_len != sizeof(wire::TradeAccountLoginCommand)) return comm::kErrFrameCheck;
                    if (!account_login_handler_) break;
                    wire::TradeAccountLoginCommand command{};
                    std::memcpy(&command, frame.body, sizeof(command));
                    wire::GatewayAccountSessionReport report{};
                    report.command_id = command.command_id;
                    report.request_id = command.request_id;
                    report.fund_account_id = command.fund_account_id;
                    report.vendor = command.vendor;
                    report.asset_class = command.asset_class;
                    report.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
                    const int handled = account_login_handler_(command, report);
                    if (handled != 0) return handled;
                    const int published = publish_account_session_report(report);
                    if (published != 0) return published;
                    break;
                }
                case comm::MsgType::kTradeAccountLogoutCommand: {
                    if (frame.body_len != sizeof(wire::TradeAccountLogoutCommand)) return comm::kErrFrameCheck;
                    if (!account_logout_handler_) break;
                    wire::TradeAccountLogoutCommand command{};
                    std::memcpy(&command, frame.body, sizeof(command));
                    wire::GatewayAccountSessionReport report{};
                    report.command_id = command.command_id;
                    report.request_id = command.request_id;
                    report.fund_account_id = command.fund_account_id;
                    report.vendor = command.vendor;
                    report.asset_class = command.asset_class;
                    report.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
                    const int handled = account_logout_handler_(command, report);
                    if (handled != 0) return handled;
                    const int published = publish_account_session_report(report);
                    if (published != 0) return published;
                    break;
                }
                case comm::MsgType::kTradeOrderCommand: {
                    if (frame.body_len != sizeof(wire::TradeOrderCommand) || child_order_handler_ == nullptr)
                        return frame.body_len == sizeof(wire::TradeOrderCommand) ? 0 : comm::kErrFrameCheck;
                    wire::TradeOrderCommand command{};
                    std::memcpy(&command, frame.body, sizeof(command));
                    wire::ChildOrderMsg child{};
                    child.parent_id = command.parent_id;
                    child.intent_id = command.command_id;
                    child.client_order_id = command.client_order_id != 0 ? command.client_order_id : command.order_id;
                    child.acct_id = command.acct_id;
                    child.prod_id = command.prod_id;
                    std::memcpy(child.symbol, command.symbol, sizeof(child.symbol));
                    child.biz = command.biz;
                    child.side = command.side;
                    child.type = command.type;
                    child.source = static_cast<uint8_t>(wire::IntentSource::kManual);
                    child.price = command.price;
                    child.qty = command.qty;
                    child.position_flag = command.position_flag;
                    const int handled = child_order_handler_(child);
                    if (handled != 0) return handled;
                    break;
                }
                case comm::MsgType::kTradeCancelCommand: {
                    if (frame.body_len != sizeof(wire::TradeCancelCommand) || child_cancel_handler_ == nullptr)
                        return frame.body_len == sizeof(wire::TradeCancelCommand) ? 0 : comm::kErrFrameCheck;
                    wire::TradeCancelCommand command{};
                    std::memcpy(&command, frame.body, sizeof(command));
                    wire::ChildCancelMsg cancel{};
                    cancel.parent_id = 0;
                    cancel.client_order_id = command.client_order_id;
                    cancel.reason = command.reason;
                    const int handled = child_cancel_handler_(cancel);
                    if (handled != 0) return handled;
                    break;
                }
                default:
                    break;
            }
        }
    }

    int drain_external_controls()
    {
        std::lock_guard<std::mutex> lock(external_reports_mutex_);
        while (!external_controls_.empty()) {
            const wire::EntityCtrl& control = external_controls_.front();
            const int result = reports_.push(static_cast<uint16_t>(comm::MsgType::kEntityCtrl),
                                             comm::kSrcGateway, &control, sizeof(control));
            if (result != 0) return result;
            external_controls_.pop_front();
        }
        return 0;
    }

    int drain_engine()
    {
        auto drain = [this](auto& subscriber) {
            Frame frame{};
            for (;;) {
                const int result = subscriber.pop_frame(frame);
                if (result == channel_status::kWouldBlock) break;
                if (result != 0) return result;
                const int handled = handle_engine_frame(frame);
                if (handled != 0) return handled;
            }
            return 0;
        };
        int result = drain(engine_);
        if (result != 0) return result;
        if (cfg_.type == MemoryType::Shared && cfg_.t0_enabled) {
            result = drain(t0_engine_);
            if (result != 0) return result;
        }
        // take_boot_changed 读后清:每轮只触发一次 RESYNC,避免重复风暴。
        if (engine_.take_boot_changed()) {
            ++engine_boot_changes_;
            return send_resync(engine_.boot_id());
        }
        if (cfg_.type == MemoryType::Shared && cfg_.t0_enabled && t0_engine_.take_boot_changed())
            return send_resync(t0_engine_.boot_id());
        return 0;
    }

    int drain_md()
    {
        Frame frame{};
        for (;;) {
            const int result = md_.pop_frame(frame);
            if (result == channel_status::kWouldBlock) {
                break;
            }
            if (result != 0) {
                return result;
            }
            ++md_frame_count_;
        }
        return 0;
    }

    // 0x0103、0x0105–0x0107 是引擎/T0 回执、状态、进度和事件,按线级原样投影到
    // fanout (src_id 保持原生产者,seq 由 fanout 通道重编);子单、撤单和预占指令交给业务
    // handler，handler 的回报由同一 step 线程发布。
    int handle_engine_frame(const Frame& frame)
    {
        switch (static_cast<comm::MsgType>(frame.hdr.msg_type)) {
            case comm::MsgType::kCtrlAck:
            case comm::MsgType::kParentState:
            case comm::MsgType::kProgressSnapshot:
            case comm::MsgType::kT0Event:
                return project_to_fanout(frame.hdr, frame.body, frame.body_len);
            case comm::MsgType::kChildOrder:
                if (cfg_.demo_mode && frame.body_len == sizeof(wire::ChildOrderMsg)) {
                    wire::ChildOrderMsg order{};
                    std::memcpy(&order, frame.body, sizeof(order));
                    if (child_order_handler_) {
                        const int result = child_order_handler_(order);
                        if (result == 0) ++demo_order_count_;
                        return result;
                    }
                    return emit_demo_fill(order);
                }
                if (frame.body_len == sizeof(wire::ChildOrderMsg) && child_order_handler_) {
                    wire::ChildOrderMsg order{};
                    std::memcpy(&order, frame.body, sizeof(order));
                    return child_order_handler_(order);
                }
                ++engine_msg_count_;
                return 0;
            case comm::MsgType::kChildCancel:
                if (frame.body_len == sizeof(wire::ChildCancelMsg) && child_cancel_handler_) {
                    wire::ChildCancelMsg cancel{};
                    std::memcpy(&cancel, frame.body, sizeof(cancel));
                    return child_cancel_handler_(cancel);
                }
                ++engine_msg_count_;
                return 0;
            case comm::MsgType::kResvRequest:
                if (frame.body_len != sizeof(wire::ResvRequest)) return comm::kErrFrameCheck;
                if (reservation_handler_ == nullptr) {
                    ++engine_msg_count_;
                    return 0;
                }
                {
                    wire::ResvRequest request{};
                    std::memcpy(&request, frame.body, sizeof(request));
                    wire::ResvEvent event{};
                    const int result = reservation_handler_(request, event);
                    if (result != 0) return result;
                    FLUX_INFO(flux::get("trade-gateway"),
                              "reservation parent={} kind={} op={} qty={} amount={} err={}",
                              request.parent_id, static_cast<unsigned>(request.kind),
                              static_cast<unsigned>(request.op), request.qty, request.amount,
                              event.err_code);
                    ++engine_msg_count_;
                    return publish_reservation_event(event);
                }
            default:
                return 0;  // heartbeat 已在 FrameSubscriber 内跟踪
        }
    }

    int emit_demo_fill(const wire::ChildOrderMsg& order)
    {
        wire::ExecutionReport ack{};
        ack.client_order_id = order.client_order_id;
        ack.cl_ord_id = order.client_order_id;
        ack.parent_id = order.parent_id;
        ack.report_seq = ++demo_report_count_;
        std::memcpy(ack.symbol, order.symbol, sizeof(ack.symbol));
        ack.acct_id = order.acct_id;
        ack.prod_id = order.prod_id;
        ack.rpt_type = static_cast<uint8_t>(wire::RptType::kAck);
        ack.biz = order.biz;
        ack.side = order.side;
        ack.price = order.price;
        ack.qty = order.qty;
        ack.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
        int result = publish_demo_report(ack);
        if (result != 0) return result;

        wire::ExecutionReport fill = ack;
        fill.report_seq = ++demo_report_count_;
        fill.rpt_type = static_cast<uint8_t>(wire::RptType::kFill);
        fill.filled_qty = order.qty;
        fill.avg_fill_price = order.price;
        fill.fill_no = fill.report_seq;
        result = publish_demo_report(fill);
        if (result == 0) ++demo_order_count_;
        return result;
    }

    int publish_demo_report(const wire::ExecutionReport& report)
    {
        int result = reports_.push(static_cast<uint16_t>(comm::MsgType::kExecReport), comm::kSrcGateway, &report, sizeof(report));
        if (result != 0) return result;
        result = fanout_.push(static_cast<uint16_t>(comm::MsgType::kExecReport), comm::kSrcGateway, &report, sizeof(report));
        if (result == 0) remember_execution_report(report);
        return result;
    }

    // 投影保留 msg_type/src_id/ts_ns,只重编本通道 seq 并重算 CRC。
    int project_to_fanout(const wire::MsgHeader& hdr, const void* body, uint16_t body_len)
    {
        wire::MsgHeader projected = hdr;
        projected.seq = fanout_.last_seq() + 1;
        wire::finalize_crc32(projected, body);
        const int result = fanout_.push_raw(projected, body, body_len);
        if (result != 0) return result;
        remember_engine_snapshot(static_cast<comm::MsgType>(hdr.msg_type), hdr.src_id, body, body_len);
        return 0;
    }

    // 引擎重启:reports(给引擎)与 fanout(给 query_gateway)分别发送
    // RESYNC_BEGIN → 快照 → RESYNC_END。fanout 重放完整查询快照;
    // reports 只重放引擎能消费的成交/预占事件,避免把引擎自产的状态消息
    // 反向投递到 reports 通道。每个通道的 END.record_count 只统计实际发送的记录数。
    int send_resync(uint64_t boot_id)
    {
        const auto make_mark = [boot_id](uint32_t count) {
            wire::ResyncMark mark{};
            mark.boot_id = boot_id;
            mark.record_count = count;
            mark.ts_ns = lumin::codec::epoch_ns_now();
            return mark;
        };
        const auto push_mark = [](auto& publisher, uint16_t type, const wire::ResyncMark& mark) {
            return publisher.push(type, comm::kSrcGateway, &mark, sizeof(mark));
        };

        // Reports channel: strategy engine consumes only ExecutionReport and
        // ResvEvent from this channel.
        const wire::ResyncMark reports_begin = make_mark(0);
        int result = push_mark(reports_, static_cast<uint16_t>(comm::MsgType::kResyncBegin), reports_begin);
        if (result != 0) return result;
        uint32_t reports_count = 0;
        for (const auto& entry : reservation_events_) {
            result = reports_.push(static_cast<uint16_t>(comm::MsgType::kResvEvent), comm::kSrcGateway,
                                   &entry.second, sizeof(entry.second));
            if (result != 0) return result;
            ++reports_count;
        }
        for (const auto& report : execution_reports_) {
            result = reports_.push(static_cast<uint16_t>(comm::MsgType::kExecReport), comm::kSrcGateway,
                                   &report, sizeof(report));
            if (result != 0) return result;
            ++reports_count;
        }
        const wire::ResyncMark reports_end = make_mark(reports_count);
        result = push_mark(reports_, static_cast<uint16_t>(comm::MsgType::kResyncEnd), reports_end);
        if (result != 0) return result;

        // Fanout channel: deterministic order keeps replay stable across runs.
        const wire::ResyncMark fanout_begin = make_mark(0);
        result = push_mark(fanout_, static_cast<uint16_t>(comm::MsgType::kResyncBegin), fanout_begin);
        if (result != 0) return result;
        uint32_t fanout_count = 0;
        result = replay_map(fanout_, static_cast<uint16_t>(comm::MsgType::kCtrlAck),
                            ctrl_acks_, fanout_count);
        if (result != 0) return result;
        result = replay_map(fanout_, static_cast<uint16_t>(comm::MsgType::kParentState),
                            parent_states_, fanout_count);
        if (result != 0) return result;
        result = replay_map(fanout_, static_cast<uint16_t>(comm::MsgType::kProgressSnapshot),
                            progress_snapshots_, fanout_count);
        if (result != 0) return result;
        result = replay_map(fanout_, static_cast<uint16_t>(comm::MsgType::kT0Event),
                            t0_events_, fanout_count);
        if (result != 0) return result;
        for (const auto& entry : reservation_events_) {
            result = fanout_.push(static_cast<uint16_t>(comm::MsgType::kResvEvent), comm::kSrcGateway,
                                  &entry.second, sizeof(entry.second));
            if (result != 0) return result;
            ++fanout_count;
        }
        for (const auto& report : execution_reports_) {
            result = fanout_.push(static_cast<uint16_t>(comm::MsgType::kExecReport), comm::kSrcGateway,
                                  &report, sizeof(report));
            if (result != 0) return result;
            ++fanout_count;
        }
        const wire::ResyncMark fanout_end = make_mark(fanout_count);
        result = push_mark(fanout_, static_cast<uint16_t>(comm::MsgType::kResyncEnd), fanout_end);
        if (result != 0) return result;
        ++resync_epoch_;
        last_resync_record_count_ = fanout_count;
        return 0;
    }

    template <typename Msg, typename Publisher>
    static int replay_map(Publisher& publisher, uint16_t msg_type,
                          const std::map<uint64_t, SnapshotRecord<Msg>>& records, uint32_t& count)
    {
        for (const auto& entry : records) {
            const int result = publisher.push(msg_type, entry.second.src_id,
                                              &entry.second.msg, sizeof(entry.second.msg));
            if (result != 0) return result;
            ++count;
        }
        return 0;
    }

    void remember_execution_report(const wire::ExecutionReport& report)
    {
        execution_reports_.push_back(report);
        while (execution_reports_.size() > kMaxResyncReports) execution_reports_.pop_front();
    }

    void remember_engine_snapshot(comm::MsgType type, uint32_t src_id,
                                  const void* body, uint16_t body_len)
    {
        if (body == nullptr) return;
        switch (type) {
            case comm::MsgType::kCtrlAck:
                if (body_len == sizeof(wire::CtrlAck)) {
                    wire::CtrlAck msg{};
                    std::memcpy(&msg, body, sizeof(msg));
                    ctrl_acks_[msg.ctrl_id] = SnapshotRecord<wire::CtrlAck>{src_id, msg};
                }
                break;
            case comm::MsgType::kParentState:
                if (body_len == sizeof(wire::ParentStateMsg)) {
                    wire::ParentStateMsg msg{};
                    std::memcpy(&msg, body, sizeof(msg));
                    parent_states_[msg.parent_id] = SnapshotRecord<wire::ParentStateMsg>{src_id, msg};
                }
                break;
            case comm::MsgType::kProgressSnapshot:
                if (body_len == sizeof(wire::ProgressSnapshotMsg)) {
                    wire::ProgressSnapshotMsg msg{};
                    std::memcpy(&msg, body, sizeof(msg));
                    progress_snapshots_[msg.parent_id] = SnapshotRecord<wire::ProgressSnapshotMsg>{src_id, msg};
                }
                break;
            case comm::MsgType::kT0Event:
                if (body_len == sizeof(wire::T0EventMsg)) {
                    wire::T0EventMsg msg{};
                    std::memcpy(&msg, body, sizeof(msg));
                    t0_events_[msg.instance_id] = SnapshotRecord<wire::T0EventMsg>{src_id, msg};
                }
                break;
            default:
                break;
        }
    }

    TradeGwConfig cfg_{};
    // Reports are consumed by both strategy_engine and trade-manager. Keep
    // the same frame layout while using the multi-subscriber publisher so
    // each consumer receives an independent cursor.
    FramePublisher<Pulisher, Subscriber> reports_;
    FramePublisher<Pulisher, Subscriber> fanout_;
    FrameSubscriber<Subscriber> engine_;
    FrameSubscriber<Subscriber> t0_engine_;
    FrameSubscriber<Subscriber> md_;
    FrameSubscriber<SpscSubscriber> trade_manager_;
    bool trade_manager_ready_ = false;
    void* engine_shm_ = nullptr;
    void* md_shm_ = nullptr;
    void* trade_manager_shm_ = nullptr;
    uint64_t engine_boot_changes_ = 0;
    uint64_t engine_msg_count_ = 0;
    uint64_t md_frame_count_ = 0;
    bool demo_started_ = false;
    uint64_t demo_order_count_ = 0;
    uint64_t demo_report_count_ = 0;
    uint64_t reservation_event_count_ = 0;
    uint64_t external_report_seq_ = 0;
    static constexpr size_t kMaxResyncReports = 1024;
    std::map<uint64_t, SnapshotRecord<wire::CtrlAck>> ctrl_acks_;
    std::map<uint64_t, SnapshotRecord<wire::ParentStateMsg>> parent_states_;
    std::map<uint64_t, SnapshotRecord<wire::ProgressSnapshotMsg>> progress_snapshots_;
    std::map<uint64_t, SnapshotRecord<wire::T0EventMsg>> t0_events_;
    std::map<std::pair<uint64_t, uint8_t>, wire::ResvEvent> reservation_events_;
    std::deque<wire::ExecutionReport> execution_reports_;
    uint64_t resync_epoch_ = 0;
    uint32_t last_resync_record_count_ = 0;
    ChildOrderHandler child_order_handler_;
    ChildCancelHandler child_cancel_handler_;
    ReservationHandler reservation_handler_;
    AccountLoginHandler account_login_handler_;
    AccountLogoutHandler account_logout_handler_;
    struct ExternalReport {
        wire::ExecutionReport report{};
        bool reports_sent = false;
    };
    std::mutex external_reports_mutex_;
    std::deque<wire::EntityCtrl> external_controls_;
    std::deque<ExternalReport> external_reports_;
};

}  // namespace lumin::gw
