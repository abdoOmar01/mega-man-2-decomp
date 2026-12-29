/* Smooth and wide pictures.
 *
 * The original 256x240 picture is still produced exactly. A new one is put together
 * from it, from the map in the ROM and from the sprites as the game wanted them: with
 * their full positions, always in the same order, before it drops what does not fit
 * on the NES screen. Screens that are no part of a stage are continued sideways.
 *
 * The map (see tools/rooms.py): each stage is one row of screens, cut into rooms.
 * Positions are pixels in that row. "at" is the distance from the left edge of the
 * wide picture to that of the original one.
 */
#include <stdlib.h>
#include <string.h>
#include "nes.h"
#include "runtime.h"
#include "wide.h"
#include "funcs.h"
#include "decomp.h"

int wide_width = NES_W;
uint32_t wide_fb[WIDE_MAX * NES_H];
int wide_in_room;
int wide_no_sprites;
FILE *wide_sprite_log;
long wide_checked, wide_mismatched;
long wide_frames, wide_late;    /* pictures of rooms; those for which the game was not done in time */

/* game variables */
#define DRAW_X 0x00
#define DRAW_Y 0x01
#define TURNED 0x02
#define OTHER_COLORS 0x03       /* of an object that was hit, or 0 */
#define PIECES 0x04
#define SPRITES 0x06            /* bytes of the sprite list that are used */
#define FRAMES 0x1C
#define CAMERA_X 0x1F
#define CAMERA_SCREEN 0x20
#define STAGE 0x2A
#define OBJECT 0x2B             /* the object that is being moved */
#define EXIT_TO 0x37            /* the way to the next room: 1 up, 3 down, others: to the right */
#define DIRECTION 0x42          /* b6 = the camera moved to the right */
#define BLINKING 0x4B
#define ABOVE 0xF9              /* Mega Man is above or below the picture */
#define OTHER_CAMERA 0xB6       /* the background is a boss, and moves with it: down, -, right, right (high) */
#define OAM 0x200
#define TYPE 0x400
#define FLAGS 0x420             /* b7 = in use, b6 = turned, b5 = not shown (enemies) */
#define SCREEN_OF 0x440
#define X_OF 0x460
#define Y_OF 0x4A0
#define SLOTS 32
#define FIRST_ENEMY 16

#define SCREEN 256

/* the original game has its sprite limits and its slowdown: leave everything as it is */
static int improved(void) { return (smooth || wide_width > NES_W) && !suspended; }

/* as it was when the picture began */
static struct { int camera, up_down, slide, to, other, space; } now;

/* ---- the map ---- */
#define SCREENS 0x40
#define ROOMS 0x30
#define EXIT_RIGHT 1

static struct {
    int stage;                      /* + 1 */
    int bank, rooms;
    const uint8_t *rom;             /* the bank */
    struct { int first, last, exits; } room[ROOMS];
    uint8_t room_of[SCREENS];
} map;

/* the room of the last enemy, which turns into space when the fight begins; its stars also fly through the last one */
enum { SPACE_STAGE = 13, SPACE_SCREEN = 31, BOSS_PHASE = 0xB1, BOSS_FIGHTS = 2, STAR = 0x70 };
enum { TELEPORTERS = 12, MACHINE = 41 };    /* a stage, and the screen of the machine */

static void load_map(void) {
    if (map.stage == ram[STAGE] + 1) return;
    map.stage = ram[STAGE] + 1;
    map.bank = ram[STAGE] & 7;
    map.rom = prg_rom + map.bank * 0x4000;
    map.rooms = 0;
    memset(map.room_of, 0, sizeof map.room_of);
    for (int s = 0; s < SCREENS && map.rooms < ROOMS; map.rooms++) {
        int b = map.rom[0x3400 + map.rooms], n = map.rooms;
        if (b == 0xFF) break;
        if (ram[STAGE] >= 8 && n == map.rom[0x3B33]) s = map.rom[0x3B39];     /* in the last stage two screens are left out before it */
        map.room[n].first = s;
        map.room[n].exits = b >> 5;
        for (int i = 0; i <= (b & 31) && s < SCREENS; i++) map.room_of[s++] = n;
        map.room[n].last = s - 1;
    }
    /* the teleporter that appears after the eight robots leads to two more */
    for (int s = MACHINE - 1; ram[STAGE] == TELEPORTERS && s <= MACHINE; s++) {
        map.room[map.rooms].first = map.room[map.rooms].last = s;
        map.room[map.rooms].exits = 0;
        map.room_of[s] = map.rooms++;
    }
}

static int room_of(int screen) { return map.room_of[screen < 0 ? 0 : screen >= SCREENS ? SCREENS - 1 : screen]; }

/* A room whose exit is on the right is followed by the next one without a gap: both can be seen at once.
 * -> pixels where such a row of rooms begins and ends */
static void row_around(int screen, int *left, int *right) {
    int a = room_of(screen), b = a;
    while (a > 0 && map.room[a - 1].exits == EXIT_RIGHT) a--;
    while (b < map.rooms - 1 && map.room[b].exits == EXIT_RIGHT) b++;
    *left = map.room[a].first * SCREEN;
    *right = (map.room[b].last + 1) * SCREEN;
}

