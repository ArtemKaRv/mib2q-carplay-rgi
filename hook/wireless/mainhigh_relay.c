/* MainHigh Wi-Fi AAC -> paced PCM RTP -> stock210 jitter buffer. Socket,
 * decoder and native playout lifetimes are independent of the voice stream. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "mainhigh_relay.h"
#include "audio_queue.h"
#include "pairing.h"
#include "../framework/logging.h"
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

DEFINE_LOG_MODULE(MAINHIGH);
#define RTP_HEADER 12u
#define RTP_CRYPTO 24u
#define PCM_PACKET_FRAMES 352u
#define LEAD_MS 150u
#define RTP_SSRC UINT32_C(0x4d484100)

struct cp_mainhigh_relay {
    cp_audio_queue *queue;
    cp_mainhigh_rtcp_t *rtcp;
    cp_audio_geometry geometry;
    struct in_addr peer;
    uint8_t key[32];
    int input, output, receive_buffer;
    uint16_t input_port, output_port, native_port;
    pthread_t receiver, pacer;
    pthread_mutex_t queue_lock, send_lock;
    ssize_t (*send_udp)(int,const void *,size_t,int,const struct sockaddr *,socklen_t);
    int receiving, pacing;
    unsigned stopped, epoch, armed;
    uint32_t played;
    uint64_t last_input;
    uint64_t received, missing, invalid, repaired, sent, blocked;
};

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}

static void put32(uint8_t *p,uint32_t value)
{
    p[0]=(uint8_t)(value>>24);p[1]=(uint8_t)(value>>16);
    p[2]=(uint8_t)(value>>8);p[3]=(uint8_t)value;
}

static int stopped(const cp_mainhigh_relay *r)
{
    return __atomic_load_n(&r->stopped,__ATOMIC_ACQUIRE)!=0;
}

static unsigned current_epoch(const cp_mainhigh_relay *r)
{
    return __atomic_load_n(&r->epoch,__ATOMIC_ACQUIRE);
}

static void set_priority(int priority)
{
#ifdef __QNX__
    struct sched_param param={0};
    param.sched_priority=priority;
    int rc=pthread_setschedparam(pthread_self(),SCHED_FIFO,&param);
    if(rc)LOG_WARN(LOG_MODULE,"scheduled priority %d unavailable: %d",priority,rc);
#else
    (void)priority;
#endif
}

struct rx_clock {
    unsigned epoch;
    int valid;
    uint16_t seq;
    uint32_t stamp,ssrc;
};

static int open_au(cp_mainhigh_relay *r,uint8_t *packet,size_t length)
{
    return length>RTP_HEADER+RTP_CRYPTO &&
           length<=RTP_HEADER+RTP_CRYPTO+CP_AUDIO_AU_MAX &&
           packet[0]==0x80u &&
           !cp_pair_open(r->key,packet+length-8,packet+4,8,packet+RTP_HEADER,
                         length-RTP_HEADER-RTP_CRYPTO,packet+length-24,packet+RTP_HEADER);
}

static int queue_au(cp_mainhigh_relay *r,const uint8_t *packet,size_t length,unsigned epoch)
{
    pthread_mutex_lock(&r->queue_lock);
    uint64_t now=now_ns();
    int accepted=epoch==current_epoch(r) &&
        !cp_audio_queue_put(r->queue,get32(packet+4),packet+RTP_HEADER,
                            length-RTP_HEADER-RTP_CRYPTO,now);
    if(accepted)r->last_input=now;
    pthread_mutex_unlock(&r->queue_lock);
    return accepted;
}

static void repair(cp_mainhigh_relay *r,const struct rx_clock *clock)
{
    if(!r->rtcp || !clock->valid || clock->epoch!=current_epoch(r))return;
    uint8_t packet[RTP_HEADER+RTP_CRYPTO+CP_AUDIO_AU_MAX];
    for(unsigned i=0;i<8;++i){
        size_t length=cp_mainhigh_rtcp_take_retransmit(r->rtcp,packet,sizeof(packet));
        if(!length)break;
        if(length<=RTP_HEADER+RTP_CRYPTO || get32(packet+8)!=clock->ssrc)continue;
        uint16_t seq=(uint16_t)((packet[2]<<8)|packet[3]);
        unsigned age=(uint16_t)(clock->seq-seq);
        if(!age || age>16 || clock->stamp-get32(packet+4)!=age*r->geometry.frames)continue;
        if(open_au(r,packet,length) && queue_au(r,packet,length,clock->epoch))++r->repaired;
    }
}

static void receive_au(cp_mainhigh_relay *r,struct rx_clock *clock,uint8_t *packet,size_t length)
{
    unsigned epoch=current_epoch(r);
    if(!open_au(r,packet,length)){++r->invalid;return;}
    uint16_t seq=(uint16_t)((packet[2]<<8)|packet[3]);
    uint32_t stamp=get32(packet+4),ssrc=get32(packet+8);
    unsigned advance=(uint16_t)(seq-clock->seq);
    if(!clock->valid || clock->epoch!=epoch || ssrc!=clock->ssrc ||
       ((packet[1]&0x80u) && advance!=1 && stamp-clock->stamp!=advance*r->geometry.frames)){
        *clock=(struct rx_clock){epoch,1,seq,stamp,ssrc};
    }else if(advance && advance<0x8000u){
        if(advance>1){
            r->missing+=advance-1;
            if(r->rtcp && advance<=9 && stamp-clock->stamp==advance*r->geometry.frames)
                (void)cp_mainhigh_rtcp_request_retransmit(r->rtcp,(uint16_t)(clock->seq+1),
                                                         (uint16_t)(advance-1));
        }
        clock->seq=seq;clock->stamp=stamp;
    }
    repair(r,clock);
    if(queue_au(r,packet,length,epoch)){
        ++r->received;
        if(!(r->received%256u))
            LOG_WARN(LOG_MODULE,"AAC relay rx=%llu missing=%llu invalid=%llu repaired=%llu",
                     (unsigned long long)r->received,(unsigned long long)r->missing,
                     (unsigned long long)r->invalid,(unsigned long long)r->repaired);
    }
}

static void *receive_audio(void *arg)
{
    cp_mainhigh_relay *r=arg;
    struct rx_clock clock={0};
    uint8_t packet[RTP_HEADER+RTP_CRYPTO+CP_AUDIO_AU_MAX+1];
    struct pollfd pfd={r->input,POLLIN,0};
    const struct timespec wait={0,1000000L};
    set_priority(21);
    while(!stopped(r) && !__atomic_load_n(&r->armed,__ATOMIC_ACQUIRE))nanosleep(&wait,NULL);
    while(!stopped(r)){
        int ready=poll(&pfd,1,20);
        if(ready<0 && errno==EINTR)continue;
        if(ready<0 || (ready && !(pfd.revents&POLLIN)))break;
        if(ready){
            struct sockaddr_in source;
            socklen_t length=sizeof(source);
            ssize_t n=recvfrom(r->input,packet,sizeof(packet),MSG_DONTWAIT,
                               (struct sockaddr *)&source,&length);
            if(n>0 && length==sizeof(source) && source.sin_family==AF_INET &&
               source.sin_addr.s_addr==r->peer.s_addr)
                receive_au(r,&clock,packet,(size_t)n);
        }else repair(r,&clock);
    }
    return NULL;
}

static int prepare_pcm(cp_mainhigh_relay *r,uint8_t *packet,unsigned epoch,
                       uint16_t seq,uint32_t stamp)
{
    int16_t pcm[PCM_PACKET_FRAMES*2];
    pthread_mutex_lock(&r->queue_lock);
    uint64_t now=now_ns();
    unsigned reserve=now-r->last_input<55000000u?r->geometry.frames:0;
    int ready=epoch==current_epoch(r) &&
        cp_audio_queue_can_render(r->queue,PCM_PACKET_FRAMES,reserve,now) &&
        !cp_audio_queue_read(r->queue,pcm,PCM_PACKET_FRAMES*2,now);
    pthread_mutex_unlock(&r->queue_lock);
    if(!ready)return 0;
    packet[0]=0x80;packet[1]=0x60;
    packet[2]=(uint8_t)(seq>>8);packet[3]=(uint8_t)seq;
    put32(packet+4,stamp);put32(packet+8,RTP_SSRC+epoch);
    for(unsigned i=0;i<PCM_PACKET_FRAMES*2;++i){
        uint16_t sample=(uint16_t)pcm[i];
        packet[RTP_HEADER+2*i]=(uint8_t)(sample>>8);
        packet[RTP_HEADER+2*i+1]=(uint8_t)sample;
    }
    return 1;
}

static void *pace_audio(void *arg)
{
    cp_mainhigh_relay *r=arg;
    const uint32_t lead=r->geometry.rate*LEAD_MS/1000u;
    const struct timespec wait={0,3000000L};
    uint8_t packet[RTP_HEADER+PCM_PACKET_FRAMES*4];
    uint32_t stamp=1;
    uint16_t seq=1;
    unsigned epoch=0;
    int pending=0,reported_clock=0;
    set_priority(19);
    while(!stopped(r)){
        unsigned current=current_epoch(r);
        if(epoch!=current){epoch=current;seq=1;stamp=1;pending=0;}
        uint32_t cursor=__atomic_load_n(&r->played,__ATOMIC_ACQUIRE);
        if(cursor && !reported_clock){
            LOG_WARN(LOG_MODULE,"native PCM playout clock active at %u",(unsigned)cursor);
            reported_clock=1;
        }
        if(!cursor)cursor=1;
        if((int32_t)(cursor-stamp)>0){
            stamp=cursor;
            if(pending)put32(packet+4,stamp);
        }
        /* Once native playout starts, its sample clock sets the limit.
         * The bounded startup burst allows native jitter to acquire lock. */
        for(unsigned i=0;i<6 && (int32_t)(cursor+lead-stamp)>=(int32_t)PCM_PACKET_FRAMES;++i){
            if(!pending)pending=prepare_pcm(r,packet,epoch,seq,stamp);
            if(!pending)break;
            pthread_mutex_lock(&r->send_lock);
            if(epoch!=current_epoch(r) || stopped(r)){
                pthread_mutex_unlock(&r->send_lock);
                break;
            }
            ssize_t n=r->send_udp(r->output,packet,sizeof(packet),MSG_DONTWAIT,NULL,0);
            pthread_mutex_unlock(&r->send_lock);
            if(n!=(ssize_t)sizeof(packet)){++r->blocked;break;}
            if(!r->sent)LOG_WARN(LOG_MODULE,"first paced PCM packet: %u frames to localhost:%u",
                                 PCM_PACKET_FRAMES,(unsigned)r->native_port);
            ++r->sent;++seq;stamp+=PCM_PACKET_FRAMES;pending=0;
        }
        nanosleep(&wait,NULL);
    }
    return NULL;
}

