//! One TrueHD access unit per call. Keep the decoder on its owning audio
//! thread and never propagate a parser panic across the C ABI.
mod vision;
use std::collections::VecDeque;
use std::panic::{AssertUnwindSafe, catch_unwind};
use truehd::process::decode::DecodedAccessUnit;
use truehd::process::stream::StreamDecoder;
use truehd::structs::channel::ChannelLabel;

#[derive(Clone, Copy)]
#[repr(C)]
struct Speaker {
    kind: u32,
    x: f32,
    y: f32,
    z: f32,
}
const FRONT: Speaker = Speaker {
    kind: 1,
    x: 0.,
    y: 0.,
    z: -1.,
};

// DAMF uses +Y toward the screen. Windows uses -Z toward the screen.
fn position([x, y, z]: [f64; 3]) -> Speaker {
    Speaker {
        kind: 1,
        x: x as f32,
        y: z as f32,
        z: -y as f32,
    }
}

#[repr(C)]
pub struct Frame {
    samples: u32,
    channels: u32,
    rate: u32,
    speakers: [Speaker; 16],
    pcm: [[f32; 16]; 160],
}

// AudioObjectType (spatialaudioclient.h), independent of the WAVE speaker mask.
fn speaker(label: ChannelLabel) -> Option<u32> {
    use ChannelLabel::*;
    Some(match label {
        L => 2,
        R => 4,
        C => 8,
        LFE => 16,
        Ls => 32,
        Rs => 64,
        Lb => 128,
        Rb => 256,
        Tfl => 512,
        Tfr => 1024,
        Tbl => 2048,
        Tbr => 4096,
        Cb => 0x20000,
        _ => return None,
    })
}

#[derive(Clone, Copy)]
struct State {
    speaker: Speaker,
    gain: f32,
}
const DEFAULT: State = State {
    speaker: FRONT,
    gain: 1.0,
};
struct Change {
    at: u64,
    ramp: usize,
    target: [State; 16],
}
struct Scene {
    now: [State; 16],
    target: [State; 16],
    left: usize,
    changes: VecDeque<Change>,
    objects: Option<usize>,
}
impl Scene {
    fn metadata(&mut self, d: &DecodedAccessUnit, at: u64) -> Option<()> {
        for meta in &d.oamd {
            let Some(element) = &meta.object_element else {
                continue;
            };
            let bed = d.channel_labels.len();
            if meta.program_assignment.num_isf_objects != 0
                || meta.object_count != d.channel_count
                || element.object_data.len() != d.channel_count
                || bed > d.channel_count
            {
                return None;
            }
            self.objects = Some(d.channel_count - bed);
            let positions = meta.get_damf_pos();
            for (index, block) in element.md_update_info.block_update_info.iter().enumerate() {
                let mut target = [DEFAULT; 16];
                for (i, data) in element.object_data.iter().enumerate() {
                    let item = data.get(index)?;
                    let gain = item.object_basic_info.object_gain;
                    target[i].gain = if item.b_object_not_active || gain == -128 {
                        0.0
                    } else {
                        10f32.powf(gain as f32 / 20.0)
                    };
                    if i >= bed {
                        target[i].speaker = position(*positions.get(i)?.get(index)?);
                    }
                }
                let when = at
                    + meta.evo_sample_offset
                    + element.md_update_info.sample_offset as u64
                    + 32 * u64::from(block.block_offset_factor_bits);
                if self.changes.len() >= 256 {
                    return None;
                }
                let j = self.changes.partition_point(|c| c.at <= when);
                self.changes.insert(
                    j,
                    Change {
                        at: when,
                        ramp: block.ramp_duration as usize,
                        target,
                    },
                );
            }
        }
        Some(())
    }
    fn advance(&mut self, at: u64, channels: usize) {
        while self.changes.front().is_some_and(|c| c.at <= at) {
            let c = self.changes.pop_front().unwrap();
            self.target = c.target;
            self.left = c.ramp.max(1);
        }
        if self.left == 0 {
            return;
        }
        let k = 1. / self.left as f32;
        for i in 0..channels {
            let dst = &mut self.now[i];
            let t = self.target[i];
            dst.gain += (t.gain - dst.gain) * k;
            dst.speaker.x += (t.speaker.x - dst.speaker.x) * k;
            dst.speaker.y += (t.speaker.y - dst.speaker.y) * k;
            dst.speaker.z += (t.speaker.z - dst.speaker.z) * k;
        }
        self.left -= 1;
    }
}
pub struct Session {
    decoder: StreamDecoder,
    scene: Scene,
}
impl Session {
    fn decode(&mut self, data: &[u8], out: &mut Frame) -> Option<i32> {
        let frames = self.decoder.push_bytes(data).ok()?;
        if frames.is_empty() {
            return Some(0);
        }
        if frames.len() != 1 {
            return None;
        }
        let p = frames[0].presentations.iter().next()?;
        let d = p.decoded;
        if d.is_duplicate || d.sample_length == 0 {
            return Some(0);
        }
        let n = d.channel_count;
        if !(1..=16).contains(&n)
            || d.sample_length > 160
            || !matches!(d.sampling_frequency, 48000 | 96000 | 192000)
        {
            return None;
        }
        if p.presentation == 3 {
            self.scene.metadata(d, p.position.absolute_sample)?;
            // A seek can land on a restart frame before the first OAMD update.
            // Wait up to 100 ms instead of guessing which channels are objects.
            if self.scene.objects.is_none()
                && p.position.absolute_sample < d.sampling_frequency as u64 / 10
            {
                return Some(0);
            }
            if self.scene.objects? + d.channel_labels.len() != n {
                return None;
            }
        } else if d.channel_labels.len() != n {
            return None;
        }
        out.samples = d.sample_length as u32;
        out.channels = n as u32;
        out.rate = d.sampling_frequency;
        for (s, row) in d.pcm_data.get(..d.sample_length)?.iter().enumerate() {
            self.scene.advance(p.position.absolute_sample + s as u64, n);
            for (i, value) in row.iter().enumerate().take(n) {
                let obj = self.scene.now[i];
                out.pcm[s][i] = (*value as f32 * (1.0 / 8388608.0) * obj.gain).clamp(-1., 1.);
                if s == d.sample_length / 2 {
                    out.speakers[i] = obj.speaker;
                }
            }
        }
        for (i, label) in d.channel_labels.iter().enumerate() {
            out.speakers[i].kind = speaker(*label)?;
        }
        Some(1)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn prisma_thd_new(presentation: u32) -> *mut Session {
    catch_unwind(|| {
        let Ok(decoder) = StreamDecoder::for_presentation(presentation as usize) else {
            return std::ptr::null_mut();
        };
        Box::into_raw(Box::new(Session {
            decoder,
            scene: Scene {
                now: [DEFAULT; 16],
                target: [DEFAULT; 16],
                left: 0,
                changes: VecDeque::new(),
                objects: None,
            },
        }))
    })
    .unwrap_or(std::ptr::null_mut())
}

/// # Safety
/// Pass a live decoder, an accessible access unit, and a writable Frame.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn prisma_thd_decode(
    session: *mut Session,
    bytes: *const u8,
    len: usize,
    out: *mut Frame,
) -> i32 {
    if session.is_null() || out.is_null() || bytes.is_null() || !(8..=8190).contains(&len) {
        return -1;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe {
        (*session).decode(std::slice::from_raw_parts(bytes, len), &mut *out)
    }))
    .ok()
    .flatten()
    .unwrap_or(-1)
}

