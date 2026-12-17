#include <check.h>
#include <stdio.h>
#include <stdlib.h>
#include <getopt.h>

#define DEFAULT_PRINT_VERBOSITY (CK_NORMAL)

Suite * queue_suite(void);
Suite * buffer_suite(void);
Suite * hmac_suite(void);
Suite * routing_enable_disable_suite(void);
Suite * csp_version_suite(void);
Suite * dedup_suite(void);
Suite * conn_close_race_suite(void);
Suite * can_pbuf_suite(void);
Suite * can_tx_error_suite(void);
Suite * conn_print_table_suite(void);

static struct option long_options[] = {
    {"verbose", no_argument, 0, 'V'},
    {"help", no_argument, 0, 'h'},
    {0, 0, 0, 0}
};

void print_help() {
    printf("Usage: csp_tests [options]\n");
	printf("Run libcsp unit tests.\n\n");
	printf("Without any option, it will run all tests.\n\n");
	printf("   --verbose        print verbose message\n"
		   "   -h               print help\n");
}

int main(int argc, char *argv[])
{
	int number_failed;
	SRunner *sr;
	int opt;
	enum print_output print_verbosity = DEFAULT_PRINT_VERBOSITY;

	while ((opt = getopt_long(argc, argv, "h", long_options, NULL)) != -1) {
		switch (opt) {
		case 'V':
			print_verbosity = CK_VERBOSE;
			break;
		case 'h':
			print_help();
			exit(EXIT_SUCCESS);
		case '?':
			/* Invalid option or missing argument */
			print_help();
			exit(EXIT_FAILURE);
		}
	}

	sr = srunner_create(NULL);
	srunner_add_suite(sr, queue_suite());
	srunner_add_suite(sr, buffer_suite());
	srunner_add_suite(sr, hmac_suite());
	srunner_add_suite(sr, routing_enable_disable_suite());
	srunner_add_suite(sr, csp_version_suite());
	srunner_add_suite(sr, dedup_suite());
	srunner_add_suite(sr, conn_close_race_suite());
	srunner_add_suite(sr, can_pbuf_suite());
	srunner_add_suite(sr, can_tx_error_suite());
	srunner_add_suite(sr, conn_print_table_suite());

	srunner_run_all(sr, print_verbosity);
	number_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
