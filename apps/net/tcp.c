#include "stack.h"

/* TCP connections that programs open to other computers. Each program asks for data when it
   wants it, so a slow reader leaves the data here, and the window the other side sees closes
   until the program catches up. Segments that come out of order are dropped and sent again by
   the other side; QEMU's network and most routes keep the order anyway.

   Connections go over IPv4 or IPv6 as the address is. NET_TCP_OPEN6 takes up to four
   addresses and tries them as RFC 8305 asks: the next one starts 250 ms after the one before,
   or at once when that one failed; the first to connect is the program's, the others are
   dropped. NET_TCP_OPEN is the same with one IPv4 address.

   A program may also listen on a port (NET_TCP_LISTEN): a SYN to it makes a connection in
   SYN_RECEIVED, which becomes the program's once the other side acknowledges the SYN-ACK and
   NET_TCP_ACCEPT takes it. Up to NET_LISTEN_BACKLOG connections wait; further SYNs get no
   answer, so the other side tries again a little later. */

#define SOCKET_LIMIT 48u /* for all programs; pages with many frames take many */
#define RECEIVE_SIZE 32768u
#define SEND_SIZE 16384u
#define SLOT_SIZE (RECEIVE_SIZE + SEND_SIZE)
#define MSS_DEFAULT 536u
#define RTO_INITIAL 1000u
#define RTO_MIN 200u
#define RTO_MAX 30000u
#define RETRY_LIMIT 8u
#define TIME_WAIT_MS 2000u
#define CLOSE_LIMIT_MS 20000u
#define SWEEP_MS 2000u
#define FIRST_PORT 49152u
#define RECEIVE_WAIT_LIMIT 600000u
#define GROUP_LIMIT 16u
#define SYN_RECEIVED_MS 20000u /* a handshake that has not ended by then is dropped */

#define FIN 0x01u
#define SYN 0x02u
#define RST 0x04u
#define PSH 0x08u
#define ACK 0x10u

enum
{
    FREE,
    SYN_SENT,
    SYN_RECEIVED, /* a SYN came to a listener and the SYN-ACK went back */
    ESTABLISHED,
    FIN_WAIT_1,
    FIN_WAIT_2,
    CLOSING,
    TIME_WAIT,
    CLOSE_WAIT,
    LAST_ACK,
    FAILED /* broken off; the program still holds the socket and learns why */
};

typedef struct
{
    bool waiting;
    uint32_t id;
} pending_t;

typedef struct
{
    uint8_t state;
    bool closed;        /* the program let go of the socket */
    bool peer_finished; /* the other side sent FIN */
    bool fin_queued;    /* the FIN follows the data */
    bool fin_sent;      /* at least once; it takes the sequence number after the data */
    bool timer_on;
    bool rtt_on;
    uint16_t local_port;
    uint16_t remote_port;
    uint16_t generation;
    uint8_t group;    /* 1 + the attempt group while connecting, 0 when none */
    uint8_t listener; /* 1 + the listener while it waits for NET_TCP_ACCEPT, 0 when none */
    net_ip_t remote;
    net_ip_t local;
    net_ip_t next_hop;
    uint32_t owner;
    uint32_t mss;
    uint32_t mss_limit; /* what fits in one packet to remote */
    int32_t error;
    /* sending: the buffer holds the bytes from snd_una on, sent or not; snd_nxt goes back to
       snd_una when they are sent again, snd_max stays at the furthest point sent */
    uint32_t iss, snd_una, snd_nxt, snd_max, snd_wnd;
    uint32_t send_head, send_length;
    /* receiving: the buffer holds what the program has not read yet */
    uint32_t rcv_nxt;
    uint32_t receive_head, receive_length;
    uint32_t window_sent;
    /* timers */
    uint32_t rto, srtt, rttvar;
    uint32_t timer_at, retries;
    uint32_t rtt_seq, rtt_start;
    uint32_t cwnd, ssthresh, dupacks;
    uint32_t deadline;
    /* requests of the program that wait for the connection */
    pending_t send, receive;
    uint32_t receive_wanted;
    bool receive_timed;
    uint32_t receive_until;
    uint32_t send_size;
    uint8_t send_data[NET_TCP_DATA_LIMIT];
} socket_t;

/* One NET_TCP_OPEN or NET_TCP_OPEN6 request: its addresses, tried one after another */
typedef struct
{
    bool used;
    bool six; /* answered as NET_TCP_OPEN6 */
    uint32_t owner;
    uint32_t id;
    uint32_t count, started;
    net_ip_t addresses[NET_OPEN_ADDRESSES];
    uint16_t port;
    uint32_t next_at;  /* when the next address starts */
    uint32_t deadline; /* for all of them */
    int32_t error;     /* why the last attempt failed */
} group_t;

/* A port a program listens on */
typedef struct
{
    bool used;
    uint8_t flags; /* NET_LISTEN_* */
    uint16_t port;
    uint16_t generation;
    uint32_t owner;
    pending_t accept;
    bool accept_timed;
    uint32_t accept_until;
} listener_t;

static socket_t sockets[SOCKET_LIMIT];
static group_t groups[GROUP_LIMIT];
static listener_t listeners[NET_LISTEN_LIMIT];
static uint8_t *memory; /* SLOT_SIZE bytes for each socket, taken from the heap when first used */
static uint32_t next_sweep;
static uint16_t last_port;

