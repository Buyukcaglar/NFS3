/* PS3: Logitech steering wheels on USB (wheel_ps3.c) */
#ifndef WHEEL_PS3_H
#define WHEEL_PS3_H
typedef struct {
    int present;
    int steer;                          /* -1000 (left) .. 1000 (right) at the wheel's ends, 5 % dead zone */
    float pos;                          /* the wheel's own position -1..1 (for the forces) */
    float gas, brake;                   /* 0..1 */
    unsigned char cross, square, circle, triangle, l1, r1, l2, r2, select, start, l3, r3;
    unsigned char up, down, left, right;
} wheel_input;
int wheel_init(void);                   /* 1: the driver is registered */
int wheel_poll(wheel_input *out);       /* 1 while a wheel is attached and running */
void wheel_stop(void);
#endif
