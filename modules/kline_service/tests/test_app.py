from fastapi.testclient import TestClient

from kline_service.app import create_app
from kline_service.models import Interval
from kline_service.service import KlineService
from test_aggregator import bar
from test_journal import records, write


def test_http_and_websocket_snapshot_cleanup_and_error_health(tmp_path):
    path = tmp_path / "source.jsonl"
    write(path, records(bar(final=True)))
    runtime = KlineService(tmp_path / "data", path)
    # Populate deterministically before the app starts its journal poller.
    runtime._process()
    with TestClient(create_app(runtime)) as client:
        response = client.get('/api/v1/market/bars?symbol=600519&interval=5m&limit=1')
        assert response.status_code == 200
        assert response.json()["bars"][0]["volume"] == "100"
        assert isinstance(response.json()["bars"][0]["bucket_start_ns"], str)
        assert client.get('/api/v1/market/bars?symbol=600519&interval=2m').status_code == 400
        assert client.get('/api/v1/market/bars?symbol=600519&limit=0').status_code == 400
        assert client.get('/health').status_code == 200
        assert client.get('/healthz').status_code == 200
        assert client.get('/readyz').status_code == 200
        metrics = client.get('/metrics')
        assert metrics.status_code == 200
        assert metrics.headers['content-type'].startswith('text/plain')
        assert 'lumin_kline_ready 1' in metrics.text
        assert 'lumin_kline_bars_emitted_total ' in metrics.text
        with client.websocket_connect('/ws/kline/600519/5m') as ws:
            frame = ws.receive_json()
            assert frame["type"] == "bar.snapshot" and frame["data"][0]["volume"] == "100"
        runtime.error = "source journal failed"
        assert client.get('/health').status_code == 503
        assert client.get('/healthz').status_code == 503
        assert client.get('/readyz').status_code == 503
        assert client.get('/api/v1/market/bars?symbol=600519').status_code == 503
    assert not runtime._subscribers


def test_readiness_waits_for_first_market_data_journal(tmp_path):
    runtime = KlineService(tmp_path / "data", tmp_path / "not-yet-created.jsonl")
    with TestClient(create_app(runtime)) as client:
        assert client.get('/health').status_code == 200
        assert client.get('/health').json()["status"] == "waiting_for_producer"
        assert client.get('/readyz').status_code == 503
        metrics = client.get('/metrics')
        assert metrics.status_code == 200
        assert metrics.headers['content-type'].startswith('text/plain')
        assert 'lumin_kline_ready 0' in metrics.text
    assert not runtime._subscribers
