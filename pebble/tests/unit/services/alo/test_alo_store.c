/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What survives a restart, and that whatever goes wrong with it leaves the watch locked.

#include <errno.h>
#include <string.h>

#include <pbl/fs/fs.h>
#include <pbl/settings/settings.h>

#include <pbl_test.h>
#include <services/alo/alo_store.h>

// Two files, each with up to two records, that can fail on demand.

#define MAX_RECORDS 2

struct fake_record {
  bool used;
  uint8_t key;
  size_t len;
  uint8_t value[1024];
};

struct fake_file {
  const char *name;
  struct fake_record records[MAX_RECORDS];
  int open_error;
  int get_error;
  int set_error;
};

static struct fake_file s_files[2];
static struct fake_file *s_open;

static struct fake_file *prv_file(const char *name) {
  return &s_files[strcmp(name, "/alo") == 0 ? 0 : 1];
}

static struct fake_record *prv_find(uint8_t key) {
  for (int i = 0; i < MAX_RECORDS; i++) {
    if (s_open->records[i].used && s_open->records[i].key == key) {
      return &s_open->records[i];
    }
  }
  return nullptr;
}

int pbl_settings_open(struct pbl_settings_file *file, const char *name, int max_used_space) {
  pbl_test_assert(s_open == nullptr);
  struct fake_file *f = prv_file(name);
  if (f->open_error != 0) {
    return f->open_error;
  }
  s_open = f;
  return 0;
}

void pbl_settings_close(struct pbl_settings_file *file) {
  s_open = nullptr;
}

size_t pbl_settings_get_len(struct pbl_settings_file *file, const void *key, size_t key_len) {
  const struct fake_record *record = prv_find(*(const uint8_t *)key);
  return record ? record->len : 0;
}

int pbl_settings_get(struct pbl_settings_file *file, const void *key, size_t key_len, void *val_out,
                     size_t val_out_len) {
  const struct fake_record *record = prv_find(*(const uint8_t *)key);
  memset(val_out, 0, val_out_len);
  if (s_open->get_error != 0) {
    return s_open->get_error;
  }
  if (record == nullptr) {
    return -ENOENT;
  }
  if (val_out_len > record->len) {
    return -ERANGE;
  }
  memcpy(val_out, record->value, val_out_len);
  return 0;
}

int pbl_settings_set(struct pbl_settings_file *file, const void *key, size_t key_len,
                     const void *val, size_t val_len) {
  struct fake_record *record = prv_find(*(const uint8_t *)key);
  if (s_open->set_error != 0) {
    return s_open->set_error;
  }
  if (val_len == 0) {
    if (record) {
      record->used = false;
    }
    return 0;
  }
  for (int i = 0; record == nullptr && i < MAX_RECORDS; i++) {
    if (!s_open->records[i].used) {
      record = &s_open->records[i];
    }
  }
  pbl_test_assert(record != nullptr && val_len <= sizeof(record->value));
  record->used = true;
  record->key = *(const uint8_t *)key;
  record->len = val_len;
  memcpy(record->value, val, val_len);
  return 0;
}

static int s_bytes_cleared;
int pbl_settings_set_byte(struct pbl_settings_file *file, const void *key, size_t key_len,
                          size_t offset, uint8_t byte) {
  struct fake_record *record = prv_find(*(const uint8_t *)key);
  if (record == nullptr) {
    return -ENOENT;
  }
  pbl_test_assert(offset < record->len);
  record->value[offset] &= byte;
  s_bytes_cleared++;
  return 0;
}

int pbl_fs_stat(const char *path, struct pbl_fs_dirent *entry) {
  const struct fake_file *f = prv_file(path);
  return (f->records[0].used || f->records[1].used) ? 0 : -ENOENT;
}

int pbl_fs_unlink(const char *path) {
  memset(prv_file(path)->records, 0, sizeof(s_files[0].records));
  return 0;
}

PBL_TEST_SETUP(alo_store) {
  memset(s_files, 0, sizeof(s_files));
  s_open = nullptr;
  s_bytes_cleared = 0;
}

PBL_TEST_TEARDOWN(alo_store) {
  pbl_test_assert(s_open == nullptr);
}

static struct alo_store_state prv_state(bool locked) {
  struct alo_store_state state = {
    .version = ALO_STORE_VERSION,
    .paired = 1,
    .locked = locked,
    .lock_epoch = 3,
  };
  memset(state.key, 0x5A, sizeof(state.key));
  return state;
}

PBL_TEST(alo_store, new_watch_is_empty_and_unlocked) {
  struct alo_store_state state;

  pbl_test_assert_eq(alo_store_load(&state), ALO_STORE_EMPTY);
  pbl_test_assert_eq(state.locked, 0);
  pbl_test_assert_eq(state.paired, 0);
}

