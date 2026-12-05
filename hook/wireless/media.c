/* Stock210-only media adapters. See docs/wireless-carplay/STOCK210_MEDIA_CRYPTO_ABI.md.
 * All SDK objects remain private to pairing_sdk.c. Here CF objects are stock's.
 * This module is opt-in until the complete offline/media validation passes. */
#include "media.h"
#include "stock210_abi.h"
#include "audio_stream.h"
#include "mainhigh_rtcp.h"
#include "mainhigh_relay.h"
#include "../audio/buffered_wireless.h"
#include <sys/socket.h>
#include <unistd.h>
#include <limits.h>

DEFINE_LOG_MODULE(WMEDIA);
#define SESSIONS 8
#ifdef MHI2Q_WIRELESS_ALT
#define STREAMS 4
#else
#define STREAMS 3
#endif
#define HISTORY 32
#define FRAME_LIMIT (16u * 1024u * 1024u)
#define IAP2_LINK_BYTES 8192u

enum { S_EVENT_CLIENT=704, S_MAIN=720, S_ALT=2896, S_SCREEN=5140,
       SCREEN_HEADER=72, SCREEN_AES_VALID=484, NET_READ=20 };
struct media_stream {
    int active, type, wire_type;
    uint64_t id, generation, send_nonce, receive_nonce, audio_format;
    int failed;
    uint8_t read_key[32], write_key[32];
    uint16_t send_sequence;
    int sequence_set;
    uint16_t peer_control_port;
    cp_mainhigh_rtcp_t *rtcp;
    cp_mainhigh_relay *relay;
    uint16_t rx_sequence;
    uint32_t rx_timestamp, rx_ssrc;
    unsigned rx_frames;
    int rx_started;
    uint64_t rx_packets, rx_missing, rx_reordered, rx_clock_jumps;
    uint64_t rx_header_errors, rx_auth_errors, rx_queue_errors, rx_repairs;
};
struct media_session {
    void *owner, *session;
    uint64_t generation;
    int retired, timing_fd;
    uint8_t event_read[32], event_write[32];
    struct media_stream streams[STREAMS];
    uint64_t used[HISTORY];
    unsigned used_count;
    uint8_t *iap2_input;
    size_t iap2_length;
    int iap2_proposed, iap2_tx_busy;
};
static struct media_session sessions[SESSIONS];
static pthread_mutex_t media_lock = PTHREAD_MUTEX_INITIALIZER;
/* Fixed direction gates pin audio sidecars while I/O uses them. Registry
 * lookups never wait for I/O with media_lock held. Mutations take TX -> RX ->
 * media; data operations take only their direction -> media for revalidation.
 * Stock owns/join-cancels native workers before final context destruction. */
static pthread_mutex_t media_tx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t media_rx_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t media_generation;
static void media_mutation_lock(void)
{
    pthread_mutex_lock(&media_tx_lock);
    pthread_mutex_lock(&media_rx_lock);
    pthread_mutex_lock(&media_lock);
}
static void media_mutation_unlock(void)
{
    pthread_mutex_unlock(&media_lock);
    pthread_mutex_unlock(&media_rx_lock);
    pthread_mutex_unlock(&media_tx_lock);
}
static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { int used, fd; cp_pair_connection *transport; } events[SESSIONS];
static void erase(void *p, size_t n) { volatile uint8_t *b=p; while (n--) *b++=0; }
static void nonce_bytes(uint64_t value, uint8_t out[8])
{ unsigned i; for (i=0;i<8;++i) out[i]=(uint8_t)(value>>(8*i)); }

/* Stock CFLite only; none of these are namespaced 280 objects. */
static struct {
    void *(*string)(void *, const char *, unsigned);
    void (*release)(const void *);
    void *(*get)(const void *, const void *);
    uint32_t (*type)(const void *), (*dict_type)(void), (*array_type)(void);
    long (*count)(const void *);
    void *(*at)(const void *, long);
    int64_t (*integer)(void *, const void *, int *);
    void (*set_integer)(void *, const void *, int64_t);
    void (*remove)(void *, const void *);
    void *(*parse)(const void *, size_t, uint32_t, uint32_t, int *);
    void *(*serialize)(void *, const void *, long, long, void **);
    const uint8_t *(*bytes)(const void *);
    long (*length)(const void *);
    int (*body_length)(void *, size_t);
    int ready;
} cf;
static pthread_once_t cf_once = PTHREAD_ONCE_INIT;
static void resolve_cf(void)
{
#define RESOLVE(member,name) *(void **)(&cf.member)=dlsym(RTLD_NEXT,name); if (!cf.member) return
    RESOLVE(string,"CFStringCreateWithCString"); RESOLVE(release,"CFRelease");
    RESOLVE(get,"CFDictionaryGetValue"); RESOLVE(type,"CFGetTypeID");
    RESOLVE(dict_type,"CFDictionaryGetTypeID"); RESOLVE(array_type,"CFArrayGetTypeID");
    RESOLVE(count,"CFArrayGetCount"); RESOLVE(at,"CFArrayGetValueAtIndex");
    RESOLVE(integer,"CFDictionaryGetInt64"); RESOLVE(set_integer,"CFDictionarySetInt64");
    RESOLVE(remove,"CFDictionaryRemoveValue"); RESOLVE(parse,"CFCreateWithPlistBytes");
    RESOLVE(serialize,"CFPropertyListCreateData"); RESOLVE(bytes,"CFDataGetBytePtr");
    RESOLVE(length,"CFDataGetLength"); RESOLVE(body_length,"HTTPMessageSetBodyLength");
#undef RESOLVE
    cf.ready=1;
}
static void *key(const char *s) { return cf.string(NULL,s,0x08000100); }
static void *get(void *dict,const char *name)
{ if(!dict || cf.type(dict)!=cf.dict_type())return NULL; void *k=key(name), *v=k?cf.get(dict,k):NULL; if(k)cf.release(k); return v; }
static int64_t number(void *dict,const char *name,int *err)
{ if(!dict || cf.type(dict)!=cf.dict_type()){if(err)*err=kParamErr;return 0;} void *k=key(name); int64_t n=0; if(k){n=cf.integer(dict,k,err);cf.release(k);}else if(err)*err=kNoMemoryErr; return n; }
static void remove_key(void *dict,const char *name)
{ void *k=key(name); if(k){cf.remove(dict,k);cf.release(k);} }
static void set_number(void *dict,const char *name,int64_t n)
{ void *k=key(name); if(k){cf.set_integer(dict,k,n);cf.release(k);} }
static void *stream_array(void *dict)
{ void *a=get(dict,"streams"); return a && cf.type(a)==cf.array_type()?a:NULL; }

