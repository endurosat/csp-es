#include <check.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "../include/csp/csp.h"
#include "../include/csp/csp_id.h"
#include "../include/csp/csp_crc32.h"
#include "../include/csp/csp_iflist.h"
#include "../include/csp/arch/csp_time.h"
#include "../src/csp_dedup.h"
#include "../src/csp_qfifo.h"

/* Two different FileManager fileOpen requests captured 46 ms apart (CSP 2.0 header,
 * CSP_FCRC32 set, big-endian CRC32 trailer). Hashed together with their trailers they
 * both give 0x5EA3ABB2. */
static const uint8_t frame_cmd290[] = {
	0x00, 0x3A, 0x00, 0x28, 0xCA, 0x01, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x22, 0x01, 0x00, 0x1F,
	0x2F, 0x73, 0x64, 0x2F, 0x73, 0x74, 0x72, 0x65, 0x73, 0x73, 0x5F, 0x62, 0x75, 0x6C, 0x6B, 0x2F,
	0x73, 0x74, 0x72, 0x65, 0x73, 0x73, 0x5F, 0x30, 0x30, 0x30, 0x31, 0x2E, 0x62, 0x69, 0x6E, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A,
	0x86, 0x3E, 0x13, 0x45,
};

static const uint8_t frame_cmd296[] = {
	0x00, 0x3A, 0x00, 0x28, 0xCA, 0x01, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x28, 0x01, 0x00, 0x1F,
	0x2F, 0x73, 0x64, 0x2F, 0x73, 0x74, 0x72, 0x65, 0x73, 0x73, 0x5F, 0x62, 0x75, 0x6C, 0x6B, 0x2F,
	0x73, 0x74, 0x72, 0x65, 0x73, 0x73, 0x5F, 0x30, 0x30, 0x30, 0x34, 0x2E, 0x62, 0x69, 0x6E, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A,
	0xD3, 0x8B, 0xA6, 0x10,
};

/* Received frame -> packet, as an interface hands it to csp_qfifo_write() */
static csp_packet_t * rx_packet(const uint8_t * frame, size_t len) {
	csp_packet_t * packet = csp_buffer_get_always();
	csp_id_setup_rx(packet);
	memcpy(packet->frame_begin, frame, len);
	packet->frame_length = len;
	ck_assert_int_eq(csp_id_strip(packet), 0);
	return packet;
}

static bool is_duplicate(const uint8_t * frame, size_t len) {
	csp_packet_t * packet = rx_packet(frame, len);
	bool dup = csp_dedup_is_duplicate_at(packet, csp_get_ms());
	csp_buffer_free(packet);
	return dup;
}

/* The dedup ring is not reset by csp_init(), so every test that feeds a frame twice uses a
 * frame no other test feeds: the tests then also pass when they share a process (CK_FORK=no).
 * The changed byte is in the zero padding of the file name, not in the header. */
#define FRAME_TAG_OFFSET 60

/* Packet as csp_es itself sends it: CRC32 appended over the data only (no CSP_21) */
static bool is_duplicate_csp_es_packet(const char * text) {
	csp_packet_t * packet = csp_buffer_get_always();
	memset(&packet->id, 0, sizeof(packet->id));
	packet->id.pri = CSP_PRIO_NORM;
	packet->id.src = 10;
	packet->id.dst = 5;
	packet->id.dport = 10;
	packet->id.sport = 20;
	packet->id.flags = CSP_FCRC32;
	packet->length = strlen(text);
	memcpy(packet->data, text, packet->length);
	ck_assert_int_eq(csp_crc32_append(packet), CSP_ERR_NONE);

	bool dup = csp_dedup_is_duplicate_at(packet, csp_get_ms());
	csp_buffer_free(packet);
	return dup;
}

START_TEST(test_dedup_crc32_packets_with_colliding_trailers_are_new)
{
	csp_init();

	ck_assert(!is_duplicate(frame_cmd290, sizeof(frame_cmd290)));
	ck_assert(!is_duplicate(frame_cmd296, sizeof(frame_cmd296)));
}
END_TEST

START_TEST(test_dedup_identical_crc32_packet_is_duplicate)
{
	uint8_t frame[sizeof(frame_cmd290)];

	csp_init();

	memcpy(frame, frame_cmd290, sizeof(frame));
	frame[FRAME_TAG_OFFSET] = 0x02;

	ck_assert(!is_duplicate(frame, sizeof(frame)));
	ck_assert(is_duplicate(frame, sizeof(frame)));
}
END_TEST

