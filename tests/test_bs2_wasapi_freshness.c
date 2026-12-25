#include "production.inc"

enum { RING=16384, BLOCK=1024, SIZE=4096, TRANSFER=960 };
static audio_client c;
static render_client r;
static unsigned read_pos,write_block;
static uint64_t consumed;
static uint8_t fresh[SIZE];
static int16_t expected[1000000];
static uint8_t was_fresh[1000000];
static uint8_t is_missing[1000000];
static int periodic;
static unsigned collect_stale,stale_grants,block0_replays,last_bad_turn;
static unsigned pending_target,hook_event;
static uint64_t pending_begun,resume_at;
static audio_client *wait_target;

static int16_t sample(uint64_t frame) { return periodic?777:(int16_t)(1+frame%30000); }
static void init(unsigned phase) {
#ifdef HAVE_WRITE_GENERATIONS
    memset(&audio_mix,0,sizeof audio_mix); /* Each replay starts with an empty host producer tracker. */
#endif
    memset(&c,0,sizeof c);memset(&r,0,sizeof r);memset(vm,0,sizeof vm);r.client=&c;r.com.refs=1;object=&c;
    MEM16(64)=1;MEM16(66)=2;MEM32(68)=48000;MEM16(78)=16;args[7]=64;
    assert(ac_Initialize()==S_OK_);assert(c.frames==TRANSFER);c.com.refs=1;
    assert(ac_Start()==S_OK_);
    MEM32(g_esi+0x4c4)=RING;MEM32(g_esi+0x4c8)=SIZE;
    MEM32(g_esi+0x4cc)=BLOCK;MEM32(g_esi+0x4d0)=4;
    consumed=read_pos=phase;write_block=phase/BLOCK;
    MEM32(g_esi+0x4d4)=read_pos;MEM32(g_esi+0x4d8)=write_block*BLOCK;
    memset(fresh,1,sizeof fresh);
    for(unsigned i=0;i<SIZE;++i){
        uint64_t at=i<phase?i+SIZE:i;
        MEM16(RING+i*4)=sample(at);MEM16(RING+i*4+2)=-sample(at);
    }
    output_frames=0;output_calls=handoffs=0;pause_state=0;
    fake_ns=0;sleeps=0;sleep_hook=NULL;summary_count=0;last_summary[0]=0;
}

/* The producer latches its target and can yield after each direct block
 * write; only completion of the whole job publishes +4D8. */
static void produce_to(unsigned target,uint64_t begun) {
    while(write_block!=target) {
        uint64_t base=begun/SIZE*SIZE+write_block*BLOCK;
        if(base<begun)base+=SIZE;
#ifdef HAVE_WRITE_GENERATIONS
        bioshock_wasapi_mix_begin(g_esi,write_block);
#endif
        for(unsigned j=0;j<BLOCK;++j){
            unsigned i=write_block*BLOCK+j;
            MEM16(RING+i*4)=sample(base+j);MEM16(RING+i*4+2)=-sample(base+j);fresh[i]=1;
        }
#ifdef HAVE_WRITE_GENERATIONS
        bioshock_wasapi_mix_end(g_esi,write_block);
#endif
        write_block=(write_block+1)%4;
    }
    MEM32(g_esi+0x4d8)=write_block*BLOCK;
}
static void produce(void) { produce_to(read_pos/BLOCK,consumed); }

static void run_actor(void) {
    if(fake_ns<resume_at)return;
    assert(!owned);owned=1;
    if(hook_event==0)produce_to(pending_target,pending_begun);
    else if(hook_event==1){object=wait_target;assert(ac_Stop()==S_OK_);}
    else if(hook_event==2){object=wait_target;assert(ac_Reset()==S_OK_);}
    else if(hook_event==3)pause_state=1;
    else if(hook_event==4){object=wait_target;assert(ac_Stop()==S_OK_);assert(ac_Start()==S_OK_);}
    else if(hook_event==5)MEM32(g_esi+0x4c4)+=16;
    else if(hook_event==6)void_com_release(&wait_target->com);
    else if(hook_event==7)pause_state=2;
    else if(hook_event==8)fake_ns+=6000000; /* OS/VM reacquisition overruns its requested sleep. */
    sleep_hook=NULL;
    /* Real void_blocking_end restores the guest register file as well. */
    memset(args,0xab,sizeof args);g_esi=5555;owned=0;
}

