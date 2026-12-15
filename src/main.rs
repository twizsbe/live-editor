//! Live editor, milestone 1 ("proof of plumbing").
//!
//! Shows both cameras side by side in a preview window and sends one of them
//! (plus the microphone) to OBS over SRT on this PC.
//!
//!   live-editor --list                 show camera names
//!   live-editor                        webcam + DroidCam picked automatically
//!   live-editor --on-air phone         send the phone instead of the webcam
//!   live-editor --test                 test patterns instead of cameras
//!
//! In OBS: add a Media Source, untick "Local File", and set Input to
//! srt://127.0.0.1:9000

mod output;
mod sources;

use std::fs::{self, File};
use std::io::Write;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use clap::{Parser, ValueEnum};
use gstreamer as gst;
use gstreamer::prelude::*;

use sources::{make, Source};

#[derive(Clone, Copy, PartialEq, ValueEnum)]
enum OnAir {
    Webcam,
    Phone,
}

#[derive(Parser)]
#[command(version, about = "Two cameras in, one feed out to OBS over SRT")]
struct Args {
    /// List the cameras this PC can see, then exit.
    #[arg(long)]
    list: bool,
    /// Part of the webcam's name (default: first camera that isn't DroidCam).
    #[arg(long)]
    webcam: Option<String>,
    /// Part of the phone camera's name (default: any camera named DroidCam).
    #[arg(long)]
    phone: Option<String>,
    /// Which camera goes to OBS.
    #[arg(long, value_enum, default_value = "webcam")]
    on_air: OnAir,
    /// Use moving test patterns instead of real cameras.
    #[arg(long)]
    test: bool,
    /// SRT port OBS connects to.
    #[arg(long, default_value_t = 9000)]
    port: u16,
    /// Video bitrate sent to OBS, in kbit/s.
    #[arg(long, default_value_t = 8000)]
    bitrate: u32,
    /// Video encoder: auto, nvh264enc (NVIDIA), mfh264enc, x264enc (CPU).
    #[arg(long, default_value = "auto")]
    encoder: String,
    /// Don't send the microphone.
    #[arg(long)]
    no_audio: bool,
    /// Don't open the preview window.
    #[arg(long)]
    no_preview: bool,
}

/// Prints a line and also appends it to logs/run-<start>.log.
struct Log {
    start: Instant,
    file: Mutex<Option<File>>,
}

impl Log {
    fn new() -> Self {
        let file = fs::create_dir_all("logs").ok().and_then(|_| {
            let secs = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_secs())
                .unwrap_or(0);
            File::create(format!("logs/run-{secs}.log")).ok()
        });
        Log { start: Instant::now(), file: Mutex::new(file) }
    }
    fn line(&self, msg: impl AsRef<str>) {
        let t = self.start.elapsed().as_secs();
        let line = format!("[{:02}:{:02}:{:02}] {}", t / 3600, t / 60 % 60, t % 60, msg.as_ref());
        println!("{line}");
        if let Some(f) = self.file.lock().unwrap().as_mut() {
            let _ = writeln!(f, "{line}");
        }
    }
}

fn main() {
    if let Err(e) = run() {
        eprintln!("\nERROR: {e:#}");
        std::process::exit(1);
    }
}

