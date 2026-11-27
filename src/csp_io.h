#pragma once

#include <csp/csp.h>

/**
 *
 * @param packet packet to send - this may not be freed if error code is returned
 * @param from_me 1 if from me, 0 if routed message
 * @return #CSP_ERR_NONE on success, otherwise an error code.
 *
 */
void csp_send_direct(csp_id_t* idout, csp_packet_t * packet, csp_iface_t * routed_from);
void csp_send_direct_iface(const csp_id_t* idout, csp_packet_t * packet, csp_iface_t * iface, uint16_t via, int from_me);

/**
 * Called by the router after it found the existing connection of an incoming packet and
 * copied the connection's type and options, before the security check and the delivery of
 * the packet: the window in which another task can close the connection. For host tests
 * only: a test overrides it to close the connection at exactly this moment. The default does
 * nothing; production code must not override it.
 * @param[in] conn the connection the router found
 * @param[in] packet the packet; the hook must not free it
 */
void csp_route_conn_found_hook(csp_conn_t * conn, csp_packet_t * packet);