/* The next tests store a packet, then another, then look for the first: they need a ring of at
 * least 2 entries (a 1-entry ring rightly forgets the first) */
#if CSP_DEDUP_COUNT >= 2
START_TEST(test_dedup_packet_without_crc32_hashes_whole_frame)
{
	uint8_t frame_a[sizeof(frame_cmd290)];
	uint8_t frame_b[sizeof(frame_cmd290)];

	csp_init();

	/* Same frames with CSP_FCRC32 cleared: the last 4 bytes are payload, and frames that
	 * differ only there are different packets */
	memcpy(frame_a, frame_cmd290, sizeof(frame_a));
	frame_a[FRAME_TAG_OFFSET] = 0x03;
	frame_a[5] &= (uint8_t)~CSP_FCRC32;
	memcpy(frame_b, frame_a, sizeof(frame_b));
	frame_b[sizeof(frame_b) - 1] ^= 0xFF;

	ck_assert(!is_duplicate(frame_a, sizeof(frame_a)));
	ck_assert(!is_duplicate(frame_b, sizeof(frame_b)));
	ck_assert(is_duplicate(frame_a, sizeof(frame_a)));
}
END_TEST

START_TEST(test_dedup_csp_es_crc32_packets)
{
	csp_init();

	ck_assert(!is_duplicate_csp_es_packet("dedup native a"));
	ck_assert(!is_duplicate_csp_es_packet("dedup native b"));
	ck_assert(is_duplicate_csp_es_packet("dedup native a"));
}
END_TEST
#endif /* CSP_DEDUP_COUNT >= 2 */

/* Packet with the header of is_duplicate_csp_es_packet but no CSP_FCRC32 and no CRC32 trailer,
 * carrying `text`, judged at receive time rx_ms */
static bool is_duplicate_at(const char * text, uint32_t rx_ms) {
	csp_packet_t * packet = csp_buffer_get_always();
	memset(&packet->id, 0, sizeof(packet->id));
	packet->id.pri = CSP_PRIO_NORM;
	packet->id.src = 10;
	packet->id.dst = 5;
	packet->id.dport = 10;
	packet->id.sport = 20;
	packet->length = strlen(text);
	memcpy(packet->data, text, packet->length);

	bool dup = csp_dedup_is_duplicate_at(packet, rx_ms);
	csp_buffer_free(packet);
	return dup;
}

/* The oldest of CSP_DEDUP_COUNT stored packets is still checked: the scan used to stop one
 * entry short of a full ring, so a copy with CSP_DEDUP_COUNT - 1 packets between it and its
 * original was let through */
START_TEST(test_dedup_full_ring_checks_oldest_entry)
{
	char text[32];

	csp_init();

	ck_assert(!is_duplicate_csp_es_packet("dedup ring oldest"));
	for (int i = 0; i < CSP_DEDUP_COUNT - 1; i++) {
		snprintf(text, sizeof(text), "dedup ring oldest %d", i);
		ck_assert(!is_duplicate_csp_es_packet(text));
	}
	ck_assert(is_duplicate_csp_es_packet("dedup ring oldest"));
}
END_TEST

/* The ring holds CSP_DEDUP_COUNT packets: once that many newer ones have arrived, the original is gone */
START_TEST(test_dedup_entry_leaves_ring_after_count_newer)
{
	char text[32];

	csp_init();

	ck_assert(!is_duplicate_csp_es_packet("dedup ring evict"));
	for (int i = 0; i < CSP_DEDUP_COUNT; i++) {
		snprintf(text, sizeof(text), "dedup ring evict %d", i);
		ck_assert(!is_duplicate_csp_es_packet(text));
	}
	ck_assert(!is_duplicate_csp_es_packet("dedup ring evict"));
}
END_TEST

/* A copy is a duplicate up to CSP_DEDUP_WINDOW_MS after its original, and also up to
 * CSP_DEDUP_WINDOW_MS before it: the router can take two packets in the reverse order of their
 * receive times */
