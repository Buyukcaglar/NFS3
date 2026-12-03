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

#include "x86.h"
#include "autopilot.h"

#define AP_CAR 0x5e1124u
#define AP_ROAD 0x5dd93cu
#define AP_NODES 0x5dd940u
#define AP_NODE_SIZE 36u

static double fx16(uint32_t a) { return (int32_t)LD32(a) / 65536.0; }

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