static struct {
    void *(*retain)(const void *);
    void *(*dict)(void *,long,const void *,const void *);
    void (*set)(void *,const void *,const void *);
    void *(*data)(void *,const uint8_t *,long);
    uint32_t (*data_type)(void);
    unsigned char (*equal)(const void *,const void *);
    void *(*queue)(void *);
    void (*enqueue)(void *,void *,void (*)(void *));
    int (*send)(void *,void *,void *,void *);
    const void *key_callbacks,*value_callbacks;
    int ready;
} iap2_cf;
static pthread_once_t iap2_once=PTHREAD_ONCE_INIT;
static void resolve_iap2(void)
{
#define IAP2_SYM(member,name) *(void **)(&iap2_cf.member)=dlsym(RTLD_NEXT,name); if(!iap2_cf.member)return
    IAP2_SYM(retain,"CFRetain"); IAP2_SYM(dict,"CFDictionaryCreateMutable");
    IAP2_SYM(set,"CFDictionarySetValue"); IAP2_SYM(data,"CFDataCreate");
    IAP2_SYM(data_type,"CFDataGetTypeID"); IAP2_SYM(equal,"CFEqual");
    IAP2_SYM(queue,"AirPlayReceiverSessionGetDispatchQueue");
    IAP2_SYM(enqueue,"dispatch_async_f"); IAP2_SYM(send,"AirPlayReceiverSessionSendCommand");
    IAP2_SYM(key_callbacks,"kCFLDictionaryKeyCallBacksCFLTypes");
    IAP2_SYM(value_callbacks,"kCFLDictionaryValueCallBacksCFLTypes");
#undef IAP2_SYM
    iap2_cf.ready=1;
}
static int iap2_enabled(void)
{
    const char *value=getenv("MHI2Q_CP_WIFI_IAP2");
    if(!value || strcmp(value,"1")) return 0;
    pthread_once(&iap2_once,resolve_iap2);
    return iap2_cf.ready;
}
static int iap2_offered(void *request)
{
    void *features=get(request,"features");
    if(!features || cf.type(features)!=cf.array_type())return 0;
    void *feature=key("iAPChannel");
    if(!feature)return 0;
    int found=0;
    for(long i=0,n=cf.count(features);i<n && i<64 && !found;++i){
        void *entry=cf.at(features,i);
        found=entry && iap2_cf.equal(entry,feature);
    }
    cf.release(feature);
    return found;
}

static void audio_receive_buffer(int fd,int64_t port)
{
    struct sockaddr_in address;
    socklen_t length=sizeof(address);
    if(fd<=2 || port<=0 || port>65535 ||
       getsockname(fd,(struct sockaddr *)&address,&length)!=0 ||
       length!=sizeof(address) || address.sin_family!=AF_INET ||
       ntohs(address.sin_port)!=(uint16_t)port) return;
    static const int sizes[]={768*1024,384*1024,192*1024};
    int before=0,after=0;
    length=sizeof(before);
    (void)getsockopt(fd,SOL_SOCKET,SO_RCVBUF,&before,&length);
    for(unsigned i=0;i<sizeof(sizes)/sizeof(*sizes);++i){
        if(before>=sizes[i] ||
           setsockopt(fd,SOL_SOCKET,SO_RCVBUF,&sizes[i],sizeof(sizes[i]))==0) break;
    }
    length=sizeof(after);
    (void)getsockopt(fd,SOL_SOCKET,SO_RCVBUF,&after,&length);
    LOG_WARN(LOG_MODULE,"MainHigh UDP dataPort=%lld receiveBuffer=%d -> %d bytes",
             (long long)port,before,after);
}
int cp_media_enabled(void)
{ const char *s=getenv("MHI2Q_CP_WIRELESS_MEDIA"); return s && !strcmp(s,"1"); }
int cp_media_available(void)
{ pthread_once(&cf_once,resolve_cf); return cp_media_enabled() && cf.ready; }
#ifdef MHI2Q_WIRELESS_ALT
int cp_media_alt_available(void)
{
    const char *flag=getenv("MHI2Q_CP_WIRELESS_ALT");
#ifdef MHI2Q_WIRELESS_ALT_QEMU
    if(!flag)flag=getenv("MHI2Q_CP_WIRELESS_ALT_QEMU");
#endif
    return cp_dio_owner_is_wireless() && flag && !strcmp(flag,"1") && cp_media_available();
}
#endif

int cp_media_normalize_setup(void *message)
{
    int err=0;
    void *dict, *data;
    pthread_once(&cf_once,resolve_cf);
    if(!cf.ready)return kUnsupportedErr;
    dict=cf.parse(cp210_ptr(message,CP210_MSG_BODY_PTR),cp210_get(message,CP210_MSG_BODY_OFFSET),
                  1,cf.dict_type(),&err);
    if(!dict)return err?err:kParamErr;
    /* Paired modern SETUP has no legacy MFi-SAP AES envelope. The stock
     * dispatcher sees the same request except for its obsolete AES fields. */
    remove_key(dict,"et"); remove_key(dict,"ekey"); remove_key(dict,"eiv");
    data=cf.serialize(NULL,dict,200,0,NULL);
    if(!data)err=kParamErr;
    else {
        long n=cf.length(data);
        if(n<0 || n>CP_PAIR_BODY_MAX)err=kParamErr;
        else {
            /* Preserve parsed URL/header pointers and pipelined extra bytes.
             * Only this dispatch's in-memory plist is replaced. */
            err=cf.body_length(message,(size_t)n);
            if(!err){
                memcpy(cp210_ptr(message,CP210_MSG_BODY_PTR),cf.bytes(data),(size_t)n);
                cp210_set(message,CP210_MSG_BODY_OFFSET,(uint32_t)n);
                cp210_set(message,CP210_MSG_CONTENT_LENGTH,(uint32_t)n);
                cp210_set(message,CP210_MSG_CONTENT_LENGTH+4,0);
            }
        }
        cf.release(data);
    }
    cf.release(dict);
    return err;
}
static struct media_session *find_session(void *session)
{ unsigned i;for(i=0;i<SESSIONS;++i)if(sessions[i].owner && sessions[i].session==session)return &sessions[i];return NULL; }
struct media_ticket {
    struct media_session *session;
    uint64_t generation, streams[STREAMS];
};
static struct media_ticket media_capture(void *identity,int owner)
{
    struct media_ticket t={0};
    pthread_mutex_lock(&media_lock);
    for(unsigned i=0;i<SESSIONS;++i)if(sessions[i].owner &&
        (owner?sessions[i].owner:sessions[i].session)==identity) {
        t.session=&sessions[i];t.generation=sessions[i].generation;
        for(unsigned j=0;j<STREAMS;++j)t.streams[j]=sessions[i].streams[j].generation;
        break;
    }
    pthread_mutex_unlock(&media_lock);return t;
}
/* media_lock held; static slots stay addressable even after their owner died. */
static int media_matches(struct media_ticket t)
{ return t.session && t.session->owner && t.session->generation==t.generation; }
uint64_t cp_media_audio_format(void *jitter)
{
    uint64_t format=0;
    unsigned i,j;
    pthread_mutex_lock(&media_lock);
    for(i=0;i<SESSIONS;++i)if(sessions[i].owner)for(j=0;j<2;++j)
        if(sessions[i].streams[j].active &&
           (uint8_t *)sessions[i].session+(j?S_ALT:S_MAIN)+32==(uint8_t *)jitter)
            format=sessions[i].streams[j].audio_format;
    pthread_mutex_unlock(&media_lock);
    return format;
}
/* Native stock210 jitter fields, verified in MU1329 RTPJitterBufferRead:
 * sample cursor at +1520 and prebuffer flag at +1537. */
