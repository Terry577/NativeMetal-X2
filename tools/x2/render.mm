// SPDX-License-Identifier: MIT
// The native executable never calls default-device discovery. Compile the reference separately.
#include "device.hpp"
#include <mach-o/dyld.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <vector>
#include <string>
#include <unistd.h>
#include <sys/resource.h>

using Texture = id<MTLTexture>;
using Pipeline = id<MTLRenderPipelineState>;
using Buffer = id<MTLCommandBuffer>;
using Color = std::array<float,4>;
using Geometry = std::array<float,6>;
static const Geometry full = {-1,1, 3,1, -1,-3};

[[noreturn]] static void fail(const char *what, NSError *err=nil) {
    fprintf(stderr,"FAIL %s %s\n",what,err.description.UTF8String ?: "");
    exit(1);
}
static unsigned number(const char *s, unsigned lo, unsigned hi) {
    unsigned result=0;
    const char *end=s+strlen(s);
    auto parsed=std::from_chars(s,end,result);
    if (parsed.ec!=std::errc() || parsed.ptr!=end || result<lo || result>hi) fail("invalid dimension/frame count");
    return result;
}
static void auditImages() {
    unsigned turnip=0, native=0, software=0, translation=0;
    for (uint32_t i=0; i<_dyld_image_count(); ++i) {
        const char *file=_dyld_get_image_name(i);
        if (!file) continue;
        turnip += strstr(file, "/SurfaceNative_") &&
                  std::string_view(file).ends_with(".bundle/Contents/Frameworks/libvulkan_freedreno.dylib");
        software += strcasestr(file,"libvulkan_lvp") || strcasestr(file,"swiftshader") ||
                    strcasestr(file,"libvulkan_virtio") || strcasestr(file,"lavapipe");
        translation += strcasestr(file,"metal2vulkan") || strcasestr(file,"libvulkan") ||
                       strcasestr(file,"/SurfaceNative_") || strcasestr(file,"/XnuCpuMetal.");
        native += std::string_view(file).ends_with("/NativeMetalX285.bundle/Contents/MacOS/NativeMetalX285");
    }
#ifdef X2_TURNIP_REFERENCE
    if (native || software || turnip!=1) fail("cannot verify Turnip identity in reference process");
#else
    if (native!=1 || turnip || software || translation) fail("unexpected native process image set");
#endif
    fprintf(stderr,"pid=%d native_images=%u turnip_images=%u software_icd_images=%u translation_images=%u\n",
            getpid(),native,turnip,software,translation);
}

