#include "engine/aes_gcm_codec.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <memory>

namespace forgetlsm {

namespace {

struct CtxFree {
  void operator()(EVP_CIPHER_CTX* c) const { EVP_CIPHER_CTX_free(c); }
};
using Ctx = std::unique_ptr<EVP_CIPHER_CTX, CtxFree>;

std::string Aad(const keys::Token& token, std::uint64_t record_id, std::uint64_t version_id) {
  std::string aad(reinterpret_cast<const char*>(token.data()), token.size());
  for (std::uint64_t v : {record_id, version_id}) {
    for (int i = 7; i >= 0; --i) aad.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
  }
  return aad;
}

}  // namespace

Result<SealedPayload> AesGcmCodec::Seal(const keys::Token& token, std::uint64_t record_id,
                                        std::uint64_t version_id, std::string_view plaintext) {
  auto key = keys_.Get(token);
  if (!key.ok()) return key.status();
  SubjectKey k = key.value();
  SealedPayload out;
  out.enc = 1;
  if (RAND_bytes(out.nonce.data(), static_cast<int>(out.nonce.size())) != 1) {
    OPENSSL_cleanse(k.data(), k.size());
    return Status::Error("RAND_bytes failed");
  }
  const std::string aad = Aad(token, record_id, version_id);
  Ctx ctx(EVP_CIPHER_CTX_new());
  out.ciphertext.resize(plaintext.size());
  int len = 0, fin = 0;
  bool ok = ctx && EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
            EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(out.nonce.size()), nullptr) == 1 &&
            EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, k.data(), out.nonce.data()) == 1 &&
            EVP_EncryptUpdate(ctx.get(), nullptr, &len, reinterpret_cast<const unsigned char*>(aad.data()),
                              static_cast<int>(aad.size())) == 1 &&
            EVP_EncryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(out.ciphertext.data()), &len,
                              reinterpret_cast<const unsigned char*>(plaintext.data()),
                              static_cast<int>(plaintext.size())) == 1 &&
            EVP_EncryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(out.ciphertext.data()) + len, &fin) == 1 &&
            EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(out.tag.size()), out.tag.data()) == 1;
  OPENSSL_cleanse(k.data(), k.size());
  if (!ok) return Status::Error("AES-GCM encryption failed");
  return out;
}

Result<std::string> AesGcmCodec::Open(const keys::Token& token, std::uint64_t record_id, std::uint64_t version_id,
                                      const SealedPayload& sealed) {
  if (sealed.enc != 1) return Status::Error("plaintext payload but encryption is on");
  auto key = keys_.Get(token);
  if (!key.ok()) return key.status();
  SubjectKey k = key.value();
  const std::string aad = Aad(token, record_id, version_id);
  SealedPayload s = sealed;  // the tag ctrl takes a non-const pointer
  Ctx ctx(EVP_CIPHER_CTX_new());
  std::string out(sealed.ciphertext.size(), '\0');
  int len = 0, fin = 0;
  bool ok = ctx && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
            EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(s.nonce.size()), nullptr) == 1 &&
            EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, k.data(), s.nonce.data()) == 1 &&
            EVP_DecryptUpdate(ctx.get(), nullptr, &len, reinterpret_cast<const unsigned char*>(aad.data()),
                              static_cast<int>(aad.size())) == 1 &&
            EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(out.data()), &len,
                              reinterpret_cast<const unsigned char*>(s.ciphertext.data()),
                              static_cast<int>(s.ciphertext.size())) == 1 &&
            EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(s.tag.size()), s.tag.data()) == 1;
  OPENSSL_cleanse(k.data(), k.size());
  if (!ok) return Status::Error("AES-GCM decryption setup failed");
  if (EVP_DecryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(out.data()) + len, &fin) != 1) {
    OPENSSL_cleanse(out.data(), out.size());
    return Status::Error("payload authentication failed");
  }
  return out;
}

}  // namespace forgetlsm
