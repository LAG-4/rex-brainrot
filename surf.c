// surf: a playable three-lane endless runner for terminals with Kitty graphics.
// Software-rendered, no dependencies. Plays itself until you press a key.
//   surf                          play in this terminal
//   surf --shot W H SECONDS OUT   write one frame as a PPM (for testing)
//   surf --bot SECONDS            simulate the autopilot, report crashes
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

typedef struct { float x, y, z; } V;
typedef uint32_t Color; // 0xRRGGBB
#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

static uint32_t seed = 1;
static float rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return (seed >> 8) / 16777216.f; }
static uint32_t hash(int n) { uint32_t h = (uint32_t)n * 2654435761u; h ^= h >> 15; h *= 2246822519u; return h ^ (h >> 13); }

// ---------------------------------------------------------------- game

enum { TRAIN, LOW, HIGH };
#define ROOF 3.0f
#define RAMP 5.0f
#define GRAVITY 39.5f
#define JUMP 12.3f
typedef struct { int kind, lane, ramp; float z0, z1; Color color; } Obstacle;
typedef struct { float x, y, z; int taken; } Coin;
typedef struct { float z0, z1; int safe; } Segment; // `safe` always has a way through

static Obstacle obs[128]; static int nobs;
static Coin coins[512]; static int ncoins;
static Segment segs[32]; static int nsegs;
static float dist, speed, px, py, vy, roll, shake, next_z, dead_for, clock_s;
static int lane, prev_lane, dead, bot = 1, focused, paused, score, purse, best, crashes;
static const Color PAINT[] = {0xe5484d, 0x3e8ef7, 0x2fb67c, 0xf5a524, 0x8e5cf0, 0x19b5c9};

static float lane_x(int l) { return (l - 1) * 2.0f; }

static void add_coin(int l, float y, float z) {
    if (ncoins < COUNT(coins)) coins[ncoins++] = (Coin){lane_x(l), y, z, 0};
}

static void add_segment(void) {
    float z0 = next_z + 8 + speed * .45f, z1 = z0 + 22 + rnd() * 14, mid = (z0 + z1) / 2;
    int safe = nsegs ? segs[nsegs - 1].safe : 1;
    safe += (int)(rnd() * 3) - 1;
    safe = safe < 0 ? 0 : safe > 2 ? 2 : safe;
    segs[nsegs++] = (Segment){z0, z1, safe};
    for (int l = 0; l < 3; l++) {
        float r = rnd();
        int kind = -1, ramp = 0;
        if (l == safe) {
            if (r < .32f) kind = LOW;
            else if (r < .58f) kind = HIGH;
            else if (r < .82f) { kind = TRAIN; ramp = 1; }
        } else {
            if (r < .68f) { kind = TRAIN; ramp = rnd() < .15f; }
            else if (r < .88f) kind = rnd() < .5f ? LOW : HIGH;
        }
        if (kind >= 0) {
            Obstacle o = {kind, l, ramp, mid - .2f, mid + .2f, PAINT[(int)(rnd() * COUNT(PAINT))]};
            if (kind == TRAIN) { o.z0 = z0 + (ramp ? RAMP : 0); o.z1 = z1; }
            obs[nobs++] = o;
        }
        if (l == safe || rnd() < .3f) {
            if (kind == TRAIN && !ramp) continue;
            for (float z = z0 + (ramp ? RAMP + 1 : 1); z < z1 - 1; z += 1.9f) {
                float y = ramp ? ROOF + .8f : .8f, d = fabsf(z - mid);
                if (kind == LOW && d < 5) y += 1.7f * (1 - d * d / 25);
                add_coin(l, y, z);
            }
        }
    }
    next_z = z1;
}

static void reset(void) {
    nobs = ncoins = nsegs = 0;
    dist = py = vy = roll = shake = dead_for = 0;
    px = 0; lane = prev_lane = 1; dead = score = purse = 0;
    speed = 15; next_z = 12;
}

static float ground(int l) { // height of what the player could stand on in this lane
    for (int i = 0; i < nobs; i++) {
        Obstacle *o = &obs[i];
        if (o->kind != TRAIN || o->lane != l) continue;
        if (dist >= o->z0 && dist <= o->z1) return ROOF;
        if (o->ramp && dist >= o->z0 - RAMP && dist < o->z0) return ROOF * (dist - o->z0 + RAMP) / RAMP;
    }
    return 0;
}

static void crash(void) { dead = 1; dead_for = 0; shake = .5f; crashes++; if (!bot && score > best) best = score; }

static void go_side(int by) {
    int to = lane + by;
    if (to < 0 || to > 2) { shake = .12f; return; }
    prev_lane = lane; lane = to;
}
static void go_up(void) { if (py <= ground((int)lroundf(px / 2) + 1) + .05f) { vy = JUMP; roll = 0; } }
static void go_down(void) { roll = .6f; if (vy > -18) vy = -18; }

