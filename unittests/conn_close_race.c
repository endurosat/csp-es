#include <check.h>
#include <string.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
#include "../include/csp/csp.h"
#include "../include/csp/csp_iflist.h"
#include "../include/csp/csp_interface.h"
#include "../src/csp_conn.h"
#include "../include/csp/csp_debug.h"
#include "../include/csp/csp_crc32.h"
#include "../include/csp/arch/csp_queue.h"
#include "../src/csp_semaphore.h"
#include "../src/csp_io.h"
#include "../include/csp/interfaces/csp_if_lo.h"
#include "../include/csp/arch/csp_time.h"

START_TEST(test_mutex_lock_unlock)
{
	csp_mutex_t m;
	csp_mutex_init(&m);
	ck_assert_int_eq(csp_mutex_lock(&m, CSP_MAX_TIMEOUT), CSP_SEMAPHORE_OK);
	ck_assert_int_eq(csp_mutex_unlock(&m), CSP_SEMAPHORE_OK);
	ck_assert_int_eq(csp_mutex_lock(&m, 10), CSP_SEMAPHORE_OK);
	ck_assert_int_eq(csp_mutex_unlock(&m), CSP_SEMAPHORE_OK);

#if (CSP_POSIX) || defined(__APPLE__)
	/* The POSIX mutex checks errors: misuse returns an error instead of a deadlock or
	 * undefined behaviour */
	ck_assert_int_eq(csp_mutex_unlock(&m), CSP_SEMAPHORE_ERROR);   /* not locked */
	ck_assert_int_eq(csp_mutex_lock(&m, CSP_MAX_TIMEOUT), CSP_SEMAPHORE_OK);
	ck_assert_int_eq(csp_mutex_lock(&m, CSP_MAX_TIMEOUT), CSP_SEMAPHORE_ERROR);   /* locked twice */
	ck_assert_int_eq(csp_mutex_unlock(&m), CSP_SEMAPHORE_OK);
#endif
}
END_TEST

/* --- Fixture: an interface with address 10 and a server socket on port 12 -- */

#define TEST_ADDR  10
#define TEST_PORT  12

static csp_iface_t iface;
static csp_socket_t sock;

static int dummy_nexthop(csp_iface_t * ifc, uint16_t via, csp_packet_t * packet, int from_me) {
	(void)ifc; (void)via; (void)from_me;
	csp_buffer_free(packet);
	return CSP_ERR_NONE;
}

static void setup(void) {
	csp_init();

	memset(&iface, 0, sizeof(iface));
	iface.name    = "TEST";
	iface.addr    = TEST_ADDR;
	iface.netmask = 8;
	iface.nexthop = dummy_nexthop;
	csp_iflist_add(&iface);

	memset(&sock, 0, sizeof(sock));
	ck_assert_int_eq(csp_bind(&sock, TEST_PORT), CSP_ERR_NONE);
	ck_assert_int_eq(csp_listen(&sock, 10), CSP_ERR_NONE);
}

static void teardown(void) {
	/* The socket queue holds no connection here: every test accepts its connections */
	csp_socket_close(&sock);
	csp_iflist_remove(&iface);
}

/* A packet as a remote node sends it to this node */
static csp_packet_t * make_packet(uint16_t src, uint8_t sport, uint8_t dport, const char * text) {
	csp_packet_t * packet = csp_buffer_get_always();
	memset(&packet->id, 0, sizeof(packet->id));
	packet->id.src = src;
	packet->id.dst = TEST_ADDR;
	packet->id.sport = sport;
	packet->id.dport = dport;
	packet->id.pri = CSP_PRIO_NORM;
	packet->id.flags = 0;
	packet->length = strlen(text);
	memcpy(packet->data, text, packet->length);
	return packet;
}

/* Receive a packet on the interface and route it, with no router thread */
static void inject(uint16_t src, uint8_t sport, uint8_t dport, const char * text) {
	csp_qfifo_write(make_packet(src, sport, dport, text), &iface, NULL);
	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);
}

