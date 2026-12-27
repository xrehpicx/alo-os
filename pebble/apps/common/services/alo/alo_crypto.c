/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_crypto.h"

#include <string.h>

#include <pbl/drivers/rng.h>

#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>
#include <mbedtls/gcm.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>

#define SHA256_BLOCK_LEN 64

static int prv_rng(void *ctx, unsigned char *buf, size_t len) {
  return pbl_rng_read(RNG, buf, len) == 0 ? 0 : MBEDTLS_ERR_ECP_RANDOM_FAILED;
}

bool alo_crypto_random(void *buf, size_t len) {
  return pbl_rng_read(RNG, buf, len) == 0;
}

void alo_crypto_wipe(void *buf, size_t len) {
  mbedtls_platform_zeroize(buf, len);
}

bool alo_crypto_equal(const void *a, const void *b, size_t len) {
  const volatile uint8_t *pa = a;
  const volatile uint8_t *pb = b;
  uint8_t diff = 0;

  for (size_t i = 0; i < len; i++) {
    diff |= pa[i] ^ pb[i];
  }
  return diff == 0;
}

static bool prv_hash(const struct alo_bytes *first, const struct alo_bytes *parts, size_t count,
                     uint8_t out[ALO_HASH_LEN]) {
  mbedtls_sha256_context ctx;
  bool ok;

  mbedtls_sha256_init(&ctx);
  ok = mbedtls_sha256_starts(&ctx, 0) == 0;
  if (ok && first != nullptr) {
    ok = mbedtls_sha256_update(&ctx, first->data, first->len) == 0;
  }
  for (size_t i = 0; ok && i < count; i++) {
    ok = parts[i].len == 0 || mbedtls_sha256_update(&ctx, parts[i].data, parts[i].len) == 0;
  }
  ok = ok && mbedtls_sha256_finish(&ctx, out) == 0;
  mbedtls_sha256_free(&ctx);
  return ok;
}

bool alo_crypto_sha256(const struct alo_bytes *parts, size_t count, uint8_t out[ALO_HASH_LEN]) {
  return prv_hash(nullptr, parts, count, out);
}

bool alo_crypto_hmac(const void *key, size_t key_len, const struct alo_bytes *parts, size_t count,
                     uint8_t out[ALO_HASH_LEN]) {
  uint8_t pad[SHA256_BLOCK_LEN] = {};
  const struct alo_bytes pad_bytes = {pad, sizeof(pad)};
  bool ok = true;

  if (key_len > sizeof(pad)) {
    ok = alo_crypto_sha256(&(struct alo_bytes){key, key_len}, 1, pad);
  } else if (key_len > 0) {
    memcpy(pad, key, key_len);
  }
  for (size_t i = 0; i < sizeof(pad); i++) {
    pad[i] ^= 0x36;
  }
  ok = ok && prv_hash(&pad_bytes, parts, count, out);
  for (size_t i = 0; i < sizeof(pad); i++) {
    pad[i] ^= 0x36 ^ 0x5C;
  }
  ok = ok && prv_hash(&pad_bytes, &(struct alo_bytes){out, ALO_HASH_LEN}, 1, out);
  alo_crypto_wipe(pad, sizeof(pad));
  return ok;
}

bool alo_crypto_hkdf(const void *ikm, size_t ikm_len, const void *salt, size_t salt_len,
                     const char *info, uint8_t *out, size_t out_len) {
  static const uint8_t s_one = 1;
  uint8_t prk[ALO_HASH_LEN];
  uint8_t okm[ALO_HASH_LEN];
  const struct alo_bytes expand[] = {{info, strlen(info)}, {&s_one, 1}};

  const bool ok = out_len <= sizeof(okm) &&
                  alo_crypto_hmac(salt, salt_len, &(struct alo_bytes){ikm, ikm_len}, 1, prk) &&
                  alo_crypto_hmac(prk, sizeof(prk), expand, 2, okm);
  if (ok) {
    memcpy(out, okm, out_len);
  }
  alo_crypto_wipe(prk, sizeof(prk));
  alo_crypto_wipe(okm, sizeof(okm));
  return ok;
}

bool alo_crypto_ecdh_keypair(uint8_t priv[ALO_KEY_LEN], uint8_t pub[ALO_PUBKEY_LEN]) {
  mbedtls_ecp_group group;
  mbedtls_mpi d;
  mbedtls_ecp_point q;

  mbedtls_ecp_group_init(&group);
  mbedtls_mpi_init(&d);
  mbedtls_ecp_point_init(&q);
  const bool ok =
      mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_ecdh_gen_public(&group, &d, &q, prv_rng, nullptr) == 0 &&
      mbedtls_mpi_write_binary(&d, priv, ALO_KEY_LEN) == 0 &&
      mbedtls_mpi_write_binary(&q.MBEDTLS_PRIVATE(X), pub, ALO_KEY_LEN) == 0 &&
      mbedtls_mpi_write_binary(&q.MBEDTLS_PRIVATE(Y), &pub[ALO_KEY_LEN], ALO_KEY_LEN) == 0;
  mbedtls_ecp_point_free(&q);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&group);
  return ok;
}