static void autopilot(void) {
    for (int i = 0; i < nsegs; i++) {
        if (segs[i].z1 + .4f < dist) continue;
        if (segs[i].safe != lane && fabsf(px - lane_x(lane)) < .2f) go_side(segs[i].safe > lane ? 1 : -1);
        break;
    }
    for (int i = 0; i < nobs; i++) {
        float d = obs[i].z0 - dist;
        if (obs[i].lane != lane || d < 0) continue;
        if (obs[i].kind == LOW && d < speed * .29f && vy <= 0) go_up();
        if (obs[i].kind == HIGH && d < speed * .22f && roll <= 0) go_down();
    }
}

static void step(float dt) {
    clock_s += dt;
    shake = fmaxf(0, shake - dt);
    if (dead) {
        dead_for += dt;
        if (dead_for > (bot ? 1.2f : 8.f)) { bot = 1; reset(); }
        return;
    }
    if (bot) autopilot();
    float before = dist;
    speed = fminf(30, speed + dt * .22f);
    dist += speed * dt;
    score = (int)dist + purse * 10;
    px += clampf(lane_x(lane) - px, -15 * dt, 15 * dt);
    roll = fmaxf(0, roll - dt);

    int at = (int)lroundf(px / 2) + 1;
    float floor_y = ground(at);
    vy -= GRAVITY * dt;
    py += vy * dt;
    if (floor_y > 0 && py < floor_y - .7f) {
        // Below a roof: we either ran into its front or clipped its side.
        int front = 0;
        for (int i = 0; i < nobs; i++)
            if (obs[i].kind == TRAIN && obs[i].lane == at && obs[i].z0 > before - .8f && obs[i].z0 <= dist) front = 1;
        if (front || prev_lane == at) { crash(); return; }
        lane = prev_lane; shake = .25f; // bounce back
        px = lane_x(at) + (px < lane_x(at) ? -1.02f : 1.02f);
        floor_y = ground(lane);
    }
    if (py <= floor_y) { py = floor_y; vy = 0; }

    for (int i = 0; i < nobs; i++) {
        Obstacle *o = &obs[i];
        if (o->kind == TRAIN || o->lane != at || o->z1 < before || o->z0 > dist) continue;
        if (o->kind == LOW ? py < .75f : (roll <= 0 && py < 2.3f)) { crash(); return; }
    }
    for (int i = 0; i < ncoins; i++) {
        Coin *c = &coins[i];
        if (!c->taken && fabsf(c->z - dist) < .9f && fabsf(c->x - px) < 1 && fabsf(c->y - py - .8f) < 1.3f) { c->taken = 1; purse++; }
    }
    int n = 0;
    for (int i = 0; i < nobs; i++) if (obs[i].z1 > dist - 12) obs[n++] = obs[i];
    nobs = n; n = 0;
    for (int i = 0; i < ncoins; i++) if (!coins[i].taken && coins[i].z > dist - 8) coins[n++] = coins[i];
    ncoins = n; n = 0;
    for (int i = 0; i < nsegs; i++) if (segs[i].z1 > dist - 12) segs[n++] = segs[i];
    nsegs = n;
    while (next_z < dist + 140) add_segment();
}

// ---------------------------------------------------------------- renderer

static int W, H, SW, SH; // output size, and 2x supersampled size
static uint32_t *color_buf; static float *depth_buf; static uint8_t *out;
static float focal, cx, cy, cam_sin, cam_cos; static V cam;

static void resize(int w, int h) {
    W = w; H = h; SW = w * 2; SH = h * 2;
    free(color_buf); free(depth_buf); free(out);
    color_buf = malloc(sizeof(uint32_t) * SW * SH);
    depth_buf = malloc(sizeof(float) * SW * SH);
    out = malloc(W * H * 3);
    focal = fminf(SW * 1.0f, SH * .95f); cx = SW / 2.f; cy = SH * .46f;
}

static Color shade(Color c, float k) {
    int r = (c >> 16 & 255) * k, g = (c >> 8 & 255) * k, b = (c & 255) * k;
    return (Color)((r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b));
}