/* Read a packet, check its text and free it */
static void read_text(csp_conn_t * conn, const char * text) {
	csp_packet_t * packet = csp_read(conn, 0);
	ck_assert_ptr_nonnull(packet);
	ck_assert_int_eq(packet->length, strlen(text));
	ck_assert_mem_eq(packet->data, text, packet->length);
	csp_buffer_free(packet);
}

START_TEST(test_deliver_open_closed_reused)
{
	inject(20, 30, TEST_PORT, "a");
	csp_conn_t * conn = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn);
	read_text(conn, "a");

	/* Open, same identifier: queued */
	csp_packet_t * p = make_packet(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(csp_conn_deliver_packet(conn, p), CSP_ERR_NONE);
	read_text(conn, "b");

	/* Closed: refused, the caller keeps the packet */
	ck_assert_int_eq(csp_close(conn), CSP_ERR_NONE);
	csp_packet_t * p2 = make_packet(20, 30, TEST_PORT, "c");
	ck_assert_int_eq(csp_conn_deliver_packet(conn, p2), CSP_ERR_AGAIN);
	csp_buffer_free(p2);

	/* Reused by a client connection: csp_connect() allocates round-robin */
	csp_conn_t * others[CSP_CONN_MAX];
	int n_others = 0;
	csp_conn_t * reused = NULL;
	for (int i = 0; i < CSP_CONN_MAX; i++) {
		csp_conn_t * c = csp_connect(CSP_PRIO_NORM, 99, 1, 0, 0);
		ck_assert_ptr_nonnull(c);
		if (c == conn) {
			reused = c;
			break;
		}
		others[n_others++] = c;
	}
	ck_assert_msg(reused == conn, "csp_connect() did not reuse the slot of the closed connection");

	csp_packet_t * p3 = make_packet(20, 30, TEST_PORT, "d");
	ck_assert_int_eq(csp_conn_deliver_packet(conn, p3), CSP_ERR_AGAIN);
	csp_buffer_free(p3);
	ck_assert_ptr_null(csp_read(conn, 0));

	csp_close(reused);
	for (int i = 0; i < n_others; i++) {
		csp_close(others[i]);
	}
}
END_TEST

START_TEST(test_deliver_invalid)
{
	ck_assert_int_eq(csp_conn_deliver_packet(NULL, NULL), CSP_ERR_INVAL);
}
END_TEST

START_TEST(test_close_if_idle)
{
	inject(20, 30, TEST_PORT, "a");
	csp_conn_t * conn = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn);
	read_text(conn, "a");

	ck_assert_int_eq(csp_close_if_idle(conn), CSP_ERR_NONE);  /* empty: closed */
	ck_assert_int_eq(csp_close_if_idle(conn), CSP_ERR_NONE);  /* already closed */
	ck_assert_int_eq(csp_close_if_idle(NULL), CSP_ERR_NONE);

	/* The same flow again: the old connection is closed, so a new one is accepted */
	inject(20, 30, TEST_PORT, "a");
	csp_conn_t * conn2 = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn2);
	read_text(conn2, "a");

	/* A packet waits: the connection stays open */
	inject(20, 30, TEST_PORT, "b");
	ck_assert_ptr_null(csp_accept(&sock, 0));
	ck_assert_int_eq(csp_close_if_idle(conn2), CSP_ERR_AGAIN);
	read_text(conn2, "b");
	ck_assert_int_eq(csp_close_if_idle(conn2), CSP_ERR_NONE);
}
END_TEST

START_TEST(test_find_existing_copy)
{
	inject(20, 30, TEST_PORT, "a");
	csp_conn_t * conn = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn);
	read_text(conn, "a");

	/* The identifier of the next packet of the same flow */
	csp_packet_t * packet = make_packet(20, 30, TEST_PORT, "b");

	bool is_server = false;
	uint32_t opts = 0xFFFFFFFF;
	ck_assert_ptr_eq(csp_conn_find_existing_copy(&packet->id, &is_server, &opts), conn);
	ck_assert(is_server);
	ck_assert_uint_eq(opts, sock.opts);

	/* Closed: not found, and the outputs are not set */
	ck_assert_int_eq(csp_close(conn), CSP_ERR_NONE);
	is_server = false;
	opts = 0xFFFFFFFF;
	ck_assert_ptr_null(csp_conn_find_existing_copy(&packet->id, &is_server, &opts));
	ck_assert(!is_server);
	ck_assert_uint_eq(opts, 0xFFFFFFFF);

	csp_buffer_free(packet);
}
END_TEST

