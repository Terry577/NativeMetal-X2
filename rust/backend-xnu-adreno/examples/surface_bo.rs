// SPDX-License-Identifier: MIT
//! X2-85 application-client BO test. No Metal, Vulkan, display, imports, or StageMethod.
//! --host requires the matching Surface kmd_host test double, never a real connection.
#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("surface_bo requires macOS IOKit");
    std::process::exit(2);
}

#[cfg(target_os = "macos")]
fn main() -> std::process::ExitCode {
    match test::run() {
        Ok(()) => std::process::ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("FAIL {e:?}");
            std::process::ExitCode::FAILURE
        }
    }
}

#[cfg(target_os = "macos")]
mod test {
    use backend_xnu_adreno::{
        IbSubmitSegment, XnuAdrenoBackend, XnuAdrenoError as Error,
        abi::method,
        execute_prepared_owned_alloc_tunnel_raw, execute_prepared_submit_tunnel_raw,
        transport::{XnuAdrenoTransport, iokit::IoKitAdrenoTransport},
    };
    use core::ffi::{c_char, c_void};
    use metal_plan::{GpuBackendPrimitives, ResourceAllocRequest};
    use native_metal_schema::{
        CoherencyMode, ImageLayout, NmVisibilityContract, PixelFormat, ResourceKind,
        is_adreno_x2_85_chip,
    };
    const HOST_TOKEN: u32 = 0x5ad0_e001; // Surface drivers/gpu/native/kmd_host.cpp
    const BO_BYTES: usize = 4096;
    const WRITE_BYTES: usize = 256;
    const START: usize = (BO_BYTES - WRITE_BYTES) / 2;
    const N: usize = WRITE_BYTES / 4;
    const TIMEOUT: u64 = 2_000_000_000;

    #[link(name = "IOKit", kind = "framework")]
    unsafe extern "C" {
        fn IOServiceMatching(name: *const c_char) -> *mut c_void;
        fn dlsym(handle: *mut c_void, name: *const c_char) -> *mut c_void;
        fn IOServiceGetMatchingServices(
            port: u32,
            matching: *mut c_void,
            iterator: *mut u32,
        ) -> i32;
        fn IOIteratorNext(iterator: u32) -> u32;
        fn IOIteratorIsValid(iterator: u32) -> u32;
        fn IOObjectRelease(obj: u32) -> i32;
        fn IORegistryEntryCreateCFProperty(
            obj: u32,
            key: *const c_void,
            allocator: *const c_void,
            options: u32,
        ) -> *const c_void;
    }
    #[link(name = "CoreFoundation", kind = "framework")]
    unsafe extern "C" {
        fn CFStringCreateWithCString(
            alloc: *const c_void,
            name: *const c_char,
            encoding: u32,
        ) -> *const c_void;
        fn CFNumberGetTypeID() -> usize;
        fn CFGetTypeID(obj: *const c_void) -> usize;
        fn CFNumberGetValue(num: *const c_void, ty: isize, value: *mut i32) -> u8;
        fn CFRelease(obj: *const c_void);
    }
    fn surface_route(service: u32) -> bool {
        // Only the Surface IOAccelerator that already exposes the desktop
        // native route can serve a 0x4147 application client.
        unsafe {
            let key = CFStringCreateWithCString(
                core::ptr::null(),
                c"SurfaceNativeRoute".as_ptr(),
                0x08000100,
            );
            if key.is_null() {
                return false;
            }
            let value = IORegistryEntryCreateCFProperty(service, key, core::ptr::null(), 0);
            CFRelease(key);
            if value.is_null() {
                return false;
            }
            let mut route = 0;
            let ok = CFGetTypeID(value) == CFNumberGetTypeID()
                && CFNumberGetValue(value, 3, &mut route) != 0 // kCFNumberSInt32Type
                && matches!(route, 1 | 2);
            CFRelease(value);
            ok
        }
    }
    struct IoObject(u32);

    impl Drop for IoObject {
        fn drop(&mut self) {
            unsafe {
                IOObjectRelease(self.0);
            }
        }
    }

