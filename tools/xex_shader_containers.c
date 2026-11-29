// android-port (tester vc12): finds the D3D shader containers embedded in an executable image (the decrypted,
// decompressed XEX image, e.g. out/default_image.bin) and writes each one as {vs,ps}_<xxh3>.bin, named as Renut
// hashes them (shader_library.cpp HashShaderContainer), for a second shader cache (xex_shader_cache.sh). MK9 keeps its
// intro movies' YUV->RGB shaders and other built-ins there, not in a game package. Prints offset, kind, hash, sizes.
// Build: clang -O2 -I app/thirdparty/reblue-XenosRecomp/thirdparty/xxHash tools/xex_shader_containers.c
// Run:   a.out <image.bin> [<output dir>]   (output is game-derived: keep it private, never commit it)
#define XXH_INLINE_ALL
#include "xxhash.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned be(const unsigned char*p){return (p[0]<<24)|(p[1]<<16)|(p[2]<<8)|p[3];}
int main(int c,char**v){FILE*f=fopen(v[1],"rb");fseek(f,0,2);long n=ftell(f);fseek(f,0,0);unsigned char*b=malloc(n);fread(b,1,n,f);
 int found=0; for(long i=0;i+0x24<n;i+=4){unsigned fl=be(b+i); if((fl&0xFFFFFF00u)!=0x102A1100u)continue; unsigned vs=be(b+i+4),ps=be(b+i+8);
  if(vs<0x24||vs>0x10000||ps==0||ps>0x100000||i+vs+ps>n)continue; unsigned long long h=XXH3_64bits(b+i,vs+ps); found++;
  printf("%08lx %s %016llx v%u p%u\n",i,(fl&1)?"vs":"ps",h,vs,ps);
  if(c>2){char nm[256];sprintf(nm,"%s/%s_%016llx.bin",v[2],(fl&1)?"vs":"ps",h);FILE*o=fopen(nm,"wb");fwrite(b+i,1,vs+ps,o);fclose(o);} }
 fprintf(stderr,"%d containers\n",found);}