/* The wide picture stays inside the room, or stands still if that is narrower. */
static int place_in(int room, int camera) {
    int left = -(wide_width - NES_W) / 2;
    int first = map.room[room].first * SCREEN - camera, last = (map.room[room].last + 1) * SCREEN - camera;
    if (last - first <= wide_width) left = first - (wide_width - (last - first)) / 2;
    else {
        if (left > last - wide_width) left = last - wide_width;
        if (left < first) left = first;
    }
    return -left;
}

/* Between two rooms it slides from the one's place to the other's. */
static int place(int camera) {
    int screen = camera >> 8, part = camera & 255, a = room_of(screen), b = part ? room_of(screen + 1) : a;
    if (a == b) return place_in(a, camera);
    return (place_in(a, screen * SCREEN) * (256 - part) + place_in(b, (screen + 1) * SCREEN) * part + 128) >> 8;
}

static int block_at(int screen, int bx, int by) { return map.rom[0x500 + (screen & 63) * 64 + bx * 8 + by]; }

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }

/* Palette indexes of the lines y0 to y1 - 1. The row of the map that a line shows is row[y]. */
/* A boss that is made of background is loaded over the tiles of the stage, with other colors. The room before it, which
 * only the wide picture still shows, keeps those it had when he left it. */
#define OLD 0x40                    /* a pixel in old colors */
static struct { uint8_t valid, tiles[0x1000]; uint32_t colors[16]; } old;
static uint32_t last_colors[16];
static int tiles_at(void) { return (ppu_frame()->line_ctrl[120] & 0x10) << 8; }

#define SCENERY 6                   /* columns on each side, see tools/scenery.py */
extern const uint8_t scenery[8][ROOMS][2][SCENERY][8], scenery_mirrored[8][ROOMS][2];

/* The block in a column of the row of rooms from left to right, or beside it. mirror: it is to be drawn from right to left. */
static int block_in(int col, int by, int left, int right, int *mirror) {
    *mirror = 0;
    if (col * 32 >= left && col * 32 < right) return block_at(col >> 3, col & 7, by);
    int side = col * 32 >= right, away = side ? col - right / 32 : left / 32 - 1 - col, end = room_of(side ? (right >> 8) - 1 : left >> 8);
    *mirror = scenery_mirrored[map.bank][end][side] ? 31 : 0;
    return scenery[map.bank][end][side][away < SCENERY ? away : SCENERY - 1][by];
}

static void draw_map(uint8_t *out, int camera, int at, int y0, int y1, const int *row) {
    const ppu_frame_t *f = ppu_frame();
    int left, right;
    row_around(camera >> 8, &left, &right);
    int replaced = old.valid && memcmp(old.tiles, chr_ram + tiles_at(), sizeof old.tiles), here = map.room[room_of(camera >> 8)].first;
    for (int col = floor_div(camera - at, 32); col * 32 < camera - at + wide_width; col++) {
        int x0 = col * 32 - (camera - at), side = col * 32 < left ? 0 : col * 32 >= right ? 1 : -1;
        uint8_t block[8];
        int mirror;
        for (int by = 0; by < 8; by++) block[by] = block_in(col, by, left, right, &mirror);
        for (int y = y0; y < y1; y++) {
            int r = row[y], b = block[r >> 5], half = r >> 4 & 1;
            uint8_t *line = out + y * wide_width;
            for (int q = 0; q < 4; q++) {           /* tiles from left to right */
                int square = map.rom[b * 4 + (q >> 1) * 2 + half];
                int tile = (square * 4 + (q & 1) * 2 + (r >> 3 & 1)) & 255;
                int palette = map.rom[0x400 + b] >> (half * 4 + (q >> 1) * 2) & 3;
                if (side < 0 && now.slide && (col >> 3 == camera >> 8 || col >> 3 == (camera >> 8) + 1)) {     /* these two are there: with open doors */
                    int there = ppu_tile((col * 4 + q) & 63, r >> 3);
                    tile = there & 255, palette = there >> 8;
                }
                const uint8_t *t = chr_ram + ((f->line_ctrl[y] & 0x10) << 8 | tile << 4 | (r & 7));
                int as_before = replaced && (side >= 0 || col >> 3 < here) ? OLD : 0;
                if (as_before) t = old.tiles + (tile << 4 | (r & 7));
                for (int i = 0; i < 8; i++) {
                    int x = x0 + ((q * 8 + i) ^ mirror), p = (t[0] >> (7 - i) & 1) | (t[8] >> (7 - i) & 1) << 1;
                    if (x >= 0 && x < wide_width) line[x] = (p ? palette << 2 | p : 0) | as_before;
                }
            }
        }
    }
}

/* ---- sprites ---- */
/* The game puts the objects into its list of 64 sprites forwards on one frame and backwards on the
 * next, so that on a crowded line each is missing only half of the time. We keep all of them, and
 * always in the same order. */
