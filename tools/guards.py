"""Make the SPURS guard line the source of truth for both CPU and SPU jobs."""


def adapt_guards(src):
    def patch(start, end, contents):
        nonlocal src
        a = src.index(start)
        b = src.index(end, a)
        src = src[:a] + contents + src[b:]

    # The revision byte is consulted by the job's inlined SPU notification.
    # This application uses revision 2. The worker stays resident while waiting.
    patch('    /* Mirror the count into guest memory.', '    printf("[cellSpurs] JobGuardInitialize', r'''
    memset(vm_base + ea, 0, 128);
    vm_write32(ea + 4, notify_count);
    vm_write64(ea + 8, jc_ea);
    vm_write32(ea + 16, request_spu_count);
    vm_write32(ea + 32, auto_reset);
    vm_write32(ea, notify_count);

''')
    patch('    /* Count notifications as CREDITS', '/* Tell the application a lap', r'''
    spu_lockline_lock();
    u32 left = vm_read32(ea);
    if (left > 0) {
        ef_w32(ea, left - 1);
        if (spu_coh_is_reserved(ea)) spu_coh_notify_write(ea);
    }
    spu_lockline_unlock();
    return left ? CELL_OK : (s32)0x80410a0f;
}

s32 cellSpursJobGuardReset(u64 guard_ea)
{
    u32 ea = (u32)guard_ea;
    if (jg_find(ea) < 0) return CELL_SPURS_TASK_ERROR_INVAL;
    vm_write32(ea, vm_read32(ea + 4));
    return CELL_OK;
}

/* SPU-origin notifications are lock-line DMA writes, not PPU calls. The
 * workers are allowed to remain idle on a guard for the entire load screen. */
static int jg_wait(u32 ea, int slot)
{
    if (jg_find(ea) < 0) {
        fprintf(stderr,"[SPURS] Unknown guard at %08x (chain %08x)\n",ea,s_jobchains[slot].jc_ea);
        return 0;
    }
    const int trace=ps3_env_once("MCLA_CHAIN_TRACE")!=NULL;
    ULONGLONG deadline=trace ? GetTickCount64()+500 : 0;
    while (s_jobchains[slot].running) {
        if (*(volatile u32*)(vm_base + ea) == 0) {
            spu_lockline_lock();
            if (vm_read32(ea) == 0) {
                if (vm_read32(ea + 32)) {
                    ef_w32(ea, vm_read32(ea + 4));
                    if (spu_coh_is_reserved(ea)) spu_coh_notify_write(ea);
                }
                spu_lockline_unlock();
                return 1;
            }
            spu_lockline_unlock();
        }
        if (trace && GetTickCount64()>=deadline) {
            fprintf(stderr,"[chain] slot=%d guard=%08x remaining=%u\n",slot,ea,vm_read32(ea));
            deadline=GetTickCount64()+2000;
        }
        WaitForSingleObject(guard_notify[guard_index].event,16);
    }
    return 0;
}

''')
    # Job-chain headers are also DMA inputs for SPU-side scheduling. The
    # SPURS task-set workloads own low IDs, and these long-lived chains
    # occupy the remaining IDs from the top of the 16-bit signal mask.
    anchor = 's_jobchains[i].jc_ea     = jc_ea;'
    if src.count(anchor) != 1:
        raise RuntimeError('Missing chain registration')
    src = src.replace(anchor, anchor + r'''
            if (i >= 16) return (s32)0x80410a01;
            memset(vm_base + jc_ea, 0, 128);
            vm_write64(jc_ea, entry_ea);
            vm_write8(jc_ea + 45, 2);
            vm_write16(jc_ea + 112, max_grab);
            vm_write16(jc_ea + 114, size_desc);
            vm_write32(jc_ea + 116, 15 - i);
            vm_write64(jc_ea + 120, owner);
            ''')
    return src.replace('!jg_wait(g_ea)', '!jg_wait(g_ea, slot)')
