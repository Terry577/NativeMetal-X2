// SPDX-License-Identifier: MIT
//! Fault injection complements the real Surface NativeService host test.
use super::{MockXnuTransport, XnuAdrenoProfile};
use crate::*;
use native_metal_schema::{ADRENO_X2_85_CHIP_ID, ADRENO_X2_85_GMEM_BYTES, ResourceKind};

const NOP: [u32; 4] = [0x7010_8003, 0, 0, 0];
const SEG: IbSubmitSegment<'static> = IbSubmitSegment {
    ib1_words: &NOP,
    ib2_words: &[],
    ib2_patches: &[],
};

struct Service {
    profile: XnuAdrenoProfile,
    kernel: MockXnuTransport,
    info: NativeAdrenoAbiDeviceInfo,
    wire: Vec<(u32, u64, u64, u64)>,
    waits: Vec<u64>,
    timeouts: usize,
    wrong_iova: bool,
    bad_fence: bool,
    wc_maps: usize,
}

impl Default for Service {
    fn default() -> Self {
        Self {
            profile: XnuAdrenoProfile::Surface,
            kernel: MockXnuTransport {
                params_flags: params_flags::HOST_IMPORT,
                next_token: 1,
                ..Default::default()
            },
            info: NativeAdrenoAbiDeviceInfo {
                chip_id: ADRENO_X2_85_CHIP_ID,
                gmem_bytes: ADRENO_X2_85_GMEM_BYTES,
                va_start: 4 << 30,
                va_size: 2 << 30,
                flags: abi::device_flags::CLIENT_IOVA,
                ..Default::default()
            },
            wire: Vec::new(),
            waits: Vec::new(),
            timeouts: 0,
            wrong_iova: false,
            bad_fence: false,
            wc_maps: 0,
        }
    }
}

impl XnuAdrenoTransport for Service {
    fn profile(&self) -> XnuAdrenoProfile {
        self.profile
    }

    fn call_tunnel(
        &mut self,
        id: u32,
        input: &[u8],
        output: &mut [u8],
    ) -> Result<usize, XnuAdrenoError> {
        match id {
            method::QUERY => {
                let q = NativeAdrenoAbiParams {
                    abi_version: 2,
                    input_bits: 32,
                    output_bits: 36,
                    flags: self.kernel.params_flags,
                    max_bo_bytes: 256 << 20,
                };
                output.copy_from_slice(as_bytes(&q));
                return Ok(output.len());
            }
            method::GET_DEVICE_INFO => {
                output.copy_from_slice(as_bytes(&self.info));
                return Ok(output.len());
            }
            method::SUBMIT => {
                let mut sub = NativeAdrenoAbiSubmit::default();
                as_bytes_mut(&mut sub).copy_from_slice(input);
                self.wire
                    .push((sub.reserved, sub.queue, sub.wait_fence, sub.wait_timeout_ns));
            }
            method::SUBMIT_MANIFEST | method::SUBMIT_MANIFEST_FLEX => panic!("manifest on Surface"),
            method::WAIT_FENCE => {
                let mut req = NativeAdrenoAbiWaitFence::default();
                as_bytes_mut(&mut req).copy_from_slice(input);
                self.waits.push(req.timeout_ns);
                if self.timeouts > 0 {
                    self.timeouts -= 1;
                    return Err(XnuAdrenoError::IoKitError {
                        method: id,
                        status: surface::TIMEOUT,
                    });
                }
            }
            _ => (),
        }
        let n = self.kernel.call_tunnel(id, input, output)?;
        if self.wrong_iova && id == method::BO_MAP {
            output[4] ^= 1;
        }
        if self.bad_fence && id == method::SUBMIT {
            output.fill(0);
        }
        Ok(n)
    }

    fn map_cpu_view(&mut self, token: u32) -> Result<(*mut u8, usize), XnuAdrenoError> {
        self.kernel.map_cpu_view(token)
    }
    fn map_cpu_view_wc(&mut self, token: u32) -> Result<(*mut u8, usize), XnuAdrenoError> {
        self.wc_maps += 1;
        self.kernel.map_cpu_view(token)
    }
    fn unmap_cpu_view(&mut self, token: u32, addr: *mut u8) -> Result<(), XnuAdrenoError> {
        self.kernel.unmap_cpu_view(token, addr)
    }
}

fn request() -> ResourceAllocRequest {
    ResourceAllocRequest {
        kind: ResourceKind::Buffer as u16,
        size_bytes: 4096,
        align_bytes: 4096,
        layout: ImageLayout::Linear as u16,
        pixel_format: 0,
        width: 4096,
        height: 1,
        stride_bytes: 4096,
        external_handle: None,
        visibility: NmVisibilityContract {
            coherency_mode: CoherencyMode::NonCoherent as u32,
            gpu_access_mask: 1,
            cpu_access_mask: 3,
            capability_flags: visibility_flags::GMEM_APPROVED_BY_BACKEND,
        },
    }
}