enum { IN_ROOM, AT_LEFT_EDGE, IN_MIDDLE };
typedef struct {
    int16_t x, y;                   /* in the original picture */
    uint8_t tile, attr, object;
    uint8_t fixed;                  /* the energy bars and the score do not move with the room */
    int16_t entry;                  /* where it is in the game's list, or -1 */
    int16_t from, to;               /* it is seen only between these */
} sprite_t;
#define MAX_SPRITES 512
#define NO_OBJECT 32
typedef struct { int count; uint32_t wanted; sprite_t s[MAX_SPRITES]; } list_t;
static list_t making, shown;
static uint8_t made[256];           /* the game's list when it was finished */

static void add_sprite(sprite_t s) { if (making.count < MAX_SPRITES) making.s[making.count++] = s; }

/* the list is made anew */
/* objects the game means to show, for tools/flicker.py: not Mega Man blinking after a hit, no hidden ones */
static uint32_t wanted(void) {
    uint32_t all = 0;
    for (int i = 0; i < SLOTS; i++)
        if ((ram[FLAGS + i] & 0x80) && !(i >= FIRST_ENEMY && (ram[FLAGS + i] & 0x20)) && !(i == 0 && (ram[BLINKING] || ram[ABOVE]))) all |= 1u << i;
    return all;
}

void hook_sprites_begin(void) {
    if (suspended) return;
    making.count = 0;
    making.wanted = wanted();
}
void hook_sprites_end(void) { if (!suspended) memcpy(made, ram + OAM, sizeof made); }

static int moving_up_down;          /* the picture goes to a room above or below: 1 or 3 */
static int sliding;                 /* ...to any other room: the screen of an object is not right then */

/* where an object is in the original picture */
static int full_x(int slot) {
    int near = (uint8_t)(ram[X_OF + slot] - ram[CAMERA_X]);
    if (slot == 0 || sliding) return near;
    return near + (int8_t)(ram[SCREEN_OF + slot] - ram[CAMERA_SCREEN] - (ram[X_OF + slot] < ram[CAMERA_X])) * SCREEN;
}

/* ---- enemies up to the edges of the wide picture ---- */
/* The game makes enemies, removes them and lets things hit each other as far as the original
 * picture reaches. These hooks put the wide one in its place, inside the room. The flags they
 * set are those of the comparison just before a branch of the game. */
#define STAGES 14
long wide_refused;                  /* enemies that had to wait because there were 16 already */

static int widened(void) { return wide_width > NES_W && !suspended && ram[STAGE] < STAGES; }

typedef struct { int left, right, first, end; } view_t;     /* the picture and the room, in pixels of the stage */
static int camera_now(void) { return ram[CAMERA_SCREEN] * SCREEN + ram[CAMERA_X]; }
static view_t view(void) {
    load_map();
    int camera = camera_now(), room = room_of(camera >> 8), left = camera - place(camera);
    return (view_t){left, left + wide_width, map.room[room].first * SCREEN, (map.room[room].last + 1) * SCREEN};
}
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
/* An enemy begins a little outside the picture and is removed further out, so that it does not do both in turn. */
static int begin_left(void) { view_t v = view(); return most(v.left - 16, v.first); }
static int begin_right(void) { view_t v = view(); return least(v.right + 16, v.end - 1); }

static int cleared, rooms_entered;  /* for tools/appear.py: a room is entered when its first enemies are made */
void hook_room_cleared(void) { if (!suspended) cleared = 1; }
void hook_stage_loaded(void) { if (!suspended) old.valid = 0; }

/* The game goes through its two lists, enemies and items, from the last one made to the edge of the picture. */
enum { ENEMIES, ITEMS };
static int refused[2];              /* no slot for the last one: it stays the next */
void hook_edges(void) {             /* $0A = left, $08 = right */
    refused[ENEMIES] = refused[ITEMS] = 0;
    if (!suspended && cleared) { cleared = 0; rooms_entered++; }
    if (!widened()) return;
    int left = begin_left(), right = begin_right();
    ram[0x0A] = left, ram[0x0B] = left >> 8;
    ram[0x08] = right, ram[0x09] = right >> 8;
}
static void no_slot(int list) { if (widened() && fC) { refused[list] = 1; wide_refused++; } }
void hook_no_slot(void) { no_slot(ENEMIES); }
void hook_no_slot_item(void) { no_slot(ITEMS); }
void hook_enemy_left(void) { if (refused[ENEMIES]) fC = 0; }        /* the end of the list, for now */
void hook_enemy_right(void) { if (refused[ENEMIES]) fC = 0; }
void hook_item_left(void) { if (refused[ITEMS]) fC = 0; }
void hook_item_right(void) { if (refused[ITEMS]) fC = 0; }
void hook_enemy_left_next(void) { if (refused[ENEMIES]) ram[0x48]++; }
void hook_enemy_right_next(void) { if (refused[ENEMIES]) ram[0x49]--; }
void hook_item_left_next(void) { if (refused[ITEMS]) ram[0x4C]++; }
void hook_item_right_next(void) { if (refused[ITEMS]) ram[0x4D]--; }

/* The game makes the first enemies of a stage when Mega Man has landed, and only those on one side of the camera.
 * But in the wide picture all can be seen at once, so they are there before he arrives. */