// Convex polygon in world space, any winding. Depth comes from the plane equation.
static void poly(const V *p, int n, Color c) {
    V v[12], q[13]; int m = 0;
    for (int i = 0; i < n; i++) {
        float x = p[i].x - cam.x, y = p[i].y - cam.y, z = p[i].z - cam.z;
        v[i] = (V){x, y * cam_cos + z * cam_sin, z * cam_cos - y * cam_sin};
    }
    V a = {v[1].x - v[0].x, v[1].y - v[0].y, v[1].z - v[0].z}, b = {v[2].x - v[0].x, v[2].y - v[0].y, v[2].z - v[0].z};
    V nn = {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    float d = nn.x * v[0].x + nn.y * v[0].y + nn.z * v[0].z;
    if (fabsf(d) < 1e-7f) return;
    const float near = .3f;
    for (int i = 0; i < n; i++) {
        V s = v[i], e = v[(i + 1) % n];
        if (s.z >= near) q[m++] = s;
        if ((s.z >= near) != (e.z >= near)) {
            float t = (near - s.z) / (e.z - s.z);
            q[m++] = (V){s.x + (e.x - s.x) * t, s.y + (e.y - s.y) * t, near};
        }
    }
    if (m < 3) return;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < m; i++) {
        q[i].x = cx + q[i].x * focal / q[i].z; q[i].y = cy - q[i].y * focal / q[i].z;
        lo = fminf(lo, q[i].y); hi = fmaxf(hi, q[i].y);
    }
    if (hi < 0 || lo > SH) return;
    float ix = nn.x / (focal * d), iy = -nn.y / (focal * d), i0 = nn.z / d;
    int y0 = (int)ceilf(fmaxf(lo, 0) - .5f), y1 = (int)ceilf(fminf(hi, SH) - .5f);
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < SH; y++) {
        float yc = y + .5f, l = 1e9f, r = -1e9f;
        for (int i = 0; i < m; i++) {
            V s = q[i], e = q[(i + 1) % m];
            if ((s.y <= yc) == (e.y <= yc)) continue;
            float x = s.x + (e.x - s.x) * (yc - s.y) / (e.y - s.y);
            l = fminf(l, x); r = fmaxf(r, x);
        }
        if (l >= r) continue;
        int x0 = (int)ceilf(fmaxf(l, 0) - .5f), x1 = (int)ceilf(fminf(r, SW) - .5f);
        if (x0 < 0) x0 = 0;
        if (x1 > SW) x1 = SW;
        float row = i0 + iy * (yc - cy) + ix * (.5f - cx);
        uint32_t *cb = color_buf + (size_t)y * SW; float *db = depth_buf + (size_t)y * SW;
        for (int x = x0; x < x1; x++) {
            float iz = row + ix * x;
            int nearer = iz > db[x];
            db[x] = nearer ? iz : db[x];
            cb[x] = nearer ? c : cb[x];
        }
    }
}

static void quad(V a, V b, V c, V d, Color col) { V p[4] = {a, b, c, d}; poly(p, 4, col); }

// Boxes can pitch about the x axis around a pivot: enough to swing limbs and roll.
static float rot_s, rot_c = 1; static V pivot;
static float body_s, body_c = 1; static V body_pivot;
static V turn(V p, V o, float s, float c) {
    float y = p.y - o.y, z = p.z - o.z;
    return (V){p.x, o.y + y * c - z * s, o.z + y * s + z * c};
}
static void box(float x0, float x1, float y0, float y1, float z0, float z1, Color c) {
    V v[8];
    for (int i = 0; i < 8; i++) {
        v[i] = (V){i & 1 ? x1 : x0, i & 2 ? y1 : y0, i & 4 ? z1 : z0};
        if (rot_s) v[i] = turn(v[i], pivot, rot_s, rot_c);
        if (body_s || body_c != 1) v[i] = turn(v[i], body_pivot, body_s, body_c);
    }
    quad(v[2], v[3], v[7], v[6], shade(c, 1.12f)); // top
    quad(v[0], v[1], v[3], v[2], shade(c, .92f));  // facing the camera
    quad(v[4], v[5], v[7], v[6], shade(c, .7f));
    if (cam.x < x0 || rot_s) quad(v[0], v[2], v[6], v[4], shade(c, .74f));
    if (cam.x > x1 || rot_s) quad(v[1], v[3], v[7], v[5], shade(c, .82f));
    if (cam.y < y0 || body_s) quad(v[0], v[1], v[5], v[4], shade(c, .55f));
}
static void limb(float x, float w, float y, float len, float z, float angle, Color c, Color tip) {
    pivot = (V){x, y, z}; rot_s = sinf(angle); rot_c = cosf(angle);
    box(x - w, x + w, y - len, y, z - w, z + w, c);
    box(x - w * 1.1f, x + w * 1.1f, y - len - .14f, y - len, z - w, z + w * 1.7f, tip);
    rot_s = 0; rot_c = 1;
}

