use anyhow::{anyhow, Result};
use flate2::read::GzDecoder;
use serde_json::Value;
use std::io::Read;

pub struct ParsedToyBoxUpload {
    pub name: String,
    pub description: String,
    pub kind: String,
    pub version: i32,
    pub toybox_json: Value,
    pub screenshot_info: Option<String>,
    pub screenshot_bytes: Option<Vec<u8>>,
}

fn find_subslice(haystack: &[u8], needle: &[u8], from: usize) -> Option<usize> {
    if needle.is_empty() || from + needle.len() > haystack.len() {
        return None;
    }
    haystack[from..]
        .windows(needle.len())
        .position(|w| w == needle)
        .map(|pos| from + pos)
}

fn extract_boundary(data: &[u8], content_type: Option<&str>) -> Option<Vec<u8>> {
    if let Some(ct) = content_type {
        for part in ct.split(';') {
            let trimmed = part.trim();
            if let Some(rest) = trimmed
                .strip_prefix("boundary=")
                .or_else(|| trimmed.strip_prefix("BOUNDARY="))
            {
                let b = rest.trim().trim_matches('"');
                if !b.is_empty() {
                    return Some(b.as_bytes().to_vec());
                }
            }
        }
    }
    // Fallback: inspect first line "--<boundary>\r\n"
    if data.starts_with(b"--") {
        let end = data.iter().position(|&b| b == b'\r' || b == b'\n')?;
        if end > 2 {
            return Some(data[2..end].to_vec());
        }
    }
    None
}

fn trim_part_trailing_crlf(slice: &[u8]) -> &[u8] {
    if slice.ends_with(b"\r\n") {
        &slice[..slice.len() - 2]
    } else if slice.ends_with(b"\n") {
        &slice[..slice.len() - 1]
    } else {
        slice
    }
}

pub fn parse_di3_toybox_upload(
    raw_body: &[u8],
    content_type: Option<&str>,
) -> Result<ParsedToyBoxUpload> {
    let decompressed: Vec<u8> = if raw_body.len() >= 2 && raw_body[0] == 0x1F && raw_body[1] == 0x8B {
        let mut decoder = GzDecoder::new(raw_body);
        let mut out = Vec::new();
        decoder.read_to_end(&mut out)?;
        out
    } else {
        raw_body.to_vec()
    };

    // Case 1: Plain JSON upload directly (e.g. from desktop app or JSON API)
    if let Some(&first_non_ws) = decompressed.iter().find(|b| !b.is_ascii_whitespace()) {
        if first_non_ws == b'{' {
            let val: Value = serde_json::from_slice(&decompressed)?;
            return build_parsed_from_json(val, None, None);
        }
    }

    // Case 2: Disney Infinity multipart/vnd.disney.infinity.toybox+form-data
    let boundary = extract_boundary(&decompressed, content_type)
        .ok_or_else(|| anyhow!("Multipart boundary not found in Toy Box upload"))?;
    let mut delim = Vec::with_capacity(boundary.len() + 2);
    delim.extend_from_slice(b"--");
    delim.extend_from_slice(&boundary);

    let mut toybox_json: Option<Value> = None;
    let mut screenshot_info: Option<String> = None;
    let mut screenshot_bytes: Option<Vec<u8>> = None;

    let mut pos = 0;
    while let Some(start) = find_subslice(&decompressed, &delim, pos) {
        let after_delim = start + delim.len();
        if after_delim + 2 <= decompressed.len() && &decompressed[after_delim..after_delim + 2] == b"--" {
            break; // closing boundary --<boundary>--
        }
        let part_start = if after_delim + 2 <= decompressed.len()
            && &decompressed[after_delim..after_delim + 2] == b"\r\n"
        {
            after_delim + 2
        } else if after_delim + 1 <= decompressed.len() && decompressed[after_delim] == b'\n' {
            after_delim + 1
        } else {
            after_delim
        };

        let next_delim = find_subslice(&decompressed, &delim, part_start).unwrap_or(decompressed.len());
        let part = trim_part_trailing_crlf(&decompressed[part_start..next_delim]);

        let (hdr_bytes, body_bytes) = if let Some(sep) = find_subslice(part, b"\r\n\r\n", 0) {
            (&part[..sep], &part[sep + 4..])
        } else if let Some(sep) = find_subslice(part, b"\n\n", 0) {
            (&part[..sep], &part[sep + 2..])
        } else {
            pos = next_delim;
            continue;
        };

        let hdr_str = String::from_utf8_lossy(hdr_bytes).to_ascii_lowercase();
        if hdr_str.contains("name=screenshotinfo") || hdr_str.contains("name=\"screenshotinfo\"") {
            let s = String::from_utf8_lossy(body_bytes).trim().to_string();
            if !s.is_empty() {
                screenshot_info = Some(s);
            }
        } else if hdr_str.contains("name=screenshot") || hdr_str.contains("name=\"screenshot\"") {
            if !body_bytes.is_empty() {
                screenshot_bytes = Some(body_bytes.to_vec());
            }
        } else if hdr_str.contains("name=toybox") || hdr_str.contains("name=\"toybox\"") {
            let val: Value = serde_json::from_slice(body_bytes)
                .map_err(|e| anyhow!("Invalid JSON in 'toybox' part: {}", e))?;
            toybox_json = Some(val);
        }

        pos = next_delim;
    }

    let val = toybox_json.ok_or_else(|| anyhow!("'toybox' part not found in multipart upload"))?;
    build_parsed_from_json(val, screenshot_info, screenshot_bytes)
}

fn build_parsed_from_json(
    val: Value,
    screenshot_info: Option<String>,
    screenshot_bytes: Option<Vec<u8>>,
) -> Result<ParsedToyBoxUpload> {
    let name = val
        .get("name")
        .and_then(|v| v.as_str())
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| format!("Toy Box {}", chrono::Local::now().format("%Y-%m-%d %H:%M")));
    let description = val
        .get("desc")
        .and_then(|v| v.as_str())
        .unwrap_or("")
        .trim()
        .to_string();
    let kind = val
        .get("type")
        .and_then(|v| v.as_str())
        .unwrap_or("toybox")
        .to_string();
    let version = val.get("version").and_then(|v| v.as_i64()).unwrap_or(3) as i32;

    Ok(ParsedToyBoxUpload {
        name,
        description,
        kind,
        version,
        toybox_json: val,
        screenshot_info,
        screenshot_bytes,
    })
}
