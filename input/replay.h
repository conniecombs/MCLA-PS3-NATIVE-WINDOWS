#pragma once
#include "pad_api.h"
#include <cstdio>
#include <cstdint>
#include <cstring>

extern "C" uint32_t cellGcm_flip_request_count(void);

namespace mcla::input {
// Deterministic analog input for offscreen integration tests. Reload once
// per guest flip so a test can replace the plan during long driving runs.
// Format: inclusive start, exclusive end, button mask, LX LY RX RY.
// The last matching line wins. No external input in a visible game.
inline void replay(MclaPad& pad) {
    static wchar_t path[32768];
    static const DWORD size=GetEnvironmentVariableW(L"MCLA_REPLAY",path,32768);
    if (!size || size>=32768) return;
    static uint32_t last=UINT32_MAX;
    static MclaPad sample{};
    uint32_t frame=cellGcm_flip_request_count();
    if (frame==last) { pad=sample; return; }
    last=frame;
    sample=pad;
    HANDLE f=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (f==INVALID_HANDLE_VALUE) return;
    char data[32769];
    DWORD bytes=0;
    bool ok=ReadFile(f,data,sizeof(data)-1,&bytes,nullptr)!=0;
    CloseHandle(f);
    if (!ok || !bytes) return;
    data[bytes]=0;
    for (char *p=data; p && *p;) {
        char *next=strchr(p,'\n');
        if (next) *next++=0;
        unsigned begin,end,x,y,u,v;
        int mask;
        if (sscanf_s(p,"%u %u %i %u %u %u %u",&begin,&end,&mask,&x,&y,&u,&v)==7 &&
            frame>=begin && frame<end && unsigned(mask)<=65535 && (x|y|u|v)<256) {
            sample={uint16_t(mask),uint8_t(x),uint8_t(y),uint8_t(u),uint8_t(v),0,0,1};
        }
        p=next;
    }
    pad=sample;
}
}
