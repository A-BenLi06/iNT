use std::collections::BTreeMap;

/// Read only the service table. Labels elsewhere (endpoints, environment,
/// or disabled services) are not evidence of a registered job.
pub fn services(output: &str) -> BTreeMap<&str, Option<u32>> {
    service_rows(output)
        .into_iter()
        .map(|(label, (pid, _))| (label, pid))
        .collect()
}

pub fn service_rows(output: &str) -> BTreeMap<&str, (Option<u32>, &str)> {
    let mut lines = output.lines().map(str::trim);
    assert!(
        lines.any(|line| line == "services = {"),
        "missing service table"
    );
    let mut result = BTreeMap::new();
    for line in lines {
        if line == "}" {
            return result;
        }
        let mut fields = line.split_whitespace();
        let pid = match fields.next() {
            Some("-" | "0") => None,
            Some(pid) => Some(pid.parse().unwrap_or_else(|_| panic!("bad PID in {line}"))),
            None => continue,
        };
        let status = fields.next().expect("missing last exit status");
        let label = fields.next().expect("missing service label");
        assert!(
            result.insert(label, (pid, status)).is_none(),
            "duplicate {label}"
        );
    }
    panic!("truncated service table")
}