static cp_mainhigh_relay *mainhigh_for_jitter(void *jitter)
{
    for(unsigned i=0;i<SESSIONS;++i)
        if(sessions[i].owner && sessions[i].streams[0].active &&
           (uint8_t *)sessions[i].session+S_MAIN+32==(uint8_t *)jitter)
            return sessions[i].streams[0].relay;
    return NULL;
}
int cp_media_mainhigh_native(void *jitter)
{
    pthread_mutex_lock(&media_lock);
    int active=mainhigh_for_jitter(jitter)!=NULL;
    pthread_mutex_unlock(&media_lock);
    return active;
}
void cp_media_mainhigh_clock(void *jitter,int reset)
{
    pthread_mutex_lock(&media_lock);
    cp_mainhigh_relay *relay=mainhigh_for_jitter(jitter);
    if(relay){
        if(reset)cp_mainhigh_relay_reset(relay);
        else if(!((const uint8_t *)jitter)[1537])
            cp_mainhigh_relay_played(relay,cp210_get(jitter,1520));
    }
    pthread_mutex_unlock(&media_lock);
}
static int slot_for(int type) {
#ifdef MHI2Q_WIRELESS_ALT
    if(type==111 && cp_media_alt_available())return 3;
#endif
    return type==100 || (type==102 && cp_wireless_audio_enabled())?0:type==101?1:type==110?2:-1;
}
#ifdef MHI2Q_WIRELESS_ALT
int cp_media_alt_claim(void *session, uint64_t connection_id, uint8_t key[32])
{
    int err=kStateErr;
    struct media_session *m;
    if(!key)return kParamErr;
    erase(key,32);
    if(!cp_media_alt_available())return kUnsupportedErr;
    pthread_mutex_lock(&media_lock);
    m=find_session(session);
    if(m && !m->retired && m->streams[3].active && !m->streams[3].failed &&
       connection_id && m->streams[3].id==connection_id) {
        memcpy(key,m->streams[3].read_key,32);
        /* Claim exactly once, even if the following socket setup fails. */
        m->streams[3].failed=1;
        err=0;
    }
    pthread_mutex_unlock(&media_lock);
    return err;
}
#endif
static int derive_stream(cp_pair_connection *pair,struct media_stream *stream)
{
    char salt[64];
    snprintf(salt,sizeof(salt),"DataStream-Salt%llu",(unsigned long long)stream->id);
    int err=cp_pair_derive(pair,salt,"DataStream-Output-Encryption-Key",stream->read_key);
    if(!err)err=cp_pair_derive(pair,salt,"DataStream-Input-Encryption-Key",stream->write_key);
    return err;
}
int cp_media_prepare(void *owner,void *session,void *request,cp_pair_connection *pair)
{
    struct media_session pending, *m;
    void *array;
    long count,i;
    unsigned j;
    int err=0, fresh=0, buffered_seen=0;
    pthread_once(&cf_once,resolve_cf);
    if(!cf.ready || !cp_pair_is_encrypted(pair))return kStateErr;
    struct media_ticket ticket=media_capture(session,0);
    media_mutation_lock();
    m=find_session(session);
    if((ticket.session && !media_matches(ticket)) || (!ticket.session && m)) {err=kStateErr;goto exit;}
    if(!m)for(j=0;j<SESSIONS;++j)if(sessions[j].owner==owner){err=kStateErr;goto exit;}
    if(!m){for(j=0;j<SESSIONS;++j)if(!sessions[j].owner){m=&sessions[j];break;}fresh=1;}
    if(!m || m->retired){err=kStateErr;goto exit;}
    pending=*m;
    if(fresh){
        if(media_generation==UINT64_MAX){err=kStateErr;goto exit;}
        pending.generation=++media_generation;
        pending.owner=owner;pending.session=session;
        err=cp_pair_derive(pair,"Events-Salt","Events-Read-Encryption-Key",pending.event_read);
        if(!err)err=cp_pair_derive(pair,"Events-Salt","Events-Write-Encryption-Key",pending.event_write);
        if(err)goto exit;
    }
    array=stream_array(request);
    if(get(request,"streams") && !array){err=kParamErr;goto exit;}
    count=array?cf.count(array):0;
    if(count<0 || count>STREAMS+1){err=kUnsupportedErr;goto exit;}
    for(i=0;i<count;++i){
        void *desc=cf.at(array,i);
        if(!desc || cf.type(desc)!=cf.dict_type()){err=kParamErr;goto exit;}
        int type=(int)number(desc,"type",&err), slot=slot_for(type);
        if(!err && type==103){
            /* APAP carries its own authenticated SETUP shk, format index and
             * lifecycle. Delegate to the same receiver used by wired, before
             * committing any new realtime stream or mutating the request. */
            if(buffered_seen++ || !spa_buffered_wireless_validate){err=kUnsupportedErr;goto exit;}
            err=spa_buffered_wireless_validate(session,desc);
            if(err)goto exit;
            continue;
        }
        if(err || slot<0){err=kUnsupportedErr;goto exit;}
        struct media_stream *s=&pending.streams[slot];
        if(s->active || pending.used_count==HISTORY){err=kStateErr;goto exit;}
        uint64_t id=(uint64_t)number(desc,"streamConnectionID",&err);
        uint64_t format=0;
        if(err || !id){err=kParamErr;goto exit;}
        for(j=0;j<pending.used_count;++j)if(pending.used[j]==id){err=kStateErr;goto exit;}
        if(type!=110 && type!=111){
            format=(uint64_t)number(desc,"audioFormat",&err);
            uint64_t pcm16=0;
            for(j=2;j<=11;++j)pcm16|=UINT64_C(1)<<j;
            pcm16|=(UINT64_C(1)<<14)|(UINT64_C(1)<<15);
            uint64_t supported=pcm16;
            if(cp_wireless_audio_enabled()) supported|=cp_audio_codec_formats();
            /* Wireless MainHigh is AAC media on the wire. Stock210 has one
             * native main-audio context (100); alias only this admitted path,
             * never calls/PCM or buffered103. */
            if(type==102) supported&=CP_AUDIO_AAC;
            if(err || !format || (format&(format-1)) || !(format&supported)) {err=kUnsupportedErr;goto exit;}
        }
        memset(s,0,sizeof(*s));s->wire_type=type;s->type=type==102?100:type;
        s->id=id;s->active=1;s->audio_format=format;
        if(type==102){
            int cp_err=0;
            int64_t cp=number(desc,"controlPort",&cp_err);
            if(!cp_err && cp>0 && cp<=65535) s->peer_control_port=(uint16_t)cp;
        }
        err=derive_stream(pair,s);if(err)goto exit;
        if(media_generation==UINT64_MAX){err=kStateErr;goto exit;}
        s->generation=++media_generation;
        pending.used[pending.used_count++]=id;
    }
    *m=pending;
    /* Publish only after validating the entire request and deriving all
     * keys. Native platform callbacks must see main100 as well. The response
     * restores the phone's 102; connection IDs and keys are unchanged. */
    for(i=0;i<count;++i){void *desc=cf.at(array,i);
        if(number(desc,"type",NULL)==102)set_number(desc,"type",100);
    }
exit:
    erase(&pending,sizeof(pending));
    media_mutation_unlock();
    if(err)LOG_WARN(LOG_MODULE,"SETUP crypto rejected status=%d%s",err,ap_status(err));
    return err;
}
static cp_mainhigh_relay *start_mainhigh_relay(struct media_session *m,int native_fd,int64_t port)
{
    const char *flag=getenv("MHI2Q_CP_MAINHIGH_RELAY");
    if(!flag || strcmp(flag,"1"))return NULL;
    struct sockaddr_in local,peer,native;
    socklen_t l=sizeof(local),p=sizeof(peer),n=sizeof(native);
    int ctrl=(int)cp210_get(m->owner,CP210_CNX_FD);
    if(native_fd<=2 || port<=0 || port>65535 ||
       getsockname(ctrl,(struct sockaddr *)&local,&l)!=0 ||
       getpeername(ctrl,(struct sockaddr *)&peer,&p)!=0 ||
       getsockname(native_fd,(struct sockaddr *)&native,&n)!=0 ||
       l!=sizeof(local) || p!=sizeof(peer) || n!=sizeof(native) ||
       local.sin_family!=AF_INET || peer.sin_family!=AF_INET || native.sin_family!=AF_INET ||
       ntohs(native.sin_port)!=(uint16_t)port ||
       (native.sin_addr.s_addr!=htonl(INADDR_ANY) && native.sin_addr.s_addr!=htonl(INADDR_LOOPBACK))){
        LOG_WARN(LOG_MODULE,"MainHigh relay unavailable on the negotiated sockets; using direct audio");
        return NULL;
    }
    struct media_stream *s=&m->streams[0];
    cp_mainhigh_relay *relay=cp_mainhigh_relay_start(s->audio_format,s->read_key,local.sin_addr,
                                                    peer.sin_addr,(uint16_t)port,s->rtcp);
    if(!relay)LOG_WARN(LOG_MODULE,"MainHigh relay could not bind or start; using direct audio");
    return relay;
}
void cp_media_setup_response(hook_setup_ctx_t *setup)
{
    struct media_session *m;
    pthread_mutex_lock(&media_lock);
    m=find_session(setup->session);
    if(m && !setup->result)m->timing_fd=(int)cp210_get(setup->session,5076);
    if(m && !setup->result && setup->response){
        if(iap2_enabled() && iap2_offered(setup->request))m->iap2_proposed=1;
        void *a=stream_array(setup->response);
        long i,n=a?cf.count(a):0;
        for(i=0;i<n;++i){
            void *desc=cf.at(a,i);
            int slot=slot_for((int)number(desc,"type",NULL));
            if(slot>=0 && m->streams[slot].active) {
                if(m->streams[slot].wire_type==110 && m->iap2_proposed && !m->iap2_input){
                    m->iap2_input=malloc(IAP2_LINK_BYTES);
                    if(m->iap2_input)LOG_WARN(LOG_MODULE,"Wi-Fi iAP2 event link armed after screen SETUP");
                }
                set_number(desc,"streamConnectionID",(int64_t)m->streams[slot].id);
                set_number(desc,"type",m->streams[slot].wire_type);
                if(m->streams[slot].wire_type==102 && cp_wireless_audio_enabled()){
                    int data_fd=(int)cp210_get((uint8_t *)m->session+S_MAIN,16);
                    audio_receive_buffer(data_fd,number(desc,"dataPort",NULL));
                    const char *rtcp_env = getenv("MHI2Q_CP_MAINHIGH_RTCP");
                    if(rtcp_env && !strcmp(rtcp_env, "1")){
                        if(!m->streams[slot].rtcp){
                            m->streams[slot].rtcp=cp_mainhigh_rtcp_start(
                                m->streams[slot].generation,m->streams[slot].peer_control_port);
                            struct sockaddr_in peer;
                            socklen_t peer_len=sizeof(peer);
                            int fd=(int)cp210_get(m->owner,CP210_CNX_FD);
                            if(getpeername(fd,(struct sockaddr *)&peer,&peer_len)==0 &&
                               peer_len==sizeof(peer))
                                cp_mainhigh_rtcp_set_peer(m->streams[slot].rtcp,&peer);
                            cp_audio_geometry geometry;
                            if(cp_audio_geometry_for(m->streams[slot].audio_format,&geometry)==0)
                                m->streams[slot].rx_frames=geometry.frames;
                        }
                        uint16_t lp=cp_mainhigh_rtcp_local_port(m->streams[slot].rtcp);
                        if(lp) set_number(desc,"controlPort",(int64_t)lp);
                    }
                    if(!m->streams[slot].relay)
                        m->streams[slot].relay=start_mainhigh_relay(m,data_fd,number(desc,"dataPort",NULL));
                    if(m->streams[slot].relay)
                        set_number(desc,"dataPort",cp_mainhigh_relay_port(m->streams[slot].relay));
                }
                if(m->streams[slot].wire_type!=110 && m->streams[slot].wire_type!=111) {
                    LOG_WARN(LOG_MODULE,"SETUP audio resp wire=%d fmt=%#llx dataPort=%lld controlPort=%lld peerCtrl=%u",
                             m->streams[slot].wire_type,
                             (unsigned long long)m->streams[slot].audio_format,
                             (long long)number(desc,"dataPort",NULL),
                             (long long)number(desc,"controlPort",NULL),
                             (unsigned)m->streams[slot].peer_control_port);
                }
            }
        }
    }
    /* On failure stock performs teardown itself before returning. Keep the
     * history until the HTTP finalizer so IDs/nonces cannot be reused. */
    pthread_mutex_unlock(&media_lock);
}
void cp_media_teardown_request(void *session,void *request,int reason)
{
    (void)reason;
    if(!cp_wireless_audio_enabled())return;
    pthread_mutex_lock(&media_lock);
    struct media_session *m=find_session(session);
    if(m && m->streams[0].active && m->streams[0].wire_type==102){
        if(!request)cp_mainhigh_relay_pause(m->streams[0].relay);
        void *array=request?stream_array(request):NULL;long n=array?cf.count(array):0;
        for(long i=0;i<n;++i){void *desc=cf.at(array,i);
            int64_t type=number(desc,"type",NULL);
            if(type==100 || type==102)cp_mainhigh_relay_pause(m->streams[0].relay);
            if(type==102)set_number(desc,"type",100);
        }
    }
    pthread_mutex_unlock(&media_lock);
}
static void audio_rtp_summary(const struct media_stream *s)
{
    if(s->wire_type!=102 || !s->active || s->relay) return;
    cp_mainhigh_rtcp_stats_t rtcp={0};
    cp_mainhigh_rtcp_get_stats(s->rtcp,&rtcp);
    LOG_WARN(LOG_MODULE,
             "MainHigh RTP rx=%llu missing=%llu reordered=%llu adjacentTimestampJumps=%llu headerErrors=%llu authErrors=%llu queueErrors=%llu peer=%d sync=%llu resentRequested=%llu resentReceived=%llu resentAuthenticated=%llu",
             (unsigned long long)s->rx_packets,(unsigned long long)s->rx_missing,
             (unsigned long long)s->rx_reordered,(unsigned long long)s->rx_clock_jumps,
             (unsigned long long)s->rx_header_errors,(unsigned long long)s->rx_auth_errors,
             (unsigned long long)s->rx_queue_errors,rtcp.peer_known,
             (unsigned long long)rtcp.sync_packets,(unsigned long long)rtcp.retransmit_requests_sent,
             (unsigned long long)rtcp.retransmit_responses_rx,(unsigned long long)s->rx_repairs);
}
void cp_media_teardown(void *session,void *request,int reason)
{
    unsigned i;
    cp_mainhigh_rtcp_t *to_stop[STREAMS];
    cp_mainhigh_relay *relays[STREAMS];
    unsigned stop_count=0;
    unsigned relay_count=0;
    (void)reason;
    struct media_ticket ticket=media_capture(session,0);
    if(!ticket.session)return;
    media_mutation_lock();
    struct media_session *m=media_matches(ticket)?ticket.session:NULL;
    if(m){
        for(i=0;i<STREAMS;++i){
            int stopped=!request;
            if(request){void *a=stream_array(request);long j,n=a?cf.count(a):0;
                for(j=0;j<n;++j)if(number(cf.at(a,j),"type",NULL)==m->streams[i].type)stopped=1;}
            if(stopped && (!request || m->streams[i].generation==ticket.streams[i])){
                audio_rtp_summary(&m->streams[i]);
                if(m->streams[i].relay)relays[relay_count++]=m->streams[i].relay;
                if(m->streams[i].rtcp) to_stop[stop_count++]=m->streams[i].rtcp;
                erase(&m->streams[i],sizeof(m->streams[i]));
            }
        }
        if(!request){
            m->retired=1;erase(m->event_read,32);erase(m->event_write,32);
            free(m->iap2_input);m->iap2_input=NULL;m->iap2_length=0;
        }
    }
    media_mutation_unlock();
    for(i=0;i<relay_count;++i)cp_mainhigh_relay_stop(relays[i]);
    for(i=0;i<stop_count;++i) cp_mainhigh_rtcp_stop(to_stop[i]);
}
void cp_media_forget(void *owner)
{
    unsigned i;
    cp_mainhigh_rtcp_t *to_stop[STREAMS];
    cp_mainhigh_relay *relays[STREAMS];
    unsigned stop_count=0;
    unsigned relay_count=0;
    struct media_ticket ticket=media_capture(owner,1);
    if(!ticket.session)return;
    media_mutation_lock();
    if(media_matches(ticket)){
        for(i=0;i<STREAMS;++i){
            audio_rtp_summary(&ticket.session->streams[i]);
            if(ticket.session->streams[i].relay)relays[relay_count++]=ticket.session->streams[i].relay;
            if(ticket.session->streams[i].rtcp) to_stop[stop_count++]=ticket.session->streams[i].rtcp;
        }
        free(ticket.session->iap2_input);
        erase(ticket.session,sizeof(*ticket.session));
    }
    media_mutation_unlock();
    for(i=0;i<relay_count;++i)cp_mainhigh_relay_stop(relays[i]);
    for(i=0;i<stop_count;++i) cp_mainhigh_rtcp_stop(to_stop[i]);
}

