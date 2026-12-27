/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A test harness in one header: CHECK counts, the runner prints and returns the failures. */
#ifndef SG_TEST_H
#define SG_TEST_H
#include <stdio.h>
#include <string.h>

extern int t_failed;
extern int t_checked;

#define CHECK(cond) do { t_checked++; if (!(cond)) { t_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got); const char *w_ = (want); t_checked++; if (strcmp(g_, w_) != 0) { t_failed++; \
  printf("FAIL %s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, g_, w_); } } while (0)
/* The value is read once: a check on a call with side effects reports what that call returned. */
#define CHECK_INT(got, want) do { long long g_ = (long long)(got); long long w_ = (long long)(want); t_checked++; if (g_ != w_) { t_failed++; \
  printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #got, g_, w_); } } while (0)

void test_encode(void);
void test_identity(void);
void test_pairing(void);
void test_enroll(void);
void test_status_parse(void);
void test_status(void);
void test_flow(void);
void test_view(void);
void test_cards(void);
void test_cardnet(void);
void test_rotation(void);
void test_shapes(void);
void test_face(void);
void test_hubviews(void);
void test_release(void);
void test_dark(void);
#endif