START_TEST(test_deliver_queue_full)
{
	inject(20, 30, TEST_PORT, "a");
	csp_conn_t * conn = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn);
	read_text(conn, "a");

	/* Fill the queue of the connection. The pool has fewer buffers than the queue has
	 * places, so fill it with NULL entries, which the flush on close skips */
	csp_packet_t * none = NULL;
	while (csp_queue_enqueue(conn->rx_queue, &none, 0) == CSP_QUEUE_OK) {
	}

	uint8_t ovf = csp_dbg_conn_ovf;
	csp_packet_t * p = make_packet(20, 30, TEST_PORT, "x");
	ck_assert_int_eq(csp_conn_deliver_packet(conn, p), CSP_ERR_NOMEM);
	ck_assert_int_eq(csp_dbg_conn_ovf, (uint8_t)(ovf + 1));
	csp_buffer_free(p);

	csp_close(conn);
}
END_TEST

START_TEST(test_new_client_port)
{
	/* Right after csp_connect() the client slot has its own port, never port 0 */
	csp_conn_t * conn = csp_connect(CSP_PRIO_NORM, 99, 1, 0, 0);
	ck_assert_ptr_nonnull(conn);
	ck_assert_int_ne(csp_conn_dport(conn), 0);

	csp_packet_t * p = make_packet(99, 1, 0, "z");
	ck_assert_ptr_null(csp_conn_find_existing(&p->id));
	ck_assert_int_eq(csp_conn_deliver_packet(conn, p), CSP_ERR_AGAIN);
	csp_buffer_free(p);
	ck_assert_ptr_null(csp_read(conn, 0));

	csp_close(conn);

	/* Free slots with the socket and the options of a previous user, as a server connection
	 * that the router closed before accept leaves them */
	size_t size;
	csp_conn_t * arr = (csp_conn_t *)csp_conn_get_array(&size);
	for (size_t i = 0; i < size; i++) {
		if (arr[i].state == CONN_CLOSED) {
			arr[i].dest_socket = &sock;
			arr[i].opts = CSP_SO_CRC32REQ;
		}
	}

	/* The port is set inside csp_conn_new(), under the pool lock, not later by the caller.
	 * The socket and the options of the previous user are cleared there too */
	csp_id_t idin = {0}, idout = {0};
	csp_conn_t * conn2 = csp_conn_new(idin, idout, CONN_CLIENT);
	ck_assert_ptr_nonnull(conn2);
	ck_assert_int_ne(csp_conn_dport(conn2), 0);
	ck_assert_int_eq(conn2->idout.sport, csp_conn_dport(conn2));
	ck_assert_ptr_null(conn2->dest_socket);
	ck_assert_int_eq(conn2->opts, 0);
	csp_close(conn2);

	for (size_t i = 0; i < size; i++) {
		arr[i].dest_socket = NULL;
		arr[i].opts = 0;
	}
}
END_TEST

/* --- Router: the connection closes between the lookup and the delivery ----- */

/* What the hook does, set by each test; NULL: nothing */
static void (*hook_action)(csp_conn_t *, csp_packet_t *);
static int hook_calls;

/* Connections that a hook action opened and that the test closes */
static csp_conn_t * hook_conns[CSP_CONN_MAX];
static int n_hook_conns;
static uint8_t hook_conn_out;

/* Overrides the empty default in the router */
void csp_route_conn_found_hook(csp_conn_t * conn, csp_packet_t * packet) {
	if (hook_action != NULL) {
		hook_calls++;
		hook_action(conn, packet);
	}
}

static void router_setup(void) {
	setup();
	hook_action = NULL;
	hook_calls = 0;
	n_hook_conns = 0;
}