static int bind_udp(int fd,struct in_addr ip,uint16_t port,uint16_t *actual)
{
    struct sockaddr_in addr={0};
    socklen_t size=sizeof(addr);
    addr.sin_family=AF_INET;addr.sin_addr=ip;addr.sin_port=htons(port);
    if(bind(fd,(struct sockaddr *)&addr,size)!=0 ||
       getsockname(fd,(struct sockaddr *)&addr,&size)!=0)return -1;
    *actual=ntohs(addr.sin_port);
    return 0;
}

static int udp_socket(void)
{
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    if(fd<0)return -1;
    if(fcntl(fd,F_SETFD,FD_CLOEXEC)==0)return fd;
    close(fd);
    return -1;
}

cp_mainhigh_relay *cp_mainhigh_relay_start(
    uint64_t format,const uint8_t key[32],struct in_addr local,struct in_addr peer,
    uint16_t native_port,cp_mainhigh_rtcp_t *rtcp)
{
    cp_mainhigh_relay *r=calloc(1,sizeof(*r));
    if(!r)return NULL;
    r->input=r->output=-1;
    if(pthread_mutex_init(&r->queue_lock,NULL)!=0){free(r);return NULL;}
    if(pthread_mutex_init(&r->send_lock,NULL)!=0){
        pthread_mutex_destroy(&r->queue_lock);free(r);return NULL;
    }
    if(cp_audio_geometry_for(format,&r->geometry)!=0 || r->geometry.opus ||
       r->geometry.channels!=2 || !native_port)goto fail;
    r->send_udp=dlsym(RTLD_NEXT,"sendto");
    if(!r->send_udp)goto fail;
    r->epoch=1;r->peer=peer;r->native_port=native_port;r->rtcp=rtcp;
    memcpy(r->key,key,sizeof(r->key));
    r->queue=cp_audio_queue_create(format,LEAD_MS+20);
    if(!r->queue)goto fail;
    r->input=udp_socket();r->output=udp_socket();
    if(r->input<0 || r->output<0)goto fail;
    static const int sizes[]={768*1024,384*1024,192*1024};
    for(unsigned i=0;i<sizeof(sizes)/sizeof(*sizes);++i)
        if(setsockopt(r->input,SOL_SOCKET,SO_RCVBUF,&sizes[i],sizeof(sizes[i]))==0)break;
    socklen_t size=sizeof(r->receive_buffer);
    (void)getsockopt(r->input,SOL_SOCKET,SO_RCVBUF,&r->receive_buffer,&size);
    /* Both ports already pass the stock210 wireless PF range. */
    if(bind_udp(r->input,local,6003,&r->input_port) &&
       bind_udp(r->input,local,6002,&r->input_port))goto fail;
    struct sockaddr_in native={0};
    native.sin_family=AF_INET;native.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    native.sin_port=htons(native_port);
    if(bind_udp(r->output,native.sin_addr,0,&r->output_port) ||
       connect(r->output,(struct sockaddr *)&native,sizeof(native))!=0)goto fail;
    if(pthread_create(&r->receiver,NULL,receive_audio,r)!=0)goto fail;
    r->receiving=1;
    if(pthread_create(&r->pacer,NULL,pace_audio,r)!=0)goto fail;
    r->pacing=1;
    __atomic_store_n(&r->armed,1,__ATOMIC_RELEASE);
    LOG_WARN(LOG_MODULE,"AAC relay UDP %u -> PCM localhost:%u, receiveBuffer=%d leadMs=%u",
             (unsigned)r->input_port,(unsigned)native_port,r->receive_buffer,LEAD_MS);
    return r;
fail:
    cp_mainhigh_relay_stop(r);
    return NULL;
}

