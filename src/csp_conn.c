#include "csp/autoconfig.h"

#include "csp_conn.h"

#include <stdlib.h>
#include <stdatomic.h>

#include <csp/arch/csp_queue.h>
#include <csp/arch/csp_time.h>
#include <csp/csp_id.h>
#include <csp/csp_debug.h>
#include <csp/csp_hooks.h>
#include "csp_macro.h"
#include "csp_semaphore.h"
#include "csp_rdp_queue.h"
#include "csp_rdp.h"

/* Connection pool */
static csp_conn_t arr_conn[CSP_CONN_MAX] __noinit;

/* Used by csp_conn_allocate */
static uint8_t csp_conn_last_given = 0;

/* Makes "the connection is still open and still the endpoint of the packet, so enqueue it"
 * in the router atomic with "flush the queue, then set the state to closed" in
 * csp_conn_close() and with csp_close_if_idle(). Without it, the router can find an open
 * connection, lose the CPU, and enqueue the packet after the close: the packet stays in the
 * queue of a closed connection, or reaches the flow that reused the slot.
 * Nothing that runs under this lock blocks or takes the lock again.
 * Take and release it only with conn_lock_take() and conn_lock_release(). */
static csp_mutex_t conn_lock;

/* Lock the connection pool, waiting until locked. With CSP_MAX_TIMEOUT the lock cannot time
 * out on any port, so a failure means misuse (a second lock by the same task, a lock from an
 * ISR, use before csp_init()) or a corrupted lock. Continuing would break the mutual exclusion
 * that this lock exists for, so stop, as csp_buffer_get_always() does when out of buffers. */
static void conn_lock_take(void) {
	if (csp_mutex_lock(&conn_lock, CSP_MAX_TIMEOUT) != CSP_SEMAPHORE_OK) {
		csp_panic("Connection pool lock failed");
		while (1);
	}
}

/* Unlock the connection pool. A failure means that this task did not hold the lock; the lock
 * then stays held, and the next lock would block the router for ever, so stop instead. */
static void conn_lock_release(void) {
	if (csp_mutex_unlock(&conn_lock) != CSP_SEMAPHORE_OK) {
		csp_panic("Connection pool unlock failed");
		while (1);
	}
}

void csp_conn_check_timeouts(void) {
#if (CSP_USE_RDP)
	for (int i = 0; i < CSP_CONN_MAX; i++) {
		if (arr_conn[i].state == CONN_OPEN) {
			if (arr_conn[i].idin.flags & CSP_FRDP) {
				csp_rdp_check_timeouts(&arr_conn[i]);
			}
		}
	}
#endif
}

int csp_conn_enqueue_packet(csp_conn_t * conn, csp_packet_t * packet) {

	if (!conn)
		return CSP_ERR_INVAL;

	if (csp_queue_enqueue(conn->rx_queue, &packet, 0) != CSP_QUEUE_OK) {
		csp_dbg_conn_ovf++;
		return CSP_ERR_NOMEM;
	}

	return CSP_ERR_NONE;
}

void csp_conn_init(void) {

	/* csp_init() calls this, so a second csp_init() initialises the lock again: no task may
	 * hold the lock or use the connection pool then */
	csp_mutex_init(&conn_lock);

	const unsigned int outgoing_ports = csp_id_get_max_port() - CSP_PORT_MAX_BIND;
	if (CSP_CONN_MAX > outgoing_ports) {
		csp_print(CSP_LL_WARN, "More connections (%u) than available outgoing ports (%u)\n",
				  (unsigned)CSP_CONN_MAX, outgoing_ports);
	}

	for (int i = 0; i < CSP_CONN_MAX; i++) {
		csp_conn_t * conn = &arr_conn[i];

		conn->sport_outgoing = CSP_PORT_MAX_BIND + 1 + (i % outgoing_ports);
		conn->state = CONN_CLOSED;
		conn->idin.flags = 0;
		conn->rx_queue = csp_queue_create_static(CSP_CONN_RXQUEUE_LEN, sizeof(csp_packet_t *), conn->rx_queue_static_data, &conn->rx_queue_static);

#if (CSP_USE_RDP)
		csp_rdp_init(conn);
#endif
	}
}

csp_conn_t * csp_conn_find_dport(unsigned int dport) {

	for (int i = 0; i < CSP_CONN_MAX; i++) {
		csp_conn_t * conn = &arr_conn[i];

		/* Connection must match dport */
		if (conn->idin.dport != dport)
			continue;

		/* Connection must be open */
		if (conn->state != CONN_OPEN)
			continue;

		/* Connection must be client */
		if (conn->type != CONN_CLIENT)
			continue;

		/* All conditions found! */
		return conn;
	}

	return NULL;
}

