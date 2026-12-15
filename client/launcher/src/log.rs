use std::fs::{self, File, OpenOptions};
use std::io::Write;
use std::sync::Mutex;

#[cfg(windows)]
use windows::Win32::System::SystemInformation::GetLocalTime;

const LIMIT: u64 = 512 * 1024;

static FILE: Mutex<Option<File>> = Mutex::new(None);

pub fn open() {
    let directory = crate::settings::directory();
    let path = directory.join("launcher.log");
    if fs::metadata(&path).is_ok_and(|metadata| metadata.len() > LIMIT) {
        let _ = fs::rename(&path, directory.join("launcher.old.log"));
    }
    let file = fs::create_dir_all(&directory).and_then(|_| OpenOptions::new().create(true).append(true).open(&path));
    *FILE.lock().unwrap() = file.ok();
}

pub fn write(message: impl AsRef<str>) {
    let line = format!("{}  {}\n", timestamp(), message.as_ref());
    if let Some(file) = FILE.lock().unwrap().as_mut() {
        let _ = file.write_all(line.as_bytes());
    }
}

#[cfg(windows)]
fn timestamp() -> String {
    let time = unsafe { GetLocalTime() };
    format!(
        "{:04}-{:02}-{:02} {:02}:{:02}:{:02}",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond
    )
}

#[cfg(not(windows))]
fn timestamp() -> String {
    use std::time::{SystemTime, UNIX_EPOCH};
    let secs = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs() as i64;
    let days = secs.div_euclid(86_400);
    let rem = secs.rem_euclid(86_400);
    let (hour, minute, second) = (rem / 3600, (rem % 3600) / 60, rem % 60);
    // Howard Hinnant's civil_from_days algorithm (UTC).
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = y + i64::from(month <= 2);
    format!("{year:04}-{month:02}-{day:02} {hour:02}:{minute:02}:{second:02}")
}
