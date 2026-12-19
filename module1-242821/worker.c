#include "server.h"
#include "../integration/live.h"
#include <ctype.h>
typedef unsigned long long U;
static pthread_mutex_t meter=PTHREAD_MUTEX_INITIALIZER;
static U start, total, ns, busy_since[MWS_MAX_WORKERS], worked[MWS_MAX_WORKERS];
static atomic_int next_id;
uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec*1000000000ULL+t.tv_nsec;
}
void monitor_start(int count) {
    (void)count;
    start=now_ns();
    live_attach();
}

static void reply(int fd,const char *json) {
    char h[256];
    int n=snprintf(h,sizeof h,"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",strlen(json));
    if(!http_send_all(fd,h,n)) http_send_all(fd,json,strlen(json));
}

static int control(Server *s,HttpRequest *r) {
    if(strcmp(r->method,"POST") || strcmp(r->client_ip,"127.0.0.1") ||
       strcmp(r->content_type,"application/x-mws") || !r->body_len || r->body_len>=80 ||
       memchr(r->body,0,r->body_len)) return 0;
    r->body[r->body_len]=0;
    char *cmd=r->body;
    if(!strcmp(cmd,"fifo") || !strcmp(cmd,"srpt")) {
        pthread_mutex_lock(&s->queue.queue_mtx);
        int ok=!s->queue.count;
        if(ok) s->queue.policy=!strcmp(cmd,"fifo")?MWS_SCHED_FIFO:MWS_SCHED_SRPT;
        pthread_mutex_unlock(&s->queue.queue_mtx);
        return ok;
    }
    if(live && (!strcmp(cmd,"lru") || !strcmp(cmd,"lfu"))) live->lfu=!strcmp(cmd,"lfu");
    else if(live && (!strcmp(cmd,"ondemand") || !strcmp(cmd,"prefork"))) live->warm=!strcmp(cmd,"prefork");
    else if(live && !strcmp(cmd,"flush")) live->flush=1;
    else {
        SharedRateLimiter *sh=s->rate_limiter;
        if(!sh) return 0;
        pthread_mutex_lock(&sh->lock);
        int ok=1;
        if(!strcmp(cmd,"lock") || !strcmp(cmd,"unlock")) sh->emergency_lockdown=!strcmp(cmd,"lock");
        else if(!strncmp(cmd,"rate=",5) && strspn(cmd+5,"0123456789")==strlen(cmd+5)
                && strlen(cmd+5)<=3 && atoi(cmd+5)>=5 && atoi(cmd+5)<=120) {
            sh->max_requests_per_sec=atoi(cmd+5);
            sh->burst_capacity=2*sh->max_requests_per_sec;
            for(unsigned i=0;i<MWS_MAX_IP_ENTRIES;i++)
                if(sh->entries[i].tokens_milli>sh->burst_capacity*MWS_TOKEN_SCALE)
                    sh->entries[i].tokens_milli=sh->burst_capacity*MWS_TOKEN_SCALE;
        } else if(!strncmp(cmd,"unban=",6)) {
            ok=0;
            for(unsigned i=0;i<MWS_MAX_IP_ENTRIES;i++) {
                IpRateEntry *e=&sh->entries[i];
                if(e->in_use && !strcmp(cmd+6,e->ip)) {
                    e->is_banned=0; e->ban_until_epoch_sec=0;
                    e->tokens_milli=sh->burst_capacity*MWS_TOKEN_SCALE;
                    ok=1;
                }
            }
        } else ok=0;
        pthread_mutex_unlock(&sh->lock);
        return ok;
    }
    return 1;
}

