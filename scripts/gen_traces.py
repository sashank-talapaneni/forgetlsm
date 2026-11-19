#!/usr/bin/env python3
"""Trace generator (Evaluation section 3, docs/trace-schema.md, ADR-18).

Writes one JSON-lines trace for fl_bench. Standard library only; every random choice
comes from random.Random(seed), so the same arguments give a byte-identical file.

  scripts/gen_traces.py --out FILE [--preset default|small] [--seed N] [--subjects N]
      [--records N] [--versions N] [--warmup N] [--measure N] [--burst-at N]
      [--erasure-frac F] [--threads N] [--payload-size N] [--start-day YYYY-MM-DD]

Shape (defaults from Evaluation section 3):
- Load phase, thread 0, not measured: one insert_record per record (valid_from within 30
  days of the start day, retention_until = the start day, so every subject is eligible
  when the burst comes), then versions-1 corrections per record ordered by transaction
  day: the corrected valid day d is uniform within the record's first year, the
  transaction day is d + 1..365 days, and advance_clock lines move the clock to it.
- Warm-up and measured phases, round robin over --threads: 90% reads (50% read_current,
  20% read_valid_at, 10% read_known_at, 20% read_bitemporal), 10% corrections of random
  existing records (valid_from uniform within the record's valid span so far, open end),
  subjects uniform. The measured phase adds advance_clock(1) every 10,000 operations.
- Erasure burst at measured operation --burst-at (default half of --measure): one
  request_erasure for --erasure-frac of the subjects, chosen at random. Their records
  carry the 32-byte canary (spec section 11). After the burst foreground operations
  choose only other subjects (ADR-18 item 4).
"""
import argparse
import datetime as dt
import json
import random
import sys

EPOCH = dt.date(1970, 1, 1)
US_PER_DAY = 86_400_000_000

PRESETS = {
    "default": dict(subjects=10_000, records=3, versions=4, warmup=20_000, measure=200_000,
                    erasure_frac=0.05, threads=4),
    "small": dict(subjects=200, records=3, versions=4, warmup=1_000, measure=4_000,
                  erasure_frac=0.05, threads=4),
}


def day_num(iso):
    return (dt.date.fromisoformat(iso) - EPOCH).days


