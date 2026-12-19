/* Standalone host regression test. The Python driver injects the actual
 * private build's SPU event handler with synthetic LV2 endpoints. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <windows.h>

typedef uint32_t u32;
typedef int32_t s32;
typedef uint8_t u8;
typedef void CellSpurs;
static u8 ram[64];
static unsigned cancelled[256], enabled[256];
#define GUEST_PTR(p, T) ((T)(ram + (uintptr_t)(p)))
#define MAX_SPURS_INST 4
#define CELL_OK 0
#define CELL_SPURS_CORE_ERROR_NULL_POINTER (-1)
#define CELL_SPURS_CORE_ERROR_NOMEM (-2)
#define CELL_SPURS_CORE_ERROR_BUSY (-3)
#define CELL_SPURS_CORE_ERROR_INVAL (-4)

static int spurs_guest_range_valid(u32 ea, u32 n) { return (uint64_t)ea + n <= sizeof(ram); }
void sys_event_queue_cancel_by_id(u32 q) { assert(q < 256); ++cancelled[q]; }
void sys_event_queue_uncancel_by_id(u32 q) { assert(q < 256); ++enabled[q]; }
__declspec(thread) int g_spurs_job_mbox_valid;

#define CELL_EINVAL 7
#define CELL_ENOTCONN 8
#define CELL_EBUSY 9
#define PS3_LOG_FIRST(n, cap) ((n)++ < (cap))
#define SPU_PORT_BIND_WAIT_MS 0
typedef struct { uint64_t gpr[32]; } ppu_context;
typedef struct { unsigned count, value; } Channel;
typedef struct {
    u32 spu_group_id, spu_id;
    int image_id;
    u8 ls[0x40000];
    Channel ch_in_mbox, ch_out_mbox;
} spu_context;
typedef void spu_thread_t;
static SRWLOCK s_spu_port_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_spu_port_bound = CONDITION_VARIABLE_INIT;
static unsigned pushes, last_queue;
static uint64_t payload[4];
static int queue_full;
static int sys_event_queue_push_by_id(u32 q, uint64_t src, uint64_t a, uint64_t b, uint64_t c)
{
    ++pushes;
    last_queue = q;
    payload[0] = src;
    payload[1] = a;
    payload[2] = b;
    payload[3] = c;
    return queue_full;
}
static int sys_event_flag_set(ppu_context* arg) { (void)arg; return CELL_OK; }
static const spu_thread_t* spu_find_thread(u32 tid) { (void)tid; return NULL; }
static u32 spu_port_queue_locked(const spu_thread_t* thr, u32 group, u32 port)
{
    (void)thr;
    return group == 5 && port == 1 ? 42 : 0;
}
static u32 spu_channel_read(Channel* ch) { assert(ch->count == 1); ch->count = 0; return ch->value; }
static void spu_channel_write(Channel* ch, u32 v) { assert(!ch->count); ch->count = 1; ch->value = v; }

#include "spurs_under_test.h"

static const u32 primary = 0xABBCCC00, secondary = 0xDD000080;
static DWORD WINAPI check_thread(LPVOID unused)
{
    (void)unused;
    assert(mcla_job_owner == 0);
    mcla_job_owner = secondary;
    assert(mcla_spurs_queue(1, NULL) == 12);
    return 0;
}

int main(void)
{
    CellSpurs* a = (CellSpurs*)(uintptr_t)primary;
    CellSpurs* b = (CellSpurs*)(uintptr_t)secondary;
    u8* p = (u8*)(uintptr_t)4;
    ram[4] = 1;
    assert(cellSpursAttachLv2EventQueue(a, 11, p, 0) == CELL_OK);
    assert(cellSpursAttachLv2EventQueue(b, 12, p, 0) == CELL_OK);
    assert(cellSpursAttachLv2EventQueue(b, 13, p, 0) == CELL_SPURS_CORE_ERROR_BUSY);
    assert(!enabled[13] && !mcla_spurs_queue(1, NULL));
    assert(cellSpursAttachLv2EventQueue(a, 14, p, 1) == CELL_OK && ram[4] == 16);
    assert(cellSpursAttachLv2EventQueue(b, 14, p, 1) == CELL_OK && ram[4] == 16);
    assert(mcla_spurs_queue(16, NULL) == 14);
    ram[4] = 64;
    assert(cellSpursAttachLv2EventQueue(a, 33, p, 0) == CELL_SPURS_CORE_ERROR_INVAL);
    assert(cellSpursAttachLv2EventQueue(a, 33, NULL, 0) == CELL_SPURS_CORE_ERROR_NULL_POINTER);

    static spu_context ctx;
    ctx.spu_id = 7;
    for (int i = 0; i < 4; ++i) ctx.ls[0x1C4 + i] = (u8)(secondary >> (24 - i * 8));
    assert(mcla_spurs_queue(1, ctx.ls) == 12);
    assert(!mcla_spurs_queue(64, ctx.ls));
    mcla_job_owner = primary;
    HANDLE h = CreateThread(NULL, 0, check_thread, NULL, 0, NULL);
    assert(h && WaitForSingleObject(h, 5000) == WAIT_OBJECT_0);
    CloseHandle(h);
    assert(mcla_spurs_queue(1, ctx.ls) == 11);

    g_spurs_job_mbox_valid = 1;
    jc_signal_done(123, 0);
    jc_signal_done(123, -1);
    assert(!g_spurs_job_mbox_valid && pushes == 0);

    /* Real event, synchronous acknowledgement and preserved mailbox payload. */
    spu_channel_write(&ctx.ch_out_mbox, 456);
    assert(spu_deliver_user_event(&ctx, (1u << 24) | 123));
    assert(pushes == 1 && last_queue == 11);
    assert(payload[0] == 0xFFFFFFFF53505501ull && payload[1] == 7);
    assert(payload[2] == ((1ull << 32) | 123) && payload[3] == 456);
    assert(spu_channel_read(&ctx.ch_in_mbox) == CELL_OK);

    /* A task's owner comes from local store. A throw event is not acknowledged. */
    mcla_job_owner = 0;
    spu_channel_write(&ctx.ch_out_mbox, 789);
    assert(spu_deliver_user_event(&ctx, (65u << 24) | 111));
    assert(pushes == 2 && last_queue == 12);
    assert(payload[3] == 789 && !ctx.ch_in_mbox.count);
    queue_full = 1;
    spu_channel_write(&ctx.ch_out_mbox, 123);
    assert(spu_deliver_user_event(&ctx, 1u << 24));
    assert(last_queue == 12 && spu_channel_read(&ctx.ch_in_mbox) == CELL_EBUSY);
    queue_full = 0;

    /* LV2 groups still route by the existing group mechanism. */
    ctx.spu_group_id = 5;
    spu_channel_write(&ctx.ch_out_mbox, 1);
    assert(spu_deliver_user_event(&ctx, 1u << 24));
    assert(last_queue == 42 && spu_channel_read(&ctx.ch_in_mbox) == CELL_OK);

    assert(cellSpursDetachLv2EventQueue(a, 1) == CELL_OK);
    assert(mcla_spurs_queue(1, NULL) == 12);
    mcla_job_owner = primary;
    assert(mcla_spurs_queue(1, ctx.ls) == 0);
    ram[4] = 1;
    assert(cellSpursAttachLv2EventQueue(a, 15, p, 0) == CELL_OK);
    spurs_cancel_attached_queues(primary);
    assert(cancelled[15] == 1 && !cancelled[11] && !cancelled[12] && !cancelled[14]);
    mcla_job_owner = secondary;
    assert(mcla_spurs_queue(1, NULL) == 12);
    spurs_cancel_attached_queues(secondary);
    assert(cancelled[12] == 1 && !cancelled[13] && cancelled[14] == 1);
    assert(!mcla_spurs_queue(1, NULL));
    puts("SPURS event routing tests passed.");
    return 0;
}
