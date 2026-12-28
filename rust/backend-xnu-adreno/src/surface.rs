// SPDX-License-Identifier: MIT
//! Surface-X2-Hackintosh 6c5b0e19, drivers/gpu/Native{Service,Client}.h.
//! Only application clients beside the already running desktop are supported.

use super::*;
use native_metal_schema::is_adreno_x2_85_chip;

const APP_BASE: u64 = 4 << 30;
const APP_BYTES: u64 = 2 << 30;
const APP_SLOTS: u64 = 24;
const MAX_BO: u64 = 256 << 20;
const WAIT_SLICE_NS: u64 = 100_000_000;
const WAIT_BUDGET_NS: u64 = 5_000_000_000;
pub(super) const TIMEOUT: i32 = 0xe000_02d6u32 as i32;

pub(super) fn validate_device(
    params: NativeAdrenoAbiParams,
    info: NativeAdrenoAbiDeviceInfo,
) -> Result<(), XnuAdrenoError> {
    if !is_adreno_x2_85_chip(info.chip_id) {
        return Err(XnuAdrenoError::UnsupportedChip(info.chip_id));
    }
    // Query.input_bits == 32 describes the old desktop window. Application
    // addresses are 64-bit, in the non-overlapping slot returned by Method 15.
    if info.flags & abi::device_flags::CLIENT_IOVA == 0
        || info.va_size != APP_BYTES
        || !(APP_BASE..APP_BASE + APP_BYTES * APP_SLOTS).contains(&info.va_start)
        || info.va_start % APP_BYTES != 0
    {
        return Err(XnuAdrenoError::AbiMismatch(
            "expected Surface application VA slot",
        ));
    }
    if params.max_bo_bytes < 4096
        || params.max_bo_bytes > MAX_BO
        || params.flags & params_flags::OWNED_COHERENT != 0
    {
        return Err(XnuAdrenoError::AbiMismatch(
            "unexpected Surface BO configuration",
        ));
    }
    Ok(())
}

// The kernel caps each Method 6 at 100 ms. A poll is exactly one 0 ns
// request. Only a timeout is retryable, and only within the original budget.
pub(super) fn wait(
    timeout_ns: u64,
    mut call: impl FnMut(u64) -> Result<(), XnuAdrenoError>,
) -> Result<(), XnuAdrenoError> {
    let start = Instant::now();
    let budget = timeout_ns.min(WAIT_BUDGET_NS);
    let mut left = budget;
    loop {
        let slice = left.min(WAIT_SLICE_NS);
        match call(slice) {
            Ok(()) => {
                barrier();
                return Ok(());
            }
            Err(
                err @ XnuAdrenoError::IoKitError {
                    method: method::WAIT_FENCE,
                    status: TIMEOUT,
                },
            ) if left > slice => {
                // Bound even a transport that answers Timeout immediately.
                let elapsed = start.elapsed().as_nanos().min(u64::MAX as u128) as u64;
                left = (left - slice).min(budget.saturating_sub(elapsed));
                if left == 0 {
                    return Err(err);
                }
            }
            Err(err) => return Err(err),
        }
    }
}

// SurfaceNativeBacking and clientMemoryForType provide write-combined,
// non-cacheable CPU views. Complete all WC writes before the submit trap.
// Likewise order CPU readback after Method 6. No cached alias or dc civac.
#[inline]
pub(super) fn barrier() {
    #[cfg(target_arch = "aarch64")]
    unsafe {
        core::arch::asm!("dsb sy", options(nostack, preserves_flags));
    }
    #[cfg(not(target_arch = "aarch64"))]
    fence(Ordering::SeqCst);
}

impl<T: XnuAdrenoTransport> XnuAdrenoBackend<T> {
    pub(super) fn check_surface_request(
        &self,
        req: &ResourceAllocRequest,
    ) -> Result<(), XnuAdrenoError> {
        if self.surface_lost {
            return Err(XnuAdrenoError::InvalidArgument("Surface context lost"));
        }
        if req.external_handle.is_some() {
            return Err(XnuAdrenoError::UnsupportedMethod(method::BO_IMPORT));
        }
        if !matches!(req.visibility.gpu_access_mask, 1 | 3) {
            return Err(XnuAdrenoError::InvalidArgument(
                "invalid Surface BO permissions",
            ));
        }
        Ok(())
    }

