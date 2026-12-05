/* Loopback relay test. Stub the codec/AEAD to isolate socket ownership,
 * native PCM packet format, feedback pacing and teardown. */
#include "audio_codec.h"
#include "mainhigh_relay.h"
#include "pairing.h"
#include <arpa/inet.h>
#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct cp_audio_codec { int reserved; };
int cp_audio_geometry_for(uint64_t format,cp_audio_geometry *geometry)
{
    if(format!=CP_AUDIO_AAC)return -1;
    *geometry=(cp_audio_geometry){48000,2,1024,0};
    return 0;
}
cp_audio_codec *cp_audio_codec_create(uint64_t format,int encoder)
{
    assert(format==CP_AUDIO_AAC && !encoder);
    return calloc(1,sizeof(cp_audio_codec));
}
void cp_audio_codec_destroy(cp_audio_codec *codec) { free(codec); }
void cp_audio_codec_reset(cp_audio_codec *codec) { assert(codec); }
int cp_audio_codec_decode(cp_audio_codec *codec,const void *au,size_t length,
                          int16_t *pcm,size_t samples,unsigned *frames)
{
    assert(codec && length==1 && samples==2048);
    for(size_t i=0;i<samples;++i)pcm[i]=(int16_t)(0x1200 | *(const uint8_t *)au);
    *frames=1024;
    return 0;
}
int cp_pair_open(const uint8_t key[32],const uint8_t nonce[8],const void *aad,size_t aad_len,
                 const void *cipher,size_t length,const uint8_t tag[16],void *plain)
{
    assert(key && nonce && aad && aad_len==8 && cipher==plain);
    return tag[0]!=0x24 || length!=1;
}

static struct sockaddr_in address(uint32_t ip,uint16_t port)
{
    struct sockaddr_in addr={0};
    addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(ip);addr.sin_port=htons(port);
    return addr;
}
static int open_udp(uint32_t ip,uint16_t *port)
{
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    assert(fd>=0);
    struct sockaddr_in addr=address(ip,*port);
    socklen_t size=sizeof(addr);
    assert(!bind(fd,(struct sockaddr *)&addr,size));
    assert(!getsockname(fd,(struct sockaddr *)&addr,&size));
    *port=ntohs(addr.sin_port);
    return fd;
}
static void send_frames(int fd,uint16_t port,unsigned count,uint8_t value,int valid)
{
    struct sockaddr_in dst=address(INADDR_LOOPBACK,port);
    for(unsigned i=0;i<count;++i){
        unsigned stamp=32000u+i*1024u;
        uint8_t packet[37]={0x80,0x60,(uint8_t)(i>>8),(uint8_t)i,
                            (uint8_t)(stamp>>24),(uint8_t)(stamp>>16),(uint8_t)(stamp>>8),(uint8_t)stamp,
                            1,2,3,4,value,(uint8_t)(valid?0x24:0x33)};
        assert(sendto(fd,packet,sizeof(packet),0,(struct sockaddr *)&dst,sizeof(dst))==sizeof(packet));
    }
}
static uint32_t receive_pcm(int fd,const cp_mainhigh_relay *relay,uint8_t value,unsigned seq)
{
    struct pollfd p={fd,POLLIN,0};
    assert(poll(&p,1,1000)==1);
    uint8_t packet[1600];
    struct sockaddr_in addr;
    socklen_t size=sizeof(addr);
    ssize_t n=recvfrom(fd,packet,sizeof(packet),0,(struct sockaddr *)&addr,&size);
    assert(n==1420 && cp_mainhigh_relay_packet(relay,packet,(size_t)n));
    assert(addr.sin_addr.s_addr==htonl(INADDR_LOOPBACK));
    assert(ntohs(addr.sin_port)==cp_mainhigh_relay_sender(relay));
    assert(((unsigned)packet[2]<<8 | packet[3])==seq);
    for(unsigned i=12;i<1420;i+=2)assert(packet[i]==0x12 && packet[i+1]==value);
    return (uint32_t)packet[4]<<24 | (uint32_t)packet[5]<<16 | (uint32_t)packet[6]<<8 | packet[7];
}
int main(void)
{
    uint16_t native_port=0,phone_port=0,wrong_port=0,occupied=6003;
    int native=open_udp(INADDR_LOOPBACK,&native_port);
    int phone=open_udp(INADDR_LOOPBACK,&phone_port);
    int wrong=open_udp(INADDR_LOOPBACK+1,&wrong_port);
    int blocker=open_udp(INADDR_LOOPBACK,&occupied);
    struct in_addr loopback={htonl(INADDR_LOOPBACK)};
    uint8_t key[32]={0};
    cp_mainhigh_relay *relay=cp_mainhigh_relay_start(CP_AUDIO_AAC,key,loopback,loopback,native_port,NULL);
    assert(relay && cp_mainhigh_relay_port(relay)==6002);
    uint16_t port=cp_mainhigh_relay_port(relay);
    struct pollfd p={native,POLLIN,0};
    send_frames(wrong,port,18,0x55,1);
    send_frames(phone,port,18,0x66,0);
    assert(poll(&p,1,230)==0);
    send_frames(phone,port,18,0x34,1);
    for(unsigned i=0;i<20;++i)assert(receive_pcm(native,relay,0x34,i+1)==1+i*352);
    /* Native reader stalls. Relay keeps the bounded lead and consumes more
     * source only once play position advances. */
    assert(poll(&p,1,35)==0);
    cp_mainhigh_relay_played(relay,1+10*352);
    for(unsigned i=20;i<30;++i)assert(receive_pcm(native,relay,0x34,i+1)==1+i*352);
    assert(poll(&p,1,35)==0);
    cp_mainhigh_relay_reset(relay);
    send_frames(phone,port,18,0x56,1);
    assert(receive_pcm(native,relay,0x56,1)==1);
    cp_mainhigh_relay_stop(relay);
    int reused=open_udp(INADDR_LOOPBACK,&port);
    assert(port==6002);
    close(reused);close(blocker);close(wrong);close(phone);close(native);
    puts("MainHigh relay: bound peer, verified PCM RTP, native-clock lead, reset and socket reuse PASS");
    return 0;
}
