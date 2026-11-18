#include "engine/opgen.h"

#include <algorithm>
#include <cstdio>

namespace forgetlsm {

const char* OpShapeName(OpShape shape) {
  switch (shape) {
    case OpShape::kNone: return "-";
    case OpShape::kRandom: return "random";
    case OpShape::kNested: return "nested";
    case OpShape::kAdjacent: return "adjacent";
    case OpShape::kIdentical: return "identical";
    case OpShape::kOpenEnd: return "open_end";
    case OpShape::kSpanning: return "spanning";
    case OpShape::kErrUnknownRecord: return "err_unknown_record";
    case OpShape::kErrWrongSubject: return "err_wrong_subject";
    case OpShape::kErrInterval: return "err_interval";
  }
  return "?";
}

std::string GenOp::ToString() const {
  std::string out = std::to_string(seq) + " ";
  switch (kind) {
    case OpKind::kInsert:
      out += "insert " + external_id + " from " + std::to_string(valid_from) + " retention " +
             std::to_string(retention_until) + " class " + std::to_string(policy_class) + " '" +
             payload + "'";
      break;
    case OpKind::kCorrect:
      out += std::string("correct ") + OpShapeName(shape) + " " + external_id + " ref=" +
             std::to_string(record_ref) + " [" + std::to_string(valid_from) + "," +
             (valid_to == kOpenValidEnd ? std::string("open") : std::to_string(valid_to)) + ") '" +
             payload + "'";
      break;
    case OpKind::kAdvanceClock:
      out += "advance " + std::to_string(days);
      break;
  }
  return out + " expect " + CodeName(expected);
}

OpGenerator::OpGenerator(std::uint64_t seed, OpGenOptions options)
    : options_(options), rng_(seed) {
  options_.num_subjects = std::max(1, options_.num_subjects);
  options_.span_days = std::max(2, options_.span_days);
  options_.max_advance_days = std::max(1, options_.max_advance_days);
}

std::uint64_t OpGenerator::Draw(std::uint64_t n) { return rng_() % n; }

std::string OpGenerator::SubjectId(int index) const {
  char buf[16];
  std::snprintf(buf, sizeof buf, "S%06d", index + 1);
  return buf;
}

std::string OpGenerator::NewPayload(std::uint64_t seq) {
  static const char kHex[] = "0123456789abcdef";
  std::string p = "v" + std::to_string(seq) + "-";
  std::uint64_t n = 1 + Draw(12);
  for (std::uint64_t i = 0; i < n; ++i) p += kHex[Draw(16)];
  return p;
}

void OpGenerator::AddBoundary(RecordInfo& r, Day d) {
  if (d == kOpenValidEnd) return;
  auto it = std::lower_bound(r.boundaries.begin(), r.boundaries.end(), d);
  if (it == r.boundaries.end() || *it != d) r.boundaries.insert(it, d);
}

GenOp OpGenerator::next() {
  GenOp op;
  op.seq = ++seq_;
  int roll = Percent();
  if (records_.empty() || roll < options_.insert_percent) return MakeInsert(op);
  roll -= options_.insert_percent;
  if (roll < options_.advance_percent) {
    op.kind = OpKind::kAdvanceClock;
    op.days = 1 + static_cast<std::int32_t>(Draw(options_.max_advance_days));
    return op;
  }
  roll -= options_.advance_percent;
  if (roll < options_.error_percent) return MakeError(op);
  return MakeCorrect(op);
}

GenOp OpGenerator::MakeInsert(GenOp op) {
  op.kind = OpKind::kInsert;
  int subject = static_cast<int>(Draw(options_.num_subjects));
  op.external_id = SubjectId(subject);
  op.valid_from = RandomDay();
  op.retention_until = op.valid_from + static_cast<Day>(Draw(400));
  op.policy_class = static_cast<std::uint8_t>(Draw(2));
  op.payload = NewPayload(op.seq);
  RecordInfo r;
  r.ref = op.seq;
  r.subject = subject;
  r.last_payload = op.payload;
  AddBoundary(r, op.valid_from);
  records_.push_back(std::move(r));
  return op;
}

GenOp OpGenerator::MakeCorrect(GenOp op) {
  op.kind = OpKind::kCorrect;
  RecordInfo& r = records_[Draw(records_.size())];
  op.external_id = SubjectId(r.subject);
  op.record_ref = r.ref;
  const std::vector<Day>& b = r.boundaries;  // never empty: holds at least valid_from
  op.payload = NewPayload(op.seq);

  Day a = 0, e = 0;
  switch (Draw(6)) {
    case 0: {  // random
      op.shape = OpShape::kRandom;
      a = RandomDay();
      e = a + 1 + static_cast<Day>(Draw(60));
      break;
    }
    case 1: {  // nested: strictly inside a gap between neighbouring boundaries if one is wide enough
      op.shape = OpShape::kNested;
      std::size_t i = Draw(b.size());
      Day lo = b[i];
      Day hi = (i + 1 < b.size()) ? b[i + 1] : lo + 30;
      if (hi - lo >= 3) {
        a = lo + 1 + static_cast<Day>(Draw(hi - lo - 2));
        e = a + 1 + static_cast<Day>(Draw(hi - a - 1));
        if (e >= hi) e = hi - 1;
        if (e <= a) e = a + 1;
      } else {
        a = lo;
        e = lo + 1;
      }
      break;
    }
    case 2: {  // adjacent: start or end exactly at a boundary
      op.shape = OpShape::kAdjacent;
      Day d = b[Draw(b.size())];
      Day len = 1 + static_cast<Day>(Draw(20));
      if (Draw(2) == 0) {
        a = d - len;
        e = d;
      } else {
        a = d;
        e = d + len;
      }
      break;
    }
    case 3: {  // identical: exactly two neighbouring boundaries
      op.shape = OpShape::kIdentical;
      std::size_t i = Draw(b.size());
      a = b[i];
      e = (i + 1 < b.size()) ? b[i + 1] : kOpenValidEnd;
      if (Percent() < options_.same_payload_percent) op.payload = r.last_payload;
      break;
    }
    case 4: {  // open end
      op.shape = OpShape::kOpenEnd;
      a = Draw(2) == 0 ? b[Draw(b.size())] : RandomDay();
      e = kOpenValidEnd;
      break;
    }
    default: {  // spanning several intervals
      op.shape = OpShape::kSpanning;
      a = b.front() - static_cast<Day>(Draw(10));
      e = b.back() + 1 + static_cast<Day>(Draw(10));
      break;
    }
  }
  op.valid_from = a;
  op.valid_to = e;
  AddBoundary(r, a);
  AddBoundary(r, e);
  r.last_payload = op.payload;
  return op;
}

GenOp OpGenerator::MakeError(GenOp op) {
  op.kind = OpKind::kCorrect;
  op.payload = NewPayload(op.seq);
  op.expected = Code::kNotFound;
  const RecordInfo& r = records_[Draw(records_.size())];
  switch (Draw(3)) {
    case 0:
      op.shape = OpShape::kErrUnknownRecord;
      op.external_id = SubjectId(r.subject);
      op.record_ref = 0;
      op.valid_from = RandomDay();
      op.valid_to = op.valid_from + 1;
      break;
    case 1:
      op.shape = OpShape::kErrWrongSubject;
      op.external_id = SubjectId(options_.num_subjects == 1
                                     ? options_.num_subjects  // a subject that never exists
                                     : (r.subject + 1 + static_cast<int>(Draw(options_.num_subjects - 1))) %
                                           options_.num_subjects);
      op.record_ref = r.ref;
      op.valid_from = RandomDay();
      op.valid_to = op.valid_from + 1;
      break;
    default:
      op.shape = OpShape::kErrInterval;
      op.external_id = SubjectId(r.subject);
      op.record_ref = r.ref;
      op.valid_from = RandomDay();
      op.valid_to = op.valid_from - static_cast<Day>(Draw(3));  // equal or reversed
      op.expected = Code::kInvalidInterval;
      break;
  }
  return op;
}

}  // namespace forgetlsm
