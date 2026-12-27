/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#include "alo_store.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <pbl/fs/fs.h>
#include <pbl/settings/settings.h>

#define FILE_NAME "/alo"
#define FILE_SIZE 2048
//! Says it again that the watch is locked, should the other file be lost.
#define LOCK_FILE_NAME "/alo_lock"
#define LOCK_FILE_SIZE 128

static const uint8_t s_state_key = 's';
static const uint8_t s_events_key = 'e';
static const uint8_t s_lock_key = 'l';

static bool prv_set(const char *name, int size, uint8_t key, const void *value, size_t len) {
  struct pbl_settings_file file;

  if (pbl_settings_open(&file, name, size) != 0) {
    return false;
  }
  const int ret = pbl_settings_set(&file, &key, sizeof(key), value, len);
  pbl_settings_close(&file);
  return ret == 0;
}

//! Opening a settings file creates it, which fails on a full file system. A file that is not there
//! was never written, and that is not the same as one that cannot be read.
static bool prv_is_absent(const char *name) {
  struct pbl_fs_dirent entry;

  return pbl_fs_stat(name, &entry) == -ENOENT;
}

//! @return Whether the second file says locked, or cannot be read.
static bool prv_lock_marked(void) {
  struct pbl_settings_file file;

  if (prv_is_absent(LOCK_FILE_NAME)) {
    return false;
  }
  if (pbl_settings_open(&file, LOCK_FILE_NAME, LOCK_FILE_SIZE) != 0) {
    return true;
  }
  uint8_t locked = 0;
  const int ret = pbl_settings_get(&file, &s_lock_key, sizeof(s_lock_key), &locked, sizeof(locked));
  pbl_settings_close(&file);
  return ret != -ENOENT && (ret != 0 || locked != 0);
}

static enum alo_store_result prv_load_state(struct alo_store_state *state) {
  struct pbl_settings_file file;
  enum alo_store_result result = ALO_STORE_UNREADABLE;

  if (prv_is_absent(FILE_NAME)) {
    return ALO_STORE_EMPTY;
  }
  if (pbl_settings_open(&file, FILE_NAME, FILE_SIZE) != 0) {
    return ALO_STORE_UNREADABLE;
  }
  const size_t len = pbl_settings_get_len(&file, &s_state_key, sizeof(s_state_key));
  const int ret = pbl_settings_get(&file, &s_state_key, sizeof(s_state_key), state, sizeof(*state));
  if (ret == -ENOENT) {
    result = ALO_STORE_EMPTY;
  } else if (ret == 0 && len == sizeof(*state) && state->version == ALO_STORE_VERSION &&
             state->paired <= 1 && state->locked <= 1 && state->ghost <= 1) {
    result = ALO_STORE_OK;
  }
  pbl_settings_close(&file);
  return result;
}

enum alo_store_result alo_store_load(struct alo_store_state *state) {
  memset(state, 0, sizeof(*state));
  const enum alo_store_result result = prv_load_state(state);
  if (result != ALO_STORE_OK) {
    memset(state, 0, sizeof(*state));
  }
  if (prv_lock_marked()) {
    state->locked = 1;
  }
  return result;
}

bool alo_store_save(const struct alo_store_state *state) {
  // The marker is set before and cleared after, so a restart in between finds a locked watch.
  if (state->locked &&
      !prv_set(LOCK_FILE_NAME, LOCK_FILE_SIZE, s_lock_key, &state->locked, sizeof(state->locked))) {
    return false;
  }
  if (!prv_set(FILE_NAME, FILE_SIZE, s_state_key, state, sizeof(*state))) {
    return false;
  }
  return state->locked || prv_set(LOCK_FILE_NAME, LOCK_FILE_SIZE, s_lock_key, nullptr, 0);
}

uint8_t alo_store_load_events(struct alo_event *events) {
  struct pbl_settings_file file;
  uint8_t count = 0;

  if (pbl_settings_open(&file, FILE_NAME, FILE_SIZE) != 0) {
    return 0;
  }
  const size_t len = pbl_settings_get_len(&file, &s_events_key, sizeof(s_events_key));
  if (len > 0 && len % sizeof(*events) == 0 && len <= ALO_MAX_EVENTS * sizeof(*events) &&
      pbl_settings_get(&file, &s_events_key, sizeof(s_events_key), events, len) == 0) {
    count = (uint8_t)(len / sizeof(*events));
  }
  pbl_settings_close(&file);
  return count;
}

bool alo_store_save_events(const struct alo_event *events, uint8_t count) {
  // An empty value deletes the record.
  return prv_set(FILE_NAME, FILE_SIZE, s_events_key, events, count * sizeof(*events));
}

bool alo_store_erase(void) {
  struct pbl_settings_file file;

  // Removing the file leaves its bytes in flash until they are reused, so the key goes first.
  if (pbl_settings_open(&file, FILE_NAME, FILE_SIZE) == 0) {
    for (size_t i = 0; i < ALO_KEY_LEN; i++) {
      (void)pbl_settings_set_byte(&file, &s_state_key, sizeof(s_state_key),
                                  offsetof(struct alo_store_state, key) + i, 0);
    }
    pbl_settings_close(&file);
  }
  const int ret = pbl_fs_unlink(FILE_NAME);
  return ret == 0 || ret == -ENOENT;
}