#define MAKE_ENEMIES 0xD658
#define ALL_BOSSES 12               /* a stage where the game does not look for enemies */
void hook_stage_begins(void) {
    if (!widened() || ram[STAGE] == ALL_BOSSES) return;
    uint8_t a = rA, x = rX, y = rY, p = get_p(0), direction = ram[DIRECTION];
    c_depth++;                      /* (no save state in between) */
    ram[DIRECTION] = 0;
    call_6502(MAKE_ENEMIES);
    ram[DIRECTION] = 0x40;
    call_6502(MAKE_ENEMIES);
    c_depth--;
    ram[DIRECTION] = direction;
    rA = a, rX = x, rY = y;
    set_p(p);
}

/* Where those begin that fly in from the side: outside the picture. If the room ends sooner, then in its wall. */
static int side_left(view_t v) { return most(v.left - 8, v.first); }
static int side_right(view_t v) { return least(v.right + 8, v.end - 1); }
void hook_from_the_side(void) {     /* X = 0: from the right */
    if (!widened()) return;
    int x = rX ? side_left(view()) : side_right(view());
    ram[X_OF + FIRST_ENEMY + rY] = x;
    rA = x >> 8;
}

static int inside(int slot, int margin) {
    view_t v = view();
    int x = ram[SCREEN_OF + slot] << 8 | ram[X_OF + slot];
    return x >= most(v.left - margin, v.first) && x < least(v.right + margin, v.end);
}
/* Who is removed. The flags are those of: the screen is another one; it is too far to the left; to the right. */
static int stays(int slot) { return inside(slot, slot < FIRST_ENEMY ? 8 : 32); }
void hook_other_screen(void) { if (widened()) fZ = stays(rX); }
void hook_too_far_left(void) { if (widened()) fC = 1; }
void hook_too_far_right(void) { if (widened()) fC = 0; }
void hook_still_seen(void) { if (widened()) fZ = stays(ram[OBJECT]); }
void hook_shot_seen(void) { if (widened()) fC = fZ = stays(rX); }
void hook_part_seen(void) { if (widened()) fZ = inside(FIRST_ENEMY + rY, 32); }

/* Distances are calculated from the camera in 8 bits. Here is the whole one, but at most 255. */
static int distance(int a, int b) { int d = full_x(a) - full_x(b); return d > 255 ? 255 : d < -255 ? -255 : d; }
void hook_hits_player(void) { if (widened()) rA = abs(distance(0, rX)); }
void hook_hits_shot(void) {         /* the shot is where it was before it moved */
    if (!widened()) return;
    int shot = full_x(rX);
    shot += (int8_t)(ram[0x6E0 + rX] - (uint8_t)shot);
    int d = abs(full_x(ram[OBJECT]) - shot);
    rA = d > 255 ? 255 : d;
}
void hook_stands_on_enemy(void) { if (widened()) rA = abs(distance(0, FIRST_ENEMY + rX)); }
void hook_stands_on_item(void) { if (widened()) rA = abs(distance(0, 2 + rX)); }
static void difference(int d) { ram[0] = rA = d; fC = d >= 0; }
void hook_from_player(void) { if (widened()) difference(distance(ram[OBJECT], 0)); }
void hook_to_player(void) { if (widened()) difference(distance(0, ram[OBJECT])); }
void hook_side_of_player(void) { if (widened()) fC = distance(0, ram[OBJECT]) >= 0; }

static uint32_t of_stage;           /* objects that are enemies of the stage, not made by another one */
static int from_list;
void hook_enemy_made(void) { if (!suspended) from_list = 1; }
void hook_new_object(void) {
    if (suspended) return;
    uint32_t bit = 1u << (FIRST_ENEMY + (rX & 15));
    of_stage = from_list ? of_stage | bit : of_stage & ~bit;
    from_list = 0;
}