/* Incoming virtual link bytes are accepted only on an encrypted AirPlay
 * control connection, from the paired owner that performed screen SETUP. */
int cp_media_iap2_request(void *owner,void *message)
{
    if(!cp_media_available() || !iap2_enabled())return 0;
    size_t length=cp210_get(message,CP210_MSG_BODY_OFFSET);
    if(!length || length>IAP2_LINK_BYTES+1024u)return 0;
    int err=0,status=0;
    void *plist=cf.parse(cp210_ptr(message,CP210_MSG_BODY_PTR),length,1,cf.dict_type(),&err);
    if(!plist)return 0;
    void *type=get(plist,"type"),*expected=key("iAPSendMessage");
    if(type && expected && iap2_cf.equal(type,expected)){
        void *data=get(get(plist,"params"),"data");
        long n=data && cf.type(data)==iap2_cf.data_type()?cf.length(data):0;
        status=400;
        if(n>0 && n<=IAP2_LINK_BYTES){
            status=503;
            pthread_mutex_lock(&media_lock);
            for(unsigned i=0;i<SESSIONS;++i){
                struct media_session *m=&sessions[i];
                if(m->owner!=owner || m->retired || !m->iap2_input)continue;
                if((size_t)n<=IAP2_LINK_BYTES-m->iap2_length){
                    memcpy(m->iap2_input+m->iap2_length,cf.bytes(data),(size_t)n);
                    m->iap2_length+=(size_t)n;
                    status=200;
                }
                break;
            }
            pthread_mutex_unlock(&media_lock);
        }
    }
    if(expected)cf.release(expected);
    cf.release(plist);
    return status;
}