static void draw_runner(void) {
    float x = px, y = py, t = dist * .62f, lean = 0;
    int air = py > ground((int)lroundf(px / 2) + 1) + .1f;
    float swing = air ? .9f : sinf(t) * 1.0f, bob = air ? 0 : fabsf(cosf(t)) * .08f;
    Color hoodie = 0xff7a1a, jeans = 0x2b4a8b, skin = 0xe8b088, shoe = 0xf4f4f4, dark = 0x23252e;
    // soft contact shadow
    float g = ground((int)lroundf(px / 2) + 1) + .03f; V s[10];
    float slope = g > .04f && g < ROOF ? ROOF / RAMP : 0; // lie flat on ramps
    for (int i = 0; i < 10; i++) { float a = i * .6283f, z = sinf(a) * .5f; s[i] = (V){x + cosf(a) * .5f, g + z * slope, z}; }
    poly(s, 10, 0x35323c);
    if (dead) { lean = -1.35f; y += .2f; }
    if (roll > 0) { lean = (.6f - roll) / .6f * 6.283f; y -= .35f; }
    body_pivot = (V){x, y + (dead ? .2f : .85f), 0}; body_s = sinf(lean); body_c = cosf(lean);
    y += bob;
    if (roll > 0) { // tucked
        box(x - .34f, x + .34f, y + .5f, y + 1.1f, -.3f, .3f, hoodie);
        box(x - .28f, x + .28f, y + .42f, y + .8f, .1f, .5f, jeans);
        box(x - .24f, x + .24f, y + 1.0f, y + 1.35f, -.1f, .35f, 0x2fb67c);
        box(x - .25f, x + .25f, y + .6f, y + 1.05f, -.5f, -.3f, dark);
    } else {
        limb(x - .18f, .14f, y + .78f, .58f, 0, swing, jeans, shoe);
        limb(x + .18f, .14f, y + .78f, .58f, 0, -swing, jeans, shoe);
        box(x - .36f, x + .36f, y + .74f, y + 1.42f, -.2f, .2f, hoodie);
        box(x - .26f, x + .26f, y + .84f, y + 1.36f, -.42f, -.2f, dark);         // backpack
        box(x - .2f, x + .2f, y + .9f, y + 1.1f, -.47f, -.42f, 0x3e8ef7);
        limb(x - .46f, .1f, y + 1.38f, .5f, 0, -swing * .9f, hoodie, skin);
        limb(x + .46f, .1f, y + 1.38f, .5f, 0, swing * .9f, hoodie, skin);
        box(x - .23f, x + .23f, y + 1.46f, y + 1.8f, -.2f, .24f, skin);
        box(x - .25f, x + .25f, y + 1.72f, y + 1.98f, -.23f, .27f, 0x2fb67c);    // cap
        box(x - .24f, x + .24f, y + 1.72f, y + 1.78f, -.46f, -.23f, 0x249565);   // worn backwards
        box(x - .32f, x - .23f, y + 1.52f, y + 1.76f, -.09f, .12f, 0xf4f4f4);    // headphones
        box(x + .23f, x + .32f, y + 1.52f, y + 1.76f, -.09f, .12f, 0xf4f4f4);
    }
    body_s = 0; body_c = 1;
}

static void draw_train(const Obstacle *o) {
    float x = lane_x(o->lane), z0 = o->z0 - dist, z1 = o->z1 - dist, w = .92f;
    if (o->ramp) {
        float r = z0 - RAMP;
        quad((V){x - w, .02f, r}, (V){x + w, .02f, r}, (V){x + w, ROOF, z0}, (V){x - w, ROOF, z0}, 0xc9ced8);
        for (int i = 0; i < 5; i++) {
            float a = (i + .25f) / 5, b = (i + .55f) / 5;
            quad((V){x - w, ROOF * a + .04f, r + RAMP * a}, (V){x + w, ROOF * a + .04f, r + RAMP * a},
                 (V){x + w, ROOF * b + .04f, r + RAMP * b}, (V){x - w, ROOF * b + .04f, r + RAMP * b}, 0xf5a524);
        }
        for (int s = -1; s <= 1; s += 2) {
            V side[3] = {{x + s * w, 0, r}, {x + s * w, 0, z0}, {x + s * w, ROOF, z0}};
            poly(side, 3, 0x7f8796);
        }
    }
    box(x - w * .9f, x + w * .9f, .05f, .4f, z0 + .1f, z1 - .1f, 0x2a2c35);
    box(x - w, x + w, .4f, ROOF - .12f, z0, z1, o->color);
    box(x - w * .86f, x + w * .86f, ROOF - .12f, ROOF, z0 + .1f, z1 - .1f, 0xd9dde5);
    if (!o->ramp) {
        float f = z0 - .02f;
        box(x - w * .82f, x + w * .82f, 1.55f, 2.5f, f - .02f, f, 0x1c2433);
        quad((V){x - .6f, 1.7f, f - .04f}, (V){x - .2f, 1.7f, f - .04f}, (V){x + .1f, 2.4f, f - .04f}, (V){x - .3f, 2.4f, f - .04f}, 0x4b6a92);
        box(x - .5f, x + .5f, 2.56f, 2.8f, f - .02f, f, 0xffd76a);
        box(x - w, x + w, 1.1f, 1.28f, f - .02f, f, 0xf6f6f6);
        for (int s = -1; s <= 1; s += 2) box(x + s * .62f - .16f, x + s * .62f + .16f, .62f, .92f, f - .04f, f, 0xfff6c8);
    }
    float side = cam.x > x ? x + w + .01f : x - w - .01f;
    quad((V){side, 1.1f, z0}, (V){side, 1.28f, z0}, (V){side, 1.28f, z1}, (V){side, 1.1f, z1}, 0xf6f6f6);
    for (float z = z0 + .7f; z + 1.5f < z1; z += 2.1f)
        quad((V){side, 1.6f, z}, (V){side, 2.4f, z}, (V){side, 2.4f, z + 1.5f}, (V){side, 1.6f, z + 1.5f}, 0x23344f);
}

