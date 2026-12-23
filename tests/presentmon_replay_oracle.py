"""Compare portable helper receipts with independent decoded ETL. No timestamp-neighbor joins."""
import argparse
import json
import statistics
from collections import Counter, defaultdict
from math import ceil
from pathlib import Path


def read_json(path):
    return json.loads(Path(path).read_bytes()) if path else None


def summarize_cadence(ticks, hz):
    gaps = [b-a for a, b in zip(ticks, ticks[1:])]
    if not gaps or min(gaps) <= 0:
        return {"count":len(ticks), "nonpositive":sum(x <= 0 for x in gaps)}
    tail = sorted(gaps, reverse=True)[:ceil(len(gaps)*.01)]
    return {"count":len(ticks), "fps":hz/statistics.mean(gaps), "low_1pct":hz/statistics.mean(tail) if len(gaps)>=100 else None,
            "p95_ms":sorted(gaps)[ceil(.95*len(gaps))-1]*1000/hz}


def audit(wire, frames=None, whole=None, groups=None, timing=None, periods=None):
    """Each scan comparison is same chain + DXGI start, never an aggregate FPS-to-FPS match."""
    packets, displays, statuses = defaultdict(list), defaultdict(list), []
    pid = hz = 0
    for line in Path(wire).read_text(encoding="utf-8-sig").splitlines():
        f = line.split()
        if f[:2] == ["NPM1", "HELLO"]:
            hz, pid = map(int, f[2:])
        elif f[:2] == ["NPM1", "STATUS"]:
            statuses.append(f[2:])
        elif f[:2] == ["NPM1", "P"]:
            chain, start = map(int, f[2:4])
            packets[chain].append((start,f[4],int(f[5]),int(f[6])))
        elif f[:2] == ["NPM1", "D"]:
            chain, start, stamp = map(int, f[2:5])
            add = list(map(int, f[12:])) + [0]*4
            displays[chain].append(dict(start=start,t=stamp,kind=f[5],input=int(f[6]),raw=int(f[7]),basis=f[8],
                vidpn=int(f[9]),layer=int(f[10]),present=int(f[11]),token=add[0],phase=add[1],count=add[2],
                os=add[3] or (stamp if f[8]=='O' else 0)))
        else:
            raise ValueError(f"invalid helper record: {line[:60]}")
    if not hz or not pid:
        raise ValueError("missing helper identity")
    def unique_rows(rows):
        result, ambiguous = {}, set()
        for row in rows:
            key = row.get("swapchain"), row.get("dxgi_start")
            if not all(key): continue
            if key in result: ambiguous.add(key)
            result[key] = row
        for key in ambiguous: result.pop(key)
        return result
    by_key = unique_rows(frames or [])
    scans = unique_rows((whole or {}).get("frames",[]))
    start_keys = defaultdict(set)
    for key in set(scans) | set(by_key):
        start_keys[key[1]].add(key)
    corrected = defaultdict(list)
    for key,row in by_key.items():
        stamp = row.get("screen_corrected")
        if stamp: corrected[stamp].append(key)

    roles, collisions = {}, set()
    for group in (groups or {}).get("groups",[]):
        for i,start in enumerate(group["submit"]):
            keys=start_keys[start]
            if len(keys)!=1: continue
            key,=keys
            if key in roles: collisions.add(key)
            roles[key] = (group["source"],i+1,len(group["submit"]))
    if not roles:
        for group in (timing or {}).get("groups",[]):
            size=len(group["screens"])
            for i,stamp in enumerate(group["screens"]):
                keys=corrected.get(stamp,[])
                if len(keys)==1:
                    key=keys[0]
                    if key in roles: collisions.add(key)
                    roles[key]=(group["token"],i+1,size)
    for start in collisions: roles.pop(start)
    inputs = {s["token"]:s["input_qpc"] for s in (timing or {}).get("samples",[])}
    out={"pid":pid,"qpc_hz":hz,"status":statuses,"reference":{"native":len(by_key),"whole_refresh":len(scans),
         "phases":len(roles),"pcl_inputs":len(inputs),"native_basis":dict(Counter(f.get("screen_basis","unknown") for f in by_key.values()))},"chains":{}}
    for chain,p in packets.items():
        ds=displays[chain]
        if sum(row[2] for row in p) != len(ds): raise ValueError("incomplete wire")
        counters=Counter()
        whole_delta, same_basis_delta, pcl, qualified_inputs = [], [], [], []
        for d in ds:
            key=chain,d["start"]
            if key in scans:
                gold=scans[key]
                counters["whole_overlap"]+=1
                whole_delta.append((d["t"]-gold["qpc"])*1000/hz)
                counters["exact_whole"]+= int(d["t"]==gold["qpc"])
                counters["same_whole_present_id"]+=int(d["present"]==gold["present"])
            if key in by_key:
                gold=by_key[key]
                counters["native_overlap"]+=1
                target=gold.get("screen_corrected")
                if target:
                    same_basis_delta.append((d["t"]-target)*1000/hz)
                    counters["exact_native_endpoint"]+=int(d["t"]==target)
            if key in roles and d["kind"] in ("B","G"):
                token, phase, total=roles[key]
                counters["classified_overlap"]+=1
                counters["correct_role"]+=int(d["kind"]==("B" if phase==total else "G"))
                if d["token"]:
                    counters["correct_group_token_phase_count"]+=int((d["token"],d["phase"],d["count"])==(token,phase,total))
            if d["basis"]=="H" and d["kind"]=="B" and d["input"]:
                pcl.append((d["t"]-d["input"])*1000/hz)
                if d["token"] in inputs:
                    counters["pcl_reference_token_overlap"]+=1
                    if inputs[d["token"]]==d["input"]: qualified_inputs.append(d["token"])
        def stats(values):
            return dict(n=len(values),median=statistics.median(values) if values else None,
                lo=min(values) if values else None,hi=max(values) if values else None)
        scopes={}
        for w in (periods or [])+[{"name":"whole_file","start":0,"end":2**64}]:
            chosen=[d for d in ds if w["start"]<=d["t"]<w["end"] and d["kind"]!="R"]
            all_h = bool(chosen) and all(d["basis"]=="H" for d in chosen)
            ticks=[d["t"] if all_h else d["os"] for d in chosen]
            scopes[w["name"]]={"source":"H" if all_h else "OS","cadence":summarize_cadence(ticks,hz) if all(ticks) else None}
        batches = defaultdict(list)
        for d in ds:
            if d["token"]: batches[d["token"]].append((d["phase"],d["count"]))
        complete=Counter()
        for batch in batches.values():
            n=batch[0][1]
            if batch==[(i+1,n) for i in range(n)]: complete[n]+=1
        if ds and not any(d["token"] for d in ds):
            grouped=defaultdict(list)
            for d in ds:grouped[d["start"]].append(d["kind"])
            for types in grouped.values():
                if types.count("B")==1 and "G" in types and set(types)<=set("BG"): complete[len(types)]+=1
        out["chains"][str(chain)]={"present":len(p),"outcomes":dict(Counter(v[1] for v in p)),
            "hwnds":dict(Counter(v[3] for v in p)),"display":len(ds),"basis":dict(Counter(d["basis"] for d in ds)),
            "kind":dict(Counter(d["kind"] for d in ds)),"complete_displayed":dict(complete),
            "overlap":dict(counters),"delta_to_whole_refresh_ms":stats(whole_delta),
            "delta_to_native_endpoint_ms":stats(same_basis_delta),"input_to_H_base_ms":stats(pcl),
            "matched_pcl_input_token":len(qualified_inputs),"scopes":scopes}
    return out


if __name__ == "__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("wire")
    for option in ("frames","whole","groups","timing","periods"):
        cli.add_argument("--"+option)
    args=cli.parse_args()
    print(json.dumps(audit(args.wire,*[read_json(getattr(args,key)) for key in ("frames","whole","groups","timing","periods")]),indent=2))
