#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "debug.h"
#include "game.h"

/* Built-in arena used when no map file is given (32 x 20). */
static const char *default_map_rows[] = {
    "################################",
    "#..............................#",
    "#..............................#",
    "#...####..............####.....#",
    "#......#..............#........#",
    "#......#.....####.....#........#",
    "#..............................#",
    "#..............................#",
    "#...##.......#....#.......##...#",
    "#...##.......#....#.......##...#",
    "#............#....#............#",
    "#...##.......#....#.......##...#",
    "#..............................#",
    "#..............................#",
    "#........#.....####.....#......#",
    "#........#..............#......#",
    "#.....####..............####...#",
    "#..............................#",
    "#..............................#",
    "################################",
};

static const int dx[] = {0, 1, 0, -1};
static const int dy[] = {-1, 0, 1, 0};

static void read_lock(game_t *g) {
    P(&g->rmutex);
    ++g->readcnt;
    if (g->readcnt == 1) P(&g->w);
    V(&g->rmutex);
}
static void read_unlock(game_t *g) {
    P(&g->rmutex);
    --g->readcnt;
    if (!g->readcnt) V(&g->w);
    V(&g->rmutex);
}

static void write_lock(game_t *g) { P(&g->w); }

static void write_unlock(game_t *g) { V(&g->w); }

static void append_text(char *buf, size_t cap, size_t *len, const char *fmt, ...) {
    if (!buf || !cap || *len >= cap - 1) return;

    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(buf + *len, cap - *len, fmt, args);
    va_end(args);

    if (written < 0) return;
    if ((size_t)written >= cap - *len) *len = cap - 1; else *len += (size_t)written;
}

static int find_tank(game_t *g, int id) {
    for (int i = 0; i < MAX_PLAYERS; ++i) if (g->tanks[i].in_use && g->tanks[i].id == id) return i;
    return -1;
}

static int is_floor(game_t *g, int x, int y) {
    return x >= 0 && x < g->map.w && y >= 0 && y < g->map.h && g->map.cells[y][x] == MAP_FLOOR;
}

static int cell_free(game_t *g, int x, int y) {
    return is_floor(g, x, y) && !g->occ[y][x];
}

static void add_event(game_t *g, const char *fmt, ...) {
    if (g->nevents >= MAX_EVENTS) return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(g->events[g->nevents], EVENT_TEXT_LEN, fmt, args);
    va_end(args);
    ++g->nevents;
}

static int spawn_tank(game_t *g, int slot) {
    tank_t *t = &g->tanks[slot];
    int count = 0;
    for (int y = 0; y < g->map.h; ++y) for (int x = 0; x < g->map.w; ++x) if (cell_free(g,x,y)) ++count;
    if (!count) return -1;
    int selected = rand_r(&g->seed) % count;
    for (int y = 0; y < g->map.h; ++y) for (int x = 0; x < g->map.w; ++x) {
        if (!cell_free(g, x, y)) continue;
        if (selected--) continue;
        t->x                = x;
        t->y                = y;
        t->dir              = DIR_N;
        t->hp               = MAX_HP;
        t->alive            = 1;
        t->next_move_tick   = g->tick;
        t->next_fire_tick   = g->tick;
        t->respawn_tick     = 0;
        g->occ[y][x]        = slot + 1;
        add_event(g, "SPAWN %d %d %d", t->id, x, y);
        return 0;
    }
    return -1;
}

static void remove_bullet(game_t *g, int slot) {
    bullet_t *b = &g->bullets[slot];
    if (!b->in_use) return;
    --g->tanks[b->owner_slot].bullets_active;
    memset(b, 0, sizeof(*b));
}

static void damage_tank(game_t *g, int attacker_slot, int victim_slot) {
    tank_t *attacker = &g->tanks[attacker_slot];
    tank_t *victim = &g->tanks[victim_slot];
    if (!victim->alive || attacker_slot == victim_slot) return;
    --victim->hp;
    ++attacker->hits;
    ++g->stats.hits;
    if(!victim->hp) { 
        victim->alive = 0; 
        g->occ[victim->y][victim->x] = 0; 
        ++victim->deaths;
        ++attacker->kills;
        ++g->stats.kills;
        victim->respawn_tick = g->tick + RESPAWN_TICKS;
        add_event(g, "KILL %d %d", attacker->id, victim->id);
    }
}

