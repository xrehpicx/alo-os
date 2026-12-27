# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(
  alo.c
  alo_audio.c
  alo_crypto.c
  alo_gatt.c
  alo_session.c
  alo_store.c
  alo_wire.c
)
pbl_library_sources_ifdef(CONFIG_SHELL alo_shell.c)
