#ifndef LANS_H
#define LANS_H

#include <netinet/in.h>

#include <ev.h>

struct lans_config
{
    const char *mcast_group;
    uint16_t port;
    const char *nickname;
    time_t peer_lifetime;
    time_t discovery_period;
};

#define LANS_NICKNAME_SIZE 32

struct lans_peer
{
    struct sockaddr_in address;
    char nickname [LANS_NICKNAME_SIZE];
    time_t last_seen;

    struct lans_peer *next;
};

struct lans_module;

struct lans_module *lans_init (struct ev_loop *loop, const struct lans_config *cfg);
void lans_start (struct lans_module *l);
void lans_stop (struct lans_module *l);
void lans_deinit (struct lans_module *l);

struct lans_peer *lans_peers (struct lans_module *l);

#endif