static Texture texture(id<MTLDevice> dev, MTLPixelFormat fmt, unsigned w, unsigned h) {
    auto td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:w height:h mipmapped:NO];
    td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
    td.storageMode=MTLStorageModeShared;
    auto t=[dev newTextureWithDescriptor:td];
    if (!t || t.pixelFormat!=fmt || t.width!=w || t.height!=h) fail("texture");
    return t;
}
static Pipeline pipeline(id<MTLDevice> dev, id<MTLLibrary> lib, MTLPixelFormat fmt, NSString *name, bool blend=false) {
    auto pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:@"x2_vertex"];
    pd.fragmentFunction=[lib newFunctionWithName:name];
    if (!pd.vertexFunction || !pd.fragmentFunction) fail(name.UTF8String);
    pd.colorAttachments[0].pixelFormat=fmt;
    if ([name isEqual:@"x2_hole"]) pd.colorAttachments[1].pixelFormat=fmt;
    if (blend) {
        auto c=pd.colorAttachments[0];
        c.blendingEnabled=YES;
        c.sourceRGBBlendFactor=MTLBlendFactorSourceAlpha;
        c.destinationRGBBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
        c.sourceAlphaBlendFactor=MTLBlendFactorOne;
        c.destinationAlphaBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
    }
    NSError *err=nil;
    auto p=[dev newRenderPipelineStateWithDescriptor:pd error:&err];
    if (!p || err) fail(name.UTF8String,err);
    return p;
}
static id<MTLRenderCommandEncoder> beginPass(Buffer cb, Texture target, bool hole=false) {
    auto rp=[MTLRenderPassDescriptor renderPassDescriptor];
    auto color=rp.colorAttachments[hole?1:0];
    color.texture=target;
    color.loadAction=MTLLoadActionDontCare;
    color.storeAction=MTLStoreActionStore;
    auto enc=[cb renderCommandEncoderWithDescriptor:rp];
    if (!enc) fail("render encoder",cb.error);
    [enc setViewport:(MTLViewport){0,0,double(target.width),double(target.height),0,1}];
    return enc;
}
static void draw(id<MTLRenderCommandEncoder> e, Pipeline p, const Geometry &g, const Color &c) {
    [e setRenderPipelineState:p];
    [e setVertexBytes:g.data() length:sizeof(g) atIndex:0];
    [e setFragmentBytes:c.data() length:sizeof(c) atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
}
static void sample(Buffer cb, Texture a, Texture b, Pipeline p, id<MTLSamplerState> sampler) {
    auto e=beginPass(cb,b);
    [e setRenderPipelineState:p];
    [e setVertexBytes:full.data() length:sizeof(full) atIndex:0];
    [e setFragmentTexture:a atIndex:0];
    [e setFragmentSamplerState:sampler atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
}
static void submit(Buffer cb) {
    if (!cb || cb.error) fail("before submit",cb.error);
    [cb commit];
}
static void waitFor(Buffer cb) {
    [cb waitUntilCompleted];
    if (cb.status!=MTLCommandBufferStatusCompleted || cb.error) fail("command buffer",cb.error);
}

int main(int argc, char **argv) {
  @autoreleasepool {
    alarm(90); // Also bound driver startup and first compilation in a standalone process.
    if (argc!=8) fail("usage: MODE WIDTH HEIGHT FRAMES SCENE bgra|rgba immediate|delayed");
    const unsigned w=number(argv[2],32,2880),h=number(argv[3],32,1920),frames=number(argv[4],1,1000);
    const std::string scene(argv[5]), format(argv[6]), timing(argv[7]);
    const bool bgra=format=="bgra", split=scene=="split", dual=split || scene=="same", delay=timing=="delayed";
    if (w%2 || h%2 || (!bgra && format!="rgba") || (!delay && timing!="immediate") ||
        !(dual || scene=="triangle" || scene=="texture" || scene=="blend" || scene=="hole")) fail("arguments");
    const auto fmt=bgra ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm;
#ifdef X2_TURNIP_REFERENCE
    constexpr bool host=false;
    if (strcmp(argv[1],"--turnip") || getenv("DYLD_INSERT_LIBRARIES") || getenv("SURFACE_ROUTE_CPU") ||
        getenv("XNU_CPU_METAL_DRIVER") || getenv("VK_DRIVER_FILES") || getenv("VK_ICD_FILENAMES"))
        fail("explicit unmodified Turnip reference required");
    auto dev=MTLCreateSystemDefaultDevice();
    if (!dev || !getenv("TU_DARWIN_SERVICE") || strcmp(getenv("TU_DARWIN_SERVICE"),"IOAccelerator"))
        fail("Turnip route not selected");
    fprintf(stderr,"reference driver=%s class=%s\n",dev.name.UTF8String,NSStringFromClass([dev class]).UTF8String);
#else
    const bool host=!strcmp(argv[1],"--host");
    if (!host && strcmp(argv[1],"--native")) fail("explicit native or host mode required");
    auto plugin=loadX2();
    auto dev=openX2(plugin,host);
#endif
    if (!dev || (!host && isatty(STDOUT_FILENO))) fail("device missing or raw stdout is a terminal");
    auditImages();
    NSString *base=NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent;
    NSData *bytes=[NSData dataWithContentsOfFile:[base stringByAppendingPathComponent:@"render.metallib"]];
    if (bytes.length==0) fail("missing render.metallib");
    auto data=dispatch_data_create(bytes.bytes,bytes.length,nullptr,DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    NSError *err=nil;
    auto lib=[dev newLibraryWithData:data error:&err];
    if (!lib || err) fail("metallib",err);
    auto queue=[dev newCommandQueue];
    if (!queue) fail("command queue");
    Pipeline solid=pipeline(dev,lib,fmt,@"x2_color");
    Pipeline pass2=dual || scene=="texture" ? pipeline(dev,lib,fmt,@"x2_sample") : nil;
    Pipeline swap=dual ? pipeline(dev,lib,fmt,@"x2_swap") : nil;
    Pipeline mix=scene=="blend" ? pipeline(dev,lib,fmt,@"x2_color",true) : nil;
    Pipeline hole=scene=="hole" ? pipeline(dev,lib,fmt,@"x2_hole") : nil;
    auto sd=[MTLSamplerDescriptor new];
    sd.minFilter=sd.magFilter=MTLSamplerMinMagFilterNearest;
    sd.sAddressMode=sd.tAddressMode=MTLSamplerAddressModeClampToEdge;
    auto point=[dev newSamplerStateWithDescriptor:sd];
    if (!point) fail("sampler");
    const auto count=delay ? 2u : 1u;
    Texture a[2]={},b[2]={};
    Buffer pending[2]={};
    for (unsigned i=0;i<count;i++) {
        if (dual) a[i]=texture(dev,fmt,w,h);
        if (scene=="texture") a[i]=texture(dev,fmt,2,2);
        b[i]=texture(dev,fmt,w,h);
    }
    std::vector<uint8_t> pixels(w*h*4);
    auto finish=[&](unsigned f) {
        unsigned i=f%count;
        waitFor(pending[i]);
        pending[i]=nil;
        // Exercise synchronized readback on both paths. Only a real GPU supplies pixels for comparison.
        std::fill(pixels.begin(),pixels.end(),0x5a);
        [b[i] getBytes:pixels.data() bytesPerRow:w*4 fromRegion:MTLRegionMake2D(0,0,w,h) mipmapLevel:0];
        if (host) return;
        if (fwrite(pixels.data(),1,pixels.size(),stdout)!=pixels.size() || fflush(stdout)) fail("pixel stream");
        if (getenv("NM_X2_FRAME_ACK")) {
            uint8_t ack=0;
            if (read(STDIN_FILENO,&ack,1)!=1 || ack!=0x61) fail("frame not acknowledged");
        }
    };
    fprintf(stderr,"scene=%s size=%ux%u format=%s frames=%u read=%s\n",argv[5],w,h,argv[6],frames,argv[7]);
#ifndef X2_TURNIP_REFERENCE
    uint64_t peak=0;
#endif
    for (unsigned f=0; f<frames; ++f) @autoreleasepool {
        alarm(30);
        const auto i=f%count;
        if (pending[i]) finish(f-count);
        auto cb=[queue commandBuffer];
        if (!cb) fail("no command buffer");
        const unsigned r=(31+17*f)&255, g=(67+29*f)&255, blue=(113+43*f)&255;
        Color c={r/255.f,g/255.f,blue/255.f,1.f};
        Color d={1.f-c[0],1.f-c[1],1.f-c[2],1.f};
        if (scene=="texture") {
            const uint32_t abgr=r|(g<<8)|(blue<<16)|0xff000000u;
            const uint32_t argb=blue|(g<<8)|(r<<16)|0xff000000u;
            const uint32_t x=bgra?argb:abgr, y=x^0x00ffffffu;
            const uint32_t grid[]={x,y,y,x};
            [a[i] replaceRegion:MTLRegionMake2D(0,0,2,2) mipmapLevel:0 withBytes:grid bytesPerRow:8];
        } else {
            auto e=beginPass(cb,dual?a[i]:b[i],scene=="hole");
            draw(e,hole?:solid,full,c);
            if (scene=="triangle") {
                float span=std::min(w,h)/2+f%11+0.25f;
                draw(e,solid,{-1,1,2*span/w-1,1,-1,1-2*span/h},d);
            } else if (scene=="blend") {
                // A complementary source would blend to the same grey in every frame.
                d={0,1,0,0.5f};
                draw(e,mix,full,d);
            } else if (dual) {
                const unsigned cut=1+(f*13+w/3)%(w-2);
                [e setScissorRect:(MTLScissorRect){0,0,cut,h}];
                draw(e,solid,full,d);
            }
            [e endEncoding];
        }
        if (split) {
            submit(cb);
            waitFor(cb);
            cb=[queue commandBuffer];
        }
        if (pass2) sample(cb,a[i],b[i],(dual && (f&1)) ? swap : pass2,point);
        submit(cb);
        pending[i]=cb;
        if (!delay) finish(f);
#ifndef X2_TURNIP_REFERENCE
        NmV2TelemetrySnapshot t{};
        if (![plugin snapshot:dev counters:&t] || [plugin unsupportedCalls] || [plugin cpuBlitAttempts] ||
            t.gmem_pass_count || t.ubwc_alloc_count || t.ubwc_pass_count || t.tiled_alloc_count)
            fail("unsupported call, layout or render mode");
        peak=std::max(peak,t.resident_bytes);
#endif
    }
    if (delay) for (unsigned f=frames-std::min(count,frames); f<frames; ++f) finish(f);
    auditImages();
    struct rusage stats{};
    if (getrusage(RUSAGE_SELF,&stats)) fail("cannot read process memory statistics");
    fprintf(stderr,"process_peak_rss=%ld\n",stats.ru_maxrss);
#ifndef X2_TURNIP_REFERENCE
    NmV2TelemetrySnapshot t{};
    if (![plugin snapshot:dev counters:&t]) fail("missing counters");
    fprintf(stderr,"submits=%llu completed=%llu sysmem=%llu gmem=%llu ubwc=%llu unsupported=%llu "
                   "cpu_blit_attempts=%llu inflight=%u sampled_peak_resident=%llu pixels=%s\n",t.submit_count,t.completed_count,
            t.sysmem_pass_count,t.gmem_pass_count,t.ubwc_pass_count,[plugin unsupportedCalls],
            [plugin cpuBlitAttempts],t.inflight_batches,peak,host?"NOT_TESTED":"sent-to-comparator");
    if (t.submit_count!=frames*(split?2:1) || t.completed_count!=t.submit_count ||
        t.sysmem_pass_count!=frames*(dual?2:1) || t.gmem_pass_count || t.ubwc_pass_count ||
        t.tiled_alloc_count || t.ubwc_alloc_count || t.gmem_fused_pass_count || t.inflight_batches ||
        [plugin cpuBlitAttempts] || [plugin unsupportedCalls]) fail("counter mismatch");
#endif
    return 0;
  }
}