/* An object is about to be drawn: its parts are at $08, their places at $0A. */
#define BEHIND_CLOUDS 1             /* a stage where all sprites are behind the background */
void hook_object_drawn(void) {
    if (suspended) return;
    int slot = rX, count = ram[PIECES];
    if (improved() && ram[SPRITES] + count * 4 > 0xF8) {    /* no room left: the original would drop all others */
        ram[SPRITES] = 0;
        for (int i = 0; i < making.count; i++) making.s[i].entry = -1;
    }
    int entry = ram[SPRITES], object_x = full_x(slot), object_y = ram[DRAW_Y], from = -WIDE_MAX, to = WIDE_MAX * 2;
    int star = ram[STAGE] == SPACE_STAGE && slot >= FIRST_ENEMY && ram[TYPE + slot] == STAR;      /* the picture is full of them */
    if (star) object_x = (uint8_t)(ram[X_OF + slot] - ram[CAMERA_X]);
    else if (widened() && slot >= 2 && !sliding) {  /* where the room ends the original picture does, too */
        view_t v = view();
        from = most(v.first - camera_now(), from);
        to = least(v.end - camera_now(), to);
    }
    int parts = rd16zp(0x08), places = rd16zp(0x0A), lowest = -1;       /* what is all above the picture stays hidden */
    for (int i = 0; i < count; i++) {
        int y = object_y + (int8_t)rd(places + 2 + i * 2);
        if (y < 0xF0 && y > lowest) lowest = y;
    }
    for (int i = 0; i < count; i++) {
        int dx = rd(places + 3 + i * 2), y = object_y + (int8_t)rd(places + 2 + i * 2), attr = rd(parts + 3 + i * 2);
        dx = (int8_t)(ram[TURNED] ? rd(0x8600 + dx) : dx);
        int x = object_x + dx, kept = (uint8_t)object_x + dx >= 0 && (uint8_t)object_x + dx < 256;
        if (ram[OTHER_COLORS]) attr = (attr & 0xF0) | ram[OTHER_COLORS];
        attr ^= ram[TURNED];
        if (ram[STAGE] == BEHIND_CLOUDS) attr |= 0x20;
        if (y < 0xF0 && (y >= 0 || (object_y < 0x40 && lowest >= 0)))
            add_sprite((sprite_t){x, y, rd(parts + 2 + i * 2), attr, slot, IN_ROOM, kept && y >= 0 ? entry : -1, from, to});
        for (int side = -1; star && side <= 1; side += 2) add_sprite((sprite_t){x + side * SCREEN, y, rd(parts + 2 + i * 2), attr, slot, IN_ROOM, -1, from, to});
        if (kept) entry += 4;
    }
}

/* When the last picture of an object is over it is removed. A bit of its flags is left in the carry, which for the game
 * means that the list is full: all others are missing for a moment. */
void hook_object_over(void) { if (improved()) fC = 0; }

/* a part of an energy bar */
void hook_gauge(void) {
    if (!suspended) add_sprite((sprite_t){ram[0x01], FIXED_PTR[0xFE5 + rY], rA, ram[0x02], NO_OBJECT, AT_LEFT_EDGE, rX, -WIDE_MAX, WIDE_MAX * 2});
}

static int ready;                   /* the word is shown before a stage begins */
void hook_ready(void) { if (!suspended) ready = 1; }
void hook_go(void) { if (!suspended) ready = 0; }

/* The game copies its list to the PPU. Where that was changed since it was made, the game
 * wants something else to be seen: a menu, for example. */
static void make_shown(uint8_t page) {
    const uint8_t *now = ram + page * 256;
    int gone = 0, left = 0;
    shown.count = 0;
    shown.wanted = making.wanted;
    for (int i = 0; i < 64; i++) {
        const uint8_t *o = now + i * 4;
        if (memcmp(o, made + i * 4, 4) && o[0] < 0xEF) shown.s[shown.count++] = (sprite_t){o[3], o[0], o[1], o[2], NO_OBJECT, ready ? IN_MIDDLE : IN_ROOM, 0, -WIDE_MAX, WIDE_MAX * 2};
    }
    for (int i = 0; i < making.count; i++) {
        int e = making.s[i].entry;
        if (e >= 0 && e < 256) *(memcmp(now + e, made + e, 4) ? &gone : &left) += 1;
    }
    if (gone && !left) return;
    for (int i = 0; i < making.count && shown.count < MAX_SPRITES; i++) {
        const sprite_t *s = &making.s[i];
        if (s->entry < 0 || s->entry >= 256 || !memcmp(now + s->entry, made + s->entry, 4)) shown.s[shown.count++] = *s;
    }
}

static void draw_sprite(const sprite_t *s, const uint8_t *bg, uint8_t *taken, int at, uint32_t (*colors)[32]) {
    const ppu_frame_t *f = ppu_frame();
    int left = s->x + (s->fixed == AT_LEFT_EDGE && wide_in_room ? 0 : s->fixed && wide_in_room ? (wide_width - NES_W) / 2 : at);
    if (left <= -8 || left >= wide_width) return;
    for (int row = 0; row < 8; row++) {
        int y = s->y + 1 + row;
        if (y < 0 || y >= NES_H || !(f->line_mask[y] & 0x10)) continue;
        const uint8_t *t = chr_ram + ((f->line_ctrl[y] & 8) << 9) + (s->tile << 4 | ((s->attr & 0x80) ? 7 - row : row));
        if (!(t[0] | t[8])) continue;
        for (int b = 0; b < 8; b++) {
            int x = left + b, bit = (s->attr & 0x40) ? b : 7 - b, p = (t[0] >> bit & 1) | (t[8] >> bit & 1) << 1;
            size_t to = (size_t)y * wide_width + x;
            if (!p || x < 0 || x >= wide_width || s->x + b < s->from || s->x + b >= s->to || taken[to]) continue;
            taken[to] = 1;
            if ((s->attr & 0x20) && (bg[to] & 15)) continue;
            wide_fb[to] = colors[y][16 + (s->attr & 3) * 4 + p];
        }
    }
}

/* Stars, leaves and snow in fixed pictures: many of the same kind, each alone. They go round, so they can be everywhere. */
#define MANY 12