static void stripes(float x0, float x1, float y0, float y1, float z, Color a, Color b) {
    int n = 6;
    for (int i = 0; i < n; i++) {
        float l = x0 + (x1 - x0) * i / n, r = x0 + (x1 - x0) * (i + 1) / n;
        box(l, r, y0, y1, z, z + .2f, i & 1 ? a : b);
    }
}

static void draw_world(void) {
    const float far = 130;
    quad((V){-60, -.02f, -8}, (V){60, -.02f, -8}, (V){60, -.02f, far}, (V){-60, -.02f, far}, 0x6f9b62);
    quad((V){-3.3f, 0, -8}, (V){3.3f, 0, -8}, (V){3.3f, 0, far}, (V){-3.3f, 0, far}, 0x8d7f78);
    for (int l = 0; l < 3; l++) {
        float x = lane_x(l);
        for (float z = -fmodf(dist, 1.3f) - 6.5f; z < 62; z += 1.3f)
            quad((V){x - .8f, .02f, z}, (V){x + .8f, .02f, z}, (V){x + .8f, .02f, z + .5f}, (V){x - .8f, .02f, z + .5f}, 0x6a4a38);
        for (int s = -1; s <= 1; s += 2) {
            float r = x + s * .55f;
            quad((V){r - .05f, .07f, -8}, (V){r + .05f, .07f, -8}, (V){r + .05f, .07f, far}, (V){r - .05f, .07f, far}, 0xd5dbe6);
        }
    }
    for (int s = -1; s <= 1; s += 2) {
        float a = s * 3.3f, b = s * 5.6f;
        box(fminf(a, b), fmaxf(a, b), 0, .45f, -8, far, 0xc9b7a4);
        quad((V){a, .47f, -8}, (V){a + s * .25f, .47f, -8}, (V){a + s * .25f, .47f, far}, (V){a, .47f, far}, 0xffd23f);
        const float pitch = 10;
        int first = (int)floorf(dist / pitch) - 1;
        for (int i = first; i < first + 14; i++) {
            static const Color WALLS[] = {0xf28f79, 0xf7c873, 0x7cc6b8, 0x8fa8ea, 0xd994c8, 0xe9e1d0, 0xb5785a};
            uint32_t h = hash(i * 2 + (s > 0));
            float z = i * pitch - dist, tall = 6 + (h % 100) * .11f, x = s * 5.6f;
            Color wall = WALLS[(h >> 8) % COUNT(WALLS)];
            box(fminf(x, x + s * 9), fmaxf(x, x + s * 9), 0, tall, z + .2f, z + pitch - .4f, wall);
            box(fminf(x - s * .2f, x + s * 9), fmaxf(x - s * .2f, x + s * 9), tall, tall + .35f, z, z + pitch - .2f, shade(wall, .75f));
            float wx = x - s * .02f;
            for (float y = 3.4f; y + 1.4f < tall; y += 2.3f)
                for (int k = 0; k < 3; k++) {
                    float wz = z + 1.1f + k * 2.9f;
                    int lit = hash(i * 97 + k * 13 + (int)(y * 10) + s) % 3 == 0;
                    quad((V){wx, y, wz}, (V){wx, y + 1.4f, wz}, (V){wx, y + 1.4f, wz + 1.7f}, (V){wx, y, wz + 1.7f}, lit ? 0xffe9a3 : 0x3c5878);
                }
            // shop front with an awning
            Color awn = PAINT[(h >> 16) % COUNT(PAINT)];
            quad((V){wx, .5f, z + 1}, (V){wx, 2.1f, z + 1}, (V){wx, 2.1f, z + 8.6f}, (V){wx, .5f, z + 8.6f}, 0x2d3b52);
            for (int k = 0; k < 6; k++) {
                float az = z + .8f + k * 1.35f;
                quad((V){x, 2.8f, az}, (V){x, 2.8f, az + 1.35f}, (V){x - s * 1.1f, 2.2f, az + 1.35f}, (V){x - s * 1.1f, 2.2f, az}, k & 1 ? 0xf6f6f6 : awn);
            }
            if (h >> 5 & 1) { // tree
                float tx = s * 4.5f, tz = z + 9.4f;
                box(tx - .1f, tx + .1f, .45f, 2, tz - .1f, tz + .1f, 0x75503a);
                box(tx - .65f, tx + .65f, 1.9f, 3.1f, tz - .6f, tz + .6f, 0x3fa35c);
                box(tx - .42f, tx + .42f, 3.1f, 3.8f, tz - .4f, tz + .4f, 0x55bd70);
            } else {          // lamp
                float tx = s * 3.8f, tz = z + 9.4f;
                box(tx - .06f, tx + .06f, .45f, 4.4f, tz - .06f, tz + .06f, 0x39404f);
                box(tx - .25f, tx + .25f, 4.4f, 4.65f, tz - .2f, tz + .2f, 0xfff0b0);
            }
        }
    }
    for (int i = 0; i < nobs; i++) {
        const Obstacle *o = &obs[i];
        float x = lane_x(o->lane), z = o->z0 - dist;
        if (o->kind == TRAIN) draw_train(o);
        else if (o->kind == LOW) {
            box(x - .85f, x - .7f, 0, .95f, z, z + .2f, 0x4a5060);
            box(x + .7f, x + .85f, 0, .95f, z, z + .2f, 0x4a5060);
            stripes(x - .92f, x + .92f, .45f, .95f, z - .05f, 0xe5484d, 0xf8f8f8);
        } else {
            box(x - .92f, x - .78f, 0, 2.7f, z, z + .2f, 0x4a5060);
            box(x + .78f, x + .92f, 0, 2.7f, z, z + .2f, 0x4a5060);
            stripes(x - .95f, x + .95f, 1.25f, 2.35f, z - .05f, 0x23252e, 0xffc52e);
        }
    }
    for (int i = 0; i < ncoins; i++) {
        const Coin *c = &coins[i];
        float z = c->z - dist, a = clock_s * 4 + c->z * .35f, k = cosf(a), n = sinf(a);
        if (z > 70 || z < -5) continue;
        V rim[10], face[10];
        for (int j = 0; j < 10; j++) {
            float t = j * .62832f, u = cosf(t) * .36f, v = sinf(t) * .36f;
            rim[j] = (V){c->x + u * k, c->y + v, z + u * n + .03f};
            face[j] = (V){c->x + u * k * .68f, c->y + v * .68f, z + u * n * .68f - .03f};
        }
        poly(rim, 10, 0xf2a900); poly(face, 10, 0xffe066);
    }
}