#[test]
fn admission_rejects_wrong_layout_desktop_queue_and_fault() {
    for n in 0..8 {
        let mut s = Service::default();
        match n {
            0 => s.info.gmem_bytes = 18 << 20,
            1 => s.info.va_start = 0x4010_0000,
            2 => s.info.va_size = 1 << 30,
            3 => s.info.va_start += 4096,
            4 => s.info.flags = 0,
            5 => s.kernel.next_queue = 2,
            6 => s.info.chip_id = 0x4405_0a31,
            _ => s.kernel.faults = 1,
        }
        assert!(XnuAdrenoBackend::new(s, 1).is_err());
    }
}

#[test]
fn both_paths_convert_only_the_wire_queue_and_explicitly_wait() {
    let mut s = Service::default();
    s.kernel.params_flags |= params_flags::STATUS_PAGE
        | params_flags::SUBMIT_MANIFEST
        | params_flags::SUBMIT_MANIFEST_FLEX;
    s.kernel.fail_submit_busy_count = 2;
    let mut b = XnuAdrenoBackend::new(s, 3).unwrap();
    assert!(!b.manifest_submit_active() && !b.manifest_flex_active() && !b.status_page_active());
    let first = b
        .submit_ib_segments_with_manifest(&[SEG], &[], None, 333)
        .unwrap();
    assert_eq!(b.transport().kernel.submit_busy_rejections, 2);
    assert_eq!(first.ctx_id, 1);
    assert_eq!(b.queue_id(), 1);
    assert!(b.transport().kernel.last_submitted_buffers[0].iova > u32::MAX as u64);
    let second = b.submit_ibs(&[&NOP], Some(first), 444).unwrap();
    let prep = b
        .prepare_submit_ib_segments_with_manifest(&[SEG], &[], Some(second), 555)
        .unwrap();
    assert!(prep.surface && !prep.use_manifest && prep.scoped_entries.is_none());
    assert_eq!(b.transport().waits, [444, 555]);
    let mut rep = NativeAdrenoAbiSubmitReply::default();
    b.transport_mut()
        .call_tunnel(method::SUBMIT, as_bytes(&prep.sub), as_bytes_mut(&mut rep))
        .unwrap();
    let last = b
        .finish_prepared_submit(
            prep,
            RawSubmitOutcome {
                res: Ok(rep),
                disable_manifest_flex: false,
                disable_manifest: false,
                disable_scoped: false,
                manifest_flex_used: false,
                manifest_used: false,
            },
        )
        .unwrap();
    assert_eq!(b.transport().wire, [(0, 0, 0, 0); 5]);
    assert_eq!(last.ctx_id, 1);
    assert!(b.wait(last, 1_000_000).unwrap());
    b.retire(last).unwrap();
    b.purge_ib_pool();
    assert_eq!(b.pending_ib_count(), 0);
    assert_eq!(b.free_iova_bytes(), 2 << 30);
    assert_eq!(b.transport().kernel.live_bo_count(), 0);
}

#[test]
fn standard_gpus_including_x2_keep_their_queue_and_embedded_dependency() {
    for chip in [0x4305_0a01, 0x4305_1401, 0x4405_0a31, ADRENO_X2_85_CHIP_ID] {
        let mut s = Service::default();
        s.info.chip_id = chip;
        s.profile = XnuAdrenoProfile::Standard;
        s.info.va_start = 1 << 30;
        s.kernel.next_queue = 7;
        let mut b = XnuAdrenoBackend::new(s, 1).unwrap();
        let first = b.submit_ibs(&[&NOP], None, 333).unwrap();
        let last = b.submit_ibs(&[&NOP], Some(first), 444).unwrap();
        assert_eq!(
            b.transport().wire,
            [(0, 7, 0, 333), (0, 7, first.value, 444)]
        );
        assert_eq!(b.transport().wc_maps, 0);
        assert!(b.transport().waits.is_empty());
        assert!(b.wait(last, 1000).unwrap());
        b.retire(last).unwrap();
    }
}

#[test]
fn timeout_and_foreign_fence_never_reach_submit() {
    let mut b = XnuAdrenoBackend::new(Service::default(), 1).unwrap();
    let f = b.submit_ibs(&[&NOP], None, 0).unwrap();
    b.transport_mut().timeouts = 3;
    assert!(
        b.submit_ibs(&[&NOP], Some(NmFenceToken { ctx_id: 2, ..f }), 0)
            .is_err()
    );
    assert!(b.transport().waits.is_empty());
    assert!(b.submit_ibs(&[&NOP], Some(f), 0).is_err());
    assert!(
        b.prepare_submit_ib_segments_with_manifest(&[SEG], &[], Some(f), 150_000_000)
            .is_err()
    );
    assert_eq!(b.transport().wire.len(), 1);
    assert_eq!(b.transport().waits, [0, 100_000_000, 50_000_000]);
    b.transport_mut().timeouts = 1;
    assert!(b.wait(f, 250_000_000).unwrap());
    assert_eq!(b.transport().waits[3..], [100_000_000, 100_000_000]);
    b.retire(f).unwrap();
}

