use pixelforge::*;
use std::{
    io::Write,
    time::{Duration, Instant},
};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let n: usize = std::env::args().nth(1).unwrap().parse()?;
    let ctx = VideoContextBuilder::new()
        .app_name("readback-test")
        .enable_validation(false)
        .require_encode(Codec::H265)
        .build()?;
    let cfg = EncodeConfig::h265(3840, 2160)
        .with_bit_depth(BitDepth::Ten)
        .with_color(StreamColor::Hdr10 {
            range: ColorRange::Limited,
        })
        .with_frame_rate(60, 1)
        .with_gop_size(60)
        .with_rate_control(RateControl::Cbr { bitrate: 150000000 })
        .with_virtual_buffer_size_ms(16)
        .with_initial_virtual_buffer_size_ms(16)
        .with_encoder_tuning_mode(EncoderTuningMode::LowLatency);
    let mut enc = Encoder::new(ctx, cfg)?;
    let mut img = YuvUploader::for_encoder(&enc)?;
    let len = 3840 * 2160 * 3;
    let mut data = vec![0u8; len + 32 * n];
    for (i, word) in data.chunks_exact_mut(2).enumerate() {
        let x = i % 3840;
        let y = i / 3840;
        let value = if y < 2160 {
            64 + (((x / 4) ^ (y / 4)) % 872)
        } else {
            512 + (x / 8) % 100
        };
        word.copy_from_slice(&(value as u16).to_le_bytes());
    }
    let mut out =
        std::io::BufWriter::with_capacity(1024 * 1024, std::fs::File::create("clip.hevc")?);
    let mut stats = Vec::with_capacity(n);
    let mut q = std::collections::VecDeque::new();
    let start = Instant::now();
    for i in 0..n {
        std::thread::sleep(
            (start + Duration::from_nanos(1000000000 * i as u64 / 60))
                .saturating_duration_since(Instant::now()),
        );
        img.upload(YuvLayout::I420P10, &data[i * 32..i * 32 + len])?;
        q.push_back(enc.submit(Frame::image(img.source()))?);
        if i + 1 == n {
            enc.flush()?;
        }
        while q.len() > if i + 1 == n { 0 } else { 1 } {
            let p = pollster::block_on(q.pop_front().unwrap())?;
            stats.push((
                p.data.len(),
                p.stats.gpu_time_ns.unwrap_or(0),
                p.stats.wall_latency_ns,
                p.stats.frame_latency_ns,
            ));
            out.write_all(&p.data)?;
        }
    }
    out.flush()?;
    eprintln!("elapsed_ms={}", start.elapsed().as_millis());
    drop(enc);
    for (sz, g, w, f) in stats {
        println!("{sz} {g} {w} {f}");
    }
    Ok(())
}
