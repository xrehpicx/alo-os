/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

//! What the integration tests look at. Release builds have no shell.

#include "alo_private.h"

#include <pbl/shell/shell.h>

#include <pebble/services/alo/alo.h>

static int prv_cmd_alo(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct alo_enso enso;

  pbl_shell_print(sh, "paired=%d connected=%d locked=%d ghost=%d recording=%d enso=%d phone=%u",
                  alo_is_paired(), alo_is_connected(), alo_is_locked(), alo_is_ghost(),
                  alo_is_recording(), alo_get_enso(&enso), alo_get_phone_state());
  pbl_shell_print(sh, "code=%06u", (unsigned int)alo__get_code());
  return 0;
}

#ifdef CONFIG_SERVICE_ALO_TEST_RESET
static int prv_cmd_reset(const struct pbl_shell *sh, size_t argc, char **argv) {
  alo__test_reset();
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_pebble, alo_reset, nullptr, "Forget everything alo", prv_cmd_reset, 0, 0);
#endif

PBL_SHELL_SUBCMD_ADD(sub_pebble, alo, nullptr, "Show the state of the alo link", prv_cmd_alo, 0, 0);
