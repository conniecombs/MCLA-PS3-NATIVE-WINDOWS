#pragma once
// The PS3 stores a signed 11/11/10 normal in a single word. Keep the
// negative endpoints below -1, matching the reference's signed division.
// Only the compact stream passes ATTR2 to Vulkan as a raw unsigned word.
static inline int mcla_normal_input(char* shader,size_t capacity)
{
    static const char old[]="v[2]=input.a2;";
    static const char code[]=
        "uint packedN=input.a2;\n"
        "    v[2]=float4(float(asint(packedN<<21)>>21)/1023.0,"
        "float(asint(packedN<<10)>>21)/1023.0,"
        "float(asint(packedN)>>22)/511.0,1.0);";
    char* decl=strstr(shader,"float4 a2:ATTR2;");
    char* src=strstr(shader,old);
    if (!decl || !src || decl>=src ||
        strlen(shader)+1+sizeof(code)-sizeof(old)>capacity) return 0;
    memcpy(decl,"uint  ",6);
    memmove(src+sizeof(code)-1,src+sizeof(old)-1,strlen(src+sizeof(old)-1)+1);
    memcpy(src,code,sizeof(code)-1);
    return 1;
}