static int create_bullet(game_t *g, int owner_slot, int x, int y, dir_t d) {
    tank_t *owner = &g->tanks[owner_slot];
    for (int i = 0; i < MAX_BULLETS; ++i) { 
        if (g->bullets[i].in_use) continue;
        bullet_t *b     = &g->bullets[i];
        b->in_use       = 1;
        b->id           = g->next_bullet_id++;
        b->owner_slot   = owner_slot;
        b->owner_id     = owner->id;
        b->x            = x;
        b->y            = y;
        b->dir          = d;
        ++owner->bullets_active;
        return 0;
    }
    return -1;
}

static void check_tank_bullet_collision(game_t *g, int slot) {
    tank_t *t = &g->tanks[slot];
    for (int i = 0; i < MAX_BULLETS; ++i) {
        if (!t->alive) break;
        bullet_t *b = &g->bullets[i];
        if (!b->in_use) continue;
        if (b->owner_slot == slot) continue;
        if (b->x == t->x && b->y == t->y) { damage_tank(g, b->owner_slot, slot); remove_bullet(g, i); }
    }
}

static void advance_bullet(game_t *g, int slot) {
    bullet_t *b = &g->bullets[slot];
    if (!b->in_use) return;
    for (int step = 0; step < BULLET_SPEED; ++step) {
        int x = b->x + dx[b->dir];
        int y = b->y + dy[b->dir];
        if (!is_floor(g, x, y)) { remove_bullet(g, slot); return; }
        int target = g->occ[y][x] - 1;
        if (target >= 0 && target != b->owner_slot) {
            damage_tank(g, b->owner_slot, target);
            remove_bullet(g, slot);
            return;
        }

        b->x = x;
        b->y = y;
    }
}

static size_t format_frame(game_t *g, char *buf, size_t cap, int include_events) {
    if (!buf || !cap) return 0;
    size_t len      = 0;
    int ntanks      = 0;
    int nbullets    = 0;
    buf[0]          = '\0';
    for (int i = 0; i < MAX_PLAYERS; ++i) if (g->tanks[i].in_use)   ++ntanks;
    for (int i = 0; i < MAX_BULLETS; ++i) if (g->bullets[i].in_use) ++nbullets;
    int nevents     = include_events ? g->nevents : 0;
    append_text(buf, cap, &len, "FRAME %ld %d %d %d\n", g->tick, ntanks, nbullets, nevents);

    for (int i = 0; i < MAX_PLAYERS; ++i) {
        tank_t *t   = &g->tanks[i];
        if (!t->in_use) continue;
        append_text(buf, cap, &len, "T %d %s %d %d %c %d %d %d %d %d %d\n", t->id, t->name, t->x, t->y,
                game_dir_char(t->dir), t->hp, t->alive, t->kills, t->deaths, t->shots, t->hits);
    }
    for (int i = 0; i < MAX_BULLETS; ++i) {
        bullet_t *b = &g->bullets[i];
        if (!b->in_use) continue;
        append_text(buf, cap, &len, "B %d %d %d %d %c\n", b->id, b->owner_id, 
                b->x, b->y, game_dir_char(b->dir));
    }
    for (int i = 0; i < nevents; ++i) append_text(buf, cap, &len, "E %s\n", g->events[i]);
    append_text(buf, cap, &len, "END\n");
    return len;
}

static int compare_scores(const void *a, const void *b) {
    const tank_t* ta = *(const tank_t *const *)a;
    const tank_t* tb = *(const tank_t *const *)b;

    if (ta->kills   != tb->kills)   return ta->kills  > tb->kills   ? -1 : 1;
    if (ta->deaths  != tb->deaths)  return ta->deaths < tb->deaths  ? -1 : 1;
    if (ta->id      != tb->id)      return ta->id     < tb->id      ? -1 : 1;

    return 0;
}

/* ---------------------------------------------------------------------- */
/* Setup                                                                   */
/* ---------------------------------------------------------------------- */

