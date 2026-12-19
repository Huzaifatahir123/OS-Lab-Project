/* Run from the Linux project root. All HTTP calls use the local lab server. */
#include "acceptor/server.h"
#include "cache/cache.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"Failed at line %d\n",__LINE__); exit(1); } } while(0)
#include <math.h>
#define N 256
static RequestQueue queue;
static MwsCacheServer cache;
static SharedRateLimiter limiter;
static uint64_t ticks;
static int cmp(const void *a,const void *b){
    double x=*(const double*)a,y=*(const double*)b;
    return (x>y)-(x<y);
}
/* Four virtual workers. Each burst has 16 jobs, one large in every five. */
static void schedule(int rate,int policy){
    double ready[4]={0},lat[N],sum=0;
    CHECK(queue_init(&queue,128,policy)==0);
    int next=0; double clock_ms=0;
    for(int done=0;done<N;done++){
        int k=0;
        for(int i=1;i<4;i++)if(ready[i]<ready[k])k=i;
        double at=fmax(clock_ms,ready[k]);
        if(!queue_size(&queue))at=fmax(at,(next/16)*16000.0/rate);
        while(next<N && (next/16)*16000.0/rate<=at){
            HttpRequest r={.request_id=next,.estimated_bytes=next%5==0?28:3};
            CHECK(queue_size(&queue)<128 && queue_push(&queue,&r)==0);
            next++;
        }
        clock_ms=at; HttpRequest r;
        CHECK(queue_pop(&queue,&r)==1);
        ready[k]=at+r.estimated_bytes;
        sum+=lat[done]=ready[k]-(r.request_id/16)*16000.0/rate;
    }
    for(int i=0;i<N;i++) CHECK(lat[i]>=0);
    qsort(lat,N,sizeof(double),cmp);
    printf("ROW,queue,%s,%d,%.3f,%.3f\n",policy?"SRPT":"FIFO",rate,sum/N,lat[243]);
    queue_destroy(&queue);
}
static unsigned char block[262144];
static void storage(int mb,int policy){
    memset(&cache,0,sizeof cache);
    cache.eviction_policy=policy;
    cache.max_cache_bytes=mb*1048576UL;
    pthread_rwlock_init(&cache.cache_mtx,NULL);
    sem_init(&cache.stats_sem,0,1);
    int hits=0;
    uint64_t start=mws_cache_now_ns();
    for(int i=0;i<400;i++){
        char name[40],*h=NULL;
        unsigned char *body=NULL;
        uint32_t hn; uint64_t bn;
        int j=i%40;
        snprintf(name,sizeof name,"/%d",j<24?j%6:6+(i/40*16+j-24)%90);
        int hit=mws_cache_get(&cache,name,&h,&hn,&body,&bn);
        CHECK(hit>=0);
        if(hit){hits++; free(h); free(body);}
        else {
            CHECK(mws_cache_insert(&cache,name,"",0,block,sizeof block)==0);
            mws_cache_evict_if_needed(&cache);
        }
    }
    double us=(mws_cache_now_ns()-start)/400000.;
    printf("ROW,cache,%s,%d,%.2f,%.3f,%llu\n",policy?"LFU":"LRU",mb,hits/4.,us,(unsigned long long)cache.stats.evictions);
    mws_cache_clear(&cache);
    sem_destroy(&cache.stats_sem);pthread_rwlock_destroy(&cache.cache_mtx);
}
static int simulated_clock(clockid_t c,struct timespec *t){
    (void)c;t->tv_sec=ticks/1000000000;t->tv_nsec=ticks%1000000000;return 0;
}
#define clock_gettime simulated_clock
#include "cache/rate_limit.c"
#undef clock_gettime
/* No network traffic. Test whether demand on one bucket affects another. */
static void shield(int rate,int shared){
    memset(&limiter,0,sizeof limiter);
    pthread_mutex_init(&limiter.lock,NULL);
    limiter.entry_count=MWS_MAX_IP_ENTRIES;
    limiter.max_requests_per_sec=10;limiter.burst_capacity=20;
    int success=0,admitted=0;
    for(int i=0;i<10000;i++){
        ticks=(i+1000ULL)*1000000;
        if(i%200==0)success+=mws_rate_limiter_consume(&limiter,"192.0.2.1",1000);
        if(rate && i%(1000/rate)==0)admitted+=mws_rate_limiter_consume(&limiter,shared?"192.0.2.1":"192.0.2.2",1000);
    }
    printf("ROW,shield,%s,%d,%d,%d\n",shared?"shared":"distinct",rate,success*2,admitted);
    pthread_mutex_destroy(&limiter.lock);
}
static int request(const char *cmd){
    int fd=socket(AF_INET,SOCK_STREAM,0);
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(8081),.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    CHECK(connect(fd,(struct sockaddr*)&addr,sizeof addr)==0);
    char b[4096];
    if(cmd)snprintf(b,sizeof b,"POST /api/control HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/x-mws\r\nContent-Length: %zu\r\n\r\n%s",strlen(cmd),cmd);
    else strcpy(b,"GET /cgi-bin/hello.sh HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    CHECK(write(fd,b,strlen(b))==(ssize_t)strlen(b));
    int n=read(fd,b,sizeof b);
    int ok=n>=12 && !memcmp(b,"HTTP/1.1 200",12);
    while(read(fd,b,sizeof b)>0){}
    close(fd);return ok;
}
static void scripts(int rate,const char *mode){
    CHECK(request(mode));
    uint64_t start=mws_cache_now_ns();
    int n=0;
    for(int i=0;i<12;i++){
        int64_t delay=start+i*1000000000ULL/rate-mws_cache_now_ns();
        if(delay>0)nanosleep(&(struct timespec){delay/1000000000,delay%1000000000},NULL);
        n+=request(NULL);
    }
    double elapsed=(mws_cache_now_ns()-start)/1e9;
    printf("ROW,cgi,%s,%d,%.3f,%d\n",mode,rate,n/fmax(12.0/rate,elapsed),n);
}
int main(int argc,char **argv){
    if(argc==2 && !strcmp(argv[1],"queue")) { int rates[]={10,50,100,250,500}; for(int p=0;p<2;p++)for(int i=0;i<5;i++)schedule(rates[i],p); return 0; }
    setbuf(stdout,NULL);
    for(int p=0;p<2;p++){
        int rates[]={10,50,100,250,500},load[]={0,5,10,20,50,100};
        for(int i=0;i<5;i++)schedule(rates[i],p);
        for(int i=1;i<=64;i*=2)storage(i,p);
        for(int i=0;i<6;i++)shield(load[i],p);
    }
    CHECK(request("rate=120"));
    sleep(2);
    for(int p=0;p<2;p++)for(int r=5;r<=20;r*=2)scripts(r,p?"prefork":"ondemand");
    CHECK(request("rate=10"));CHECK(request("ondemand"));
}
