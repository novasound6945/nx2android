// Execute the production cache lookup, upload decisions, eviction and pool drop.
// The GPU boundary stores one representative byte; this is not a Vulkan device test.
#include "nvn_obj.h"
#include "nvn_hmap.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(...) ((void)0)
#define vk_ev(...) ((void)0)   // the device-lost event log (gfx_vk_core.c vk_ev: evictions, dropped pools), not part of what this harness checks
typedef int pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER 0
#define pthread_mutex_lock(p) ((void)(p))
#define pthread_mutex_unlock(p) ((void)(p))
typedef struct { int depth,stencil,vk; } vkfmt_t;
typedef struct vkimg {
    uint64_t pool,used,pkg_used,pkg_vgen,pkg_stamp,pkg_seen,pkg_hash;
    int64_t off,size; int flags,looked,packaged,pkg_sparse,pkg_released,gpu_w;
    const void *pkg_span,*pkg_mem,*lin_mem;size_t pkg_len,lin_len;
    void *img,*mem,*sub,*full;
    struct vkimg *bc_draw,*as3d; // No compressed-format stand-in or 3D copy in this family fixture.
    unsigned family_formats,family_closed;
    int format,content;
    uint64_t key[8],rt_last,wseq; struct vkimg *ovl[8]; int novl;   // its storage key, last present drawn in + 1, last drawing; the overlap links (alias_link, as in production)
} vkimg_t;
static unsigned written,uploads,created,dropped;
static unsigned char retired[4096];
static uint64_t g_tex_frame;
static const vkfmt_t *vk_fmt(int format) {static vkfmt_t f;f=(vkfmt_t){.vk=format};return &f;}
static vkimg_t *img_new(const tex_t *t,const vkfmt_t *f) {(void)t;vkimg_t *im=calloc(1,sizeof *im);assert(im);im->format=f->vk;im->img=(void*)(uintptr_t)++created;assert(created<sizeof retired);return im;}
static void vk_lrz_forget(vkimg_t *im) {(void)im;}
static void vk_tex_view_drop_all(vkimg_t *im) {(void)im;}
static void nvn_dirty_release(const void *mem,size_t len) {(void)mem;(void)len;}
static void vk_defer_free_image(void *img,void *mem) {(void)mem;unsigned n=(unsigned)(uintptr_t)img;assert(n && n<=created && !retired[n]);retired[n]=1;dropped++;}
static void vk_defer_free_image_sub(void *img,void *sub) {(void)sub;vk_defer_free_image(img,NULL);}
static void vk_defer_free_view(void *view) {(void)view;}
static int vk_sub_open(void) {return 1;}
static int vk_upload_cmd(void) {return 1;}
static void vk_tex_prepare(int cb,vkimg_t *im) {(void)cb;im->content=0;}
static int lin_copy(vkimg_t *im,const tex_t *t,const vkfmt_t *f) {(void)im;(void)t;(void)f;return 0;}
static int packaged_tex(const tex_t *t) {return t->has_pkg_data || t->has_layout || (written&(1u<<(t->serial-1)));}
int nvn_ft_written(const tex_t *t) {(void)t;return 0;}
/* CONTENT KIND */
static int cpu_content_tex(const tex_t *t,const vkfmt_t *f) {(void)t;(void)f;return TEX_CONTENT_NONE;}
static uint64_t dirty_stamp=1;
static uint64_t nvn_dirty_now(void) {return dirty_stamp;}
static uint64_t pkg_hash(const uint8_t *mem,size_t size) {(void)size;return mem[0];}
static void pkg_upload(vkimg_t *im,const tex_t *t,const vkfmt_t *f,int track_writes) {
    (void)f;uploads++;im->content=t->mem[0];
    if (!track_writes) return;
    im->pkg_seen=im->pkg_stamp=nvn_dirty_now();
    im->pkg_hash=pkg_hash(t->mem,t->L.size);im->pkg_mem=t->mem;im->pkg_span=t->mem;im->pkg_len=t->L.size;
}
static int nvn_sparse_since(const void *pool,uint64_t addr,size_t size,uint64_t gen,uint64_t stamp) {(void)pool;(void)addr;(void)size;(void)gen;(void)stamp;return 0;}
static int nvn_dirty_since_span(const void *span,const void *mem,size_t size,uint64_t stamp) {(void)span;(void)mem;(void)size;return stamp<dirty_stamp;}
static void nvn_dirty_protect(const void *mem,size_t size) {(void)mem;(void)size;}
/* CACHE KEYS */
/* ALIAS LINKS */
/* CACHE LIFETIME */
static void hf_apply(vkimg_t *im,const tex_t *t) {(void)im;(void)t;}   // host movie frames: none in this harness
/* LOOKUP */
/* DROP POOL */
static uint8_t storage[4096]={0x83};
static pool_t pool={.mem=storage};
static tex_t base_tex(int format,unsigned serial) {
    return (tex_t){.magic=MAGIC('T','E','X',0),.serial=serial,.pool=&pool,.mem=storage,.L={.size=sizeof storage},
                  .d={.width=8,.height=8,.depth=1,.levels=1,.target=NVN_TEXTURE_TARGET_2D,.format=format}};
}
static void reset(void) {
    vk_tex_drop_pool(&pool);
    for(unsigned i=0;i<g_by_serial.cap;i++)if(g_by_serial.vals[i])img_drop(g_by_serial.vals[i]);
    nvn_hm_clear(&g_by_serial,NULL);assert(!g_img_n && !g_by_key.n);written=0;g_tex_frame=0;
}
static int same(tex_t a,tex_t b) {reset();vkimg_t *x=vk_tex_(&a),*y=vk_tex_(&b);assert(x && y);return x==y;}
static tex_t sized(int format,unsigned serial,unsigned w,unsigned h,int64_t off) {tex_t t=base_tex(format,serial);t.d.width=w;t.d.height=h;t.off=off;return t;}
static vkimg_t *drawn(const tex_t *t) {vkimg_t *im=vk_tex_(t);assert(im);im->rt_last=g_tex_frame+1;im->wseq=++g_wseq;return im;}   // looked up, then drawn into (vk_tex_view_as, the pass's end)
static unsigned img_id(const vkimg_t *im) {return (unsigned)(uintptr_t)im->img;}   // (retired[] by it once the image is freed)
static akey size_key(unsigned w,unsigned h,unsigned levels) {akey k;memset(&k,0,sizeof k);k.pool=1;k.off=64;
    k.d=(nvn_texdesc){.target=NVN_TEXTURE_TARGET_2D,.format=NVN_FORMAT_RGBA16F,.width=w,.height=h,.depth=1,.levels=levels};return k;}
