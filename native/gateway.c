/* SPDX-License-Identifier: MIT OR Apache-2.0
 * Public-only rendering listener. MHD owns HTTP framing; curl owns origin
 * networking; Zig owns monotonic deadlines. No arbitrary proxying.
 */
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <microhttpd.h>
#include <curl/curl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <netinet/in.h>
#include <poll.h>
#define LIMIT (1024u*1024u)
#define ROUTES 64
#define WORKERS 8
#define PATHLEN 512
#define HTML "text/html; charset=utf-8"
#define FRAGMENT "text/vnd.tern.fragment+html; charset=utf-8"
extern uint64_t tern_now_ms(void);
extern int tern_cache_class(uint64_t,uint64_t,uint64_t,uint64_t);
typedef struct {
    char *data; size_t len;
    unsigned age,swr;
    bool public,forbidden,has_age,has_swr;
    char type[128];
} Blob;
typedef enum { SSR, SSG, ISR, STREAM } Mode;
typedef struct {
    Mode mode; bool fragment;
    char path[PATHLEN],source[PATHLEN],tail[PATHLEN];
    unsigned ttl,stale;
    pthread_mutex_t lock; pthread_cond_t changed;
    Blob value; uint64_t written,generation; bool refreshing;
} Route;
typedef struct { Route *r; uint64_t gen; } Work;
static Route routes[ROUTES];
static size_t count;
static char origin[128];
static const char *token;
static volatile sig_atomic_t stopped;
static pthread_mutex_t worker_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t worker_done=PTHREAD_COND_INITIALIZER;
static unsigned workers;
// A bounded exclusive-lease pool retains libcurl's per-handle connection
// cache. Reset request options before returning a handle (no stack pointers).
#define ORIGIN_POOL 16
static pthread_mutex_t origin_pool_lock=PTHREAD_MUTEX_INITIALIZER;
static CURL *origin_idle[ORIGIN_POOL];
static size_t origin_idle_count;
static CURL *origin_acquire(void){
    pthread_mutex_lock(&origin_pool_lock);
    CURL *c=origin_idle_count?origin_idle[--origin_idle_count]:NULL;
    pthread_mutex_unlock(&origin_pool_lock);
    return c?c:curl_easy_init();
}
static void origin_release(CURL *c){
    curl_easy_reset(c);
    pthread_mutex_lock(&origin_pool_lock);
    if(origin_idle_count<ORIGIN_POOL){origin_idle[origin_idle_count++]=c;c=NULL;}
    pthread_mutex_unlock(&origin_pool_lock);
    if(c)curl_easy_cleanup(c);
}
static void origin_destroy(void){
    for(size_t i=0;i<origin_idle_count;i++)curl_easy_cleanup(origin_idle[i]);
    origin_idle_count=0;
}
static void release(Blob *b){free(b->data);memset(b,0,sizeof *b);}
static bool valid_path(const char *p){
    return p&&p[0]=='/'&&strlen(p)<PATHLEN&&!strstr(p,"..")&&!strstr(p,"//")&&!strstr(p,"/./")&&!(strlen(p)>=2&&!strcmp(p+strlen(p)-2,"/."))&&
        strspn(p,"/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")==strlen(p)&&
        (strlen(p)==1||p[strlen(p)-1]!='/');
}
static bool number(const char *s,unsigned max,unsigned *out){
    if(!s||!*s||strspn(s,"0123456789")!=strlen(s))return false;
    errno=0;char *e;unsigned long v=strtoul(s,&e,10);
    if(errno||*e||v>max)return false;
    *out=(unsigned)v;return true;
}
static char *trim(char *s){
    while(isspace((unsigned char)*s))++s;
    char *e=s+strlen(s);while(e>s&&isspace((unsigned char)e[-1]))*--e=0;
    return s;
}
static size_t write_body(char *p,size_t sz,size_t n,void *ctx){
    Blob *b=ctx;if(sz&&n>SIZE_MAX/sz)return 0;
    size_t bytes=sz*n;if(bytes>LIMIT-b->len)return 0;
    char *next=realloc(b->data,b->len+bytes+1);if(!next)return 0;
    b->data=next;memcpy(next+b->len,p,bytes);b->len+=bytes;next[b->len]=0;return bytes;
}
static void directives(Blob *b,char *value){
    char *save=NULL;
    for(char *p=strtok_r(value,",",&save);p;p=strtok_r(NULL,",",&save)){
        p=trim(p);char *eq=strchr(p,'=');if(eq)*eq++=0;p=trim(p);
        if(!strcasecmp(p,"public")&&!eq)b->public=true;
        if(!strcasecmp(p,"private")||!strcasecmp(p,"no-store")||!strcasecmp(p,"no-cache")||
           !strcasecmp(p,"must-revalidate")||!strcasecmp(p,"proxy-revalidate")||!strcasecmp(p,"s-maxage"))b->forbidden=true;
        if(!strcasecmp(p,"max-age")||!strcasecmp(p,"stale-while-revalidate")){
            unsigned v=0;bool age=!strcasecmp(p,"max-age");
            if(!eq||!number(trim(eq),31536000,&v)){b->forbidden=true;continue;}
            if(age){if(b->has_age)b->forbidden=true;b->has_age=true;b->age=v;}
            else{if(b->has_swr)b->forbidden=true;b->has_swr=true;b->swr=v;}
        }
    }
}
static size_t header(char *p,size_t sz,size_t n,void *ctx){
    Blob *b=ctx;if(sz&&n>SIZE_MAX/sz)return 0;
    size_t bytes=sz*n;if(bytes>=8192)return 0;
    char line[8192];memcpy(line,p,bytes);line[bytes]=0;
    if(!strncmp(line,"HTTP/",5)){b->age=b->swr=0;b->has_age=b->has_swr=b->public=b->forbidden=false;b->type[0]=0;return bytes;}
    char *v=strchr(line,':');if(!v)return bytes;*v++=0;v=trim(v);
    if(!strcasecmp(line,"Cache-Control"))directives(b,v);
    else if(!strcasecmp(line,"Set-Cookie")||!strcasecmp(line,"Vary")||!strcasecmp(line,"Content-Encoding")||
            !strcasecmp(line,"Age")||!strcasecmp(line,"Content-Range"))b->forbidden=true;
    else if(!strcasecmp(line,"Content-Type")){
        if(b->type[0]||strlen(v)>=sizeof b->type)b->forbidden=true;else strcpy(b->type,v);
    }
    return bytes;
}
static bool mime(const char *s,bool fragment){
    const char *want=fragment?"text/vnd.tern.fragment+html":"text/html";size_t n=strlen(want);
    return !strncasecmp(s,want,n)&&(s[n]==0||s[n]==';');
}
static int downstream_progress(void *ctx,curl_off_t total,curl_off_t now,curl_off_t utotal,curl_off_t unow){
    (void)total;(void)now;(void)utotal;(void)unow;
    int fd=*(int*)ctx;
    if(fd<0)return 0;
    struct pollfd p={.fd=fd,.events=POLLRDHUP};
    int result=poll(&p,1,0);
    return result>0&&(p.revents&(POLLRDHUP|POLLHUP|POLLERR|POLLNVAL))?1:0;
}
static int downstream_fd(struct MHD_Connection *c){
    const union MHD_ConnectionInfo *i=MHD_get_connection_info(c,MHD_CONNECTION_INFO_CONNECTION_FD);
    return i?(int)i->connect_fd:-1;
}
static bool fetch_with_client(const char *path,bool fragment,Blob *out,int fd){
    memset(out,0,sizeof *out);CURL *c=origin_acquire();if(!c)return false;
    char url[sizeof origin+PATHLEN];snprintf(url,sizeof url,"%s%s",origin,path);
    struct curl_slist *h=curl_slist_append(NULL,fragment?"Accept: text/vnd.tern.fragment+html":"Accept: text/html");
    if(!h){origin_release(c);return false;}
    curl_easy_setopt(c,CURLOPT_URL,url);curl_easy_setopt(c,CURLOPT_HTTPHEADER,h);
    curl_easy_setopt(c,CURLOPT_PROXY,"");curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,0L);
    curl_easy_setopt(c,CURLOPT_TCP_KEEPALIVE,1L);curl_easy_setopt(c,CURLOPT_MAXCONNECTS,2L);
    curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT_MS,1000L);
    curl_easy_setopt(c,CURLOPT_TIMEOUT_MS,5000L);
    curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,write_body);curl_easy_setopt(c,CURLOPT_WRITEDATA,out);
    curl_easy_setopt(c,CURLOPT_HEADERFUNCTION,header);curl_easy_setopt(c,CURLOPT_HEADERDATA,out);
    if(fd>=0){curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,downstream_progress);curl_easy_setopt(c,CURLOPT_XFERINFODATA,&fd);}
    CURLcode rc=curl_easy_perform(c);long status=0;curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status);
    curl_easy_reset(c);curl_slist_free_all(h);origin_release(c);
    if(rc!=CURLE_OK||status!=200||!out->public||out->forbidden||!mime(out->type,fragment)||!out->len){release(out);return false;}
    return true;
}
static bool fetch(const char *path,bool fragment,Blob *out){return fetch_with_client(path,fragment,out,-1);}
static unsigned min(unsigned a,unsigned b){return a<b?a:b;}
static int state(Route *r){
    if(!r->value.data)return 0;
    unsigned ttl=min(r->ttl,r->value.age),stale=min(r->stale,r->value.swr);
    if(!ttl)return 0;
    return tern_cache_class(tern_now_ms(),r->written,(uint64_t)ttl*1000,(uint64_t)stale*1000);
}
static void regenerate(Route *r,uint64_t gen){
    Blob b;bool ok=fetch(r->source,r->fragment,&b);
    pthread_mutex_lock(&r->lock);
    if(ok&&b.has_age&&b.age&&r->generation==gen){
        release(&r->value);r->value=b;memset(&b,0,sizeof b);r->written=tern_now_ms();
    }
    if(!ok&&r->generation==gen){release(&r->value);r->written=0;}
    release(&b);r->refreshing=false;pthread_cond_broadcast(&r->changed);pthread_mutex_unlock(&r->lock);
}
static void *worker(void *arg){
    Work *w=arg;regenerate(w->r,w->gen);free(w);
    pthread_mutex_lock(&worker_lock);--workers;pthread_cond_broadcast(&worker_done);pthread_mutex_unlock(&worker_lock);return NULL;
}
static void background(Route *r){
    if(r->refreshing)return;
    pthread_mutex_lock(&worker_lock);
    if(workers>=WORKERS){pthread_mutex_unlock(&worker_lock);return;}
    Work *w=malloc(sizeof *w);if(!w){pthread_mutex_unlock(&worker_lock);return;}
    *w=(Work){r,r->generation};r->refreshing=true;++workers;pthread_t t;
    if(pthread_create(&t,NULL,worker,w)){free(w);--workers;r->refreshing=false;}else pthread_detach(t);
    pthread_mutex_unlock(&worker_lock);
}
static enum MHD_Result send_cached_response(struct MHD_Connection *c,unsigned code,struct MHD_Response *response,const char *type,const char *tag,const char *cache){
    if(!response)return MHD_NO;
    if(MHD_add_response_header(response,"Content-Type",type)!=MHD_YES||
       MHD_add_response_header(response,"Cache-Control",cache)!=MHD_YES||
       MHD_add_response_header(response,"X-Content-Type-Options","nosniff")!=MHD_YES||
       MHD_add_response_header(response,"X-Frame-Options","DENY")!=MHD_YES||
       MHD_add_response_header(response,"Referrer-Policy","no-referrer")!=MHD_YES||
       (tag&&MHD_add_response_header(response,"X-Tern-Cache",tag)!=MHD_YES)){MHD_destroy_response(response);return MHD_NO;}
    enum MHD_Result result=MHD_queue_response(c,code,response);MHD_destroy_response(response);return result;
}
static enum MHD_Result send_response(struct MHD_Connection *c,unsigned code,struct MHD_Response *response,const char *type,const char *tag){
    return send_cached_response(c,code,response,type,tag,"no-store");
}
static enum MHD_Result text_response(struct MHD_Connection *c,unsigned code,const char *s){
    return send_response(c,code,MHD_create_response_from_buffer(strlen(s),(void*)s,MHD_RESPMEM_MUST_COPY),"text/plain; charset=utf-8",NULL);
}
static enum MHD_Result isr(struct MHD_Connection *c,Route *r){
    pthread_mutex_lock(&r->lock);int status=state(r);
    if(!status){
        if(r->refreshing){while(r->refreshing)pthread_cond_wait(&r->changed,&r->lock);}
        else{r->refreshing=true;uint64_t gen=r->generation;pthread_mutex_unlock(&r->lock);regenerate(r,gen);pthread_mutex_lock(&r->lock);}
        status=state(r);if(!status){pthread_mutex_unlock(&r->lock);return text_response(c,503,"render unavailable");}
    }
    if(status==2)background(r);
    struct MHD_Response *response=MHD_create_response_from_buffer(r->value.len,r->value.data,MHD_RESPMEM_MUST_COPY);
    char cache[64]="no-store";
    // Dedicated public fragment URLs may populate the browser route cache.
    // Never extend the remaining upstream freshness or cache stale output.
    if(r->fragment&&status==1){
        uint64_t now=tern_now_ms(),ttl=(uint64_t)min(r->ttl,r->value.age)*1000;
        uint64_t age=now>=r->written?now-r->written:ttl;
        unsigned seconds=age<ttl?(unsigned)((ttl-age)/1000):0;
        if(seconds)snprintf(cache,sizeof cache,"public, max-age=%u",min(seconds,10));
    }
    pthread_mutex_unlock(&r->lock);
    return send_cached_response(c,200,response,r->fragment?FRAGMENT:HTML,status==1?"HIT":"STALE",cache);
}
typedef struct {Route *r;Blob shell,tail;bool attempted;int fd;} Stream;
static void stream_free(void *ctx){Stream *s=ctx;release(&s->shell);release(&s->tail);free(s);}
static ssize_t stream_read(void *ctx,uint64_t pos,char *buf,size_t max){
    Stream *s=ctx;const Blob *b=&s->shell;uint64_t off=pos;
    if(pos>=s->shell.len){
        if(!s->attempted){s->attempted=true;if(!fetch_with_client(s->r->tail,false,&s->tail,s->fd))return MHD_CONTENT_READER_END_WITH_ERROR;}
        b=&s->tail;off=pos-s->shell.len;if(!b->data)return MHD_CONTENT_READER_END_WITH_ERROR;
    }
    if(off>=b->len)return MHD_CONTENT_READER_END_OF_STREAM;
    size_t n=b->len-(size_t)off;if(n>max)n=max;memcpy(buf,b->data+off,n);return (ssize_t)n;
}
static enum MHD_Result stream(struct MHD_Connection *c,Route *r){
    Stream *s=calloc(1,sizeof *s);if(!s)return MHD_NO;s->r=r;s->fd=downstream_fd(c);
    if(!fetch_with_client(r->source,false,&s->shell,s->fd)){stream_free(s);return text_response(c,502,"shell unavailable");}
    struct MHD_Response *response=MHD_create_response_from_callback(MHD_SIZE_UNKNOWN,16384,stream_read,s,stream_free);
    if(!response){stream_free(s);return MHD_NO;}return send_response(c,200,response,HTML,NULL);
}
static Route *find(const char *path){for(size_t i=0;i<count;i++)if(!strcmp(routes[i].path,path))return &routes[i];return NULL;}
static bool token_equal(const char *a,const char *b){
    if(!a||!b)return false;
    size_t n=strlen(b);if(strlen(a)!=n)return false;
    unsigned diff=0;for(size_t i=0;i<n;i++)diff|=(unsigned char)a[i]^(unsigned char)b[i];return diff==0;
}
static enum MHD_Result access_handler(void *cls,struct MHD_Connection *c,const char *url,const char *method,const char *version,const char *upload,size_t *upload_size,void **context){
    (void)cls;(void)version;(void)upload;static int marker;
    if(!*context){*context=&marker;return MHD_YES;}
    if(*upload_size)return MHD_NO;
    if(MHD_get_connection_values(c,MHD_GET_ARGUMENT_KIND,NULL,NULL)>0)return text_response(c,400,"query not supported");
    if(!strcmp(url,"/__tern/invalidate")&&!strcmp(method,"POST")){
        if(!token_equal(MHD_lookup_connection_value(c,MHD_HEADER_KIND,"X-Tern-Token"),token))return text_response(c,403,"forbidden");
        const char *path=MHD_lookup_connection_value(c,MHD_HEADER_KIND,"X-Tern-Route");Route *r=path?find(path):NULL;
        if(!r||r->mode!=ISR)return text_response(c,404,"unknown ISR route");
        pthread_mutex_lock(&r->lock);++r->generation;release(&r->value);r->written=0;pthread_mutex_unlock(&r->lock);
        return text_response(c,200,"invalidated");
    }
    if(strcmp(method,"GET")&&strcmp(method,"HEAD"))return text_response(c,405,"method not supported");
    if(MHD_lookup_connection_value(c,MHD_HEADER_KIND,"Cookie")||MHD_lookup_connection_value(c,MHD_HEADER_KIND,"Authorization"))
        return text_response(c,403,"credentials not accepted");
    Route *r=find(url);if(!r)return text_response(c,404,"unknown public route");
    if(r->mode==ISR)return isr(c,r);
    if(r->mode==STREAM){if(!strcmp(method,"HEAD"))return text_response(c,405,"stream HEAD unsupported");return stream(c,r);}
    Blob b={0};Blob *v=&r->value;
    if(r->mode==SSR){if(!fetch_with_client(r->source,r->fragment,&b,downstream_fd(c)))return text_response(c,502,"origin render unavailable");v=&b;}
    struct MHD_Response *response=MHD_create_response_from_buffer(v->len,v->data,MHD_RESPMEM_MUST_COPY);release(&b);
    return send_response(c,200,response,r->fragment?FRAGMENT:HTML,r->mode==SSG?"STATIC":"BYPASS");
}
static bool load_static(Route *r,const char *root){
    char path[4096];int n=snprintf(path,sizeof path,"%s%s%sindex.html",root,r->path,strcmp(r->path,"/")?"/":"");
    if(n<0||(size_t)n>=sizeof path)return false;
    FILE *f=fopen(path,"rb");if(!f)return false;char buf[16384];size_t got;bool ok=true;
    while((got=fread(buf,1,sizeof buf,f))>0){if(write_body(buf,1,got,&r->value)!=got){ok=false;break;}}
    if(ferror(f))ok=false;
    fclose(f);return ok&&r->value.len>0;
}
static bool manifest(const char *file,const char *root){
    FILE *f=fopen(file,"r");if(!f)return false;char line[2048];bool ok=true;
    while(fgets(line,sizeof line,f)){
        if(!strchr(line,'\n')&&!feof(f)){ok=false;break;}char *s=trim(line);if(!*s||*s=='#')continue;
        char mode[16],kind[16],p[PATHLEN],src[PATHLEN],tail[PATHLEN],ttl[16],stale[16],extra;
        if(count>=ROUTES||sscanf(s,"%15s %15s %511s %511s %511s %15s %15s %c",mode,kind,p,src,tail,ttl,stale,&extra)!=7||
           !valid_path(p)||!valid_path(src)||find(p)||!strcmp(p,"/__tern/invalidate")){ok=false;break;}
        Route *r=&routes[count];
        if(!strcmp(mode,"ssr"))r->mode=SSR;else if(!strcmp(mode,"ssg"))r->mode=SSG;
        else if(!strcmp(mode,"isr"))r->mode=ISR;else if(!strcmp(mode,"stream"))r->mode=STREAM;else{ok=false;break;}
        if(!strcmp(kind,"fragment"))r->fragment=true;else if(strcmp(kind,"html")){ok=false;break;}
        if(!number(ttl,86400,&r->ttl)||!number(stale,86400,&r->stale)||
           (r->mode==ISR&&!r->ttl)||(r->mode!=ISR&&(r->ttl||r->stale))||
           (r->mode==STREAM&&(r->fragment||!valid_path(tail)))||(r->mode!=STREAM&&strcmp(tail,"-"))){ok=false;break;}
        strcpy(r->path,p);strcpy(r->source,src);strcpy(r->tail,tail);
        pthread_mutex_init(&r->lock,NULL);pthread_cond_init(&r->changed,NULL);++count;
        if(r->mode==SSG&&!load_static(r,root)){ok=false;break;}
    }
    if(ferror(f))ok=false;
    fclose(f);return ok&&count>0;
}
static void stop(int sig){(void)sig;stopped=1;}
int main(int argc,char **argv){
    unsigned port,upstream;
    if(argc!=5||!number(argv[1],65535,&port)||!port||!number(argv[2],65535,&upstream)||!upstream||upstream==port||!manifest(argv[3],argv[4])){
        fprintf(stderr,"usage: tern-native PORT ORIGIN_PORT ROUTES_FILE STATIC_ROOT (loopback only)\n");return 2;}
    snprintf(origin,sizeof origin,"http://127.0.0.1:%u",upstream);
    token=getenv("TERN_INVALIDATION_TOKEN");if(token&&strlen(token)<32){fprintf(stderr,"invalidation token must have >=32 characters\n");return 2;}
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 2;
    signal(SIGINT,stop);signal(SIGTERM,stop);signal(SIGPIPE,SIG_IGN);
    struct sockaddr_in addr={0};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);addr.sin_port=htons((uint16_t)port);
    struct MHD_Daemon *d=MHD_start_daemon(MHD_USE_INTERNAL_POLLING_THREAD|MHD_USE_THREAD_PER_CONNECTION|MHD_USE_ERROR_LOG,
        (uint16_t)port,NULL,NULL,access_handler,NULL,MHD_OPTION_SOCK_ADDR,(struct sockaddr*)&addr,
        MHD_OPTION_CONNECTION_LIMIT,(unsigned int)32,MHD_OPTION_CONNECTION_TIMEOUT,(unsigned int)15,MHD_OPTION_END);
    if(!d){curl_global_cleanup();return 2;}
    while(!stopped)sleep(1);
    MHD_stop_daemon(d);pthread_mutex_lock(&worker_lock);while(workers)pthread_cond_wait(&worker_done,&worker_lock);pthread_mutex_unlock(&worker_lock);
    for(size_t i=0;i<count;i++){release(&routes[i].value);pthread_mutex_destroy(&routes[i].lock);pthread_cond_destroy(&routes[i].changed);}
    origin_destroy();curl_global_cleanup();return 0;
}