struct iap2_command { void *session,*dict; uint64_t generation; };
static void iap2_send_on_queue(void *arg)
{
    struct iap2_command *work=arg;
    pthread_mutex_lock(&media_lock);
    struct media_session *m=find_session(work->session);
    int current=m && !m->retired && m->iap2_input && m->generation==work->generation;
    pthread_mutex_unlock(&media_lock);
    if(current && cp210_ptr(work->session,S_EVENT_CLIENT))
        (void)iap2_cf.send(work->session,work->dict,NULL,NULL);
    pthread_mutex_lock(&media_lock);
    m=find_session(work->session);
    if(m && m->generation==work->generation)m->iap2_tx_busy=0;
    pthread_mutex_unlock(&media_lock);
    cf.release(work->dict);
    cf.release(work->session);
    free(work);
}
static int iap2_enqueue(struct media_session *m,const uint8_t *bytes,size_t length)
{
    if(m->iap2_tx_busy)return 0;
    void *queue=iap2_cf.queue(m->session);
    if(!queue)return 0;
    void *command=iap2_cf.dict(NULL,0,iap2_cf.key_callbacks,iap2_cf.value_callbacks);
    void *params=iap2_cf.dict(NULL,0,iap2_cf.key_callbacks,iap2_cf.value_callbacks);
    void *data=iap2_cf.data(NULL,bytes,(long)length);
    void *type_key=key("type"),*type=key("iAPSendMessage"),*params_key=key("params"),*data_key=key("data");
    struct iap2_command *work=malloc(sizeof(*work));
    int queued=0;
    if(work && command && params && data && type_key && type && params_key && data_key){
        iap2_cf.set(params,data_key,data);
        iap2_cf.set(command,type_key,type);
        iap2_cf.set(command,params_key,params);
        work->session=iap2_cf.retain(m->session);
        work->dict=iap2_cf.retain(command);
        work->generation=m->generation;
        m->iap2_tx_busy=1;
        iap2_cf.enqueue(queue,work,iap2_send_on_queue);
        queued=1;
    }else free(work);
    void *release[]={command,params,data,type_key,type,params_key,data_key};
    for(unsigned i=0;i<sizeof(release)/sizeof(*release);++i)if(release[i])cf.release(release[i]);
    return queued;
}

/* The SI-authorized loopback bridge exchanges raw link bytes. A stale
 * transport cookie can poll the replacement but cannot transmit into it. */
HOOK_EXPORT int mhi2q_wireless_iap2_tunnel(uint64_t cookie,const uint8_t *tx,size_t tx_length,
    uint64_t *current,uint8_t *rx,size_t capacity,int *sent)
{
    int result=0;
    *current=0;*sent=0;
    pthread_mutex_lock(&media_lock);
    for(unsigned i=0;i<SESSIONS;++i){
        struct media_session *m=&sessions[i];
        if(!m->owner || m->retired || !m->iap2_input || !cp210_ptr(m->session,S_EVENT_CLIENT))continue;
        *current=m->generation;
        if(tx_length && tx_length<=IAP2_LINK_BYTES && cookie==*current)*sent=iap2_enqueue(m,tx,tx_length);
        if(m->iap2_length<=capacity){
            result=(int)m->iap2_length;
            memcpy(rx,m->iap2_input,m->iap2_length);
            m->iap2_length=0;
        }
        break;
    }
    pthread_mutex_unlock(&media_lock);
    return result;
}

