/**
 * @file    macraw_netif.c
 * @brief   Example: lwIP network interface on a WIZnet chip socket in MACRAW mode.
 *
 * See macraw_netif.h for usage. Notes on the design:
 *  - The socket is opened non-blocking (SF_IO_NONBLOCK): recvfrom() returns
 *    SOCK_BUSY when no frame is waiting and sendto() returns SOCK_BUSY when the
 *    TX buffer has no room, so neither call can stall lwIP.
 *  - linkoutput never returns ERR_WOULDBLOCK and does not report a dropped frame
 *    as an error: lwIP does not retry linkoutput, TCP retransmits on its own.
 *  - Received frames go into one PBUF_RAM pbuf (contiguous payload).
 *  - The RECV interrupt flag is cleared only after the RX buffer was drained and
 *    the buffer is checked again afterwards, so a frame arriving in between is
 *    neither lost nor left without an interrupt.
 */
#include "macraw_netif.h"

#include <string.h>

#include "lwip/opt.h"
#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/snmp.h"
#include "lwip/etharp.h"
#include "netif/ethernet.h"
#if LWIP_IPV6
#include "lwip/ethip6.h"
#endif

#include "wizchip_conf.h"
#include "socket.h"

#if (_WIZCHIP_ != W5100S) && (_WIZCHIP_ != W5500)
#error "macraw_netif: only W5100S and W5500 are supported by this example"
#endif

#if ETH_PAD_SIZE
#error "macraw_netif: ETH_PAD_SIZE must be 0"
#endif

static void macraw_lock(const struct macraw_netif_config *cfg)
{
    if (cfg->lock != NULL) {
        cfg->lock();
    }
}

static void macraw_unlock(const struct macraw_netif_config *cfg)
{
    if (cfg->unlock != NULL) {
        cfg->unlock();
    }
}

/* Caller holds the lock. */
static int8_t macraw_open(const struct macraw_netif_config *cfg)
{
    int8_t ret = socket(cfg->sn, Sn_MR_MACRAW, 0, cfg->sock_flags | SF_IO_NONBLOCK);

    return (ret == (int8_t)cfg->sn) ? 0 : -1;
}

static err_t macraw_linkoutput(struct netif *netif, struct pbuf *p)
{
    const struct macraw_netif_config *cfg = (const struct macraw_netif_config *)netif->state;
    static uint8_t tx_buf[MACRAW_NETIF_MAX_FRAME];
    uint8_t *frame;
    int32_t  ret = SOCK_BUSY;
    uint32_t tries;

    if (p->tot_len > MACRAW_NETIF_MAX_FRAME) {
        LINK_STATS_INC(link.lenerr);
        LINK_STATS_INC(link.drop);
        return ERR_OK;
    }
    if (p->next == NULL) {
        frame = (uint8_t *)p->payload;
    } else {
        /* Called from one lwIP context only, so one static buffer is enough. */
        pbuf_copy_partial(p, tx_buf, p->tot_len, 0);
        frame = tx_buf;
    }

    /* Release the lock between attempts so that the RX side can make progress. */
    for (tries = 0; tries < MACRAW_NETIF_TX_RETRIES; tries++) {
        macraw_lock(cfg);
        ret = sendto(cfg->sn, frame, p->tot_len, NULL, 0);
        macraw_unlock(cfg);
        if (ret != SOCK_BUSY) {
            break;
        }
    }

    if (ret == (int32_t)p->tot_len) {
        MIB2_STATS_NETIF_ADD(netif, ifoutoctets, p->tot_len);
        LINK_STATS_INC(link.xmit);
    } else {
        LWIP_DEBUGF(NETIF_DEBUG, ("macraw_netif: TX dropped, sendto() = %ld\n", (long)ret));
        LINK_STATS_INC(link.drop);
    }
    return ERR_OK;
}

