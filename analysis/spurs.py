"""Create private source variants for MCLA's SPURS event queues.

Apply both transforms to the pinned SDK. A chain completing a job does not
produce an SPU printf request. Only actual interrupt mailbox events should
reach the title's printf servers.
"""
from __future__ import annotations


# Each CellSpurs instance owns a separate port namespace. Protect registration,
# lookup, detach and finalization with the same lock. A job has its owner in
# thread-local storage while an independently dispatched task has it in LS.
PORTS = r"""
extern void sys_event_queue_cancel_by_id(uint32_t);
extern void sys_event_queue_uncancel_by_id(uint32_t);

typedef struct {
    u32 owner;
    u32 queue[64];
} MclaPorts;

static MclaPorts mcla_ports[MAX_SPURS_INST];
static SRWLOCK mcla_ports_lock = SRWLOCK_INIT;
static __declspec(thread) u32 mcla_job_owner;

/* Caller holds the port lock. */
static MclaPorts* mcla_find_owner(u32 owner, int create)
{
    MclaPorts* empty = NULL;
    for (int i = 0; i < MAX_SPURS_INST; ++i) {
        if (mcla_ports[i].owner == owner) return &mcla_ports[i];
        if (!mcla_ports[i].owner) empty = &mcla_ports[i];
    }
    if (!create || !empty) return NULL;
    empty->owner = owner;
    return empty;
}

static int mcla_queue_bound(u32 queue)
{
    for (int i = 0; i < MAX_SPURS_INST; ++i)
        for (unsigned p = 0; p < 64; ++p)
            if (mcla_ports[i].queue[p] == queue) return 1;
    return 0;
}

static void spurs_cancel_attached_queues(u32 owner)
{
    AcquireSRWLockExclusive(&mcla_ports_lock);
    for (int i = 0; i < MAX_SPURS_INST; ++i) {
        MclaPorts* row = &mcla_ports[i];
        if (owner && row->owner != owner) continue;
        for (unsigned p = 0; p < 64; ++p) {
            u32 queue = row->queue[p];
            row->queue[p] = 0;
            if (queue && !mcla_queue_bound(queue))
                sys_event_queue_cancel_by_id(queue);
        }
        row->owner = 0;
    }
    ReleaseSRWLockExclusive(&mcla_ports_lock);
}

uint32_t mcla_spurs_queue(uint32_t port, const uint8_t* ls)
{
    if (port >= 64) return 0;
    u32 owner = mcla_job_owner;
    if (!owner && ls) {
        /* The SPURS kernel context holds a big-endian EA at LS + 0x1C0. */
        for (unsigned i = 0x1C4; i < 0x1C8; ++i)
            owner = (owner << 8) | ls[i];
    }
    u32 queue = 0;
    AcquireSRWLockShared(&mcla_ports_lock);
    for (int i = 0; i < MAX_SPURS_INST; ++i) {
        if (owner && owner != mcla_ports[i].owner) continue;
        u32 candidate = mcla_ports[i].queue[port];
        if (!candidate) continue;
        /* A context without an owner can only use an unambiguous binding. */
        if (queue && queue != candidate) {
            queue = 0;
            break;
        }
        queue = candidate;
    }
    ReleaseSRWLockShared(&mcla_ports_lock);
    return queue;
}

s32 cellSpursAttachLv2EventQueue(CellSpurs* spurs, u32 queue, u8* port, s32 dynamic)
{
    if (!spurs || !port) return CELL_SPURS_CORE_ERROR_NULL_POINTER;
    const u32 owner = (u32)(uintptr_t)spurs;
    if (!queue || !spurs_guest_range_valid((u32)(uintptr_t)port, 1))
        return CELL_SPURS_CORE_ERROR_INVAL;
    u8* guest = GUEST_PTR(port, u8*);
    unsigned p = dynamic ? 64 : *guest;
    if (!dynamic && p >= 64) return CELL_SPURS_CORE_ERROR_INVAL;
    AcquireSRWLockExclusive(&mcla_ports_lock);
    MclaPorts* row = mcla_find_owner(owner, 1);
    if (!row) {
        ReleaseSRWLockExclusive(&mcla_ports_lock);
        return CELL_SPURS_CORE_ERROR_NOMEM;
    }
    if (dynamic) {
        for (unsigned n = 0; n < 64; ++n) {
            unsigned choice = (n + 16) % 64;
            if (!row->queue[choice]) {
                p = choice;
                break;
            }
        }
    }
    if (p >= 64 || row->queue[p]) {
        ReleaseSRWLockExclusive(&mcla_ports_lock);
        return CELL_SPURS_CORE_ERROR_BUSY;
    }
    sys_event_queue_uncancel_by_id(queue);
    row->queue[p] = queue;
    if (dynamic) *guest = (u8)p;
    ReleaseSRWLockExclusive(&mcla_ports_lock);
    printf("[cellSpurs] AttachLv2EventQueue(queue=%u) port=%u owner=0x%08X\n", queue, p, owner);
    return CELL_OK;
}

s32 cellSpursDetachLv2EventQueue(CellSpurs* spurs, u8 port)
{
    if (!spurs) return CELL_SPURS_CORE_ERROR_NULL_POINTER;
    if (port >= 64) return CELL_SPURS_CORE_ERROR_INVAL;
    AcquireSRWLockExclusive(&mcla_ports_lock);
    MclaPorts* row = mcla_find_owner((u32)(uintptr_t)spurs, 0);
    if (row) row->queue[port] = 0;
    ReleaseSRWLockExclusive(&mcla_ports_lock);
    return CELL_OK;
}

"""


