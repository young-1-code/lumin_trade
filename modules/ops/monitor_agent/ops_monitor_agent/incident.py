from __future__ import annotations
from datetime import datetime, timezone, timedelta
from .contracts import create_event, incident_from_event, create_diagnosis, terminal

class IncidentManager:
    def __init__(self, repository, dedup_window_seconds=600): self.repository=repository; self.window=dedup_window_seconds
    def now(self): return datetime.now(timezone.utc).isoformat()
    def ingest(self, event):
        prior=self.repository.get_event(event["event_id"])
        if prior and int(prior.get("version",0))>=int(event.get("version",0)): return {"duplicate":True,"event":prior,"incident":self.repository.get_incident(prior.get("incident_id")),"changed":False}
        cutoff=datetime.now(timezone.utc)-timedelta(seconds=self.window); correlated=None
        for item in self.repository.list_incidents(limit=1000):
            if terminal(item.get("status")) or item.get("fingerprint")!=event.get("fingerprint"): continue
            try: last=datetime.fromisoformat(item.get("last_seen_at","").replace("Z","+00:00"))
            except Exception: continue
            if last>=cutoff: correlated=item; break
        if correlated:
            ids=list(dict.fromkeys((correlated.get("event_ids") or correlated.get("events") or [])+[event["event_id"]]))
            incident={**correlated,"status":"CORRELATED" if correlated.get("status")=="DETECTED" else correlated.get("status"),"last_seen_at":event.get("occurred_at"),"updated_at":self.now(),"event_ids":ids,"events":ids,"affected_services":list(dict.fromkeys((correlated.get("affected_services") or [])+[event.get("service")])),"severity":"P1" if correlated.get("severity")=="P1" or event.get("severity")=="P1" else correlated.get("severity"),"version":int(correlated.get("version",0))+1}
        else: incident={**incident_from_event(event),"fingerprint":event.get("fingerprint"),"updated_at":self.now()}
        linked={**event,"incident_id":incident["incident_id"]}; self.repository.save_event(linked); self.repository.save_incident(incident)
        return {"duplicate":False,"event":linked,"incident":incident,"changed":True,"correlated":bool(correlated)}
    def acknowledge(self, incident_id, actor="admin-backend"):
        incident=self.repository.get_incident(incident_id)
        if not incident: raise KeyError("Incident 不存在")
        if terminal(incident.get("status")): return incident
        updated={**incident,"status":"ACKED","assignee":actor,"acknowledged_at":self.now(),"updated_at":self.now(),"version":int(incident.get("version",0))+1}; self.repository.save_incident(updated); return updated
    def resolve(self, incident_id, note="", actor="admin-backend"):
        incident=self.repository.get_incident(incident_id)
        if not incident: raise KeyError("Incident 不存在")
        updated={**incident,"status":"RESOLVED","resolution_note":str(note or ""),"resolved_by":actor,"resolved_at":self.now(),"updated_at":self.now(),"version":int(incident.get("version",0))+1}; self.repository.save_incident(updated); return updated
    def attach_diagnosis(self, data):
        diagnosis=create_diagnosis(data); incident=self.repository.get_incident(diagnosis["incident_id"])
        if not incident: raise KeyError("Incident 不存在")
        accepted,item=self.repository.save_diagnosis(diagnosis)
        if not accepted: return item
        if not terminal(incident.get("status")):
            self.repository.save_incident({**incident,"status":"DIAGNOSED","diagnosis_id":diagnosis["diagnosis_id"],"diagnosis_version":diagnosis["version"],"updated_at":self.now(),"version":int(incident.get("version",0))+1})
        return diagnosis
    def timeline(self, incident_id):
        incident=self.repository.get_incident(incident_id)
        if not incident: return []
        events=[]
        for event_id in incident.get("event_ids",[]):
            event=self.repository.get_event(event_id)
            if event: events.append({**event,"type":"检查事件","title":event.get("check_id"),"time":event.get("occurred_at"),"detail":event.get("message") or str(event.get("facts",{}))})
        diagnoses=[{**x,"type":"AI 诊断","title":"AI 诊断","time":x.get("created_at"),"detail":x.get("summary")} for x in self.repository.list_diagnoses(incident_id)]
        return sorted(events+diagnoses,key=lambda x:x.get("time") or "")
