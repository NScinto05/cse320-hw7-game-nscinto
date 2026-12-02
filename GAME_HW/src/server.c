#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <netinet/in.h>

#include "debug.h"
#include "global.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "server.h"

static volatile sig_atomic_t stop_signal = 0;
static volatile sig_atomic_t signal_listenfd = -1;

static void stop_handler(int signo) { 
    (void)signo; 
    int saved_errno = errno;
    stop_signal = 1; 
    if (signal_listenfd >= 0) shutdown((int)signal_listenfd, SHUT_RDWR);
    errno = saved_errno;
}

int server_init(server_t *s, const server_config_t *cfg)
{
    memset(s, 0, sizeof(*s));
    s->cfg = *cfg;
    s->listenfd = -1;
    if (game_init(&s->game, cfg->map_path, cfg->seed) == -1) return -1;
    s->listenfd = open_listenfd(cfg->port);
    if (s->listenfd == -1) { game_destroy(&s->game); return -1; }
    sbuf_init(&s->conns, SBUF_SIZE);
    s->workers = Calloc(cfg->workers, sizeof(*s->workers));
    s->sessions = Calloc(cfg->workers, sizeof(*s->sessions));
    Sem_init(&s->reg_mutex, 0, 1);
    Sem_init(&s->stats_mutex, 0, 1);
    return 0;
}

static void add_ns(struct timespec *ts, long ns) {
    ts->tv_nsec += ns;
    while (ts->tv_nsec >= 1000000000L) { ++ts->tv_sec; ts->tv_nsec -= 1000000000L; }
}

static void broadcast_gameover(server_t *s) {
    char msg[FRAME_BUF_SIZE + sizeof(MSG_GAMEOVER)];
    memcpy(msg, MSG_GAMEOVER, sizeof(MSG_GAMEOVER) - 1);
    game_scores(&s->game, msg + sizeof(MSG_GAMEOVER) - 1, sizeof(msg) - (sizeof(MSG_GAMEOVER) - 1));
    server_broadcast(s, msg, NULL);
}

static void *tick_thread(void *arg) {
    server_t *s = arg;
    char frame[FRAME_BUF_SIZE];
    long interval = 1000000000L / s->cfg.tick_rate;
    long max_ticks = (long)s->cfg.duration * s->cfg.tick_rate;
    long ticks = 0;
    struct timespec deadline;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) == -1) unix_error("clock_gettime");
    while (!server_stopping(s)) {
        add_ns(&deadline, interval);
        int rc;
        do rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL); while(rc == EINTR);
        if (rc) posix_error(rc, "clock_nanosleep");
        if (server_stopping(s)) break;
        game_tick(&s->game, frame, sizeof(frame));
        int delivered;
        int dropped = server_broadcast(s, frame, &delivered);
        server_count_frames(s, delivered, dropped);
        ++ticks;
        if (s->cfg.duration > 0 && ticks >= max_ticks) { 
            broadcast_gameover(s); 
            server_request_stop(s, 1);
            break;
        }
    }
    return NULL;
}

static int nqconn(server_t *s, int connfd) {
    sbuf_t *q = &s->conns;
    const struct timespec delay = { .tv_sec = 0, .tv_nsec = 10000000L };
    for (;;) {
        if (stop_signal || server_stopping(s)) return -1;
        if (!P_try(&q->slots)) break;
        nanosleep(&delay, NULL);
    }
    if (stop_signal || server_stopping(s)) { V(&q->slots); return -1; }
    P(&q->mutex);
    //q->buf[(++q->rear) % q-> n] = connfd;
    q->rear = (q->rear + 1) % q->n;
    q->buf[q->rear] = connfd;
    V(&q->mutex);
    V(&q->items);
    return 0;
}

static void shutdown_sessions(server_t *s) {
    P(&s->reg_mutex);
    for (int i = 0; i < s->cfg.workers; ++i) {
        session_t *session = s->sessions[i];
        if (session) shutdown(session->connfd, SHUT_RD);
    }
    V(&s->reg_mutex);
}