int game_init(game_t *g, const char *map_path, unsigned int seed)
{
    memset(g, 0, sizeof(*g));
    if (map_path) { if (game_load_map(map_path, &g->map) == -1) return -1; } 
    else game_default_map(&g->map);
    g->seed = seed;
    g->next_tank_id = 1;
    g->next_bullet_id = 1;
    g->readcnt = 0;
    Sem_init(&g->rmutex, 0, 1);
    Sem_init(&g->w, 0, 1);
    return 0;
}

void game_destroy(game_t *g)
{
    Sem_destroy(&g->rmutex);
    Sem_destroy(&g->w);
}

int game_load_map(const char *path, game_map_t *m)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    memset(m, 0, sizeof(*m));
    char *line = NULL;
    //char line[MAP_MAX_W + 3];
    size_t len, capacity = 0;
    ssize_t nread;
    //while (fgets(line, sizeof(line), fp)) {
    while ((nread = getline(&line, &capacity, fp)) >= 0) {
        if (m->h >= MAP_MAX_H) goto invalid;
        len = (size_t)nread;
        //len = strlen(line);
        if (len && line[len - 1] == '\n') line[--len] = '\0';
        if (len && line[len - 1] == '\r') line[--len] = '\0';
        if (!len || len > MAP_MAX_W) goto invalid;
        if (!m->h) m->w = (int)len;
        else if ((int)len != m->w) goto invalid;
        for (size_t i = 0; i < len; ++i) if (line[i] != MAP_WALL && line[i] != MAP_FLOOR) goto invalid;
        memcpy(m->cells[m->h], line, len + 1);
        m->cells[m->h][len] = '\0';
        ++m->h;
    }
    if (ferror(fp) || !m->h) goto invalid;
    free(line);
    fclose(fp);
    return 0;
invalid:
    free(line);
    fclose(fp);
    memset(m, 0, sizeof(*m));
    return -1;
}

void game_default_map(game_map_t *m)
{
    memset(m, 0, sizeof(*m));

    m->h = sizeof(default_map_rows) / sizeof(default_map_rows[0]);
    m->w = strlen(default_map_rows[0]);

    for (int i = 0; i < m->h; ++i) strcpy(m->cells[i], default_map_rows[i]);
}

/* ---------------------------------------------------------------------- */
/* Writers                                                                 */
/* ---------------------------------------------------------------------- */

game_result_t game_add_tank(game_t *g, const char *name, int *id_out)
{
    game_result_t result = GAME_OK;
    int slot = -1;

    write_lock(g);

    if (!game_valid_name(name)) { result = GAME_ERR_BAD_NAME; goto done; }

    for (int i = 0; i < MAX_PLAYERS; ++i) {
        if (g->tanks[i].in_use) { 
            if (!strcmp(g->tanks[i].name, name)) { result = GAME_ERR_NAME_TAKEN; goto done; } 
        } else if (slot == -1) slot = i;
    }
    if (slot == -1) { result = GAME_ERR_FULL; goto done; }

    tank_t *t = &g->tanks[slot];
    memset(t, 0, sizeof(*t)); 
    t->in_use = 1;
    t->id = g->next_tank_id++;
    t->dir = DIR_N;
    strcpy(t->name, name);
    ++g->stats.players;
    ++g->stats.joins;
    add_event(g, "JOIN %d %s", t->id, t->name);
    if (spawn_tank(g, slot) == -1) { t->alive = 0; t->hp = 0; t->respawn_tick = g->tick; }
    else check_tank_bullet_collision(g, slot);
    if (id_out) *id_out = t->id;
done: write_unlock(g); return result;
}

game_result_t game_remove_tank(game_t *g, int id)
{
    write_lock(g);

    int slot = find_tank(g, id);
    if (slot == -1) { write_unlock(g); return GAME_ERR_NO_TANK; }

    tank_t *t = &g->tanks[slot];
    if (t->alive) g->occ[t->y][t->x] = 0;

    for (int i = 0; i < MAX_BULLETS; ++i) if (g->bullets[i].in_use && g->bullets[i].owner_slot == slot)
        remove_bullet(g, i);

    add_event(g, "LEAVE %d", t->id);

    memset(t, 0, sizeof(*t));
    --g->stats.players;
    ++g->stats.leaves;

    write_unlock(g);
    return GAME_OK;
}

