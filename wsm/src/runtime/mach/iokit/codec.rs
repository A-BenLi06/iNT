//! Bounded, 4-byte packed MIG arguments and OSSerializeBinary dictionaries.
use super::BAD;
use plist::{Dictionary, Value};

pub(super) struct Reader<'a>(pub &'a [u8]);
impl<'a> Reader<'a> {
    pub fn take(&mut self, n: usize) -> Result<&'a [u8], u32> {
        let (head, tail) = self.0.split_at_checked(n).ok_or(BAD)?;
        self.0 = tail;
        Ok(head)
    }
    pub fn u32(&mut self) -> Result<u32, u32> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    pub fn u64(&mut self) -> Result<u64, u32> {
        Ok(u64::from_le_bytes(self.take(8)?.try_into().unwrap()))
    }
    pub fn blob(&mut self) -> Result<&'a [u8], u32> {
        let n = self.u32()? as usize;
        Ok(&self.take(n.next_multiple_of(4))?[..n])
    }
    pub fn string(&mut self) -> Result<&'a str, u32> {
        if self.u32()? != 0 {
            return Err(BAD);
        }
        std::str::from_utf8(self.blob()?.strip_suffix(&[0]).ok_or(BAD)?).map_err(|_| BAD)
    }
    pub(super) fn object(
        &mut self,
        table: &mut Vec<Option<Value>>,
        depth: usize,
    ) -> Result<Value, u32> {
        if depth > 16 || table.len() >= 2048 {
            return Err(BAD);
        }
        let tag = self.u32()?;
        let kind = (tag >> 24) & 127;
        let n = (tag & 0xffffff) as usize;
        if kind == 12 {
            return table.get(n).and_then(Option::as_ref).cloned().ok_or(BAD);
        }
        let idx = table.len();
        table.push(None);
        let value = match kind {
            1 => {
                let mut d = Dictionary::new();
                for _ in 0..n {
                    let k = self.object(table, depth + 1)?.into_string().ok_or(BAD)?;
                    d.insert(k, self.object(table, depth + 1)?);
                }
                Value::Dictionary(d)
            }
            2 | 3 => {
                let mut a = Vec::new();
                for _ in 0..n {
                    a.push(self.object(table, depth + 1)?);
                }
                Value::Array(a)
            }
            4 => Value::Integer(self.u64()?.into()),
            8 | 9 | 10 => {
                let data = &self.take(n.next_multiple_of(4))?[..n];
                if kind == 10 {
                    Value::Data(data.to_vec())
                } else {
                    Value::String(
                        std::str::from_utf8(data)
                            .map_err(|_| BAD)?
                            .trim_end_matches('\0')
                            .to_owned(),
                    )
                }
            }
            11 => Value::Boolean(n != 0),
            _ => return Err(BAD),
        };
        // Keep bounded scalar references for repeated keys/values. Never
        // recursively duplicate referenced collections or large data blobs.
        if matches!(kind, 4 | 8 | 9 | 11) && n <= 256 {
            table[idx] = Some(value.clone())
        }
        Ok(value)
    }
}

pub(super) fn dictionary(data: &[u8]) -> Result<Dictionary, u32> {
    let v = if matches!(data.first(), Some(0xd3 | 0xd4)) {
        let mut r = Reader(data);
        r.take(4)?;
        r.object(&mut vec![], 0)?
    } else {
        let data = data.strip_suffix(&[0]).unwrap_or(data);
        Value::from_reader_xml(data).map_err(|_| BAD)?
    };
    v.into_dictionary().ok_or(BAD)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn dictionary_and_bad_reference() {
        let words = [0xd3u32, 0x81000001, 0x08000002, 0x78, 0x84000020, 1280, 0];
        let bytes: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
        assert_eq!(
            dictionary(&bytes).unwrap()["x"].as_unsigned_integer(),
            Some(1280)
        );
        for n in 0..bytes.len() {
            assert!(dictionary(&bytes[..n]).is_err())
        }
        assert!(dictionary(&[0xd3, 0, 0, 0, 0, 0, 0, 0x8c]).is_err());
    }
}