void server_run(server_t *s)
{
    sigset_t signals, oldmask;
    struct sigaction sa = {0};
    stop_signal = 0;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    int rc = pthread_sigmask(SIG_BLOCK, &signals, &oldmask);
    if (rc) posix_error(rc, "pthread_sigmask");
    sa.sa_handler = stop_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) == -1) unix_error("sigaction SIGINT");
    if (sigaction(SIGTERM, &sa, NULL) == -1) unix_error("sigaction SIGTERM");
    signal_listenfd = s->listenfd;
    for (int i = 0; i < s->cfg.workers; ++i) Pthread_create(&s->workers[i], NULL, worker_thread, s);
    Pthread_create(&s->ticker, NULL, tick_thread, s);
    rc = pthread_sigmask(SIG_UNBLOCK, &signals, NULL);
    if (rc) posix_error(rc, "pthread_sigmask");
    while (!stop_signal && !server_stopping(s)) {
        int connfd = accept(s->listenfd, NULL, NULL);
        if (connfd == -1) { 
            if (stop_signal || server_stopping(s)) break;
            if (errno == EINTR || errno == ECONNABORTED) continue;
            perror("accept");
            break;
        }
        if (stop_signal || server_stopping(s)) { close(connfd); break; }
        if (nqconn(s, connfd) == -1) { close(connfd); break; }
    }
    server_request_stop(s, 0);
    shutdown(s->listenfd, SHUT_RDWR);
    PRINT_SHUTDOWN();
    char scores[FRAME_BUF_SIZE];
    game_scores(&s->game, scores, sizeof(scores));
    PRINT_FINAL_SCORES_HEADER();
    printf("%s", scores);
    fflush(stdout);
    shutdown_sessions(s);
    Pthread_join(s->ticker, NULL);
    for (int i = 0; i < s->cfg.workers; ++i) sbuf_insert(&s->conns, -1);
    for (int i = 0; i < s->cfg.workers; ++i) Pthread_join(s->workers[i], NULL);
    signal_listenfd = -1;
    rc = pthread_sigmask(SIG_SETMASK, &oldmask, NULL);
    if (rc) posix_error(rc, "pthread_sigmask");
}

void server_destroy(server_t *s)
{
    if (s->listenfd >= 0) { close(s->listenfd); s->listenfd = -1; }
    sbuf_deinit(&s->conns);
    free(s->workers);
    free(s->sessions);
    s->workers = NULL;
    s->sessions = NULL;
    Sem_destroy(&s->reg_mutex);
    Sem_destroy(&s->stats_mutex);
    game_destroy(&s->game);
}

void server_request_stop(server_t *s, int wake_acceptor)
{
    P(&s->reg_mutex);
    s->stopping = 1;
    V(&s->reg_mutex);
    if (wake_acceptor) {
        struct sockaddr_in addr = {0};
        socklen_t len = sizeof(addr);
        if (!getsockname(s->listenfd, (struct sockaddr *)&addr, &len)) {
            char port[16];
            snprintf(port, sizeof(port), "%u", (unsigned int)ntohs(addr.sin_port));
            int fd = open_clientfd("127.0.0.1", port);
            if (fd >= 0) close(fd);

        }
    }
}

int server_stopping(server_t *s)
{
    P(&s->reg_mutex);
    int stopping = s->stopping;
    V(&s->reg_mutex);
    return stopping;
}

int server_register(server_t *s, session_t *session)
{
    int result = -1;
    P(&s->reg_mutex);
    if (s->stopping) goto done;
    for (int i = 0; i < s->cfg.workers; ++i) {
        if (s->sessions[i]) continue;
        session->slot = i;
        s->sessions[i] = session;
        ++s->nsessions;
        result = 0;
        break;
    }
done:   
    V(&s->reg_mutex);
    return result;
}

void server_unregister(server_t *s, session_t *session)
{
    P(&s->reg_mutex);
    int slot = session->slot;
    if (slot >= 0 && slot < s->cfg.workers && s->sessions[slot] == session) {
        s->sessions[slot] = NULL;
        --s->nsessions;
        session->slot = -1;
    }
    V(&s->reg_mutex);
}

void server_set_mode(server_t *s, session_t *session, session_mode_t mode)
{
    P(&s->reg_mutex);
    session->mode = mode;
    V(&s->reg_mutex);
}

int server_broadcast(server_t *s, const char *msg, int *delivered)
{
    int sent = 0;
    int dropped = 0;
    P(&s->reg_mutex);
    for (int i = 0; i < s->cfg.workers; ++i) {
        session_t *session = s->sessions[i];
        if (!session) continue;
        if (session->mode == SESSION_LOBBY) continue;
        char *copy = Strdup(msg);
        if (!msgq_try_insert(&session->outbox, copy)) ++sent;
        else { free(copy); ++dropped; }
    }
    V(&s->reg_mutex);
    if (delivered) *delivered = sent;
    return dropped;
}

int server_session_count(server_t *s)
{
    P(&s->reg_mutex);
    int count = s->nsessions;
    V(&s->reg_mutex);
    return count;
}

void server_count_command(server_t *s)
{
    P(&s->stats_mutex);
    ++s->commands;
    V(&s->stats_mutex);
}

void server_count_frames(server_t *s, int sent, int dropped)
{
    P(&s->stats_mutex);
    s->frames_sent      += sent;
    s->frames_dropped   += dropped;
    V(&s->stats_mutex);
}

long server_command_count(server_t *s)
{
    P(&s->stats_mutex);
    long count = s->commands;
    V(&s->stats_mutex);
    return count;
}
