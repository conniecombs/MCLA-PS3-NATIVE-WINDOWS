// Headless test evidence. A frame is never saved unless MCLA_CAPTURE is set.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <filesystem>

extern "C" void mcla_capture(const unsigned char* rgba, uint32_t w, uint32_t h, uint32_t frame) {
    static unsigned written = 0;
    auto path = getenv("MCLA_CAPTURE");
    if (!path || !*path || !rgba || !w || !h || w>7680 || h>4320) return;
    const auto cap = getenv("MCLA_CAPTURE_LIMIT");
    if (written >= (cap ? strtoul(cap, nullptr, 10) : 12u)) return;
    const uint32_t n = w*h;
    uint64_t signature = 14695981039346656037ull;
    uint32_t lit = 0, changed = 0;
    std::vector<uint32_t> bgra(n);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t color = (rgba[0]<<16) | (rgba[1]<<8) | rgba[2];
        bgra[i] = 0xff000000u|color;
        if (color & 0xf8f8f8) ++lit;
        if (bgra[i] != bgra[0]) ++changed;
        signature = (signature ^ color) * 1099511628211ull;
        rgba += 4;
    }
    fprintf(stderr,"[capture] frame=%u hash=%016llx lit=%u different=%u pixels=%u\n",
            frame,signature,lit,changed,n);
    static uint64_t previous = 0;
    if (written && signature == previous) return;
    previous = signature;
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof file + sizeof info;
    file.bfSize = file.bfOffBits + n*4;
    info.biSize = sizeof info;
    info.biWidth = LONG(w);
    info.biHeight = -LONG(h);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biSizeImage = n*4;
    char name[56];
    snprintf(name,sizeof name,"frame_%06u.bmp",frame);
    FILE *fp = _wfopen((std::filesystem::path(path)/name).c_str(),L"wb");
    if (!fp) { fprintf(stderr, "[capture] could not write %s\n",name); return; }
    fwrite(&file, sizeof file,1,fp);
    fwrite(&info, sizeof info,1,fp);
    fwrite(bgra.data(),4,n,fp);
    fclose(fp);
    ++written;
}
