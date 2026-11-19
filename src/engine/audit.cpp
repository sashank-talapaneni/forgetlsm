#include "engine/audit.h"

#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace forgetlsm {

namespace {

struct TypeName {
  EventType type;
  const char* name;
};
const TypeName kTypes[] = {
    {EventType::kErasureRequested, "ERASURE_REQUESTED"},
    {EventType::kErasurePostponed, "ERASURE_POSTPONED"},
    {EventType::kErasureAuthorized, "ERASURE_AUTHORIZED"},
    {EventType::kAccessBlocked, "ACCESS_BLOCKED"},
    {EventType::kKeyRemoved, "KEY_REMOVED"},
    {EventType::kKeyRemovalSkipped, "KEY_REMOVAL_SKIPPED"},
    {EventType::kTombstoned, "TOMBSTONED"},
    {EventType::kCleanupQueued, "CLEANUP_QUEUED"},
    {EventType::kCleanupStarted, "CLEANUP_STARTED"},
    {EventType::kCleanupCheckFailed, "CLEANUP_CHECK_FAILED"},
    {EventType::kDeadlineMissed, "DEADLINE_MISSED"},
    {EventType::kCleanupCompleted, "CLEANUP_COMPLETED"},
    {EventType::kHoldPlaced, "HOLD_PLACED"},
    {EventType::kHoldReleased, "HOLD_RELEASED"},
    {EventType::kRetentionChanged, "RETENTION_CHANGED"},
    {EventType::kErasureCancelled, "ERASURE_CANCELLED"},
};

void PutLe(std::string& out, std::uint64_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

std::string Hex(const std::uint8_t* p, std::size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(2 * n);
  for (std::size_t i = 0; i < n; ++i) {
    s.push_back(d[p[i] >> 4]);
    s.push_back(d[p[i] & 15]);
  }
  return s;
}

template <std::size_t N>
bool FromHex(const std::string& s, std::array<std::uint8_t, N>* out) {
  if (s.size() != 2 * N) return false;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;  // lower case only (as written)
  };
  for (std::size_t i = 0; i < N; ++i) {
    const int hi = nib(s[2 * i]), lo = nib(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    (*out)[i] = static_cast<std::uint8_t>(hi * 16 + lo);
  }
  return true;
}

Status FsyncDir(const std::string& dir) {
  const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) return Status::Error("open dir " + dir + ": " + std::strerror(errno));
  const int rc = ::fsync(fd);
  ::close(fd);
  return rc == 0 ? Status::Ok() : Status::Error("fsync dir " + dir);
}

Status WriteAll(int fd, const std::string& s) {
  std::size_t off = 0;
  while (off < s.size()) {
    const ssize_t n = ::write(fd, s.data() + off, s.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      return Status::Error(std::string("write: ") + std::strerror(errno));
    }
    off += static_cast<std::size_t>(n);
  }
  return Status::Ok();
}

// Parses one line; false (with a reason) if it is not a well-formed event.
bool ParseEvent(const std::string& line, AuditEvent* e, std::string* why) {
  auto v = json::Parse(line);
  if (!v.ok()) {
    *why = v.status().message();
    return false;
  }
  const json::Value& o = v.value();
  if (!o.is_object() || o.as_object().size() != 8) {
    *why = "an event is an object with exactly 8 fields";
    return false;
  }
  auto int_field = [&](const char* k, std::int64_t* out) {
    const json::Value* x = o.find(k);
    if (x == nullptr || !x->is_number()) return false;
    auto i = x->as_int64();
    if (!i.ok()) return false;
    *out = i.value();
    return true;
  };
  std::int64_t seq = 0;
  if (!int_field("seq", &seq) || seq < 1 || !int_field("real_time", &e->real_time) ||
      !int_field("request_id", &e->request_id)) {
    *why = "seq, real_time and request_id must be integers (seq >= 1)";
    return false;
  }
  e->seq = static_cast<std::uint64_t>(seq);
  const json::Value* type = o.find("event_type");
  if (type == nullptr || !type->is_string() || !EventTypeFromName(type->as_string(), &e->type)) {
    *why = "unknown event_type";
    return false;
  }
  const json::Value* token = o.find("token");
  const json::Value* prev = o.find("prev_hash");
  const json::Value* hash = o.find("hash");
  if (token == nullptr || !token->is_string() || !FromHex(token->as_string(), &e->token) || prev == nullptr ||
      !prev->is_string() || !FromHex(prev->as_string(), &e->prev_hash) || hash == nullptr || !hash->is_string() ||
      !FromHex(hash->as_string(), &e->hash)) {
    *why = "token, prev_hash and hash must be lower-case hex of 16, 32 and 32 bytes";
    return false;
  }
  const json::Value* details = o.find("details");
  if (details == nullptr || !details->is_object()) {
    *why = "details must be an object";
    return false;
  }
  e->details = *details;
  return true;
}

std::vector<std::string> SplitLines(const std::string& text) {
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t nl = text.find('\n', start);
    if (nl == std::string::npos) {
      lines.push_back(text.substr(start));  // a torn last line (no newline)
      break;
    }
    lines.push_back(text.substr(start, nl - start));
    start = nl + 1;
  }
  return lines;
}

