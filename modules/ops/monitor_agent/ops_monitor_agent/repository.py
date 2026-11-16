from __future__ import annotations
import copy, uuid
from threading import RLock
from datetime import datetime, timedelta, timezone

from .query import safe_error

class InMemoryOpsRepository:
    def __init__(self, max_outbox=10000):
        self.events={}; self.incidents={}; self.diagnoses={}; self.check_runs={}; self.outbox={}; self.idempotency={}; self.cursor=0; self.max_outbox=max_outbox; self._lock=RLock()
    def _copy(self, value): return copy.deepcopy(value)
    def next_cursor(self):
        with self._lock:
            self.cursor += 1; return str(self.cursor)
    def _save(self, store, key, value):
        with self._lock:
            old=store.get(key)
            if old and int(old.get("version",0)) > int(value.get("version",0)): return False, self._copy(old)
            store[key]=self._copy(value); return True, self._copy(value)
    def save_event(self, value): return self._save(self.events, value["event_id"], value)
    def save_incident(self, value): return self._save(self.incidents, value["incident_id"], value)
    def save_diagnosis(self, value): return self._save(self.diagnoses, value["diagnosis_id"], value)
    def save_check_run(self, value): return self._save(self.check_runs, value["check_run_id"], value)
    def get_event(self, key):
        with self._lock: return self._copy(self.events.get(key))
    def list_events(self, incident_id=None, limit=200):
        with self._lock:
            rows = [v for v in self.events.values() if not incident_id or v.get("incident_id") == incident_id]
            return [self._copy(x) for x in sorted(rows, key=lambda x: x.get("occurred_at", ""))[:limit]]
    def get_incident(self, key):
        with self._lock: return self._copy(self.incidents.get(key))
    def list_incidents(self, status=None, service=None, severity=None, limit=200):
        with self._lock:
            rows=[v for v in self.incidents.values() if (not status or v.get("status")==status) and (not service or v.get("service")==service) and (not severity or v.get("severity")==severity)]
            return [self._copy(x) for x in sorted(rows,key=lambda x:x.get("updated_at",x.get("last_seen_at","")),reverse=True)[:limit]]
    def list_diagnoses(self, incident_id):
        with self._lock: return [self._copy(x) for x in sorted((v for v in self.diagnoses.values() if v.get("incident_id")==incident_id), key=lambda x:x.get("created_at",""), reverse=True)]
    def list_check_runs(self, limit=200):
        with self._lock: return [self._copy(x) for x in sorted(self.check_runs.values(), key=lambda x:x.get("finished_at",""), reverse=True)[:limit]]
    def get_diagnosis(self, key):
        with self._lock: return self._copy(self.diagnoses.get(key))
    def enqueue(self, kind, payload, dedupe_key=None):
        with self._lock:
            key=dedupe_key or f"{kind}:{uuid.uuid4()}"; old=self.outbox.get(key)
            if old and old["state"] != "DELIVERED": return self._copy(old)
            now=datetime.now(timezone.utc).isoformat(); item={"outbox_id":f"out-{uuid.uuid4()}","dedupe_key":key,"kind":kind,"payload":self._copy(payload),"state":"PENDING","attempts":0,"next_attempt_at":now,"last_error":None,"created_at":now,"delivered_at":None}; self.outbox[key]=item
            while len(self.outbox)>self.max_outbox: self.outbox.pop(next(iter(self.outbox)))
            return self._copy(item)
    def _claim_outbox(self, limit=100):
        with self._lock:
            now=datetime.now(timezone.utc); rows=[]
            for item in sorted(self.outbox.values(), key=lambda x:x["created_at"]):
                if item["state"]=="PENDING" and datetime.fromisoformat(item["next_attempt_at"].replace("Z","+00:00"))<=now and len(rows)<limit: item["state"]="SENDING"; item["attempts"]+=1; rows.append(self._copy(item))
            return rows
    def delivered(self, outbox_id):
        with self._lock:
            for item in self.outbox.values():
                if item["outbox_id"]==outbox_id: item.update(state="DELIVERED", delivered_at=datetime.now(timezone.utc).isoformat(), last_error=None); return self._copy(item)
    def retry(self, outbox_id, error):
        with self._lock:
            for item in self.outbox.values():
                if item["outbox_id"]==outbox_id:
                    delay=min(60,2**max(0,item["attempts"]-1)); item.update(state="PENDING", next_attempt_at=(datetime.now(timezone.utc)+timedelta(seconds=delay)).isoformat(), last_error=safe_error(error)); return self._copy(item)
    def health(self):
        with self._lock: return {"ok":True,"incidents":len(self.incidents),"events":len(self.events),"pendingOutbox":sum(x["state"]!="DELIVERED" for x in self.outbox.values())}

    # Keep the public names close to the Node implementation so either
    # runtime can be swapped behind the same admin-backend contract.
    saveEvent = save_event
    saveIncident = save_incident
    saveDiagnosis = save_diagnosis
    saveCheckRun = save_check_run
    getEvent = get_event
    getIncident = get_incident
    getDiagnosis = get_diagnosis
    listEvents = list_events
    listIncidents = list_incidents
    listDiagnoses = list_diagnoses
    listCheckRuns = list_check_runs

    def enqueue_outbox(self, kind, payload, dedupe_key=None):
        return self.enqueue(kind, payload, dedupe_key)

    def claim_outbox(self, limit=100): return self._claim_outbox(limit)

    def claim_outbox_items(self, limit=100): return self._claim_outbox(limit)

    def mark_delivered(self, outbox_id): return self.delivered(outbox_id)

    def mark_retry(self, outbox_id, error): return self.retry(outbox_id, error)

    def pending_outbox_count(self):
        with self._lock: return sum(x["state"] != "DELIVERED" for x in self.outbox.values())

    @property
    def checkRuns(self): return self.check_runs

    @property
    def pendingOutbox(self): return self.pending_outbox_count()