// Or a watch that never heard of alo would lose its dictation.
PBL_TEST(alo_store, full_file_system_does_not_lock_a_new_watch) {
  struct alo_store_state state;

  s_files[0].open_error = -ENOSPC;
  s_files[1].open_error = -ENOSPC;
  pbl_test_assert_eq(alo_store_load(&state), ALO_STORE_EMPTY);
  pbl_test_assert_eq(state.locked, 0);
}

PBL_TEST(alo_store, lock_survives_a_restart) {
  struct alo_store_state state = prv_state(true);
  struct alo_store_state loaded;

  pbl_test_assert(alo_store_save(&state));
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_OK);
  pbl_test_assert_mem_eq(&loaded, &state, sizeof(state));

  state.locked = 0;
  pbl_test_assert(alo_store_save(&state));
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_OK);
  pbl_test_assert_eq(loaded.locked, 0);
}

PBL_TEST(alo_store, lost_file_stays_locked) {
  const struct alo_store_state state = prv_state(true);
  struct alo_store_state loaded;

  pbl_test_assert(alo_store_save(&state));
  // The file system removes a file it cannot make sense of.
  pbl_fs_unlink("/alo");
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_EMPTY);
  pbl_test_assert_eq(loaded.locked, 1);
}

PBL_TEST(alo_store, unreadable_is_locked) {
  const struct alo_store_state state = prv_state(true);
  struct alo_store_state loaded;

  pbl_test_assert(alo_store_save(&state));
  s_files[0].records[0].value[2] = 0; // The first file alone would say unlocked.
  s_files[1].get_error = -EIO;
  (void)alo_store_load(&loaded);
  pbl_test_assert_eq(loaded.locked, 1);
  s_files[1].get_error = 0;
  s_files[1].open_error = -EIO;
  (void)alo_store_load(&loaded);
  pbl_test_assert_eq(loaded.locked, 1);
  s_files[1].open_error = 0;

  // alo_init() locks on these.
  s_files[0].get_error = -EIO;
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_UNREADABLE);
  s_files[0].get_error = 0;
  s_files[0].open_error = -EIO;
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_UNREADABLE);
}

PBL_TEST(alo_store, other_layouts_are_unreadable) {
  struct alo_store_state state = prv_state(false);
  struct alo_store_state loaded;

  state.version = ALO_STORE_VERSION + 1;
  pbl_test_assert(alo_store_save(&state));
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_UNREADABLE);
  state = prv_state(false);
  state.locked = 2;
  s_files[0].records[0].value[2] = 2;
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_UNREADABLE);
  state = prv_state(false);
  pbl_test_assert(alo_store_save(&state));
  s_files[0].records[0].len++;
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_UNREADABLE);
}

PBL_TEST(alo_store, failed_saves_are_told) {
  struct alo_store_state state = prv_state(true);
  struct alo_store_state loaded;

  s_files[1].set_error = -ENOSPC;
  pbl_test_assert(!alo_store_save(&state));
  s_files[1].set_error = 0;
  s_files[0].set_error = -ENOSPC;
  pbl_test_assert(!alo_store_save(&state));
  s_files[0].set_error = 0;

  // An unlock that could only be saved halfway is not one.
  pbl_test_assert(alo_store_save(&state));
  s_files[1].set_error = -EIO;
  state.locked = 0;
  pbl_test_assert(!alo_store_save(&state));
  (void)alo_store_load(&loaded);
  pbl_test_assert_eq(loaded.locked, 1);
}

PBL_TEST(alo_store, erase_overwrites_the_key) {
  const struct alo_store_state state = prv_state(false);
  struct alo_store_state loaded;

  pbl_test_assert(alo_store_save(&state));
  pbl_test_assert(alo_store_erase());
  pbl_test_assert_eq(s_bytes_cleared, ALO_KEY_LEN);
  pbl_test_assert_eq(alo_store_load(&loaded), ALO_STORE_EMPTY);
}

PBL_TEST(alo_store, events) {
  struct alo_event events[ALO_MAX_EVENTS] = {
    {.opcode = ALO_OP_MARK, .id = 1},
    {.opcode = ALO_OP_STRIKE_THAT, .id = 2},
  };
  struct alo_event loaded[ALO_MAX_EVENTS];

  pbl_test_assert_eq(alo_store_load_events(loaded), 0);
  pbl_test_assert(alo_store_save_events(events, 2));
  pbl_test_assert_eq(alo_store_load_events(loaded), 2);
  pbl_test_assert_mem_eq(loaded, events, 2 * sizeof(events[0]));
  pbl_test_assert(alo_store_save_events(events, ALO_MAX_EVENTS));
  pbl_test_assert_eq(alo_store_load_events(loaded), ALO_MAX_EVENTS);
  pbl_test_assert(alo_store_save_events(events, 0));
  pbl_test_assert_eq(alo_store_load_events(loaded), 0);
}
