// SPDX-License-Identifier: MIT
// Host only. Compile the unchanged Surface stand-in and call its in-memory service directly.
#include "kmd_host.cpp"
#include <cassert>

int main() {
    setenv("KMD_APP","1",1);
    io_connect_t client=0;
    assert(host_IOServiceOpen(ServiceToken,0,0x4147,&client)==0 && client==ConnectToken);
    NativeAdrenoAbiDeviceInfo di{};
    auto output = [](unsigned m, const void *q, size_t n, auto &out) {
        size_t size=sizeof(out);
        return service.call(m,q,n,&out,&size);
    };
    assert(output(NativeAdrenoMethodGetDeviceInfo,nullptr,0,di)==0);
    assert(di.chip_id==0x44070031 && di.gmem_bytes==0xfc0000 && di.va_start==0x100000000ull);
    NativeAdrenoAbiQueueReply q{};
    assert(output(NativeAdrenoMethodCreateQueue,nullptr,0,q)==0 && q.queue==1);
    NativeAdrenoAbiBoAlloc alloc{4096,12,0};
    NativeAdrenoAbiBoAllocReply bo{};
    assert(output(NativeAdrenoMethodBoAlloc,&alloc,sizeof(alloc),bo)==0);
    NativeAdrenoAbiBoMap map{bo.handle,di.va_start,3};
    NativeAdrenoAbiBoMapReply addr{};
    assert(output(NativeAdrenoMethodBoMap,&map,sizeof(map),addr)==0);
    NativeAdrenoAbiSubmit submit{};
    submit.buffer_count=1;
    submit.buffers[0]={bo.handle,addr.iova,4};
    submit.queue=q.queue;
    NativeAdrenoAbiSubmitReply reply{};
    assert(output(NativeAdrenoMethodSubmit,&submit,sizeof(submit),reply)==m7::native::BadArgument);
    submit.queue=0;
    assert(output(NativeAdrenoMethodSubmit,&submit,sizeof(submit),reply)==0 && reply.fence);
    NativeAdrenoAbiWaitFence wait{reply.fence,100000000};
    assert(service.waitFence(&wait)==0);
    printf("host NativeService chip=%#x VA=%#llx CreateQueue=1 Submit(1)=BadArgument Submit(0)=ok wait=%llu\n",
           di.chip_id,(unsigned long long)di.va_start,(unsigned long long)reply.fence);
    assert(host_IOServiceClose(client)==0);
}
