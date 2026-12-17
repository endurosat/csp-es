#include <check.h>
#include <string.h>
#include "../include/csp/csp.h"

/* csp_conn_print_table_str() appends the connection table to a caller's string and
 * must never write past str_size bytes: these tests put a canary right after the
 * buffer it is given and check that the canary survives. */

#define CANARY      0xA5
#define CANARY_LEN  16
#define BIG         4096

static void setup(void) {
	csp_init();
}

static void teardown(void) {
}

/* The whole table, printed into a buffer large enough for it */
static size_t full_table(char * out, size_t out_size) {
	memset(out, 0, out_size);
	ck_assert_int_eq(csp_conn_print_table_str(out, (int)out_size), CSP_ERR_NONE);
	size_t len = strlen(out);
	ck_assert_uint_lt(len, out_size - 1);
	return len;
}

static void assert_canary(const unsigned char * canary) {
	for (int i = 0; i < CANARY_LEN; i++) {
		ck_assert_msg(canary[i] == CANARY, "wrote %d byte(s) past the buffer", i + 1);
	}
}

START_TEST(test_conn_print_table_fits)
{
	static char full[BIG];
	size_t len = full_table(full, sizeof(full));

	/* Up to 10 lines, each ending in a newline */
	unsigned int lines = 0;
	for (size_t i = 0; i < len; i++) {
		lines += (full[i] == '\n');
	}
	ck_assert_uint_eq(lines, (CSP_CONN_MAX > 10) ? 10 : CSP_CONN_MAX);
	ck_assert_int_eq(full[len - 1], '\n');
}
END_TEST

START_TEST(test_conn_print_table_small_buffer_is_truncated_in_bounds)
{
	static char full[BIG];
	full_table(full, sizeof(full));

	/* Sizes shorter than one line, around a line and across several lines */
	static const int sizes[] = {1, 2, 15, 16, 40, 41, 100, 101, 200};
	for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
		int size = sizes[s];
		unsigned char mem[BIG + CANARY_LEN];
		memset(mem, CANARY, sizeof(mem));
		char * buf = (char *)mem;
		buf[0] = '\0';

		ck_assert_int_eq(csp_conn_print_table_str(buf, size), CSP_ERR_NONE);

		assert_canary(&mem[size]);
		ck_assert_uint_eq(strlen(buf), (size_t)size - 1);
		ck_assert_int_eq(strncmp(buf, full, size - 1), 0);
	}
}
END_TEST

START_TEST(test_conn_print_table_exact_fit)
{
	static char full[BIG];
	size_t len = full_table(full, sizeof(full));

	/* Room for the table and its terminator: the whole table */
	unsigned char mem[BIG + CANARY_LEN];
	memset(mem, CANARY, sizeof(mem));
	char * buf = (char *)mem;
	buf[0] = '\0';
	ck_assert_int_eq(csp_conn_print_table_str(buf, (int)len + 1), CSP_ERR_NONE);
	assert_canary(&mem[len + 1]);
	ck_assert_str_eq(buf, full);

	/* One byte less: all but the last character */
	memset(mem, CANARY, sizeof(mem));
	buf[0] = '\0';
	ck_assert_int_eq(csp_conn_print_table_str(buf, (int)len), CSP_ERR_NONE);
	assert_canary(&mem[len]);
	ck_assert_uint_eq(strlen(buf), len - 1);
	ck_assert_int_eq(strncmp(buf, full, len - 1), 0);
}
END_TEST

START_TEST(test_conn_print_table_appends_to_existing_text)
{
	static char full[BIG];
	full_table(full, sizeof(full));

	static const char prefix[] = "Connections:\n";
	const int size = 64;
	unsigned char mem[BIG + CANARY_LEN];
	memset(mem, CANARY, sizeof(mem));
	char * buf = (char *)mem;
	strcpy(buf, prefix);

	ck_assert_int_eq(csp_conn_print_table_str(buf, size), CSP_ERR_NONE);

	assert_canary(&mem[size]);
	ck_assert_uint_eq(strlen(buf), (size_t)size - 1);
	ck_assert_int_eq(strncmp(buf, prefix, strlen(prefix)), 0);
	ck_assert_int_eq(strncmp(buf + strlen(prefix), full, size - 1 - strlen(prefix)), 0);
}
END_TEST

START_TEST(test_conn_print_table_full_or_unterminated_buffer)
{
	/* Already full, or no terminator within str_size: nothing is written */
	const int size = 32;
	unsigned char mem[BIG + CANARY_LEN];

	memset(mem, CANARY, sizeof(mem));
	char * buf = (char *)mem;
	memset(buf, 'x', size - 1);
	buf[size - 1] = '\0';
	ck_assert_int_eq(csp_conn_print_table_str(buf, size), CSP_ERR_NONE);
	assert_canary(&mem[size]);
	ck_assert_uint_eq(strlen(buf), (size_t)size - 1);

	memset(mem, CANARY, sizeof(mem));
	memset(buf, 'x', size);
	ck_assert_int_eq(csp_conn_print_table_str(buf, size), CSP_ERR_INVAL);
	assert_canary(&mem[size]);
	for (int i = 0; i < size; i++) {
		ck_assert_int_eq(buf[i], 'x');
	}
}
END_TEST

START_TEST(test_conn_print_table_invalid_arguments)
{
	unsigned char mem[CANARY_LEN];
	memset(mem, CANARY, sizeof(mem));

	ck_assert_int_eq(csp_conn_print_table_str(NULL, 64), CSP_ERR_INVAL);
	ck_assert_int_eq(csp_conn_print_table_str((char *)mem, 0), CSP_ERR_INVAL);
	ck_assert_int_eq(csp_conn_print_table_str((char *)mem, -1), CSP_ERR_INVAL);
	assert_canary(mem);
}
END_TEST

Suite * conn_print_table_suite(void) {
	Suite * s = suite_create("Connection table string");
	TCase * tc = tcase_create("print_table_str");
	tcase_add_checked_fixture(tc, setup, teardown);
	tcase_add_test(tc, test_conn_print_table_fits);
	tcase_add_test(tc, test_conn_print_table_small_buffer_is_truncated_in_bounds);
	tcase_add_test(tc, test_conn_print_table_exact_fit);
	tcase_add_test(tc, test_conn_print_table_appends_to_existing_text);
	tcase_add_test(tc, test_conn_print_table_full_or_unterminated_buffer);
	tcase_add_test(tc, test_conn_print_table_invalid_arguments);
	suite_add_tcase(s, tc);
	return s;
}
