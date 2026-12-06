//! Filesystem helpers.

use std::fs;
use std::io::{self, Write};
use std::path::Path;

/// Write `data` to a temporary file beside `path`, fsync it and rename it over
/// `path`, so readers see either the old or the new contents.
pub fn atomic_write(path: &Path, data: &[u8]) -> io::Result<()> {
    let dir = path.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let mut file = tempfile::Builder::new().prefix(&format!(".{name}.")).tempfile_in(dir)?;
    file.write_all(data)?;
    file.flush()?;
    file.as_file().sync_all()?;
    // Keep the original's permissions where there is one.
    if let Ok(meta) = fs::metadata(path) {
        let _ = fs::set_permissions(file.path(), meta.permissions());
    }
    file.persist(path).map_err(|e| e.error)?;
    Ok(())
}

/// Like [`atomic_write`], creating parent directories first.
pub fn atomic_write_create(path: &Path, data: &[u8]) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    atomic_write(path, data)
}

/// File contents, `None` when missing; refuses symlinks.
pub fn read_no_symlink(path: &Path) -> io::Result<Option<Vec<u8>>> {
    match fs::symlink_metadata(path) {
        Ok(meta) if meta.file_type().is_symlink() => Err(io::Error::other(format!(
            "Refusing symlinked configuration: {}",
            path.display()
        ))),
        Ok(_) => fs::read(path).map(Some),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e),
    }
}
