from __future__ import annotations
from datetime import datetime, timezone
from zoneinfo import ZoneInfo
import threading, time

class WeekdayTradingCalendar:
    def __init__(self, timezone="Asia/Shanghai", holidays=(), sessions=None): self.timezone=timezone; self.holidays=set(holidays); self.sessions=sessions or {}
    def phase_at(self, minute):
        for name, bounds in self.sessions.items():
            if bounds[0]<=minute<bounds[1]: return name
        if 565<=minute<570:return "PRE_OPEN"
        if 570<=minute<690:return "CONTINUOUS_AM"
        if 690<=minute<780:return "LUNCH_BREAK"
        if 780<=minute<890:return "CONTINUOUS_PM"
        if 890<=minute<900:return "PRE_CLOSE"
        if 900<=minute<1020:return "POST_CLOSE"
        return "CLOSED"
    def session_at(self, at):
        if at.tzinfo is None: at = at.replace(tzinfo=timezone.utc)
        local=at.astimezone(ZoneInfo(self.timezone)); date=local.date().isoformat(); trading=local.weekday()<5 and date not in self.holidays; minute=local.hour*60+local.minute
        return {"tradeDate":date,"trading":trading,"phase":self.phase_at(minute) if trading else "HOLIDAY","timeZone":self.timezone,"minute":minute}

DEFAULT_SCHEDULES=(
 {"id":"preopen-baseline","oncePerTradeDate":True,"phases":["PRE_OPEN"],"checkIds":["gateway.heartbeat_timeout","gateway.boot_id_changed","account.heartbeat","bff.push_latency"]},
 {"id":"continuous-fast","intervalSeconds":15,"phases":["CONTINUOUS_AM","CONTINUOUS_PM","PRE_CLOSE"],"checkIds":["gateway.heartbeat_timeout","gateway.seq_gap","trade.order_ack_latency","trade.unsettled_orders","account.heartbeat","market.quote_stale","model.signal_stale","bff.push_latency"]},
 {"id":"lunch-health","intervalSeconds":60,"phases":["LUNCH_BREAK"],"checkIds":["replica.mysql_lag","replica.redis_lag"]},
 {"id":"post-close","intervalSeconds":60,"phases":["POST_CLOSE"],"checkIds":["reconciliation.mismatch"]},)

class TradingDayScheduler:
    def __init__(self, calendar=None, schedules=DEFAULT_SCHEDULES, on_due=None, tick_seconds=1): self.calendar=calendar or WeekdayTradingCalendar(); self.schedules=list(schedules); self.on_due=on_due or (lambda **_:None); self.tick_seconds=tick_seconds; self.last_run={}; self.running=False; self._thread=None
    def tick(self, at=None):
        at=at or datetime.now().astimezone()
        if at.tzinfo is None: at = at.replace(tzinfo=timezone.utc)
        session=self.calendar.session_at(at); due=[]
        if not session["trading"]: return {"session":session,"due":due}
        for schedule in self.schedules:
            if session["phase"] not in schedule.get("phases",[]): continue
            key=(session["tradeDate"],schedule["id"]); previous=self.last_run.get(key)
            once = schedule.get("oncePerTradeDate", schedule.get("once_per_trade_date", False))
            interval = schedule.get("intervalSeconds", schedule.get("interval_seconds", 0))
            if once and previous: continue
            if previous and (at-previous).total_seconds()<interval: continue
            self.last_run[key]=at; item={"schedule":schedule,"session":session,"at":at}; due.append(item); self.on_due(**item)
        return {"session":session,"due":due}
    def start(self):
        if self.running:return
        self.running=True
        def loop():
            while self.running:
                try:self.tick()
                except Exception: pass
                time.sleep(self.tick_seconds)
        self._thread=threading.Thread(target=loop,daemon=True); self._thread.start()
    def stop(self): self.running=False
    def health(self): return {"running":self.running,"schedules":len(self.schedules)}