static void consume(unsigned turn) {
    object=&r;args[1]=TRANSFER;args[2]=16;
    assert(rc_GetBuffer()==S_OK_ && MEM32(16)==c.data);
    for(unsigned j=0;j<TRANSFER;++j){
        unsigned i=(read_pos+j)%SIZE,pos=turn*TRANSFER+j;
        expected[pos]=sample(consumed+j);was_fresh[pos]=fresh[i];fresh[i]=0;
#ifdef HAVE_FRESHNESS
        int missing=c.checked_frames!=TRANSFER || (j>=c.silence_from && j<c.silence_to);
        if(!was_fresh[pos] && !missing){
            if(last_bad_turn!=turn+1){
                fprintf(stderr,"FAIL stale grant turn=%u read=%u ring_frame=%u output_frame=%u\n",turn+1,read_pos,i,pos);
                last_bad_turn=turn+1;
            }
            ++stale_grants;if(i<BLOCK)++block0_replays;
        }
        assert(collect_stale || was_fresh[pos] || missing); /* Independent generation oracle. */
        is_missing[pos]=missing;
#endif
        MEM16(c.data+j*4)=MEM16(RING+i*4);MEM16(c.data+j*4+2)=MEM16(RING+i*4+2);
    }
    read_pos=(read_pos+TRANSFER)%SIZE;consumed+=TRANSFER;
    MEM32(g_esi+0x4d4)=read_pos;
    args[1]=TRANSFER;args[2]=0;assert(rc_ReleaseBuffer()==S_OK_);
    /* A retained host chunk may not alias the reused guest destination. */
    memset(GPTR(c.data),0x6a,TRANSFER*4);
}

static int scenario(unsigned phase,int late,int tone) {
    periodic=tone;init(phase);
    unsigned stale=0,muted=0,first=0;
    unsigned pending_target=0;uint64_t pending_begun=0;
    for(unsigned t=0;t<120;++t){
        /* Bursts of three feeder copies can run while the independently
         * scheduled DSP producer misses two batches under contention.
         * Its wake may be coalesced; the old oracle refilled every turn. */
        if(late==2 && t==9){pending_target=read_pos/BLOCK;pending_begun=consumed;}
        int delayed=late==2 ? (t>=9 && t<12) :
            late && ((t>=12 && t<18)||(t>=42 && t<49)||(t>=72 && t<80));
        if(!delayed)produce();
        consume(t);
        /* Producer resumes its already-started block while the third chunk
         * releases the VM for output. It keeps its original stop cursor. */
        if(late==2 && t==11)produce_to(pending_target,pending_begun);
    }
    assert(output_frames==120*TRANSFER && output_calls==40 && handoffs==40+(int)sleeps);
    assert(summary_count<=4);
#ifdef HAVE_WAIT_FADE
    /* A run-based closed-form envelope oracle is independent of request and
     * batch boundaries. It uses no unproven ring samples, even if they look
     * periodic, and checks the actual ReleaseBuffer integration bit-exactly. */
    int32_t previous=0;
    for(unsigned begin=0;begin<output_frames;){
        unsigned end=begin+1;while(end<output_frames && is_missing[end]==is_missing[begin])++end;
        int32_t seed=previous;
        for(unsigned i=begin;i<end;++i){
            unsigned j=i-begin;int32_t value;
            if(is_missing[begin])value=j<128?seed*(127-(int32_t)j)/128:0;
            else value=j<128?(seed*(127-(int32_t)j)+(int32_t)expected[i]*(j+1))/128:expected[i];
            assert(output[2*i]==value && output[2*i+1]==-value);previous=value;
        }
        begin=end;
    }
#endif
    for(unsigned i=0;i<output_frames;++i){
        int16_t l=output[2*i],rr=output[2*i+1];
#ifndef HAVE_WAIT_FADE
        if((!l && rr) || (l && (!was_fresh[i] || l!=expected[i] || rr!=-l))){
            if(!stale)first=i;++stale;
        }
#else
        assert(rr==-l);
        if(tone && i)assert(abs((int)l-output[2*i-2])<=7); /* 777/128 rounded. */
#endif
        if(!l)++muted;
        /* After startup and the last delayed producer has recovered for a
         * full lap, valid periodic content must pass unchanged too. */
        if(i>90*TRANSFER && (l!=expected[i] || rr!=-l)){fprintf(stderr,"fresh recovery lost at %u\n",i);abort();}
    }
    if(stale && late==2) {
        /* One delayed producer interval reproduces the device signature:
         * a whole-DSP-block boundary through the third chunk's batch end. */
        assert((first+phase)%BLOCK==0 && (first+stale)%(3*TRANSFER)==0);
        assert(stale>=256 && stale<=704);
    }
    if(stale)fprintf(stderr,"FAIL producer-late phase=%u tone=%d: %u stale frames, first=%u, ring_phase=%u; output still 40 batches\n",phase,tone,stale,first,(first+phase)%BLOCK);
    else printf("PASS phase=%u late=%d periodic=%d muted=%u; fresh recovery; 40 output/VM pairs retained\n",phase,late,tone,muted);
    object=&c;assert(ac_Stop()==S_OK_);
    return stale!=0;
}