static void strew(void) {
    int count = shown.count, n = 0;
    static uint8_t alone[MAX_SPRITES];
    for (int i = 0; i < count; i++) {
        const sprite_t *a = &shown.s[i];
        int same = 0;
        alone[i] = a->object == NO_OBJECT;
        for (int k = 0; k < count; k++) {
            const sprite_t *b = &shown.s[k];
            same += b->tile == a->tile;
            /* parts of a figure touch each other exactly */
            if (i != k && ((abs(a->x - b->x) == 8 && a->y == b->y) || (a->x == b->x && abs(a->y - b->y) == 8))) alone[i] = 0;
        }
        alone[i] &= same > 2;
        n += alone[i];
    }
    for (int i = 0; n >= MANY && i < count; i++)
        for (int side = -1; alone[i] && side <= 1; side += 2)
            if (shown.count < MAX_SPRITES) {
                shown.s[shown.count] = shown.s[i];
                shown.s[shown.count++].x += side * SCREEN;
            }
}

void wide_oam_dma(uint8_t page) {
    make_shown(page);
    if (wide_width > NES_W && !wide_in_room) strew();
}

/* bg = background as palette indexes */
static void draw_sprites(const uint8_t *bg, int at, uint32_t (*colors)[32]) {
    static uint8_t taken[WIDE_MAX * NES_H];
    memset(taken, 0, sizeof taken);
    for (int i = 0; i < shown.count && shown.s[i].entry == 0; i++) draw_sprite(&shown.s[i], bg, taken, at, colors);   /* a menu */
    for (int i = 0; i < shown.count; i++)
        if (shown.s[i].fixed && shown.s[i].entry) draw_sprite(&shown.s[i], bg, taken, at, colors);
    for (int slot = 0; slot < SLOTS; slot++)
        for (int i = 0; i < shown.count; i++)
            if (shown.s[i].object == slot) draw_sprite(&shown.s[i], bg, taken, at, colors);
}

/* --sprite-log: frame/rooms entered so far, then for each object slot:type:sprites drawn/sprites the NES would show:
 * how far it is inside the picture,x,y:does the game mean to show it:is it an enemy of the stage (or a shot, an item...) */
static void log_sprites(int at) {
    int inside[SLOTS + 1], left[SLOTS + 1], top[SLOTS + 1], all[SLOTS + 1] = {0}, nes[SLOTS + 1] = {0}, line[NES_H + 32] = {0};
    for (int i = 0; i <= SLOTS; i++) inside[i] = -999, left[i] = top[i] = 9999;
    for (int k = 0; k < shown.count; k++) {
        const sprite_t *s = &shown.s[k];
        int x = s->x + at, i = s->object, d = x < wide_width - 8 - x ? x : wide_width - 8 - x;
        if (s->y < d) d = s->y;
        if (NES_H - 8 - s->y < d) d = NES_H - 8 - s->y;
        if (d > -8) all[i]++;
        if (d > inside[i]) inside[i] = d;
        if (x < left[i]) left[i] = x;
        if (s->y < top[i]) top[i] = s->y;
        int hidden = s->entry < 0;
        for (int r = s->y < 0 ? -s->y : 0; r < 8 && s->y + r < NES_H; r++) hidden += line[s->y + r]++ >= 8;
        nes[i] += !hidden;
    }
    fprintf(wide_sprite_log, "%ld/%d", frame_no, rooms_entered);
    for (int i = 0; i < SLOTS; i++) {
        if (!(ram[FLAGS + i] & 0x80)) of_stage &= ~(1u << i);
        if (all[i] || (ram[FLAGS + i] & 0x80)) fprintf(wide_sprite_log, " %d:%02X:%d/%d:%d,%d,%d:%d:%d", i, (i < FIRST_ENEMY ? 0x100 : 0) + ram[TYPE + i], all[i], nes[i], inside[i], left[i], top[i], shown.wanted >> i & 1, of_stage >> i & 1);
    }
    fputc('\n', wide_sprite_log);
}

/* ---- the picture ---- */
static int done;

/* in the interrupt, when the game was ready */
void hook_frame(void) {
    if (suspended) return;
    done = 1;
    load_map();
    now.camera = ram[CAMERA_SCREEN] * SCREEN + ram[CAMERA_X];
    now.up_down = moving_up_down;
    now.slide = sliding && !moving_up_down;
    now.to = ram[SCREEN_OF];
    now.space = ram[STAGE] == SPACE_STAGE && now.camera == SPACE_SCREEN * SCREEN && ram[BOSS_PHASE] >= BOSS_FIGHTS;
    now.other = ram[OTHER_CAMERA] | ram[OTHER_CAMERA + 2] | ram[OTHER_CAMERA + 3];
}
void hook_next_room(void) {
    if (suspended) return;
    sliding = 1;
    moving_up_down = ram[EXIT_TO] & 1 ? ram[EXIT_TO] : 0;
    old.valid = 1;
    memcpy(old.tiles, chr_ram + tiles_at(), sizeof old.tiles);
    memcpy(old.colors, last_colors, sizeof old.colors);
}
void hook_next_room_done(void) { if (!suspended) sliding = moving_up_down = 0; }

void wide_nmi_done(void) {
    if (suspended) return;
    if (wide_in_room) { wide_frames++; wide_late += !done; }
    done = 0;
}

