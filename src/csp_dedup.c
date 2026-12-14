

#include "csp_dedup.h"

#include <stdlib.h>

#include <csp/csp_crc32.h>
#include <csp/csp_id.h>

_Static_assert((CSP_DEDUP_COUNT > 0) && ((CSP_DEDUP_COUNT & (CSP_DEDUP_COUNT - 1)) == 0),
               "CSP_DEDUP_COUNT must be a power of two, at least 1");

/* Store packet CRCs in a ring, each with the time its packet was received */
static uint32_t csp_dedup_array[CSP_DEDUP_COUNT] = {0};
static uint32_t csp_dedup_timestamp[CSP_DEDUP_COUNT] = {0};
static unsigned int csp_dedup_in = 0;
static unsigned int csp_dedup_used = 0;

/* True when two receive times are at most CSP_DEDUP_WINDOW_MS apart, in either order: the router
 * may take packets out of the order of their stamps (an interface can be preempted between its
 * stamp and its enqueue), and csp_get_ms() wraps */
static bool csp_dedup_in_window(uint32_t a, uint32_t b) {
	int32_t diff = (int32_t)(a - b);
	return (diff >= -CSP_DEDUP_WINDOW_MS) && (diff <= CSP_DEDUP_WINDOW_MS);
}

bool csp_dedup_is_duplicate_at(csp_packet_t * packet, uint32_t rx_ms) {
	/* Calculate CRC32 for packet */
	csp_id_prepend(packet);
	/* Leave out a CRC32 trailer: from a sender whose CRC32 covers the header (CSP 2.1 style),
	 * the trailer is the CRC32 of the hashed header and data, so hashing a packet together
	 * with it cancels half the hash and different packets collide */
	uint32_t length = packet->frame_length;
	if ((packet->id.flags & CSP_FCRC32) && (packet->length >= sizeof(uint32_t))) {
		length -= sizeof(uint32_t);
	}
	uint32_t crc = csp_crc32_memory(packet->frame_begin, length);

	/* Check every stored packet: the window is judged on receive times, which need not be in
	 * ring order */
	for (unsigned int n = 0; n < csp_dedup_used; n++) {
		if ((crc == csp_dedup_array[n]) && csp_dedup_in_window(rx_ms, csp_dedup_timestamp[n])) {
			return true;
		}
	}

	/* If not, insert packet into duplicate list */
	csp_dedup_array[csp_dedup_in] = crc;
	csp_dedup_timestamp[csp_dedup_in] = rx_ms;
	csp_dedup_in = (csp_dedup_in + 1) & (CSP_DEDUP_COUNT - 1);
	if (csp_dedup_used < CSP_DEDUP_COUNT) {
		csp_dedup_used++;
	}

	return false;
}