static void router_teardown(void) {
	hook_action = NULL;
	teardown();
}

static void close_conn(csp_conn_t * conn, csp_packet_t * packet) {
	(void)packet;
	csp_close(conn);
}

static void close_conn_if_idle(csp_conn_t * conn, csp_packet_t * packet) {
	(void)packet;
	ck_assert_int_eq(csp_close_if_idle(conn), CSP_ERR_NONE);
}

/* Close the connection, then let a client connection take its slot */
static void close_and_reuse(csp_conn_t * conn, csp_packet_t * packet) {
	(void)packet;
	csp_close(conn);
	for (int i = 0; i < CSP_CONN_MAX; i++) {
		csp_conn_t * c = csp_connect(CSP_PRIO_NORM, 99, 1, 0, 0);
		ck_assert_ptr_nonnull(c);
		if (c == conn) {
			hook_conns[n_hook_conns++] = c;
			return;
		}
		csp_close(c);
	}
	ck_abort_msg("csp_connect() did not reuse the slot of the closed connection");
}

/* Close the connection, then take every free slot */
static void close_and_exhaust(csp_conn_t * conn, csp_packet_t * packet) {
	(void)packet;
	csp_close(conn);
	csp_conn_t * c;
	while ((c = csp_connect(CSP_PRIO_NORM, 99, 1, 0, 0)) != NULL) {
		ck_assert_int_lt(n_hook_conns, CSP_CONN_MAX);
		hook_conns[n_hook_conns++] = c;
	}
	hook_conn_out = csp_dbg_conn_out;
}

/* The first packet of a client opens a connection; the test accepts it and reads it */
static csp_conn_t * open_flow(void) {
	inject(20, 30, TEST_PORT, "a");
	csp_conn_t * conn = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn);
	read_text(conn, "a");
	return conn;
}

/* The socket gets the second packet in a new connection */
static void expect_reopened(uint8_t reopen) {
	csp_conn_t * conn2 = csp_accept(&sock, 0);
	ck_assert_ptr_nonnull(conn2);
	read_text(conn2, "b");
	ck_assert_int_eq(csp_dbg_conn_reopen, (uint8_t)(reopen + 1));
	ck_assert_int_eq(csp_close(conn2), CSP_ERR_NONE);
}