static void silent_output(void) {
    assert(output_frames==3*TRANSFER && output_calls==1 && handoffs==1+(int)sleeps);
    for(unsigned i=0;i<output_frames*2;++i)assert(output[i]==0);
    object=&c;assert(ac_Stop()==S_OK_);
}

static void edge_cases(void) {
    periodic=0;init(0);
    /* A request with unresolvable producer metadata remains paced silence. */
    MEM32(g_esi+0x4d8)=1;
    for(unsigned t=0;t<3;++t)consume(t);
    silent_output();
    init(0);
    /* A caller may not reuse a previous transfer's freshness permission. */
    for(unsigned t=0;t<3;++t){
        object=&r;args[1]=TRANSFER;args[2]=0;
        memset(GPTR(c.data),0x51,TRANSFER*4);assert(rc_ReleaseBuffer()==S_OK_);
    }
    silent_output();
    init(0);consume(0);consume(1);
    object=&c;assert(ac_Reset()==S_OK_);assert(ac_Start()==S_OK_);
    for(unsigned t=2;t<5;++t)consume(t);
    silent_output();
    init(0);consume(0);consume(1);
    pause_state=1;consume(2);assert(output_calls==0);
    pause_state=2;for(unsigned t=3;t<6;++t)consume(t);
    silent_output();
    puts("PASS invalid metadata, request ownership, Reset/Start and pause discard; no retained stale PCM");
}

static void prepare_wait(unsigned phase) {
    periodic=0;init(phase);
    for(unsigned t=0;t<9;++t){produce();consume(t);}
    pending_target=read_pos/BLOCK;pending_begun=consumed;
    consume(9);consume(10);
    wait_target=&c;resume_at=fake_ns+500000;hook_event=0;
}

