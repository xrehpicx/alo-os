/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/pp/session.h>
#include <pbl/util/testing.h>

#include <fff.h>
#include <pbl_test.h>
#include <pebble/core/comm_session.h>
#ifdef CONFIG_SERVICE_ALO
#include <pebble/services/alo/alo.h>
#endif
#include <pebble/services/notifications/alerts.h>
#include <pebble/services/phone_call.h>
#include <pebble/services/phone_call_util.h>

extern PBL_T_STATIC void prv_handle_phone_event(void *data);
extern PBL_T_STATIC void prv_handle_mobile_app_event(void *data, void *context);
extern PBL_T_STATIC void prv_handle_ancs_disconnected_event(void *data, void *context);

///////////////////////////////////////////////////////////
// Stubs
///////////////////////////////////////////////////////////

bool alerts_should_notify_for_type(AlertType type) {
  return true;
}

void ancs_perform_action(uint32_t notification_uid, uint8_t action_id) {
}

void ancs_phone_call_temporarily_block_missed_calls(void) {
}

void pp_answer_call(uint32_t cookie) {
}

void pp_decline_call(uint32_t cookie) {
}

void pp_get_phone_state(void) {
}

void pp_get_phone_state_set_enabled(bool enabled) {
}

// Phone UI fakes that allow us to track what phone_call.c is doing
FAKE_VOID_FUNC(phone_ui_handle_incoming_call, PebblePhoneCaller *, bool, PhoneCallSource);
FAKE_VOID_FUNC(phone_ui_handle_outgoing_call, PebblePhoneCaller *);
FAKE_VOID_FUNC(phone_ui_handle_missed_call);
FAKE_VOID_FUNC(phone_ui_handle_call_start, bool);
FAKE_VOID_FUNC(phone_ui_handle_call_end, bool, bool);
FAKE_VOID_FUNC(phone_ui_handle_call_hide);
FAKE_VOID_FUNC(phone_ui_handle_caller_id, PebblePhoneCaller *);

#ifdef CONFIG_SERVICE_ALO
void alo_record_stop(enum alo_record_reason reason) {
}

// What the alo app is told: never who calls.
static uint8_t s_told[8];
static int s_num_told;
void alo_note_call(enum alo_call what, enum alo_call_direction direction) {
  s_told[s_num_told++ % 8] = (uint8_t)((direction << 4) | what);
}

static void prv_assert_told(const uint8_t *expected, int count) {
  pbl_test_assert_eq(s_num_told, count);
  pbl_test_assert_mem_eq(s_told, expected, (size_t)count);
  s_num_told = 0;
}
#define ASSERT_TOLD(...) \
  prv_assert_told((const uint8_t[]){__VA_ARGS__}, (int)sizeof((const uint8_t[]){__VA_ARGS__}))
#endif

///////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////

#define ANCS_CALL_UID   1
#define ANCS_UNUSED_UID 2

// Whenever we check the last phone ui call, we reset the call history so we don't end up
// checking the same call twice and assume everything went well
#define ASSERT_LAST_CALL(function)                                                         \
  pbl_test_assert(fff.call_history_idx > 0);                                               \
  pbl_test_assert(fff.call_history[fff.call_history_idx - 1] == (fff_function_t)function); \
  FFF_RESET_HISTORY();

#define ASSERT_NO_CALL() pbl_test_assert_eq(fff.call_history_idx, 0)

static void prv_put_comm_session_event(bool app_connected) {
  const PebbleCommSessionEvent event = {
    .is_system = true,
    .is_open = app_connected,
  };
  prv_handle_mobile_app_event(comm_session_event_pack(event), nullptr);
}

static void prv_put_phone_event(PhoneEventType type, PhoneCallSource source,
                                uint32_t call_identifier) {
  PebblePhoneEvent phone_event = {
    .type = type,
    .source = source,
    .call_identifier = call_identifier,
    .caller = nullptr,
  };
  prv_handle_phone_event(&phone_event);
}

static void prv_put_incoming_call_event(PhoneCallSource source, bool app_connected) {
  prv_put_comm_session_event(app_connected);
  prv_put_phone_event(PhoneEventType_Incoming, source, ANCS_CALL_UID);
}

static void prv_call_end(void) {
  // Note: the source doesn't matter here, phone_call.c ignores it
  prv_put_phone_event(PhoneEventType_End, PhoneCallSource_PP, ANCS_CALL_UID);
}

static void prv_call_start(void) {
  // Note: the source doesn't matter here, phone_call.c ignores it
  prv_put_phone_event(PhoneEventType_Start, PhoneCallSource_PP, ANCS_CALL_UID);
}

static void prv_call_hide(uint32_t call_identifier) {
  // Note: the source doesn't matter here, phone_call.c ignores it
  prv_put_phone_event(PhoneEventType_Hide, PhoneCallSource_PP, call_identifier);
}

static void prv_ancs_disconnect(void) {
  prv_handle_ancs_disconnected_event(nullptr, nullptr);
}

///////////////////////////////////////////////////////////
// Tests
///////////////////////////////////////////////////////////

PBL_TEST_SETUP(phone_call) {
  // fake_comm_session_init();
  phone_call_service_init();
  prv_call_end();
  FFF_RESET_HISTORY();
  //  s_transport = fake_transport_create(PBL_PP_DESTINATION_SYSTEM, NULL);
  //  s_session = fake_transport_set_connected(s_transport, true /* connected */);
  //  pp_get_phone_state_set_enabled(false);
}

// ---------------------------------------------------------------------------------------
PBL_TEST_TEARDOWN(phone_call) {
  //  fake_comm_session_cleanup();
}

