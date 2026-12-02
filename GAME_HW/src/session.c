#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdarg.h>

#include "debug.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "server.h"

#define QERR(MSG) qerror(session, MSG)

static void *sender_thread(void *arg) {
    session_t *session = arg;
    int failed = 0;
    for (;;) {
        char *msg = msgq_remove(&session->outbox);
        if (!msg) break;
        if (!failed) if (rio_writen(session->connfd, msg, strlen(msg)) == -1) {
            failed = 1;
            shutdown(session->connfd, SHUT_RDWR);
        }
        free(msg);
    }
    return NULL;
}

__attribute__((format(printf, 2, 3))) static void queue_reply(session_t *session, const char *fmt, ...) {
    va_list args;
    va_list copy;
    va_start(args, fmt);
    va_copy(copy, args);
    int len = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    if (len < 0) { va_end(copy); return; }
    char *msg = Malloc((size_t)len + 1);
    vsnprintf(msg, (size_t)len + 1, fmt, copy);
    va_end(copy);
    msgq_insert(&session->outbox, msg);
}

static void qerror(session_t *session, const char* error) { queue_reply(session, MSG_ERR, error); }

static void get_client_addr(int fd, char *buf, size_t cap) {

    struct sockaddr_storage addr = {0};
    socklen_t len = sizeof(addr);
    char host[NI_MAXHOST] = {0};
    char service[NI_MAXSERV] = {0};
    if (!getpeername(fd, (struct sockaddr *)&addr, &len) && (addr.ss_family == AF_INET || 
                addr.ss_family == AF_INET6) && !getnameinfo((struct sockaddr*)&addr, len, host, 
                    sizeof(host), service, sizeof(service), NI_NUMERICHOST | NI_NUMERICSERV))
            snprintf(buf, cap, "%.45s:%.5s", host, service);
    else snprintf(buf, cap, "unknown");
} 

static void handle_join(server_t *s, session_t *session, const char *name) {
    if (session->mode != SESSION_LOBBY) { QERR(ERR_ALREADY_JOINED); return; }
    int id;
    game_result_t result = game_add_tank(&s->game, name, &id);
    if (result != GAME_OK) { QERR(game_result_str(result)); return; }
    session->tank_id = id;
    strcpy(session->name, name);
    char map[FRAME_BUF_SIZE];
    game_map_text(&s->game, map, sizeof(map));
    queue_reply(session, MSG_WELCOME "%s", id, s->cfg.tick_rate, map);
    server_set_mode(s, session, SESSION_PLAYER);
    log_msg("%s joined as %s (tank %d)", session->addr, session->name, session->tank_id);
}

static void handle_watch(server_t *s, session_t *session) {
    if (session->mode != SESSION_LOBBY) { QERR(ERR_ALREADY_JOINED); return; }
    char map[FRAME_BUF_SIZE];
    game_map_text(&s->game, map, sizeof(map));
    queue_reply(session, MSG_WATCHING "%s", s->cfg.tick_rate, map);
    server_set_mode(s, session, SESSION_SPECTATOR);
    log_msg("%s joined as spectator", session->addr);
}

static void handle_move(server_t *s, session_t *session, dir_t dir) {
    if (session->mode != SESSION_PLAYER) { QERR(ERR_NOT_JOINED); return; }
    int x, y;
    game_result_t result = game_move(&s->game, session->tank_id, dir, &x, &y);
    if (result != GAME_OK) { QERR(game_result_str(result)); return; }
    queue_reply(session, MSG_OK_MOVE, x, y, game_dir_char(dir));
}

static void handle_turn(server_t *s, session_t *session, dir_t dir) {
    if (session->mode != SESSION_PLAYER) { QERR(ERR_NOT_JOINED); return; }
    game_result_t result = game_turn(&s->game, session->tank_id, dir);
    if (result != GAME_OK) { QERR(game_result_str(result)); return; }
    queue_reply(session, MSG_OK_TURN, game_dir_char(dir));
}

static void handle_fire(server_t *s, session_t *session) {
    if (session->mode != SESSION_PLAYER) { QERR(ERR_NOT_JOINED); return; }
    game_result_t result = game_fire(&s->game, session->tank_id);
    if (result != GAME_OK) { QERR(game_result_str(result)); return; }
    queue_reply(session, MSG_OK_FIRE);
}

static void handle_say(server_t *s, session_t *session, const char *text) {
    if (session->mode != SESSION_PLAYER) { QERR(ERR_NOT_JOINED); return; }
    char msg[MAX_NAME_LEN + MAX_CHAT_LEN + 16];
    snprintf(msg, sizeof(msg), MSG_CHAT, session->name, text);
    server_broadcast(s, msg, NULL);
    queue_reply(session, MSG_OK_SAY);
}