void metrics(Server *s,HttpRequest *r) {
    char *json=NULL;
    size_t len=0;
    FILE *f=open_memstream(&json,&len);
    if(!f) return;
    pthread_mutex_lock(&s->queue.queue_mtx);
    size_t depth=s->queue.count;
    int fifo=s->queue.policy==MWS_SCHED_FIFO;
    pthread_mutex_unlock(&s->queue.queue_mtx);
    pthread_mutex_lock(&meter);
    U now=now_ns(), age=now-start;
    int active=atomic_load(&s->active_connections)-1;
    fprintf(f,"{\"source\":\"m1\",\"uptimeSeconds\":%.3f,\"requestsTotal\":%llu,"
        "\"activeConnections\":%d,\"queueDepth\":%zu,\"queueCapacity\":%zu,"
        "\"avgLatencyMs\":%.4f,\"acceptor\":{\"workersOnline\":%d,\"scheduler\":\"%s\",\"workers\":[",
        age/1e9,total,active,depth,s->queue.capacity,total?ns/1e6/total:0.,
        s->config.worker_count,fifo?"FIFO":"SRPT");
    int busy=0;
    for(int i=0;i<s->config.worker_count;i++) {
        U used=worked[i];
        if(busy_since[i]) { busy++; used+=now-busy_since[i]; }
        fprintf(f,"%s{\"name\":\"WK-%02d\",\"busy\":%s,\"utilization\":%.2f}",
                i?",":"",i+1,busy_since[i]?"true":"false",age?100.*used/age:0.);
    }
    pthread_mutex_unlock(&meter);
    fprintf(f,"],\"workersBusy\":%d}",busy);
    int local=!strcmp(r->client_ip,"127.0.0.1");
    fprintf(f,",\"controls\":%s",local?"true":"false");
    if(live && live->cgi) {
        live_lock();
        fprintf(f,",\"cgi\":{\"mode\":\"%s\",\"count\":%lu,\"timeouts\":%lu,\"durationMs\":%lu,"
                "\"status\":%d,\"exitCode\":%d,\"script\":\"",live->warm?"prefork":"ondemand",
                (unsigned long)live->executions,(unsigned long)live->timeouts,
                (unsigned long)live->duration,(int)live->status,(int)live->code);
        for(unsigned char *p=(unsigned char*)live->script;*p;p++)
            fputc(isalnum(*p)||strchr("/_-.",*p)?*p:'_',f);
        live_unlock();
        fputs("\",\"pids\":[",f);
        int n=0;
        for(int i=0;i<32;i++) {
            int pid=live->pid[i];
            if(pid) fprintf(f,"%s%d",n++?",":"",pid);
        }
        fputs("]}",f);
    }
    if(live && live->cache) {
        unsigned long hits=live->hits, misses=live->misses;
        fprintf(f,",\"cache\":{\"hits\":%lu,\"misses\":%lu,\"hitRatio\":%.3f,\"evictions\":%lu,"
                "\"memoryUsedMb\":%.6f,\"capacityMb\":%.2f,\"policy\":\"%s\",\"cgiLogs\":%lu}",
                hits,misses,hits+misses?100.*hits/(hits+misses):0.,(unsigned long)live->evictions,
                live->bytes/1048576.,live->capacity/1048576.,live->applied?"lfu":"lru",(unsigned long)live->logs);
    }
    SharedRateLimiter *sh=s->rate_limiter;
    if(sh && local) {
        pthread_mutex_lock(&sh->lock);
        fprintf(f,",\"shield\":{\"rate\":%u,\"burst\":%u,\"lockdown\":%s,\"entries\":[",
                sh->max_requests_per_sec,sh->burst_capacity,sh->emergency_lockdown?"true":"false");
        int n=0;
        for(unsigned i=0;i<MWS_MAX_IP_ENTRIES;i++) {
            IpRateEntry *e=&sh->entries[i];
            if(!e->in_use) continue;
            int banned=e->is_banned && (!e->ban_until_epoch_sec || e->ban_until_epoch_sec>(U)time(NULL));
            fprintf(f,"%s{\"ip\":\"%s\",\"blocked\":%llu,\"banned\":%s,\"tokens\":%.3f}",
                n++?",":"",e->ip,(U)e->blocked_requests,banned?"true":"false",e->tokens_milli/1000.);
        }
        fputs("]}",f);
        pthread_mutex_unlock(&sh->lock);
    }
    fputc('}',f);
    if(fclose(f)==0 && json) reply(r->client_fd,json);
    free(json);
}

void *worker_thread(void *argument) {
    Server *s=argument;
    int id=atomic_fetch_add(&next_id,1);
    HttpRequest r;
    for(;;) {
        int rc=queue_pop(&s->queue,&r);
        if(!rc) break;
        if(rc<0) continue;
        if(!strcmp(r.path,"/api/control")) {
            if(control(s,&r)) reply(r.client_fd,"{\"accepted\":true}");
            else http_send_error(r.client_fd,403,NULL,"Unavailable or invalid action.\n");
        } else {
            pthread_mutex_lock(&meter);
            busy_since[id]=now_ns();
            pthread_mutex_unlock(&meter);
            http_handle_request(s,&r);
            pthread_mutex_lock(&meter);
            U end=now_ns();
            worked[id]+=end-busy_since[id];
            busy_since[id]=0;
            ns+=end-r.accepted_ns;
            total++;
            pthread_mutex_unlock(&meter);
        }
        shutdown(r.client_fd,SHUT_RDWR);
        close(r.client_fd);
        atomic_fetch_sub(&s->active_connections,1);
    }
    return NULL;
}

Live *live;