START_TEST(test_dedup_window_is_symmetric)
{
	const uint32_t t = 1000;

	csp_init();

	ck_assert(!is_duplicate_at("dedup window later in", t));
	ck_assert(is_duplicate_at("dedup window later in", t + CSP_DEDUP_WINDOW_MS));

	ck_assert(!is_duplicate_at("dedup window later out", t));
	ck_assert(!is_duplicate_at("dedup window later out", t + CSP_DEDUP_WINDOW_MS + 1));

	ck_assert(!is_duplicate_at("dedup window earlier in", t));
	ck_assert(is_duplicate_at("dedup window earlier in", t - CSP_DEDUP_WINDOW_MS));

	ck_assert(!is_duplicate_at("dedup window earlier out", t));
	ck_assert(!is_duplicate_at("dedup window earlier out", t - CSP_DEDUP_WINDOW_MS - 1));
}
END_TEST

/* A copy outside the window is a new packet, and is stored: a further copy within the window of
 * the second one is its duplicate */
START_TEST(test_dedup_copy_outside_window_is_stored_as_new)
{
	const uint32_t t = 5000;

	csp_init();

	ck_assert(!is_duplicate_at("dedup outside", t));
	ck_assert(!is_duplicate_at("dedup outside", t + 500));
	ck_assert(is_duplicate_at("dedup outside", t + 550));
}
END_TEST

/* csp_get_ms() wraps after 2^32 ms: the window holds across the wrap, in both directions */
START_TEST(test_dedup_window_across_ms_wrap)
{
	const uint32_t before_wrap = UINT32_MAX - 39;   /* 40 ms before the wrap */

	csp_init();

	ck_assert(!is_duplicate_at("dedup wrap in", before_wrap));
	ck_assert(is_duplicate_at("dedup wrap in", 50));             /* 90 ms later */

	ck_assert(!is_duplicate_at("dedup wrap out", before_wrap));
	ck_assert(!is_duplicate_at("dedup wrap out", 70));           /* 110 ms later */

	ck_assert(!is_duplicate_at("dedup wrap back", 50));
	ck_assert(is_duplicate_at("dedup wrap back", before_wrap)); /* 90 ms earlier */
}
END_TEST

/* A newer entry outside the window does not end the search. The scan used to stop at the first
 * entry older than the window, which was right while entries were stored in order of their stamps;
 * with receive-time stamps they need not be, and an original stored before it was not found */
#if CSP_DEDUP_COUNT >= 2  /* stores two packets, then looks for the first */
START_TEST(test_dedup_out_of_window_entry_does_not_hide_older_one)
{
	csp_init();

	ck_assert(!is_duplicate_at("dedup hidden original", 2000));
	ck_assert(!is_duplicate_at("dedup hidden other", 1500));
	ck_assert(is_duplicate_at("dedup hidden original", 2050));
}
END_TEST
#endif /* CSP_DEDUP_COUNT >= 2 */

/* --- Receive-time stamping through the router ------------------------------ */

static int fwd_tx_count;

static int fwd_nexthop(csp_iface_t * iface, uint16_t via, csp_packet_t * packet, int from_me) {
	(void)iface; (void)via; (void)from_me;
	fwd_tx_count++;
	csp_buffer_free(packet);
	return CSP_ERR_NONE;
}

static csp_iface_t iface_rx;   /* the link the packets arrive on */
static csp_iface_t iface_fwd;  /* where the router forwards them */

#define ROUTE_DST 258          /* on iface_fwd's subnet, not to me */
#define QUEUE_WAIT_MS (CSP_DEDUP_WINDOW_MS + 50)

static void route_setup(void) {
	csp_conf.dedup = CSP_DEDUP_ALL;
	csp_init();
	fwd_tx_count = 0;

	memset(&iface_rx, 0, sizeof(iface_rx));
	iface_rx.name = "DEDUP_RX";
	iface_rx.addr = 1;
	iface_rx.netmask = 8;

	memset(&iface_fwd, 0, sizeof(iface_fwd));
	iface_fwd.name = "DEDUP_FWD";
	iface_fwd.addr = 257;
	iface_fwd.netmask = 8;
	iface_fwd.nexthop = fwd_nexthop;

	csp_iflist_add(&iface_rx);
	csp_iflist_add(&iface_fwd);
}

static void route_teardown(void) {
	csp_iflist_remove(&iface_rx);
	csp_iflist_remove(&iface_fwd);
	csp_conf.dedup = CSP_DEDUP_OFF;
}

/* The interface hands a received packet to the router */
static void rx_to_router(const char * text) {
	csp_packet_t * packet = csp_buffer_get_always();
	memset(&packet->id, 0, sizeof(packet->id));
	packet->id.pri = CSP_PRIO_NORM;
	packet->id.src = 10;
	packet->id.dst = ROUTE_DST;
	packet->id.dport = 10;
	packet->id.sport = 20;
	packet->length = strlen(text);
	memcpy(packet->data, text, packet->length);
	csp_qfifo_write(packet, &iface_rx, NULL);
}