uint16_t cp_mainhigh_relay_port(const cp_mainhigh_relay *r) { return r->input_port; }
uint16_t cp_mainhigh_relay_sender(const cp_mainhigh_relay *r) { return r->output_port; }

int cp_mainhigh_relay_packet(const cp_mainhigh_relay *r,const uint8_t *packet,size_t length)
{
    return length==RTP_HEADER+PCM_PACKET_FRAMES*4 && packet[0]==0x80 && packet[1]==0x60 &&
           get32(packet+8)==RTP_SSRC+current_epoch(r);
}

void cp_mainhigh_relay_played(cp_mainhigh_relay *r,uint32_t timestamp)
{
    __atomic_store_n(&r->played,timestamp,__ATOMIC_RELEASE);
}

void cp_mainhigh_relay_reset(cp_mainhigh_relay *r)
{
    pthread_mutex_lock(&r->send_lock);
    pthread_mutex_lock(&r->queue_lock);
    cp_audio_queue_reset(r->queue);
    r->last_input=0;
    __atomic_store_n(&r->played,0,__ATOMIC_RELEASE);
    __atomic_add_fetch(&r->epoch,1,__ATOMIC_RELEASE);
    pthread_mutex_unlock(&r->queue_lock);
    pthread_mutex_unlock(&r->send_lock);
}

