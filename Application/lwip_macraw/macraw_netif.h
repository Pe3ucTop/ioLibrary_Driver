/**
 * @file    macraw_netif.h
 * @brief   Example: lwIP network interface on a WIZnet chip socket in MACRAW mode.
 *
 * The chip only moves Ethernet frames; ARP, IP, TCP, UDP, DHCP, ... run in lwIP.
 * The example uses nothing but the ioLibrary socket API (socket(), recvfrom(),
 * sendto()) and a few register macros, so it does not depend on an MCU HAL or an
 * RTOS:
 *  - SPI access goes through the callbacks registered with reg_wizchip_spi_cbfunc()
 *    (and reg_wizchip_cs_cbfunc(), reg_wizchip_cris_cbfunc()), as for any other
 *    ioLibrary user.
 *  - If more than one thread uses the chip, set lock()/unlock() in the config. They
 *    are held around every socket operation of this driver.
 *
 * Supported chips: W5100S, W5500 (the W5x00 form of recvfrom()/sendto()).
 *
 * Usage:
 * @code
 *   static struct macraw_netif_config cfg = {
 *       .sn = 0,
 *       .mac = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 },   // locally administered example
 *       .sock_flags = SF_ETHER_OWN,           // MAC filter: own, broadcast, multicast
 *   };
 *   static struct netif nif;
 *
 *   // wizchip_init() / buffer sizes first: the MACRAW socket needs a TX and RX
 *   // buffer of at least 2 KB.
 *   netif_add(&nif, &ip, &mask, &gw, &cfg, macraw_netif_init, netif_input);
 *   netif_set_default(&nif);
 *   netif_set_up(&nif);
 *
 *   for (;;) {                                // NO_SYS=1 main loop
 *       macraw_netif_poll(&nif);              // or only when the INTn pin is low
 *       macraw_netif_check_link(&nif);        // e.g. every 500 ms
 *       sys_check_timeouts();
 *   }
 * @endcode
 * With an RTOS pass tcpip_input to netif_add() and call macraw_netif_poll() from
 * one thread of your own; lwIP calls the transmit function from tcpip_thread.
 */
#ifndef _MACRAW_NETIF_H_
#define _MACRAW_NETIF_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "lwip/err.h"
#include "lwip/netif.h"

/** Largest Ethernet frame handled (no VLAN tag, no FCS); same limit as recvfrom(). */
#ifndef MACRAW_NETIF_MAX_FRAME
#define MACRAW_NETIF_MAX_FRAME      1514
#endif

/** Attempts to find room in the socket TX buffer before a frame is dropped. */
#ifndef MACRAW_NETIF_TX_RETRIES
#define MACRAW_NETIF_TX_RETRIES     1000
#endif

/** Configuration, passed as the 'state' argument of netif_add(). Must stay valid. */
struct macraw_netif_config {
    uint8_t sn;               /**< Socket number. MACRAW is only available on socket 0. */
    uint8_t mac[6];           /**< MAC address; also written to the chip (SHAR). */
    uint8_t sock_flags;       /**< Sn_MR flags for socket(): SF_ETHER_OWN, SF_BROAD_BLOCK, ... 0 = promiscuous. */
    void  (*lock)(void);      /**< Optional, may be NULL: exclusive access to the chip. */
    void  (*unlock)(void);    /**< Optional, may be NULL. */
};

/** netif init callback for netif_add(). Opens the MACRAW socket. */
err_t macraw_netif_init(struct netif *netif);

/**
 * Pass all frames waiting in the chip to netif->input(), then clear the socket's
 * RECV interrupt flag. Returns the number of frames passed on.
 */
int macraw_netif_poll(struct netif *netif);

/** Read the PHY link state and update the netif link flag on a change. */
void macraw_netif_check_link(struct netif *netif);

#ifdef __cplusplus
}
#endif

#endif /* _MACRAW_NETIF_H_ */