game_result_t game_move(game_t *g, int id, dir_t d, int *x_out, int *y_out)
{
    game_result_t result = GAME_OK;
    write_lock(g); 
    int slot                    = find_tank(g, id);
    if (slot == -1) { result = GAME_ERR_NO_TANK; goto done; }
    tank_t *t                   = &g->tanks[slot];
    if (!t->alive) { result = GAME_ERR_DEAD; goto done; }
    if (g->tick < t->next_move_tick) { result = GAME_ERR_COOLDOWN; goto done; }
    t->dir                      = d;
    int x = t->x + dx[d], y     = t->y + dy[d];
    if (!cell_free(g, x, y)) { result = GAME_ERR_BLOCKED; goto done; }
    g->occ[t->y][t->x]          = 0;
    t->x                        = x;
    t->y                        = y;
    g->occ[y][x]                = slot + 1;
    t->next_move_tick           = g->tick + MOVE_COOLDOWN_TICKS;
    check_tank_bullet_collision(g, slot);
    if (x_out) *x_out           = x;
    if (y_out) *y_out           = y;
done: write_unlock(g); return result;
}

game_result_t game_turn(game_t *g, int id, dir_t d)
{
    game_result_t result = GAME_OK;
    write_lock(g);
    int slot = find_tank(g, id);
    if (slot == -1) { result = GAME_ERR_NO_TANK; goto done; }
    tank_t *t = &g->tanks[slot];
    if (!t->alive) { result = GAME_ERR_DEAD; goto done; }
    t->dir = d;
done: write_unlock(g); return result;
}

game_result_t game_fire(game_t *g, int id)
{
    game_result_t result = GAME_OK;
    write_lock(g);
    int slot = find_tank(g, id);
    if (slot == -1) { result = GAME_ERR_NO_TANK; goto done; }
    tank_t *t = &g->tanks[slot];
    if (!t->alive) { result = GAME_ERR_DEAD; goto done; }
    if (g->tick < t->next_fire_tick) { result = GAME_ERR_COOLDOWN; goto done; }
    if (t->bullets_active >= MAX_BULLETS_PER_TANK) { result = GAME_ERR_NO_AMMO; goto done; }
    int x = t->x + dx[t->dir];
    int y = t->y + dy[t->dir];
    ++t->shots;
    ++g->stats.shots;
    t->next_fire_tick = g->tick + FIRE_COOLDOWN_TICKS;
    if (!is_floor(g, x, y)) goto done;
    if (g->occ[y][x]) { damage_tank(g, slot, g->occ[y][x] - 1); goto done; }
    if (create_bullet(g, slot, x, y, t->dir) == -1) {
        --t->shots;
        --g->stats.shots;
        t->next_fire_tick = g->tick;
        result = GAME_ERR_NO_AMMO;
    }
done: write_unlock(g); return result;
}

size_t game_tick(game_t *g, char *frame, size_t cap)
{
    size_t len              = 0;
    write_lock(g);
    ++g->tick;
    g->stats.tick           = g->tick;
    for (int i = 0; i < MAX_BULLETS; ++i) if (g->bullets[i].in_use) advance_bullet(g, i);
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        tank_t *t           = &g->tanks[i];
        if (!t->in_use || t->alive) continue;
        if (g->tick >= t->respawn_tick) if (!spawn_tank(g, i)) check_tank_bullet_collision(g, i);
    }
    if (frame && cap) len   = format_frame(g, frame, cap, 1);
    g->nevents              = 0;
    write_unlock(g);
    return len; 
}

game_result_t game_place_tank(game_t *g, int id, int x, int y, dir_t d)
{
    game_result_t result = GAME_OK;
    write_lock(g);
    int slot = find_tank(g, id);
    if (slot == -1) { result = GAME_ERR_NO_TANK; goto done; }
    tank_t *t = &g->tanks[slot]; 
    if (!is_floor(g, x, y)) { result = GAME_ERR_BLOCKED; goto done; }
    if (g->occ[y][x] && g->occ[y][x] != slot + 1) { result = GAME_ERR_BLOCKED; goto done; }
    if (t->alive) g->occ[t->y][t->x] = 0;
    t->x                = x;
    t->y                = y;
    t->dir              = d;
    t->alive            = 1;
    t->hp               = MAX_HP;
    t->next_move_tick   = g->tick;
    t->next_fire_tick   = g->tick;
    t->respawn_tick     = 0;
    g->occ[y][x]        = slot + 1;
done: write_unlock(g); return result;
}

