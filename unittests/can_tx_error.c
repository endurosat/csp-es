#include <check.h>
#include <string.h>
#include "../include/csp/csp.h"
#include "../include/csp/csp_buffer.h"
#include "../include/csp/csp_rtable.h"
#include "../include/csp/csp_id.h"
#include "../include/csp/interfaces/csp_if_can.h"

/* A CAN driver that refuses a frame makes the interface stop the packet there and return an
 * error; csp_send_direct_iface() then counts the failure once in iface->tx_error. The CAN
 * interface itself must not count it as well (OIG-1339: tx_error read twice the number of
 * refused packets). Both send paths are covered: csp_can2_tx (CFP2, CSP 2) and csp_can1_tx
 * (CFP1, CSP 1). */

#define TXE_ADDR  7
#define TXE_DST   44

static csp_can_interface_data_t txe_ifdata;
static csp_iface_t txe_iface;
static unsigned int txe_frames;      /* frames the driver was given */
static unsigned int txe_refuse_from; /* 0-based index of the first refused frame */

static int txe_fake_tx(void * driver_data, uint32_t id, const uint8_t * data, uint8_t dlc) {
	(void)driver_data;
	(void)id;
	(void)data;
	(void)dlc;
	return (txe_frames++ < txe_refuse_from) ? CSP_ERR_NONE : CSP_ERR_DRIVER;
}

static void txe_setup(void) {
	csp_init();
	/* With CK_FORK=no the tests share a process, its interface list and its routing table: the
	 * teardown removes the interface and the route. Under CSP 1 the route to 44 would match 12
	 * (44 & 0x1F), and the CFP1 packets below would go out on this CFP2 interface */
	txe_ifdata.tx_func = txe_fake_tx;
	txe_iface.name = "CANTXE";
	txe_iface.addr = TXE_ADDR;
	txe_iface.interface_data = &txe_ifdata;
	txe_iface.driver_data = NULL;
	ck_assert_int_eq(csp_can_add_interface(&txe_iface), CSP_ERR_NONE);
	ck_assert_int_eq(csp_rtable_set(TXE_DST, csp_id_get_host_bits(), &txe_iface, CSP_NO_VIA_ADDRESS), CSP_ERR_NONE);
	txe_frames = 0U;
	txe_iface.tx = 0U;
	txe_iface.tx_error = 0U;
}

static void txe_teardown(void) {
	csp_rtable_clear();
	csp_can_remove_interface(&txe_iface);
}

/* Send one 20-byte packet: 3 CFP2 frames (BEGIN, middle, END) */
static void txe_send(void) {
	csp_packet_t * p = csp_buffer_get(0);
	ck_assert_ptr_nonnull(p);
	p->length = 20;
	memset(p->data, 0xA5, p->length);
	csp_sendto(CSP_PRIO_NORM, TXE_DST, 7, 8, 0, p);
}

/* The driver refuses the middle frame: one refused packet, one tx_error, nothing sent after it */
START_TEST(test_refused_middle_frame_counts_once)
{
	txe_refuse_from = 1U;
	txe_send();
	ck_assert_uint_eq(txe_iface.tx_error, 1U);
	ck_assert_uint_eq(txe_iface.tx, 0U);
	ck_assert_uint_eq(txe_frames, 2U);  /* BEGIN sent, middle refused, END never tried */
}
END_TEST

/* The driver refuses the first frame: still one tx_error for the packet */
START_TEST(test_refused_first_frame_counts_once)
{
	txe_refuse_from = 0U;
	txe_send();
	ck_assert_uint_eq(txe_iface.tx_error, 1U);
	ck_assert_uint_eq(txe_frames, 1U);
}
END_TEST

/* Nothing refused: the packet counts in tx, not in tx_error */
START_TEST(test_accepted_packet_counts_no_error)
{
	txe_refuse_from = 100U;
	txe_send();
	ck_assert_uint_eq(txe_iface.tx_error, 0U);
	ck_assert_uint_eq(txe_iface.tx, 1U);
	ck_assert_uint_eq(txe_frames, 3U);
}
END_TEST