static void wait_cases(void) {
    const unsigned phases[]={0,64,128,256,384,448,448,448};
    const uint64_t delays[]={500000,500000,500000,500000,500000,500000,3750000,4000000};
    for(unsigned test=0;test<sizeof phases/sizeof phases[0];++test){
    prepare_wait(phases[test]);resume_at=fake_ns+delays[test];
    unsigned before=sleeps;uint64_t clock_before=fake_ns;
#ifdef HAVE_WAIT_FADE
    uint64_t missing_before=c.silenced_frames,waits_before=c.waits,time_before=c.wait_ns,timeouts_before=c.timeouts;
#endif
    sleep_hook=run_actor;consume(11);
    if(sleeps!=before+delays[test]/250000){fputs("FAIL producer completed within budget but GetBuffer did not wait\n",stderr);exit(1);}
    assert(fake_ns-clock_before==delays[test] && output_calls==4);
    for(unsigned i=9*TRANSFER;i<12*TRANSFER;++i)assert(output[2*i]==expected[i] && output[2*i+1]==-expected[i]);
#ifdef HAVE_WAIT_FADE
    assert(c.silenced_frames==missing_before && c.waits==waits_before+1 && c.wait_ns==time_before+delays[test] && c.timeouts==timeouts_before);
    assert(strstr(last_summary,"waits=")&&strstr(last_summary,"max_wait_ns=")&&strstr(last_summary,"faded_frames="));
#endif
    unsigned silent_start=output_frames;
    for(unsigned t=0;t<3;++t){object=&r;args[1]=TRANSFER;args[2]=2;assert(rc_ReleaseBuffer()==S_OK_);}
    for(unsigned i=silent_start*2;i<output_frames*2;++i)assert(output[i]==0);
    object=&c;assert(ac_Stop()==S_OK_);
    printf("PASS producer completes phase=%u delay=%llu us: fresh exact PCM, no silence/fade, one output per three chunks\n",phases[test],(unsigned long long)(delays[test]/1000));
    }
    init(0);for(unsigned t=0;t<3;++t)consume(t);
    assert(fake_ns==4000000 && sleeps==16 && output_calls==1);
#ifdef HAVE_WAIT_FADE
    assert(c.waits==1 && c.timeouts==3 && c.wait_ns==4000000 && c.max_wait_ns==4000000);
#endif
    object=&c;assert(ac_Stop()==S_OK_);
    puts("PASS stalled producer: total 4ms budget shared across all three requests");
    init(0);hook_event=8;resume_at=0;sleep_hook=run_actor;
    for(unsigned t=0;t<3;++t)consume(t);
    assert(sleeps==1 && fake_ns==6250000 && output_calls==1);
#ifdef HAVE_WAIT_FADE
    assert(c.waits==1 && c.wait_ns==6250000 && c.max_wait_ns==6250000 && c.timeouts==3);
#endif
    object=&c;assert(ac_Stop()==S_OK_);
    puts("PASS OS/VM overrun is measured (6.25ms) and never followed by more deadline retries");
    for(unsigned event=1;event<=7;++event){
        prepare_wait(448);hook_event=event;resume_at=fake_ns+250000;
        audio_client *heap=NULL;
        if(event==6){
            heap=malloc(sizeof *heap);*heap=c;c.batch=NULL;
            heap->com.refs=1;heap->com.destroy=audio_destroy;r.client=heap;wait_target=heap;
        }
        sleep_hook=run_actor;object=&r;args[1]=TRANSFER;args[2]=16;
        unsigned old_destroyed=destroyed;
        uint32_t result=rc_GetBuffer();
        if(event==3 || event==7){
            assert(result==S_OK_ && MEM32(16)==c.data && c.playing);
            read_pos=(read_pos+TRANSFER)%SIZE;consumed+=TRANSFER;MEM32(g_esi+0x4d4)=read_pos;
            args[1]=TRANSFER;args[2]=0;assert(rc_ReleaseBuffer()==S_OK_ && output_calls==3);
            pause_state=2;for(unsigned t=12;t<24;++t){produce();consume(t);}
            assert(output_calls==7 && c.playing); /* Feeder survives pause, even rapid resume. */
        }else assert(result==0x88890004u && MEM32(16)==0 && output_calls==3);
        if(heap){assert(destroyed==old_destroyed+1);r.client=&c;}
        else assert(c.checked_frames==0 && !c.batch);
#ifdef HAVE_WAIT_FADE
        if(!heap)assert(c.batch_wait_ns==0); /* Cancelled old waits do not charge a new generation. */
#endif
        assert(owned && args[1]==TRANSFER && g_esi==1024);
        object=&c;assert(ac_Stop()==S_OK_);
    }
    puts("PASS Stop/Reset/pause/Stop+Start/geometry/release/rapid pause-resume during wait; pin lifetime and register restoration");
}

