// How a payload is turned into the stored (enc, nonce, ciphertext, tag) fields and back.
// The store only talks to this interface. PlaintextCodec is configurations A and C
// (enc = 0). Prompt 8 (P4a) adds an AES-256-GCM codec for B and D (spec D7) with
// associated data token || record_id || version_id.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "engine/keys.h"
#include "engine/status.h"
#include "engine/value_codec.h"

namespace forgetlsm {

using values::SealedPayload;

class PayloadCodec {
 public:
  virtual ~PayloadCodec() = default;
  virtual Result<SealedPayload> Seal(const keys::Token& token, std::uint64_t record_id,
                                     std::uint64_t version_id, std::string_view plaintext) = 0;
  virtual Result<std::string> Open(const keys::Token& token, std::uint64_t record_id,
                                   std::uint64_t version_id, const SealedPayload& sealed) = 0;
};

// enc = 0, nonce and tag zero-filled, plaintext stored in the ciphertext field.
class PlaintextCodec final : public PayloadCodec {
 public:
  Result<SealedPayload> Seal(const keys::Token&, std::uint64_t, std::uint64_t,
                             std::string_view plaintext) override {
    SealedPayload s;
    s.enc = 0;
    s.ciphertext.assign(plaintext.data(), plaintext.size());
    return s;
  }
  Result<std::string> Open(const keys::Token&, std::uint64_t, std::uint64_t,
                           const SealedPayload& sealed) override {
    if (sealed.enc != 0) return Status::Error("encrypted payload but encryption is off");
    return sealed.ciphertext;
  }
};

}  // namespace forgetlsm
