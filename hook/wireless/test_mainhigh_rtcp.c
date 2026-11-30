#include "mainhigh_rtcp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Stub cp_pair_open for host unit test of pure RTCP tracker functions. */
int cp_pair_open(const uint8_t key[32], const uint8_t nonce[8],
                 const void *aad, size_t aad_len, const void *cipher, size_t length,
                 const uint8_t tag[16], void *plain)
{
    (void)key; (void)nonce; (void)aad; (void)aad_len; (void)tag;
    memcpy(plain, cipher, length);
    return 0;
}

int main(void)
{
    struct cp_rtcp_tracker t;
    cp_rtcp_tracker_init(&t);

    /* 1. Normal progression + 16-bit wrap */
    assert(cp_rtcp_observe_seq(&t, 0xFFFE, 1000) == 1);
    assert(cp_rtcp_observe_seq(&t, 0xFFFE, 1001) == 0); /* duplicate */
    assert(cp_rtcp_observe_seq(&t, 0xFFFF, 2000) == 1);
    assert(cp_rtcp_observe_seq(&t, 0x0002, 3000) == 1); /* gap: 0x0000, 0x0001 missing */
    assert(t.gap_events == 1);

    /* 2. NACK coalescing across wrap */
    uint16_t first = 0, count = 0;
    assert(cp_rtcp_next_nack(&t, 3000, &first, &count) == 1);
    assert(first == 0x0000 && count == 2);
    uint8_t nack[8];
    assert(cp_rtcp_build_nack(first, count, nack) == 8);
    assert(nack[0] == 0x80 && nack[1] == 0xD5 && nack[4] == 0x00 && nack[5] == 0x00 && nack[7] == 0x02);

    /* 3. Retransmit recovery clears missing slot & suppresses second duplicate */
    assert(cp_rtcp_observe_seq(&t, 0x0000, 4000) == 1);
    assert(cp_rtcp_observe_seq(&t, 0x0000, 4001) == 0);
    /* Retry pacing: not due before 25ms, due at 25ms for remaining 0x0001 only */
    assert(cp_rtcp_next_nack(&t, 20000000ULL, &first, &count) == 0);
    assert(cp_rtcp_next_nack(&t, 30000000ULL, &first, &count) == 1);
    assert(first == 0x0001 && count == 1);

    /* 4. PT=212 Sync clock offset & drift */
    uint8_t sync1[20] = {0x80, 0xD4, 0, 4,  0,0,0,0,  0,0,0,10, 0,0,0,0,  0,0,0xBB,0x80};
    assert(cp_rtcp_parse_sync(&t, sync1, sizeof(sync1), 1000000000ULL, 48000) == 0);
    assert(t.sync.valid == 1);
    /* 1 second later, 48000 RTP samples */
    uint8_t sync2[20] = {0x80, 0xD4, 0, 4,  0,0,0xBB,0x80,  0,0,0,11, 0,0,0,0,  0,1,0x77,0x00};
    assert(cp_rtcp_parse_sync(&t, sync2, sizeof(sync2), 2000000000ULL, 48000) == 0);
    assert(t.sync.drift_ppm == 0);

    /* 5. PT=214 Retransmit Response unwrap */
    uint8_t rs[4 + 40] = {0};
    rs[0] = 0x80; rs[1] = 0xD6; rs[4] = 0x80;
    const uint8_t *inner = NULL; size_t inner_len = 0;
    assert(cp_rtcp_unwrap_retransmit(rs, sizeof(rs), &inner, &inner_len) == 0);
    assert(inner == rs + 4 && inner_len == 40);

    puts("test_mainhigh_rtcp: ALL PASS");
    return 0;
}
