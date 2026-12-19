"""Wire inlined SPU notification stores to the persistent chain consumer."""
WAKE = r'''
#include "ps3emu/ps3_env_once.h"
typedef struct mcla_notify {
    HANDLE event;
    spu_coh_watch watch;
    uint32_t active;
    uint32_t field;
    uint16_t mask;
    int guard;
} mcla_notify;

static mcla_notify chain_notify[MAX_JOBCHAINS];
static mcla_notify guard_notify[MAX_JOBGUARDS];

static void mcla_pulse(void *opaque)
{
    /* The lock-line lock also serializes arming with this callback. All
     * chains of one owner share a line. Only a sleeping consumer whose
     * bit is set needs a kernel wake. The bit itself remains the source
     * of truth when the consumer is already processing descriptors. */
    mcla_notify *n=(mcla_notify*)opaque;
    if (n->guard || (n->mask && (ef_r16(n->field) & n->mask))) {
        n->mask=0;
        SetEvent(n->event);
    }
}

static int mcla_subscribe(mcla_notify *n, uint32_t ea, int guard)
{
    if (!n->event) {
        n->event = CreateEventW(NULL,FALSE,FALSE,NULL);
        if (!n->event) return 0;
    }
    spu_lockline_lock();
    if (n->active) spu_coh_watch_remove(&n->watch);
    n->guard=guard;
    spu_coh_watch_add(&n->watch,ea,mcla_pulse,n);
    n->active=1;
    spu_lockline_unlock();
    return 1;
}

/* An END in a guarded stream is the producer's current high water mark.
 * An inlined SPU Run updates bit (15-wid) in the shared SPURS request line.
 * Recheck both the word and command under the reservation lock. If another
 * producer advanced the list during the previous job, observe its bit now. */
static int mcla_resume_chain(int slot, uint32_t pc, uint64_t previous)
{
    mcla_notify *n=chain_notify+slot;
    if (!n->active) return 0;
    const uint32_t chain=s_jobchains[slot].jc_ea;
    const uint32_t base=s_jobchains[slot].owner;
    const uint32_t wid=vm_read32(chain+116);
    const uint32_t field=base + wkl_signal_off(wid);
    const uint16_t mask=wkl_signal_bit(wid);
    const int trace=ps3_env_once("MCLA_CHAIN_TRACE")!=NULL;
    ULONGLONG deadline=trace ? GetTickCount64()+500 : 0;
    unsigned signals=0;
    while (s_jobchains[slot].running) {
        spu_lockline_lock();
        uint16_t pending=ef_r16(field);
        uint64_t command=vm_read64(pc);
        int advanced=command!=previous;
        n->field=field;
        n->mask=mask;
        if (pending & mask) {
            ++signals;
            if (advanced) n->mask=0;
            ef_w16(field,(uint16_t)(pending & ~mask));
            ef_line_end(field);
            if (advanced) return 1;
        } else {
            spu_lockline_unlock();
        }
        if (trace && GetTickCount64()>=deadline) {
            fprintf(stderr,"[chain] slot=%d END pc=%08x now=%016llx field=%08x bits=%04x mask=%04x signals=%u\n",
                    slot,pc,(unsigned long long)command,field,pending,mask,signals);
            deadline=GetTickCount64()+2000;
        }
        WaitForSingleObject(n->event,16);
    }
    return 0;
}

'''


def integrate(src):
    from workers import one
    marker='static int jg_find('
    src=one(src,marker,WAKE+marker)
    marker='    s_jobguards[i].ea         = ea;'
    src=one(src,marker,r'''
    int slot=0;
    while (slot<MAX_JOBCHAINS && s_jobchains[slot].jc_ea!=(u32)jc_ea) ++slot;
    if (slot==MAX_JOBCHAINS) return (s32)0x80410a02;
    if (!mcla_subscribe(&guard_notify[i],ea,1) ||
        !mcla_subscribe(&chain_notify[slot],s_jobchains[slot].owner,0)) return (s32)0x80410a01;
''' +marker)
    src=one(src,'    if (jg_find(ea) < 0) {','    int guard_index=jg_find(ea);\n    if (guard_index < 0) {')
    marker='                if (jobs) jc_signal_done(jc_ea, jobs - 1);'
    src=one(src,marker,'                if (mcla_resume_chain(slot,pc,cmd)) { idle=0; continue; }\n'+marker)
    return src