/* ---------------------------------------------------------------------- */
/* Readers                                                                 */
/* ---------------------------------------------------------------------- */

size_t game_snapshot(game_t *g, char *buf, size_t cap)
{
    read_lock(g);
    size_t len = format_frame(g, buf, cap, 0);
    read_unlock(g);
    return len;
}

size_t game_scores(game_t *g, char *buf, size_t cap)
{
    if (!buf || !cap) return 0;
    const tank_t *scores[MAX_PLAYERS];
    int count   = 0;
    size_t len  = 0;
    read_lock(g);
    buf[0]      = '\0';
    for (int i = 0; i < MAX_PLAYERS; ++i) if (g->tanks[i].in_use) scores[count++] = &g->tanks[i];
    qsort(scores, count, sizeof(scores[0]), compare_scores);
    append_text(buf, cap, &len, "SCORES %d\n", count);
    for (int i = 0; i < count; ++i) {
        const tank_t *t = scores[i];
        append_text(buf, cap, &len, "S %d %s %d %d %d %d\n", 
                t->id, t->name, t->kills, t->deaths, t->shots, t->hits);
    }
    append_text(buf, cap, &len, "END\n");
    read_unlock(g);
    return len;
}

void game_get_stats(game_t *g, game_stats_t *out)
{
    read_lock(g);
    *out = g->stats;
    read_unlock(g);
}

game_result_t game_get_tank(game_t *g, int id, tank_t *out)
{
    read_lock(g);
    int slot = find_tank(g, id);
    if (slot == -1) { read_unlock(g); return GAME_ERR_NO_TANK; }

    *out = g->tanks[slot];
    read_unlock(g);
    return GAME_OK;
}

size_t game_map_text(game_t *g, char *buf, size_t cap)
{
    if (!buf || !cap) return 0;
    size_t len = 0;
    buf[0] = '\0';
    append_text(buf, cap, &len, "MAP %d %d\n", g->map.w, g->map.h);
    for (int i = 0; i < g->map.h; ++i) append_text(buf, cap, &len, "%s\n", g->map.cells[i]);
    append_text(buf, cap, &len, "END\n");
    return len;
}

