import asyncio
import json
import time
import unittest
from unittest.mock import patch
from datetime import datetime, timezone

from ops_monitor_agent.agent import OpsMonitorAgent, create_default_agent
from ops_monitor_agent.checks import create_default_checks, evaluate_check
from ops_monitor_agent.contracts import create_event
from ops_monitor_agent.incident import IncidentManager
from ops_monitor_agent.query import ReadOnlyQueryClient
from ops_monitor_agent.repository import InMemoryOpsRepository
from ops_monitor_agent.scheduler import TradingDayScheduler, WeekdayTradingCalendar
from ops_monitor_agent.notifier import AdminBackendNotifier
from ops_monitor_agent.llm import OpenAICompatibleDiagnosisProvider
from ops_monitor_agent.server import create_agent_server


class TestOpsMonitorAgent(unittest.TestCase):
    def test_agent_server_requires_explicit_service_token(self):
        agent = create_default_agent(scheduler_options={"schedules": []})
        with self.assertRaises(ValueError):
            create_agent_server(agent=agent)
        with self.assertRaises(ValueError):
            create_agent_server(agent=agent, token="ops-agent-local-dev")

    def test_incident_dedup_and_version(self):
        repo = InMemoryOpsRepository()
        manager = IncidentManager(repo)
        event = create_event({"event_id": "e1", "check_id": "heartbeat", "service": "gateway", "severity": "P1", "facts": {"silent": 4}})
        first = manager.ingest(event)
        second = manager.ingest(event)
        self.assertFalse(first["duplicate"])
        self.assertTrue(second["duplicate"])
        self.assertEqual(len(repo.incidents), 1)

    def test_scheduler_only_runs_once_for_once_per_day(self):
        calls = []
        scheduler = TradingDayScheduler(
            calendar=WeekdayTradingCalendar(),
            schedules=[{"id": "pre", "oncePerTradeDate": True, "phases": ["PRE_OPEN"], "checkIds": ["check"]}],
            on_due=lambda **item: calls.append(item),
        )
        monday = datetime(2026, 11, 16, 1, 26, tzinfo=timezone.utc)
        self.assertEqual(scheduler.tick(monday)["session"]["phase"], "PRE_OPEN")
        self.assertEqual(scheduler.tick(monday.replace(second=30))["due"], [])
        self.assertEqual(len(calls), 1)

    def test_default_check_produces_violation_and_degraded_events(self):
        definition = next(item for item in create_default_checks() if item["check_id"] == "gateway.heartbeat_timeout")
        result = evaluate_check(definition, {"heartbeat_silent_seconds": 4.5, "observed_at": "2026-11-14T01:01:00Z"})
        self.assertTrue(result["violated"])
        self.assertEqual(result["event"]["severity"], "P1")
        degraded = evaluate_check(definition, {"available": False, "source_status": {"mysql": {"available": False}}})
        self.assertTrue(degraded["degraded"])
        self.assertEqual(degraded["event"]["event_type"], "monitoring_degraded")

    def test_agent_creates_check_event_incident_and_outbox(self):
        async def run(_context):
            return {"state": "FAILED", "findings": [{"message": "heartbeat timeout", "service": "gateway", "severity": "P1"}]}

        repo = InMemoryOpsRepository()
        agent = OpsMonitorAgent(repository=repo, checks=[{"id": "heartbeat", "run": run}], scheduler_options={"schedules": []})
        asyncio.run(agent.run_check("heartbeat"))
        self.assertEqual(len(repo.check_runs), 1)
        self.assertEqual(len(repo.events), 1)
        self.assertEqual(len(repo.incidents), 1)
        self.assertEqual(repo.pending_outbox_count(), 3)
        self.assertEqual(agent.health()["state"], "READY")

    def test_query_client_enforces_read_only_and_redacts(self):
        class Mysql:
            def execute(self, sql, args):
                self.called = (sql, args)
                return [{"lag_ms": 12, "password": "secret", "message": "token=abc123"}]

        class Logs:
            def search(self, _request):
                return [{"message": "token=abc123", "password": "secret"}]

        async def check():
            mysql, logs = Mysql(), Logs()
            client = ReadOnlyQueryClient(mysql=mysql, redis={"keyPrefixes": ["lumin:"]}, logs=logs)
            result = await client.query_mysql("order_freshness", {"from": "2026-11-14T01:00:00Z", "to": "2026-11-14T01:01:00Z"})
            self.assertEqual(result["rows"][0]["lag_ms"], 12)
            self.assertEqual(result["rows"][0]["password"], "[REDACTED]")
            self.assertEqual(result["rows"][0]["message"], "token=[REDACTED]")
            self.assertIn("monitor_order_freshness", mysql.called[0])
            with self.assertRaises(RuntimeError):
                await client.query_mysql("unknown", {"from": "2026-11-14T01:00:00Z", "to": "2026-11-14T01:01:00Z"})
            with self.assertRaises(RuntimeError):
                await client.read_redis("SET", "lumin:x")
            with self.assertRaises(RuntimeError):
                await client.read_redis("GET", "lumin:x", ["x" * 513])
            output = await client.search_logs({"service": "gateway", "from": "2026-11-14T01:00:00Z", "to": "2026-11-14T01:01:00Z"})
            self.assertEqual(output["rows"][0]["password"], "[REDACTED]")
            self.assertEqual(output["rows"][0]["message"], "token=[REDACTED]")

        asyncio.run(check())

    def test_query_status_errors_are_bounded_and_redacted(self):
        class Mysql:
            def execute(self, _sql, _args):
                raise RuntimeError("password=super-secret " + "x" * 1000)

        async def check():
            client = ReadOnlyQueryClient(mysql=Mysql())
            with self.assertRaises(RuntimeError):
                await client.query_mysql("order_freshness", {"from": "2026-11-14T01:00:00Z", "to": "2026-11-14T01:01:00Z"})
            status = client.source_status()["mysql"]
            self.assertLessEqual(len(status["error"]), 240)
            self.assertNotIn("super-secret", status["error"])

        asyncio.run(check())

    def test_sync_query_adapter_timeout_does_not_block_event_loop(self):
        class SlowMysql:
            def execute(self, _sql, _args):
                time.sleep(0.08)
                return [{"lag_ms": 1}]

        async def check():
            client = ReadOnlyQueryClient(mysql=SlowMysql(), timeout_seconds=0.01)
            started = time.monotonic()
            with self.assertRaises(TimeoutError):
                await client.query_mysql("order_freshness", {"from": "2026-11-14T01:00:00Z", "to": "2026-11-14T01:01:00Z"})
            self.assertLess(time.monotonic() - started, 0.06)
            self.assertFalse(client.source_status()["mysql"]["available"])

        asyncio.run(check())

    def test_default_agent_uses_query_bridge_without_cross_source_false_degrade(self):
        class Mysql:
            async def execute(self, _sql, _args):
                return [{"heartbeat_silent_seconds": 4.5}]

        async def check():
            query = ReadOnlyQueryClient(mysql=Mysql())
            agent = create_default_agent(query=query, scheduler_options={"schedules": [{"id": "pre", "oncePerTradeDate": True, "phases": ["PRE_OPEN"], "checkIds": ["gateway.heartbeat_timeout"]}]})
            await agent.tick(datetime(2026, 11, 16, 1, 26, tzinfo=timezone.utc))
            self.assertEqual(next(iter(agent.repository.events.values()))["event_type"], "rule_violation")

        asyncio.run(check())

    def test_notifier_uses_fixed_endpoint_and_service_token(self):
        calls = []

        class Response:
            status = 200
            def __enter__(self): return self
            def __exit__(self, *_args): return False
            def read(self): return b'{"code":0,"data":{}}'

        def opener(request, timeout):
            calls.append((request.full_url, dict(request.headers), timeout))
            return Response()

        async def check():
            repo = InMemoryOpsRepository()
            repo.enqueue("event", {"event_id": "e1"}, "event:e1")
            notifier = AdminBackendNotifier(base_url="http://admin", token="secret", opener=opener)
            result = await notifier.flush(repo)
            self.assertTrue(result[0]["delivered"])
            self.assertEqual(calls[0][0], "http://admin/internal/ops/events:batch")
            self.assertEqual(calls[0][1]["X-ops-agent-token"], "secret")

        asyncio.run(check())

    def test_openai_compatible_diagnosis_provider_is_read_only(self):
        calls = []

        class Response:
            status = 200
            def __enter__(self): return self
            def __exit__(self, *_args): return False
            def read(self):
                return b'{"model":"grok-4.7-build","choices":[{"message":{"content":"{\\"summary\\":\\"heartbeat timeout\\",\\"impact\\":[],\\"hypotheses\\":[],\\"recommended_checks\\":[]}"}}]}'

        def opener(request, timeout, context):
            calls.append((request.full_url, request.headers.get("Authorization"), timeout))
            return Response()

        async def check():
            provider = OpenAICompatibleDiagnosisProvider(base_url="https://llm.example", model="grok-4.7", token="secret", opener=opener)
            result = await provider({"incident": {"incident_id": "i1", "service": "gateway", "severity": "P1"}, "event": {"check_id": "heartbeat"}})
            self.assertEqual(result["summary"], "heartbeat timeout")
            self.assertFalse(result["action_taken"])
            self.assertEqual(calls[0][0], "https://llm.example/v1/chat/completions")
            self.assertTrue(calls[0][1].startswith("Bearer "))

        asyncio.run(check())

    def test_provider_from_env_uses_safe_defaults_for_invalid_values(self):
        values = {
            "OPS_AGENT_ENABLE_AI": "true",
            "ANTHROPIC_BASE_URL": "https://llm.example",
            "ANTHROPIC_MODEL": "grok-4.7",
            "ANTHROPIC_AUTH_TOKEN": "secret",
            "OPS_AGENT_LLM_TIMEOUT_SECONDS": "not-a-number",
            "OPS_AGENT_LLM_MAX_TOKENS": "999999",
        }
        with patch.dict("os.environ", values, clear=False):
            provider = OpenAICompatibleDiagnosisProvider.from_env()
        self.assertIsNotNone(provider)
        self.assertEqual(provider.timeout_seconds, 8.0)
        self.assertEqual(provider.max_tokens, 4000)

    def test_provider_from_env_returns_none_without_credentials(self):
        with patch.dict("os.environ", {
            "ANTHROPIC_BASE_URL": "",
            "OPENAI_BASE_URL": "",
            "ANTHROPIC_MODEL": "",
            "OPENAI_MODEL": "",
            "ANTHROPIC_AUTH_TOKEN": "",
            "OPENAI_API_KEY": "",
        }, clear=False):
            self.assertIsNone(OpenAICompatibleDiagnosisProvider.from_env())

    def test_openai_compatible_provider_streams_sse_deltas(self):
        calls = []

        class Response:
            status = 200
            headers = {"content-type": "text/event-stream"}
            def __enter__(self): return self
            def __exit__(self, *_args): return False
            def __iter__(self):
                return iter([
                    'data: {"choices":[{"delta":{"content":"只读 "}}]}\n\n'.encode(),
                    'data: {"choices":[{"delta":{"content":"诊断"}}]}\n\n'.encode(),
                    b'data: [DONE]\n\n',
                ])

        def opener(request, timeout, context):
            calls.append((request.full_url, timeout, json.loads(request.data.decode())))
            return Response()

        async def check():
            provider = OpenAICompatibleDiagnosisProvider(base_url="https://llm.example", model="grok-4.7", token="secret", opener=opener)
            events = []
            provider._stream_sync({"debug": True, "chat_message": "检查状态", "event": {}}, events.append)
            self.assertEqual([event["type"] for event in events], ["delta", "delta", "done"])
            self.assertEqual(events[-1]["diagnosis"]["summary"], "只读 诊断")
            self.assertFalse(events[-1]["diagnosis"]["action_taken"])
            self.assertTrue(calls[0][2]["stream"])

        asyncio.run(check())

    def test_debug_chat_is_read_only_and_uses_optional_provider(self):
        async def check_rules():
            agent = OpsMonitorAgent(repository=InMemoryOpsRepository(), checks=[])
            result = await agent.debug_chat("检查当前 Agent 是否健康")
            self.assertEqual(result["mode"], "rules-fast")
            self.assertTrue(result["readOnly"])
            self.assertFalse(result["actionTaken"])
            self.assertIn("只读查询", result["text"])

        async def provider(_context):
            return {"summary": "只读诊断完成", "model_name": "test-model", "action_taken": True}

        async def check_provider():
            agent = OpsMonitorAgent(repository=InMemoryOpsRepository(), checks=[], diagnosis_provider=provider)
            result = await agent.debug_chat("查询网关状态")
            self.assertEqual(result["mode"], "llm")
            self.assertEqual(result["text"], "只读诊断完成")
            self.assertTrue(result["readOnly"])
            self.assertFalse(result["actionTaken"])

        asyncio.run(check_rules())
        asyncio.run(check_provider())

    def test_debug_chat_stream_is_read_only_and_emits_deltas(self):
        class Provider:
            async def stream(self, _context):
                yield {"type": "delta", "text": "当前状态 "}
                yield {"type": "delta", "text": "正常"}
                yield {"type": "done", "text": "当前状态 正常", "diagnosis": {"summary": "当前状态 正常", "action_taken": True}, "model_name": "test-model"}

        async def check():
            agent = OpsMonitorAgent(repository=InMemoryOpsRepository(), checks=[], diagnosis_provider=Provider())
            events = [event async for event in agent.debug_chat_stream("解释当前状态异常原因")]
            self.assertEqual([event["type"] for event in events], ["delta", "delta", "done"])
            self.assertEqual("".join(event.get("text", "") for event in events), "当前状态 正常当前状态 正常")
            self.assertFalse(events[-1]["actionTaken"])
            self.assertTrue(events[-1]["readOnly"])

        asyncio.run(check())

    def test_health_debug_uses_local_fast_path_before_llm(self):
        calls = []

        async def provider(_context):
            calls.append(True)
            return {"summary": "外部模型不应被调用"}

        async def check():
            agent = OpsMonitorAgent(repository=InMemoryOpsRepository(), checks=[], diagnosis_provider=provider)
            result = await agent.debug_chat("报告当前 Agent 状态和数据源状态")
            self.assertEqual(result["mode"], "rules-fast")
            self.assertFalse(calls)
            self.assertIn("Agent 状态", result["text"])

        asyncio.run(check())

    def test_health_fast_path_requires_explicit_command_shape(self):
        self.assertTrue(OpsMonitorAgent._is_fast_health_prompt("检查当前 Agent 是否健康"))
        self.assertTrue(OpsMonitorAgent._is_fast_health_prompt("报告当前 Agent 状态和数据源状态"))
        self.assertTrue(OpsMonitorAgent._is_fast_health_prompt("healthcheck"))
        self.assertFalse(OpsMonitorAgent._is_fast_health_prompt("查询网关状态"))
        self.assertFalse(OpsMonitorAgent._is_fast_health_prompt("检查最近 5 分钟的健康情况"))
        self.assertFalse(OpsMonitorAgent._is_fast_health_prompt("解释 Agent 异常原因"))

        calls = []

        async def provider(_context):
            calls.append(True)
            return {"summary": "网关状态诊断"}

        async def check():
            agent = OpsMonitorAgent(repository=InMemoryOpsRepository(), checks=[], diagnosis_provider=provider)
            result = await agent.debug_chat("查询网关状态")
            self.assertEqual(result["mode"], "llm")
            self.assertEqual(calls, [True])

        asyncio.run(check())