START_TEST(test_reopen_after_close)
{
	(void)open_flow();
	uint8_t reopen = csp_dbg_conn_reopen;

	hook_action = close_conn;
	inject(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(hook_calls, 1);

	expect_reopened(reopen);
}
END_TEST

START_TEST(test_reopen_after_close_if_idle)
{
	(void)open_flow();
	uint8_t reopen = csp_dbg_conn_reopen;

	hook_action = close_conn_if_idle;
	inject(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(hook_calls, 1);

	expect_reopened(reopen);
}
END_TEST

START_TEST(test_reopen_after_slot_reuse)
{
	csp_conn_t * conn1 = open_flow();
	uint8_t reopen = csp_dbg_conn_reopen;

	hook_action = close_and_reuse;
	inject(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(hook_calls, 1);
	ck_assert_int_eq(n_hook_conns, 1);
	ck_assert_ptr_eq(hook_conns[0], conn1);

	/* The packet did not go to the client connection that now holds the slot */
	csp_packet_t * stray = csp_read(hook_conns[0], 0);
	if (stray != NULL) {
		csp_buffer_free(stray);
	}
	csp_close(hook_conns[0]);
	ck_assert_ptr_null(stray);

	expect_reopened(reopen);
}
END_TEST

START_TEST(test_reopen_checks_with_socket_options)
{
	/* A server socket that requires CRC32 */
	csp_socket_t crc_sock;
	memset(&crc_sock, 0, sizeof(crc_sock));
	crc_sock.opts = CSP_SO_CRC32REQ;
	ck_assert_int_eq(csp_bind(&crc_sock, TEST_PORT + 2), CSP_ERR_NONE);
	ck_assert_int_eq(csp_listen(&crc_sock, 10), CSP_ERR_NONE);

	/* The first packet carries CRC32 and opens a server connection */
	csp_packet_t * first = make_packet(20, 30, TEST_PORT + 2, "a");
	ck_assert_int_eq(csp_crc32_append(first), CSP_ERR_NONE);
	first->id.flags |= CSP_FCRC32;
	csp_qfifo_write(first, &iface, NULL);
	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);
	csp_conn_t * conn = csp_accept(&crc_sock, 0);
	ck_assert_ptr_nonnull(conn);
	read_text(conn, "a");

	uint8_t reopen = csp_dbg_conn_reopen;
	uint32_t rx_error = iface.rx_error;
	int remaining = csp_buffer_remaining();

	/* The second packet has no CRC32. While the router holds the connection, it closes and
	 * a client connection with other options takes its slot: the router must check the
	 * packet with the options of the connection it found, and drop it */
	hook_action = close_and_reuse;
	inject(20, 30, TEST_PORT + 2, "b");

	csp_conn_t * accepted = csp_accept(&crc_sock, 0);
	if (accepted != NULL) {
		csp_close(accepted);
	}
	for (int i = 0; i < n_hook_conns; i++) {
		csp_close(hook_conns[i]);
	}
	csp_socket_close(&crc_sock);

	ck_assert_int_eq(hook_calls, 1);
	ck_assert_ptr_null(accepted);
	ck_assert_int_eq(iface.rx_error, rx_error + 1);
	ck_assert_int_eq(csp_dbg_conn_reopen, reopen);
	ck_assert_int_eq(csp_buffer_remaining(), remaining);
}
END_TEST

/* A packet that the router checked with the options of the closed connection goes to the
 * socket in a new connection only if it meets the socket's requirements */
START_TEST(test_reopen_requires_socket_options)
{
	(void)open_flow();
	uint8_t reopen = csp_dbg_conn_reopen;
	int remaining = csp_buffer_remaining();

	/* The socket now requires CRC32; the connection was made without that requirement */
	sock.opts |= CSP_SO_CRC32REQ;

	/* Without CRC32: dropped, not given to the socket */
	hook_action = close_conn;
	inject(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(hook_calls, 1);
	ck_assert_ptr_null(csp_accept(&sock, 0));
	ck_assert_int_eq(csp_dbg_conn_reopen, reopen);
	ck_assert_int_eq(csp_buffer_remaining(), remaining);

	/* With CRC32: a new connection, as for a packet after the close */
	hook_action = NULL;
	sock.opts &= ~CSP_SO_CRC32REQ;
	(void)open_flow();
	sock.opts |= CSP_SO_CRC32REQ;
	hook_action = close_conn;
	csp_packet_t * packet = make_packet(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(csp_crc32_append(packet), CSP_ERR_NONE);
	packet->id.flags |= CSP_FCRC32;
	csp_qfifo_write(packet, &iface, NULL);
	ck_assert_int_eq(csp_route_work(), CSP_ERR_NONE);
	ck_assert_int_eq(hook_calls, 2);

	expect_reopened(reopen);
}
END_TEST

START_TEST(test_reopen_pool_exhausted)
{
	(void)open_flow();
	uint8_t reopen = csp_dbg_conn_reopen;
	int remaining = csp_buffer_remaining();

	hook_action = close_and_exhaust;
	inject(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(hook_calls, 1);
	ck_assert_int_eq(n_hook_conns, CSP_CONN_MAX);

	csp_conn_t * conn2 = csp_accept(&sock, 0);
	uint8_t conn_out = csp_dbg_conn_out;
	for (int i = 0; i < n_hook_conns; i++) {
		csp_close(hook_conns[i]);
	}
	if (conn2 != NULL) {
		csp_close(conn2);
	}

	ck_assert_ptr_null(conn2);
	ck_assert_int_eq(conn_out, (uint8_t)(hook_conn_out + 1));
	ck_assert_int_eq(csp_dbg_conn_reopen, reopen);
	ck_assert_int_eq(csp_buffer_remaining(), remaining);
}
END_TEST

START_TEST(test_late_reply_to_closed_client_is_dropped)
{
	csp_conn_t * c = csp_connect(CSP_PRIO_NORM, 20, 40, 0, 0);
	ck_assert_ptr_nonnull(c);
	uint8_t reopen = csp_dbg_conn_reopen;
	int remaining = csp_buffer_remaining();

	/* A reply from port 40 of node 20 to the local port of the client connection
	 * (csp_conn_dport(): the port the client sends from) */
	hook_action = close_conn;
	inject(20, 40, (uint8_t)csp_conn_dport(c), "b");
	ck_assert_int_eq(hook_calls, 1);

	ck_assert_ptr_null(csp_accept(&sock, 0));
	ck_assert_int_eq(csp_dbg_conn_reopen, reopen);
	ck_assert_int_eq(csp_buffer_remaining(), remaining);
}
END_TEST

START_TEST(test_late_reply_to_closed_client_skips_any_socket)
{
	/* A CSP_ANY socket that requires CRC32 serves every unbound port */
	csp_socket_t any_sock;
	memset(&any_sock, 0, sizeof(any_sock));
	any_sock.opts = CSP_SO_CRC32REQ;
	ck_assert_int_eq(csp_bind(&any_sock, CSP_ANY), CSP_ERR_NONE);
	ck_assert_int_eq(csp_listen(&any_sock, 10), CSP_ERR_NONE);

	/* Client ports lie above CSP_PORT_MAX_BIND, where no socket is looked up. Give the
	 * client connection a bindable, unbound port so that the CSP_ANY socket serves the port
	 * of the reply: the router must still not give the reply to that socket */
	csp_conn_t * c = csp_connect(CSP_PRIO_NORM, 20, 40, 0, 0);
	ck_assert_ptr_nonnull(c);
	c->idin.dport = TEST_PORT + 1;
	c->idout.sport = TEST_PORT + 1;
	uint8_t reopen = csp_dbg_conn_reopen;
	int remaining = csp_buffer_remaining();

	/* No CRC32 in the reply: the client's options accept it, the socket's do not */
	hook_action = close_conn;
	inject(20, 40, TEST_PORT + 1, "b");

	csp_conn_t * accepted = csp_accept(&any_sock, 0);
	if (accepted != NULL) {
		csp_close(accepted);
	}
	csp_socket_close(&any_sock);

	ck_assert_int_eq(hook_calls, 1);
	ck_assert_ptr_null(accepted);
	ck_assert_int_eq(csp_dbg_conn_reopen, reopen);
	ck_assert_int_eq(csp_buffer_remaining(), remaining);
}
END_TEST

/* Close the connection, then fill the accept queue of the socket */
static void close_and_fill_accept_queue(csp_conn_t * conn, csp_packet_t * packet) {
	(void)packet;
	csp_close(conn);
	csp_conn_t * none = NULL;
	while (csp_queue_enqueue(sock.rx_queue, &none, 0) == CSP_QUEUE_OK) {
	}
}

START_TEST(test_reopen_accept_queue_full)
{
	(void)open_flow();
	uint8_t reopen = csp_dbg_conn_reopen;
	uint8_t ovf = csp_dbg_conn_ovf;
	int remaining = csp_buffer_remaining();

	hook_action = close_and_fill_accept_queue;
	inject(20, 30, TEST_PORT, "b");
	ck_assert_int_eq(hook_calls, 1);

	/* Only the NULL entries are in the accept queue */
	csp_conn_t * entry;
	int n_conns = 0;
	while (csp_queue_dequeue(sock.rx_queue, &entry, 0) == CSP_QUEUE_OK) {
		if (entry != NULL) {
			n_conns++;
			csp_close(entry);
		}
	}

	ck_assert_int_eq(n_conns, 0);
	ck_assert_int_eq(csp_dbg_conn_ovf, (uint8_t)(ovf + 1));
	ck_assert_int_eq(csp_dbg_conn_reopen, reopen);
	ck_assert_int_eq(csp_buffer_remaining(), remaining);
}
END_TEST

#if (CSP_USE_RDP)

/* --- RDP: the handshake and the close procedure with the pool lock --------- */

#define RDP_PORT              13
#define RDP_CONN_TIMEOUT_MS   1000
#define RDP_CLOSE_WAIT_MAX_MS (3 * RDP_CONN_TIMEOUT_MS)

static csp_socket_t rdp_sock;
static pthread_t router_thread;
static atomic_bool router_stop;
static unsigned int rdp_dfl_opt[6];
static int rdp_buffers;

/* The router: RDP needs it for the handshake, the ACKs and the timeouts */
static void * router_main(void * arg) {
	(void)arg;
	while (!atomic_load(&router_stop)) {
		(void)csp_route_work();  /* returns after at most FIFO_TIMEOUT when idle */
	}
	return NULL;
}

static int open_conns(void) {
	size_t size;
	const csp_conn_t * arr = csp_conn_get_array(&size);
	int n = 0;
	for (size_t i = 0; i < size; i++) {
		if (arr[i].state == CONN_OPEN) {
			n++;
		}
	}
	return n;
}

static void rdp_setup(void) {
	csp_init();
	rdp_buffers = csp_buffer_remaining();

	csp_rdp_get_opt(&rdp_dfl_opt[0], &rdp_dfl_opt[1], &rdp_dfl_opt[2],
					&rdp_dfl_opt[3], &rdp_dfl_opt[4], &rdp_dfl_opt[5]);
	/* Window 4, connection timeout 1 s, packet timeout 200 ms, no delayed ACKs.
	 * Without delayed ACKs the last two values are not used; keep them short anyway */
	csp_rdp_set_opt(4, RDP_CONN_TIMEOUT_MS, 200, 0, 50, 1);

	memset(&rdp_sock, 0, sizeof(rdp_sock));
	rdp_sock.opts = CSP_SO_RDPREQ;
	ck_assert_int_eq(csp_bind(&rdp_sock, RDP_PORT), CSP_ERR_NONE);
	ck_assert_int_eq(csp_listen(&rdp_sock, 10), CSP_ERR_NONE);

	atomic_store(&router_stop, false);
	ck_assert_int_eq(pthread_create(&router_thread, NULL, router_main, NULL), 0);
}

static void rdp_teardown(void) {
	/* Closed RDP connections stay in CLOSE-WAIT for the connection timeout; the router
	 * closes them. Wait for that, so that no connection outlives the test */
	uint32_t start = csp_get_ms();
	while ((open_conns() > 0) && ((csp_get_ms() - start) < RDP_CLOSE_WAIT_MAX_MS)) {
		usleep(10 * 1000);
	}
	int still_open = open_conns();

	atomic_store(&router_stop, true);
	pthread_join(router_thread, NULL);  /* at most FIFO_TIMEOUT */

	csp_socket_close(&rdp_sock);
	csp_rdp_set_opt(rdp_dfl_opt[0], rdp_dfl_opt[1], rdp_dfl_opt[2],
					rdp_dfl_opt[3], rdp_dfl_opt[4], rdp_dfl_opt[5]);

	ck_assert_int_eq(still_open, 0);
	ck_assert_int_eq(csp_buffer_remaining(), rdp_buffers);
}

static void rdp_send_text(csp_conn_t * conn, const char * text) {
	csp_packet_t * packet = csp_buffer_get(0);
	ck_assert_ptr_nonnull(packet);
	packet->length = strlen(text);
	memcpy(packet->data, text, packet->length);
	csp_send(conn, packet);
}

static void rdp_read_text(csp_conn_t * conn, const char * text) {
	csp_packet_t * packet = csp_read(conn, 1000);
	ck_assert_ptr_nonnull(packet);
	ck_assert_int_eq(packet->length, strlen(text));
	ck_assert_mem_eq(packet->data, text, packet->length);
	csp_buffer_free(packet);
}

/* Connect to this node over the loopback interface and send a packet each way */
static void rdp_round_trip(csp_conn_t ** client, csp_conn_t ** server) {
	*client = csp_connect(CSP_PRIO_NORM, csp_if_lo.addr, RDP_PORT, 1000, CSP_O_RDP);
	ck_assert_ptr_nonnull(*client);

	*server = csp_accept(&rdp_sock, 1000);
	ck_assert_ptr_nonnull(*server);
	ck_assert(csp_conn_flags(*server) & CSP_FRDP);

	rdp_send_text(*client, "ping");
	rdp_read_text(*server, "ping");
	rdp_send_text(*server, "pong");
	rdp_read_text(*client, "pong");
}

START_TEST(test_rdp_round_trip)
{
	csp_conn_t * client;
	csp_conn_t * server;
	rdp_round_trip(&client, &server);

	ck_assert_int_eq(csp_close(server), CSP_ERR_NONE);
	ck_assert_int_eq(csp_close(client), CSP_ERR_NONE);
}
END_TEST

START_TEST(test_rdp_close_if_idle_closes)
{
	csp_conn_t * client;
	csp_conn_t * server;
	rdp_round_trip(&client, &server);

	/* Like csp_close(): RDP sends a reset. The router may already have the reply of the
	 * client, so the server side is in CLOSE-WAIT or closed */
	ck_assert_int_eq(csp_close_if_idle(server), CSP_ERR_NONE);
	ck_assert_int_ne(server->rdp.state, RDP_OPEN);

	/* The reset wakes the client with no data, before the connection timeout */
	uint32_t start = csp_get_ms();
	ck_assert_ptr_null(csp_read(client, 1000));
	ck_assert_uint_lt(csp_get_ms() - start, RDP_CONN_TIMEOUT_MS);
	ck_assert_int_ne(client->rdp.state, RDP_OPEN);

	ck_assert_int_eq(csp_close(client), CSP_ERR_NONE);
}
END_TEST

#endif  /* CSP_USE_RDP */

Suite * conn_close_race_suite(void)
{
	Suite *s;
	TCase *tc_mutex;
	TCase *tc_pool;
	TCase *tc_router;

	s = suite_create("Connection close race");

	tc_mutex = tcase_create("mutex");
	tcase_add_test(tc_mutex, test_mutex_lock_unlock);
	suite_add_tcase(s, tc_mutex);

	tc_pool = tcase_create("pool");
	tcase_add_checked_fixture(tc_pool, setup, teardown);
	tcase_add_test(tc_pool, test_deliver_open_closed_reused);
	tcase_add_test(tc_pool, test_deliver_invalid);
	tcase_add_test(tc_pool, test_close_if_idle);
	tcase_add_test(tc_pool, test_find_existing_copy);
	tcase_add_test(tc_pool, test_deliver_queue_full);
	tcase_add_test(tc_pool, test_new_client_port);
	suite_add_tcase(s, tc_pool);

	tc_router = tcase_create("router");
	tcase_add_checked_fixture(tc_router, router_setup, router_teardown);
	tcase_add_test(tc_router, test_reopen_after_close);
	tcase_add_test(tc_router, test_reopen_after_close_if_idle);
	tcase_add_test(tc_router, test_reopen_after_slot_reuse);
	tcase_add_test(tc_router, test_reopen_checks_with_socket_options);
	tcase_add_test(tc_router, test_reopen_requires_socket_options);
	tcase_add_test(tc_router, test_reopen_pool_exhausted);
	tcase_add_test(tc_router, test_reopen_accept_queue_full);
	tcase_add_test(tc_router, test_late_reply_to_closed_client_is_dropped);
	tcase_add_test(tc_router, test_late_reply_to_closed_client_skips_any_socket);
	suite_add_tcase(s, tc_router);

#if (CSP_USE_RDP)
	/* Runs a router thread; the fixture stops it, so it ends with the tcase */
	TCase *tc_rdp = tcase_create("rdp");
	tcase_add_checked_fixture(tc_rdp, rdp_setup, rdp_teardown);
	tcase_set_timeout(tc_rdp, 10);
	tcase_add_test(tc_rdp, test_rdp_round_trip);
	tcase_add_test(tc_rdp, test_rdp_close_if_idle_closes);
	suite_add_tcase(s, tc_rdp);
#endif

	return s;
}
