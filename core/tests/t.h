/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A test harness in one header: CHECK counts, the runner prints and returns the failures. */
#ifndef SG_TEST_H
#define SG_TEST_H
#include <stdio.h>
#include <string.h>

extern int t_failed;
extern int t_checked;

#define CHECK(cond) do { t_checked++; if (!(cond)) { t_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(got, want) do { t_checked++; if (strcmp((got), (want)) != 0) { t_failed++; \
  printf("FAIL %s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), (want)); } } while (0)
#define CHECK_INT(got, want) do { t_checked++; if ((long long)(got) != (long long)(want)) { t_failed++; \
  printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #got, (long long)(got), (long long)(want)); } } while (0)

void test_encode(void);
void test_identity(void);
void test_pairing(void);
void test_enroll(void);
void test_status_parse(void);
void test_status(void);
void test_flow(void);
#endif
