/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "reactor.h"
#include <errno.h>
#include <string.h>
void rill_reactor_init(rill_native_reactor *r){memset(r,0,sizeof *r);}
int rill_reactor_wait(rill_native_reactor *r,int max_fd,fd_set *rd,fd_set *wr,fd_set *ex,unsigned timeout_ms){
    if(!r||!rd||!wr||!ex||max_fd < -1||max_fd>=FD_SETSIZE||timeout_ms>60000){errno=EINVAL;return -1;}
    struct timeval timeout={.tv_sec=(long)(timeout_ms/1000),.tv_usec=(long)(timeout_ms%1000)*1000};
    ++r->polls;
    int result=select(max_fd+1,rd,wr,ex,&timeout);
    if(result<0&&errno==EINTR){++r->interruptions;FD_ZERO(rd);FD_ZERO(wr);FD_ZERO(ex);return 0;}
    if(result==0)++r->timeouts;
    if(result>0)r->ready+=(uint64_t)result;
    return result;
}
