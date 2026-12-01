#include <check.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include "../include/csp/csp.h"
#include "../include/csp/csp_buffer.h"
#include "../include/csp/interfaces/csp_if_can.h"

/* CFP2 reassembly list (csp_if_can_pbuf.c). A packet whose first frame arrived but whose last
 * did not stays in the interface's pbuf list until it is PBUF_TIMEOUT_MS (1000 ms) old; the
 * next csp_can_pbuf_new() frees it. When two neighbouring entries expired in one cleanup pass,
 * the second was unlinked through the first after the first was back in the pool, so the list
 * head was left on a free buffer. A frame with the same key then matched that entry, the pool
 * handed the buffer out again, and the list linked it to itself: csp_can_rx() never returned.
 *
 * The timeout is real time, so each test takes a few seconds; a csp_can_rx() that does not
 * return fails on the test case timeout. */

#define CAN_ADDR  5
#define CAN_PRIO  2
#define LIST_MAX  (2 * CSP_BUFFER_COUNT)

static csp_can_interface_data_t can_ifdata;
static csp_iface_t can_iface;
static bool can_iface_added;
static pthread_t can_router;
static atomic_bool can_router_stop;
static int can_buffers;

static int can_fake_tx(void * driver_data, uint32_t id, const uint8_t * data, uint8_t dlc) {
	(void)driver_data;
	(void)id;
	(void)data;
	(void)dlc;
	return CSP_ERR_NONE;
}

static void * can_router_main(void * arg) {
	(void)arg;
	while (!atomic_load(&can_router_stop)) {
		(void)csp_route_work();  /* returns after at most FIFO_TIMEOUT when idle */
	}
	return NULL;
}

static uint32_t cfp2_id(uint16_t sender, bool begin, bool end) {
	return ((CAN_PRIO & CFP2_PRIO_MASK) << CFP2_PRIO_OFFSET) |
		   ((CAN_ADDR & CFP2_DST_MASK) << CFP2_DST_OFFSET) |
		   (((uint32_t)sender & CFP2_SENDER_MASK) << CFP2_SENDER_OFFSET) |
		   ((begin ? 1U : 0U) << CFP2_BEGIN_OFFSET) | ((end ? 1U : 0U) << CFP2_END_OFFSET);
}

/* 4-byte CFP2 header extension (source, destination port, source port), network order */
static void cfp2_ext(uint8_t out[4], uint16_t src, uint8_t dport, uint8_t sport) {
	uint32_t ext = (((uint32_t)src & CFP2_SRC_MASK) << CFP2_SRC_OFFSET) |
				   (((uint32_t)dport & CFP2_DPORT_MASK) << CFP2_DPORT_OFFSET) |
				   (((uint32_t)sport & CFP2_SPORT_MASK) << CFP2_SPORT_OFFSET);
	out[0] = (uint8_t)(ext >> 24);
	out[1] = (uint8_t)(ext >> 16);
	out[2] = (uint8_t)(ext >> 8);
	out[3] = (uint8_t)ext;
}

/* First frame of a packet that never finishes (begin, no end) */
static void rx_unfinished(uint16_t sender) {
	uint8_t data[8] = {0};
	cfp2_ext(data, sender, 10, 20);
	ck_assert_int_eq(csp_can_rx(&can_iface, cfp2_id(sender, true, false), data, 8, NULL), CSP_ERR_NONE);
}

/* Complete one-frame ping */
static void rx_ping(uint16_t sender) {
	uint8_t data[4];
	cfp2_ext(data, sender, CSP_PING, 30);
	(void)csp_can_rx(&can_iface, cfp2_id(sender, true, true), data, 4, NULL);
}

static unsigned int list_len(void) {
	unsigned int n = 0;
	for (const csp_packet_t * p = can_ifdata.pbufs; p != NULL; p = p->next) {
		if (++n > LIST_MAX) {
			return LIST_MAX + 1;  /* cycle */
		}
	}
	return n;
}

/* Let every entry expire, then run the cleanup with a frame that completes at once */
static void expire_all(void) {
	usleep(1100 * 1000);
	rx_ping(63);
}

/* Buffers free once the router has returned what it holds to the pool */
static int settled_free(void) {
	int prev = -1;
	int now = csp_buffer_remaining();
	while (now != prev) {
		usleep(200 * 1000);
		prev = now;
		now = csp_buffer_remaining();
	}
	return now;
}

static void can_setup(void) {
	csp_init();
	if (!can_iface_added) {
		/* With CK_FORK=no the tests share a process and the interface list */
		can_ifdata.tx_func = can_fake_tx;
		can_iface.name = "CANPB";
		can_iface.addr = CAN_ADDR;
		can_iface.interface_data = &can_ifdata;
		can_iface.driver_data = NULL;
		ck_assert_int_eq(csp_can_add_interface(&can_iface), CSP_ERR_NONE);
		can_iface_added = true;
	}

	atomic_store(&can_router_stop, false);
	ck_assert_int_eq(pthread_create(&can_router, NULL, can_router_main, NULL), 0);

	expire_all();
	can_buffers = settled_free();
}

static void can_teardown(void) {
	atomic_store(&can_router_stop, true);
	pthread_join(can_router, NULL);  /* at most FIFO_TIMEOUT */
}

/* Two unfinished packets expire in one cleanup pass: both leave the list and the pool */
START_TEST(test_two_expired_pbufs_are_unlinked)
{
	rx_unfinished(52);
	rx_unfinished(53);
	ck_assert_uint_eq(list_len(), 2);

	usleep(1030 * 1000);
	rx_ping(62);

	ck_assert_ptr_null(can_ifdata.pbufs);
	ck_assert_int_eq(settled_free(), can_buffers);
}
END_TEST

/* Two unfinished packets expire, a frame with the key of the first arrives, then a burst of
 * complete packets cycles the pool: csp_can_rx() keeps returning and the list stays finite */
START_TEST(test_expired_key_reused_during_burst)
{
	for (int round = 0; round < 3; round++) {
		rx_unfinished(52);
		rx_unfinished(53);
		usleep(1030 * 1000);
		rx_ping(62);
		rx_unfinished(52);  /* same key as the expired first entry */
		for (int i = 0; i < 150; i++) {
			rx_ping(62);
			usleep(1000);
		}
		ck_assert_uint_le(list_len(), 1);  /* at most the live unfinished entry */

		expire_all();
		ck_assert_ptr_null(can_ifdata.pbufs);
		ck_assert_int_eq(settled_free(), can_buffers);
	}
}
END_TEST

Suite * can_pbuf_suite(void) {
	Suite * s = suite_create("CAN reassembly list");
	TCase * tc = tcase_create("pbuf");
	tcase_add_checked_fixture(tc, can_setup, can_teardown);
	tcase_set_timeout(tc, 30);
	tcase_add_test(tc, test_two_expired_pbufs_are_unlinked);
	tcase_add_test(tc, test_expired_key_reused_during_burst);
	suite_add_tcase(s, tc);
	return s;
}