static void fade_cases(void) {
#ifdef HAVE_WAIT_FADE
    init(0);int16_t lead[600],a[800],b[800];
    for(unsigned i=0;i<600;i+=2){lead[i]=10000;lead[i+1]=-6000;}
    audio_fade(&c,lead,300,0,0);
    assert(lead[0]==10000/128 && lead[1]==-6000/128 && lead[598]==10000);
    audio_client saved=c;
    for(unsigned trial=0;trial<2;++trial){
        c=saved;int16_t *p=trial?b:a;
        for(unsigned i=0;i<800;i+=2){p[i]=10000;p[i+1]=-6000;}
        for(unsigned i=0;i<20*2;++i)p[i]=trial?-12345:32767;
        audio_fade(&c,p,400,0,20);
        assert(p[0]==10000*127/128 && p[1]==-6000*127/128);
        for(unsigned i=2;i<800;i+=2){assert(abs(p[i]-p[i-2])<=79);assert(abs(p[i+1]-p[i-1])<=47);}
        assert(p[798]==10000 && p[799]==-6000);
        assert(c.faded_frames==128+20+128);
    }
    assert(!memcmp(a,b,sizeof a)); /* No unproven source value influences concealment. */
    c=saved;for(unsigned i=0;i<800;++i)a[i]=32767;
    audio_fade(&c,a,400,0,200);
    for(unsigned i=128*2;i<200*2;++i)assert(a[i]==0);
    object=&c;assert(ac_Stop()==S_OK_);
    puts("PASS 128-frame stereo ramps, short-gap crossfade, zero plateau, poisoned missing PCM ignored");
#endif
}


/* Split jobs expose every VM scheduling point the old atomic model hid. */
static unsigned write_serial;
static void write_one(void) {
#ifdef HAVE_WRITE_GENERATIONS
    bioshock_wasapi_mix_begin(g_esi,write_block);
#endif
    ++write_serial;
    for(unsigned j=0;j<BLOCK;++j){
        unsigned i=write_block*BLOCK+j;
        int16_t v=(int16_t)(1000+write_serial*103+j%97);
        MEM16(RING+i*4)=v;MEM16(RING+i*4+2)=-v;fresh[i]=1;
    }
#ifdef HAVE_WRITE_GENERATIONS
    bioshock_wasapi_mix_end(g_esi,write_block);
#endif
    write_block=(write_block+1)%4;
}
static void publish_job(unsigned target) {
    assert(write_block==target);MEM32(g_esi+0x4d8)=target*BLOCK;
}
static void publication_cases(void) {
    periodic=0;init(0);write_serial=0;
    collect_stale=1;stale_grants=block0_replays=last_bad_turn=0;
    for(unsigned turn=1;turn<=15;++turn){
        consume(turn-1);
        if(turn==4){assert(read_pos==3840);write_one();write_one();assert(write_block==2);}
        if(turn==6){write_one();publish_job(3);}
        if(turn==7){assert(read_pos==2624);write_one();write_one();assert(write_block==1);}
        if(turn==10){write_one();publish_job(2);}
    }
    collect_stale=0;object=&c;assert(ac_Stop()==S_OK_);
    if(stale_grants)fprintf(stderr,"FAIL late-publication total=%u stale grants; block0 repeated=%u frames (lag4096)\n",stale_grants,block0_replays);
    assert(!stale_grants && !block0_replays);
    puts("PASS exact Astra turns 4/6/7/10, distinct writes, no second grant of block 0 at turns 13-14");
    const unsigned phases[]={0,64,128,256,384,448};
    for(unsigned k=0;k<6;++k){
        init(phases[k]);write_serial=0;
        for(unsigned t=0;t<45;++t){
            consume(t);
            /* Late three-block job, one write per turn, then delayed final publication. */
            if(t%9==3){unsigned target=read_pos/BLOCK;
                pending_target=target;
                if(write_block!=target)write_one();
            }
            if((t%9==4 || t%9==5) && write_block!=pending_target)write_one();
            if(t%9==7){while(write_block!=pending_target)write_one();publish_job(pending_target);}
        }
        object=&c;assert(ac_Stop()==S_OK_);
        printf("PASS mid-job yields phase=%u, delayed final commit; distinct PCM never replayed\n",phases[k]);
    }
}


