#include "lans.h"

#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <time.h>

#include <ev.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int
socket_multicast (uint32_t n_mcast_addr, uint16_t n_mcast_port)
{
    int fd = socket (AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, IPPROTO_UDP);
    if (fd < 0)
        return fd;

    int yep = 1;
    if (setsockopt (fd, SOL_SOCKET, SO_REUSEADDR, &yep, sizeof yep) < 0)
        goto cleanup;

    int loop_mcast = 0;
    if (setsockopt (fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop_mcast, sizeof loop_mcast) < 0)
        goto cleanup;

    struct sockaddr_in bind_addr = { 0 };
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = n_mcast_port;
    bind_addr.sin_addr.s_addr = INADDR_ANY;

    if (bind (fd, (struct sockaddr *) &bind_addr, sizeof bind_addr) < 0)
        goto cleanup;

    struct ip_mreq mcast_req = { 0 };
    mcast_req.imr_multiaddr.s_addr = n_mcast_addr;
    mcast_req.imr_interface.s_addr = htonl (INADDR_ANY);

    if (setsockopt (fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mcast_req, sizeof mcast_req) < 0)
        goto cleanup;

    return fd;

cleanup:
    {
        int save_errno = errno; 
        close (fd);             
        errno = save_errno;     
    }
    return -1;
}

enum
{
    LANS_PACKET_DISCOVER,   // data: nothing.
    LANS_PACKET_ALIVE,      // data: non-null-terminated nickname, max. 31 bytes length.
};

#define LANS_MAX_PAYLOAD_SIZE (1<<8)
struct __attribute__((packed)) lans_header
{
    uint32_t magic;
    uint8_t packet_kind;
};

enum lans_state
{
    LANS_STATE_INITIAL,
    LANS_STATE_SUSTAIN,
};

struct lans_module
{
    struct lans_config cfg;
    struct sockaddr_in mcast_addr;
    
    enum lans_state state;
    int discoveryfd;

    struct ev_loop *loop;
    struct ev_io discovery_watcher;
    struct ev_timer announce_watcher;

    struct lans_peer *peers;
};

static struct lans_peer*
lans_peer_new (struct sockaddr_in *addr, char *nickname)
{
    struct lans_peer *peer = calloc (1, sizeof *peer);
    strncpy (peer->nickname, nickname, sizeof (peer->nickname) - 1);
    memcpy (&peer->address, addr, sizeof *addr);
    peer->last_seen = time (NULL);
    return peer;
}

static void
lans_peer_upsert (
    struct lans_module *l,
    struct sockaddr_in *addr,
    char *nickname
) {
    struct lans_peer *current = l->peers;
    struct lans_peer *last = NULL;

    while (current)
    {
        if (memcmp (&current->address, addr, sizeof *addr) == 0)
        {
            current->last_seen = time (NULL);
            strncpy (current->nickname, nickname, sizeof (current->nickname) - 1);
            return; 
        }
        last = current;
        current = current->next;
    }

    struct lans_peer *peer = lans_peer_new (addr, nickname);
    if (!last)
        l->peers = peer;
    else
        last->next = peer;
}

static void
lans_peer_cleanup (struct lans_module *l)
{
    struct lans_peer *current = l->peers;
    if (!current) return;
    time_t now = time (NULL);
    
    while (current->next)
    {
        struct lans_peer *next = current->next;

        if (now - next->last_seen > l->cfg.peer_lifetime)
        {
            struct lans_peer *new_next = next->next;
            current->next = new_next;
            free (next);
        }
        else
        {
            current = next;
        }
    }

    if (now - l->peers->last_seen > l->cfg.peer_lifetime)
    {
        current = l->peers;
        l->peers = l->peers->next;
        free (current);
    }
}

static int
recv_lans_msg (
    struct lans_module *l,
    struct sockaddr_in *from,
    struct lans_header *header,
    uint8_t *data, 
    size_t *data_len
) {
    struct iovec iov[2];

    iov[0].iov_base = header;
    iov[0].iov_len = sizeof *header;

    iov[1].iov_base = data;
    iov[1].iov_len = LANS_MAX_PAYLOAD_SIZE;

    struct msghdr msg = { 0 };
    msg.msg_name = from;
    msg.msg_namelen = sizeof *from;
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;

    ssize_t n = recvmsg (l->discoveryfd, &msg, 0);
    if (n < 0) return -1;
    if (n < sizeof *header) return -1;
    if (ntohl (header->magic) != 0x4C414E53) return -1;

    *data_len = n - sizeof *header;

    return 0;
}