COMPLETION = r"""
extern __declspec(thread) int g_spurs_job_mbox_valid;

static void jc_signal_done(u32 chain, int index)
{
    /* No invented completion events on SPU printf queues. Actual user events
       are pushed by spu_deliver_user_event at the interrupt mailbox write. */
    (void)chain;
    (void)index;
    g_spurs_job_mbox_valid = 0;
}

"""


def replace(source: str, old: str, new: str, expected: int = 1) -> str:
    if source.count(old) != expected:
        raise ValueError(f"Unexpected SDK revision at {old!r}")
    return source.replace(old, new)


def region(source: str, start: str, end: str, body: str) -> str:
    if source.count(start) != 1 or source.count(end) != 1:
        raise ValueError(f"Missing or duplicated SDK region starting at {start!r}")
    lo = source.index(start)
    hi = source.index(end, lo)
    return source[:lo] + body + source[hi:]


def adapt_spurs(source: str) -> str:
    """Adapt libs/spurs/cellSpurs.c for two independent SPURS printf servers."""
    source = region(source, "/* The lv2 event queues", "/* Validate guest backing", PORTS)
    source = region(source, "/* Tell the application a lap", "/* Where a walk stopped", COMPLETION)
    source = replace(source, "    u32 jc_ea;", "    u32 owner;\n    u32 jc_ea;")
    source = replace(source, "jc_register(u32 jc_ea,", "jc_register(u32 owner, u32 jc_ea,")
    source = replace(source, "jc_register((u32)jc_ea,", "jc_register((u32)spurs_ea, (u32)jc_ea,", 2)
    source = replace(source, "s_jobchains[i].jc_ea     = jc_ea;",
                     "s_jobchains[i].owner = owner;\n            s_jobchains[i].jc_ea = jc_ea;")
    return replace(source, "        jc_execute(slot);",
                   "        u32 previous_owner = mcla_job_owner;\n"
                   "        mcla_job_owner = s_jobchains[slot].owner;\n"
                   "        jc_execute(slot);\n"
                   "        mcla_job_owner = previous_owner;")


def adapt_lv2(source: str) -> str:
    """Adapt runtime/syscalls/lv2_register.c to identify the sending task."""
    source = replace(source, "extern uint32_t spurs_port_queue(uint32_t port);",
                     "extern uint32_t mcla_spurs_queue(uint32_t, const uint8_t*);")
    source = replace(source, "spurs_port_queue(code & 63)", "mcla_spurs_queue(code & 63, spu->ls)")
    return replace(source, "spurs_port_queue(port)", "mcla_spurs_queue(port, spu->ls)")
