//! Authoritative Toy & SKU Registry (`sku_database.json`).
//!
//! Maps physical NFC Model IDs to `DisneyInfinity3.exe` internal SKUs, categories,
//! icons (for local `.mtb` artwork loading), and LED theme RGB colors.
//!
//! Zero external dependencies: embeds the extracted `data/sku_database.json` by default
//! and supports merging external JSON overrides for modded/custom figures.

use std::collections::HashMap;
use std::fmt;
use std::fs;
use std::path::Path;

use crate::protocol::Pad;

/// Default authoritative SKU database extracted from `assets/presentation/virtualreaderpc_data.lua`.
pub const EMBEDDED_SKU_DB_JSON: &str = include_str!("../data/sku_database.json");

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum ToyCategory {
    Avatar,
    RoundDisc,
    HexDisc,
    PlaySet,
    ToyBoxGame,
}

impl ToyCategory {
    pub fn from_str_tag(s: &str) -> Option<Self> {
        match s {
            "avatar" => Some(ToyCategory::Avatar),
            "round_disc" => Some(ToyCategory::RoundDisc),
            "hex_disc" => Some(ToyCategory::HexDisc),
            "playset" => Some(ToyCategory::PlaySet),
            "toybox_game" => Some(ToyCategory::ToyBoxGame),
            _ => None,
        }
    }

    pub fn is_valid_on_pad(self, pad: Pad) -> bool {
        match self {
            ToyCategory::Avatar | ToyCategory::RoundDisc => {
                matches!(pad, Pad::Player1 | Pad::Player2)
            }
            ToyCategory::HexDisc | ToyCategory::PlaySet | ToyCategory::ToyBoxGame => {
                matches!(pad, Pad::Hex)
            }
        }
    }

    pub fn expected_pad_hint(self) -> &'static str {
        match self {
            ToyCategory::Avatar | ToyCategory::RoundDisc => "Player 1 or Player 2 Circle Pad",
            ToyCategory::HexDisc | ToyCategory::PlaySet | ToyCategory::ToyBoxGame => "Hex Pad",
        }
    }
}