/* True if the connection is the endpoint of a packet with this identifier (state not checked) */
static bool csp_conn_matches(const csp_conn_t * conn, const csp_id_t * id) {

	/* Outgoing connections are uniquely defined by the source port,
	 * So only the incoming destination port must match. This means
	 * that responses to broadcast addresses, are accepted as long
	 * as the incoming port matches the unique source port of the
	 * connection */
	if (conn->type == CONN_CLIENT) {
		return (conn->idin.dport == id->dport);
	}

	/* Incoming connections are uniquely defined by the source and
	 * destination port, as well as the source node. Incoming
	 * connections can never come from a broadcast address */
	return ((conn->idin.dport == id->dport) &&
			(conn->idin.sport == id->sport) &&
			(conn->idin.src == id->src));
}

csp_conn_t * csp_conn_find_existing(csp_id_t * id) {

	for (int i = 0; i < CSP_CONN_MAX; i++) {
		csp_conn_t * conn = &arr_conn[i];

		/* Connection must be open */
		if (conn->state != CONN_OPEN)
			continue;

		if (csp_conn_matches(conn, id)) {
			return conn;
		}
	}

	return NULL;
}

csp_conn_t * csp_conn_find_existing_copy(csp_id_t * id, bool * is_server, uint32_t * opts) {

	conn_lock_take();

	csp_conn_t * conn = csp_conn_find_existing(id);
	if (conn != NULL) {
		*is_server = (conn->type == CONN_SERVER);
		*opts = conn->opts;
	}

	conn_lock_release();

	return conn;
}

int csp_conn_deliver_packet(csp_conn_t * conn, csp_packet_t * packet) {

	int ret;

	if ((conn == NULL) || (packet == NULL))
		return CSP_ERR_INVAL;

	conn_lock_take();

	if ((conn->state != CONN_OPEN) || !csp_conn_matches(conn, &packet->id)) {
		/* Closed (and maybe given to another flow) after csp_conn_find_existing() */
		ret = CSP_ERR_AGAIN;
	} else {
		/* Does not block: the enqueue timeout is 0 */
		ret = csp_conn_enqueue_packet(conn, packet);
	}

	conn_lock_release();

	return ret;
}

static int csp_conn_flush_rx_queue(csp_conn_t * conn) {

	csp_packet_t * packet;

	/* Flush packet queues */
	while (csp_queue_dequeue(conn->rx_queue, &packet, 0) == CSP_QUEUE_OK) {
		if (packet != NULL) {
			csp_buffer_free(packet);
		}
	}

	return CSP_ERR_NONE;
}

csp_conn_t * csp_conn_allocate(csp_conn_type_t type) {

	/* Search for free connection */
	csp_conn_t * conn = NULL;
	int i = csp_conn_last_given;
	for (int j = 0; j < CSP_CONN_MAX; j++) {
		i = (i + 1) % CSP_CONN_MAX;

		int expected = CONN_CLOSED;
		if (atomic_compare_exchange_strong(&arr_conn[i].state, &expected, CONN_OPEN)) {
			conn = &arr_conn[i];
			csp_conn_last_given = i;
			break;
		}
	}

	if (conn == NULL) {
		csp_dbg_conn_out++;
		return NULL;
	}

	conn->timestamp = 0;
	conn->type = type;
	conn->idin.flags = 0;
	conn->idout.flags = 0;
	return conn;
}

csp_conn_t * csp_conn_new(csp_id_t idin, csp_id_t idout, csp_conn_type_t type) {

	/* The slot is open as soon as csp_conn_allocate() takes it, and the router can hold a
	 * stale pointer to it. The lock makes csp_conn_deliver_packet() see the slot either
	 * before it was taken or with its new identifiers and an empty queue. */
	conn_lock_take();

	/* Allocate connection structure */
	csp_conn_t * conn = csp_conn_allocate(type);

	if (conn) {
		csp_id_copy(&conn->idin, &idin);
		csp_id_copy(&conn->idout, &idout);

		/* Outgoing connections always use the pre-defined source port. It is set here,
		 * under the lock, so that the open slot never matches a packet on another port */
		if (type == CONN_CLIENT) {
			conn->idout.sport = conn->sport_outgoing;
			conn->idin.dport = conn->sport_outgoing;
		}

		conn->timestamp = csp_get_ms();

		/* Clear what the previous user of the slot left; the caller sets its own values */
		conn->dest_socket = NULL;
		conn->opts = 0;

		/* Ensure connection queue is empty */
		csp_conn_flush_rx_queue(conn);
	}

	conn_lock_release();

	return conn;
}

