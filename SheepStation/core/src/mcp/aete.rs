//! Pure-Rust decoder for classic Mac OS `'aete'` AppleScript terminology resources
//! and `'scsz'` scripting-size flags (Inside Macintosh: IAC Chapter 8).

use std::collections::BTreeMap;

use serde::Serialize;

use crate::hfs_classic::parse_resource_fork;
use crate::hfs_receipt::be16;
use crate::mac_roman;

/// `kAESupportsDynamicTerminology` bit in the `'scsz'` resource flags word.
pub const SCSZ_DYNAMIC_TERMINOLOGY_FLAG: u16 = 0x8000;
/// Resource Manager `resCompressed` attribute bit (`0x01`).
pub const RES_COMPRESSED: u8 = 0x01;

/// Parsed `'aete'` resource payload.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteDictionary {
    pub major_version: u8,
    pub minor_version: u8,
    pub language_code: i16,
    pub script_code: i16,
    pub suites: Vec<AeteSuite>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteSuite {
    pub name: String,
    pub description: String,
    pub id: String,
    pub level: u16,
    pub version: u16,
    pub events: Vec<AeteEvent>,
    pub classes: Vec<AeteClass>,
    pub comparisons: Vec<AeteComparison>,
    pub enumerations: Vec<AeteEnumeration>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteEvent {
    pub name: String,
    pub description: String,
    pub class: String,
    pub id: String,
    pub reply: AeteReply,
    pub direct_param: AeteDirectParam,
    pub params: Vec<AeteParam>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteReply {
    #[serde(rename = "type")]
    pub value_type: String,
    pub description: String,
    pub flags: u16,
    pub required: bool,
    pub list: bool,
    pub enumerated: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteDirectParam {
    #[serde(rename = "type")]
    pub value_type: String,
    pub description: String,
    pub flags: u16,
    pub optional: bool,
    pub list: bool,
    pub enumerated: bool,
    pub changes_state: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteParam {
    pub name: String,
    pub keyword: String,
    #[serde(rename = "type")]
    pub value_type: String,
    pub description: String,
    pub flags: u16,
    pub optional: bool,
    pub list: bool,
    pub enumerated: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteClass {
    pub name: String,
    pub id: String,
    pub description: String,
    pub properties: Vec<AeteProperty>,
    pub elements: Vec<AeteElement>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteProperty {
    pub name: String,
    pub id: String,
    #[serde(rename = "type")]
    pub value_type: String,
    pub description: String,
    pub flags: u16,
    pub read_write: bool,
    pub list: bool,
    pub enumerated: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteElement {
    pub class: String,
    pub key_forms: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteComparison {
    pub name: String,
    pub id: String,
    pub description: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteEnumeration {
    pub id: String,
    pub enumerators: Vec<AeteEnumerator>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteEnumerator {
    pub name: String,
    pub id: String,
    pub description: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct AeteResourceEntry {
    pub resource_id: i16,
    pub major_version: u8,
    pub minor_version: u8,
    pub language_code: i16,
    pub script_code: i16,
    pub suites: Vec<AeteSuite>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct ScriptDictionaryReport {
    pub has_aete: bool,
    pub dynamic_terminology: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub note: Option<String>,
    pub dictionaries: Vec<AeteResourceEntry>,
}

struct Cursor<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> Cursor<'a> {
    fn new(data: &'a [u8]) -> Self {
        Self { data, pos: 0 }
    }

    fn remaining(&self) -> usize {
        self.data.len().saturating_sub(self.pos)
    }

    fn read_bytes(&mut self, len: usize, what: &str) -> Result<&'a [u8], String> {
        let end = self
            .pos
            .checked_add(len)
            .filter(|&e| e <= self.data.len())
            .ok_or_else(|| format!("truncated 'aete' resource while reading {what} at offset {}", self.pos))?;
        let slice = &self.data[self.pos..end];
        self.pos = end;
        Ok(slice)
    }

    fn read_u8(&mut self, what: &str) -> Result<u8, String> {
        Ok(self.read_bytes(1, what)?[0])
    }

    fn read_u16(&mut self, what: &str) -> Result<u16, String> {
        let s = self.read_bytes(2, what)?;
        Ok(u16::from_be_bytes([s[0], s[1]]))
    }

    fn read_i16(&mut self, what: &str) -> Result<i16, String> {
        let s = self.read_bytes(2, what)?;
        Ok(i16::from_be_bytes([s[0], s[1]]))
    }

    fn read_fourcc(&mut self, what: &str) -> Result<String, String> {
        let s = self.read_bytes(4, what)?;
        Ok(mac_roman::decode(s))
    }

    /// Read a Pascal string without trailing word alignment (used when another pstring follows).
    fn read_pstring_unaligned(&mut self, what: &str) -> Result<String, String> {
        let len = self.read_u8(what)? as usize;
        let bytes = self.read_bytes(len, what)?;
        Ok(mac_roman::decode(bytes))
    }

    /// Read a Pascal string and word-align (`pos += pos & 1`) when not already at EOF.
    fn read_pstring_aligned(&mut self, what: &str) -> Result<String, String> {
        let len = self.read_u8(what)? as usize;
        let bytes = self.read_bytes(len, what)?;
        // In Apple's `AEUserTermTypes.r` `'aete'` template, `align word;` precedes 2/4-byte fields.
        if (self.pos & 1) != 0 && self.pos < self.data.len() {
            self.pos += 1;
        }
        Ok(mac_roman::decode(bytes))
    }

    /// Read a signed 16-bit item count and bound it against remaining input before allocating.
    fn read_bounded_count(&mut self, min_entry_bytes: usize, what: &str) -> Result<usize, String> {
        let raw = self.read_i16(what)?;
        if raw < 0 {
            return Err(format!("negative 'aete' count {raw} for {what}"));
        }
        let count = raw as usize;
        let needed = count.saturating_mul(min_entry_bytes);
        if needed > self.remaining() {
            return Err(format!(
                "'aete' {what} count ({count}) exceeds remaining bytes ({})",
                self.remaining()
            ));
        }
        Ok(count)
    }
}

/// Parse one classic `'aete'` resource payload (Inside Macintosh: IAC Ch. 8).
pub fn parse_aete(data: &[u8]) -> Result<AeteDictionary, String> {
    if data.len() < 8 {
        return Err(format!(
            "truncated 'aete' header: expected at least 8 bytes, got {}",
            data.len()
        ));
    }
    let mut cur = Cursor::new(data);
    let major_version = cur.read_u8("major_version")?;
    let minor_version = cur.read_u8("minor_version")?;
    let language_code = cur.read_i16("language_code")?;
    let script_code = cur.read_i16("script_code")?;
    let suite_count = cur.read_bounded_count(18, "suites")?;

    let mut suites = Vec::with_capacity(suite_count);
    for _ in 0..suite_count {
        // `AEUserTermTypes.r` has no `align word;` between suite name and suite description.
        let name = cur.read_pstring_unaligned("suite name")?;
        let description = cur.read_pstring_aligned("suite description")?;
        let id = cur.read_fourcc("suite id")?;
        let level = cur.read_u16("suite level")?;
        let version = cur.read_u16("suite version")?;

        let event_count = cur.read_bounded_count(28, "events")?;
        let mut events = Vec::with_capacity(event_count);
        for _ in 0..event_count {
            // `AEUserTermTypes.r` has no `align word;` between event name and event description.
            let ev_name = cur.read_pstring_unaligned("event name")?;
            let ev_desc = cur.read_pstring_aligned("event description")?;
            let ev_class = cur.read_fourcc("event class")?;
            let ev_id = cur.read_fourcc("event id")?;

            let reply_type = cur.read_fourcc("reply type")?;
            let reply_desc = cur.read_pstring_aligned("reply description")?;
            let reply_flags = cur.read_u16("reply flags")?;
            let reply = AeteReply {
                value_type: reply_type,
                description: reply_desc,
                flags: reply_flags,
                required: (reply_flags & 0x8000) != 0,
                list: (reply_flags & 0x4000) != 0,
                enumerated: (reply_flags & 0x2000) != 0,
            };

            let dp_type = cur.read_fourcc("direct param type")?;
            let dp_desc = cur.read_pstring_aligned("direct param description")?;
            let dp_flags = cur.read_u16("direct param flags")?;
            let direct_param = AeteDirectParam {
                value_type: dp_type,
                description: dp_desc,
                flags: dp_flags,
                optional: (dp_flags & 0x8000) != 0,
                list: (dp_flags & 0x4000) != 0,
                enumerated: (dp_flags & 0x2000) != 0,
                changes_state: (dp_flags & 0x1000) != 0,
            };

            let param_count = cur.read_bounded_count(14, "event parameters")?;
            let mut params = Vec::with_capacity(param_count);
            for _ in 0..param_count {
                let p_name = cur.read_pstring_aligned("parameter name")?;
                let p_keyword = cur.read_fourcc("parameter keyword")?;
                let p_type = cur.read_fourcc("parameter type")?;
                let p_desc = cur.read_pstring_aligned("parameter description")?;
                let p_flags = cur.read_u16("parameter flags")?;
                params.push(AeteParam {
                    name: p_name,
                    keyword: p_keyword,
                    value_type: p_type,
                    description: p_desc,
                    flags: p_flags,
                    optional: (p_flags & 0x8000) != 0,
                    list: (p_flags & 0x4000) != 0,
                    enumerated: (p_flags & 0x2000) != 0,
                });
            }

            events.push(AeteEvent {
                name: ev_name,
                description: ev_desc,
                class: ev_class,
                id: ev_id,
                reply,
                direct_param,
                params,
            });
        }

        let class_count = cur.read_bounded_count(12, "classes")?;
        let mut classes = Vec::with_capacity(class_count);
        for _ in 0..class_count {
            let cls_name = cur.read_pstring_aligned("class name")?;
            let cls_id = cur.read_fourcc("class id")?;
            let cls_desc = cur.read_pstring_aligned("class description")?;

            let prop_count = cur.read_bounded_count(14, "class properties")?;
            let mut properties = Vec::with_capacity(prop_count);
            for _ in 0..prop_count {
                let prop_name = cur.read_pstring_aligned("property name")?;
                let prop_id = cur.read_fourcc("property id")?;
                let prop_type = cur.read_fourcc("property type")?;
                let prop_desc = cur.read_pstring_aligned("property description")?;
                let prop_flags = cur.read_u16("property flags")?;
                properties.push(AeteProperty {
                    name: prop_name,
                    id: prop_id,
                    value_type: prop_type,
                    description: prop_desc,
                    flags: prop_flags,
                    read_write: (prop_flags & 0x1000) != 0,
                    list: (prop_flags & 0x4000) != 0,
                    enumerated: (prop_flags & 0x2000) != 0,
                });
            }

            let elem_count = cur.read_bounded_count(6, "class elements")?;
            let mut elements = Vec::with_capacity(elem_count);
            for _ in 0..elem_count {
                let elem_class = cur.read_fourcc("element class")?;
                let key_form_count = cur.read_bounded_count(4, "element key forms")?;
                let mut key_forms = Vec::with_capacity(key_form_count);
                for _ in 0..key_form_count {
                    key_forms.push(cur.read_fourcc("key form")?);
                }
                elements.push(AeteElement {
                    class: elem_class,
                    key_forms,
                });
            }

            classes.push(AeteClass {
                name: cls_name,
                id: cls_id,
                description: cls_desc,
                properties,
                elements,
            });
        }

        let comp_count = cur.read_bounded_count(7, "comparisons")?;
        let mut comparisons = Vec::with_capacity(comp_count);
        for _ in 0..comp_count {
            let comp_name = cur.read_pstring_aligned("comparison name")?;
            let comp_id = cur.read_fourcc("comparison id")?;
            let comp_desc = cur.read_pstring_aligned("comparison description")?;
            comparisons.push(AeteComparison {
                name: comp_name,
                id: comp_id,
                description: comp_desc,
            });
        }

        let enum_count = cur.read_bounded_count(6, "enumerations")?;
        let mut enumerations = Vec::with_capacity(enum_count);
        for _ in 0..enum_count {
            let enum_id = cur.read_fourcc("enumeration id")?;
            let enumerator_count = cur.read_bounded_count(7, "enumerators")?;
            let mut enumerators = Vec::with_capacity(enumerator_count);
            for _ in 0..enumerator_count {
                let er_name = cur.read_pstring_aligned("enumerator name")?;
                let er_id = cur.read_fourcc("enumerator id")?;
                let er_desc = cur.read_pstring_aligned("enumerator description")?;
                enumerators.push(AeteEnumerator {
                    name: er_name,
                    id: er_id,
                    description: er_desc,
                });
            }
            enumerations.push(AeteEnumeration {
                id: enum_id,
                enumerators,
            });
        }

        suites.push(AeteSuite {
            name,
            description,
            id,
            level,
            version,
            events,
            classes,
            comparisons,
            enumerations,
        });
    }

    Ok(AeteDictionary {
        major_version,
        minor_version,
        language_code,
        script_code,
        suites,
    })
}

/// Inspect a parsed resource map (`(type, id) -> (attrs, body)`) for `'scsz'` and `'aete'`.
pub fn decode_resources_map(
    resources: &BTreeMap<(String, i16), (u8, Vec<u8>)>,
) -> Result<ScriptDictionaryReport, String> {
    let mut dynamic_terminology = false;
    let mut dictionaries = Vec::new();

    for ((rtype, rid), (attrs, body)) in resources {
        if rtype == "scsz" {
            if (attrs & RES_COMPRESSED) != 0 {
                return Err(format!("compressed 'scsz' resource id {rid} is unsupported"));
            }
            if body.len() >= 2 && (be16(body, 0)? & SCSZ_DYNAMIC_TERMINOLOGY_FLAG) != 0 {
                dynamic_terminology = true;
            }
        } else if rtype == "aete" {
            if (attrs & RES_COMPRESSED) != 0 {
                return Err(format!("compressed 'aete' resource id {rid} is unsupported"));
            }
            let dict = parse_aete(body)
                .map_err(|e| format!("failed to parse 'aete' resource id {rid}: {e}"))?;
            dictionaries.push(AeteResourceEntry {
                resource_id: *rid,
                major_version: dict.major_version,
                minor_version: dict.minor_version,
                language_code: dict.language_code,
                script_code: dict.script_code,
                suites: dict.suites,
            });
        }
    }

    let has_aete = !dictionaries.is_empty();
    let note = match (has_aete, dynamic_terminology) {
        (true, true) => Some(
            "This file sets kAESupportsDynamicTerminology (0x8000) in its 'scsz' resource: the application computes or augments its scripting dictionary dynamically at runtime, so this static 'aete' resource may be incomplete or differ from what AppleScript sees while the application is running."
                .to_string(),
        ),
        (false, true) => Some(
            "No static 'aete' resource was found, and 'scsz' sets kAESupportsDynamicTerminology (0x8000): the application provides its scripting dictionary dynamically at runtime."
                .to_string(),
        ),
        (false, false) => Some(
            "No 'aete' scripting terminology resource was found in this file's resource fork."
                .to_string(),
        ),
        (true, false) => None,
    };

    Ok(ScriptDictionaryReport {
        has_aete,
        dynamic_terminology,
        note,
        dictionaries,
    })
}

/// Parse a raw Resource Manager fork image and decode its `'scsz'` and `'aete'` resources.
/// An empty slice (`0` bytes) is valid for files without a resource fork.
pub fn decode_resource_fork_dictionaries(fork: &[u8]) -> Result<ScriptDictionaryReport, String> {
    if fork.is_empty() {
        return Ok(ScriptDictionaryReport {
            has_aete: false,
            dynamic_terminology: false,
            note: Some(
                "This file has an empty resource fork and no 'aete' scripting terminology resource."
                    .to_string(),
            ),
            dictionaries: Vec::new(),
        });
    }
    let resources = parse_resource_fork(fork)?;
    decode_resources_map(&resources)
}

/// Strictly decode standard Base64 (allowing empty input as empty bytes).
pub fn decode_base64_standard(input: &str) -> Result<Vec<u8>, String> {
    let s = input.trim();
    if s.is_empty() {
        return Ok(Vec::new());
    }
    if !s.len().is_multiple_of(4) {
        return Err("invalid base64 length".into());
    }
    let val = |b: u8| -> Option<u32> {
        match b {
            b'A'..=b'Z' => Some((b - b'A') as u32),
            b'a'..=b'z' => Some((b - b'a' + 26) as u32),
            b'0'..=b'9' => Some((b - b'0' + 52) as u32),
            b'+' => Some(62),
            b'/' => Some(63),
            _ => None,
        }
    };
    let bytes = s.as_bytes();
    let mut out = Vec::with_capacity((bytes.len() / 4) * 3);
    for (idx, chunk) in bytes.chunks_exact(4).enumerate() {
        let is_last = (idx + 1) * 4 == bytes.len();
        let pad = chunk.iter().rev().take_while(|&&b| b == b'=').count();
        if pad > 2 || (pad > 0 && !is_last) {
            return Err("invalid base64 padding".into());
        }
        let a = val(chunk[0]).ok_or_else(|| "invalid base64 character".to_string())?;
        let b = val(chunk[1]).ok_or_else(|| "invalid base64 character".to_string())?;
        if pad == 2 {
            if chunk[2] != b'=' || chunk[3] != b'=' || (b & 0x0F) != 0 {
                return Err("non-canonical base64 padding".into());
            }
            out.push(((a << 2) | (b >> 4)) as u8);
        } else if pad == 1 {
            let c = val(chunk[2]).ok_or_else(|| "invalid base64 character".to_string())?;
            if chunk[3] != b'=' || (c & 0x03) != 0 {
                return Err("non-canonical base64 padding".into());
            }
            out.push(((a << 2) | (b >> 4)) as u8);
            out.push((((b & 0x0F) << 4) | (c >> 2)) as u8);
        } else {
            let c = val(chunk[2]).ok_or_else(|| "invalid base64 character".to_string())?;
            let d = val(chunk[3]).ok_or_else(|| "invalid base64 character".to_string())?;
            let n = (a << 18) | (b << 12) | (c << 6) | d;
            out.push((n >> 16) as u8);
            out.push((n >> 8) as u8);
            out.push(n as u8);
        }
    }
    Ok(out)
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    pub(crate) fn push_pstring_unaligned(buf: &mut Vec<u8>, bytes: &[u8]) {
        assert!(bytes.len() <= 255);
        buf.push(bytes.len() as u8);
        buf.extend_from_slice(bytes);
    }

    pub(crate) fn push_pstring_aligned(buf: &mut Vec<u8>, bytes: &[u8]) {
        push_pstring_unaligned(buf, bytes);
        if (buf.len() & 1) != 0 {
            buf.push(0);
        }
    }

    pub(crate) fn build_sample_aete(
        suite_name: &[u8],
        suite_desc: &[u8],
        include_second_suite: bool,
    ) -> Vec<u8> {
        let mut out = Vec::new();
        // 8-byte header
        out.push(1); // major_version
        out.push(0); // minor_version
        out.extend_from_slice(&0i16.to_be_bytes()); // language_code
        out.extend_from_slice(&0i16.to_be_bytes()); // script_code
        let suite_count: i16 = if include_second_suite { 2 } else { 1 };
        out.extend_from_slice(&suite_count.to_be_bytes());

        // Suite 1 (suite.name is unaligned, suite.description is aligned per AEUserTermTypes.r)
        push_pstring_unaligned(&mut out, suite_name);
        push_pstring_aligned(&mut out, suite_desc);
        out.extend_from_slice(b"core");
        out.extend_from_slice(&1u16.to_be_bytes()); // level
        out.extend_from_slice(&1u16.to_be_bytes()); // version

        // Events: 1 (event.name is unaligned, event.description is aligned per AEUserTermTypes.r)
        out.extend_from_slice(&1i16.to_be_bytes());
        push_pstring_unaligned(&mut out, b"open"); // even len -> 1+4=5 (odd, unaligned)
        push_pstring_aligned(&mut out, b"Open object"); // odd len -> 1+11=12 -> total 17 (odd) -> padded to 18
        out.extend_from_slice(b"aevt"); // class
        out.extend_from_slice(b"odoc"); // id
        // reply
        out.extend_from_slice(b"****");
        push_pstring_aligned(&mut out, b"data");
        out.extend_from_slice(&0x8000u16.to_be_bytes()); // required
        // direct_param
        out.extend_from_slice(b"obj ");
        push_pstring_aligned(&mut out, b"the object");
        out.extend_from_slice(&0x1000u16.to_be_bytes()); // changes_state
        // params: 1
        out.extend_from_slice(&1i16.to_be_bytes());
        push_pstring_aligned(&mut out, b"as");
        out.extend_from_slice(b"rtyp");
        out.extend_from_slice(b"type");
        push_pstring_aligned(&mut out, b"desired type");
        out.extend_from_slice(&0x8000u16.to_be_bytes()); // optional

        // Classes: 1
        out.extend_from_slice(&1i16.to_be_bytes());
        push_pstring_aligned(&mut out, b"window");
        out.extend_from_slice(b"cwin");
        push_pstring_aligned(&mut out, b"A window");
        // properties: 1
        out.extend_from_slice(&1i16.to_be_bytes());
        push_pstring_aligned(&mut out, b"name");
        out.extend_from_slice(b"pnam");
        out.extend_from_slice(b"TEXT");
        push_pstring_aligned(&mut out, b"title");
        out.extend_from_slice(&0x1000u16.to_be_bytes()); // read_write
        // elements: 1
        out.extend_from_slice(&1i16.to_be_bytes());
        out.extend_from_slice(b"docu");
        out.extend_from_slice(&2i16.to_be_bytes());
        out.extend_from_slice(b"indx");
        out.extend_from_slice(b"name");

        // Comparisons: 1
        out.extend_from_slice(&1i16.to_be_bytes());
        push_pstring_aligned(&mut out, b"starts with");
        out.extend_from_slice(b"bgwt");
        push_pstring_aligned(&mut out, b"Starts with string");

        // Enumerations: 1
        out.extend_from_slice(&1i16.to_be_bytes());
        out.extend_from_slice(b"savo");
        out.extend_from_slice(&2i16.to_be_bytes());
        push_pstring_aligned(&mut out, b"yes");
        out.extend_from_slice(b"yes ");
        push_pstring_aligned(&mut out, b"Save changes");
        push_pstring_aligned(&mut out, b"no");
        out.extend_from_slice(b"no  ");
        push_pstring_aligned(&mut out, b"Discard changes");

        if include_second_suite {
            push_pstring_unaligned(&mut out, b"Finder Suite");
            push_pstring_aligned(&mut out, b"");
            out.extend_from_slice(b"fndr");
            out.extend_from_slice(&1u16.to_be_bytes());
            out.extend_from_slice(&2u16.to_be_bytes());
            out.extend_from_slice(&0i16.to_be_bytes()); // events
            out.extend_from_slice(&0i16.to_be_bytes()); // classes
            out.extend_from_slice(&0i16.to_be_bytes()); // comparisons
            out.extend_from_slice(&0i16.to_be_bytes()); // enumerations
        }

        out
    }

    pub(crate) fn build_resource_fork(entries: &[(&[u8; 4], i16, &[u8])]) -> Vec<u8> {
        let with_attrs: Vec<_> = entries
            .iter()
            .map(|&(rtype, rid, body)| (rtype, rid, 0u8, body))
            .collect();
        build_resource_fork_with_attrs(&with_attrs)
    }

    pub(crate) fn build_resource_fork_with_attrs(
        entries: &[(&[u8; 4], i16, u8, &[u8])],
    ) -> Vec<u8> {
        let mut by_type: BTreeMap<[u8; 4], Vec<(i16, u8, &[u8])>> = BTreeMap::new();
        for &(rtype, rid, attrs, body) in entries {
            by_type.entry(*rtype).or_default().push((rid, attrs, body));
        }

        let data_off = 256u32;
        let mut data_area = Vec::new();
        let mut data_offsets = BTreeMap::new();
        for (&rtype, items) in &by_type {
            for &(rid, _attrs, body) in items {
                let off = data_area.len() as u32;
                data_offsets.insert((rtype, rid), off);
                data_area.extend_from_slice(&(body.len() as u32).to_be_bytes());
                data_area.extend_from_slice(body);
            }
        }
        let data_len = data_area.len() as u32;
        let map_off = data_off + data_len;

        // Build resource map:
        // 0..24 reserved/attrs, 24..26 type_list_off (28), 26..28 name_list_off,
        // 28..30 num_types - 1 (u16).
        let type_list_off = 28u16;
        let num_types = by_type.len();
        let mut type_entries = Vec::new();
        let mut ref_lists = Vec::new();
        let ref_base_from_type_list = 2 + num_types * 8;

        for (&rtype, items) in &by_type {
            let ref_off = (ref_base_from_type_list + ref_lists.len()) as u16;
            type_entries.extend_from_slice(&rtype);
            type_entries.extend_from_slice(&((items.len() - 1) as u16).to_be_bytes());
            type_entries.extend_from_slice(&ref_off.to_be_bytes());
            for &(rid, attrs, _) in items {
                let body_off = data_offsets[&(rtype, rid)];
                let attr_off = ((attrs as u32) << 24) | (body_off & 0x00FF_FFFF);
                ref_lists.extend_from_slice(&rid.to_be_bytes());
                ref_lists.extend_from_slice(&(-1i16).to_be_bytes()); // no name
                ref_lists.extend_from_slice(&attr_off.to_be_bytes());
                ref_lists.extend_from_slice(&0u32.to_be_bytes()); // handle placeholder
            }
        }

        let mut rmap = vec![0u8; 28];
        rmap[24..26].copy_from_slice(&type_list_off.to_be_bytes());
        let name_list_off = (type_list_off as usize + ref_base_from_type_list + ref_lists.len()) as u16;
        rmap[26..28].copy_from_slice(&name_list_off.to_be_bytes());
        let n_types_field = if num_types == 0 {
            0xFFFFu16
        } else {
            (num_types - 1) as u16
        };
        rmap.extend_from_slice(&n_types_field.to_be_bytes());
        rmap.extend_from_slice(&type_entries);
        rmap.extend_from_slice(&ref_lists);
        let map_len = rmap.len() as u32;

        let mut fork = vec![0u8; data_off as usize];
        fork[0..4].copy_from_slice(&data_off.to_be_bytes());
        fork[4..8].copy_from_slice(&map_off.to_be_bytes());
        fork[8..12].copy_from_slice(&data_len.to_be_bytes());
        fork[12..16].copy_from_slice(&map_len.to_be_bytes());
        fork.extend_from_slice(&data_area);
        fork.extend_from_slice(&rmap);
        fork
    }

    #[test]
    fn parses_multi_suite_aete_with_odd_even_pstrings_and_mac_roman() {
        // Odd-length MacRoman suite name (`Caf` + 0x8E = `Café`, 4 bytes -> 1+4=5 odd -> padded)
        // and even-length MacRoman description (`A™`, 2 bytes -> 1+2=3 odd -> padded; plus 3-byte odd).
        let raw = build_sample_aete(b"Caf\x8e", b"Mac\xaa!", true);
        let parsed = parse_aete(&raw).unwrap();
        assert_eq!(parsed.major_version, 1);
        assert_eq!(parsed.minor_version, 0);
        assert_eq!(parsed.language_code, 0);
        assert_eq!(parsed.script_code, 0);
        assert_eq!(parsed.suites.len(), 2);

        let s0 = &parsed.suites[0];
        assert_eq!(s0.name, "Caf\u{00E9}");
        assert_eq!(s0.description, "Mac\u{2122}!");
        assert_eq!(s0.id, "core");
        assert_eq!(s0.level, 1);
        assert_eq!(s0.version, 1);
        assert_eq!(s0.events.len(), 1);
        let ev = &s0.events[0];
        assert_eq!(ev.name, "open");
        assert_eq!(ev.description, "Open object");
        assert_eq!(ev.class, "aevt");
        assert_eq!(ev.id, "odoc");
        assert_eq!(ev.reply.value_type, "****");
        assert!(ev.reply.required);
        assert_eq!(ev.direct_param.value_type, "obj ");
        assert!(ev.direct_param.changes_state);
        assert_eq!(ev.params.len(), 1);
        assert_eq!(ev.params[0].name, "as");
        assert_eq!(ev.params[0].keyword, "rtyp");
        assert!(ev.params[0].optional);

        assert_eq!(s0.classes.len(), 1);
        assert_eq!(s0.classes[0].name, "window");
        assert_eq!(s0.classes[0].properties[0].id, "pnam");
        assert!(s0.classes[0].properties[0].read_write);
        assert_eq!(s0.classes[0].elements[0].class, "docu");
        assert_eq!(s0.classes[0].elements[0].key_forms, vec!["indx", "name"]);

        assert_eq!(s0.comparisons[0].name, "starts with");
        assert_eq!(s0.comparisons[0].id, "bgwt");
        assert_eq!(s0.enumerations[0].id, "savo");
        assert_eq!(s0.enumerations[0].enumerators.len(), 2);
        assert_eq!(s0.enumerations[0].enumerators[1].description, "Discard changes");

        assert_eq!(parsed.suites[1].name, "Finder Suite");
        assert_eq!(parsed.suites[1].id, "fndr");
        assert_eq!(parsed.suites[1].version, 2);

        // Also test all parity combinations (odd suite.name + odd event.name, etc.).
        for (s_name, s_desc, e_name, e_desc) in [
            (&b"Odd"[..], &b"Odd"[..], &b"run"[..], &b"Run"[..]),
            (&b"Odd"[..], &b"Even"[..], &b"open"[..], &b"Open"[..]),
            (&b"Even"[..], &b"Odd"[..], &b"get"[..], &b"Even"[..]),
            (&b"Even"[..], &b"Even"[..], &b"quit"[..], &b"Odd"[..]),
        ] {
            let mut buf = vec![1, 0, 0, 0, 0, 0, 0, 1];
            push_pstring_unaligned(&mut buf, s_name);
            push_pstring_aligned(&mut buf, s_desc);
            buf.extend_from_slice(b"test");
            buf.extend_from_slice(&1u16.to_be_bytes());
            buf.extend_from_slice(&1u16.to_be_bytes());
            buf.extend_from_slice(&1i16.to_be_bytes()); // 1 event
            push_pstring_unaligned(&mut buf, e_name);
            push_pstring_aligned(&mut buf, e_desc);
            buf.extend_from_slice(b"core");
            buf.extend_from_slice(b"evnt");
            buf.extend_from_slice(b"null");
            push_pstring_aligned(&mut buf, b"");
            buf.extend_from_slice(&0u16.to_be_bytes());
            buf.extend_from_slice(b"null");
            push_pstring_aligned(&mut buf, b"");
            buf.extend_from_slice(&0u16.to_be_bytes());
            buf.extend_from_slice(&0i16.to_be_bytes()); // params
            buf.extend_from_slice(&0i16.to_be_bytes()); // classes
            buf.extend_from_slice(&0i16.to_be_bytes()); // comparisons
            buf.extend_from_slice(&0i16.to_be_bytes()); // enumerations
            let p = parse_aete(&buf).unwrap();
            assert_eq!(p.suites[0].name, mac_roman::decode(s_name));
            assert_eq!(p.suites[0].description, mac_roman::decode(s_desc));
            assert_eq!(p.suites[0].events[0].name, mac_roman::decode(e_name));
            assert_eq!(p.suites[0].events[0].description, mac_roman::decode(e_desc));
        }
    }

    #[test]
    fn rejects_truncated_negative_and_oversized_aete_inputs_cleanly() {
        assert!(parse_aete(&[]).is_err());
        assert!(parse_aete(&[1, 0, 0, 0, 0, 0, 0]).is_err());

        // Negative suite count
        let mut neg = vec![1, 0, 0, 0, 0, 0];
        neg.extend_from_slice(&(-1i16).to_be_bytes());
        assert!(parse_aete(&neg).is_err());

        // Huge suite count (no OOM, rejected immediately)
        let mut huge = vec![1, 0, 0, 0, 0, 0];
        huge.extend_from_slice(&i16::MAX.to_be_bytes());
        assert!(parse_aete(&huge).is_err());

        // Every prefix truncation of a valid multi-suite resource must return Err cleanly.
        let valid = build_sample_aete(b"Standard Suite", b"Common terms", true);
        for cut in 0..valid.len() {
            // Cutting off only a trailing alignment byte after the final empty suite is harmless
            // if the buffer ended at EOF, whereas all earlier cuts must either fail or (at EOF
            // after an odd pstring) still never panic.
            let res = parse_aete(&valid[..cut]);
            if cut < valid.len() - 1 {
                assert!(res.is_err(), "cut at {cut}/{} unexpectedly succeeded", valid.len());
            }
        }
    }

    #[test]
    fn scsz_dynamic_terminology_flag_surfaces_even_with_non_empty_aete() {
        let aete = build_sample_aete(b"Finder Suite", b"Finder terms", false);
        let mut scsz_dyn = vec![0u8; 26];
        scsz_dyn[0..2].copy_from_slice(&0x8000u16.to_be_bytes());
        let mut scsz_static = vec![0u8; 26];
        scsz_static[0..2].copy_from_slice(&0x4000u16.to_be_bytes());

        // Both aete AND scsz 0x8000 (Finder 9.2 pattern)
        let fork_both = build_resource_fork(&[(b"aete", 0, &aete), (b"scsz", 0, &scsz_dyn)]);
        let report_both = decode_resource_fork_dictionaries(&fork_both).unwrap();
        assert!(report_both.has_aete);
        assert!(report_both.dynamic_terminology);
        assert_eq!(report_both.dictionaries.len(), 1);
        assert!(report_both
            .note
            .as_deref()
            .is_some_and(|n| n.contains("kAESupportsDynamicTerminology") && n.contains("incomplete")));

        // aete + non-dynamic scsz
        let fork_static = build_resource_fork(&[(b"aete", 0, &aete), (b"scsz", 0, &scsz_static)]);
        let report_static = decode_resource_fork_dictionaries(&fork_static).unwrap();
        assert!(report_static.has_aete);
        assert!(!report_static.dynamic_terminology);
        assert_eq!(report_static.note, None);

        // scsz 0x8000 without aete
        let fork_dyn_only = build_resource_fork(&[(b"scsz", 128, &scsz_dyn)]);
        let report_dyn_only = decode_resource_fork_dictionaries(&fork_dyn_only).unwrap();
        assert!(!report_dyn_only.has_aete);
        assert!(report_dyn_only.dynamic_terminology);
        assert!(report_dyn_only.dictionaries.is_empty());
        assert!(report_dyn_only
            .note
            .as_deref()
            .is_some_and(|n| n.contains("kAESupportsDynamicTerminology")));

        // Empty resource fork (0 bytes) and empty resource map
        let empty = decode_resource_fork_dictionaries(&[]).unwrap();
        assert!(!empty.has_aete);
        assert!(!empty.dynamic_terminology);
        assert!(empty.note.is_some());

        let no_terms = build_resource_fork(&[(b"TEXT", 128, b"hello")]);
        let report_none = decode_resource_fork_dictionaries(&no_terms).unwrap();
        assert!(!report_none.has_aete);
        assert!(!report_none.dynamic_terminology);
        assert!(report_none.note.is_some());
    }

    #[test]
    fn base64_decode_accepts_empty_and_rejects_malformed() {
        assert_eq!(decode_base64_standard("").unwrap(), Vec::<u8>::new());
        assert_eq!(decode_base64_standard("  ").unwrap(), Vec::<u8>::new());
        assert_eq!(decode_base64_standard("SGk=").unwrap(), b"Hi");
        assert!(decode_base64_standard("ABC").is_err());
        assert!(decode_base64_standard("AB==").is_err()); // non-canonical padding
    }

    #[test]
    fn compressed_resource_attr_is_rejected_for_aete_and_scsz() {
        // Apple Resource Manager resCompressed attribute bit (0x01) with compressed header (0xA89F6572).
        // Compressed 'scsz' whose uncompressed flags are 0x0000 starts with 0xA89F (high bit set),
        // which must NOT be misread as kAESupportsDynamicTerminology (0x8000).
        let compressed_scsz = vec![0xA8, 0x9F, 0x65, 0x72, 0x00, 0x12, 0x01, 0x00, 0x00, 0x00, 0x00, 0x1A];
        let mut map_scsz = BTreeMap::new();
        map_scsz.insert(("scsz".to_string(), 0), (0x01u8, compressed_scsz));
        let res_scsz = decode_resources_map(&map_scsz);
        assert!(
            res_scsz.is_err() || !res_scsz.as_ref().unwrap().dynamic_terminology,
            "compressed 'scsz' falsely reported dynamic_terminology: {res_scsz:?}"
        );

        // Compressed 'aete' with bytes [6..8] == 0x0000 must NOT silently succeed as 0 suites.
        let compressed_aete = vec![0xA8, 0x9F, 0x65, 0x72, 0x00, 0x12, 0x00, 0x00, 0xDE, 0xAD, 0xBE, 0xEF];
        let mut map_aete = BTreeMap::new();
        map_aete.insert(("aete".to_string(), 0), (0x01u8, compressed_aete));
        let res_aete = decode_resources_map(&map_aete);
        assert!(
            res_aete.is_err(),
            "compressed 'aete' (resCompressed = 0x01) must fail cleanly instead of decoding compressed header: {res_aete:?}"
        );
    }
}
