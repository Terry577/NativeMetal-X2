// SPDX-License-Identifier: MIT
// Host-only service fixture. Use the Surface implementation unchanged for every ABI call.
// Only synthesize the registry identity normally supplied by X1ECpuMetal.cpp.
#include "kmd_host.cpp"
extern "C" io_service_t nm_x2_simulated_service() { return ServiceToken; }
namespace {
kern_return_t host_IORegistryEntryGetRegistryEntryID(io_registry_entry_t e, uint64_t *id) {
    if (e != ServiceToken) return IORegistryEntryGetRegistryEntryID(e,id);
    *id=ServiceToken;
    return KERN_SUCCESS;
}
kern_return_t host_IOObjectRetain(io_object_t o) {
    return o==ServiceToken ? KERN_SUCCESS : IOObjectRetain(o);
}
INTERPOSE(IORegistryEntryGetRegistryEntryID);
INTERPOSE(IOObjectRetain);
}
