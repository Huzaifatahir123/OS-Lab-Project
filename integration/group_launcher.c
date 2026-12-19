#include "../acceptor/server.h"
#include "live.h"
#include <sys/wait.h>
#include <sys/file.h>
static volatile sig_atomic_t stop;
static void stopping(int sig) { (void)sig; stop=1; }
static void export_fd(const char *name,int fd) {
    char buf[32];
    snprintf(buf,sizeof buf,"%d",fd);
    if (fcntl(fd,F_SETFD,0)<0 || setenv(name,buf,1)) _exit(126);
}
int main(int argc,char **argv) {
    umask(0077);
    int lock=open("/tmp/mws-group.lock",O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if(lock<0 || flock(lock,LOCK_EX|LOCK_NB)) { perror("group lock"); return 1; }
    int cache[2],cgi[2],rfd;
    SharedRateLimiter *rate;
    FILE *file=tmpfile();
    if(!file || ftruncate(fileno(file),sizeof(Live)) || pipe(cache) || pipe(cgi)
       || rate_limiter_open(&rate,&rfd)) { perror("launcher setup"); return 1; }
    rate_limiter_close(rate,rfd);
    live=mmap(NULL,sizeof *live,PROT_READ|PROT_WRITE,MAP_SHARED,fileno(file),0);
    if(live==MAP_FAILED) return 1;
    atomic_flag_clear(&live->writing);
    struct sigaction sa={.sa_handler=stopping};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM,&sa,NULL); sigaction(SIGINT,&sa,NULL);
    pid_t p[3]={0};
    int result=1;
    for(int i=0;i<3;i++) {
        if(stop) goto done;
        p[i]=fork();
        if(p[i]<0) { perror("fork"); goto done; }
        if(!p[i]) {
            setpgid(0,0);
            export_fd("MWS_LIVE_FD",fileno(file));
            for(int j=0;j<2;j++) {
                fcntl(cache[j],F_SETFD,FD_CLOEXEC);
                fcntl(cgi[j],F_SETFD,FD_CLOEXEC);
            }
            if(i==0) {
                export_fd("MWS_CACHE_RES_FD",cache[1]);
                execl("./cache/cache_server","./cache/cache_server","--eviction",
                      getenv("EVICTION")?getenv("EVICTION"):"lru",(char*)NULL);
            } else if(i==1) {
                export_fd("MWS_CGI_OUT_FD",cgi[1]);
                execl("./cgi/cgi_server","./cgi/cgi_server","--mode",
                      getenv("CGI_MODE")?getenv("CGI_MODE"):"fork-on-demand",(char*)NULL);
            } else {
                export_fd("MWS_CACHE_RES_FD",cache[0]);
                export_fd("MWS_CGI_OUT_FD",cgi[0]);
                execl("./mws","./mws","--port",argc>1?argv[1]:"8081","--workers","4",
                      "--scheduler",argc>2?argv[2]:"fifo",(char*)NULL);
            }
            perror("exec"); _exit(127);
        }
        setpgid(p[i],p[i]);
        if(i<2) {
            atomic_int *ready=i?&live->cgi:&live->cache;
            for(int n=0;n<200 && !*ready && !stop;n++)
                nanosleep(&(struct timespec){0,50000000},NULL);
            if(!*ready) { fprintf(stderr,"Service readiness timeout\n"); goto done; }
        }
    }
    close(cache[0]); close(cache[1]); close(cgi[0]); close(cgi[1]);
    while(!stop) {
        int status;
        pid_t child=waitpid(-1,&status,WNOHANG);
        if(child>0) {
            fprintf(stderr,"Service %ld exited, stopping group\n",(long)child);
            for(int i=0;i<3;i++) if(p[i]==child) { kill(-p[i],SIGTERM); p[i]=0; }
            goto done;
        }
        nanosleep(&(struct timespec){0,100000000},NULL);
    }
    result=0;
done:
    for(int i=2;i>=0;i--) if(p[i]>0) {
        kill(p[i],SIGTERM);
        while(waitpid(p[i],NULL,0)<0 && errno==EINTR) {}
    }
    return result;
}

Live *live;
