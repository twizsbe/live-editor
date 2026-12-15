//! The hand-off to OBS: H.264 video (+ optional AAC mic audio) in an MPEG-TS
//! stream, served over SRT on this PC. OBS connects to it as a Media Source.

use anyhow::{anyhow, Result};
use gstreamer as gst;
use gstreamer::prelude::*;

use crate::sources::{make, FPS};

pub struct OutputSettings {
    pub port: u16,
    pub bitrate_kbps: u32,
    pub encoder: String,
    pub audio: bool,
}

/// Picks the H.264 encoder: the NVIDIA one if it works, otherwise the CPU one.
pub fn pick_encoder(wanted: &str) -> Result<String> {
    let candidates: Vec<&str> = match wanted {
        "auto" => vec!["nvh264enc", "mfh264enc", "x264enc"],
        other => vec![other],
    };
    for c in &candidates {
        if let Some(f) = gst::ElementFactory::find(c) {
            // nvh264enc exists even without an NVIDIA card; make sure it loads.
            if f.create().build().is_ok() {
                return Ok(c.to_string());
            }
        }
    }
    Err(anyhow!("none of these video encoders are available: {candidates:?}"))
}

fn set_if_exists(el: &gst::Element, name: &str, value: &str) {
    if el.find_property(name).is_some() {
        el.set_property_from_str(name, value);
    }
}

/// Builds the output bin. Its `sink` pad takes the raw video that goes on air.
pub fn build(s: &OutputSettings, pipeline: &gst::Pipeline) -> Result<gst::Element> {
    let bin = gst::Bin::with_name("output");
    let gop = (FPS * 2).to_string(); // a keyframe every 2 seconds
    let bitrate = s.bitrate_kbps.to_string();

    let queue = gst::ElementFactory::make("queue")
        .property("max-size-time", 2_000_000_000u64)
        .property("max-size-buffers", 0u32)
        .property("max-size-bytes", 0u32)
        .build()?;
    let enc = make(&s.encoder)?;
    match s.encoder.as_str() {
        "nvh264enc" => {
            set_if_exists(&enc, "preset", "p4");
            set_if_exists(&enc, "tune", "ultra-low-latency");
            set_if_exists(&enc, "rc-mode", "cbr");
            set_if_exists(&enc, "bitrate", &bitrate);
            set_if_exists(&enc, "gop-size", &gop);
            set_if_exists(&enc, "bframes", "0");
            set_if_exists(&enc, "zerolatency", "true");
        }
        "mfh264enc" => {
            set_if_exists(&enc, "bitrate", &bitrate);
            set_if_exists(&enc, "gop-size", &gop);
            set_if_exists(&enc, "low-latency", "true");
            set_if_exists(&enc, "bframes", "0");
        }
        "x264enc" => {
            set_if_exists(&enc, "tune", "zerolatency");
            set_if_exists(&enc, "speed-preset", "veryfast");
            set_if_exists(&enc, "bitrate", &bitrate);
            set_if_exists(&enc, "key-int-max", &gop);
        }
        _ => {}
    }
    let parse = make("h264parse")?;
    parse.set_property("config-interval", -1i32); // repeat headers so OBS can join any time
    let mux = make("mpegtsmux")?;
    set_if_exists(&mux, "alignment", "7");
    let sink = gst::ElementFactory::make("srtsink")
        .property("uri", format!("srt://:{}?mode=listener", s.port))
        .property("wait-for-connection", false) // keep running while OBS is closed
        .property("latency", 120i32)
        .build()
        .map_err(|_| anyhow!("GStreamer element 'srtsink' is missing"))?;

    bin.add_many([&queue, &enc, &parse, &mux, &sink])?;
    gst::Element::link_many([&queue, &enc, &parse, &mux, &sink])?;

    if s.audio {
        add_mic(&bin, &mux)?;
    }

    let ghost = gst::GhostPad::with_target(&queue.static_pad("sink").unwrap())?;
    ghost.set_property("name", "sink");
    bin.add_pad(&ghost)?;
    pipeline.add(&bin)?;
    Ok(bin.upcast())
}

/// Default Windows microphone -> AAC -> into the same stream.
fn add_mic(bin: &gst::Bin, mux: &gst::Element) -> Result<()> {
    let src = if gst::ElementFactory::find("wasapi2src").is_some() {
        make("wasapi2src")?
    } else {
        make("autoaudiosrc")?
    };
    let aac = ["mfaacenc", "avenc_aac", "fdkaacenc", "voaacenc"]
        .iter()
        .find(|f| gst::ElementFactory::find(f).is_some())
        .ok_or_else(|| anyhow!("no AAC audio encoder found; run with --no-audio"))?;
    let convert = make("audioconvert")?;
    let resample = make("audioresample")?;
    let caps = gst::ElementFactory::make("capsfilter")
        .property(
            "caps",
            gst::Caps::builder("audio/x-raw")
                .field("rate", 48000i32)
                .field("channels", 2i32)
                .build(),
        )
        .build()?;
    let queue = make("queue")?;
    let enc = make(aac)?;
    set_if_exists(&enc, "bitrate", "160000");
    let parse = make("aacparse")?;
    bin.add_many([&src, &convert, &resample, &caps, &queue, &enc, &parse])?;
    gst::Element::link_many([&src, &convert, &resample, &caps, &queue, &enc, &parse, mux])?;
    println!("[audio] microphone on, encoder {aac}");
    Ok(())
}
