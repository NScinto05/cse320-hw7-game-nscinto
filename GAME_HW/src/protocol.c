#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "protocol.h"

void protocol_parse(const char *line, command_t *cmd)
{
    char buf[MAX_LINE];
    char *saveptr, *keyword, *arg;

    static const struct { const char *name; command_type_t type; } commands[] = {
        {"JOIN", CMD_JOIN}, {"WATCH", CMD_WATCH}, {"MOVE", CMD_MOVE}, {"TURN", CMD_TURN},  
        {"FIRE", CMD_FIRE}, {"SAY", CMD_SAY},  {"SCORES", CMD_SCORES},  {"STATS", CMD_STATS}, 
        {"PING", CMD_PING}, {"QUIT", CMD_QUIT} 
    };

    memset(cmd, 0, sizeof(*cmd)); 
    if (!line) { cmd->type = CMD_EMPTY; return; }
    const char *p = line;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (!*p) { cmd->type = CMD_EMPTY; return; }
    
    size_t len = strlen(line);
    if (len >= sizeof(buf)) { cmd->type = CMD_BAD_ARGS; return; }
    
    memcpy(buf, line, len + 1);

    while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n')) buf[--len] = '\0';

    keyword = strtok_r(buf, " \t", &saveptr);

    if(!keyword) { cmd->type = CMD_EMPTY; return; }

    cmd->type = CMD_UNKNOWN;

    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) 
        if (!strcasecmp(keyword, commands[i].name)) { cmd->type = commands[i].type; break; }

    switch (cmd->type) {
        case CMD_UNKNOWN: return;
        case CMD_JOIN: 
            arg = strtok_r(NULL, " \t", &saveptr);
            if (!arg || strtok_r(NULL, " \t", &saveptr)) { cmd->type = CMD_BAD_ARGS; return; }
            strcpy(cmd->arg, arg);
            return;

        case CMD_MOVE:
        case CMD_TURN:
            arg = strtok_r(NULL, " \t", &saveptr);
            if (!arg || game_parse_dir(arg, &cmd->dir) == -1 || strtok_r(NULL, " \t", &saveptr))
                    cmd->type = CMD_BAD_ARGS;
            return;

        case CMD_SAY:
            arg = saveptr;
            while (*arg == ' ' || *arg == '\t') arg++;
            len = strlen(arg);
            if (!len || len > MAX_CHAT_LEN) { cmd->type = CMD_BAD_ARGS; return; }
            strcpy(cmd->arg, arg);
            return;

        default:
            if (strtok_r(NULL, " \t", &saveptr)) cmd->type = CMD_BAD_ARGS;
            return;
    }
}