/// # Safety
/// Release a decoder returned by prisma_thd_new exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn prisma_thd_free(session: *mut Session) {
    if !session.is_null() {
        drop(unsafe { Box::from_raw(session) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn spatial_coordinates_and_ramp() {
        let target = State {
            speaker: position([1., -1., 1.]),
            gain: 0.,
        };
        let mut scene = Scene {
            now: [DEFAULT; 16],
            target: [DEFAULT; 16],
            left: 0,
            changes: VecDeque::from([Change {
                at: 2,
                ramp: 2,
                target: [target; 16],
            }]),
            objects: Some(1),
        };
        scene.advance(1, 1);
        assert_eq!(scene.now[0].gain, 1.);
        scene.advance(2, 1);
        assert_eq!(scene.now[0].gain, 0.5);
        assert_eq!(scene.now[0].speaker.z, 0.);
        scene.advance(3, 1);
        let s = scene.now[0].speaker;
        assert_eq!((s.kind, s.x, s.y, s.z), (1, 1., 1., 1.));
        assert_eq!(scene.now[0].gain, 0.);
    }
    #[test]
    fn invalid_inputs() {
        assert!(prisma_thd_new(4).is_null());
        let ptr = prisma_thd_new(0);
        let mut out: Frame = unsafe { std::mem::zeroed() };
        assert_eq!(
            unsafe { prisma_thd_decode(ptr, [0; 7].as_ptr(), 7, &mut out) },
            -1
        );
        unsafe { prisma_thd_free(ptr) };
    }
    #[test]
    fn access_units() {
        for presentation in [0, 2, 3] {
            let ptr = prisma_thd_new(presentation);
            let mut out: Frame = unsafe { std::mem::zeroed() };
            let mut data = &truehd::process::EXAMPLE_DATA[16..];
            let mut count = 0;
            while !data.is_empty() {
                let len = usize::from(u16::from_be_bytes([data[0], data[1]]) & 4095) * 2;
                assert_eq!(
                    unsafe { prisma_thd_decode(ptr, data.as_ptr(), len, &mut out) },
                    1
                );
                assert_eq!(
                    (out.channels, out.rate, out.speakers[0].kind),
                    (2, 48000, 2)
                );
                count += out.samples;
                data = &data[len..];
            }
            assert_eq!(count, 80);
            unsafe { prisma_thd_free(ptr) };
        }
    }
}
