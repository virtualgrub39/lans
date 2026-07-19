#include "lans.h"

#include <ev.h>

#include <stdio.h>
#include <arpa/inet.h>

static void
print_peers (struct ev_loop *loop, ev_timer *w, int revents)
{
    (void) revents;
    struct lans_module *l = w->data;

    printf ("\n\nPeer list:\n");
    struct lans_peer *current = lans_peers (l);
    while (current)
    {
        char ip[INET_ADDRSTRLEN];
        if (!inet_ntop (AF_INET, &current->address.sin_addr, ip, sizeof(ip)))
            snprintf(ip, sizeof ip, "<invalid>");
        printf ("%s :: %s\n", current->nickname, ip);
        current = current->next;
    }
}

static void
term_loop (struct ev_loop *loop, ev_signal *w, int revents)
{
    (void)w;
    (void)revents;
    puts ("\nbye~");
    ev_break (loop, EVBREAK_ALL);
}

int
main (int argc, char *argv[])
{
    const char *nickname = (argc < 2) ? "anon" : argv[1];
    const char *mcast_group = "239.255.69.69";
    const uint16_t dport = 6969;

    struct lans_config cfg = {
        .mcast_group = mcast_group,
        .port = dport,
        .nickname = nickname,
        .peer_lifetime = 11,
        .discovery_period = 5,
    };

    struct ev_loop *loop = EV_DEFAULT;

    struct lans_module *lans = lans_init (loop, &cfg);
    lans_start (lans);

    struct ev_timer print_timer;
    ev_timer_init (&print_timer, print_peers, 6, 6);
    print_timer.data = lans;
    ev_timer_start (loop, &print_timer);

    struct ev_signal term_watcher;
    ev_signal_init (&term_watcher, term_loop, SIGINT);
    ev_signal_start (loop, &term_watcher);

    ev_run (loop, 0);

    lans_deinit (lans);
    return 0;
}
