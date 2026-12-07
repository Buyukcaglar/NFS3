/* Test autopilot for unattended benchmark races (key script code 0x206, keyq.h): drives the player's
 * car along the road, so a benchmark race goes round the track with the field instead of into the
 * first fence. Same inputs every time; it only reads guest memory, and touches nothing but the pad.
 *
 * What it reads (NFS3 1.x as lifted here; found by diffing deterministic runs that differ in one
 * steering input):
 *   0x5e1124  the player's car: +0x00 index of the road node it is at, +0x0c position (x, y, z,
 *             16.16 fixed point, the road's frame), +0xa0 velocity (float x, y, z, m/s),
 *             +0xd4 forward vector (float x, y, z)
 *   0x5dd93c  pointer to the road nodes, 36 bytes each: position (x, y, z, 16.16) first
 *   0x5dd940  number of road nodes (a lap)
 * Steering right (stick +x) turns the heading atan2(forward.x, forward.z) up. */
#include <math.h>
#include <stdio.h>

#include "x86.h"
#include "autopilot.h"
#include "plat.h"
#include "rt.h"

#define AP_CAR 0x5e1124u
#define AP_ROAD 0x5dd93cu
#define AP_NODES 0x5dd940u
#define AP_NODE_SIZE 36u
#define AP_CARS 8u                      /* the race's cars: AP_CAR first, then the others, 0x9ac bytes apart */
#define AP_CAR_SIZE 0x9acu

static double fx16(uint32_t a) { return (int32_t)LD32(a) / 65536.0; }

int autopilot_carlog_on;
uint32_t autopilot_hitch_ms;
void autopilot_carlog(void) {
    static uint32_t last;
    uint32_t road, n, now, i;
    char line[512];
    int k = 0;
    if (!autopilot_carlog_on || !x86_mem) return;
    now = plat_ticks_ms();
    if (autopilot_hitch_ms && rt_race_display) {
        static uint32_t race_t0, next;
        if (!race_t0) { race_t0 = now; next = now + 20000u; }
        if ((int32_t)(now - next) >= 0) {
            rt_log("cars: holding this frame %u ms (USER/carlog)", (unsigned)autopilot_hitch_ms);
            plat_sleep_ms(autopilot_hitch_ms);
            next = plat_ticks_ms() + 20000u;
            last = 0;                   /* the cars right after it */
            now = plat_ticks_ms();
        }
    }
    if (now - last < 500u) return;
    last = now;
    road = LD32(AP_ROAD);
    n = LD32(AP_NODES);
    if (road < 0x10000u || n < 16u || n > 20000u) return;
    for (i = 0; i < AP_CARS && k < (int)sizeof line - 64; i++) {
        uint32_t c = AP_CAR + i * AP_CAR_SIZE, node = LD32(c), a, b;
        double cx, cz, rx, rz, len, side, fx, fz, head, v;
        if (node >= n) { k += snprintf(line + k, sizeof line - (size_t)k, " | -"); continue; }
        a = road + node * AP_NODE_SIZE;
        b = road + ((node + 1u) % n) * AP_NODE_SIZE;
        rx = fx16(b) - fx16(a); rz = fx16(b + 8) - fx16(a + 8);
        len = sqrt(rx * rx + rz * rz);
        if (len < 1e-6) len = 1e-6;
        cx = fx16(c + 0x0c) - fx16(a); cz = fx16(c + 0x14) - fx16(a + 8);
        side = (cx * rz - cz * rx) / len;                       /* + right of the centre line */
        fx = LDF32(c + 0xd4); fz = LDF32(c + 0xdc);
        head = (atan2(fx, fz) - atan2(rx, rz)) * 180.0 / M_PI;
        while (head > 180.0) head -= 360.0;
        while (head < -180.0) head += 360.0;
        v = sqrt((double)LDF32(c + 0xa0) * LDF32(c + 0xa0) + (double)LDF32(c + 0xa8) * LDF32(c + 0xa8));
        k += snprintf(line + k, sizeof line - (size_t)k, " | %u %+.1f %+.0f %.0f", (unsigned)node, side, head, v);
    }
    rt_log("cars %.1f s (node, metres right of centre, heading vs road in degrees, m/s):%s", now / 1000.0, line);
}

int autopilot_drive(InputPad *pad) {
    uint32_t road, n, node, k, t;
    double cx, cz, fx, fz, vx, vz, v, dx, dz, err, steer;
    if (!x86_mem) return 0;
    road = LD32(AP_ROAD);
    n = LD32(AP_NODES);
    node = LD32(AP_CAR);
    if (road < 0x10000u || n < 16u || n > 20000u || node >= n) return 0;   /* not racing */
    cx = fx16(AP_CAR + 0x0c);
    cz = fx16(AP_CAR + 0x14);
    fx = LDF32(AP_CAR + 0xd4);
    fz = LDF32(AP_CAR + 0xdc);
    vx = LDF32(AP_CAR + 0xa0);
    vz = LDF32(AP_CAR + 0xa8);
    if (!(fx * fx + fz * fz > 0.25) || !(fabs(cx) < 1e6) || !(fabs(cz) < 1e6)) return 0;
    v = sqrt(vx * vx + vz * vz);
    /* aim at a node further ahead the faster the car goes (nodes are about 4-5 m apart) */
    k = 3u + (uint32_t)(v * 0.3);
    if (k > 24u) k = 24u;
    t = road + ((node + k) % n) * AP_NODE_SIZE;
    dx = fx16(t) - cx;
    dz = fx16(t + 8) - cz;
    err = atan2(dx, dz) - atan2(fx, fz);
    while (err > M_PI) err -= 2 * M_PI;
    while (err < -M_PI) err += 2 * M_PI;
    steer = err * 3.0;
    if (steer > 1.0) steer = 1.0;
    if (steer < -1.0) steer = -1.0;
    pad->connected = 1;
    pad->lx = (int16_t)(steer * 32767.0);
    /* full gas, but brake into sharp bends at speed */
    if (fabs(err) > 0.45 && v > 22.0) {
        pad->l2 = 255; pad->buttons |= 1u << PAD_L2;
    } else {
        pad->r2 = 255; pad->buttons |= 1u << PAD_R2;
    }
    return 1;
}
