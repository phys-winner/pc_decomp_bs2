"""Production WASAPI replay against a producer-late, generation-tagged FMOD ring.

Run under the shared build lock; --wsl-root must name this checkout.
No device, native DSP or AAudio driver is involved in this upstream oracle.
"""
import argparse
import hashlib
import importlib.util
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def block(text, start):
    begin = text.index(start)
    end = text.index('{', begin) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[begin:end]


STUB = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <stdarg.h>
#include <time.h>
#define AUDIO_WAIT_NS UINT64_C(4000000)
#define AUDIO_POLL_NS UINT64_C(250000)
#define AUDIO_FADE_FRAMES 128u
typedef struct void_com_object {int refs;void (*destroy)(struct void_com_object *);} void_com_object;
typedef struct {int unused;} pcm_dump;
static uint8_t vm[65536];
static uint32_t args[10], g_esi=1024;
static void *object;
static int owned=1, output_calls, handoffs;
static uint64_t pause_state;
static uint64_t fake_ns;
static unsigned sleeps,destroyed;
static void (*sleep_hook)(void);
static char last_summary[512];static unsigned summary_count;
static uint32_t saved_args[10],saved_esi;
static void *saved_object;
static int16_t output[2000000];
static uint32_t output_frames;
#define MEM16(a) (*(uint16_t *)(vm+(a)))
#define MEM32(a) (*(uint32_t *)(vm+(a)))
#define GPTR(a) (vm+(a))
#define ARG(a) args[a]
#define THIS_ args[0]
#define S_OK_ 0u
#define E_POINTER_ 1u
#define E_OUTOFMEMORY_ 2u
#define COM_METHOD(p,n,a) static uint32_t p##_##n(void)
static void *void_com_host(uint32_t p){(void)p;return object;}
static int void_vm_readable(uint32_t p,uint32_t n){return p && p<sizeof vm && n<=sizeof vm-p;}
static uint32_t void_galloc(uint32_t n){assert(n<16000);return 8192;}
static void void_gfree(uint32_t p){(void)p;}
static void void_log(const char *fmt,...){if(strstr(fmt,"[wasapi] freshness ")){va_list a;va_start(a,fmt);vsnprintf(last_summary,sizeof last_summary,fmt,a);va_end(a);++summary_count;}}
static uint64_t void_monotonic_ns(void){return fake_ns;}
static uint32_t feeder_state;static uint32_t void_thread_id(void){return 272;}
static void void_machine_urgent(int on){(void)on;}
#define PRIO_PROCESS 0
static int getpriority(int a,int b){(void)a;(void)b;return -16;}
static int setpriority(int a,int b,int c){(void)a;(void)b;(void)c;return 0;}
static void void_guest_side_cores(int on){(void)on;}
static int void_thread_to_side_cores(int tid){(void)tid;return 0;}
int void_native_worker_affinity_apply(void){return 0;}
#define gettid() 272
#define pthread_t unsigned long
#define pthread_create(a,b,c,d) ((void)(a),(void)(c),1)
#define pthread_detach(a) ((void)(a))
/* No /proc on the host: BIOSHOCK_MIX_CORES=3 finds no counter and does nothing. */
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_RDONLY
#define O_RDONLY 0
#endif
#define open(...) (-1)
#define pread(...) ((ssize_t)-1)
static void audio_gap_report(uint32_t silent){(void)silent;}
static uint32_t void_com_addref(void_com_object *p){assert(owned);return ++p->refs;}
static uint32_t void_com_release(void_com_object *p){assert(owned && p->refs>0);int n=--p->refs;if(!n){++destroyed;if(p->destroy)p->destroy(p);}return n;}
static uint64_t void_audio_pause_state(void){return pause_state;}
static void pcm_dump_stop(pcm_dump **p){*p=NULL;}
static pcm_dump *pcm_dump_start(void){return NULL;}
static void pcm_dump_submit(pcm_dump *p,const int16_t *data,uint32_t n){(void)p;(void)data;(void)n;assert(owned);}
static void void_blocking_begin(void){assert(owned);memcpy(saved_args,args,sizeof args);saved_esi=g_esi;saved_object=object;owned=0;++handoffs;}
static void void_blocking_end(void){assert(!owned);owned=1;memcpy(args,saved_args,sizeof args);g_esi=saved_esi;object=saved_object;}
static int fake_nanosleep(const struct timespec *t,struct timespec *left){
 (void)left;assert(!owned && t->tv_sec==0 && t->tv_nsec>0 && t->tv_nsec<=250000);
 fake_ns+=t->tv_nsec;++sleeps;if(sleep_hook)sleep_hook();return 0;
}
#define nanosleep fake_nanosleep
static void void_audio_output(const int16_t *data,uint32_t n){
 assert(!owned && output_frames+n<1000000);++output_calls;
 memcpy(output+output_frames*2,data,n*4);output_frames+=n;
}
'''


def verify_producer_seams():
    spec = importlib.util.spec_from_file_location('bs2_build_seams', ROOT/'tools/build_android.py')
    build = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(build)
    source = (ROOT/'generated/bioshock2/functions_0405.c').read_bytes().decode()
    for address in (0x10FFCC9A, 0x10FFCE94, 0x10FFCC94):
        matches = [s for s in build.SEAMS if s[0] == address]
        assert len(matches) == 1, hex(address)
        _, before, after = matches[0]
        assert source.count(before) == 1, hex(address)
        if address != 0x10FFCC94: assert after.count(before) == 1
        assert 'RECOMP_' not in after.replace(before, '')
        source = source.replace(before, after)
    assert source.count('bioshock_wasapi_mix_begin(esi, MEM32(ebp + (-0xC)))') == 1
    assert source.count('bioshock_wasapi_mix_end(esi, MEM32(ebp + (-0xC)))') == 1
    print('PASS build applies both producer generation seams exactly once; guest registers/flags untouched', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wsl-root')
    parser.add_argument('--zig', action='store_true', help='zig cc on Windows instead of gcc')
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--baseline', action='store_true', help='Extract committed HEAD for red-before proof without changing source files')
    parser.add_argument('--source', type=Path, help='Extract a saved source version for red/green comparison')
    parser.add_argument('--case', choices=['full','wait','publication','identity','renderer','refill','cold-turn','cold-batch'],default='full')
    args = parser.parse_args()
    raw = (subprocess.check_output(['git','show','HEAD:android/host/wasapi.c'],cwd=ROOT)
           if args.baseline else (args.source or ROOT/'android/host/wasapi.c').read_bytes())
    print(('HEAD' if args.baseline else 'working')+' source SHA256 '+hashlib.sha256(raw).hexdigest(),flush=True)
    text = raw.decode().replace('\r\n','\n')
    if 'void bioshock_wasapi_mix_begin(' in text:verify_producer_seams()
    client = re.search(r'typedef struct \{\n    void_com_object com;\n    uint32_t rate.*?\} audio_client;',text,re.S).group(0)
    names = ['static void audio_batch_clear(']
    if 'static uint32_t audio_freshness(' in text:
        names.append('static uint32_t audio_freshness(')
    for signature in ['static void audio_request_commit(', 'static void audio_copy_check(', 'static uint32_t audio_wait_freshness(',
                      'static void audio_fade(', 'static void audio_freshness_summary(']:
        if signature in text:names.append(signature)
    names += ['static void audio_destroy(', 'COM_METHOD(ac, Initialize,',
              'COM_METHOD(ac, Start,', 'COM_METHOD(ac, Stop,', 'COM_METHOD(ac, Reset,',
              'COM_METHOD(rc, GetBuffer,', 'COM_METHOD(rc, ReleaseBuffer,']
    code = STUB
    if 'static struct {\n    uint32_t state, data, ring, block, count;' in text:
        begin=text.index('static struct {\n    uint32_t state, data, ring, block, count;')
        end=text.index('typedef struct {\n    void_com_object com;\n    uint32_t rate',begin)
        code+=text[begin:end]+'\n#define HAVE_WRITE_GENERATIONS 1\n'
    code += client+'\ntypedef struct {void_com_object com;audio_client *client;} render_client;\n'
    if 'static uint32_t audio_wait_freshness(' in text:code+='\n#define HAVE_WAIT_FADE 1\n'
    if 'static uint32_t audio_freshness(' in text:code+='\n#define HAVE_FRESHNESS 1\n'
    if 'int bioshock_wasapi_ring_empty(' in text:code+='\n#define HAVE_RING_REFILL 1\n'
    code += '\n'.join(block(text,n) for n in names)
    out = ROOT/'work/wasapi-freshness-tests';out.mkdir(parents=True,exist_ok=True)
    (out/'production.inc').write_bytes(code.encode())
    prefix = ['wsl','--cd',args.wsl_root,'-e'] if args.wsl_root else []
    flags = ['-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer'] if args.sanitize else ['-O2']
    rel=out.relative_to(ROOT).as_posix()
    if args.zig: flags += ['-target','x86_64-windows-gnu','-fno-sanitize=all','-UNDEBUG','-w']
    commands=[prefix+(['zig','cc'] if args.zig else ['gcc'])+['-std=gnu11' if args.zig else '-std=c11',*flags,'-I'+rel,'tests/test_bs2_wasapi_freshness.c','-o',rel+('/test.exe' if args.zig else '/test')],
              prefix+[str(out/'test.exe') if args.zig else './'+rel+'/test',args.case]]
    for command in commands:
        result=subprocess.run(command,cwd=ROOT,capture_output=True,text=True)
        print(result.stdout,end='',flush=True)
        if result.stderr:print(result.stderr,end='',flush=True)
        result.check_returncode()


if __name__=='__main__':main()