/* A copy received right after its original is still a duplicate when the copy waits in the
 * router queue longer than the window: the window is judged on the time the interface received it, not
 * on the time the router takes it */
START_TEST(test_dedup_copy_waiting_in_queue_is_duplicate)
{
	rx_to_router("dedup queued copy");
	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);
	ck_assert_int_eq(fwd_tx_count, 1);

	rx_to_router("dedup queued copy");
	usleep(QUEUE_WAIT_MS * 1000);
	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);

	ck_assert_int_eq(fwd_tx_count, 1);
	ck_assert_uint_eq(iface_rx.drop, 1);
}
END_TEST

/* The same packet received twice, further apart than the window, is two packets even when the
 * router takes both at once */
START_TEST(test_dedup_late_copy_routed_together_is_new)
{
	rx_to_router("dedup late copy");
	usleep(QUEUE_WAIT_MS * 1000);
	rx_to_router("dedup late copy");

	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);
	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);

	ck_assert_int_eq(fwd_tx_count, 2);
	ck_assert_uint_eq(iface_rx.drop, 0);
}
END_TEST

/* The bridge judges the window on the receive time too: a copy that waits in the queue longer
 * than the window is still dropped */
START_TEST(test_dedup_bridge_copy_waiting_in_queue_is_duplicate)
{
	csp_bridge_set_interfaces(&iface_rx, &iface_fwd);

	rx_to_router("dedup bridge queued copy");
	csp_bridge_work();
	ck_assert_int_eq(fwd_tx_count, 1);

	rx_to_router("dedup bridge queued copy");
	usleep(QUEUE_WAIT_MS * 1000);
	csp_bridge_work();

	ck_assert_int_eq(fwd_tx_count, 1);
}
END_TEST

/* The bridge passes on the same packet received twice, further apart than the window, twice */
START_TEST(test_dedup_bridge_late_copy_bridged_together_is_new)
{
	csp_bridge_set_interfaces(&iface_rx, &iface_fwd);

	rx_to_router("dedup bridge late copy");
	usleep(QUEUE_WAIT_MS * 1000);
	rx_to_router("dedup bridge late copy");

	csp_bridge_work();
	csp_bridge_work();

	ck_assert_int_eq(fwd_tx_count, 2);
}
END_TEST

Suite * dedup_suite(void)
{
	Suite *s;
	TCase *tc_dedup;

	s = suite_create("Dedup");

	tc_dedup = tcase_create("is_duplicate");
	tcase_add_test(tc_dedup, test_dedup_crc32_packets_with_colliding_trailers_are_new);
	tcase_add_test(tc_dedup, test_dedup_identical_crc32_packet_is_duplicate);
#if CSP_DEDUP_COUNT >= 2
	tcase_add_test(tc_dedup, test_dedup_packet_without_crc32_hashes_whole_frame);
	tcase_add_test(tc_dedup, test_dedup_csp_es_crc32_packets);
#endif
	tcase_add_test(tc_dedup, test_dedup_full_ring_checks_oldest_entry);
	tcase_add_test(tc_dedup, test_dedup_entry_leaves_ring_after_count_newer);
	tcase_add_test(tc_dedup, test_dedup_window_is_symmetric);
	tcase_add_test(tc_dedup, test_dedup_copy_outside_window_is_stored_as_new);
	tcase_add_test(tc_dedup, test_dedup_window_across_ms_wrap);
#if CSP_DEDUP_COUNT >= 2
	tcase_add_test(tc_dedup, test_dedup_out_of_window_entry_does_not_hide_older_one);
#endif
	suite_add_tcase(s, tc_dedup);

	TCase * tc_route = tcase_create("receive_time");
	tcase_add_checked_fixture(tc_route, route_setup, route_teardown);
	tcase_add_test(tc_route, test_dedup_copy_waiting_in_queue_is_duplicate);
	tcase_add_test(tc_route, test_dedup_late_copy_routed_together_is_new);
	tcase_add_test(tc_route, test_dedup_bridge_copy_waiting_in_queue_is_duplicate);
	tcase_add_test(tc_route, test_dedup_bridge_late_copy_bridged_together_is_new);
	suite_add_tcase(s, tc_route);

	return s;
}