bool alo_crypto_ecdh_shared(const uint8_t priv[ALO_KEY_LEN], const uint8_t peer[ALO_PUBKEY_LEN],
                            uint8_t shared[ALO_KEY_LEN]) {
  mbedtls_ecp_group group;
  mbedtls_mpi d;
  mbedtls_mpi z;
  mbedtls_ecp_point q;

  mbedtls_ecp_group_init(&group);
  mbedtls_mpi_init(&d);
  mbedtls_mpi_init(&z);
  mbedtls_ecp_point_init(&q);
  // A key that is not on the curve would leak ours.
  const bool ok =
      mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_mpi_read_binary(&d, priv, ALO_KEY_LEN) == 0 &&
      mbedtls_mpi_read_binary(&q.MBEDTLS_PRIVATE(X), peer, ALO_KEY_LEN) == 0 &&
      mbedtls_mpi_read_binary(&q.MBEDTLS_PRIVATE(Y), &peer[ALO_KEY_LEN], ALO_KEY_LEN) == 0 &&
      mbedtls_mpi_lset(&q.MBEDTLS_PRIVATE(Z), 1) == 0 &&
      mbedtls_ecp_check_pubkey(&group, &q) == 0 &&
      mbedtls_ecdh_compute_shared(&group, &z, &q, &d, prv_rng, nullptr) == 0 &&
      mbedtls_mpi_write_binary(&z, shared, ALO_KEY_LEN) == 0;
  mbedtls_ecp_point_free(&q);
  mbedtls_mpi_free(&z);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&group);
  return ok;
}

//! Multiplies the point with the X coordinate `x`, or the base point without one.
static bool prv_x25519(const uint8_t priv[ALO_X25519_LEN], const uint8_t *x,
                       uint8_t out[ALO_X25519_LEN]) {
  static const uint8_t s_zero[ALO_X25519_LEN];
  uint8_t scalar[ALO_X25519_LEN];
  mbedtls_ecp_group group;
  mbedtls_mpi d;
  mbedtls_ecp_point p;
  mbedtls_ecp_point q;
  size_t len = 0;

  memcpy(scalar, priv, sizeof(scalar));
  scalar[0] &= 0xF8;
  scalar[31] = (uint8_t)((scalar[31] & 0x7F) | 0x40);

  mbedtls_ecp_group_init(&group);
  mbedtls_mpi_init(&d);
  mbedtls_ecp_point_init(&p);
  mbedtls_ecp_point_init(&q);
  bool ok = mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
            mbedtls_mpi_read_binary_le(&d, scalar, sizeof(scalar)) == 0;
  // Reading the point also drops the top bit, and the multiplication refuses those of small order.
  ok = ok && (x == nullptr || mbedtls_ecp_point_read_binary(&group, &p, x, ALO_X25519_LEN) == 0) &&
       mbedtls_ecp_mul(&group, &q, &d, (x == nullptr) ? &group.G : &p, prv_rng, nullptr) == 0 &&
       mbedtls_ecp_point_write_binary(&group, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &len, out,
                                      ALO_X25519_LEN) == 0 &&
       len == ALO_X25519_LEN && !alo_crypto_equal(out, s_zero, sizeof(s_zero));
  mbedtls_ecp_point_free(&q);
  mbedtls_ecp_point_free(&p);
  mbedtls_mpi_free(&d);
  mbedtls_ecp_group_free(&group);
  alo_crypto_wipe(scalar, sizeof(scalar));
  return ok;
}

bool alo_crypto_x25519_keypair(uint8_t priv[ALO_X25519_LEN], uint8_t pub[ALO_X25519_LEN]) {
  return alo_crypto_random(priv, ALO_X25519_LEN) && prv_x25519(priv, nullptr, pub);
}

bool alo_crypto_x25519_shared(const uint8_t priv[ALO_X25519_LEN],
                              const uint8_t peer[ALO_X25519_LEN], uint8_t shared[ALO_X25519_LEN]) {
  return prv_x25519(priv, peer, shared);
}

bool alo_crypto_seal(const uint8_t key[ALO_SESSION_KEY_LEN], const uint8_t nonce[ALO_GCM_NONCE_LEN],
                     const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len,
                     uint8_t tag[ALO_TAG_LEN]) {
  mbedtls_gcm_context ctx;

  mbedtls_gcm_init(&ctx);
  const bool ok =
      mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, ALO_SESSION_KEY_LEN * 8) == 0 &&
      mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, len, nonce, ALO_GCM_NONCE_LEN, aad,
                                aad_len, data, data, ALO_TAG_LEN, tag) == 0;
  mbedtls_gcm_free(&ctx);
  return ok;
}

bool alo_crypto_open(const uint8_t key[ALO_SESSION_KEY_LEN], const uint8_t nonce[ALO_GCM_NONCE_LEN],
                     const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len,
                     const uint8_t tag[ALO_TAG_LEN]) {
  mbedtls_gcm_context ctx;

  mbedtls_gcm_init(&ctx);
  const bool ok =
      mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, ALO_SESSION_KEY_LEN * 8) == 0 &&
      mbedtls_gcm_auth_decrypt(&ctx, len, nonce, ALO_GCM_NONCE_LEN, aad, aad_len, tag, ALO_TAG_LEN,
                               data, data) == 0;
  mbedtls_gcm_free(&ctx);
  if (!ok) {
    alo_crypto_wipe(data, len);
  }
  return ok;
}