int csp_close(csp_conn_t * conn) {
	return csp_conn_close(conn, CSP_RDP_CLOSED_BY_USERSPACE);
}

int csp_conn_close(csp_conn_t * conn, uint8_t closed_by) {
	(void)closed_by; /* Avoid compiler warnings about unused parameter */

	if (conn == NULL) {
		return CSP_ERR_NONE;
	}

	if (conn->state == CONN_CLOSED) {
		csp_dbg_errno = CSP_DBG_ERR_ALREADY_CLOSED;
		return CSP_ERR_NONE;
	}

#if (CSP_USE_RDP)
	/* Ensure RDP knows this connection is closing */
	if ((conn->idin.flags & CSP_FRDP) || (conn->idout.flags & CSP_FRDP)) {
		if (csp_rdp_close(conn, closed_by) == CSP_ERR_AGAIN) {
			return CSP_ERR_NONE;
		}
	}
#endif

	/* No packet can enter the queue between the flush and the state change */
	conn_lock_take();

	/* Ensure connection queue is empty */
	csp_conn_flush_rx_queue(conn);

	/* Reset RDP state */
#if (CSP_USE_RDP)
	if (conn->idin.flags & CSP_FRDP) {
		csp_rdp_queue_flush(conn);
	}
#endif

	/* Set to closed */
	conn->state = CONN_CLOSED;

	conn_lock_release();

	return CSP_ERR_NONE;
}

int csp_close_if_idle(csp_conn_t * conn) {

	if ((conn == NULL) || (conn->state != CONN_OPEN)) {
		return CSP_ERR_NONE;
	}

#if (CSP_USE_RDP)
	/* RDP has its own close procedure: no change for RDP connections */
	if ((conn->idin.flags & CSP_FRDP) || (conn->idout.flags & CSP_FRDP)) {
		return csp_close(conn);
	}
#endif

	int ret = CSP_ERR_NONE;

	conn_lock_take();

	if (conn->state != CONN_OPEN) {
		/* Closed by another task after the check above: nothing to do */
	} else if (csp_queue_size(conn->rx_queue) > 0) {
		/* A packet came after the last read of the caller: keep the connection open */
		ret = CSP_ERR_AGAIN;
	} else {
		/* The queue is empty, so there is nothing to flush */
		conn->state = CONN_CLOSED;
	}

	conn_lock_release();

	return ret;
}

csp_conn_t * csp_connect(uint8_t prio, uint16_t dest, uint8_t dport, uint32_t timeout, uint32_t opts) {
	(void)timeout; /* Avoid compiler warnings about unused parameter */

	/* Force options on all connections */
	opts |= csp_conf.conn_dfl_so;

	/* Generate identifier */
	csp_id_t incoming_id = {0}, outgoing_id = {0};

	/* Use 0 as incoming id (this disables the input filter on destination node)
	 * This means that for this outgoing connection, we accept the answer coming to whatever address
	 * the outgoing interface has. CSP does not support "source address" on outgoing connections
	 * so the outgoing source address will be automatically applied after outgoing routing
	 * selects which interface the packet will leave from */
	incoming_id.dst = 0;
	outgoing_id.src = 0;

	incoming_id.pri = prio;
	outgoing_id.pri = prio;
	incoming_id.src = dest;
	outgoing_id.dst = dest;
	incoming_id.sport = dport;
	outgoing_id.dport = dport;
	incoming_id.flags = 0;
	outgoing_id.flags = 0;

	/* Set connection options */
	if (opts & CSP_O_NOCRC32) {
		opts &= ~CSP_O_CRC32;
	}

	if (opts & CSP_O_RDP) {
#if (CSP_USE_RDP)
		incoming_id.flags |= CSP_FRDP;
		outgoing_id.flags |= CSP_FRDP;
#else
		csp_dbg_errno = CSP_DBG_ERR_UNSUPPORTED;
		return NULL;
#endif
	}

	if (opts & CSP_O_HMAC) {
#if (CSP_USE_HMAC)
		outgoing_id.flags |= CSP_FHMAC;
		incoming_id.flags |= CSP_FHMAC;
#else
		csp_dbg_errno = CSP_DBG_ERR_UNSUPPORTED;
		return NULL;
#endif
	}

	if (opts & CSP_O_CRC32) {
		outgoing_id.flags |= CSP_FCRC32;
		incoming_id.flags |= CSP_FCRC32;
	}

#if CSP_TRACEROUTE
	if (opts & CSP_O_TRACE) {
		outgoing_id.flags |= CSP_FTRACE;
		/* Note: incoming_id does not need FTRACE - we only trace outgoing packets */
	}
#endif

	/* Find a new connection */
	csp_conn_t * conn = csp_conn_new(incoming_id, outgoing_id, CONN_CLIENT);
	if (conn == NULL) {
		return NULL;
	}

	/* csp_conn_new() has set the source port of the outgoing connection and cleared
	 * dest_socket */

	/* Set connection options */
	conn->opts = opts;

#if (CSP_USE_RDP)
	/* Call Transport Layer connect */
	if (outgoing_id.flags & CSP_FRDP) {
		/* If the transport layer has failed to connect
		 * deallocate connection structure again and return NULL */
		if (csp_rdp_connect(conn) != CSP_ERR_NONE) {
			csp_close(conn);
			return NULL;
		}
	}
#endif

	/* We have a successful connection */
	return conn;
}