static bool before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static bool at_most(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

static uint8_t *receive_buffer(const socket_t *s)
{
    return memory + (uint32_t)(s - sockets) * SLOT_SIZE;
}

static uint8_t *send_buffer(const socket_t *s)
{
    return receive_buffer(s) + RECEIVE_SIZE;
}

static uint32_t handle_of(const socket_t *s)
{
    return (uint32_t)s->generation << 8 | (uint32_t)(s - sockets + 1);
}

static socket_t *find_handle(uint32_t sender, uint32_t handle)
{
    uint32_t index = handle & 0xFFu;
    if (!index || index > SOCKET_LIMIT)
        return 0;
    socket_t *s = &sockets[index - 1];
    if (s->state == FREE || s->closed || s->listener || s->owner != sender || handle_of(s) != handle)
        return 0;
    return s;
}

#define LISTENER_HANDLE 0x40000000u

static uint32_t listener_handle(const listener_t *l)
{
    return LISTENER_HANDLE | (uint32_t)l->generation << 8 | (uint32_t)(l - listeners + 1);
}

static listener_t *find_listener(uint32_t sender, uint32_t handle)
{
    uint32_t index = handle & 0xFFu;
    if (!(handle & LISTENER_HANDLE) || !index || index > NET_LISTEN_LIMIT)
        return 0;
    listener_t *l = &listeners[index - 1];
    if (!l->used || l->owner != sender || listener_handle(l) != handle)
        return 0;
    return l;
}

/* Connections a program holds: the ones still waiting for NET_TCP_ACCEPT do not count */
static unsigned owned_by(uint32_t sender)
{
    unsigned owned = 0;
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
        if (sockets[i].state != FREE && !sockets[i].closed && !sockets[i].listener && sockets[i].owner == sender)
            ++owned;
    return owned;
}

static uint32_t window_of(const socket_t *s)
{
    uint32_t free = RECEIVE_SIZE - s->receive_length;
    return free > 0xFFFFu ? 0xFFFFu : free;
}

void tcp_start(void)
{
    uintptr_t start = app_api->brk(0);
    if (app_api->brk(start + SOCKET_LIMIT * SLOT_SIZE) == start + SOCKET_LIMIT * SLOT_SIZE)
        memory = (uint8_t *)(uintptr_t)start;
    last_port = (uint16_t)(FIRST_PORT + stack_random() % 16000u);
}

/* Sends one segment; data comes from the send buffer, offset bytes after snd_una. */
static void send_segment(socket_t *s, uint32_t seq, uint8_t flags, uint32_t offset, uint32_t length)
{
    uint8_t *header = inet_payload(&s->remote);
    uint32_t header_length = flags & SYN ? TCP_HEADER + 4u : TCP_HEADER;
    net_put16(header, s->local_port);
    net_put16(header + 2, s->remote_port);
    net_put32(header + 4, seq);
    net_put32(header + 8, flags & ACK ? s->rcv_nxt : 0);
    header[12] = (uint8_t)(header_length / 4u << 4);
    header[13] = flags;
    s->window_sent = window_of(s);
    net_put16(header + 14, s->window_sent);
    net_put16(header + 16, 0);
    net_put16(header + 18, 0);
    if (flags & SYN)
    {
        header[20] = 2; /* maximum segment size */
        header[21] = 4;
        net_put16(header + 22, s->mss_limit);
    }
    if (length)
    {
        const uint8_t *buffer = send_buffer(s);
        for (uint32_t i = 0; i < length; ++i)
            header[header_length + i] = buffer[(s->send_head + offset + i) % SEND_SIZE];
    }
    uint32_t total = header_length + length;
    net_put16(header + 16, net_fold(net_sum(header, total, inet_pseudo_sum(&s->local, &s->remote, IP_TCP, total))));
    (void)inet_send_from(&s->local, &s->remote, IP_TCP, total);
}

static void send_ack(socket_t *s)
{
    send_segment(s, s->snd_nxt, ACK, 0, 0);
}

/* Answers a segment that belongs to no connection, as RFC 793 asks. */
static void send_reset(const net_ip_t *source, const net_ip_t *destination, const uint8_t *header,
                       uint32_t data_length)
{
    uint8_t flags = header[13];
    if (flags & RST)
        return;
    socket_t none = {.local_port = net_get16(header + 2),
                     .remote_port = net_get16(header),
                     .remote = *source,
                     .local = *destination};
    uint32_t seq = 0;
    uint8_t reply = RST;
    if (flags & ACK)
        seq = net_get32(header + 8);
    else
    {
        none.rcv_nxt =
            net_get32(header + 4) + data_length + (flags & SYN ? 1u : 0u) + (flags & FIN ? 1u : 0u);
        reply |= ACK;
    }
    none.receive_length = RECEIVE_SIZE;
    send_segment(&none, seq, reply, 0, 0);
}

static void release(socket_t *s);
static void take_mss(socket_t *s, const uint8_t *header, uint32_t header_length);

/* The answer to the program that asked; the group ends */
static void reply_group(group_t *g, int32_t result, const socket_t *winner)
{
    if (g->six)
    {
        static net_tcp_open6_t reply;
        memset(&reply, 0, sizeof(reply));
        reply.header = (net_header_t){.type = NET_TCP_OPEN6, .id = g->id};
        reply.count = g->count;
        memcpy(reply.addresses, g->addresses, sizeof(reply.addresses));
        reply.port = g->port;
        if (winner)
        {
            reply.socket = handle_of(winner);
            reply.connected = winner->remote;
        }
        stack_reply(g->owner, &reply, sizeof(reply), result);
    }
    else
    {
        net_tcp_open_t reply = {.header = {.type = NET_TCP_OPEN, .id = g->id},
                                .address = net_ip_get4(&g->addresses[0]),
                                .port = g->port,
                                .socket = winner ? handle_of(winner) : 0};
        stack_reply(g->owner, &reply, sizeof(reply), result);
    }
    g->used = false;
}

static group_t *group_of(const socket_t *s)
{
    return s->group ? &groups[s->group - 1u] : 0;
}

/* The first to connect wins: the other attempts of its group are dropped. */
static void reply_open(socket_t *s, int32_t result)
{
    group_t *g = group_of(s);
    if (!g)
        return;
    s->group = 0;
    if (result)
    {
        g->error = result;
        return; /* tcp_run tries the next address, or answers when none is left */
    }
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
        if (sockets[i].state == SYN_SENT && group_of(&sockets[i]) == g)
        {
            sockets[i].group = 0;
            release(&sockets[i]);
        }
    reply_group(g, 0, s);
}

/* Hands the program what arrived, or tells it the other side finished or the connection
   broke. */
static void serve_receive(socket_t *s)
{
    if (!s->receive.waiting || (!s->receive_length && !s->peer_finished && s->state != FAILED))
        return;
    static net_tcp_data_t reply;
    uint32_t size = s->receive_length < s->receive_wanted ? s->receive_length : s->receive_wanted;
    const uint8_t *buffer = receive_buffer(s);
    for (uint32_t i = 0; i < size; ++i)
        reply.data[i] = buffer[(s->receive_head + i) % RECEIVE_SIZE];
    s->receive_head = (s->receive_head + size) % RECEIVE_SIZE;
    s->receive_length -= size;
    reply.header = (net_header_t){.type = NET_TCP_RECEIVE, .id = s->receive.id};
    reply.socket = handle_of(s);
    reply.size = size;
    s->receive.waiting = false;
    int32_t result = !size && s->state == FAILED ? s->error : 0;
    stack_reply(s->owner, &reply, NET_TCP_DATA_HEADER + size, result);
    /* A window that had closed opens again: tell the other side. */
    if (size && s->state != FAILED && s->window_sent < s->mss && window_of(s) >= 2u * s->mss)
        send_ack(s);
}

/* Takes the waiting data into the send buffer once it fits. */
static bool serve_send(socket_t *s)
{
    if (!s->send.waiting)
        return false;
    net_tcp_data_t reply = {.header = {.type = NET_TCP_SEND, .id = s->send.id},
                            .socket = handle_of(s),
                            .size = s->send_size};
    if (s->state == FAILED)
    {
        s->send.waiting = false;
        stack_reply(s->owner, &reply, NET_TCP_DATA_HEADER, s->error);
        return false;
    }
    if (SEND_SIZE - s->send_length < s->send_size)
        return false;
    uint8_t *buffer = send_buffer(s);
    for (uint32_t i = 0; i < s->send_size; ++i)
        buffer[(s->send_head + s->send_length + i) % SEND_SIZE] = s->send_data[i];
    s->send_length += s->send_size;
    s->send.waiting = false;
    stack_reply(s->owner, &reply, NET_TCP_DATA_HEADER, 0);
    return true;
}

static void release(socket_t *s)
{
    s->state = FREE;
    ++s->generation;
}

/* The connection broke: what the program waits for ends with the error. A socket the program
   has let go of is freed. */
static void fail(socket_t *s, int32_t error)
{
    if (s->state == FREE)
        return;
    if (s->listener || s->state == SYN_RECEIVED)
    {
        s->listener = 0;
        release(s);
        return;
    }
    if (s->state == SYN_SENT || s->closed)
    {
        reply_open(s, error);
        release(s);
        return;
    }
    s->state = FAILED;
    s->error = error;
    s->timer_on = false;
    s->receive_length = 0;
    serve_receive(s);
    (void)serve_send(s);
}

static void abort_connection(socket_t *s, int32_t error)
{
    if (s->state != SYN_SENT && s->state != FAILED && s->state != TIME_WAIT)
        send_segment(s, s->state == SYN_RECEIVED ? s->iss + 1u : s->snd_nxt, RST | ACK, 0, 0);
    fail(s, error);
}

static void start_timer(socket_t *s, uint32_t now)
{
    s->timer_on = true;
    s->timer_at = now + s->rto;
}

static void advance(socket_t *s, uint32_t count)
{
    s->snd_nxt += count;
    if (before(s->snd_max, s->snd_nxt))
        s->snd_max = s->snd_nxt;
}

/* Sends what the windows allow: the data from snd_nxt on, then the FIN once the data has
   gone. */
static void output(socket_t *s)
{
    if (s->state != ESTABLISHED && s->state != CLOSE_WAIT && s->state != FIN_WAIT_1 &&
        s->state != CLOSING && s->state != LAST_ACK)
        return;
    uint32_t now = stack_now();
    uint32_t window = s->snd_wnd < s->cwnd ? s->snd_wnd : s->cwnd;
    for (;;)
    {
        uint32_t offset = s->snd_nxt - s->snd_una;
        if (offset >= s->send_length || offset >= window)
            break;
        uint32_t length = s->send_length - offset;
        if (length > s->mss)
            length = s->mss;
        if (length > window - offset)
            length = window - offset;
        uint8_t flags = ACK;
        if (offset + length == s->send_length)
            flags |= PSH;
        send_segment(s, s->snd_nxt, flags, offset, length);
        if (!s->rtt_on && s->snd_nxt == s->snd_max)
        {
            s->rtt_on = true;
            s->rtt_seq = s->snd_nxt;
            s->rtt_start = now;
        }
        advance(s, length);
        if (!s->timer_on)
            start_timer(s, now);
    }
    if (s->fin_queued && s->snd_nxt - s->snd_una == s->send_length)
    {
        send_segment(s, s->snd_nxt, FIN | ACK, 0, 0);
        advance(s, 1);
        s->fin_sent = true;
        if (s->state == ESTABLISHED)
            s->state = FIN_WAIT_1;
        else if (s->state == CLOSE_WAIT)
            s->state = LAST_ACK;
        if (!s->timer_on)
            start_timer(s, now);
    }
    /* The other side's window is shut: ask again from time to time. */
    if (!s->timer_on && s->snd_wnd == 0 && s->send_length > s->snd_nxt - s->snd_una)
        start_timer(s, now);
}

/* Starts the next address of a group; false when it cannot (g->error says why). */
static bool attempt(group_t *g, uint32_t now)
{
    const net_ip_t *address = &g->addresses[g->started++];
    net_ip_t next_hop, local;
    int32_t route = inet_route(address, &next_hop);
    if (route)
    {
        g->error = route;
        return false;
    }
    if (!inet_source(address, &local))
    {
        g->error = NET_NO_ADDRESS;
        return false;
    }
    uint32_t sender = g->owner;
    socket_t *s = 0;
    for (unsigned i = 0; i < SOCKET_LIMIT && !s; ++i)
        if (sockets[i].state == FREE)
            s = &sockets[i];
    if (!s || owned_by(sender) >= NET_TCP_PROGRAM_LIMIT)
    {
        g->error = NET_BUSY;
        return false;
    }
    /* A port no other connection to that computer uses. */
    uint16_t port = 0;
    for (unsigned tries = 0; tries < 64 && !port; ++tries)
    {
        last_port = (uint16_t)(last_port + 1u + stack_random() % 64u);
        if (last_port < FIRST_PORT)
            last_port = (uint16_t)(FIRST_PORT + last_port % 1024u);
        port = last_port;
        for (unsigned i = 0; i < SOCKET_LIMIT && port; ++i)
            if (sockets[i].state != FREE && sockets[i].local_port == port)
                port = 0;
        for (unsigned i = 0; i < NET_LISTEN_LIMIT && port; ++i)
            if (listeners[i].used && listeners[i].port == port)
                port = 0;
    }
    if (!port)
    {
        g->error = NET_BUSY;
        return false;
    }
    uint16_t generation = s->generation;
    uint32_t limit = inet_mss(address);
    *s = (socket_t){.state = SYN_SENT,
                    .local_port = port,
                    .remote_port = g->port,
                    .generation = generation,
                    .group = (uint8_t)(g - groups + 1),
                    .remote = *address,
                    .local = local,
                    .next_hop = next_hop,
                    .owner = sender,
                    .mss = MSS_DEFAULT,
                    .mss_limit = limit,
                    .iss = stack_random(),
                    .rto = RTO_INITIAL,
                    .cwnd = 4u * limit,
                    .ssthresh = 0xFFFFu,
                    .rtt_start = now,
                    .deadline = g->deadline};
    s->snd_una = s->iss;
    s->snd_nxt = s->iss + 1u;
    s->snd_max = s->snd_nxt;
    send_segment(s, s->iss, SYN, 0, 0);
    start_timer(s, now);
    g->next_at = now + NET_ATTEMPT_DELAY_MS;
    return true;
}

static bool group_live(const group_t *g)
{
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
        if (sockets[i].state == SYN_SENT && group_of(&sockets[i]) == g)
            return true;
    return false;
}

/* Starts addresses until one is on its way; answers the program when none is left and
   nothing is on its way. */
static void advance_group(group_t *g, uint32_t now)
{
    while (g->started < g->count)
        if (attempt(g, now))
            return;
    if (!group_live(g))
        reply_group(g, g->error, 0);
}

static void open_group(uint32_t sender, uint32_t id, bool six, const net_ip_t *addresses, uint32_t count,
                       uint32_t port, uint32_t timeout_ms)
{
    group_t *g = 0;
    for (unsigned i = 0; i < GROUP_LIMIT && !g; ++i)
        if (!groups[i].used)
            g = &groups[i];
    group_t invalid = {.six = six, .owner = sender, .id = id, .count = count, .port = (uint16_t)port};
    if (count)
        memcpy(invalid.addresses, addresses, count * sizeof(net_ip_t));
    bool valid = count >= 1 && count <= NET_OPEN_ADDRESSES && port && port <= 0xFFFFu &&
                 timeout_ms >= 1000u && timeout_ms <= 60000u && memory;
    for (uint32_t i = 0; i < count && valid; ++i)
        valid = !net_ip_none(&addresses[i]) &&
                !(net_ip_is4(&addresses[i]) && net_ip_get4(&addresses[i]) == NET_BROADCAST);
    if (!valid || !g)
    {
        reply_group(&invalid, valid ? NET_BUSY : NET_INVALID, 0);
        return;
    }
    uint32_t now = stack_now();
    *g = invalid;
    g->used = true;
    g->deadline = now + timeout_ms;
    g->error = NET_UNREACHABLE;
    advance_group(g, now);
}

static void close_socket(socket_t *s)
{
    s->closed = true;
    s->receive.waiting = false;
    s->send.waiting = false;
    s->deadline = stack_now() + CLOSE_LIMIT_MS;
    if (s->state == FAILED || s->state == SYN_SENT)
    {
        release(s);
        return;
    }
    /* Unread data would be lost: the other side learns it from a reset. */
    if (s->receive_length)
    {
        abort_connection(s, NET_RESET);
        return;
    }
    if (s->state == ESTABLISHED || s->state == CLOSE_WAIT)
    {
        s->fin_queued = true;
        output(s);
    }
}

/* Hands the oldest connection that waits to the program that waits for one. */
static void serve_accept(listener_t *l)
{
    if (!l->accept.waiting)
        return;
    socket_t *ready = 0;
    uint32_t index = (uint32_t)(l - listeners + 1);
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
    {
        socket_t *s = &sockets[i];
        if (s->state != FREE && s->state != SYN_RECEIVED && s->listener == index &&
            (!ready || before(s->deadline, ready->deadline)))
            ready = s;
    }
    if (!ready)
        return;
    net_tcp_accept_t reply = {.header = {.type = NET_TCP_ACCEPT, .id = l->accept.id}, .listener = listener_handle(l)};
    l->accept.waiting = false;
    if (owned_by(l->owner) >= NET_TCP_PROGRAM_LIMIT)
    {
        stack_reply(l->owner, &reply, sizeof(reply), NET_BUSY);
        return;
    }
    ready->listener = 0;
    reply.socket = handle_of(ready);
    reply.port = ready->remote_port;
    reply.remote = ready->remote;
    stack_reply(l->owner, &reply, sizeof(reply), 0);
}

/* The listener ends; connections nobody has accepted are broken off. */
static void close_listener(listener_t *l)
{
    uint32_t index = (uint32_t)(l - listeners + 1);
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
        if (sockets[i].state != FREE && sockets[i].listener == index)
        {
            socket_t *s = &sockets[i];
            if (s->state != FAILED && s->state != TIME_WAIT)
                send_segment(s, s->state == SYN_RECEIVED ? s->iss + 1u : s->snd_nxt, RST | ACK, 0, 0);
            s->listener = 0;
            release(s);
        }
    l->used = false;
    ++l->generation;
}

static void listen_request(uint32_t sender, const void *message, uint32_t size)
{
    const net_header_t *header = message;
    if (header->type == NET_TCP_LISTEN)
    {
        net_tcp_listen_t reply = {.header = *header};
        if (size != sizeof(net_tcp_listen_t))
        {
            stack_reply(sender, &reply, sizeof(net_header_t), NET_INVALID);
            return;
        }
        const net_tcp_listen_t *request = message;
        reply = *request;
        reply.listener = 0;
        if (!request->port || request->port > 0xFFFFu || (request->flags & ~NET_LISTEN_NEARBY) || !memory)
        {
            stack_reply(sender, &reply, sizeof(reply), NET_INVALID);
            return;
        }
        listener_t *free_one = 0;
        bool taken = false;
        for (unsigned i = 0; i < NET_LISTEN_LIMIT; ++i)
        {
            if (!listeners[i].used && !free_one)
                free_one = &listeners[i];
            taken = taken || (listeners[i].used && listeners[i].port == request->port);
        }
        for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
            taken = taken || (sockets[i].state != FREE && sockets[i].local_port == request->port);
        if (taken || !free_one)
        {
            stack_reply(sender, &reply, sizeof(reply), NET_BUSY);
            return;
        }
        uint16_t generation = free_one->generation;
        *free_one = (listener_t){.used = true,
                                 .flags = (uint8_t)request->flags,
                                 .port = (uint16_t)request->port,
                                 .generation = generation,
                                 .owner = sender};
        reply.listener = listener_handle(free_one);
        stack_reply(sender, &reply, sizeof(reply), 0);
        return;
    }
    if (header->type == NET_TCP_ACCEPT)
    {
        net_tcp_accept_t reply = {.header = *header};
        const net_tcp_accept_t *request = message;
        listener_t *l = size == sizeof(net_tcp_accept_t) ? find_listener(sender, request->listener) : 0;
        if (!l || request->timeout_ms > RECEIVE_WAIT_LIMIT)
        {
            stack_reply(sender, &reply, sizeof(reply), NET_INVALID);
            return;
        }
        /* A program that stopped waiting asks again: the new request takes the old one's place. */
        l->accept = (pending_t){.waiting = true, .id = header->id};
        l->accept_timed = request->timeout_ms != 0;
        l->accept_until = stack_now() + request->timeout_ms;
        serve_accept(l);
        return;
    }
    /* NET_TCP_CLOSE of a listener */
    const net_tcp_t *request = message;
    listener_t *l = find_listener(sender, request->socket);
    net_tcp_t reply = *request;
    if (!l)
    {
        stack_reply(sender, &reply, sizeof(reply), NET_INVALID);
        return;
    }
    close_listener(l);
    stack_reply(sender, &reply, sizeof(reply), 0);
}

void tcp_request(uint32_t sender, const void *message, uint32_t size)
{
    const net_header_t *header = message;
    if (header->type == NET_TCP_LISTEN || header->type == NET_TCP_ACCEPT ||
        (header->type == NET_TCP_CLOSE && size == sizeof(net_tcp_t) &&
         (((const net_tcp_t *)message)->socket & LISTENER_HANDLE)))
    {
        listen_request(sender, message, size);
        return;
    }
    if (header->type == NET_TCP_OPEN)
    {
        if (size == sizeof(net_tcp_open_t))
        {
            const net_tcp_open_t *open = message;
            net_ip_t address = net_ip4(open->address);
            open_group(sender, header->id, false, &address, 1, open->port, open->timeout_ms);
        }
        return;
    }
    if (header->type == NET_TCP_OPEN6)
    {
        if (size == sizeof(net_tcp_open6_t))
        {
            const net_tcp_open6_t *open = message;
            uint32_t count = open->count <= NET_OPEN_ADDRESSES ? open->count : 0;
            open_group(sender, header->id, true, open->addresses, count, open->port, open->timeout_ms);
        }
        else
        {
            net_header_t reply = *header;
            stack_reply(sender, &reply, sizeof(reply), NET_INVALID);
        }
        return;
    }
    if (size < NET_TCP_DATA_HEADER && size != sizeof(net_tcp_t))
    {
        net_header_t reply = *header;
        stack_reply(sender, &reply, sizeof(reply), NET_INVALID);
        return;
    }
    const net_tcp_data_t *request = message;
    socket_t *s = find_handle(sender, request->socket);
    net_tcp_data_t reply = {.header = *header, .socket = request->socket};
    if (!s)
    {
        stack_reply(sender, &reply, NET_TCP_DATA_HEADER, NET_INVALID);
        return;
    }
    switch (header->type)
    {
    case NET_TCP_SEND:
        if (size < NET_TCP_DATA_HEADER || request->size > NET_TCP_DATA_LIMIT ||
            size != NET_TCP_DATA_HEADER + request->size || s->send.waiting)
            break;
        if (s->state == FAILED)
        {
            stack_reply(sender, &reply, NET_TCP_DATA_HEADER, s->error);
            return;
        }
        if (s->state != ESTABLISHED && s->state != CLOSE_WAIT)
            break;
        s->send = (pending_t){.waiting = true, .id = header->id};
        s->send_size = request->size;
        for (uint32_t i = 0; i < request->size; ++i)
            s->send_data[i] = request->data[i];
        if (serve_send(s))
            output(s);
        return;
    case NET_TCP_RECEIVE:
        /* A program that stopped waiting asks again: the new request takes the old one's
           place. */
        if (size != NET_TCP_DATA_HEADER || !request->size || request->size > NET_TCP_DATA_LIMIT ||
            request->timeout_ms > RECEIVE_WAIT_LIMIT)
            break;
        s->receive = (pending_t){.waiting = true, .id = header->id};
        s->receive_wanted = request->size;
        s->receive_timed = request->timeout_ms != 0;
        s->receive_until = stack_now() + request->timeout_ms;
        serve_receive(s);
        return;
    case NET_TCP_CLOSE:
        if (size != sizeof(net_tcp_t))
            break;
        close_socket(s);
        stack_reply(sender, &reply, sizeof(net_tcp_t), 0);
        return;
    }
    stack_reply(sender, &reply, NET_TCP_DATA_HEADER, NET_INVALID);
}

static void measure(socket_t *s, uint32_t now)
{
    uint32_t sample = now - s->rtt_start;
    if (!s->srtt)
    {
        s->srtt = sample ? sample : 1u;
        s->rttvar = sample / 2u;
    }
    else
    {
        uint32_t difference = s->srtt > sample ? s->srtt - sample : sample - s->srtt;
        s->rttvar = (3u * s->rttvar + difference) / 4u;
        s->srtt = (7u * s->srtt + sample) / 8u;
    }
    s->rto = s->srtt + 4u * s->rttvar;
    if (s->rto < RTO_MIN)
        s->rto = RTO_MIN;
    if (s->rto > RTO_MAX)
        s->rto = RTO_MAX;
    s->rtt_on = false;
}

static void acknowledged(socket_t *s, uint32_t ack, uint32_t now)
{
    uint32_t count = ack - s->snd_una;
    bool fin_acked = s->fin_sent && ack == s->snd_max;
    uint32_t data = count < s->send_length ? count : s->send_length;
    s->send_head = (s->send_head + data) % SEND_SIZE;
    s->send_length -= data;
    s->snd_una = ack;
    if (before(s->snd_nxt, ack))
        s->snd_nxt = ack; /* sent again, but the first copies arrived */
    if (s->rtt_on && before(s->rtt_seq, ack))
        measure(s, now);
    s->retries = 0;
    s->dupacks = 0;
    if (s->cwnd < s->ssthresh)
        s->cwnd += s->mss;
    else
        s->cwnd += s->mss * s->mss / s->cwnd + 1u;
    if (s->cwnd > 0xFFFFu)
        s->cwnd = 0xFFFFu;
    if (s->snd_una == s->snd_max)
        s->timer_on = false;
    else
        start_timer(s, now);
    if (!fin_acked)
        return;
    if (s->state == FIN_WAIT_1)
        s->state = FIN_WAIT_2;
    else if (s->state == CLOSING)
    {
        s->state = TIME_WAIT;
        s->deadline = now + TIME_WAIT_MS;
    }
    else if (s->state == LAST_ACK)
        release(s);
}

/* Takes the data and the FIN of a segment that starts where the last one ended; what came
   before is cut off, and a segment from further on waits until the other side sends again. */
static void take_data(socket_t *s, uint32_t seq, uint8_t flags, const uint8_t *data,
                      uint32_t length, uint32_t now)
{
    if (!length && !(flags & FIN))
        return;
    bool receiving = s->state == ESTABLISHED || s->state == FIN_WAIT_1 || s->state == FIN_WAIT_2;
    if (receiving && before(seq, s->rcv_nxt) && before(s->rcv_nxt, seq + length))
    {
        uint32_t skip = s->rcv_nxt - seq;
        data += skip;
        length -= skip;
        seq = s->rcv_nxt;
    }
    if (!receiving || seq != s->rcv_nxt)
    {
        send_ack(s);
        return;
    }
    uint32_t taken = length;
    if (s->closed)
        s->rcv_nxt += taken; /* nobody reads it any more */
    else
    {
        uint32_t room = RECEIVE_SIZE - s->receive_length;
        if (taken > room)
            taken = room;
        uint8_t *buffer = receive_buffer(s);
        for (uint32_t i = 0; i < taken; ++i)
            buffer[(s->receive_head + s->receive_length + i) % RECEIVE_SIZE] = data[i];
        s->receive_length += taken;
        s->rcv_nxt += taken;
    }
    if ((flags & FIN) && taken == length)
    {
        ++s->rcv_nxt;
        s->peer_finished = true;
        if (s->state == ESTABLISHED)
            s->state = CLOSE_WAIT;
        else if (s->state == FIN_WAIT_1)
            s->state = CLOSING;
        else
        {
            s->state = TIME_WAIT;
            s->deadline = now + TIME_WAIT_MS;
        }
    }
    send_ack(s);
    serve_receive(s);
}

static void synchronized(socket_t *s, const uint8_t *header, const uint8_t *data, uint32_t length,
                         uint32_t now)
{
    uint8_t flags = header[13];
    uint32_t seq = net_get32(header + 4);
    uint32_t ack = net_get32(header + 8);
    uint32_t window = net_get16(header + 14);
    if (flags & RST)
    {
        if (seq == s->rcv_nxt ||
            (before(s->rcv_nxt, seq) && before(seq, s->rcv_nxt + window_of(s))))
        {
            if (s->state == TIME_WAIT || (s->closed && s->state != FAILED))
                release(s);
            else
                fail(s, NET_RESET);
        }
        return;
    }
    if (s->state == TIME_WAIT)
    {
        if (flags & FIN)
            send_ack(s);
        return;
    }
    if (flags & SYN)
    {
        send_ack(s);
        return;
    }
    if (!(flags & ACK))
        return;
    if (before(s->snd_max, ack))
    {
        send_ack(s);
        return;
    }
    if (before(s->snd_una, ack))
        acknowledged(s, ack, now);
    else if (ack == s->snd_una && !length && s->snd_max != s->snd_una && window == s->snd_wnd &&
             ++s->dupacks == 3u)
    {
        /* Three equal acknowledgements: the first unacknowledged segment got lost. */
        uint32_t flight = s->snd_max - s->snd_una;
        s->ssthresh = flight / 2u > 2u * s->mss ? flight / 2u : 2u * s->mss;
        s->cwnd = s->ssthresh;
        uint32_t resend = s->send_length < s->mss ? s->send_length : s->mss;
        if (resend)
            send_segment(s, s->snd_una, ACK, 0, resend);
        start_timer(s, now);
    }
    if (s->state == FREE)
        return;
    if (at_most(s->snd_una, ack))
        s->snd_wnd = window;
    take_data(s, seq, flags, data, length, now);
    if (s->state == FREE)
        return;
    (void)serve_send(s);
    output(s);
}

static void connecting(socket_t *s, const uint8_t *header, uint32_t header_length, uint32_t now)
{
    uint8_t flags = header[13];
    uint32_t ack = net_get32(header + 8);
    bool ack_ok = (flags & ACK) && ack == s->iss + 1u;
    if ((flags & ACK) && !ack_ok)
    {
        if (!(flags & RST))
            send_segment(s, ack, RST, 0, 0);
        return;
    }
    if (flags & RST)
    {
        if (ack_ok)
            fail(s, NET_REFUSED);
        return;
    }
    if (!(flags & SYN) || !ack_ok)
        return;
    s->rcv_nxt = net_get32(header + 4) + 1u;
    s->snd_una = ack;
    s->snd_wnd = net_get16(header + 14);
    take_mss(s, header, header_length);
    s->cwnd = 4u * s->mss;
    /* A SYN sent again would make the time ambiguous. */
    if (!s->retries)
        measure(s, now);
    s->retries = 0;
    s->timer_on = false;
    s->state = ESTABLISHED;
    send_ack(s);
    reply_open(s, 0);
}

/* The MSS a SYN offers, within what fits in one packet */
static void take_mss(socket_t *s, const uint8_t *header, uint32_t header_length)
{
    s->mss = MSS_DEFAULT;
    for (uint32_t at = TCP_HEADER; at < header_length;)
    {
        uint8_t kind = header[at];
        if (kind == 0)
            break;
        if (kind == 1)
        {
            ++at;
            continue;
        }
        if (at + 1u >= header_length || header[at + 1] < 2u || at + header[at + 1] > header_length)
            break;
        if (kind == 2 && header[at + 1] == 4u)
        {
            uint32_t offered = net_get16(header + at + 2);
            s->mss = offered < s->mss_limit ? offered : s->mss_limit;
            if (s->mss < 64u)
                s->mss = 64u;
        }
        at += header[at + 1];
    }
}

/* A SYN to a port a program listens on: a new connection answers it with SYN-ACK. */
static bool incoming(const net_ip_t *source, const net_ip_t *destination, const uint8_t *header,
                     uint32_t header_length, uint32_t now)
{
    uint16_t port = net_get16(header + 2);
    listener_t *l = 0;
    for (unsigned i = 0; i < NET_LISTEN_LIMIT && !l; ++i)
        if (listeners[i].used && listeners[i].port == port)
            l = &listeners[i];
    if (!l)
        return false;
    net_ip_t hop;
    if (inet_route(source, &hop) || !inet_local(destination))
        return true; /* no way back: dropped */
    if ((l->flags & NET_LISTEN_NEARBY) && !net_ip_same(&hop, source))
        return true; /* behind a router: as if nobody were here */
    uint32_t index = (uint32_t)(l - listeners + 1);
    socket_t *s = 0;
    unsigned waiting = 0;
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
    {
        if (sockets[i].state == FREE && !s)
            s = &sockets[i];
        else if (sockets[i].state != FREE && sockets[i].listener == index)
            ++waiting;
    }
    if (!s || waiting >= NET_LISTEN_BACKLOG)
        return true; /* the other side sends the SYN again later */
    uint16_t generation = s->generation;
    uint32_t limit = inet_mss(source);
    *s = (socket_t){.state = SYN_RECEIVED,
                    .local_port = port,
                    .remote_port = net_get16(header),
                    .generation = generation,
                    .listener = (uint8_t)index,
                    .remote = *source,
                    .local = *destination,
                    .next_hop = hop,
                    .owner = l->owner,
                    .mss_limit = limit,
                    .iss = stack_random(),
                    .rto = RTO_INITIAL,
                    .ssthresh = 0xFFFFu,
                    .rtt_start = now,
                    .deadline = now + SYN_RECEIVED_MS};
    take_mss(s, header, header_length);
    s->cwnd = 4u * s->mss;
    s->rcv_nxt = net_get32(header + 4) + 1u;
    s->snd_wnd = net_get16(header + 14);
    s->snd_una = s->iss;
    s->snd_nxt = s->iss + 1u;
    s->snd_max = s->snd_nxt;
    send_segment(s, s->iss, SYN | ACK, 0, 0);
    start_timer(s, now);
    return true;
}

/* The answer to our SYN-ACK: its acknowledgement makes the connection, which waits for
   NET_TCP_ACCEPT. */
static void handshake(socket_t *s, const uint8_t *header, const uint8_t *data, uint32_t length, uint32_t now)
{
    uint8_t flags = header[13];
    uint32_t seq = net_get32(header + 4);
    uint32_t ack = net_get32(header + 8);
    if (flags & RST)
    {
        if (seq == s->rcv_nxt)
            fail(s, NET_RESET);
        return;
    }
    if (flags & SYN)
    {
        /* our SYN-ACK got lost: the same SYN again */
        if (!(flags & ACK) && seq + 1u == s->rcv_nxt)
            send_segment(s, s->iss, SYN | ACK, 0, 0);
        return;
    }
    if (!(flags & ACK))
        return;
    if (ack != s->iss + 1u)
    {
        send_segment(s, ack, RST, 0, 0);
        return;
    }
    s->snd_una = ack;
    s->snd_wnd = net_get16(header + 14);
    if (!s->retries)
        measure(s, now);
    s->retries = 0;
    s->timer_on = false;
    s->state = ESTABLISHED;
    if (length || (flags & FIN))
        take_data(s, seq, flags, data, length, now);
    if (s->state != FREE && s->listener)
        serve_accept(&listeners[s->listener - 1u]);
}

void tcp_packet(const net_ip_t *source, const net_ip_t *destination, const uint8_t *data, uint32_t length)
{
    if (length < TCP_HEADER ||
        net_fold(net_sum(data, length, inet_pseudo_sum(source, destination, IP_TCP, length))))
        return;
    uint32_t header_length = (uint32_t)(data[12] >> 4) * 4u;
    if (header_length < TCP_HEADER || header_length > length)
        return;
    uint16_t source_port = net_get16(data);
    uint16_t destination_port = net_get16(data + 2);
    uint32_t now = stack_now();
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
    {
        socket_t *s = &sockets[i];
        if (s->state == FREE || s->state == FAILED || !net_ip_same(&s->remote, source) ||
            !net_ip_same(&s->local, destination) || s->remote_port != source_port ||
            s->local_port != destination_port)
            continue;
        if (s->state == SYN_SENT)
            connecting(s, data, header_length, now);
        else if (s->state == SYN_RECEIVED)
            handshake(s, data, data + header_length, length - header_length, now);
        else
            synchronized(s, data, data + header_length, length - header_length, now);
        return;
    }
    if ((data[13] & (SYN | ACK | RST)) == SYN && incoming(source, destination, data, header_length, now))
        return;
    send_reset(source, destination, data, length - header_length);
}

void tcp_unreachable(const net_ip_t *destination, const uint8_t *header, bool refused)
{
    uint16_t local = net_get16(header);
    uint16_t remote = net_get16(header + 2);
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
    {
        socket_t *s = &sockets[i];
        /* An established connection may get through another way; only a new one gives up. */
        if (s->state == SYN_SENT && net_ip_same(&s->remote, destination) && s->local_port == local &&
            s->remote_port == remote)
            fail(s, refused ? NET_REFUSED : NET_UNREACHABLE);
    }
}

void tcp_unreachable_hop(const net_ip_t *next_hop)
{
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
        if (sockets[i].state == SYN_SENT && net_ip_same(&sockets[i].next_hop, next_hop))
            fail(&sockets[i], NET_UNREACHABLE);
}

void tcp_address_lost(const net_ip_t *address)
{
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
        if (sockets[i].state != FREE && sockets[i].state != FAILED && net_ip_same(&sockets[i].local, address))
            fail(&sockets[i], NET_NO_ADDRESS);
}

static void expired(socket_t *s, uint32_t now)
{
    if (++s->retries > RETRY_LIMIT)
    {
        abort_connection(s, NET_TIMEOUT);
        return;
    }
    s->rto = s->rto * 2u > RTO_MAX ? RTO_MAX : s->rto * 2u;
    s->rtt_on = false;
    if (s->state == SYN_SENT || s->state == SYN_RECEIVED)
    {
        send_segment(s, s->iss, s->state == SYN_SENT ? SYN : SYN | ACK, 0, 0);
        start_timer(s, now);
        return;
    }
    uint32_t flight = s->snd_max - s->snd_una;
    if (!flight && s->snd_wnd == 0 && s->send_length)
    {
        /* A probe of one byte past the closed window; it counts as sent. */
        send_segment(s, s->snd_nxt, ACK, 0, 1);
        advance(s, 1);
        start_timer(s, now);
        return;
    }
    if (!flight)
    {
        s->timer_on = false;
        return;
    }
    /* Everything after the first unacknowledged byte goes again, the FIN too. */
    s->ssthresh = flight / 2u > 2u * s->mss ? flight / 2u : 2u * s->mss;
    s->cwnd = s->mss;
    s->snd_nxt = s->snd_una;
    s->dupacks = 0;
    s->timer_on = false;
    output(s);
    if (!s->timer_on)
        start_timer(s, now);
}

/* Connections of programs that have ended without closing them, and their attempts. */
static void sweep(void)
{
    for (unsigned i = 0; i < NET_LISTEN_LIMIT; ++i)
    {
        process_stats_t stats;
        if (listeners[i].used && !app_api->process_stats(listeners[i].owner, &stats))
            close_listener(&listeners[i]);
    }
    for (unsigned i = 0; i < GROUP_LIMIT; ++i)
    {
        process_stats_t stats;
        if (groups[i].used && !app_api->process_stats(groups[i].owner, &stats))
            groups[i].used = false;
    }
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
    {
        socket_t *s = &sockets[i];
        process_stats_t stats;
        if (s->state != FREE && !s->closed && !app_api->process_stats(s->owner, &stats))
        {
            if (s->state == FAILED || s->state == SYN_SENT)
            {
                s->group = 0;
                release(s);
            }
            else
            {
                s->closed = true;
                abort_connection(s, NET_RESET);
            }
        }
    }
}

uint32_t tcp_run(uint32_t now)
{
    if ((int32_t)(now - next_sweep) >= 0)
    {
        sweep();
        next_sweep = now + SWEEP_MS;
    }
    uint32_t next = next_sweep - now;
    for (unsigned i = 0; i < GROUP_LIMIT; ++i)
    {
        group_t *g = &groups[i];
        if (!g->used)
            continue;
        if ((int32_t)(now - g->deadline) >= 0)
        {
            for (unsigned k = 0; k < SOCKET_LIMIT; ++k)
                if (sockets[k].state == SYN_SENT && group_of(&sockets[k]) == g)
                {
                    sockets[k].group = 0;
                    release(&sockets[k]);
                }
            reply_group(g, NET_TIMEOUT, 0);
            continue;
        }
        /* the next address after the delay, or at once when nothing is on its way */
        if (g->started < g->count && ((int32_t)(now - g->next_at) >= 0 || !group_live(g)))
            advance_group(g, now);
        else if (!group_live(g))
            reply_group(g, g->error, 0);
        if (g->used && g->started < g->count)
            next = stack_sooner(next, (int32_t)(g->next_at - now) > 0 ? g->next_at - now : 0);
        if (g->used)
            next = stack_sooner(next, g->deadline - now);
    }
    for (unsigned i = 0; i < NET_LISTEN_LIMIT; ++i)
    {
        listener_t *l = &listeners[i];
        if (!l->used || !l->accept.waiting || !l->accept_timed)
            continue;
        if ((int32_t)(now - l->accept_until) >= 0)
        {
            net_tcp_accept_t reply = {.header = {.type = NET_TCP_ACCEPT, .id = l->accept.id},
                                      .listener = listener_handle(l)};
            l->accept.waiting = false;
            stack_reply(l->owner, &reply, sizeof(reply), NET_TIMEOUT);
        }
        else
            next = stack_sooner(next, l->accept_until - now);
    }
    for (unsigned i = 0; i < SOCKET_LIMIT; ++i)
    {
        socket_t *s = &sockets[i];
        if (s->state == FREE || s->state == FAILED)
            continue;
        if (s->state == SYN_RECEIVED && (int32_t)(now - s->deadline) >= 0)
        {
            s->listener = 0;
            release(s);
            continue;
        }
        if (s->receive.waiting && s->receive_timed)
        {
            if ((int32_t)(now - s->receive_until) >= 0)
            {
                net_tcp_data_t reply = {.header = {.type = NET_TCP_RECEIVE, .id = s->receive.id},
                                        .socket = handle_of(s)};
                s->receive.waiting = false;
                stack_reply(s->owner, &reply, NET_TCP_DATA_HEADER, NET_TIMEOUT);
            }
            else
                next = stack_sooner(next, s->receive_until - now);
        }
        if (s->state == SYN_SENT && (int32_t)(now - s->deadline) >= 0)
        {
            fail(s, NET_TIMEOUT);
            continue;
        }
        if (s->state == TIME_WAIT || (s->closed && (int32_t)(now - s->deadline) >= 0))
        {
            if ((int32_t)(now - s->deadline) >= 0)
            {
                if (s->state != TIME_WAIT)
                    abort_connection(s, NET_TIMEOUT);
                if (s->state != FREE)
                    release(s);
                continue;
            }
            next = stack_sooner(next, s->deadline - now);
            continue;
        }
        if (s->timer_on && (int32_t)(now - s->timer_at) >= 0)
            expired(s, now);
        if (s->state == FREE || s->state == FAILED)
            continue;
        if (s->timer_on)
            next = stack_sooner(next, s->timer_at - now);
        if (s->state == SYN_SENT || s->state == SYN_RECEIVED)
            next = stack_sooner(next, s->deadline - now);
        if (s->closed)
            next = stack_sooner(next, s->deadline - now);
    }
    return next;
}