/* CFP1: csp_can_add_interface() picks csp_can1_tx when csp_conf.version is 1, so this fixture
 * runs CSP 1 and adds its own interface. The teardown removes it and goes back to CSP 2, the
 * version every other suite in this process expects. */

#define TXE1_ADDR 7
#define TXE1_DST  12 /* CSP 1 addresses are 5 bits */

static csp_can_interface_data_t txe1_ifdata;
static csp_iface_t txe1_iface;

static void txe1_setup(void) {
	csp_conf.version = 1;
	csp_init();
	ck_assert_uint_eq(csp_conf.version, 1U);
	txe1_ifdata.tx_func = txe_fake_tx;
	txe1_iface.name = "CANTXE1";
	txe1_iface.addr = TXE1_ADDR;
	txe1_iface.interface_data = &txe1_ifdata;
	txe1_iface.driver_data = NULL;
	ck_assert_int_eq(csp_can_add_interface(&txe1_iface), CSP_ERR_NONE);
	ck_assert_int_eq(csp_rtable_set(TXE1_DST, csp_id_get_host_bits(), &txe1_iface, CSP_NO_VIA_ADDRESS), CSP_ERR_NONE);
	txe_frames = 0U;
	txe1_iface.tx = 0U;
	txe1_iface.tx_error = 0U;
}

static void txe1_teardown(void) {
	csp_rtable_clear();
	csp_can_remove_interface(&txe1_iface);
	csp_conf.version = 2;
}

/* Send one 20-byte packet: 4 CFP1 frames (BEGIN with 2 data bytes, then 8, 8 and 2) */
static void txe1_send(void) {
	csp_packet_t * p = csp_buffer_get(0);
	ck_assert_ptr_nonnull(p);
	p->length = 20;
	memset(p->data, 0xA5, p->length);
	csp_sendto(CSP_PRIO_NORM, TXE1_DST, 7, 8, 0, p);
}

START_TEST(test_cfp1_refused_middle_frame_counts_once)
{
	txe_refuse_from = 1U;
	txe1_send();
	ck_assert_uint_eq(txe1_iface.tx_error, 1U);
	ck_assert_uint_eq(txe1_iface.tx, 0U);
	ck_assert_uint_eq(txe_frames, 2U);  /* BEGIN sent, second frame refused, the rest never tried */
}
END_TEST

START_TEST(test_cfp1_refused_first_frame_counts_once)
{
	txe_refuse_from = 0U;
	txe1_send();
	ck_assert_uint_eq(txe1_iface.tx_error, 1U);
	ck_assert_uint_eq(txe_frames, 1U);
}
END_TEST

START_TEST(test_cfp1_accepted_packet_counts_no_error)
{
	txe_refuse_from = 100U;
	txe1_send();
	ck_assert_uint_eq(txe1_iface.tx_error, 0U);
	ck_assert_uint_eq(txe1_iface.tx, 1U);
	ck_assert_uint_eq(txe_frames, 4U);  /* 4 frames, not CFP2's 3: the packet went through csp_can1_tx */
}
END_TEST

Suite * can_tx_error_suite(void) {
	Suite * s = suite_create("CAN tx_error");
	TCase * tc = tcase_create("refused frame");
	tcase_add_checked_fixture(tc, txe_setup, txe_teardown);
	tcase_add_test(tc, test_refused_middle_frame_counts_once);
	tcase_add_test(tc, test_refused_first_frame_counts_once);
	tcase_add_test(tc, test_accepted_packet_counts_no_error);
	suite_add_tcase(s, tc);

	TCase * tc1 = tcase_create("refused frame, CFP1");
	tcase_add_checked_fixture(tc1, txe1_setup, txe1_teardown);
	tcase_add_test(tc1, test_cfp1_refused_middle_frame_counts_once);
	tcase_add_test(tc1, test_cfp1_refused_first_frame_counts_once);
	tcase_add_test(tc1, test_cfp1_accepted_packet_counts_no_error);
	suite_add_tcase(s, tc1);
	return s;
}