static int
send_lans_msg (
    struct lans_module *l,
    struct sockaddr_in *to,
    struct lans_header *header,
    uint8_t *data,
    size_t data_len
) {
    header->magic = htonl (0x4C414E53);

    struct iovec iov[2];
    iov[0].iov_base = header;
    iov[0].iov_len  = sizeof *header;
    iov[1].iov_base = data;
    iov[1].iov_len  = data_len;

    struct msghdr msg = {0};
    msg.msg_name    = to;
    msg.msg_namelen = sizeof *to;
    msg.msg_iov     = iov;
    msg.msg_iovlen  = 2;

    return sendmsg(l->discoveryfd, &msg, 0);
}

static void
discovery_cb (struct ev_loop *loop, ev_io *w, int revents)
{
    (void) revents;
    struct lans_module *l = w->data;

    struct sockaddr_in addr;
    struct lans_header header;
    uint8_t data[LANS_MAX_PAYLOAD_SIZE];
    size_t data_len;

    if (recv_lans_msg (l, &addr, &header, data, &data_len) < 0)
    {
        fprintf (stderr, "WARNING: failed to receive lans datagram\n");
        return;
    }

    switch (header.packet_kind)
    {
    case LANS_PACKET_DISCOVER:
    {
        header.packet_kind = LANS_PACKET_ALIVE;
        data_len = snprintf ((char*) data, LANS_MAX_PAYLOAD_SIZE - 1, "%s", l->cfg.nickname);
        send_lans_msg (l, &addr, &header, data, data_len);
    }
    break;
    case LANS_PACKET_ALIVE:
        if (data_len > LANS_NICKNAME_SIZE-1)
        {
            fprintf (stderr, "WARNING: received malformed lans datagram (nickname)\n");
            return;
        }
        data[data_len] = 0;
        lans_peer_upsert (l, &addr, (char*) data);
        break;
    }
}

static void
announce_cb (struct ev_loop *loop, ev_timer *w, int revents)
{
    (void) revents;
    struct lans_module *l = w->data;

    lans_peer_cleanup (l);

    struct lans_header header;
    uint8_t data[LANS_MAX_PAYLOAD_SIZE];
    size_t data_len = 0;

    switch (l->state)
    {
    case LANS_STATE_INITIAL:
        header.packet_kind = LANS_PACKET_DISCOVER;
        l->state = LANS_STATE_SUSTAIN;
        break;
    case LANS_STATE_SUSTAIN:
        header.packet_kind = LANS_PACKET_ALIVE;
        data_len = snprintf ((char*) data, LANS_MAX_PAYLOAD_SIZE - 1, "%s", l->cfg.nickname);
        break;
    }

    send_lans_msg (l, &l->mcast_addr, &header, data, data_len);
}

struct lans_module *
lans_init (struct ev_loop *loop, const struct lans_config *cfg)
{
    assert (loop);

    struct lans_module *l = malloc (sizeof *l);
    if (!l) return NULL;

    memcpy (&l->cfg, cfg, sizeof *cfg);

    l->mcast_addr.sin_family = AF_INET;
    l->mcast_addr.sin_addr.s_addr = inet_addr(cfg->mcast_group);
    assert (l->mcast_addr.sin_addr.s_addr != 0);
    l->mcast_addr.sin_port = cfg->port;

    l->state = LANS_STATE_INITIAL;
    l->discoveryfd = socket_multicast (l->mcast_addr.sin_addr.s_addr, l->mcast_addr.sin_port);
    if (l->discoveryfd < 0)
    {
        free (l);
        return NULL;
    }

    l->loop = loop;
    ev_io_init (&l->discovery_watcher, discovery_cb, l->discoveryfd, EV_READ);
    l->discovery_watcher.data = l;
    ev_timer_init (&l->announce_watcher, announce_cb, 1, cfg->discovery_period);
    l->announce_watcher.data = l;

    l->peers = NULL;

    return l;
}

void
lans_start (struct lans_module *l)
{
    ev_io_start (l->loop, &l->discovery_watcher);
    ev_timer_start (l->loop, &l->announce_watcher);
}

void
lans_stop (struct lans_module *l)
{
    ev_io_stop (l->loop, &l->discovery_watcher);
    ev_timer_stop (l->loop, &l->announce_watcher);
}

void
lans_deinit (struct lans_module *l)
{
    lans_stop (l);
    close (l->discoveryfd);
    
    struct lans_peer *current = l->peers;
    while (current)
    {
        struct lans_peer *next = current->next;
        free (current);
        current = next;
    }
    free (l);
}

struct lans_peer *
lans_peers (struct lans_module *l)
{
    return l->peers;
}
