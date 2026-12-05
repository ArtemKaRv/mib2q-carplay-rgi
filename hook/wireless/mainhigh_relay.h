#ifndef CP_MAINHIGH_RELAY_H
#define CP_MAINHIGH_RELAY_H

#include "mainhigh_rtcp.h"
#include <netinet/in.h>

typedef struct cp_mainhigh_relay cp_mainhigh_relay;

/* The phone sends to an existing PF-authorized port on uap0. Decoded PCM
 * goes through a private loopback sender into the real native jitter queue. */
cp_mainhigh_relay *cp_mainhigh_relay_start(
    uint64_t format, const uint8_t key[32], struct in_addr local, struct in_addr peer,
    uint16_t native_port, cp_mainhigh_rtcp_t *rtcp);
uint16_t cp_mainhigh_relay_port(const cp_mainhigh_relay *relay);
uint16_t cp_mainhigh_relay_sender(const cp_mainhigh_relay *relay);
int cp_mainhigh_relay_packet(const cp_mainhigh_relay *relay,const uint8_t *packet,size_t length);
void cp_mainhigh_relay_played(cp_mainhigh_relay *relay, uint32_t timestamp);
void cp_mainhigh_relay_reset(cp_mainhigh_relay *relay);
void cp_mainhigh_relay_pause(cp_mainhigh_relay *relay);
void cp_mainhigh_relay_stop(cp_mainhigh_relay *relay);

#endif