// ---------------------------------------------------------------------------------------
// Basic test for incoming calls over PP
PBL_TEST(phone_call, pp_incoming) {
  // We should only allow incoming calls when connected to the mobile app (this should never really
  // happen for PP)
  prv_put_incoming_call_event(PhoneCallSource_PP, false);
  ASSERT_NO_CALL();

  prv_put_incoming_call_event(PhoneCallSource_PP, true);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  // Make sure we don't process incoming calls while we're in a call
  prv_put_incoming_call_event(PhoneCallSource_PP, true);
  ASSERT_NO_CALL();

  // Losing ANCS connectivity in this case shouldn't matter
  prv_ancs_disconnect();
  ASSERT_NO_CALL();

  // Losing mobile connection should end the call
  prv_put_comm_session_event(false /* app_connected */);
  ASSERT_LAST_CALL(phone_ui_handle_call_end);
}

// ---------------------------------------------------------------------------------------
// Basic test for incoming calls over ANCS on iOS 8 and below
PBL_TEST(phone_call, ancs_legacy_incoming) {
  // We should only allow the incoming call if we're connected to the app for polling reasons
  prv_put_incoming_call_event(PhoneCallSource_ANCS_Legacy, false);
  ASSERT_NO_CALL();

  prv_put_incoming_call_event(PhoneCallSource_ANCS_Legacy, true);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  // Make sure we don't process incoming calls while we're in a call
  prv_put_incoming_call_event(PhoneCallSource_ANCS_Legacy, true);
  ASSERT_NO_CALL();

  // Losing ANCS connectivity in this case shouldn't matter
  prv_ancs_disconnect();
  ASSERT_NO_CALL();

  // Losing mobile app connection should end the call on the watch
  prv_put_comm_session_event(false /* app_connected */);
  ASSERT_LAST_CALL(phone_ui_handle_call_end);
}

// ---------------------------------------------------------------------------------------
// Basic test for incoming calls on iOS 9 and up
PBL_TEST(phone_call, ancs_incoming) {
  // We should allow incoming calls with or without a mobile app on iOS 9
  prv_put_incoming_call_event(PhoneCallSource_ANCS, false);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  prv_call_end();
  ASSERT_LAST_CALL(phone_ui_handle_call_end);

  prv_put_incoming_call_event(PhoneCallSource_ANCS, true);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  // Make sure we don't process incoming calls while we're in a call
  prv_put_incoming_call_event(PhoneCallSource_ANCS, true);
  ASSERT_NO_CALL();

  // Losing connection to mobile app should have no effect if iOS 9
  prv_put_comm_session_event(false /* app_connected */);
  ASSERT_NO_CALL();

  // Losing ANCS here should end the call
  prv_ancs_disconnect();
  ASSERT_LAST_CALL(phone_ui_handle_call_end);
}

// ---------------------------------------------------------------------------------------
// Basic test for call start events
PBL_TEST(phone_call, call_start) {
  // A call start event with ANCS should act as a call end in order to hide the phone ui
  prv_put_incoming_call_event(PhoneCallSource_ANCS_Legacy, true);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  prv_call_start();
  ASSERT_LAST_CALL(phone_ui_handle_call_end);

  // A call start event with PP should keep the phone ui up
  prv_put_incoming_call_event(PhoneCallSource_PP, true);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  prv_call_start();
  ASSERT_LAST_CALL(phone_ui_handle_call_start);
}

// ---------------------------------------------------------------------------------------
// Make sure we handle ANCS notification removals properly
PBL_TEST(phone_call, ancs_hide) {
  // Make sure we hide the call when ANCS tells us the notification was removed (but only if the
  // call id matches the current call)
  prv_put_incoming_call_event(PhoneCallSource_ANCS, false);
  ASSERT_LAST_CALL(phone_ui_handle_incoming_call);

  prv_call_hide(ANCS_UNUSED_UID);
  ASSERT_NO_CALL();

  prv_call_hide(ANCS_CALL_UID);
  ASSERT_LAST_CALL(phone_ui_handle_call_hide);
}

#ifdef CONFIG_SERVICE_ALO
PBL_TEST(phone_call, alo_is_told_what_is_known) {
  s_num_told = 0;
  // Over the Pebble protocol the phone tells it all.
  prv_put_incoming_call_event(PhoneCallSource_PP, true);
  prv_call_start();
  prv_call_end();
  ASSERT_TOLD(ALO_CALL_RINGING, ALO_CALL_ANSWERED, ALO_CALL_ENDED);
  prv_put_incoming_call_event(PhoneCallSource_PP, true);
  prv_put_phone_event(PhoneEventType_Missed, PhoneCallSource_PP, ANCS_CALL_UID);
  ASSERT_TOLD(ALO_CALL_RINGING, ALO_CALL_MISSED);
  prv_put_phone_event(PhoneEventType_Outgoing, PhoneCallSource_PP, ANCS_CALL_UID);
  prv_call_start();
  prv_call_end();
  ASSERT_TOLD(0x10 | ALO_CALL_RINGING, 0x10 | ALO_CALL_ANSWERED, 0x10 | ALO_CALL_ENDED);

  // An iPhone only says that it stopped ringing: neither answered nor missed is claimed.
  prv_put_incoming_call_event(PhoneCallSource_ANCS, false);
  prv_call_hide(ANCS_CALL_UID);
  ASSERT_TOLD(ALO_CALL_RINGING, ALO_CALL_GONE);
  // And with the connection lost, nobody knows.
  prv_put_incoming_call_event(PhoneCallSource_ANCS, false);
  prv_ancs_disconnect();
  ASSERT_TOLD(ALO_CALL_RINGING);
}
#endif