static void randomized_jobs(void) {
    for(unsigned seed=1;seed<=24;++seed){
        init((seed*64)%BLOCK);write_serial=0;
        unsigned rng=seed,active=0,target=0,turn=0;
        for(unsigned step=0;step<600;++step){
            rng=rng*1664525u+1013904223u;
            if(rng%5<3)consume(turn++);
            else {
                if(!active){target=read_pos/BLOCK;active=1;}
                if(write_block!=target)write_one();
                else if(rng&0x100u){publish_job(target);active=0;}
            }
        }
        object=&c;assert(ac_Stop()==S_OK_);
    }
    puts("PASS 24 deterministic schedules x600 actions: independent writes, yields, final publications and feeder laps");
}

static void copy_yield_cases(void) {
#ifdef HAVE_WRITE_GENERATIONS
    init(0);for(unsigned t=0;t<11;++t){produce();consume(t);}
    produce();object=&r;args[1]=TRANSFER;args[2]=16;assert(rc_GetBuffer()==S_OK_);
    unsigned index=read_pos/BLOCK;
    /* The guest CRT can yield during its copy. A direct writer starts before
     * the feeder has advanced its read cursor; no half-written data may escape. */
    bioshock_wasapi_mix_begin(g_esi,index);
    for(unsigned j=0;j<TRANSFER;++j){MEM16(c.data+j*4)=12345;MEM16(c.data+j*4+2)=-12345;}
    read_pos=(read_pos+TRANSFER)%SIZE;consumed+=TRANSFER;MEM32(g_esi+0x4d4)=read_pos;
    uint64_t before=c.silenced_frames;
    args[1]=TRANSFER;args[2]=0;assert(rc_ReleaseBuffer()==S_OK_);
    assert(c.silenced_frames>before && output_calls==4);
    uint64_t retired=c.retired[index];assert(retired==audio_mix.begun[index]);
    bioshock_wasapi_mix_end(g_esi,index);
    assert(audio_mix.done[index]==retired); /* Late completion cannot re-arm this pass. */
    object=&c;assert(ac_Stop()==S_OK_);
    puts("PASS write starts inside guest copy: changed/incomplete generation muted and retired before late completion");
#endif
}

static void identity_cases(void) {
    for(unsigned change=0;change<3;++change){
        init(0);for(unsigned t=0;t<11;++t){produce();consume(t);}
        assert(c.batch_turns==2 && c.batch && c.last_sample[0]);
        unsigned outputs=output_calls;
        if(change==0)MEM32(g_esi+0x4c4)+=16;
        else if(change==1){g_esi=2048;memcpy(GPTR(g_esi+0x4c4),GPTR(1024+0x4c4),24);}
        else{read_pos=(read_pos+64)%SIZE;MEM32(g_esi+0x4d4)=read_pos;}
        object=&r;args[1]=TRANSFER;args[2]=16;assert(rc_GetBuffer()==S_OK_);
        assert(!c.batch && !c.batch_turns && !c.batch_frames);
        assert(!c.last_sample[0] && !c.last_sample[1] && !c.fade_seed[0] && !c.fade_seed[1]);
        assert(c.fade_gap && !c.fade_remaining && output_calls==outputs);
        object=&c;assert(ac_Stop()==S_OK_);g_esi=1024;
    }
    puts("PASS source data/state/read discontinuities drop retained chunks and fade history");
}

