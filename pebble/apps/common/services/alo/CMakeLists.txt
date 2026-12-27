# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(
  alo.c
  alo_audio.c
  alo_burst.c
  alo_context.c
  alo_crypto.c
  alo_feel.c
  alo_gatt.c
  alo_guard.c
  alo_ink.c
  alo_listen.c
  alo_motion.c
  alo_sense.c
  alo_session.c
  alo_signals.c
  alo_sniff.c
  alo_store.c
  alo_touch.c
  alo_wire.c
)
pbl_library_sources_ifdef(CONFIG_SHELL alo_shell.c)