// 3x5 glyphs, one octal digit per row, top to bottom
static int glyph(char c) {
    static const int DIGIT[] = {075557, 026227, 071747, 071717, 055711, 074717, 074757, 071122, 075757, 075717};
    static const int ALPHA[] = {025755, 065656, 034443, 065556, 074647, 074644, 034553, 055755, 072227, 011152, 055655, 044447,
                                057755, 065555, 025552, 065644, 025563, 065655, 034216, 072222, 055557, 055552, 055775, 055255, 055222, 071247};
    if (c >= '0' && c <= '9') return DIGIT[c - '0'];
    if (c >= 'A' && c <= 'Z') return ALPHA[c - 'A'];
    return c == '-' ? 0700 : c == '.' ? 2 : c == '/' ? 011244 : 0;
}
static void fill(int x0, int y0, int w, int h, Color c, float alpha) {
    for (int y = y0 < 0 ? 0 : y0; y < y0 + h && y < H; y++)
        for (int x = x0 < 0 ? 0 : x0; x < x0 + w && x < W; x++) {
            uint8_t *p = out + (y * W + x) * 3;
            for (int k = 0; k < 3; k++) p[k] += ((int)(c >> (16 - 8 * k) & 255) - p[k]) * alpha;
        }
}
static int text_w(const char *s, int px_) { return ((int)strlen(s) * 4 - 1) * px_; }
static void text(const char *s, int x, int y, int k, Color c) {
    for (; *s; s++, x += 4 * k) {
        int g = glyph(*s);
        for (int i = 0; i < 15; i++) if (g >> (14 - i) & 1) fill(x + i % 3 * k, y + i / 3 * k, k, k, c, 1);
    }
}
static void centered(const char *s, int y, int k, Color c) {
    while (k > 1 && text_w(s, k) > W * 9 / 10) k--;
    text(s, (W - text_w(s, k)) / 2, y, k, c);
}