err_t macraw_netif_init(struct netif *netif)
{
    const struct macraw_netif_config *cfg = (const struct macraw_netif_config *)netif->state;
    int8_t ret;

    LWIP_ERROR("macraw_netif: config missing", cfg != NULL, return ERR_ARG);

    netif->name[0]    = 'w';
    netif->name[1]    = 'z';
    netif->output     = etharp_output;
#if LWIP_IPV6
    netif->output_ip6 = ethip6_output;
#endif
    netif->linkoutput = macraw_linkoutput;
    netif->mtu        = MACRAW_NETIF_MAX_FRAME - 14;
    netif->hwaddr_len = ETH_HWADDR_LEN;
    memcpy(netif->hwaddr, cfg->mac, ETH_HWADDR_LEN);
    netif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
#if LWIP_IPV6 && LWIP_IPV6_MLD
    netif->flags     |= NETIF_FLAG_MLD6;
#endif
    MIB2_INIT_NETIF(netif, snmp_ifType_ethernet_csmacd, 100000000);

    macraw_lock(cfg);
    /* The frame must fit into the socket buffers: sendto() would cut it, recvfrom() could not hold it. */
    if ((getSn_TxMAX(cfg->sn) < MACRAW_NETIF_MAX_FRAME) || (getSn_RxMAX(cfg->sn) < MACRAW_NETIF_MAX_FRAME + 2)) {
        macraw_unlock(cfg);
        return ERR_IF;
    }
    setSHAR((uint8_t *)cfg->mac);
    ret = macraw_open(cfg);
    macraw_unlock(cfg);

    return (ret == 0) ? ERR_OK : ERR_IF;
}

int macraw_netif_poll(struct netif *netif)
{
    const struct macraw_netif_config *cfg = (const struct macraw_netif_config *)netif->state;
    static uint8_t drop_buf[64];
    struct pbuf *p;
    int32_t  len;
    uint16_t rest;
    int      frames = 0;

    do {
        for (;;) {
            /* Room for the largest frame; trimmed to the real length below. */
            p = pbuf_alloc(PBUF_RAW, MACRAW_NETIF_MAX_FRAME, PBUF_RAM);

            macraw_lock(cfg);
            if (p != NULL) {
                len = recvfrom(cfg->sn, (uint8_t *)p->payload, MACRAW_NETIF_MAX_FRAME, NULL, NULL);
            } else {
                /* Out of memory: read the frame in small pieces and throw it away. */
                len = recvfrom(cfg->sn, drop_buf, sizeof(drop_buf), NULL, NULL);
                while (len > 0) {
                    rest = 0;
                    getsockopt(cfg->sn, SO_REMAINSIZE, &rest);
                    if (rest == 0) {
                        break;
                    }
                    len = recvfrom(cfg->sn, drop_buf, sizeof(drop_buf), NULL, NULL);
                }
            }
            if (len == SOCKFATAL_PACKLEN) {
                /* recvfrom() closed the socket on a bad length: open it again. */
                macraw_open(cfg);
            }
            macraw_unlock(cfg);

            if (len <= 0) {
                /* SOCK_BUSY: nothing (more) to read; < 0: error, frame lost. */
                if (len < 0) {
                    LWIP_DEBUGF(NETIF_DEBUG, ("macraw_netif: recvfrom() = %ld\n", (long)len));
                    LINK_STATS_INC(link.err);
                }
                if (p != NULL) {
                    pbuf_free(p);
                }
                break;
            }
            if (p == NULL) {
                LINK_STATS_INC(link.memerr);
                LINK_STATS_INC(link.drop);
                continue;
            }

            pbuf_realloc(p, (u16_t)len);
            MIB2_STATS_NETIF_ADD(netif, ifinoctets, p->tot_len);
            LINK_STATS_INC(link.recv);
            frames++;
            if (netif->input(p, netif) != ERR_OK) {
                pbuf_free(p);
            }
        }

        /* Clear RECV only now (write 1 to clear), then look again for a frame that came in meanwhile. */
        macraw_lock(cfg);
        setSn_IR(cfg->sn, Sn_IR_RECV);
        rest = getSn_RX_RSR(cfg->sn);
        macraw_unlock(cfg);
    } while ((rest > 0) && (len == SOCK_BUSY));   /* stop on an error, retry on the next call */

    return frames;
}

void macraw_netif_check_link(struct netif *netif)
{
    const struct macraw_netif_config *cfg = (const struct macraw_netif_config *)netif->state;
    int8_t link;

    macraw_lock(cfg);
    link = wizphy_getphylink();
    macraw_unlock(cfg);

    if ((link == PHY_LINK_ON) && !netif_is_link_up(netif)) {
        netif_set_link_up(netif);
    } else if ((link == PHY_LINK_OFF) && netif_is_link_up(netif)) {
        netif_set_link_down(netif);
    }
}