int game_check_invariants(game_t *g, char *why, size_t cap)
{
    const char *reason              = NULL;
    int bullet_counts[MAX_PLAYERS]  = {0};
    int players                     = 0;
    long shots, hits, kills, deaths;
    shots = hits = kills = deaths   = 0;
    read_lock(g);
    if (why && cap) why[0] = '\0';
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        const tank_t *t = &g->tanks[i];
        if (!t->in_use) continue;
        if (t->kills < 0 || t->deaths < 0 || t->hits < t->kills || t->shots < t->hits) 
                                        { reason = "Invalid individual tank counters"; goto invalid; }
        ++players;
        shots   += t->shots;
        hits    += t->hits;
        kills   += t->kills;
        deaths  += t->deaths;
        if (t->alive) {
            if (!is_floor(g, t->x, t->y))     { reason = "Live tank is not on floor";  goto invalid; }
            if (g->occ[t->y][t->x] != i + 1)  { reason = "Tank occupancy mismatch";    goto invalid; }
            if (t->hp <= 0 || t->hp > MAX_HP) { reason = "Invalid live tank HP";       goto invalid; }
        } else if (t->hp != 0)                { reason = "Dead tank has nonzero HP";   goto invalid; }
    }
    for (int y = 0; y < MAP_MAX_H; ++y) for (int x = 0; x < MAP_MAX_W; ++x) {
        int occ         = g->occ[y][x]; 
        if (!occ) continue;
        if (occ < 1 || occ > MAX_PLAYERS)     { reason = "Invalid occupancy slot";     goto invalid; }
        if (!is_floor(g, x, y))               { reason = "Occupied cell is not floor"; goto invalid; }
        const tank_t *t = &g->tanks[occ - 1];
        if (!t->in_use || !t->alive)  { reason = "Occupancy references inactive tank"; goto invalid; }
        if (t->x != x || t->y != y)       { reason = "Occupancy coordinates mismatch"; goto invalid; }
    }
    for (int i = 0; i < MAX_BULLETS; ++i) {
        const bullet_t *b = &g->bullets[i];
        if (!b->in_use) continue;
        if (!is_floor(g, b->x, b->y))         { reason = "Bullet is not on floor";     goto invalid; }
        if (b->owner_slot < 0 || b->owner_slot >= MAX_PLAYERS) 
                                               { reason = "Invalid bullet owner slot"; goto invalid; }
        const tank_t *owner = &g->tanks[b->owner_slot];
        if (!owner->in_use || owner->id != b->owner_id) 
                                             { reason = "Bullet owner does not exist"; goto invalid; }
        ++bullet_counts[b->owner_slot];
    }
    for (int i = 0; i < MAX_PLAYERS; ++i) {
        const tank_t *t = &g->tanks[i];
        if (!t->in_use) continue;
        if (t->bullets_active != bullet_counts[i]) {reason = "Active bullet count mismatch"; goto invalid;}
        if (bullet_counts[i] > MAX_BULLETS_PER_TANK) {reason="Tank exceeds ammunition limit";goto invalid;}
    }
    if (g->stats.players != players) { reason = "Player count mismatch"; goto invalid; }
    if (g->stats.tick != g->tick) { reason = "Tick counter mismatch"; goto invalid; }
    if (g->stats.kills < 0 || g->stats.kills > g->stats.hits || g->stats.hits > g->stats.shots) 
                                                    { reason = "Invalid lifetime counters"; goto invalid; }

    if (g->stats.joins < 0 || g->stats.leaves < 0 || g->stats.leaves > g->stats.joins 
            || g->stats.joins - g->stats.leaves != players) 
                        { reason = "Join/leave counter mismatch"; goto invalid; }

    if (shots > g->stats.shots || hits > g->stats.hits || kills > g->stats.kills || 
            deaths > g->stats.kills) { reason = "Player counters exceed lifetime counters"; goto invalid; }

    if (g->stats.leaves == 0 && (shots != g->stats.shots || hits != g->stats.hits ||kills != g->stats.kills          || kills != deaths)) { reason = "Player statistics mismatch"; goto invalid; }

    read_unlock(g);
    return 0;

invalid: 
    if (why && cap) snprintf(why, cap, "%s", reason);
    read_unlock(g);
    return -1;


}

/* ---------------------------------------------------------------------- */
/* Helpers                                                                 */
/* ---------------------------------------------------------------------- */

int game_valid_name(const char *name)
{
    if (!name) return 0;
    size_t len = strlen(name);
    if (!len || len > MAX_NAME_LEN) return 0;
    for (size_t i = 0; i < len; ++i) {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || 
                    (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

char game_dir_char(dir_t d)
{
    switch (d) {
        case DIR_N: return 'N';
        case DIR_E: return 'E';
        case DIR_S: return 'S';
        case DIR_W: return 'W';
        default:    return '?';
    }
}

int game_parse_dir(const char *s, dir_t *out)
{
    if (!s || !out || !s[0] || s[1]) return -1; 

    switch (s[0]) {
        case 'N': case 'n': *out = DIR_N; break;
        case 'E': case 'e': *out = DIR_E; break;
        case 'S': case 's': *out = DIR_S; break;
        case 'W': case 'w': *out = DIR_W; break;
        default: return -1;
    }
    return 0;
}

const char *game_result_str(game_result_t r)
{
    switch (r) {
        case GAME_OK:             return "OK";
        case GAME_ERR_FULL:       return "FULL";
        case GAME_ERR_NAME_TAKEN: return "NAME_TAKEN";
        case GAME_ERR_BAD_NAME:   return "BAD_NAME";
        case GAME_ERR_NO_TANK:    return "NO_TANK";
        case GAME_ERR_DEAD:       return "DEAD";
        case GAME_ERR_COOLDOWN:   return "COOLDOWN";
        case GAME_ERR_BLOCKED:    return "BLOCKED";
        case GAME_ERR_NO_AMMO:    return "NO_AMMO";
        default:                  return "UNKNOWN";
    }
}