static void handle_scores(server_t *s, session_t *session) {
    char scores[FRAME_BUF_SIZE];
    game_scores(&s->game, scores, sizeof(scores));
    queue_reply(session, "%s", scores);
}

static void handle_stats(server_t *s, session_t *session) {
    game_stats_t stats;
    game_get_stats(&s->game, &stats);
    long ncmd = server_command_count(s);
    int sessions = server_session_count(s);
    queue_reply(session, MSG_STATS, stats.tick, stats.players, stats.joins, stats.leaves, stats.shots, 
            stats.hits, stats.kills, ncmd, sessions);

}

static int exec_cmd(server_t *s, session_t *session, const command_t *cmd) {
    switch(cmd->type) {
        case CMD_EMPTY: break;
        case CMD_UNKNOWN:   QERR(ERR_UNKNOWN_COMMAND);          break;
        case CMD_BAD_ARGS:  QERR(ERR_BAD_ARGS);                 break;
        case CMD_JOIN:      handle_join(s, session, cmd->arg);  break;
        case CMD_WATCH:     handle_watch(s, session);           break;
        case CMD_MOVE:      handle_move(s, session, cmd->dir);  break;
        case CMD_TURN:      handle_turn(s, session, cmd->dir);  break;
        case CMD_FIRE:      handle_fire(s, session);            break;
        case CMD_SAY:       handle_say(s, session, cmd->arg);   break;
        case CMD_SCORES:    handle_scores(s, session);          break;
        case CMD_STATS:     handle_stats(s, session);           break;
        case CMD_PING:      queue_reply(session, MSG_PONG);     break;
        case CMD_QUIT:      queue_reply(session, MSG_BYE);      return 1;
        default:            QERR(ERR_UNKNOWN_COMMAND);          break;
    }
    return 0;
}

static int discard_line(rio_t *rio) {
    char buf[MAX_LINE];
    for (;;) {
        ssize_t n = rio_readlineb(rio, buf, sizeof(buf));
        if (n <= 0) return -1;
        if (buf[n - 1] == '\n') return 0;
    }
}

static void cmd_loop(server_t *s, session_t *session) {
    rio_t rio;
    char line[MAX_LINE + 1];
    rio_readinitb(&rio, session->connfd);
    for (;;) {
        ssize_t n = rio_readlineb(&rio, line, sizeof(line));
        if (n <= 0) break;
        size_t len = (size_t)n;
        int has_newline = line[len - 1] == '\n';
        if (has_newline) { --len; if (len && line[len - 1] == '\r') --len; }
        if (len > MAX_LINE - 2) {
            server_count_command(s);
            QERR(ERR_LINE_TOO_LONG);
            if (!has_newline && discard_line(&rio) == -1) break;
            continue;
        }
        if (memchr(line, '\0', (size_t)n)) {
            server_count_command(s);
            QERR(ERR_BAD_ARGS);
            continue;
        }
        line[len] = '\0';
        command_t cmd;
        protocol_parse(line, &cmd);
        if (cmd.type == CMD_EMPTY) continue;
        server_count_command(s);
        if (exec_cmd(s, session, &cmd)) break;
    }
}

void *worker_thread(void *vargp)
{
    server_t *s = vargp;
    for (;;) {
        int connfd = sbuf_remove(&s->conns);
        if (connfd == -1) break;
        serve_client(s, connfd);
    }
    return NULL;
}

void serve_client(server_t *s, int connfd)
{
    session_t *session  = Calloc(1, sizeof(*session));
    session->connfd     = connfd;
    session->slot       = -1;
    session->tank_id    = -1;
    session->mode       = SESSION_LOBBY;
    get_client_addr(connfd, session->addr, sizeof(session->addr));
    struct timeval timeout = {.tv_sec = SEND_TIMEOUT_SEC, .tv_usec = 0 };
    if (setsockopt(connfd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == -1) {
        close(connfd);
        free(session);
        return;
    }
    msgq_init(&session->outbox, OUTBOX_SIZE);
    if (server_register(s, session) == -1) {
        msgq_deinit(&session->outbox);
        close(connfd);
        free(session);
        return;
    }
    log_msg("Connection from %s", session->addr);
    Pthread_create(&session->sender, NULL, sender_thread, session);
    cmd_loop(s, session);
    server_unregister(s, session);
    if (session->mode == SESSION_PLAYER) {
        game_remove_tank(&s->game, session->tank_id);
        log_msg("%s has left game (tank %d)", session->name, session->tank_id);
    }
    log_msg("Disconnected: %s", session->addr);
    msgq_insert(&session->outbox, NULL);
    Pthread_join(session->sender, NULL);
    close(connfd);
    msgq_deinit(&session->outbox);
    free(session);
}
#undef QERR