#[test]
fn owned_permissions_size_sentinels_and_unmap_retry() {
    let mut b = XnuAdrenoBackend::new(Service::default(), 1).unwrap();
    let mut req = request();
    for bytes in [0, (256 << 20) + 1, u64::MAX] {
        req.size_bytes = bytes;
        assert!(b.prepare_owned_alloc(&req).is_err());
        assert!(b.allocate_or_import(&req).is_err());
    }
    req = request();
    req.external_handle = Some(4096);
    assert!(b.prepare_host_import(&req).is_err());
    assert!(b.allocate_or_import(&req).is_err());
    req = request();
    req.layout = ImageLayout::Ubwc4 as u16;
    assert!(b.allocate_or_import(&req).is_err());
    req = request();
    req.visibility.gpu_access_mask = 2;
    assert!(b.allocate_or_import(&req).is_err());
    assert_eq!(b.transport().kernel.live_bo_count(), 0);
    let desc = b.allocate_or_import(&request()).unwrap();
    assert_eq!(b.transport().kernel.last_mapped_permissions, Some(1));
    assert_eq!(b.transport().kernel.last_mapped_writeback, Some(0));
    assert_eq!(b.transport().kernel.last_mapped_shareability, Some(2));
    assert_eq!(b.transport().wc_maps, 1);
    assert_eq!(desc.visibility.capability_flags, 0);
    assert!(b.write_bo(desc.token, 4095, &[1, 2]).is_err());
    assert!(b.read_bo(desc.token, u64::MAX, 2).is_err());
    b.transport_mut().kernel.fail_method = Some(method::BO_CPU_UNMAP);
    assert!(b.free_bo(desc.token).is_err());
    assert!(b.bo_cpu_ptr(desc.token).is_none());
    assert_eq!(b.free_iova_bytes(), (2 << 30) - 4096);
    b.transport_mut().kernel.fail_method = Some(method::BO_FREE);
    assert!(b.free_bo(desc.token).is_err());
    assert_eq!(b.free_iova_bytes(), (2 << 30) - 4096);
    b.transport_mut().kernel.fail_method = None;
    b.free_bo(desc.token).unwrap();
    assert_eq!(b.free_iova_bytes(), 2 << 30);
    assert_eq!(b.transport().kernel.live_cpu_token_count(), 0);
    assert_eq!(b.transport().kernel.live_bo_count(), 0);
}

#[test]
fn wrong_map_and_corrupt_fence_are_rejected() {
    let mut b = XnuAdrenoBackend::new(Service::default(), 1).unwrap();
    b.transport_mut().wrong_iova = true;
    assert!(b.allocate_or_import(&request()).is_err());
    assert_eq!(b.free_iova_bytes(), 2 << 30);
    assert_eq!(b.transport().kernel.live_bo_count(), 0);
    b.transport_mut().wrong_iova = false;
    b.transport_mut().bad_fence = true;
    b.set_pm4_ring_enabled(false);
    assert!(b.submit_ibs(&[&NOP], None, 0).is_err());
    assert!(b.submit_ibs(&[&NOP], None, 0).is_err());
    assert_eq!(b.transport().wire.len(), 1);
    assert_eq!(b.transport().kernel.live_bo_count(), 1);
    assert!(b.surface_lost);
}

#[test]
fn a_fault_stops_further_submission() {
    let mut b = XnuAdrenoBackend::new(Service::default(), 1).unwrap();
    let f = b.submit_ibs(&[&NOP], None, 0).unwrap();
    b.transport_mut().kernel.faults = 1;
    assert!(matches!(
        b.wait(f, 500),
        Err(XnuAdrenoError::GpuFault { .. })
    ));
    assert!(b.submit_ibs(&[&NOP], None, 0).is_err());
    assert_eq!(b.transport().wire.len(), 1);
    assert!(b.surface_lost);
}

#[test]
fn standard_x2_keeps_the_advertised_cache_policy_and_linear_layout() {
    let mut s = Service {
        profile: XnuAdrenoProfile::Standard,
        ..Service::default()
    };
    s.info.gmem_bytes += 4096;
    assert!(XnuAdrenoBackend::new(s, 1).is_err());
    for coherent in [false, true] {
        let mut s = Service {
            profile: XnuAdrenoProfile::Standard,
            ..Service::default()
        };
        if coherent {
            s.kernel.params_flags |= params_flags::OWNED_COHERENT;
        }
        let mut b = XnuAdrenoBackend::new(s, 1).unwrap();
        let mut req = request();
        req.layout = ImageLayout::Ubwc4 as u16;
        assert!(b.allocate_or_import(&req).is_err());
        assert!(b.prepare_owned_alloc(&req).is_err());
        req.layout = ImageLayout::Linear as u16;
        req.visibility.capability_flags |=
            visibility_flags::SCANOUT_COMPATIBLE | visibility_flags::UBWC_APPROVED_BY_BACKEND;
        let desc = b.allocate_or_import(&req).unwrap();
        assert_eq!(
            desc.visibility.capability_flags,
            if coherent {
                0
            } else {
                visibility_flags::REQUIRES_CPU_CLEAN_BEFORE_GPU
                    | visibility_flags::REQUIRES_CPU_INVALIDATE_AFTER_GPU
            }
        );
        assert_eq!(b.transport().wc_maps, 0);
        b.free_bo(desc.token).unwrap();
    }
}
