# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0

pebble_unit_test(test_alo_wire
  SOURCES pebble/apps/common/services/alo/alo_wire.c
)

pebble_unit_test(test_alo_store
  SOURCES pebble/apps/common/services/alo/alo_store.c
)

file(GLOB mbedtls_sources CONFIGURE_DEPENDS ${PBL_BASE}/third_party/mbedtls/mbedtls/library/*.c)

pebble_unit_test(test_alo_session
  SOURCES
    pebble/apps/common/services/alo/alo_crypto.c
    pebble/apps/common/services/alo/alo_session.c
    pebble/apps/common/services/alo/alo_wire.c
    ${mbedtls_sources}
  INCLUDES
    third_party/mbedtls/mbedtls/include
    third_party/mbedtls/mbedtls/library
    third_party/mbedtls/include
  DEFINES
    CONFIG_SERVICE_ALO=1
    "MBEDTLS_CONFIG_FILE=\"pbl_mbedtls_config.h\""
  COMPILE_OPTIONS
    -Wno-unused-but-set-variable
    -Wno-array-bounds
)

pebble_unit_test(test_alo_motion
  SOURCES pebble/apps/common/services/alo/alo_motion.c
)

pebble_unit_test(test_alo_guard
  SOURCES pebble/apps/common/services/alo/alo_guard.c
)

pebble_unit_test(test_alo_sniff
  SOURCES pebble/apps/common/services/alo/alo_sniff.c
  INCLUDES third_party/libfvad/libfvad/include
  LIBS fvad
)

pebble_unit_test(test_alo_burst
  SOURCES
    pebble/apps/common/services/alo/alo_burst.c
    pebble/apps/common/services/alo/alo_wire.c
)

pebble_unit_test(test_alo_context
  SOURCES
    pebble/apps/common/services/alo/alo_context.c
    pebble/apps/common/services/alo/alo_wire.c
)

pebble_unit_test(test_alo_ink
  SOURCES pebble/apps/common/services/alo/alo_ink.c
)
