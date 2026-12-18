//! Asks the tablet's own sync program to send as soon as a page has been saved. Left to itself the
//! tablet only does that once the notebook is closed.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, SystemTime};

/// When a page of any document was last written: `<library>/<document>/<page>.rm`.
pub(crate) fn newest_page(library: &Path) -> Option<SystemTime> {
    let documents = fs::read_dir(library).ok()?.flatten().filter(|d| d.file_type().is_ok_and(|t| t.is_dir()));
    documents
        .filter_map(|document| fs::read_dir(document.path()).ok())
        .flat_map(|pages| pages.flatten())
        .filter(|page| page.path().extension().is_some_and(|e| e == "rm"))
        .filter_map(|page| page.metadata().and_then(|m| m.modified()).ok())
        .max()
}

/// The same request the interface makes when it wants everything synced.
fn ask_for_sync() {
    let result = Command::new("busctl")
        .args(["--system", "call", "no.remarkable.sync", "/Synchronizer", "no.remarkable.sync.Synchronizer"])
        .args(["execute", "(asasasb)", "0", "0", "0", "false"])
        .status();
    match result {
        Ok(status) if status.success() => {}
        Ok(status) => eprintln!("asking for a sync: busctl {status}"),
        Err(error) => eprintln!("asking for a sync: {error}"),
    }
}

/// Looks once a second, on a thread of its own.
pub fn start(library: PathBuf) {
    std::thread::spawn(move || {
        let mut last = newest_page(&library);
        loop {
            std::thread::sleep(Duration::from_secs(1));
            let now = newest_page(&library);
            if now > last {
                ask_for_sync();
            }
            // never back: a deleted page must not make older ones look new
            last = last.max(now);
        }
    });
}

#[cfg(test)]
mod tests {
    use super::newest_page;
    use std::fs;
    use std::time::{Duration, SystemTime};

    #[test]
    fn only_pages_count() {
        let library = std::env::temp_dir().join(format!("rml-watch-{}", std::process::id()));
        let document = library.join("11111111");
        fs::create_dir_all(&document).unwrap();
        let write = |name: &str, age: u64| {
            let file = fs::File::create(document.join(name)).unwrap();
            let time = SystemTime::UNIX_EPOCH + Duration::from_secs(1_000_000 - age);
            file.set_modified(time).unwrap();
            time
        };
        assert_eq!(newest_page(&library), None);
        write("page.json", 0);
        let older = write("a.rm", 20);
        assert_eq!(newest_page(&library), Some(older));
        let newer = write("b.rm", 10);
        assert_eq!(newest_page(&library), Some(newer));
        fs::remove_dir_all(&library).unwrap();
    }
}
