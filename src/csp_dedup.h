#pragma once

#include <csp/csp_types.h>

/* Check the last CSP_DEDUP_COUNT stored packets for duplicates. Only a packet judged new is stored
 * (a dropped copy takes no slot), and a copy is found only while its original is still stored, so
 * the ring must be larger than the number of new packets stored between an original and its copy:
 * peak packet rate x delay between the links (at most CSP_DEDUP_WINDOW_MS), and the packets a
 * receiver passes on from one link before the other's. Set by the build (csp/autoconfig.h: CMake CSP_DEDUP_COUNT, meson dedup_count, waf
 * --with-dedup-count). Must be a power of two. */
#ifndef CSP_DEDUP_COUNT
#define CSP_DEDUP_COUNT 16
#endif

/* A packet is a duplicate of a stored one whose receive time is at most CSP_DEDUP_WINDOW_MS from its own, earlier or later */
#define CSP_DEDUP_WINDOW_MS 100

/**
 * Check for a duplicate packet, judged on the time it was received
 * @param packet pointer to packet
 * @param rx_ms time the interface handed the packet to the router, csp_get_ms() or from an ISR
 *              csp_get_ms_isr() (csp_qfifo_t.rx_ms)
 * @return false if not a duplicate, true if duplicate
 */
bool csp_dedup_is_duplicate_at(csp_packet_t * packet, uint32_t rx_ms);