/* Is the room what the original picture shows? -> cells of 16x16 pixels that agree, in percent */
static int differs_x, differs_y;    /* a pixel of the last cell that does not */

static int compare_room(const uint8_t *bg, int at) {
    const ppu_frame_t *f = ppu_frame();
    int same = 0, all = 0;
    for (int cy = 16; cy < NES_H - 16; cy += 16)
        for (int cx = 0; cx < NES_W; cx += 16) {
            int ok = 1;
            for (int y = cy; y < cy + 16 && ok; y++) ok = !memcmp(bg + y * wide_width + at + cx, f->bg + y * NES_W + cx, 16);
            same += ok;
            if (!ok) differs_x = cx, differs_y = cy;
            all++;
        }
    return same * 100 / all;
}

/* Fixed pictures: tiles beside the visible part of the name table. One that is
 * scrolled sideways goes on in the other table. */
static void extend_tiles(uint8_t *bg, int at) {
    const ppu_frame_t *f = ppu_frame();
    static uint16_t g[2][30][32];
    const uint16_t (*side[2][2])[GROWN] = {{0}};
    int line = 120, table = (f->line_ctrl[line] & 0x10) << 8;
    static const uint8_t empty[16];
    for (int p = 0; p < 2; p++)
        for (int y = 0; y < 30; y++)
            for (int x = 0; x < 32; x++) {
                int t = ppu_tile(x + p * 32, y);
                /* an empty tile looks the same in every palette */
                g[p][y][x] = memcmp(chr_ram + (table | (t & 255) << 4), empty, 16) ? t : t & 255;
            }
    for (int y = 0; y < NES_H; y++) {
        if (!(f->line_mask[y] & 8)) continue;
        int ty = (f->line_y[y] + y) % 240, p = f->line_x[y] >> 8 & 1, sx = f->line_x[y] & 255;
        if (sx > 248) { sx -= 256; p ^= 1; }
        int still = sx > -8 && sx < 8;
        table = (f->line_ctrl[y] & 0x10) << 8;
        uint8_t *out = bg + y * wide_width;
        if (still && !side[p][0]) for (int r = 0; r < 2; r++) side[p][r] = grown(p, g[p], r);
        for (int x = 0; x < wide_width; x++) {
            if (x == at) x = at + NES_W;
            if (x >= wide_width) break;
            int tx = x - at + sx, col = floor_div(tx, 8);
            uint16_t t = !still ? ppu_tile((col + p * 32) & 63, ty >> 3)
                       : col < 0 ? side[p][0][ty >> 3][-1 - col < GROWN ? -1 - col : GROWN - 1]
                       : col > 31 ? side[p][1][ty >> 3][col - 32 < GROWN ? col - 32 : GROWN - 1] : g[p][ty >> 3][col];
            const uint8_t *c = chr_ram + (table | (t & 255) << 4 | (ty & 7));
            int bit = 7 - (tx & 7), px = (c[0] >> bit & 1) | (c[8] >> bit & 1) << 1;
            out[x] = px ? t >> 8 << 2 | px : 0;
        }
    }
}

/* The beams in the stage of Quick Man are drawn into the tile memory. They go on beside the room, up to the next wall. */
enum { BEAM_STAGE = 4, BEAM = 0x74, BEAM_COLORS = 1 };

static void draw_beams(uint8_t *bg, int screen, int at, int y0, int y1, const int *row) {
    const ppu_frame_t *f = ppu_frame();
    int left, right, mirror;
    if (ram[STAGE] != BEAM_STAGE) return;
    row_around(screen, &left, &right);
    for (int y = y0; y < y1; y++) {
        uint8_t *line = bg + y * wide_width;
        int table = (f->line_x[y] >> 8 & 1) * 32, r = row[y];
        for (int x = 0; x < 32; x++) {
            int tile = ppu_tile(table + x, r >> 3) & 255, from = at + x * 8, to = from + 8;
            if ((tile & ~3) != BEAM) continue;
            const uint8_t *t = chr_ram + ((f->line_ctrl[y] & 0x10) << 8 | tile << 4 | (r & 7));
            for (int side = -1; side <= 1; side += 2) {
                if (side < 0 ? x || screen * SCREEN != left : x != 31 || (screen + 1) * SCREEN != right) continue;
                for (int q = side < 0 ? -1 : 16; ; q += side) {         /* squares */
                    int b = block_in(screen * 8 + floor_div(q, 2), r >> 5, left, right, &mirror), end = side < 0 ? (from = at + q * 16) : (to = at + q * 16 + 16);
                    if (map.rom[b * 4 + ((q & 1) ^ (mirror & 1)) * 2 + (r >> 4 & 1)] >> 6) { if (side < 0) from += 16; else to -= 16; break; }
                    if (end <= 0 || end >= wide_width) break;
                }
            }
            for (int i = from < 0 ? 0 : from; i < to && i < wide_width; i++) {
                int bit = 7 - ((i - at) & 7), p = (t[0] >> bit & 1) | (t[8] >> bit & 1) << 1;
                line[i] = p ? BEAM_COLORS << 2 | p : 0;
            }
        }
    }
}

