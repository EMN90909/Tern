/* SPDX-License-Identifier: MIT OR Apache-2.0
 * Rill external event loop + libcurl multi. Reuse the audited route manifest,
 * origin response policy, and response headers from the legacy gateway.
 * No blocking origin request or per-connection worker runs in this entrypoint.
 */
#define main tern_legacy_main
#include "gateway.c"
#undef main
#include "vendor/rill/reactor.h"
#define MAX_ORIGIN 32
#define MAX_CLIENTS 128

typedef enum { AS_NEW, AS_WAIT_ISR, AS_READY_ISR, AS_WAIT_SSR, AS_READY_SSR,
    AS_WAIT_SHELL, AS_READY_SHELL, AS_SENT } AsyncStage;
typedef enum { JOB_SSR, JOB_ISR, JOB_SHELL, JOB_TAIL } JobKind;
typedef struct AsyncRequest AsyncRequest;
typedef struct OriginJob OriginJob;
struct AsyncRequest {
    AsyncRequest *next;
    struct MHD_Connection *connection;
    Route *route;
    AsyncStage stage;
    bool suspended,failed,tail_done,tail_failed;
    Blob shell,tail;
    OriginJob *job;
};
struct OriginJob {
    OriginJob *next;
    CURL *easy;
    struct curl_slist *headers;
    Blob value;
    JobKind kind;
    Route *route;
    AsyncRequest *request;
    uint64_t generation;
    int fd;
};
static CURLM *multi;
static OriginJob *jobs;
static AsyncRequest *clients;
static unsigned job_count;

