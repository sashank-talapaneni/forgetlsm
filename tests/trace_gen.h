// A small seeded trace generator for the replayer tests and T15 (the real generator,
// scripts/gen_traces.py, is phase P6b). Writes docs/trace-schema.md JSON lines.
//
// Subjects S000001.. are owned by thread (index % threads). Load: every subject gets
// records, each corrected twice by its owning thread. Warm-up and measure: each line
// picks a thread; that thread reads (five read modes), corrects or inserts on its own
// subjects, sometimes reads a record of another thread's subject created in the load
// phase (allowed by ADR-3), and sometimes advances the clock by one day.
#pragma once

#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "engine/clock.h"

namespace forgetlsm::testing {

struct TraceGenOptions {
  int threads = 4;
  int subjects = 12;
  int records_per_subject = 2;
  int warmup_lines = 300;
  int measure_lines = 1500;
};

inline std::string GenerateTrace(std::uint64_t seed, const TraceGenOptions& o = {}) {
  std::mt19937_64 rng(seed);
  auto draw = [&](std::uint64_t n) { return rng() % n; };
  const Day base = DayFromCivil(2027, 1, 1);
  std::string out = "{\"trace_header\": {\"version\": 1, \"seed\": " + std::to_string(seed) +
                    ", \"generator\": \"tests/trace_gen.h\"}}\n";
  std::uint64_t seq = 0;
  struct Rec {
    std::uint64_t ref;
    int subject;
    bool load;
  };
  std::vector<Rec> recs;
  auto ext = [](int s) {
    char b[16];
    std::snprintf(b, sizeof b, "S%06d", s + 1);
    return std::string(b);
  };
  auto day = [](Day d) { return "\"" + FormatDay(d) + "\""; };
  auto line = [&](const char* phase, int thread, const char* op, const std::string& args) {
    ++seq;
    out += "{\"seq\": " + std::to_string(seq) + ", \"phase\": \"" + phase + "\", \"thread\": " +
           std::to_string(thread) + ", \"op\": \"" + op + "\", \"args\": {" + args + "}}\n";
    return seq;
  };
  auto payload = [&](const char* field) {
    return "\"payload\": {\"field\": \"" + std::string(field) + "\", \"value\": " +
           std::to_string(5 + draw(5)) + "." + std::to_string(draw(10)) + "}, \"payload_size\": 256";
  };
  auto insert = [&](const char* phase, int s, bool load) {
    const int thread = s % o.threads;
    std::string a = "\"external_id\": \"" + ext(s) + "\", \"valid_from\": " + day(base + static_cast<Day>(draw(30))) +
                    ", \"retention_until\": " + day(base + 180) + ", \"policy_class\": " + std::to_string(s % 2) +
                    ", " + payload(s % 2 == 0 ? "cgpa" : "diagnosis") + (s == 0 ? ", \"canary\": true" : "");
    recs.push_back({line(phase, thread, "insert_record", a), s, load});
  };
  auto correct = [&](const char* phase, const Rec& r) {
    const Day from = base + static_cast<Day>(draw(120));
    std::string to = draw(2) == 0 ? "null" : day(from + 1 + static_cast<Day>(draw(40)));
    std::string a = "\"external_id\": \"" + ext(r.subject) + "\", \"record_ref\": " + std::to_string(r.ref) +
                    ", \"valid_from\": " + day(from) + ", \"valid_to\": " + to + ", " + payload("fix");
    line(phase, r.subject % o.threads, "correct", a);
  };
  auto read = [&](const char* phase, int thread, const Rec& r) {
    static const char* kModes[] = {"read_current", "read_valid_at", "read_known_at", "read_bitemporal", "history"};
    const char* mode = kModes[draw(5)];
    std::string a = "\"external_id\": \"" + ext(r.subject) + "\", \"record_ref\": " + std::to_string(r.ref);
    const std::string v = ", \"v\": " + day(base + static_cast<Day>(draw(150)));
    const std::string k = ", \"k\": " + std::to_string(MidnightOf(base + static_cast<Day>(draw(60))) +
                                                        static_cast<std::int64_t>(draw(40)));
    if (std::string(mode) == "read_valid_at") a += v;
    if (std::string(mode) == "read_known_at") a += k;
    if (std::string(mode) == "read_bitemporal") a += v + k;
    line(phase, thread, mode, a);
  };

  for (int s = 0; s < o.subjects; ++s) {
    for (int r = 0; r < o.records_per_subject; ++r) insert("load", s, true);
  }
  const std::size_t loaded = recs.size();
  for (std::size_t i = 0; i < loaded; ++i) {
    correct("load", recs[i]);
    correct("load", recs[i]);
  }
  for (const char* phase : {"warmup", "measure"}) {
    const int n = std::string(phase) == "warmup" ? o.warmup_lines : o.measure_lines;
    for (int i = 0; i < n; ++i) {
      const int thread = static_cast<int>(draw(static_cast<std::uint64_t>(o.threads)));
      // Records this thread may use: its own subjects' records (any phase so far).
      std::vector<const Rec*> own;
      for (const Rec& r : recs) {
        if (r.subject % o.threads == thread) own.push_back(&r);
      }
      const std::uint64_t roll = draw(100);
      if (roll < 5) {
        line(phase, thread, "advance_clock", "\"days\": 1");
      } else if (roll < 12) {  // a load-phase record of any subject (another thread's too)
        read(phase, thread, recs[draw(loaded)]);
      } else if (roll < 20) {
        std::vector<int> mine;
        for (int s = thread; s < o.subjects; s += o.threads) mine.push_back(s);
        insert(phase, mine[draw(mine.size())], false);
      } else if (roll < 50) {
        correct(phase, *own[draw(own.size())]);
      } else {
        read(phase, thread, *own[draw(own.size())]);
      }
    }
  }
  return out;
}

}  // namespace forgetlsm::testing