/* The room of the last enemy turns into space: both screens of the tile memory are full of stars then, and go round. */
static void draw_space(uint8_t *bg, int at) {
    const ppu_frame_t *f = ppu_frame();
    for (int y = 0; y < NES_H; y++)
        for (int x = 0; x < wide_width; x++) {
            int tx = (f->line_x[y] + x - at) & 511, ty = (f->line_y[y] + y) % 240, t = ppu_tile(tx >> 3, ty >> 3), bit = 7 - (tx & 7);
            const uint8_t *c = chr_ram + ((f->line_ctrl[y] & 0x10) << 8 | (t & 255) << 4 | (ty & 7));
            int p = (c[0] >> bit & 1) | (c[8] >> bit & 1) << 1;
            bg[y * wide_width + x] = p ? t >> 8 << 2 | p : 0;
        }
}

/* -> "at" */
static int draw_room(uint8_t *bg) {
    const ppu_frame_t *f = ppu_frame();
    int row[NES_H];
    for (int y = 0; y < NES_H; y++) row[y] = now.other ? y : (f->line_y[y] + y) % 240;
    int at = place(now.camera);
    if (now.space) {
        draw_space(bg, at);
        return at;
    }
    if (!now.up_down) {
        draw_map(bg, now.camera, at, 0, NES_H, row);
        if (!(now.camera & 255)) draw_beams(bg, now.camera >> 8, at, 0, NES_H, row);
        return at;
    }
    /* line where the lower room begins; the upper one scrolls out or in above it */
    int edge = 240 - row[0], from = now.camera >> 8, there = place(now.to * SCREEN);
    if (row[0] == 0) edge = now.up_down == 1 ? 0 : 240;
    int moved = now.up_down == 1 ? edge : 240 - edge;
    at = (at * (240 - moved) + there * moved + 120) / 240;
    draw_map(bg, (now.up_down == 1 ? now.to : from) * SCREEN, at, 0, edge, row);
    draw_map(bg, (now.up_down == 1 ? from : now.to) * SCREEN, at, edge, NES_H, row);
    if (now.up_down == 1) draw_beams(bg, from, at, edge, NES_H, row);
    else draw_beams(bg, from, at, 0, edge, row);
    return at;
}

void wide_compose(int check) {
    static uint8_t bg[WIDE_MAX * NES_H];
    static uint32_t colors[NES_H][32];
    const ppu_frame_t *f = ppu_frame();
    int margin = (wide_width - NES_W) / 2, at = margin, match = 0, lit = f->line_mask[120] & 8;
    for (int y = 0; y < NES_H; y++) ppu_line_colors(y, colors[y]);
    memcpy(last_colors, colors[120], sizeof last_colors);
    memset(bg, 0, sizeof bg);
    if (lit && map.stage) {
        at = draw_room(bg);
        match = compare_room(bg, at);
        wide_in_room = match >= (wide_in_room ? 25 : 70) || (wide_in_room && now.other);
        if (check) {
            wide_checked++;
            wide_mismatched += wide_in_room && match < 100;
            if (check > 1 || (wide_in_room && match < 100))
                fprintf(stderr, "wide-check frame %ld: stage %d camera %d.%d%s at %d: %d%% %s, %d,%d\n", frame_no, map.stage - 1, now.camera >> 8, now.camera & 255,
                        now.up_down ? " moving" : "", at, match, wide_in_room ? "room" : "other", differs_x, differs_y);
        }
    } else wide_in_room = 0;
    if (!wide_in_room) {
        at = margin;
        memset(bg, 0, sizeof bg);
        if (lit && wide_width > NES_W) extend_tiles(bg, at);
    }
    if (wide_width == NES_W) at = 0;
    /* (if they agree ours is taken: the original one sometimes has a wrong line at the top, where a TV did not show it) */
    if (!wide_in_room || (!now.up_down && match < 100) || wide_width == NES_W)
        for (int y = 0; y < NES_H; y++) memcpy(bg + y * wide_width + at, f->bg + y * NES_W, NES_W);
    for (int y = 0; y < NES_H; y++)
        for (int x = 0; x < wide_width; x++) {
            int c = bg[y * wide_width + x];
            wide_fb[y * wide_width + x] = c & OLD ? old.colors[c & 15] : colors[y][c];
        }
    if (!wide_no_sprites) draw_sprites(bg, at, colors);
    if (wide_sprite_log && wide_in_room) log_sprites(at);
}

/* Of the sprites nothing is saved: until the game makes its next list, what the sprite
 * memory's page holds is shown as it is. */
size_t wide_state(uint8_t *buf, int save) {
    if (buf && save) memcpy(buf, &old, sizeof old);
    if (buf && !save) {
        memcpy(&old, buf, sizeof old);
        making.count = shown.count = 0;
        memset(made, 0xFF, sizeof made);
        wide_in_room = map.stage = moving_up_down = sliding = ready = 0;
    }
    return sizeof old;
}

size_t wide_trial_state(uint8_t *buf, int save) { (void)buf; (void)save; return 0; }     /* (the hooks do nothing in a trial run) */