static render_client *released_render;
static void destroy_render(void_com_object *obj) {
    render_client *render=(render_client *)obj;
    void_com_release(&render->client->com);free(render);released_render=NULL;
}
static void release_renderer(void) {
    assert(!owned);owned=1;
    void_com_release(&released_render->com);
    sleep_hook=NULL;owned=0;
}
static void renderer_cases(void) {
    prepare_wait(448);
    released_render=malloc(sizeof *released_render);*released_render=r;
    released_render->com.refs=1;released_render->com.destroy=destroy_render;
    void_com_addref(&c.com); /* Renderer owns one client ref; the application keeps another. */
    object=released_render;args[1]=TRANSFER;args[2]=16;sleep_hook=release_renderer;
    unsigned n=destroyed;
    uint32_t result=rc_GetBuffer();
    assert(result==0x88890004u && MEM32(16)==0 && !released_render && destroyed==n+1);
    assert(c.com.refs==1 && c.playing && owned);
    object=&c;assert(ac_Stop()==S_OK_);
    puts("PASS renderer released during unlocked wait with a separate surviving audio-client reference");
}


/* No earlier case may warm the tracker or seed a producer generation. */
static int cold_start(unsigned cadence) {
    periodic=0;init(0);memset(fresh,0,sizeof fresh);
    memset(GPTR(RING),0x6a,SIZE*4); /* Poison unwritten PCM: only real writes may pass. */
#ifdef HAVE_WRITE_GENERATIONS
    assert(!audio_mix.state && !audio_mix.identity && !audio_mix.serial);
#endif
    unsigned first=UINT_MAX;
    for(unsigned t=0;t<12;++t){
        if(t%cadence==0)produce();
        consume(t);
        for(unsigned j=0;j<TRANSFER;++j)
            if(first==UINT_MAX && !is_missing[t*TRANSFER+j])first=t*TRANSFER+j;
    }
    object=&c;assert(ac_Stop()==S_OK_);
    printf("%s cold producer every %u turn(s): first fresh grant=%u frames; bound=%u\n",
           first<=SIZE?"PASS":"FAIL",cadence,first,SIZE);
    if(first>SIZE)return 1;
    assert(first==SIZE); /* The first writable ring block becomes reusable at frame 4096. */
    assert(output_frames==12*TRANSFER && output_calls==4);
    for(unsigned i=0;i<output_frames;++i){
        int32_t value=i<first?0:i<first+128?(int32_t)expected[i]*(i-first+1)/128:expected[i];
        assert(output[i*2]==value && output[i*2+1]==-value);
    }
    puts("PASS cold PCM: poison excluded; one startup ring, 128-frame fade-in, then exact healthy audio");
    return 0;
}

static void binding_quarantine(void) {
#ifdef HAVE_WRITE_GENERATIONS
    periodic=0;init(0);
    /* Both complete and in-flight versions already exist when the feeder binds. */
    bioshock_wasapi_mix_begin(g_esi,1);bioshock_wasapi_mix_end(g_esi,1);
    bioshock_wasapi_mix_begin(g_esi,0);
    assert(audio_freshness(&c,g_esi,TRANSFER)==S_OK_ && !c.fresh_blocks);
    bioshock_wasapi_mix_end(g_esi,0);
    assert(audio_freshness(&c,g_esi,TRANSFER)==S_OK_ && !c.fresh_blocks);
    bioshock_wasapi_mix_begin(g_esi,0);bioshock_wasapi_mix_end(g_esi,0);
    assert(audio_freshness(&c,g_esi,TRANSFER)==S_OK_ && c.fresh_blocks==1);
    audio_request_commit(&c,BLOCK);
    MEM32(g_esi+0x4d4)=BLOCK;
    assert(audio_freshness(&c,g_esi,TRANSFER)==S_OK_ && !c.fresh_blocks);
    object=&c;assert(ac_Stop()==S_OK_);
    puts("PASS pre-binding complete/in-flight writes quarantined, post-binding write preserved and retired on pass");
#endif
}

