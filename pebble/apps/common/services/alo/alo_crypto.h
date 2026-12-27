/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble/services/alo/alo_wire.h>

//! The primitives of the alo protocol, on mbedTLS: what CryptoKit has too.

//! One piece of the input of a hash.
struct alo_bytes {
  const void *data;
  size_t len;
};

bool alo_crypto_random(void *buf, size_t len);
void alo_crypto_wipe(void *buf, size_t len);
//! Takes the same time wherever the first difference is.
bool alo_crypto_equal(const void *a, const void *b, size_t len);

bool alo_crypto_sha256(const struct alo_bytes *parts, size_t count, uint8_t out[ALO_HASH_LEN]);
bool alo_crypto_hmac(const void *key, size_t key_len, const struct alo_bytes *parts, size_t count,
                     uint8_t out[ALO_HASH_LEN]);
//! HKDF-SHA256, for outputs of one block at most.
bool alo_crypto_hkdf(const void *ikm, size_t ikm_len, const void *salt, size_t salt_len,
                     const char *info, uint8_t *out, size_t out_len);

//! P-256. Keys are big-endian, public ones X then Y, as CryptoKit's rawRepresentation.
//! Slow, and they need about 1.5 KB of stack: call them on the Bluetooth host task, which already
//! does the same for the pairing of the link.
bool alo_crypto_ecdh_keypair(uint8_t priv[ALO_KEY_LEN], uint8_t pub[ALO_PUBKEY_LEN]);
bool alo_crypto_ecdh_shared(const uint8_t priv[ALO_KEY_LEN], const uint8_t peer[ALO_PUBKEY_LEN],
                            uint8_t shared[ALO_KEY_LEN]);

//! X25519, as in RFC 7748 and CryptoKit's Curve25519.KeyAgreement. As slow as P-256.
bool alo_crypto_x25519_keypair(uint8_t priv[ALO_X25519_LEN], uint8_t pub[ALO_X25519_LEN]);
//! @return false also for a peer key that would lead to a secret anybody knows.
bool alo_crypto_x25519_shared(const uint8_t priv[ALO_X25519_LEN],
                              const uint8_t peer[ALO_X25519_LEN], uint8_t shared[ALO_X25519_LEN]);

//! AES-128-GCM with a 16-byte tag, in place.
bool alo_crypto_seal(const uint8_t key[ALO_SESSION_KEY_LEN], const uint8_t nonce[ALO_GCM_NONCE_LEN],
                     const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len,
                     uint8_t tag[ALO_TAG_LEN]);
//! @return false if the frame is not genuine; `data` is then wiped.
bool alo_crypto_open(const uint8_t key[ALO_SESSION_KEY_LEN], const uint8_t nonce[ALO_GCM_NONCE_LEN],
                     const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len,
                     const uint8_t tag[ALO_TAG_LEN]);