/* Events share stock HTTP message machinery but have their own transport. */
HOOK_EXPORT int HTTPClientCreateWithSocket(void **out,int fd)
{
    typedef int (*fn)(void **,int);
    fn real=(fn)dlsym(RTLD_NEXT,"HTTPClientCreateWithSocket");
    uint8_t r[32],w[32];
    unsigned i;
    int matched=0,err;
    if(!real)return kUnsupportedErr;
    pthread_mutex_lock(&media_lock);
    for(i=0;i<SESSIONS;++i)if(sessions[i].owner && !sessions[i].retired &&
        (uint8_t *)out==(uint8_t *)sessions[i].session+S_EVENT_CLIENT){
        memcpy(r,sessions[i].event_read,32);memcpy(w,sessions[i].event_write,32);matched=1;break;
    }
    pthread_mutex_unlock(&media_lock);
    if(!matched)return real(out,fd);
    pthread_mutex_lock(&event_lock);
    for(i=0;i<SESSIONS;++i)if(!events[i].used)break;
    err=i==SESSIONS?kNoResourcesErr:cp_pair_transport_create(fd,r,w,&events[i].transport);
    erase(r,32);erase(w,32);
    if(!err){events[i].used=1;events[i].fd=fd;}
    pthread_mutex_unlock(&event_lock);
    if(err)return err;
    err=real(out,fd);
    if(err){
        pthread_mutex_lock(&event_lock);
        if(events[i].used && events[i].fd==fd){
            cp_pair_connection_free(events[i].transport);memset(&events[i],0,sizeof(events[i]));
        }
        pthread_mutex_unlock(&event_lock);
    }
    return err;
}
int cp_media_event_read(int fd,void *message,int *result)
{
    unsigned i;int handled=0;
    pthread_mutex_lock(&event_lock);
    for(i=0;i<SESSIONS;++i)if(events[i].used && events[i].fd==fd){
        *result=cp210_read_message(events[i].transport,message);handled=1;break;
    }
    pthread_mutex_unlock(&event_lock);return handled;
}
int cp_media_event_write(int fd,struct iovec **vectors,int *count,int *result)
{
    unsigned i;int handled=0;
    pthread_mutex_lock(&event_lock);
    for(i=0;i<SESSIONS;++i)if(events[i].used && events[i].fd==fd){
        *result=cp_pair_writev(events[i].transport,vectors,count);handled=1;break;
    }
    pthread_mutex_unlock(&event_lock);return handled;
}
/* HTTPClientInvalidate is asynchronous. Only the actual close relinquishes
 * the fd. Keep crypto attached until then, under the same lock as I/O. */
HOOK_EXPORT int close(int fd)
{
    typedef int (*fn)(int);
    fn real=(fn)dlsym(RTLD_NEXT,"close");
    unsigned i;int result,saved;
    if(!real){errno=ENOSYS;return -1;}
    pthread_mutex_lock(&event_lock);
    result=real(fd);saved=errno;
    for(i=0;i<SESSIONS;++i)if((result==0 || saved==EBADF) && events[i].used && events[i].fd==fd){
        cp_pair_connection_free(events[i].transport);memset(&events[i],0,sizeof(events[i]));break;
    }
    pthread_mutex_unlock(&event_lock);errno=saved;return result;
}

/* A wrapper for this one NetSocket instance preserves stock timing, command
 * processing, decoder selection, and render callbacks. No TCP proxy/thread. */
typedef int (*net_read_fn)(void *,size_t,size_t,void *,size_t *,int,int);
struct screen_reader {
    void *net;net_read_fn real;
    uint8_t key[32],aad[128];uint64_t nonce;
    size_t body;int encrypted;
};
static struct screen_reader *readers[SESSIONS];
/* The native ProcessFrames invocation owns each stack reader and calls its
 * NetSocket reader synchronously until it returns. This mutex only protects
 * registry publication/lookup, never network I/O or AEAD. In particular, the
 * per-read lookup must not wait behind media_lock's audio decode/encode/send.
 * Registration/removal lock order is media_lock -> screen_readers_lock. */
static pthread_mutex_t screen_readers_lock = PTHREAD_MUTEX_INITIALIZER;
static struct media_stream *screen_stream(void *screen)
{
    unsigned i;
    for(i=0;i<SESSIONS;++i)if(sessions[i].owner && sessions[i].streams[2].active &&
        cp210_ptr(sessions[i].session,S_SCREEN)==screen)return &sessions[i].streams[2];
    return NULL;
}
static int screen_read(void *net,size_t min,size_t max,void *buffer,size_t *length,int flags,int timeout)
{
    unsigned i;struct screen_reader *r=NULL;int err;size_t got=0;
    pthread_mutex_lock(&screen_readers_lock);
    for(i=0;i<SESSIONS;++i)if(readers[i] && readers[i]->net==net){r=readers[i];break;}
    pthread_mutex_unlock(&screen_readers_lock);
    if(length)*length=0;
    if(!r || min!=max)return kStateErr;
    if(!r->body){
        if(max!=sizeof(r->aad))return kStateErr;
        err=r->real(net,min,max,buffer,&got,flags,timeout);if(err)return err;
        if(got!=max)return kStateErr;
        memcpy(r->aad,buffer,sizeof(r->aad));
        r->body=cp210_get(buffer,0);r->encrypted=r->aad[4]==0;
        if(r->body>FRAME_LIMIT || (r->encrypted && r->body<=16))return kParamErr;
        if(r->encrypted){r->body-=16;cp210_set(buffer,0,(uint32_t)r->body);}
        if(length)*length=max;
        return 0;
    }
    if(max!=r->body)return kStateErr;
    err=r->real(net,min,max,buffer,&got,flags,timeout);if(err)return err;
    if(got!=max)return kStateErr;
    if(r->encrypted){
        uint8_t tag[16],nonce[8];
        if(r->nonce==UINT64_MAX)return kStateErr;
        err=r->real(net,16,16,tag,&got,flags,timeout);if(err)return err;
        if(got!=16)return kStateErr;
        nonce_bytes(r->nonce,nonce);
        err=cp_pair_open(r->key,nonce,r->aad,128,buffer,max,tag,buffer);
        if(err){LOG_WARN(LOG_MODULE,"screen authentication rejected");return kAuthenticationErr;}
        ++r->nonce;
    }
    r->body=0;
    if(length)*length=max;
    return 0;
}
HOOK_EXPORT int AirPlayReceiverSessionScreen_SetSecurityInfo(void *screen,const void *key_bytes,const void *iv)
{
    typedef int (*fn)(void *,const void *,const void *);
    fn real=(fn)dlsym(RTLD_NEXT,"AirPlayReceiverSessionScreen_SetSecurityInfo");
    int matched;
    pthread_mutex_lock(&media_lock);matched=screen_stream(screen)!=NULL;pthread_mutex_unlock(&media_lock);
    if(!matched)return real?real(screen,key_bytes,iv):kUnsupportedErr;
    /* A fresh stock screen object must have no previously initialized AES. */
    return ((uint8_t *)screen)[SCREEN_AES_VALID]?kStateErr:0;
}
HOOK_EXPORT int AirPlayReceiverSessionScreen_ProcessFrames(void *screen,void *net,int timeout)
{
    typedef int (*fn)(void *,void *,int);
    fn real=(fn)dlsym(RTLD_NEXT,"AirPlayReceiverSessionScreen_ProcessFrames");
    struct screen_reader r;unsigned i;int result;
    if(!real)return kUnsupportedErr;
    memset(&r,0,sizeof(r));
    pthread_mutex_lock(&media_lock);
    struct media_stream *stream=screen_stream(screen);
    if(!stream){pthread_mutex_unlock(&media_lock);return real(screen,net,timeout);}
    if(stream->failed){pthread_mutex_unlock(&media_lock);return kAuthenticationErr;}
    pthread_mutex_lock(&screen_readers_lock);
    for(i=0;i<SESSIONS;++i)if(!readers[i])break;
    if(i==SESSIONS){
        pthread_mutex_unlock(&screen_readers_lock);
        pthread_mutex_unlock(&media_lock);return kStateErr;
    }
    r.net=net;r.real=(net_read_fn)cp210_ptr(net,NET_READ);
    memcpy(r.key,stream->read_key,32);r.nonce=stream->receive_nonce;
    readers[i]=&r;cp210_set(net,NET_READ,(uint32_t)(uintptr_t)screen_read);
    pthread_mutex_unlock(&screen_readers_lock);
    pthread_mutex_unlock(&media_lock);
    result=real(screen,net,timeout);
    pthread_mutex_lock(&media_lock);
    pthread_mutex_lock(&screen_readers_lock);
    cp210_set(net,NET_READ,(uint32_t)(uintptr_t)r.real);readers[i]=NULL;
    pthread_mutex_unlock(&screen_readers_lock);
    stream->receive_nonce=r.nonce;stream->failed=1; /* No resumed TCP stream with reused nonce. */
    pthread_mutex_unlock(&media_lock);
    erase(&r,sizeof(r));return result;
}