void cp_mainhigh_relay_pause(cp_mainhigh_relay *r)
{
    if(!r)return;
    pthread_mutex_lock(&r->send_lock);
    __atomic_store_n(&r->stopped,1,__ATOMIC_RELEASE);
    pthread_mutex_unlock(&r->send_lock);
}

void cp_mainhigh_relay_stop(cp_mainhigh_relay *r)
{
    if(!r)return;
    cp_mainhigh_relay_pause(r);
    if(r->receiving)pthread_join(r->receiver,NULL);
    if(r->pacing)pthread_join(r->pacer,NULL);
    if(r->input>=0)close(r->input);
    if(r->output>=0)close(r->output);
    if(r->pacing){
        cp_audio_queue_stats stats=cp_audio_queue_get_stats(r->queue);
        (void)stats;
        LOG_WARN(LOG_MODULE,"AAC relay end rx=%llu missing=%llu invalid=%llu repaired=%llu pcmPackets=%llu blocked=%llu gapFrames=%u decodeErrors=%u",
                 (unsigned long long)r->received,(unsigned long long)r->missing,
                 (unsigned long long)r->invalid,(unsigned long long)r->repaired,
                 (unsigned long long)r->sent,(unsigned long long)r->blocked,
                 stats.gap_frames,stats.decode_errors);
    }
    cp_audio_queue_destroy(r->queue);
    pthread_mutex_destroy(&r->queue_lock);pthread_mutex_destroy(&r->send_lock);
    volatile uint8_t *key=r->key;
    for(unsigned i=0;i<sizeof(r->key);++i)key[i]=0;
    free(r);
}
