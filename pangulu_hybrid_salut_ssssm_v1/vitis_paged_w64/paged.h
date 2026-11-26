#pragma once
#include <stddef.h>
#include <stdint.h>
enum { W=64, M=192, E=2016, DIM=2048, COL=512, PTR_CAP=14883936, LANE_CAP=37468955 };
typedef uint32_t uword;
typedef struct {
    uword n, nb, nm, nt, ne, np, nk, nl;
    uword (*desc)[16], (*task)[10], *sp, *si, *ptr, *pack;
    uint64_t *lane[4];
} Image;
typedef struct {
    uword nt, nm, ne, ids[M], desc[M][16], field[9][W], sp[W+1], si[E];
} Window;
typedef int (*Reader)(void *,void *,size_t);
typedef void *(*Allocator)(size_t);
int load_image(Image *, Reader, void *, Allocator);
int make_window(Window *,const Image *,uword);