    fn open(host: bool) -> Result<IoKitAdrenoTransport, Error> {
        if host {
            // Host only. Require the dedicated fixture before calling any IOKit
            // symbol. Missing interposition never triggers real GPU discovery.
            let symbol =
                unsafe { dlsym(-2isize as *mut c_void, c"nm_x2_simulated_service".as_ptr()) };
            if symbol.is_null() {
                return Err(Error::InvalidArgument("host stand-in missing"));
            }
            let fake: unsafe extern "C" fn() -> u32 = unsafe { core::mem::transmute(symbol) };
            if unsafe { fake() } != HOST_TOKEN {
                return Err(Error::InvalidArgument("wrong host stand-in"));
            }
            let service = IoObject(HOST_TOKEN);
            return IoKitAdrenoTransport::open_surface(service.0);
        }
        let dict = unsafe { IOServiceMatching(c"IOAccelerator".as_ptr()) };
        if dict.is_null() {
            return Err(Error::InvalidArgument("IOServiceMatching failed"));
        }
        let mut it = 0;
        if unsafe { IOServiceGetMatchingServices(0, dict, &mut it) } != 0 || it == 0 {
            return Err(Error::InvalidArgument("IOAccelerator enumeration failed"));
        }
        let it = IoObject(it);
        let mut selected = None;
        loop {
            let id = unsafe { IOIteratorNext(it.0) };
            if id == 0 {
                break;
            }
            let candidate = IoObject(id);
            if id != HOST_TOKEN && surface_route(id) && selected.replace(candidate).is_some() {
                return Err(Error::InvalidArgument(
                    "multiple SurfaceNativeRoute accelerators",
                ));
            }
        }
        if unsafe { IOIteratorIsValid(it.0) } == 0 {
            return Err(Error::InvalidArgument(
                "IOAccelerator registry changed during enumeration",
            ));
        }
        let service = selected.ok_or(Error::InvalidArgument("missing SurfaceNativeRoute"))?;
        IoKitAdrenoTransport::open_surface(service.0)
    }

    // One CP_MEM_WRITE per IB as in native_test.m::rawWrite. The unmodified
    // kmd_host stand-in processes precisely the first such packet in each IB.
    fn packet(target: u64, data: u32) -> [u32; 4] {
        // Odd parity on the opcode (0x3d) and count (3).
        [0x703d_8003, target as u32, (target >> 32) as u32, data]
    }

    // Only constructed for the kmd_host stand-in. First replay the old queue
    // with a valid mapped IB, then repeat with ONLY the queue corrected.
    struct LegacyControl(IoKitAdrenoTransport, bool);
    impl XnuAdrenoTransport for LegacyControl {
        fn profile(&self) -> backend_xnu_adreno::transport::XnuAdrenoProfile {
            self.0.profile()
        }

        fn call_tunnel(
            &mut self,
            id: u32,
            input: &[u8],
            output: &mut [u8],
        ) -> Result<usize, Error> {
            if id == method::SUBMIT {
                let mut old = input.to_vec();
                if old[8..16] != [0; 8] {
                    return Err(Error::AbiMismatch("unexpected Surface wire queue"));
                }
                old[8..16].copy_from_slice(&1u64.to_le_bytes());
                match self.0.call_tunnel(id, &old, output) {
                    Err(Error::IoKitError { status, .. }) if status == 0xe00002c2u32 as i32 => {
                        self.1 = true
                    }
                    _ => {
                        return Err(Error::AbiMismatch(
                            "legacy queue 1 was not rejected as BadArgument",
                        ));
                    }
                }
            }
            self.0.call_tunnel(id, input, output)
        }
        fn map_cpu_view(&mut self, token: u32) -> Result<(*mut u8, usize), Error> {
            self.0.map_cpu_view_wc(token)
        }
        fn unmap_cpu_view(&mut self, token: u32, addr: *mut u8) -> Result<(), Error> {
            self.0.unmap_cpu_view(token, addr)
        }
    }
    fn legacy_control() -> Result<(), Error> {
        let mut backend = XnuAdrenoBackend::new(LegacyControl(open(true)?, false), 1)?;
        let nop = [0x7010_8003, 0, 0, 0];
        let fence = backend.submit_ibs(&[&nop], None, TIMEOUT)?;
        if !backend.transport().1 || !backend.wait(fence, TIMEOUT)? {
            return Err(Error::AbiMismatch("queue control did not complete"));
        }
        backend.retire(fence)?;
        println!("PASS mode=host-negative queue=1 rejected=0xe00002c2 queue=0 accepted=1");
        Ok(())
    }