/* Audio socket wrappers touch only descriptors owned by registered streams. */
static struct media_stream *audio_stream(int fd,void **context)
{
    unsigned i,j;
    for(i=0;i<SESSIONS;++i)if(sessions[i].owner)for(j=0;j<2;++j){
        void *ctx=(uint8_t *)sessions[i].session+(j?S_ALT:S_MAIN);
        if(sessions[i].streams[j].active && (int)cp210_get(ctx,16)==fd){
            if(context)*context=ctx;
            return &sessions[i].streams[j];
        }
    }
    return NULL;
}
struct audio_ticket {
    struct media_stream *stream;
    void *context;
    uint64_t generation;
    int compressed, mainhigh;
};
/* Snapshot BEFORE a blocking receive or waiting for a direction gate. Never
 * attribute a delayed old packet/caller to a replacement using the same fd. */
static struct audio_ticket audio_capture(int fd)
{
    struct audio_ticket t={0};
    pthread_mutex_lock(&media_lock);
    t.stream=audio_stream(fd,&t.context);
    if(t.stream){
        t.generation=t.stream->generation;
        t.compressed=(t.stream->audio_format&(CP_AUDIO_AAC|CP_AUDIO_OPUS))!=0;
        t.mainhigh=t.stream->wire_type==102;
    }
    pthread_mutex_unlock(&media_lock);
    return t;
}
static int audio_begin(const struct audio_ticket *t,pthread_mutex_t *direction)
{
    int valid;
    pthread_mutex_lock(direction);
    pthread_mutex_lock(&media_lock);
    valid=t->stream->active && t->stream->generation==t->generation;
    pthread_mutex_unlock(&media_lock);
    if(!valid)pthread_mutex_unlock(direction);
    return valid;
}
static uint32_t rtp_u32(const uint8_t *p)
{
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
static void audio_rtp_repair(struct media_stream *s,void *jitter,const uint8_t *packet)
{
    uint16_t seq=(uint16_t)((packet[2]<<8)|packet[3]);
    uint32_t stamp=rtp_u32(packet+4),ssrc=rtp_u32(packet+8);
    unsigned advance=(uint16_t)(seq-s->rx_sequence);
    uint32_t elapsed=stamp-s->rx_timestamp;
    ++s->rx_packets;
    if(!s->rx_started || ssrc!=s->rx_ssrc ||
       ((packet[1]&0x80u) && advance!=1 && elapsed!=advance*s->rx_frames)){
        s->rx_started=1;s->rx_sequence=seq;s->rx_timestamp=stamp;s->rx_ssrc=ssrc;
    }else if(advance && advance<0x8000u){
        if(advance==1 && elapsed!=s->rx_frames) ++s->rx_clock_jumps;
        if(advance>1){
            s->rx_missing+=advance-1;
            /* Do not request across a seek, sender reset, or a gap beyond
             * the useful playout window. RTP sequence itself is not AAD. */
            if(advance<=9 && elapsed==advance*s->rx_frames)
                (void)cp_mainhigh_rtcp_request_retransmit(s->rtcp,
                    (uint16_t)(s->rx_sequence+1),(uint16_t)(advance-1));
        }
        s->rx_sequence=seq;s->rx_timestamp=stamp;
    }else ++s->rx_reordered;

    uint8_t repair[12+CP_AUDIO_AU_MAX+24];
    for(unsigned i=0;i<8;++i){
        size_t n=cp_mainhigh_rtcp_take_retransmit(s->rtcp,repair,sizeof(repair));
        if(!n) break;
        if(n<=36 || rtp_u32(repair+8)!=s->rx_ssrc)continue;
        uint32_t rt=rtp_u32(repair+4);
        uint16_t rseq=(uint16_t)((repair[2]<<8)|repair[3]);
        unsigned age=(uint16_t)(s->rx_sequence-rseq);
        if(!age || age>16 || s->rx_timestamp-rt!=age*s->rx_frames) continue;
        if(cp_pair_open(s->read_key,repair+n-8,repair+4,8,repair+12,n-36,
                        repair+n-24,repair+12)) continue;
        if(!cp_wireless_audio_receive(jitter,rt,repair+12,n-36))++s->rx_repairs;
    }
}
HOOK_EXPORT int SocketRecvFrom(int fd,void *buffer,size_t capacity,size_t *length,void *from,
                               size_t from_max,size_t *from_len,uint64_t *ticks,uint32_t *ifindex,char *ifname)
{
    typedef int (*fn)(int,void *,size_t,size_t *,void *,size_t,size_t *,uint64_t *,uint32_t *,char *);
    fn real=(fn)dlsym(RTLD_NEXT,"SocketRecvFrom");
    int err;
    uint8_t datagram[12+CP_AUDIO_AU_MAX+24+1];
    if(!real)return kUnsupportedErr;
    struct audio_ticket ticket=audio_capture(fd);
    /* Stock's PCM node can be smaller than an encrypted compressed AU. */
    int use_datagram=ticket.compressed && capacity<sizeof(datagram);
    uint8_t *packet=use_datagram?datagram:buffer;
    size_t packet_capacity=use_datagram?sizeof(datagram):capacity;
    struct sockaddr_storage source;
    size_t source_length=0;
    err=real(fd,packet,packet_capacity,length,ticket.mainhigh?&source:from,
             ticket.mainhigh?sizeof(source):from_max,ticket.mainhigh?&source_length:from_len,
             ticks,ifindex,ifname);
    if(err){
        /* Stock TimingThread ignores recv errors and spins at priority19 on
         * ICMP readiness. Keep this fd until native teardown has joined the
         * threads: HTTP on_close runs BEFORE AudioStreamStop/TimingFinalize. */
        int owned=0;
        if(fd>2 && err!=EINTR) {
            pthread_mutex_lock(&media_lock);
            for(unsigned i=0;i<SESSIONS;++i)
                if(sessions[i].owner && !sessions[i].retired && sessions[i].timing_fd==fd){owned=1;break;}
            pthread_mutex_unlock(&media_lock);
        }
        if(owned){int saved_errno=errno;usleep(100000);errno=saved_errno;}
        return err;
    }
    if(ticket.mainhigh){
        if(from && source_length && source_length<=from_max)memcpy(from,&source,source_length);
        if(from_len)*from_len=source_length;
    }
    if(ticket.stream){
        if(!audio_begin(&ticket,&media_rx_lock)){
            if(length)*length=0;
            return kStateErr;
        }
        void *ctx=ticket.context;
        struct media_stream *s=ticket.stream;
        size_t n=length?*length:0;
        if(s->relay){
            struct sockaddr_in loopback;
            if(source_length==sizeof(loopback))memcpy(&loopback,&source,sizeof(loopback));
            if(source_length!=sizeof(loopback) || loopback.sin_family!=AF_INET ||
               loopback.sin_addr.s_addr!=htonl(INADDR_LOOPBACK) ||
               ntohs(loopback.sin_port)!=cp_mainhigh_relay_sender(s->relay) ||
               n>capacity || n>packet_capacity || !cp_mainhigh_relay_packet(s->relay,packet,n)){
                if(length)*length=0;
                err=kParamErr;
            }else if(use_datagram)memcpy(buffer,packet,n);
            pthread_mutex_unlock(&media_rx_lock);
            return err;
        }
        unsigned frame_bytes=cp210_get(ctx,1600);
        int compressed=ticket.compressed;
        if(n<=36 || n>packet_capacity || packet[0]!=0x80 || !frame_bytes ||
            (!compressed && (n-36)%frame_bytes) || (compressed && n-36>CP_AUDIO_AU_MAX)){
            ++s->rx_header_errors;err=kParamErr;
        }
        else {
            /* Modern iOS (OS build >13A1): timestamp+SSRC are the AAD. */
            err=cp_pair_open(s->read_key,packet+n-8,packet+4,8,packet+12,n-36,packet+n-24,packet+12);
            if(err) ++s->rx_auth_errors;
            if(!err && compressed) {
                void *jitter=(uint8_t *)ctx+32;
                if(s->rtcp && s->rx_frames) {
                    audio_rtp_repair(s,jitter,packet);
                    if(!(s->rx_packets%256)) audio_rtp_summary(s);
                }
                err=cp_wireless_audio_receive(jitter,rtp_u32(packet+4),packet+12,n-36);
                if(err) ++s->rx_queue_errors;
            }
            if(!err){
                if(n-24>capacity) {
                    /* Audio has already reached the AU queue; stock must
                     * return this node without reading beyond its buffer. */
                    err=kSizeErr;
                } else {
                    if(use_datagram)memcpy(buffer,packet,n-24);
                    *length=n-24;
                }
            }
        }
        if(err && length)*length=0;
        pthread_mutex_unlock(&media_rx_lock);
    }
    return err;
}
struct audio_send {
    ssize_t (*send)(int,const void *,size_t,int,const struct sockaddr *,socklen_t);
    struct media_stream *stream;
    const uint8_t *header;
    int fd,flags;
    const struct sockaddr *to;
    socklen_t to_len;
};
static int send_compressed(void *context,const uint8_t *au,size_t length,uint32_t timestamp)
{
    struct audio_send *c=context;
    struct media_stream *s=c->stream;
    uint8_t packet[1452],nonce[8];
    if(!length || length>sizeof(packet)-36 || s->send_nonce==UINT64_MAX) { errno=EOVERFLOW;return -1; }
    memcpy(packet,c->header,12);
    packet[2]=(uint8_t)(s->send_sequence>>8);packet[3]=(uint8_t)s->send_sequence++;
    packet[4]=(uint8_t)(timestamp>>24);packet[5]=(uint8_t)(timestamp>>16);
    packet[6]=(uint8_t)(timestamp>>8);packet[7]=(uint8_t)timestamp;
    nonce_bytes(s->send_nonce++,nonce);
    cp_pair_seal(s->write_key,nonce,packet+4,8,au,length,packet+12,packet+12+length);
    memcpy(packet+12+length+16,nonce,8);
    ssize_t n=c->send(c->fd,packet,12+length+24,c->flags,c->to,c->to_len);
    erase(packet,sizeof(packet));
    if(n!=(ssize_t)(12+length+24)) { if(n>=0)errno=EIO;return -1; }
    return 0;
}
HOOK_EXPORT ssize_t sendto(int fd,const void *buffer,size_t length,int flags,const struct sockaddr *to,socklen_t to_len)
{
    typedef ssize_t (*fn)(int,const void *,size_t,int,const struct sockaddr *,socklen_t);
    fn real=(fn)dlsym(RTLD_NEXT,"sendto");
    ssize_t result;size_t offset=0;
    uint8_t packet[1452],nonce[8];const uint8_t *source=buffer;
    if(!real){errno=ENOSYS;return -1;}
    struct audio_ticket ticket=audio_capture(fd);
    if(!ticket.stream)return real(fd,buffer,length,flags,to,to_len);
    if(!audio_begin(&ticket,&media_tx_lock)){errno=ECANCELED;return -1;}
    void *ctx=ticket.context;
    struct media_stream *s=ticket.stream;
    unsigned frame_bytes=cp210_get(ctx,1600);
    if(length<12 || length>1452 || source[0]!=0x80 || !frame_bytes || frame_bytes>8 ||
        (length-12)%frame_bytes){errno=EINVAL;result=-1;goto exit;}
    if(!s->sequence_set){s->send_sequence=(uint16_t)((source[2]<<8)|source[3]);s->sequence_set=1;}
    uint32_t timestamp=((uint32_t)source[4]<<24)|((uint32_t)source[5]<<16)|((uint32_t)source[6]<<8)|source[7];
    if(s->audio_format&(CP_AUDIO_AAC|CP_AUDIO_OPUS)) {
        struct audio_send context={real,s,source,fd,flags,to,to_len};
        int err=cp_wireless_audio_encode((uint8_t *)ctx+32,timestamp,source+12,length-12,
                                         send_compressed,&context);
        result=err?-1:(ssize_t)length;
        if(err)errno=EIO;
        goto exit;
    }
    while(offset<length-12){
        size_t n=length-12-offset, limit=1416/frame_bytes*frame_bytes;
        if(n>limit)n=limit;
        if(s->send_nonce==UINT64_MAX){errno=EOVERFLOW;result=-1;goto exit;}
        memcpy(packet,source,12);
        packet[2]=(uint8_t)(s->send_sequence>>8);packet[3]=(uint8_t)s->send_sequence++;
        uint32_t stamp=timestamp+(uint32_t)(offset/frame_bytes);
        packet[4]=(uint8_t)(stamp>>24);packet[5]=(uint8_t)(stamp>>16);packet[6]=(uint8_t)(stamp>>8);packet[7]=(uint8_t)stamp;
        nonce_bytes(s->send_nonce++,nonce);
        cp_pair_seal(s->write_key,nonce,packet+4,8,source+12+offset,n,packet+12,packet+12+n);
        memcpy(packet+12+n+16,nonce,8);
        result=real(fd,packet,12+n+24,flags,to,to_len);
        if(result!=(ssize_t)(12+n+24)){if(result>=0)errno=EIO;result=-1;goto exit;}
        offset+=n;
    }
    result=(ssize_t)length;
exit:
    erase(packet,sizeof(packet));pthread_mutex_unlock(&media_tx_lock);return result;
}
