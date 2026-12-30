use dolby_vision::rpu::{ConversionMode, dovi_rpu::DoviRpu};

// A single UNSPEC62 NAL, without an Annex B prefix or length field.
// The caller owns both disjoint buffers. Never expose a partial conversion.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn prisma_rpu81(
    src: *const u8, len: usize, dst: *mut u8, capacity: usize,
) -> usize {
    if src.is_null() || dst.is_null() || !(3..=65536).contains(&len) {
        return 0;
    }
    std::panic::catch_unwind(|| {
        let nal = unsafe { std::slice::from_raw_parts(src, len) };
        let mut rpu = DoviRpu::parse_unspec62_nalu(nal).ok()?;
        if rpu.dovi_profile != 7 {
            return None;
        }
        rpu.convert_with_mode(ConversionMode::To81).ok()?;
        let out = rpu.write_hevc_unspec62_nalu().ok()?;
        if out.len() > capacity || DoviRpu::parse_unspec62_nalu(&out).ok()?.dovi_profile != 8 {
            return None;
        }
        unsafe { std::ptr::copy_nonoverlapping(out.as_ptr(), dst, out.len()) };
        Some(out.len())
    }).ok().flatten().unwrap_or(0)
}