impl fmt::Display for ToyCategory {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            ToyCategory::Avatar => write!(f, "Avatar"),
            ToyCategory::RoundDisc => write!(f, "Round Power Disc"),
            ToyCategory::HexDisc => write!(f, "Hex Power Disc"),
            ToyCategory::PlaySet => write!(f, "Play Set"),
            ToyCategory::ToyBoxGame => write!(f, "Toy Box Game"),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ToyEntry {
    pub model_id: u32,
    pub game_sku: u32,
    pub category: ToyCategory,
    pub internal_name: String,
    pub display_name: String,
    pub icon: String,
    pub franchise: String,
    pub led_rgb: [u8; 3],
    pub pc_supported: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PlacementCheck<'a> {
    Valid(&'a ToyEntry),
    WrongPad {
        entry: &'a ToyEntry,
        expected: &'static str,
    },
    UnsupportedOnPc(&'a ToyEntry),
    UnknownModel {
        model_id: u32,
    },
}

impl<'a> PlacementCheck<'a> {
    /// Recommended RGB LED color for visual hardware feedback on the pad.
    pub fn recommended_led_rgb(&self) -> [u8; 3] {
        match self {
            PlacementCheck::Valid(entry) => entry.led_rgb,
            PlacementCheck::WrongPad { .. } | PlacementCheck::UnsupportedOnPc(_) => [255, 140, 0], // Amber warning
            PlacementCheck::UnknownModel { .. } => [255, 30, 30], // Red unknown
        }
    }
}

/// In-memory lookup table of physical Model IDs -> `ToyEntry`.
#[derive(Debug, Clone, Default)]
pub struct SkuRegistry {
    by_model_id: HashMap<u32, ToyEntry>,
}

impl SkuRegistry {
    /// Load the embedded authoritative `sku_database.json`.
    pub fn load_embedded() -> Result<Self, String> {
        let mut reg = Self::default();
        reg.merge_json(EMBEDDED_SKU_DB_JSON)?;
        Ok(reg)
    }

    /// Load the embedded catalog and optionally merge a user/modpack override JSON file.
    pub fn load_with_override<P: AsRef<Path>>(override_path: P) -> Result<Self, String> {
        let mut reg = Self::load_embedded()?;
        let path = override_path.as_ref();
        if path.exists() {
            let text = fs::read_to_string(path)
                .map_err(|e| format!("Failed to read override SKU DB '{}': {e}", path.display()))?;
            reg.merge_json(&text)?;
        }
        Ok(reg)
    }

    /// Merge toy entries from a JSON string matching `sku_database.json`'s `"toys": [ ... ]` format.
    pub fn merge_json(&mut self, json: &str) -> Result<usize, String> {
        let toys_pos = json
            .find("\"toys\"")
            .ok_or_else(|| "Missing \"toys\" array in SKU database JSON".to_string())?;
        let arr_start = json[toys_pos..]
            .find('[')
            .map(|i| toys_pos + i + 1)
            .ok_or_else(|| "Missing '[' after \"toys\"".to_string())?;

        let bytes = json.as_bytes();
        let mut pos = arr_start;
        let mut count = 0usize;

        while pos < bytes.len() {
            // Skip whitespace and commas until '{' or ']'
            while pos < bytes.len() && matches!(bytes[pos], b' ' | b'\t' | b'\r' | b'\n' | b',') {
                pos += 1;
            }
            if pos >= bytes.len() || bytes[pos] == b']' {
                break;
            }
            if bytes[pos] != b'{' {
                return Err(format!("Unexpected token at byte {pos} in \"toys\" array"));
            }

            // Find matching '}' respecting string literals
            let obj_start = pos + 1;
            let mut depth = 1usize;
            let mut in_str = false;
            pos += 1;
            while pos < bytes.len() && depth > 0 {
                let b = bytes[pos];
                if b == b'"' && bytes[pos - 1] != b'\\' {
                    in_str = !in_str;
                } else if !in_str {
                    if b == b'{' {
                        depth += 1;
                    } else if b == b'}' {
                        depth -= 1;
                    }
                }
                pos += 1;
            }

            let obj_slice = &json[obj_start..pos - 1];
            let entry = parse_toy_object(obj_slice)?;
            self.by_model_id.insert(entry.model_id, entry);
            count += 1;
        }

        Ok(count)
    }

    pub fn len(&self) -> usize {
        self.by_model_id.len()
    }

    pub fn is_empty(&self) -> bool {
        self.by_model_id.is_empty()
    }

    pub fn resolve(&self, model_id: u32) -> Option<&ToyEntry> {
        self.by_model_id.get(&model_id)
    }

    /// Validate whether placing `model_id` on `pad` is supported and pad-compatible.
    pub fn validate_placement(&self, pad: Pad, model_id: u32) -> PlacementCheck<'_> {
        let Some(entry) = self.by_model_id.get(&model_id) else {
            return PlacementCheck::UnknownModel { model_id };
        };
        if !entry.pc_supported {
            return PlacementCheck::UnsupportedOnPc(entry);
        }
        if !entry.category.is_valid_on_pad(pad) {
            return PlacementCheck::WrongPad {
                entry,
                expected: entry.category.expected_pad_hint(),
            };
        }
        PlacementCheck::Valid(entry)
    }
}

// ============================================================================
// Minimal zero-dependency JSON field extractors for ToyEntry objects
// ============================================================================

fn extract_json_string(obj: &str, key: &str) -> Option<String> {
    let needle = format!("\"{key}\"");
    let start = obj.find(&needle)? + needle.len();
    let rest = &obj[start..];
    let colon = rest.find(':')?;
    let after = rest[colon + 1..].trim_start();
    if !after.starts_with('"') {
        return None;
    }
    let bytes = after.as_bytes();
    let mut i = 1;
    let mut out = String::new();
    while i < bytes.len() {
        let b = bytes[i];
        if b == b'\\' && i + 1 < bytes.len() {
            out.push(bytes[i + 1] as char);
            i += 2;
            continue;
        }
        if b == b'"' {
            return Some(out);
        }
        out.push(b as char);
        i += 1;
    }
    None
}

fn extract_json_u32(obj: &str, key: &str) -> Option<u32> {
    let needle = format!("\"{key}\"");
    let start = obj.find(&needle)? + needle.len();
    let rest = &obj[start..];
    let colon = rest.find(':')?;
    let after = rest[colon + 1..].trim_start();
    let digits: String = after.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse::<u32>().ok()
}

fn extract_json_bool(obj: &str, key: &str) -> Option<bool> {
    let needle = format!("\"{key}\"");
    let start = obj.find(&needle)? + needle.len();
    let rest = &obj[start..];
    let colon = rest.find(':')?;
    let after = rest[colon + 1..].trim_start();
    if after.starts_with("true") {
        Some(true)
    } else if after.starts_with("false") {
        Some(false)
    } else {
        None
    }
}

fn extract_json_rgb(obj: &str, key: &str) -> Option<[u8; 3]> {
    let needle = format!("\"{key}\"");
    let start = obj.find(&needle)? + needle.len();
    let rest = &obj[start..];
    let lbrack = rest.find('[')?;
    let rbrack = rest[lbrack + 1..].find(']')?;
    let inner = &rest[lbrack + 1..lbrack + 1 + rbrack];
    let parts: Vec<u8> = inner
        .split(',')
        .filter_map(|p| p.trim().parse::<u8>().ok())
        .collect();
    if parts.len() == 3 {
        Some([parts[0], parts[1], parts[2]])
    } else {
        None
    }
}

fn parse_toy_object(obj: &str) -> Result<ToyEntry, String> {
    let model_id = extract_json_u32(obj, "model_id")
        .ok_or_else(|| "Missing numeric model_id in toy entry".to_string())?;
    let game_sku = extract_json_u32(obj, "game_sku").unwrap_or(model_id);
    let cat_str = extract_json_string(obj, "category")
        .ok_or_else(|| format!("Missing category for model_id {model_id}"))?;
    let category = ToyCategory::from_str_tag(&cat_str)
        .ok_or_else(|| format!("Unknown category '{cat_str}' for model_id {model_id}"))?;
    let internal_name = extract_json_string(obj, "internal_name").unwrap_or_default();
    let display_name = extract_json_string(obj, "display_name")
        .unwrap_or_else(|| format!("Toy #{model_id}"));
    let icon = extract_json_string(obj, "icon").unwrap_or_default();
    let franchise = extract_json_string(obj, "franchise").unwrap_or_else(|| "Disney".to_string());
    let led_rgb = extract_json_rgb(obj, "led_rgb").unwrap_or([0, 160, 255]);
    let pc_supported = extract_json_bool(obj, "pc_supported").unwrap_or(true);

    Ok(ToyEntry {
        model_id,
        game_sku,
        category,
        internal_name,
        display_name,
        icon,
        franchise,
        led_rgb,
        pc_supported,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_load_embedded_catalog_and_resolve_real_ps4_toys() {
        let reg = SkuRegistry::load_embedded().expect("embedded SKU DB should parse");
        assert!(reg.len() >= 300, "expected full 3.0 catalog, got {}", reg.len());

        // Real PS4 captures verified in Phase 0:
        let anakin = reg.resolve(1_000_200).expect("Anakin (1000200)");
        assert_eq!(anakin.category, ToyCategory::Avatar);
        assert!(anakin.internal_name.contains("Anakin"));

        let ahsoka = reg.resolve(1_000_203).expect("Ahsoka (1000203)");
        assert_eq!(ahsoka.category, ToyCategory::Avatar);
        assert!(ahsoka.internal_name.contains("Ahsoka"));

        let tcw = reg.resolve(2_000_202).expect("Twilight of the Republic (2000202)");
        assert_eq!(tcw.category, ToyCategory::PlaySet);
        assert_eq!(tcw.internal_name, "IGP_PLAYSET_TheCloneWars");
    }

    #[test]
    fn test_pad_validation_and_unknown_handling() {
        let reg = SkuRegistry::load_embedded().unwrap();

        // Anakin on P1 -> Valid
        assert!(matches!(
            reg.validate_placement(Pad::Player1, 1_000_200),
            PlacementCheck::Valid(_)
        ));
        // Anakin on Hex -> WrongPad (Amber LED)
        let wrong = reg.validate_placement(Pad::Hex, 1_000_200);
        assert!(matches!(wrong, PlacementCheck::WrongPad { .. }));
        assert_eq!(wrong.recommended_led_rgb(), [255, 140, 0]);

        // Play Set on Hex -> Valid
        assert!(matches!(
            reg.validate_placement(Pad::Hex, 2_000_202),
            PlacementCheck::Valid(_)
        ));
        // Unknown Model ID -> UnknownModel (Red LED)
        let unk = reg.validate_placement(Pad::Player1, 9_999_999);
        assert!(matches!(unk, PlacementCheck::UnknownModel { model_id: 9_999_999 }));
        assert_eq!(unk.recommended_led_rgb(), [255, 30, 30]);
    }

    #[test]
    fn test_override_merge_supports_custom_modded_and_unsupported_toys() {
        let mut reg = SkuRegistry::load_embedded().unwrap();
        let custom = r#"{
          "toys": [
            {
              "model_id": 1000999,
              "game_sku": 1000999,
              "category": "avatar",
              "internal_name": "MOD_CustomHero",
              "display_name": "Custom Hero",
              "icon": "HUD_PlayerIcons_Custom",
              "franchise": "Disney",
              "led_rgb": [255, 0, 255],
              "pc_supported": true
            },
            {
              "model_id": 1000998,
              "game_sku": 1000998,
              "category": "avatar",
              "internal_name": "DOR_Dory",
              "display_name": "Dory",
              "icon": "",
              "franchise": "Pixar",
              "led_rgb": [0, 120, 255],
              "pc_supported": false
            }
          ]
        }"#;
        assert_eq!(reg.merge_json(custom).unwrap(), 2);
        assert!(matches!(
            reg.validate_placement(Pad::Player1, 1_000_999),
            PlacementCheck::Valid(_)
        ));
        assert!(matches!(
            reg.validate_placement(Pad::Player1, 1_000_998),
            PlacementCheck::UnsupportedOnPc(_)
        ));
    }
}
