//! Debug Adapter Protocol framing on stdin and stdout.

use serde_json::Value;
use std::io::{self, BufRead, Write};

/// Reads one `Content-Length` framed message. None at the end of the stream. Err
/// for a frame that is not a message. The stream stays usable.
pub fn read_frame(r: &mut impl BufRead) -> Option<Result<Value, String>> {
    let mut len = None;
    loop {
        let mut line = Vec::new();
        match r.read_until(b'\n', &mut line) {
            Ok(0) | Err(_) => return None,
            Ok(_) => {}
        }
        let line = String::from_utf8_lossy(&line);
        let line = line.trim();
        if line.is_empty() {
            break;
        }
        // A stray body with no newline shares a line with the next header, so
        // search the whole line.
        if let Some(at) = line.find("Content-Length:") {
            len = line[at + "Content-Length:".len()..].trim().parse().ok();
        }
    }
    let Some(len) = len else {
        return Some(Err("a header block with no usable Content-Length".into()));
    };
    let mut body = vec![0; len];
    r.read_exact(&mut body).ok()?;
    Some(serde_json::from_slice(&body).map_err(|e| format!("a body that is not JSON ({e})")))
}

pub fn write_frame(msg: &Value) {
    let body = msg.to_string();
    let mut out = io::stdout().lock();
    let _ = write!(out, "Content-Length: {}\r\n\r\n{body}", body.len());
    let _ = out.flush();
}
