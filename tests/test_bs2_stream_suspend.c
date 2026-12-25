#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "host.h"
int void_bs2_file_stream_suspend_sleep(uint32_t,uint32_t);
int void_bs2_file_stream_paused_yield(uint32_t,uint32_t);
void void_bs2_pause_trace_request(void); void void_bs2_pause_trace_begin(void);
void void_bs2_pause_trace_mark(unsigned); void void_bs2_pause_trace_present(void);
static uint32_t worker=0x123400, global=0x123400, request,ack;
uint32_t g_eax=0xabc;
static uint64_t now;
static int owned=1,sleeps,request_after,changed_after,readable=1,summaries;
uint32_t *test_mem(uint32_t a) { assert(owned); if(a==0x119A5318u)return &global; if(a==worker+0x38)return &request; if(a==worker+0x3c)return &ack; assert(0);return 0; }
int void_vm_readable(uint32_t a,uint32_t n) {(void)a;(void)n;assert(owned);return readable;}
int void_machine_is_owned(void){return owned;}
void void_blocking_begin(void){assert(owned);owned=0;}
void void_blocking_end(void){assert(!owned);owned=1;if(sleeps==request_after)request=1;if(sleeps==changed_after)global=0x123800;}
uint64_t void_monotonic_ns(void){return now;}
void void_log(const char *fmt,...){if(strstr(fmt,"[pause-trace]"))++summaries;}
int fake_nanosleep(const struct timespec *a,struct timespec *b){(void)b;assert(!owned && !a->tv_sec && a->tv_nsec>0 && a->tv_nsec<=10000000);now+=a->tv_nsec;++sleeps;return 0;}
int main(int argc,char **argv){
 if(argc!=2)return 2;
 if(!strcmp(argv[1],"off")){assert(!void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));assert(!sleeps && g_eax==0xabc);}
 else if(!strcmp(argv[1],"zero")){assert(!void_bs2_file_stream_suspend_sleep(worker,0));assert(!sleeps);}
 else if(!strcmp(argv[1],"normal")){assert(void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));assert(sleeps==10 && now==100000000 && g_eax==0);}
 else if(!strcmp(argv[1],"pending")){request=1;assert(void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));assert(!sleeps && g_eax==0);}
 else if(!strcmp(argv[1],"wake")){request_after=3;assert(void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));assert(sleeps==3 && now==30000000 && g_eax==0);}
 else if(!strcmp(argv[1],"mismatch")){global=0x567800;assert(!void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));}
 else if(!strcmp(argv[1],"invalid")){readable=0;assert(!void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));}
 else if(!strcmp(argv[1],"changed")){changed_after=2;request_after=3;assert(void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));assert(sleeps==2 && now==20000000);}
 else if(!strcmp(argv[1],"unowned")){owned=0;assert(!void_bs2_file_stream_suspend_sleep(worker,0x3dcccccd));}
 else if(!strcmp(argv[1],"paused")){ack=1;assert(void_bs2_file_stream_paused_yield(worker,0x38d1b717));assert(sleeps==1 && now==50000 && g_eax==0);}
 else if(!strcmp(argv[1],"pausedoff")){ack=1;assert(!void_bs2_file_stream_paused_yield(worker,0x38d1b717));assert(!sleeps && g_eax==0xabc);}
 else if(!strcmp(argv[1],"noack")){assert(!void_bs2_file_stream_paused_yield(worker,0x38d1b717));assert(!sleeps);}
 else if(!strcmp(argv[1],"wrongbits")){ack=1;assert(!void_bs2_file_stream_paused_yield(worker,0));assert(!sleeps);}
 else if(!strcmp(argv[1],"trace")){now=1000000000;void_bs2_pause_trace_request();now+=100;void_bs2_pause_trace_begin();void_bs2_pause_trace_mark(12);void_bs2_pause_trace_present();assert(!summaries);void_bs2_pause_trace_mark(2);void_bs2_pause_trace_mark(3);void_bs2_pause_trace_present();assert(summaries==1);void_bs2_pause_trace_present();assert(summaries==1);}
 else { assert(0); }
 puts(argv[1]);return 0;
}
