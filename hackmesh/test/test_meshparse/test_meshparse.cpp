// Native unit tests for the hardware-free Meshtastic parsers (src/meshparse.cpp).
//   pio test -e native
// Focus: correct decode of valid frames AND safe handling of truncated / hostile
// input (no over-read, always null-terminated) — the buffer-overflow guarantees.
#include <unity.h>
#include <string.h>

#include "meshparse.h"

using namespace hm;

void setUp() {}
void tearDown() {}

// ---- parseData ----
static void test_data_text() {
  // portnum=1, payload="hi", want_response=1
  uint8_t d[] = {0x08, 0x01, 0x12, 0x02, 'h', 'i', 0x18, 0x01};
  uint32_t port; const uint8_t *pl; size_t pll; bool wr;
  TEST_ASSERT_TRUE(parseData(d, sizeof d, &port, &pl, &pll, &wr));
  TEST_ASSERT_EQUAL_UINT32(1, port);
  TEST_ASSERT_EQUAL_UINT(2, pll);
  TEST_ASSERT_EQUAL_UINT8_ARRAY("hi", pl, 2);
  TEST_ASSERT_TRUE(wr);
}
static void test_data_no_portnum_is_invalid() {
  uint8_t d[] = {0x12, 0x01, 'x'};  // payload only, no portnum -> not a valid decrypt
  uint32_t port; const uint8_t *pl; size_t pll; bool wr;
  TEST_ASSERT_FALSE(parseData(d, sizeof d, &port, &pl, &pll, &wr));
}
static void test_data_truncated_length_rejected() {
  uint8_t d[] = {0x08, 0x01, 0x12, 0x7f, 'a'};  // claims 127-byte payload, 1 present
  uint32_t port; const uint8_t *pl; size_t pll; bool wr;
  TEST_ASSERT_FALSE(parseData(d, sizeof d, &port, &pl, &pll, &wr));
}
static void test_data_bad_wire_rejected() {
  uint8_t d[] = {0x08, 0x01, 0x0f};  // wire type 7 (invalid) -> wrong key
  uint32_t port; const uint8_t *pl; size_t pll; bool wr;
  TEST_ASSERT_FALSE(parseData(d, sizeof d, &port, &pl, &pll, &wr));
}
static void test_data_empty() {
  uint32_t port; const uint8_t *pl; size_t pll; bool wr;
  TEST_ASSERT_FALSE(parseData((const uint8_t *)"", 0, &port, &pl, &pll, &wr));
}

// ---- parsePosition ----
static void test_position() {
  int32_t lat = 401234567, lon = -740000000;  // 40.1234567, -74.0
  uint8_t d[16]; size_t k = 0;
  d[k++] = 0x0d; memcpy(d + k, &lat, 4); k += 4;   // f1 sfixed32
  d[k++] = 0x15; memcpy(d + k, &lon, 4); k += 4;   // f2 sfixed32
  d[k++] = 0x18; d[k++] = 0x7b;                    // f3 altitude=123
  double la, lo; int32_t al;
  TEST_ASSERT_TRUE(parsePosition(d, k, &la, &lo, &al));
  TEST_ASSERT_DOUBLE_WITHIN(1e-4, 40.1234567, la);
  TEST_ASSERT_DOUBLE_WITHIN(1e-4, -74.0, lo);
  TEST_ASSERT_EQUAL_INT32(123, al);
}
static void test_position_truncated_fixed32() {
  uint8_t d[] = {0x0d, 0x01, 0x02};  // f1 sfixed32 but only 2 bytes follow
  double la, lo; int32_t al;
  TEST_ASSERT_FALSE(parsePosition(d, sizeof d, &la, &lo, &al));  // no OOB, no fix
}

// ---- parseUser ----
static void test_user() {
  uint8_t d[] = {0x12, 0x05, 'A', 'l', 'i', 'c', 'e', 0x1a, 0x03, 'A', 'L', 'C', 0x28, 0x2b};
  char lng[40], sht[10]; uint32_t hw;
  parseUser(d, sizeof d, lng, sizeof lng, sht, sizeof sht, &hw);
  TEST_ASSERT_EQUAL_STRING("Alice", lng);
  TEST_ASSERT_EQUAL_STRING("ALC", sht);
  TEST_ASSERT_EQUAL_UINT32(43, hw);
}
static void test_user_overlong_name_truncates() {
  uint8_t d[60]; d[0] = 0x12; d[1] = 50; memset(d + 2, 'x', 50);  // 50-char long_name
  char lng[8], sht[10]; uint32_t hw;
  parseUser(d, 52, lng, sizeof lng, sht, sizeof sht, &hw);
  TEST_ASSERT_EQUAL_UINT(7, strlen(lng));           // capped to cap-1, null-terminated
  TEST_ASSERT_EQUAL_STRING("xxxxxxx", lng);
}
static void test_user_truncated_length_safe() {
  uint8_t d[] = {0x12, 0x0a, 'A', 'B'};  // claims 10-char name, only 2 present
  char lng[40], sht[10]; uint32_t hw;
  parseUser(d, sizeof d, lng, sizeof lng, sht, sizeof sht, &hw);
  TEST_ASSERT_EQUAL_STRING("", lng);     // bails without copying past the buffer
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_data_text);
  RUN_TEST(test_data_no_portnum_is_invalid);
  RUN_TEST(test_data_truncated_length_rejected);
  RUN_TEST(test_data_bad_wire_rejected);
  RUN_TEST(test_data_empty);
  RUN_TEST(test_position);
  RUN_TEST(test_position_truncated_fixed32);
  RUN_TEST(test_user);
  RUN_TEST(test_user_overlong_name_truncates);
  RUN_TEST(test_user_truncated_length_safe);
  return UNITY_END();
}