static void resume_client(AsyncRequest *q){
    if(q->suspended){q->suspended=false;MHD_resume_connection(q->connection);}
}
static void suspend_client(AsyncRequest *q){
    if(!q->suspended){q->suspended=true;MHD_suspend_connection(q->connection);}
}
static void remove_job(OriginJob *j){
    OriginJob **p=&jobs;while(*p&&*p!=j)p=&(*p)->next;
    if(*p){*p=j->next;--job_count;}
    if(j->request&&j->request->job==j)j->request->job=NULL;
    curl_multi_remove_handle(multi,j->easy);
    curl_easy_cleanup(j->easy);
    curl_slist_free_all(j->headers);
    release(&j->value);
    free(j);
}
static bool launch_job(Route *r,JobKind kind,AsyncRequest *q,const char *path,bool fragment){
    if(job_count>=MAX_ORIGIN)return false;
    OriginJob *j=calloc(1,sizeof *j);if(!j)return false;
    j->route=r;j->kind=kind;j->request=q;j->generation=r->generation;
    j->fd=q?downstream_fd(q->connection):-1;
    j->easy=curl_easy_init();
    j->headers=curl_slist_append(NULL,fragment?"Accept: text/vnd.tern.fragment+html":"Accept: text/html");
    if(!j->easy||!j->headers){if(j->easy)curl_easy_cleanup(j->easy);curl_slist_free_all(j->headers);free(j);return false;}
    char url[sizeof origin+PATHLEN];snprintf(url,sizeof url,"%s%s",origin,path);
    CURL *c=j->easy;
    curl_easy_setopt(c,CURLOPT_URL,url);curl_easy_setopt(c,CURLOPT_HTTPHEADER,j->headers);
    curl_easy_setopt(c,CURLOPT_PROXY,"");curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,0L);
    curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(c,CURLOPT_TCP_KEEPALIVE,1L);
    curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT_MS,1000L);curl_easy_setopt(c,CURLOPT_TIMEOUT_MS,5000L);
    curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,write_body);curl_easy_setopt(c,CURLOPT_WRITEDATA,&j->value);
    curl_easy_setopt(c,CURLOPT_HEADERFUNCTION,header);curl_easy_setopt(c,CURLOPT_HEADERDATA,&j->value);
    curl_easy_setopt(c,CURLOPT_PRIVATE,j);
    if(j->fd>=0){curl_easy_setopt(c,CURLOPT_NOPROGRESS,0L);curl_easy_setopt(c,CURLOPT_XFERINFOFUNCTION,downstream_progress);curl_easy_setopt(c,CURLOPT_XFERINFODATA,&j->fd);}
    if(curl_multi_add_handle(multi,c)!=CURLM_OK){curl_easy_cleanup(c);curl_slist_free_all(j->headers);free(j);return false;}
    j->next=jobs;jobs=j;++job_count;if(q)q->job=j;
    return true;
}
static bool start_isr(Route *r){
    if(r->refreshing)return true;
    if(!launch_job(r,JOB_ISR,NULL,r->source,r->fragment))return false;
    r->refreshing=true;return true;
}
static bool drive_origins(void){
    int running=0;
    if(curl_multi_perform(multi,&running)!=CURLM_OK)return false;
    int pending=0;CURLMsg *message;
    while((message=curl_multi_info_read(multi,&pending))){
        if(message->msg!=CURLMSG_DONE)continue;
        char *private_data=NULL;long code=0;
        curl_easy_getinfo(message->easy_handle,CURLINFO_PRIVATE,&private_data);
        OriginJob *j=(OriginJob*)private_data;
        curl_easy_getinfo(message->easy_handle,CURLINFO_RESPONSE_CODE,&code);
        if(!j)continue;
        Route *r=j->route;AsyncRequest *q=j->request;JobKind kind=j->kind;
        bool fragment=(kind==JOB_ISR||kind==JOB_SSR)&&r->fragment;
        bool ok=message->data.result==CURLE_OK&&code==200&&j->value.public&&!j->value.forbidden&&mime(j->value.type,fragment)&&j->value.len;
        Blob value={0};
        if(ok){value=j->value;memset(&j->value,0,sizeof j->value);}
        uint64_t generation=j->generation;
        remove_job(j);
        if(kind==JOB_ISR){
            if(generation==r->generation){
                if(ok&&value.has_age&&value.age){release(&r->value);r->value=value;memset(&value,0,sizeof value);r->written=tern_now_ms();}
                else if(!ok){release(&r->value);r->written=0;}
            }
            r->refreshing=false;
            for(AsyncRequest *p=clients;p;p=p->next)if(p->route==r&&p->stage==AS_WAIT_ISR){p->stage=AS_READY_ISR;resume_client(p);}
        }else if(q){
            if(kind==JOB_SSR){q->failed=!ok;q->shell=value;memset(&value,0,sizeof value);q->stage=AS_READY_SSR;resume_client(q);}
            else if(kind==JOB_SHELL){
                q->failed=!ok;q->shell=value;memset(&value,0,sizeof value);q->stage=AS_READY_SHELL;
                if(ok&&!launch_job(r,JOB_TAIL,q,r->tail,false)){q->tail_done=true;q->tail_failed=true;}
                resume_client(q);
            }else{
                q->tail=value;memset(&value,0,sizeof value);q->tail_done=true;q->tail_failed=!ok;
                resume_client(q);
            }
        }
        release(&value);
    }
    return true;
}
static enum MHD_Result async_cached(AsyncRequest *q,int status){
    Route *r=q->route;
    if(status==2)(void)start_isr(r);
    struct MHD_Response *response=MHD_create_response_from_buffer(r->value.len,r->value.data,MHD_RESPMEM_MUST_COPY);
    char cache[64]="no-store";
    if(r->fragment&&status==1){
        uint64_t now=tern_now_ms(),ttl=(uint64_t)min(r->ttl,r->value.age)*1000;
        uint64_t age=now>=r->written?now-r->written:ttl;
        unsigned seconds=age<ttl?(unsigned)((ttl-age)/1000):0;
        if(seconds)snprintf(cache,sizeof cache,"public, max-age=%u",min(seconds,10));
    }
    q->stage=AS_SENT;
    return send_cached_response(q->connection,200,response,r->fragment?FRAGMENT:HTML,status==1?"HIT":"STALE",cache);
}
static enum MHD_Result async_blob(AsyncRequest *q,const Blob *b,const char *tag){
    q->stage=AS_SENT;
    return send_response(q->connection,200,MHD_create_response_from_buffer(b->len,b->data,MHD_RESPMEM_MUST_COPY),q->route->fragment?FRAGMENT:HTML,tag);
}
static ssize_t async_stream_read(void *ctx,uint64_t pos,char *buf,size_t max){
    AsyncRequest *q=ctx;const Blob *b=&q->shell;uint64_t off=pos;
    if(pos>=q->shell.len){
        if(!q->tail_done){suspend_client(q);return 0;}
        if(q->tail_failed)return MHD_CONTENT_READER_END_WITH_ERROR;
        b=&q->tail;off=pos-q->shell.len;
    }
    if(off>=b->len)return MHD_CONTENT_READER_END_OF_STREAM;
    size_t n=b->len-(size_t)off;if(n>max)n=max;memcpy(buf,b->data+off,n);return (ssize_t)n;
}
static enum MHD_Result async_error(AsyncRequest *q,unsigned code,const char *s){
    q->stage=AS_SENT;return text_response(q->connection,code,s);
}
static enum MHD_Result async_handler(void *cls,struct MHD_Connection *c,const char *url,const char *method,const char *version,const char *upload,size_t *upload_size,void **context){
    (void)cls;(void)version;(void)upload;
    AsyncRequest *q=*context;
    if(!q){
        q=calloc(1,sizeof *q);if(!q)return MHD_NO;
        q->connection=c;q->stage=AS_NEW;q->next=clients;clients=q;*context=q;return MHD_YES;
    }
    if(*upload_size)return MHD_NO;
    if(q->stage==AS_SENT)return MHD_YES;
    if(q->stage==AS_WAIT_ISR||q->stage==AS_WAIT_SSR||q->stage==AS_WAIT_SHELL)return MHD_YES;
    if(q->stage==AS_READY_ISR){int status=state(q->route);return status?async_cached(q,status):async_error(q,503,"render unavailable");}
    if(q->stage==AS_READY_SSR)return q->failed?async_error(q,502,"origin render unavailable"):async_blob(q,&q->shell,"BYPASS");
    if(q->stage==AS_READY_SHELL){
        if(q->failed)return async_error(q,502,"shell unavailable");
        struct MHD_Response *response=MHD_create_response_from_callback(MHD_SIZE_UNKNOWN,16384,async_stream_read,q,NULL);
        if(!response)return MHD_NO;
        q->stage=AS_SENT;return send_response(c,200,response,HTML,NULL);
    }
    if(MHD_get_connection_values(c,MHD_GET_ARGUMENT_KIND,NULL,NULL)>0)return async_error(q,400,"query not supported");
    if(!strcmp(url,"/__tern/invalidate")&&!strcmp(method,"POST")){
        if(!token_equal(MHD_lookup_connection_value(c,MHD_HEADER_KIND,"X-Tern-Token"),token))return async_error(q,403,"forbidden");
        const char *path=MHD_lookup_connection_value(c,MHD_HEADER_KIND,"X-Tern-Route");Route *r=path?find(path):NULL;
        if(!r||r->mode!=ISR)return async_error(q,404,"unknown ISR route");
        ++r->generation;release(&r->value);r->written=0;return async_error(q,200,"invalidated");
    }
    if(strcmp(method,"GET")&&strcmp(method,"HEAD"))return async_error(q,405,"method not supported");
    if(MHD_lookup_connection_value(c,MHD_HEADER_KIND,"Cookie")||MHD_lookup_connection_value(c,MHD_HEADER_KIND,"Authorization"))return async_error(q,403,"credentials not accepted");
    Route *r=find(url);if(!r)return async_error(q,404,"unknown public route");q->route=r;
    if(r->mode==SSG)return async_blob(q,&r->value,"STATIC");
    if(r->mode==ISR){
        int status=state(r);if(status)return async_cached(q,status);
        if(!start_isr(r))return async_error(q,503,"origin capacity reached");
        q->stage=AS_WAIT_ISR;
    }else if(r->mode==STREAM){
        if(!strcmp(method,"HEAD"))return async_error(q,405,"stream HEAD unsupported");
        if(!launch_job(r,JOB_SHELL,q,r->source,false))return async_error(q,503,"origin capacity reached");
        q->stage=AS_WAIT_SHELL;
    }else{
        if(!launch_job(r,JOB_SSR,q,r->source,r->fragment))return async_error(q,503,"origin capacity reached");
        q->stage=AS_WAIT_SSR;
    }
    suspend_client(q);return MHD_YES;
}
static void async_done(void *cls,struct MHD_Connection *c,void **context,enum MHD_RequestTerminationCode why){
    (void)cls;(void)c;(void)why;AsyncRequest *q=*context;if(!q)return;
    if(q->job)remove_job(q->job);
    AsyncRequest **p=&clients;while(*p&&*p!=q)p=&(*p)->next;if(*p)*p=q->next;
    release(&q->shell);release(&q->tail);free(q);*context=NULL;
}
static bool run_reactor(struct MHD_Daemon *daemon){
    rill_native_reactor reactor;rill_reactor_init(&reactor);
    while(!stopped){
        if(!drive_origins()||MHD_run(daemon)!=MHD_YES)return false;
        fd_set rd,wr,ex;FD_ZERO(&rd);FD_ZERO(&wr);FD_ZERO(&ex);
        MHD_socket mhd_max=0;int curl_max=-1;
        if(MHD_get_fdset(daemon,&rd,&wr,&ex,&mhd_max)!=MHD_YES||
           curl_multi_fdset(multi,&rd,&wr,&ex,&curl_max)!=CURLM_OK)return false;
        int maxfd=(int)mhd_max;if(curl_max>maxfd)maxfd=curl_max;
        unsigned timeout=100;
        MHD_UNSIGNED_LONG_LONG mhd_timeout=0;long curl_timeout=-1;
        if(MHD_get_timeout(daemon,&mhd_timeout)==MHD_YES&&mhd_timeout<timeout)timeout=(unsigned)mhd_timeout;
        if(curl_multi_timeout(multi,&curl_timeout)!=CURLM_OK)return false;
        if(curl_timeout>=0&&(unsigned long)curl_timeout<timeout)timeout=(unsigned)curl_timeout;
        if(rill_reactor_wait(&reactor,maxfd,&rd,&wr,&ex,timeout)<0)return false;
        if(MHD_run_from_select(daemon,&rd,&wr,&ex)!=MHD_YES)return false;
    }
    fprintf(stderr,"Rill gateway polls=%llu ready=%llu\n",(unsigned long long)reactor.polls,(unsigned long long)reactor.ready);
    return true;
}
int main(int argc,char **argv){
    unsigned port,upstream;
    if(argc!=5||!number(argv[1],65535,&port)||!port||!number(argv[2],65535,&upstream)||!upstream||upstream==port||!manifest(argv[3],argv[4])){
        fprintf(stderr,"usage: tern-native-rill PORT ORIGIN_PORT ROUTES_FILE STATIC_ROOT (loopback only)\n");return 2;}
    snprintf(origin,sizeof origin,"http://127.0.0.1:%u",upstream);
    token=getenv("TERN_INVALIDATION_TOKEN");if(token&&strlen(token)<32)return 2;
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 2;
    multi=curl_multi_init();if(!multi){curl_global_cleanup();return 2;}
    curl_multi_setopt(multi,CURLMOPT_MAX_TOTAL_CONNECTIONS,(long)MAX_ORIGIN);
    curl_multi_setopt(multi,CURLMOPT_MAX_HOST_CONNECTIONS,(long)MAX_ORIGIN);
    curl_multi_setopt(multi,CURLMOPT_MAXCONNECTS,32L);
    signal(SIGINT,stop);signal(SIGTERM,stop);signal(SIGPIPE,SIG_IGN);
    struct sockaddr_in addr={0};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);addr.sin_port=htons((uint16_t)port);
    struct MHD_Daemon *daemon=MHD_start_daemon(MHD_ALLOW_SUSPEND_RESUME|MHD_USE_ERROR_LOG,(uint16_t)port,NULL,NULL,async_handler,NULL,
        MHD_OPTION_SOCK_ADDR,(struct sockaddr*)&addr,
        MHD_OPTION_CONNECTION_LIMIT,(unsigned int)MAX_CLIENTS,MHD_OPTION_CONNECTION_TIMEOUT,(unsigned int)15,
        MHD_OPTION_NOTIFY_COMPLETED,async_done,NULL,MHD_OPTION_END);
    if(!daemon){curl_multi_cleanup(multi);curl_global_cleanup();return 2;}
    bool ok=run_reactor(daemon);
    // MHD requires suspended connections to be resumed before stopping.
    for(AsyncRequest *q=clients;q;q=q->next)resume_client(q);
    while(jobs)remove_job(jobs);
    MHD_stop_daemon(daemon);
    for(size_t i=0;i<count;i++){release(&routes[i].value);pthread_mutex_destroy(&routes[i].lock);pthread_cond_destroy(&routes[i].changed);}
    curl_multi_cleanup(multi);curl_global_cleanup();return ok?0:1;
}
