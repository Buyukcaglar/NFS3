/* Online play through the nfs3.xyz lobby (wss://nfs3.xyz/net): one WebSocket that puts this machine
 * in a room and relays packets between the room's members. The game's IPX network rides on it
 * (src/runtime/win_sock.c): a member's IPX node is the 6-byte id the lobby gives it.
 *
 * Settings, USER/online.txt (key=value lines, all optional):
 *   online=1            0 keeps the game on the local network only
 *   name=...            the name the lobby shows (default "<platform> player")
 *   room=auto           auto: the shared room of this port, created when nobody has it open;
 *                       or a room code to join (a private room someone made)
 *   password=...        for a locked room
 *   server=nfs3.xyz
 *
 * Rooms only admit members of the same build, so players of this port meet each other, not the
 * browser version (a different program, which would fall out of step in a race). */
#ifndef ONLINE_H
#define ONLINE_H

#include <stdint.h>

#include "rt.h"

int online_start(Cpu *c);                       /* connect and enter a room (waits up to ~10 s); 1 if in one */
int online_up(void);                            /* in a room now */
const uint8_t *online_id(void);                 /* our id in the room (6 bytes) */
int online_is_peer(const uint8_t *id);          /* a member of our room (not us) */
int online_peer_list(uint8_t (*ids)[6], int max);
void online_send(const uint8_t *dst, const uint8_t *hdr, int nh, const void *p, int n);   /* [dst][hdr][p] */
void online_pump(void);                         /* keep the link going; received packets go to the hook */
extern void (*online_on_packet)(const uint8_t *src, const uint8_t *p, int n);

#endif