int csp_conn_dport(const csp_conn_t * conn) {

	return conn->idin.dport;
}

int csp_conn_sport(const csp_conn_t * conn) {

	return conn->idin.sport;
}

int csp_conn_dst(const csp_conn_t * conn) {

	return conn->idin.dst;
}

int csp_conn_src(const csp_conn_t * conn) {

	return conn->idin.src;
}

int csp_conn_flags(const csp_conn_t * conn) {

	return conn->idin.flags;
}

#if (CSP_ENABLE_CSP_PRINT)

void csp_conn_print_table(void) {

	for (unsigned int i = 0; i < CSP_CONN_MAX; i++) {
		__unused csp_conn_t * conn = &arr_conn[i];
		csp_print(CSP_LL_INFO, "[%02u %p] S:%u, %u -> %u, %u -> %u (%u) fl %x\r\n",
				  i, (void *)conn, conn->state, conn->idin.src, conn->idin.dst,
				  conn->idin.dport, conn->idin.sport, conn->sport_outgoing, conn->idin.flags);
#if (CSP_USE_RDP)
		if (conn->idin.flags & CSP_FRDP) {
			csp_print(CSP_LL_INFO, "\tRDP: S:%d (closed by 0x%x), rcv %u, snd %u, win %" PRIu32 "\n",
					  conn->rdp.state, conn->rdp.closed_by, conn->rdp.rcv_cur, conn->rdp.snd_una, conn->rdp.window_size);
		}
#endif
	}
}

#endif

#if (CSP_HAVE_STDIO)
#include <stdio.h> // snprintf
#include <string.h> // memchr, memcpy

int csp_conn_print_table_str(char * str_buf, int str_size) {

	if ((str_buf == NULL) || (str_size <= 0)) {
		return CSP_ERR_INVAL;
	}

	/* Append after the text already in the buffer, which must end within str_size */
	size_t size = (size_t)str_size;
	const char * end = memchr(str_buf, '\0', size);
	if (end == NULL) {
		return CSP_ERR_INVAL;
	}
	size_t used = (size_t)(end - str_buf);

	/* Display up to 10 connections */
	unsigned int start = (CSP_CONN_MAX > 10) ? (CSP_CONN_MAX - 10) : 0;

	for (unsigned int i = start; i < CSP_CONN_MAX; i++) {
		csp_conn_t * conn = &arr_conn[i];
		char buf[100];
		int len = snprintf(buf, sizeof(buf), "[%02u %p] S:%u, %u -> %u, %u -> %u (%u)\n",
						   i, (void *)conn, conn->state, conn->idin.src, conn->idin.dst,
						   conn->idin.dport, conn->idin.sport, conn->sport_outgoing);
		if (len < 0) {
			break;
		}

		/* Copy what fits and keep one byte for the terminator */
		size_t line = ((size_t)len < sizeof(buf)) ? (size_t)len : (sizeof(buf) - 1);
		size_t room = size - 1 - used;
		size_t copy = (line < room) ? line : room;
		memcpy(&str_buf[used], buf, copy);
		used += copy;
		str_buf[used] = '\0';

		if (copy < line) {
			break;
		}
	}

	return CSP_ERR_NONE;
}

#endif

const csp_conn_t * csp_conn_get_array(size_t * size) {
        *size = CSP_CONN_MAX;
        return arr_conn;
}

bool csp_conn_is_active(csp_conn_t *conn) {
	(void)conn; /* Avoid compiler warnings about unused parameter */

#if (CSP_USE_RDP)
	if ((conn->idin.flags & CSP_FRDP) || (conn->idout.flags & CSP_FRDP)) {
		/* This is for sure an RDP connection */
		return csp_rdp_conn_is_active(conn);
	}
#endif

	/* Non RDP connections are always "active" */
	return true;
}