int main(void) {
    const int families[2][4]={{NVN_FORMAT_RGBA8,NVN_FORMAT_RGBA8_SRGB,NVN_FORMAT_RGBX8,NVN_FORMAT_RGBX8_SRGB},
                             {NVN_FORMAT_BGRA8,NVN_FORMAT_BGRA8_SRGB,NVN_FORMAT_BGRX8,NVN_FORMAT_BGRX8_SRGB}};
    for(int family=0;family<2;family++)for(int array=0;array<2;array++)for(int i=0;i<4;i++)for(int j=0;j<4;j++) {
        tex_t a=base_tex(families[family][i],1),b=base_tex(families[family][j],2);
        a.d.target=b.d.target=array?NVN_TEXTURE_TARGET_2D_ARRAY:NVN_TEXTURE_TARGET_2D;assert(same(a,b));
    }
    // Metadata peers keep main's equal-description sharing in both orders.
    for(int family=0;family<2;family++)for(int f=0;f<4;f++)for(int layout=0;layout<2;layout++)for(int order=0;order<2;order++) {
        reset();tex_t plain=base_tex(families[family][f],1),pkg=base_tex(families[family][f],2);
        pkg.has_pkg_data=!layout;pkg.has_layout=layout;
        tex_t *first=order?&plain:&pkg,*second=order?&pkg:&plain;
        vkimg_t *a=vk_tex_(first);assert(a && a->content==(order?0:0x83));
        vkimg_t *b=vk_tex_(second);assert(a==b && a->content==0x83 && g_img_n==1 && g_by_key.n==1);
        a->content=0x45;a->gpu_w=1;assert(vk_tex_(second)->content==0x45);
        b->content=0x7b;assert(vk_tex_(first)->content==0x7b);
        tex_t alternate=base_tex(families[family][(f+1)%4],3);
        assert(vk_tex_(&alternate)!=a); // metadata must not admit a new format
    }
    // All 24 orders: exact peers win even when another family image exists.
    // Cross-format sharing survives only when both plain peers met first.
    for(int family=0;family<2;family++)for(int layout=0;layout<2;layout++)
    for(int i=0;i<4;i++)for(int j=0;j<4;j++)for(int k=0;k<4;k++)for(int l=0;l<4;l++) {
        if(i==j || i==k || i==l || j==k || j==l || k==l)continue;
        reset();tex_t peers[4];vkimg_t *found[4]={0};int order[]={i,j,k,l};
        for(int n=0;n<4;n++){peers[n]=base_tex(families[family][n%2],n+1);if(n>=2){peers[n].has_pkg_data=!layout;peers[n].has_layout=layout;}}
        for(int n=0;n<4;n++) {
            int id=order[n];found[id]=vk_tex_(&peers[id]);assert(found[id]);
            for(int q=0;q<=n;q++)assert(vk_tex_(&peers[order[q]])==found[order[q]]);
        }
        assert(found[0]==found[2] && found[1]==found[3]);
        assert((found[0]==found[1])==(i<2 && j<2));
        assert(g_by_key.n==(i<2 && j<2?1:2) && g_img_n==g_by_key.n);
        found[0]->content=0x29;found[0]->gpu_w=1;assert(vk_tex_(&peers[2])->content==0x29);
        found[1]->content=0x62;found[1]->gpu_w=1;assert(vk_tex_(&peers[3])->content==0x62);
    }
    reset();tex_t a=base_tex(NVN_FORMAT_RGBA8,1),b=base_tex(NVN_FORMAT_RGBA8_SRGB,2);
    vkimg_t *image=vk_tex_(&a);written=1;assert(vk_tex_(&a)==image && image->content==0x83);
    b.d.format=a.d.format;assert(vk_tex_(&b)==image && g_img_n==1);
    // An established family cannot split when metadata peers arrive later.
    reset();b.d.format=NVN_FORMAT_RGBA8_SRGB;image=vk_tex_(&a);assert(vk_tex_(&b)==image);
    tex_t pa=a,pb=b;pa.serial=3;pb.serial=4;pa.has_pkg_data=pb.has_pkg_data=1;
    assert(vk_tex_(&pa)==image && vk_tex_(&pb)==image);
    tex_t x=base_tex(NVN_FORMAT_RGBX8,5);vkimg_t *other=vk_tex_(&x);assert(other!=image);
    x.has_layout=1;assert(vk_tex_(&x)==other && g_img_n==2 && g_by_key.n==2);
    // Every image has one owner: eviction and pool deletion each retire it once.
    unsigned before=dropped;g_tex_frame=61;akey all;memset(&all,0,sizeof all);all.pool=(uint64_t)(uintptr_t)&pool;evict_overlaps(&all,sizeof storage);
    assert(g_img_n==0 && g_by_key.n==0 && dropped==before+2);
    image=vk_tex_(&pa);assert(vk_tex_(&a)==image);assert(vk_tex_(&b)!=image);
    before=dropped;vk_tex_drop_pool(&pool);assert(g_img_n==0 && g_by_key.n==0 && dropped==before+2);
    // An ordinary exact alias refreshes a CPU-dirty packaged image until the GPU writes it.
    reset();tex_t pkg=base_tex(NVN_FORMAT_RGBA8,1),plain=base_tex(NVN_FORMAT_RGBA8,2);
    pkg.has_pkg_data=1;
    vkimg_t *refresh=vk_tex_(&pkg);assert(refresh && refresh->content==0x83);
    storage[0]=0x26;dirty_stamp++;
    assert(vk_tex_(&plain)==refresh && refresh->content==0x26);
    refresh->gpu_w=1;refresh->content=0x55;
    storage[0]=0x63;dirty_stamp++;
    assert(vk_tex_(&plain)==refresh && refresh->content==0x55);
    storage[0]=0x83;
    // A real differing layout remains different even with equal formats.
    b=a;b.serial=2;b.has_layout=1;b.d.pkg_block_h=2;assert(!same(a,b));a.d.pkg_block_h=2;assert(same(a,b));
    a=base_tex(NVN_FORMAT_RGBA8,1);b=base_tex(NVN_FORMAT_RGBA8_SRGB,2);
    for(int mask=1;mask<=3;mask++){a.has_pkg_data=mask&1;b.has_pkg_data=(mask>>1)&1;assert(!same(a,b));}a.has_pkg_data=b.has_pkg_data=0;
    a.d.flags=b.d.flags=NVN_TEXTURE_FLAGS_LINEAR;assert(!same(a,b));a.d.flags=b.d.flags=0;
    b.d.flags=NVN_TEXTURE_FLAGS_IMAGE;assert(!same(a,b));b.d.flags=0;
    b.d.width=16;assert(!same(a,b));b.d.width=8;
    b.d.format=NVN_FORMAT_BGRA8;assert(!same(a,b));b.d.format=NVN_FORMAT_RGBA8_SRGB;
    a.has_layout=b.has_layout=1;assert(!same(a,b));a.has_layout=b.has_layout=0;
    pool.flags=NVN_MEMORY_POOL_FLAGS_VIRTUAL;assert(!same(a,b));pool.flags=0;
    a.mem=b.mem=NULL;assert(!same(a,b));a.mem=b.mem=storage;
    a.pool=b.pool=NULL;assert(!same(a,b));a.pool=b.pool=&pool;
    a.d.samples=b.d.samples=4;assert(!same(a,b));a.d.samples=b.d.samples=0;
    a.d.target=b.d.target=NVN_TEXTURE_TARGET_3D;assert(!same(a,b));
    a.d.target=b.d.target=NVN_TEXTURE_TARGET_CUBEMAP;assert(!same(a,b));
    // What a size variant is: the same storage and description but for the width or height, and the levels that follow from them.
    {akey x=size_key(1920,1080,11),y=size_key(1844,1038,11);assert(rt_size_variant(&x,&y) && rt_size_variant(&y,&x));   // whole chains
     y.d.levels=1;assert(!rt_size_variant(&x,&y));x.d.levels=1;assert(rt_size_variant(&x,&y));                            // one level each
     x.d.levels=9;y=size_key(1000,500,8);assert(rt_size_variant(&x,&y));y.d.levels=9;assert(rt_size_variant(&x,&y));     // two short of the chain (11, 10), a fixed count
     y.d.levels=7;assert(!rt_size_variant(&x,&y));
     x=size_key(1920,1080,1);y=size_key(1920,1080,1);assert(!rt_size_variant(&x,&y));y.d.height=1088;y.d.stride=7680;assert(rt_size_variant(&x,&y));   // the same size; the stride is not compared
     akey z=y;z.pool=2;assert(!rt_size_variant(&x,&z));z=y;z.off=0;assert(!rt_size_variant(&x,&z));z=y;z.family=1;assert(!rt_size_variant(&x,&z));
     z=y;z.d.format=NVN_FORMAT_R32F;assert(!rt_size_variant(&x,&z));z=y;z.d.flags=NVN_TEXTURE_FLAGS_IMAGE;assert(!rt_size_variant(&x,&z));
     z=y;z.d.samples=4;assert(!rt_size_variant(&x,&z));z=y;z.d.samples=1;assert(rt_size_variant(&x,&z));z=y;z.d.depth=2;assert(!rt_size_variant(&x,&z));
     z=y;z.d.pkg_block_h=3;assert(!rt_size_variant(&x,&z));z=y;z.d.target=NVN_TEXTURE_TARGET_2D_ARRAY;assert(!rt_size_variant(&x,&z));
     x.d.target=y.d.target=NVN_TEXTURE_TARGET_1D_ARRAY;assert(!rt_size_variant(&x,&y));}                                      // a 1D array's height is its layers
    // Render targets at several sizes over one storage (Luigi's Mansion 3's dynamic resolution). A size not looked up for DM_VK_RT_VARIANT_KEEP (2) presents goes at the
    // first lookup in a present of another size drawn there, and at a creation over the memory; not the size drawn last, nor one used in this present or the last
    reset();g_rtv_keep=2;uint64_t rtv=g_img_evicted_rtv,ev=g_img_evicted;
    tex_t s1=sized(NVN_FORMAT_RGBA16F,1,1920,1080,0),s2=sized(NVN_FORMAT_RGBA16F,2,1844,1038,0),s3=sized(NVN_FORMAT_RGBA16F,3,1914,1077,0);
    vkimg_t *v1=drawn(&s1);unsigned i1=img_id(v1);
    g_tex_frame=1;vkimg_t *v2=drawn(&s2);unsigned i2=img_id(v2);assert(!retired[i1] && g_img_n==2);    // made over it: s1 was used in the last present
    g_tex_frame=2;assert(vk_tex_(&s2)==v2 && retired[i1] && g_img_n==1);                                 // s2's first lookup: s1 is two presents old and drawn before s2
    assert(g_img_evicted_rtv==rtv+1 && g_img_evicted==ev+1);drawn(&s2);
    g_tex_frame=3;v1=drawn(&s1);i1=img_id(v1);assert(v1 && !retired[i2] && g_img_n==2);                 // the size comes back: made again
    g_tex_frame=4;assert(vk_tex_(&s1)==v1 && retired[i2] && g_img_n==1);
    g_tex_frame=5;assert(drawn(&s1)==v1);vkimg_t *v3=drawn(&s3);unsigned i3=img_id(v3);                 // two sizes in one present, s3 drawn last
    g_tex_frame=8;assert(vk_tex_(&s1)==v1 && !retired[i3] && g_img_n==2);                                // three presents old, but its drawing is the newest there
    drawn(&s1);g_tex_frame=9;assert(vk_tex_(&s1)==v1 && retired[i3] && g_img_n==1);
    v2=drawn(&s2);i2=img_id(v2);
    for(g_tex_frame=10;g_tex_frame<14;g_tex_frame++)assert(drawn(&s1)==v1 && drawn(&s2)==v2);           // both sizes in every present
    for(;g_tex_frame<20;g_tex_frame++)assert(drawn(g_tex_frame%2?&s2:&s1)==(g_tex_frame%2?v2:v1));      // and in alternate presents
    assert(!retired[i2] && g_img_n==2 && g_img_evicted_rtv==rtv+3);
    // Not size variants of s1, drawn once and stale: another format, another offset; and a size never drawn into: they wait for EVICT_KEEP
    tex_t fmt=sized(NVN_FORMAT_R32F,4,1920,1080,0),moved=sized(NVN_FORMAT_RGBA16F,5,1600,900,256),plain_size=sized(NVN_FORMAT_RGBA16F,6,1280,720,0);
    assert(drawn(&s1)==v1);   // (present 20: s1 used in it, s2 in the last, so the never-drawn size made over them takes neither)
    unsigned keep_ids[3]={img_id(drawn(&fmt)),img_id(drawn(&moved)),img_id(vk_tex_(&plain_size))};assert(g_img_n==5);
    for(g_tex_frame=21;g_tex_frame<30;g_tex_frame++)assert(drawn(&s1)==v1);
    assert(retired[i2] && g_img_n==4);for(int q=0;q<3;q++)assert(!retired[keep_ids[q]]);
    // At a creation: the stale sizes go but the one drawn last, which goes at the next lookup of the size drawn after it
    reset();rtv=g_img_evicted_rtv;
    v1=drawn(&s1);i1=img_id(v1);g_tex_frame=1;v2=drawn(&s2);i2=img_id(v2);
    g_tex_frame=5;v3=drawn(&s3);assert(retired[i1] && !retired[i2] && g_img_n==2 && g_img_evicted_rtv==rtv+1);
    g_tex_frame=6;assert(vk_tex_(&s3)==v3 && retired[i2] && g_img_n==1 && g_img_evicted_rtv==rtv+2);
    // A mutable-format family (RGBA8: the key's family bit and backing format) is keyed the same way
    reset();tex_t f1=sized(NVN_FORMAT_RGBA8,1,1920,1080,0),f2=sized(NVN_FORMAT_RGBA8_SRGB,2,1844,1038,0);
    v1=drawn(&f1);i1=img_id(v1);g_tex_frame=1;v2=drawn(&f2);g_tex_frame=2;assert(vk_tex_(&f2)==v2 && retired[i1] && g_img_n==1);
    // DM_VK_RT_VARIANT_KEEP=0: EVICT_KEEP alone
    reset();g_rtv_keep=0;rtv=g_img_evicted_rtv;
    v1=drawn(&s1);g_tex_frame=1;v2=drawn(&s2);g_tex_frame=5;assert(vk_tex_(&s2)==v2);g_tex_frame=6;drawn(&s3);assert(g_img_n==3);
    g_tex_frame=70;tex_t s4=sized(NVN_FORMAT_RGBA16F,7,1880,1058,0);drawn(&s4);assert(g_img_n==1 && g_img_evicted_rtv==rtv);
    g_rtv_keep=-1;
    reset();free(g_by_key.keys);free(g_by_key.vals);free(g_by_serial.keys);free(g_by_serial.vals);
    assert(created==dropped);puts("family pairs, metadata peers, upload visibility, closure, size variants and unique retirement passed");
}