    pub(super) fn map_bo(
        &mut self,
        req: &NativeAdrenoAbiBoMap,
        rep: &mut NativeAdrenoAbiBoMapReply,
    ) -> Result<usize, XnuAdrenoError> {
        let n = self
            .transport
            .call_tunnel(method::BO_MAP, as_bytes(req), as_bytes_mut(rep))?;
        if self.is_surface() && (n != size_of_val(rep) || rep.iova != req.iova) {
            return Err(XnuAdrenoError::AbiMismatch("Surface BO_MAP changed IOVA"));
        }
        Ok(n)
    }

    pub(super) fn map_view(
        &mut self,
        rep: &NativeAdrenoAbiBoCpuMapReply,
        handle: u64,
        size: u64,
    ) -> Result<(*mut u8, usize), XnuAdrenoError> {
        if self.is_surface() {
            validate_view(rep, handle, size)?;
            self.transport.map_cpu_view_wc(rep.token)
        } else {
            self.transport.map_cpu_view(rep.token)
        }
    }

    pub(super) fn submit_header(
        &mut self,
        segments: &[IbSubmitSegment<'_>],
        wait_fence: Option<NmFenceToken>,
        wait_timeout_ns: u64,
    ) -> Result<NativeAdrenoAbiSubmit, XnuAdrenoError> {
        let mut sub = NativeAdrenoAbiSubmit {
            buffer_count: segments.len() as u32,
            ..NativeAdrenoAbiSubmit::default()
        };
        if self.is_surface() {
            if self.surface_lost {
                return Err(XnuAdrenoError::InvalidArgument("Surface context lost"));
            }
            if segments
                .iter()
                .any(|s| s.ib1_words.len() > IB2_MAX_DWORDS as usize)
            {
                return Err(XnuAdrenoError::InvalidArgument(
                    "Surface IB exceeds native::mostWords",
                ));
            }
            // Method 11 returns logical queue 1. Method 5 rejects a nonzero
            // wire queue and ignores embedded waits. Keep the logical queue
            // in all fence tokens, and satisfy dependencies before uploading.
            if let Some(dep) = wait_fence {
                self.wait(dep, wait_timeout_ns)?;
            }
        } else {
            sub.queue = self.queue_id;
            sub.wait_fence = wait_fence.map(|f| f.value).unwrap_or(0);
            sub.wait_timeout_ns = wait_timeout_ns;
        }
        Ok(sub)
    }

    pub(super) fn validate_surface_fence(&mut self, value: u64) -> Result<(), XnuAdrenoError> {
        if self.is_surface() {
            if value == 0 || value > u32::MAX as u64 || value <= self.surface_last_fence {
                // The kernel may have consumed the IB. Keep the mapping until
                // clientClose drains the app, never recycle a possibly live IB.
                self.surface_lost = true;
                return Err(XnuAdrenoError::AbiMismatch(
                    "invalid Surface submission fence",
                ));
            }
            self.surface_last_fence = value;
        }
        Ok(())
    }

    pub(super) fn drain_surface(&mut self) -> bool {
        if self.surface_lost || self.pm4_ring_submit_pinned {
            return false;
        }
        if self.pending_ib_count() == 0 {
            return true;
        }
        let last = NmFenceToken::new(
            BackendKind::XnuAdreno as u32,
            self.queue_id as u32,
            self.address_space_generation,
            self.surface_last_fence,
        );
        matches!(self.wait(last, WAIT_BUDGET_NS), Ok(true))
    }
}

pub(super) fn validate_view(
    rep: &NativeAdrenoAbiBoCpuMapReply,
    handle: u64,
    size: u64,
) -> Result<(), XnuAdrenoError> {
    if handle == 0 || u64::from(rep.token) != handle || rep.bytes != size {
        return Err(XnuAdrenoError::AbiMismatch(
            "invalid Surface BO_CPU_MAP reply",
        ));
    }
    Ok(())
}

// The Surface gate may report an I/O error after a frame reached the GPU.
// Keep its mappings until clientClose has drained the application.
pub(super) fn uncertain_submit(err: &XnuAdrenoError) -> bool {
    match err {
        XnuAdrenoError::AbiMismatch(_) => true,
        XnuAdrenoError::IoKitError {
            method: method::SUBMIT,
            status,
        } => *status != K_IORETURN_BUSY && *status != 0xe000_02c2u32 as i32,
        _ => false,
    }
}