def iso(day):
    return (EPOCH + dt.timedelta(days=day)).isoformat()


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("--preset", choices=sorted(PRESETS), default="default")
    ap.add_argument("--seed", type=int, default=42)
    for name in ("subjects", "records", "versions", "warmup", "measure", "threads"):
        ap.add_argument("--" + name.replace("_", "-"), type=int)
    ap.add_argument("--erasure-frac", type=float)
    ap.add_argument("--burst-at", type=int)
    ap.add_argument("--payload-size", type=int, default=256)
    ap.add_argument("--start-day", default="2027-01-01")
    a = ap.parse_args(argv)
    p = dict(PRESETS[a.preset])
    for k in list(p):
        v = getattr(a, k)
        if v is not None:
            p[k] = v
    p["burst_at"] = a.burst_at if a.burst_at is not None else p["measure"] // 2
    if p["subjects"] < 1 or p["records"] < 1 or p["versions"] < 1 or p["threads"] < 1:
        ap.error("subjects, records, versions and threads must be >= 1")
    if not 0 <= p["burst_at"] <= p["measure"]:
        ap.error("--burst-at must be within the measured phase")
    rng = random.Random(a.seed)
    start = day_num(a.start_day)
    n_erase = round(p["subjects"] * p["erasure_frac"])
    if p["erasure_frac"] > 0:
        n_erase = max(1, n_erase)
    subjects = [f"S{i:06d}" for i in range(1, p["subjects"] + 1)]
    targets = set(rng.sample(range(p["subjects"]), n_erase))

    out = open(a.out, "w", encoding="utf-8")
    header = {"version": 1, "seed": a.seed, "start_day": a.start_day,
              "generator": dict(p, preset=a.preset, payload_size=a.payload_size, erasures=n_erase)}
    out.write(json.dumps({"trace_header": header}, separators=(",", ":")) + "\n")
    seq = 0

    def emit(phase, thread, op, args):
        nonlocal seq
        seq += 1
        out.write(json.dumps({"seq": seq, "phase": phase, "thread": thread, "op": op, "args": args},
                             separators=(",", ":")) + "\n")
        return seq

    def payload(pclass):
        if pclass == 0:
            return {"field": "cgpa", "value": round(rng.uniform(5.0, 10.0), 1)}
        return {"code": f"D{rng.randrange(100, 1000)}", "note": "synthetic"}

    # Load phase: inserts at the start day, then corrections in transaction-day order.
    records = []  # (seq of insert, subject index, valid_from, policy_class)
    for s, ext in enumerate(subjects):
        for _ in range(p["records"]):
            pclass = rng.randrange(2)  # 50% education, 50% healthcare
            vf = start + rng.randrange(31)
            args = {"external_id": ext, "valid_from": iso(vf), "retention_until": iso(start),
                    "policy_class": pclass, "payload": payload(pclass), "payload_size": a.payload_size}
            if s in targets:
                args["canary"] = True
            records.append((emit("load", 0, "insert_record", args), s, vf, pclass))
    pending = []
    for ref, s, vf, pclass in records:
        for _ in range(p["versions"] - 1):
            d = vf + rng.randrange(366)
            pending.append((d + rng.randint(1, 365), d, ref, s, pclass))
    pending.sort(key=lambda x: (x[0], x[2], x[1]))
    today = start
    for tday, d, ref, s, pclass in pending:
        if tday > today:
            emit("load", 0, "advance_clock", {"days": tday - today})
            today = tday
        emit("load", 0, "correct", {"external_id": subjects[s], "record_ref": ref, "valid_from": iso(d),
                                    "valid_to": None, "payload": payload(pclass),
                                    "payload_size": a.payload_size})

    # Warm-up and measured phases.
    by_subject = {}
    for r in records:
        by_subject.setdefault(r[1], []).append(r)
    live = list(range(p["subjects"]))
    after = [i for i in live if i not in targets]

    def foreground(phase, i, pool):
        thread = i % p["threads"]
        s = pool[rng.randrange(len(pool))]
        ref, _, vf, pclass = by_subject[s][rng.randrange(p["records"])]
        ext = subjects[s]
        x = rng.random()
        if x < 0.10:
            emit(phase, thread, "correct", {"external_id": ext, "record_ref": ref,
                                            "valid_from": iso(rng.randint(vf, max(vf, today))), "valid_to": None,
                                            "payload": payload(pclass), "payload_size": a.payload_size})
            return
        r = (x - 0.10) / 0.90
        args = {"external_id": ext, "record_ref": ref}
        if r < 0.50:
            emit(phase, thread, "read_current", args)
            return
        v = iso(rng.randint(vf, max(vf, today)))
        k = rng.randint(start + 1, max(start + 1, today)) * US_PER_DAY
        if r < 0.70:
            emit(phase, thread, "read_valid_at", dict(args, v=v))
        elif r < 0.80:
            emit(phase, thread, "read_known_at", dict(args, k=k))
        else:
            emit(phase, thread, "read_bitemporal", dict(args, v=v, k=k))

    for i in range(p["warmup"]):
        foreground("warmup", i, live)
    for i in range(p["measure"]):
        if i == p["burst_at"]:
            for j, s in enumerate(sorted(targets)):
                emit("measure", j % p["threads"], "request_erasure", {"external_id": subjects[s]})
        if i > 0 and i % 10_000 == 0:
            emit("measure", 0, "advance_clock", {"days": 1})
            today += 1
        foreground("measure", i, live if i < p["burst_at"] else (after or live))
    if p["burst_at"] == p["measure"]:
        for j, s in enumerate(sorted(targets)):
            emit("measure", j % p["threads"], "request_erasure", {"external_id": subjects[s]})
    out.close()
    print(f"{a.out}: {seq} lines, {p['subjects']} subjects, {n_erase} erasure requests", file=sys.stderr)


if __name__ == "__main__":
    main(sys.argv[1:])
