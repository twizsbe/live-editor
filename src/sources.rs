//! Camera sources.
//!
//! Every camera is a `Source`: something that can build a GStreamer element
//! producing raw video. The rest of the app never cares where the video comes
//! from, so a remote phone over SRT (planned for v2) is just one more variant
//! here, not a redesign.

use anyhow::{anyhow, Context, Result};
use gstreamer as gst;
use gstreamer::prelude::*;

/// Size and frame rate every camera is converted to before anything else
/// touches it, so cameras with different native modes line up.
pub const WIDTH: i32 = 1920;
pub const HEIGHT: i32 = 1080;
pub const FPS: i32 = 30;

#[derive(Debug, Clone)]
pub enum Source {
    /// A camera Windows sees as a webcam (USB webcam, DroidCam, Camo...).
    LocalCamera { device_name: String },
    /// A generated test picture, for testing without cameras.
    TestPattern { pattern: String },
    // v2: RemoteSrt { uri: String }  (phone over cellular via Larix etc.)
}

impl Source {
    pub fn label(&self) -> String {
        match self {
            Source::LocalCamera { device_name } => device_name.clone(),
            Source::TestPattern { pattern } => format!("test pattern ({pattern})"),
        }
    }

    /// Builds a bin with one `src` pad that outputs raw video at
    /// WIDTH x HEIGHT, FPS frames per second.
    pub fn build(&self, name: &str) -> Result<gst::Element> {
        let bin = gst::Bin::with_name(name);

        let src = match self {
            Source::LocalCamera { device_name } => find_camera(device_name)?
                .create_element(Some(&format!("{name}-device")))
                .context("could not open the camera")?,
            Source::TestPattern { pattern } => gst::ElementFactory::make("videotestsrc")
                .property("is-live", true)
                .property_from_str("pattern", pattern)
                .build()?,
        };

        // Decode in case the camera sends MJPEG, then normalise size and rate.
        let decode = make("decodebin")?;
        let convert = make("videoconvert")?;
        let scale = make("videoscale")?;
        let rate = make("videorate")?;
        let caps = gst::ElementFactory::make("capsfilter")
            .property(
                "caps",
                gst::Caps::builder("video/x-raw")
                    .field("format", "NV12")
                    .field("width", WIDTH)
                    .field("height", HEIGHT)
                    .field("framerate", gst::Fraction::new(FPS, 1))
                    .field("pixel-aspect-ratio", gst::Fraction::new(1, 1))
                    .build(),
            )
            .build()?;

        bin.add_many([&src, &decode, &convert, &scale, &rate, &caps])?;
        src.link(&decode)?;
        gst::Element::link_many([&convert, &scale, &rate, &caps])?;

        // decodebin creates its output pad once it knows the camera's format.
        let convert_weak = convert.downgrade();
        decode.connect_pad_added(move |_, pad| {
            let Some(convert) = convert_weak.upgrade() else { return };
            let is_video = pad
                .current_caps()
                .and_then(|c| c.structure(0).map(|s| s.name().starts_with("video/")))
                .unwrap_or(true);
            let sink = convert.static_pad("sink").unwrap();
            if is_video && !sink.is_linked() {
                if let Err(e) = pad.link(&sink) {
                    eprintln!("[camera] could not link decoder: {e:?}");
                }
            }
        });

        let ghost = gst::GhostPad::with_target(&caps.static_pad("src").unwrap())?;
        ghost.set_property("name", "src");
        bin.add_pad(&ghost)?;
        Ok(bin.upcast())
    }
}

pub fn make(factory: &str) -> Result<gst::Element> {
    gst::ElementFactory::make(factory)
        .build()
        .with_context(|| format!("GStreamer element '{factory}' is missing"))
}

/// All video capture devices the system can see.
pub fn list_cameras() -> Result<Vec<gst::Device>> {
    let monitor = gst::DeviceMonitor::new();
    monitor.add_filter(Some("Video/Source"), None);
    monitor.start().context("could not scan for cameras")?;
    let devices: Vec<gst::Device> = monitor.devices().into_iter().collect();
    monitor.stop();

    // On Windows the same camera can show up once per capture API; prefer
    // Media Foundation entries and drop duplicates by name.
    let mut out: Vec<gst::Device> = Vec::new();
    for d in devices {
        let name = d.display_name();
        if let Some(i) = out.iter().position(|o| o.display_name() == name) {
            if device_api(&d) == "mediafoundation" {
                out[i] = d;
            }
        } else {
            out.push(d);
        }
    }
    Ok(out)
}

fn device_api(d: &gst::Device) -> String {
    d.properties()
        .and_then(|p| p.get::<String>("device.api").ok())
        .unwrap_or_default()
}

/// Finds a camera whose name contains `wanted` (case does not matter).
fn find_camera(wanted: &str) -> Result<gst::Device> {
    let cams = list_cameras()?;
    let w = wanted.to_lowercase();
    cams.into_iter()
        .find(|d| d.display_name().to_lowercase().contains(&w))
        .ok_or_else(|| anyhow!("no camera matching \"{wanted}\" (run with --list to see names)"))
}

/// Picks the webcam and phone automatically: anything with "droidcam" in its
/// name is the phone, the first other camera is the webcam.
pub fn auto_pick() -> Result<(Source, Option<Source>)> {
    let names: Vec<String> = list_cameras()?
        .iter()
        .map(|d| d.display_name().to_string())
        .collect();
    let is_phone = |n: &String| n.to_lowercase().contains("droidcam");
    let webcam = names
        .iter()
        .find(|n| !is_phone(n))
        .ok_or_else(|| anyhow!("no webcam found (is it plugged in?)"))?;
    let phone = names.iter().find(|n| is_phone(n));
    Ok((
        Source::LocalCamera { device_name: webcam.clone() },
        phone.map(|p| Source::LocalCamera { device_name: p.clone() }),
    ))
}