fn run() -> Result<()> {
    let args = Args::parse();
    gst::init().context("GStreamer is not installed correctly")?;

    if args.list {
        let cams = sources::list_cameras()?;
        if cams.is_empty() {
            println!("No cameras found.");
        }
        for c in cams {
            println!("  {}", c.display_name());
        }
        return Ok(());
    }

    let log = Arc::new(Log::new());
    log.line(format!("live-editor {} ({})", env!("CARGO_PKG_VERSION"), gst::version_string()));

    // --- choose cameras -----------------------------------------------------
    let (webcam, phone) = if args.test {
        (
            Source::TestPattern { pattern: "smpte".into() },
            Some(Source::TestPattern { pattern: "ball".into() }),
        )
    } else {
        let (auto_web, auto_phone) = match (&args.webcam, &args.phone) {
            (Some(_), Some(_)) => (None, None),
            _ => {
                let (w, p) = sources::auto_pick()?;
                (Some(w), p)
            }
        };
        let webcam = match &args.webcam {
            Some(n) => Source::LocalCamera { device_name: n.clone() },
            None => auto_web.unwrap(),
        };
        let phone = match &args.phone {
            Some(n) => Some(Source::LocalCamera { device_name: n.clone() }),
            None => auto_phone,
        };
        (webcam, phone)
    };
    log.line(format!("webcam: {}", webcam.label()));
    match &phone {
        Some(p) => log.line(format!("phone:  {}", p.label())),
        None => log.line("phone:  not found (is DroidCam running?) - continuing with webcam only"),
    }
    if args.on_air == OnAir::Phone && phone.is_none() {
        bail!("--on-air phone was asked for, but no phone camera was found");
    }

    // --- build the pipeline -------------------------------------------------
    let pipeline = gst::Pipeline::with_name("live-editor");

    let mut cams: Vec<(String, gst::Element)> = Vec::new();
    for (name, src) in [("webcam", Some(&webcam)), ("phone", phone.as_ref())] {
        let Some(src) = src else { continue };
        let bin = src.build(name)?;
        let tee = gst::ElementFactory::make("tee")
            .name(format!("{name}-tee"))
            .property("allow-not-linked", true)
            .build()?;
        pipeline.add_many([&bin, &tee])?;
        bin.link(&tee)?;
        cams.push((name.to_string(), tee));
    }

    // Output to OBS from the on-air camera.
    let encoder = output::pick_encoder(&args.encoder)?;
    log.line(format!("video encoder: {encoder}, {} kbit/s, 1080p{}", args.bitrate, sources::FPS));
    let out = output::build(
        &output::OutputSettings {
            port: args.port,
            bitrate_kbps: args.bitrate,
            encoder: encoder.clone(),
            audio: !args.no_audio,
        },
        &pipeline,
    )?;
    let on_air_name = if args.on_air == OnAir::Phone { "phone" } else { "webcam" };
    let on_air_tee = &cams.iter().find(|(n, _)| n == on_air_name).unwrap().1;
    on_air_tee.link(&out)?;
    log.line(format!("on air: {on_air_name}"));

    // Count frames going into the encoder, to report a steady 30 fps.
    let frames = Arc::new(AtomicU64::new(0));
    {
        let frames = frames.clone();
        out.static_pad("sink").unwrap().add_probe(gst::PadProbeType::BUFFER, move |_, _| {
            frames.fetch_add(1, Ordering::Relaxed);
            gst::PadProbeReturn::Ok
        });
    }

    // Tell the user when OBS connects or leaves.
    if let Some(srt) = pipeline.by_name("output").and_then(|b| {
        b.downcast::<gst::Bin>().ok()?.iterate_elements().into_iter().flatten()
            .find(|e| e.factory().map(|f| f.name() == "srtsink").unwrap_or(false))
    }) {
        let l = log.clone();
        srt.connect("caller-added", false, move |_| {
            l.line("OBS connected");
            None
        });
        let l = log.clone();
        srt.connect("caller-removed", false, move |_| {
            l.line("OBS disconnected");
            None
        });
    }

    // Preview window: both cameras side by side.
    if !args.no_preview {
        let comp = make("compositor")?;
        let pconv = make("videoconvert")?;
        let psink = gst::ElementFactory::make("autovideosink").property("sync", false).build()?;
        pipeline.add_many([&comp, &pconv, &psink])?;
        gst::Element::link_many([&comp, &pconv, &psink])?;
        for (i, (_, tee)) in cams.iter().enumerate() {
            // Leaky queue: if the preview falls behind it drops frames
            // instead of slowing down the feed to OBS.
            let q = gst::ElementFactory::make("queue")
                .property_from_str("leaky", "downstream")
                .property("max-size-buffers", 2u32)
                .build()?;
            pipeline.add(&q)?;
            tee.link(&q)?;
            let pad = comp.request_pad_simple("sink_%u").unwrap();
            pad.set_property("xpos", i as i32 * 960);
            pad.set_property("width", 960i32);
            pad.set_property("height", 540i32);
            q.static_pad("src").unwrap().link(&pad)?;
        }
    }

    // --- run ------------------------------------------------------------------
    let stop = Arc::new(AtomicBool::new(false));
    {
        let stop = stop.clone();
        ctrlc::set_handler(move || stop.store(true, Ordering::SeqCst))?;
    }

    pipeline.set_state(gst::State::Playing).context("could not start the cameras")?;
    log.line(format!("running. In OBS, add a Media Source with input srt://127.0.0.1:{}", args.port));
    log.line("press Ctrl+C here (or close the preview window) to stop");

    let bus = pipeline.bus().unwrap();
    let mut last_report = Instant::now();
    let mut last_frames = 0u64;
    let mut result = Ok(());
    while !stop.load(Ordering::SeqCst) {
        if let Some(msg) = bus.timed_pop(gst::ClockTime::from_mseconds(250)) {
            use gst::MessageView;
            match msg.view() {
                MessageView::Error(e) => {
                    let from = e.src().map(|s| s.path_string().to_string()).unwrap_or_default();
                    log.line(format!("ERROR from {from}: {} ({:?})", e.error(), e.debug()));
                    result = Err(anyhow::anyhow!("{}", e.error()));
                    break;
                }
                MessageView::Warning(w) => {
                    log.line(format!("warning: {} ({:?})", w.error(), w.debug()));
                }
                MessageView::Eos(_) => break,
                _ => {}
            }
        }
        if last_report.elapsed() >= Duration::from_secs(10) {
            let n = frames.load(Ordering::Relaxed);
            let fps = (n - last_frames) as f64 / last_report.elapsed().as_secs_f64();
            log.line(format!("sending {fps:.1} fps ({n} frames total)"));
            last_frames = n;
            last_report = Instant::now();
        }
    }

    log.line("stopping");
    let _ = pipeline.set_state(gst::State::Null);
    result
}
