#pragma once

#include <csp/csp.h>
#include <csp/csp_interface.h>

#if (CSP_USE_RDP)
#define FIFO_TIMEOUT 100  //! If RDP is enabled, the router needs to awake some times to check timeouts
#else
#define FIFO_TIMEOUT CSP_MAX_TIMEOUT  //! If no RDP, the router can sleep until data arrives
#endif

/**
 * Init FIFO/QOS queues
 * @return CSP_ERR type
 */
void csp_qfifo_init(void);

typedef struct {
	csp_iface_t * iface;
	csp_packet_t * packet;
	uint32_t rx_ms;  //!< when the interface handed the packet over, csp_get_ms() or from an ISR csp_get_ms_isr(): deduplication judges its window on it
} csp_qfifo_t;

/**
 * Read next packet from router input queue
 * @param input pointer to router queue item element
 * @return CSP_ERR type
 */
int csp_qfifo_read(csp_qfifo_t * input);

/**
 * Wake up any task (e.g. router) waiting on messages.
 * For testing.
 */
void csp_qfifo_wake_up(void);