std::string ReadAll(const std::string& path, bool* exists) {
  std::ifstream in(path, std::ios::binary);
  *exists = static_cast<bool>(in);
  if (!in) return {};
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

const char* EventTypeName(EventType t) {
  for (const TypeName& x : kTypes) {
    if (x.type == t) return x.name;
  }
  return "?";
}

bool EventTypeFromName(const std::string& name, EventType* out) {
  for (const TypeName& x : kTypes) {
    if (name == x.name) {
      *out = x.type;
      return true;
    }
  }
  return false;
}

std::string HashHex(const Hash& h) { return Hex(h.data(), h.size()); }

json::Value JInt(std::int64_t v) { return json::Value::Number(std::to_string(v)); }
json::Value JStr(const std::string& s) { return json::Value::String(s); }

std::string CanonicalEventBytes(const AuditEvent& e) {
  const std::string details = json::Canonical(e.details);
  std::string out;
  PutLe(out, e.seq, 8);
  PutLe(out, static_cast<std::uint64_t>(e.real_time), 8);
  out.push_back(static_cast<char>(e.type));
  PutLe(out, static_cast<std::uint64_t>(e.request_id), 8);
  out.append(reinterpret_cast<const char*>(e.token.data()), e.token.size());
  PutLe(out, details.size(), 4);
  out += details;
  return out;
}

Hash ChainHash(const Hash& prev, const AuditEvent& e) {
  const std::string bytes = CanonicalEventBytes(e);
  Hash h{};
  unsigned int len = 0;
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
  EVP_DigestUpdate(ctx, prev.data(), prev.size());
  EVP_DigestUpdate(ctx, bytes.data(), bytes.size());
  EVP_DigestFinal_ex(ctx, h.data(), &len);
  EVP_MD_CTX_free(ctx);
  return h;
}

std::string EventLine(const AuditEvent& e) {
  return "{\"seq\":" + std::to_string(e.seq) + ",\"real_time\":" + std::to_string(e.real_time) +
         ",\"event_type\":\"" + EventTypeName(e.type) + "\",\"request_id\":" + std::to_string(e.request_id) +
         ",\"token\":\"" + keys::TokenHex(e.token) + "\",\"details\":" + json::Canonical(e.details) +
         ",\"prev_hash\":\"" + HashHex(e.prev_hash) + "\",\"hash\":\"" + HashHex(e.hash) + "\"}";
}

const char* VerifyOutcomeName(VerifyOutcome o) {
  switch (o) {
    case VerifyOutcome::kOk: return "OK";
    case VerifyOutcome::kHashMismatch: return "HASH_MISMATCH";
    case VerifyOutcome::kChainBreak: return "CHAIN_BREAK";
    case VerifyOutcome::kSeqGap: return "SEQ_GAP";
    case VerifyOutcome::kCheckpointMismatch: return "CHECKPOINT_MISMATCH";
    case VerifyOutcome::kMalformed: return "MALFORMED";
  }
  return "?";
}

std::string VerifyResult::ToString() const {
  if (ok()) return "OK events=" + std::to_string(events);
  std::string s = std::string(VerifyOutcomeName(outcome)) + " seq=" + std::to_string(seq);
  if (!detail.empty()) s += " (" + detail + ")";
  return s;
}

std::string AuditLogPath(const std::string& log_dir) { return log_dir + "/log/audit.jsonl"; }
std::string AuditCheckpointPath(const std::string& log_dir) { return log_dir + "/checkpoint/checkpoint"; }

VerifyResult VerifyLog(const std::string& log_dir) {
  VerifyResult r;
  auto fail = [&](VerifyOutcome o, std::uint64_t seq, std::string why) {
    r.outcome = o;
    r.seq = seq;
    r.detail = std::move(why);
    return r;
  };
  bool log_exists = false, cp_exists = false;
  const std::string text = ReadAll(AuditLogPath(log_dir), &log_exists);
  Hash prev{};
  std::uint64_t prev_seq = 0;
  for (const std::string& line : SplitLines(text)) {
    AuditEvent e;
    std::string why;
    if (!ParseEvent(line, &e, &why)) return fail(VerifyOutcome::kMalformed, prev_seq + 1, why);
    if (ChainHash(e.prev_hash, e) != e.hash) return fail(VerifyOutcome::kHashMismatch, e.seq, "event edited");
    if (e.prev_hash != prev) {
      return fail(VerifyOutcome::kChainBreak, e.seq, "prev_hash is not the hash of the event before");
    }
    if (e.seq != prev_seq + 1) {
      return fail(VerifyOutcome::kSeqGap, prev_seq + 1, "next seq is " + std::to_string(e.seq));
    }
    prev = e.hash;
    prev_seq = e.seq;
    ++r.events;
  }
  const std::string cp = ReadAll(AuditCheckpointPath(log_dir), &cp_exists);
  if (!cp_exists) {
    if (prev_seq == 0) return r;  // no log yet
    return fail(VerifyOutcome::kCheckpointMismatch, 1, "checkpoint file missing");
  }
  std::istringstream in(cp);
  std::uint64_t cp_seq = 0;
  std::string cp_hex;
  Hash cp_hash{};
  if (!(in >> cp_seq >> cp_hex) || !FromHex(cp_hex, &cp_hash)) {
    return fail(VerifyOutcome::kCheckpointMismatch, prev_seq + 1, "checkpoint unreadable");
  }
  if (cp_seq != prev_seq) {
    return fail(VerifyOutcome::kCheckpointMismatch, std::min(cp_seq, prev_seq) + 1,
                "checkpoint seq " + std::to_string(cp_seq) + ", log ends at " + std::to_string(prev_seq));
  }
  if (cp_hash != prev) return fail(VerifyOutcome::kCheckpointMismatch, cp_seq, "checkpoint hash differs");
  (void)log_exists;
  return r;
}

Result<std::unique_ptr<AuditLog>> AuditLog::Open(const std::string& log_dir) {
  std::error_code ec;
  for (const std::string& d : {log_dir, log_dir + "/log", log_dir + "/checkpoint"}) {
    std::filesystem::create_directories(d, ec);
    if (ec) return Status::Error("create " + d + ": " + ec.message());
    ::chmod(d.c_str(), 0700);
  }
  std::unique_ptr<AuditLog> log(new AuditLog(log_dir));
  bool exists = false;
  const std::string path = AuditLogPath(log_dir);
  const std::string text = ReadAll(path, &exists);
  for (const std::string& line : SplitLines(text)) {
    AuditEvent e;
    std::string why;
    if (!ParseEvent(line, &e, &why)) continue;  // verify_log reports it; the chain goes on from the last good event
    log->seq_ = e.seq;
    log->last_ = e.hash;
    log->types_[e.request_id].insert(e.type);
  }
  log->fd_ = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
  if (log->fd_ < 0) return Status::Error("open " + path + ": " + std::strerror(errno));
  if (!text.empty() && text.back() != '\n') {
    Status st = WriteAll(log->fd_, "\n");  // a torn last line stays (MALFORMED), new events start a line
    if (!st.ok()) return st;
  }
  if (!exists) {
    Status st = FsyncDir(log_dir + "/log");
    if (!st.ok()) return st;
  }
  return log;
}

AuditLog::~AuditLog() {
  if (fd_ >= 0) ::close(fd_);
}

Status AuditLog::Append(std::int64_t real_time, EventType type, std::int64_t request_id, const keys::Token& token,
                        json::Value::Object details) {
  std::lock_guard<std::mutex> g(mu_);
  AuditEvent e;
  e.seq = seq_ + 1;
  e.real_time = real_time;
  e.type = type;
  e.request_id = request_id;
  e.token = token;
  e.details = json::Value::MakeObject(std::move(details));
  e.prev_hash = last_;
  e.hash = ChainHash(last_, e);
  Status st = WriteAll(fd_, EventLine(e) + "\n");
  if (!st.ok()) return st;
  if (::fsync(fd_) != 0) return Status::Error("fsync audit log");
  // The line is durable: the chain continues from it even if the checkpoint write fails
  // (verify_log then reports CHECKPOINT_MISMATCH).
  seq_ = e.seq;
  last_ = e.hash;
  types_[request_id].insert(type);
  // Checkpoint: tmp, fsync, rename, fsync dir (spec section 8).
  const std::string cp = AuditCheckpointPath(dir_), tmp = cp + ".tmp";
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return Status::Error("open " + tmp);
  st = WriteAll(fd, std::to_string(e.seq) + " " + HashHex(e.hash) + "\n");
  const bool synced = st.ok() && ::fsync(fd) == 0;
  ::close(fd);
  if (!synced) return Status::Error("write checkpoint");
  if (::rename(tmp.c_str(), cp.c_str()) != 0) return Status::Error("rename checkpoint");
  return FsyncDir(dir_ + "/checkpoint");
}

std::set<EventType> AuditLog::TypesFor(std::int64_t request_id) const {
  std::lock_guard<std::mutex> g(mu_);
  auto it = types_.find(request_id);
  return it == types_.end() ? std::set<EventType>{} : it->second;
}

VerifyResult AuditLog::Verify() const {
  std::lock_guard<std::mutex> g(mu_);  // no append in between
  return VerifyLog(dir_);
}

std::uint64_t AuditLog::last_seq() const {
  std::lock_guard<std::mutex> g(mu_);
  return seq_;
}

}  // namespace forgetlsm