#ifdef HAVE_RING_REFILL
/* FMOD's mixer job as in 10FFCC44: nothing to do when write block == read block, unless the port says that the ring is empty. */
static unsigned refills;
static void fmod_job(int port) {
    unsigned target=read_pos/BLOCK;
    if(port && bioshock_wasapi_ring_empty(g_esi,target)){
        write_block=target;
        ++refills;produce_to((write_block+1)%4,consumed-consumed%BLOCK); /* the do-while: the whole ring, the read block first */
    }
    produce_to(target,consumed);
}
static unsigned silent_turns(unsigned phase,unsigned away,int port) {
    unsigned silent=0;init(phase);collect_stale=1;refills=0;
    for(unsigned t=0;t<60;++t){
        if(t<20 || t>=20+away)fmod_job(port);
        if(t==20)assert(!refills);                            /* never while the mixer comes in time */
        consume(t);
        if(t>=12)for(unsigned j=0;j<TRANSFER;++j)silent+=is_missing[t*TRANSFER+j];
    }
    collect_stale=0;return silent;
}
static void refill_cases(void) {
    unsigned worst_old=0,worst_new=0,used=0;
    for(unsigned phase=0;phase<BLOCK;phase+=32)for(unsigned away=0;away<=16;++away){
        unsigned stock=silent_turns(phase,away,0),fixed=silent_turns(phase,away,1),lost=away*TRANSFER;
        used+=refills;
        if(away<=2)assert(!stock && !fixed && !refills);
        assert(fixed<=stock);
        /* What nobody mixed in time stays silent; beyond that at most one turn and the rest of its block. */
        assert(fixed<=(lost>SIZE-BLOCK?lost-(SIZE-BLOCK):0)+TRANSFER+BLOCK);
        if(stock>worst_old)worst_old=stock;
        if(fixed>worst_new)worst_new=fixed;
    }
    assert(used);
    /* A full ring whose read block is just being copied (GetBuffer done, +4D4 not advanced) is not an empty one. */
    for(unsigned phase=0;phase<BLOCK;phase+=32){
        init(phase);
        for(unsigned t=0;t<40;++t){
            fmod_job(1);object=&r;args[1]=TRANSFER;args[2]=16;assert(rc_GetBuffer()==S_OK_);
            assert(!bioshock_wasapi_ring_empty(g_esi,read_pos/BLOCK));
            for(unsigned j=0;j<TRANSFER;++j)fresh[(read_pos+j)%SIZE]=0;
            read_pos=(read_pos+TRANSFER)%SIZE;consumed+=TRANSFER;MEM32(g_esi+0x4d4)=read_pos;
            args[1]=TRANSFER;args[2]=0;assert(rc_ReleaseBuffer()==S_OK_);
        }
    }
    printf("PASS empty ring refilled at once: silent frames at most %u, FMOD's own way %u; never while the ring is full\n",worst_new,worst_old);
}
#endif

int main(int argc,char **argv) {
    assert(argc==2);
#ifdef HAVE_RING_REFILL
    if(!strcmp(argv[1],"refill")){refill_cases();return 0;}
#endif
    if(!strcmp(argv[1],"cold-turn"))return cold_start(1);
    if(!strcmp(argv[1],"cold-batch"))return cold_start(3);
    if(!strcmp(argv[1],"publication")){publication_cases();return 0;}
    if(!strcmp(argv[1],"identity")){identity_cases();return 0;}
    if(!strcmp(argv[1],"renderer")){renderer_cases();return 0;}
    int failures=cold_start(1);failures+=cold_start(3);
    if(failures)return 1;
    binding_quarantine();
    /* Check healthy startup independently before randomized/lifecycle traffic. */
    failures+=scenario(0,0,0);
    publication_cases();randomized_jobs();copy_yield_cases();identity_cases();renderer_cases();wait_cases();
#ifdef HAVE_RING_REFILL
    refill_cases();
#endif
    if(!strcmp(argv[1],"wait"))return 0;
    fade_cases();
    for(unsigned phase=0;phase<BLOCK;phase+=64)failures+=scenario(phase,1,0);
    failures+=scenario(0,1,1);
    const unsigned tail_phases[]={0,64,128,256,384,448};
    for(unsigned j=0;j<sizeof tail_phases/sizeof tail_phases[0];++j)
        failures+=scenario(tail_phases[j],2,0);
    if(failures){fprintf(stderr,"FAIL %d production replay scenarios\n",failures);return 1;}
    edge_cases();
    puts("PASS producer-late oracle: no stale PCM, no content-equality filter, batching unchanged");
    return 0;
}