static void render(void) {
    float jolt = shake > 0 ? sinf(clock_s * 70) * shake * .35f : 0;
    cam = (V){px * .72f + jolt, 4.0f + py * .7f + jolt * .5f, -5.2f};
    cam_sin = sinf(.24f); cam_cos = cosf(.24f); // looking slightly down
    for (size_t i = 0; i < (size_t)SW * SH; i++) { depth_buf[i] = 0; }
    draw_world(); draw_runner();
    float horizon = cy - tanf(.24f) * focal;
    for (int y = 0; y < SH; y++) { // sky and distance haze
        float t = clampf(y / fmaxf(horizon, 1), 0, 1);
        float r = 70 + 175 * t * t, g = 150 + 68 * t, b = 238 - 38 * t * t;
        uint32_t *cb = color_buf + (size_t)y * SW; float *db = depth_buf + (size_t)y * SW;
        for (int x = 0; x < SW; x++) {
            float iz = db[x], k = iz > 0 ? (1 / iz - 45) / 75 : 1;
            k = k < 0 ? 0 : k > 1 ? 1 : k;
            uint32_t c = iz > 0 ? cb[x] : 0;
            float cr = c >> 16 & 255, cg = c >> 8 & 255, cb_ = c & 255;
            cb[x] = (uint32_t)(cr + (r - cr) * k) << 16 | (uint32_t)(cg + (g - cg) * k) << 8 | (uint32_t)(cb_ + (b - cb_) * k);
        }
    }
    for (int y = 0; y < H; y++) {
        const uint32_t *a = color_buf + (size_t)y * 2 * SW, *b = a + SW; uint8_t *o = out + (size_t)y * W * 3;
        for (int x = 0; x < W; x++) {
            uint32_t p = a[2 * x], q = a[2 * x + 1], r = b[2 * x], s = b[2 * x + 1];
            uint32_t rb = (p & 0xff00ff) + (q & 0xff00ff) + (r & 0xff00ff) + (s & 0xff00ff);
            uint32_t g = (p & 0xff00) + (q & 0xff00) + (r & 0xff00) + (s & 0xff00);
            o[3 * x] = rb >> 18; o[3 * x + 1] = g >> 10; o[3 * x + 2] = rb >> 2;
        }
    }
    int k = (int)clampf(fminf(W / 90.f, H / 130.f), 1, 6); char s[32];
    snprintf(s, sizeof s, "%06d", score);
    int w = text_w(s, k);
    fill(W - w - 5 * k, 2 * k, w + 3 * k + k / 2, 9 * k, 0x1b2030, .6f); text(s, W - w - 3 * k, 4 * k, k, 0xffffff);
    snprintf(s, sizeof s, "%d", purse);
    w = text_w(s, k);
    fill(W - w - 11 * k, 12 * k, w + 9 * k + k / 2, 9 * k, 0x1b2030, .6f); text(s, W - w - 3 * k, 14 * k, k, 0xffe066);
    fill(W - w - 9 * k, 14 * k, 4 * k, 5 * k, 0xf2a900, 1); fill(W - w - 8 * k, 15 * k, 2 * k, 3 * k, 0xffe066, 1);
    if (paused) centered("PAUSED", H * 2 / 5, k * 2, 0xffffff);
    else if (dead && !bot) {
        fill(0, H * 3 / 10, W, 40 * k, 0x1b2030, .72f);
        centered("BUILD FAILED", H * 3 / 10 + 5 * k, k * 2, 0xff6b6b);
        snprintf(s, sizeof s, "SCORE %d  BEST %d", score, best);
        centered(s, H * 3 / 10 + 20 * k, k, 0xffffff);
        centered("SPACE TO RETRY", H * 3 / 10 + 30 * k, k, 0xffe066);
    } else if (bot && focused && fmodf(clock_s, 1.4f) < 1) {
        centered("PRESS ANY KEY TO PLAY", H - 14 * k, k, 0xffffff);
    }
}

// ---------------------------------------------------------------- terminal

static volatile sig_atomic_t quit, resized = 1;
static void on_quit(int s) { (void)s; quit = 1; }
static void on_resize(int s) { (void)s; resized = 1; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void put(const char *s, size_t n) {
    while (n && !quit) {
        ssize_t w = write(1, s, n);
        if (w < 0 && errno != EINTR) { quit = 1; return; }
        if (w > 0) { s += w; n -= (size_t)w; }
    }
}

static void base64(const char *in, char *o) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(in);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint8_t)in[i] << 16 | (i + 1 < n ? (uint8_t)in[i + 1] << 8 : 0) | (i + 2 < n ? (uint8_t)in[i + 2] : 0);
        *o++ = T[v >> 18]; *o++ = T[v >> 12 & 63];
        *o++ = i + 1 < n ? T[v >> 6 & 63] : '='; *o++ = i + 2 < n ? T[v & 63] : '=';
    }
    *o = 0;
}

static void shm_name(char *s, unsigned n) { snprintf(s, 31, "/surf%d_%u", (int)getpid(), n); }

// The terminal reads and unlinks each frame; we sweep up any it skipped.
static void present(unsigned n, int cols, int rows) {
    char name[32], b64[64], cmd[256]; size_t size = (size_t)W * H * 3;
    if (n >= 30) { shm_name(name, n - 30); shm_unlink(name); }
    shm_name(name, n);
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) return;
    void *m = ftruncate(fd, (off_t)size) ? MAP_FAILED : mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) { shm_unlink(name); return; }
    memcpy(m, out, size); munmap(m, size);
    base64(name, b64);
    int len = snprintf(cmd, sizeof cmd, "\x1b[?2026h\x1b[H\x1b_Ga=T,q=2,i=1,p=1,C=1,f=24,t=s,s=%d,v=%d,c=%d,r=%d;%s\x1b\\\x1b[?2026l", W, H, cols, rows, b64);
    put(cmd, (size_t)len);
}