    pub fn run() -> Result<(), Error> {
        let args = std::env::args().skip(1).collect::<Vec<_>>();
        let host = match args.as_slice() {
            [flag] if flag == "--host" => true,
            [flag] if flag == "--host-legacy" => return legacy_control(),
            [flag]
                if flag == "--surface"
                    && std::env::var_os("DYLD_INSERT_LIBRARIES").is_none()
                    && std::env::var_os("KMD_APP").is_none() =>
            {
                false
            }
            _ => {
                return Err(Error::InvalidArgument(
                    "usage: surface_bo --host | --surface",
                ));
            }
        };
        let mode = if host { "host-simulation" } else { "surface" };
        let transport = open(host)?;
        let (connect, selector) = transport
            .wait_fence_handle()
            .ok_or(Error::InvalidArgument("tunnel required"))?;
        let mut backend = XnuAdrenoBackend::new(transport, 1)?;
        let info = backend.device_info();
        if !is_adreno_x2_85_chip(info.chip_id) {
            return Err(Error::UnsupportedChip(info.chip_id));
        }
        println!(
            "mode={mode} service=IOAccelerator open=0x4147 selector={selector} ABI={} chip={:#010x} gmem={:#x} va={:#x}+{:#x} logical_queue={} wire_queue=0",
            backend.params().abi_version,
            info.chip_id,
            info.gmem_bytes,
            info.va_start,
            info.va_size,
            backend.queue_id()
        );
        let baseline = backend.free_iova_bytes();
        let req = ResourceAllocRequest {
            kind: ResourceKind::Buffer as u16,
            size_bytes: BO_BYTES as u64,
            align_bytes: 4096,
            layout: ImageLayout::Linear as u16,
            pixel_format: PixelFormat::None as u16,
            width: BO_BYTES as u32,
            height: 1,
            stride_bytes: BO_BYTES as u32,
            visibility: NmVisibilityContract {
                coherency_mode: CoherencyMode::NonCoherent as u32,
                cpu_access_mask: 3,
                gpu_access_mask: 3,
                capability_flags: 0,
            },
            external_handle: None,
        };
        let mut submitted = 0;
        let mut completed = 0;
        let mut last = None;
        for round in 0..100u32 {
            let prepared = round % 2 == 1;
            let bo = if prepared {
                let prep = backend.prepare_owned_alloc(&req)?;
                let outcome = execute_prepared_owned_alloc_tunnel_raw(connect, selector, &prep);
                backend.finish_prepared_owned_alloc(prep, outcome)?
            } else {
                backend.allocate_or_import(&req)?
            };
            let mut expected = [0xa5u8; BO_BYTES];
            expected[START..START + WRITE_BYTES].fill(0);
            backend.write_bo(bo.token, 0, &expected)?;
            backend.make_gpu_visible(bo.token)?;
            let base = bo.gpu_addr.va;
            let ibs: [[u32; 4]; N] = std::array::from_fn(|i| {
                let offset = START + 4 * i;
                let value = 0x5a00_0000 | ((round + 1) << 8) | (i as u32 + 1);
                expected[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
                packet(base + offset as u64, value)
            });
            let segments = ibs
                .iter()
                .map(|words| IbSubmitSegment {
                    ib1_words: words,
                    ib2_words: &[],
                    ib2_patches: &[],
                })
                .collect::<Vec<_>>();
            println!(
                "round={round} prepared={prepared} target={base:#x} submitted={submitted} completed={completed}"
            );
            let fence = if prepared {
                let prep = backend.prepare_submit_ib_segments_with_manifest(
                    &segments,
                    &[],
                    last,
                    TIMEOUT,
                )?;
                let outcome = execute_prepared_submit_tunnel_raw(connect, selector, &prep);
                backend.finish_prepared_submit(prep, outcome)?
            } else {
                backend.submit_ib_segments_with_manifest(&segments, &[], last, TIMEOUT)?
            };
            submitted += 1;
            println!("submitted={submitted} fence={}", fence.value);
            if !backend.wait(fence, TIMEOUT)? {
                return Err(Error::InvalidArgument("fence not reached"));
            }
            completed += 1;
            backend.make_cpu_visible(bo.token)?;
            let bytes = backend.read_bo(bo.token, 0, BO_BYTES)?;
            if let Some(index) = bytes.iter().zip(expected).position(|(&a, b)| a != b) {
                eprintln!(
                    "round={round} byte={index} expected={:#04x} actual={:#04x} sentinel={}",
                    expected[index],
                    bytes[index],
                    !(START..START + WRITE_BYTES).contains(&index)
                );
                return Err(Error::InvalidArgument("BO readback mismatch"));
            }
            backend.retire(fence)?;
            backend.free_bo(bo.token)?;
            last = Some(fence);
        }
        backend.purge_ib_pool();
        let status = backend.poll_status()?;
        let available = backend.free_iova_bytes();
        if available != baseline
            || backend.pending_ib_count() != 0
            || backend.pooled_ib_count() != 0
            || backend.pm4_ring_active()
            || status.faults != 0
            || submitted != 100
            || completed != submitted
        {
            return Err(Error::InvalidArgument(
                "resource, fence, or GPU status mismatch",
            ));
        }
        println!(
            "PASS mode={mode} submitted={submitted} completed={completed} write_bytes={WRITE_BYTES} sentinels=ok faults={} free_va_before={baseline:#x} free_va_after={available:#x}",
            status.faults
        );
        Ok(())
    }
}
