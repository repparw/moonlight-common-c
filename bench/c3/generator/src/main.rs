mod session {
    pub struct SessionKeyData {
        pub remote_input_key: Vec<u8>,
        pub remote_input_key_id: i64,
    }
    pub type SessionKeysReceiver = tokio::sync::watch::Receiver<SessionKeyData>;
    pub mod stream {
        pub mod video {
            pub mod packetizer;
            pub mod shard_batch;
        }
    }
}
use session::stream::video::packetizer::{FrameType, Packetizer};
use std::io::Write;
fn main() {
    let (_, rx) = tokio::sync::watch::channel(session::SessionKeyData {
        remote_input_key: vec![0x42; 16],
        remote_input_key_id: 1,
    });
    let mut p = Packetizer::new(false, rx);
    let mut seq = 1;
    let mut out = std::io::BufWriter::new(std::fs::File::create_new("packets.bin").unwrap());
    // Match the measured access unit lengths without requiring a hardware encoder.
    // These NAL prefixes are for the depacketizer only. The body is synthetic.
    let key: &[u8] = &[
        0, 0, 0, 1, 64, 1, 12, 1, 255, 255, 2, 32, 0, 0, 3, 0, 144, 0, 0, 3, 0, 0, 3, 0, 153, 151,
        2, 64, 0, 0, 0, 1, 66, 1, 1, 2, 32, 0, 0, 3, 0, 144, 0, 0, 3, 0, 0, 3, 0, 153, 160, 1, 224,
        32, 2, 32, 124, 75, 101, 151, 146, 66, 17, 163, 1, 106, 18, 32, 19, 192, 64, 0, 0, 0, 1,
        68, 1, 224, 247, 192, 204, 144, 0, 0, 0, 1, 38, 1,
    ];
    let predicted: &[u8] = &[0, 0, 0, 1, 2, 1];
    let video = std::env::args()
        .nth(1)
        .map(|file| std::fs::read(file).unwrap());
    let mut offset = 0;
    let mut count = 0;
    for (i, line) in std::fs::read_to_string("sizes.txt")
        .unwrap()
        .lines()
        .enumerate()
    {
        let len: usize = line.parse().unwrap();
        let mut filler = vec![0x55; len];
        let prefix = if i % 60 == 0 { key } else { predicted };
        filler[..prefix.len()].copy_from_slice(prefix);
        let data = if let Some(b) = &video {
            &b[offset..offset + len]
        } else {
            &filler[..]
        };
        let frame = (i + 1) as u32;
        let ty = if i % 60 == 0 {
            FrameType::Key
        } else {
            FrameType::Predicted
        };
        let batch = p
            .packetize(data, ty, 1392, 2, 20, frame, &mut seq, frame * 1500, 0)
            .unwrap();
        assert_eq!(batch.shard_size(), 1408);
        out.write_all(batch.as_bytes()).unwrap();
        count += batch.shard_count();
        offset += len;
    }
    out.flush().unwrap();
    assert_eq!(count, 49287);
    if let Some(b) = video {
        assert_eq!(offset, b.len());
    }
}