static void press(char key) { // u d l r, or a plain character
    if (key == 'q') { quit = 1; return; }
    if (key == 'p') { if (!bot && !dead) paused = !paused; return; }
    if (paused) { paused = 0; return; }
    if (bot) { bot = 0; reset(); return; }
    if (dead) { if (dead_for > .4f && (key == ' ' || key == 'u')) reset(); return; }
    if (key == 'l') go_side(-1);
    if (key == 'r') go_side(1);
    if (key == 'u' || key == ' ') go_up();
    if (key == 'd') go_down();
}

static void read_input(void) {
    char b[128]; struct pollfd p = {0, POLLIN, 0};
    if (poll(&p, 1, 0) <= 0) return;
    ssize_t n = read(0, b, sizeof b);
    if (n <= 0) { quit = 1; return; }
    for (ssize_t i = 0; i < n; i++) {
        if (b[i] == 27 && i + 2 < n && (b[i + 1] == '[' || b[i + 1] == 'O')) {
            char c = b[i + 2]; i += 2;
            if (c == 'A') press('u');
            else if (c == 'B') press('d');
            else if (c == 'C') press('r');
            else if (c == 'D') press('l');
            else if (c == 'I') focused = 1;
            else if (c == 'O') { focused = 0; paused = 0; bot = 1; } // back to work: autopilot takes over
            continue;
        }
        switch (b[i]) {
            case 'w': case 'k': press('u'); break;
            case 's': case 'j': press('d'); break;
            case 'a': case 'h': press('l'); break;
            case 'd': case 'l': press('r'); break;
            case 3: quit = 1; break;
            default: press(b[i]);
        }
    }
}

int main(int argc, char **argv) {
    seed = (uint32_t)time(0) | 1;
    if (argc == 6 && !strcmp(argv[1], "--shot")) {
        seed = 7; resize(atoi(argv[2]), atoi(argv[3])); reset();
        for (float t = 0; t < atof(argv[4]); t += 1 / 60.f) step(1 / 60.f);
        double a = now(); render(); fprintf(stderr, "render %.1f ms, crashes %d\n", (now() - a) * 1e3, crashes);
        FILE *f = fopen(argv[5], "wb"); if (!f) return 1;
        fprintf(f, "P6 %d %d 255\n", W, H); fwrite(out, 3, (size_t)W * H, f); return fclose(f);
    }
    if (argc == 3 && !strcmp(argv[1], "--bot")) {
        float top = 0; reset();
        for (float t = 0, end = atof(argv[2]); t < end; t += 1 / 60.f) { step(1 / 60.f); top = fmaxf(top, dist); }
        printf("crashes %d, longest run %.0f m\n", crashes, top); return 0;
    }
    if (!isatty(0) || !isatty(1)) { fprintf(stderr, "surf needs a terminal\n"); return 1; }
    struct termios saved, raw; tcgetattr(0, &saved); raw = saved;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO); tcsetattr(0, TCSANOW, &raw);
    signal(SIGINT, on_quit); signal(SIGTERM, on_quit); signal(SIGHUP, on_quit); signal(SIGWINCH, on_resize);
    const char *enter = "\x1b[?1049h\x1b[?25l\x1b[?1004h\x1b[2J", *leave = "\x1b_Ga=d,d=A,q=2\x1b\\\x1b[?1004l\x1b[?25h\x1b[?1049l";
    put(enter, strlen(enter)); reset();
    unsigned frame = 0; int cols = 80, rows = 24; double last = now();
    const double tick = 1 / 60.;
    while (!quit) {
        if (resized) {
            struct winsize ws = {0}; resized = 0; ioctl(1, TIOCGWINSZ, &ws);
            cols = ws.ws_col ? ws.ws_col : 80; rows = ws.ws_row ? ws.ws_row : 24;
            float w = ws.ws_xpixel ? ws.ws_xpixel : cols * 8, h = ws.ws_ypixel ? ws.ws_ypixel : rows * 16;
            float k = fminf(1, 900 / fmaxf(w, h)); // the terminal scales it back up
            resize((int)fmaxf(16, w * k), (int)fmaxf(16, h * k));
        }
        read_input();
        double t = now(); float dt = fminf((float)(t - last), .05f); last = t;
        if (!paused) step(dt);
        render(); present(frame++, cols, rows);
        double left = tick - (now() - t);
        if (left > 0) usleep((useconds_t)(left * 1e6));
    }
    quit = 0; put(leave, strlen(leave)); tcsetattr(0, TCSANOW, &saved);
    for (unsigned i = frame > 30 ? frame - 30 : 0; i < frame; i++) { char s[32]; shm_name(s, i); shm_unlink(s); }
    return 0;
}
