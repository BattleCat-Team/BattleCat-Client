//! Quick check for broken game installs: every game file must be there with the size a clean install has.
//! Only sizes are read, so it costs next to nothing; damaged contents of the right size pass.
//! The list is written by client/package/game_files.py.

use std::fs;
use std::path::Path;

use serde::Serialize;

use crate::game::Installation;

const LIST: &str = include_str!("../game-files.txt");
/// The game build the list was made from.
const BUILD: &str = "main_1963";
/// How many bad files a warning names.
const NAMED: usize = 5;

#[derive(Debug, PartialEq, Serialize)]
pub struct Report {
    pub summary: String,
    pub files: Vec<String>,
}

/// What is wrong with the installed game files, if anything.
pub fn check(installation: &Installation) -> Option<Report> {
    if installation.build().is_some_and(|build| build != BUILD) {
        return None;
    }
    let report = compare(&installation.directory, LIST)?;
    crate::log::write(format!("Game files: {} {}", report.summary, report.files.join("; ")));
    Some(report)
}

/// The voice language of a file, as in `sdf-C-0001-de-DE.sdfdata`.
fn language(path: &str) -> Option<&str> {
    let stem = path.strip_suffix(".sdfdata")?;
    let tag = stem.get(stem.len().checked_sub(6)?..)?;
    matches!(tag.as_bytes(), [b'-', a, b, b'-', c, d]
        if a.is_ascii_lowercase() && b.is_ascii_lowercase() && c.is_ascii_uppercase() && d.is_ascii_uppercase())
        .then(|| &tag[1..])
}

fn compare(directory: &Path, list: &str) -> Option<Report> {
    let files: Vec<(&str, u64, Option<u64>)> = list.lines()
        .filter_map(|line| line.split_once(' '))
        .filter_map(|(size, path)| {
            let found = fs::metadata(directory.join(path)).ok().filter(|metadata| metadata.is_file()).map(|metadata| metadata.len());
            Some((path, size.parse().ok()?, found))
        })
        .collect();
    // A voice language that was left out as a whole is a choice, not damage. English is always needed.
    let installed: Vec<&str> = files.iter().filter(|(_, _, found)| found.is_some()).filter_map(|(path, ..)| language(path)).collect();
    let bad: Vec<_> = files.iter()
        .filter(|(path, size, found)| *found != Some(*size)
            && (found.is_some() || language(path).is_none_or(|tag| tag == "en-US" || installed.contains(&tag))))
        .collect();
    if bad.is_empty() {
        return None;
    }
    if files.iter().all(|(_, _, found)| found.is_none()) {
        return Some(Report {
            summary: "The game's hunter folder is missing or in the wrong place. It belongs next to XDefiant.exe.".into(),
            files: Vec::new(),
        });
    }
    let mut named: Vec<String> = bad.iter().take(NAMED).map(|(path, size, found)| match found {
        Some(found) => format!("{path} has the wrong size: {found} bytes instead of {size}"),
        None => format!("{path} is missing"),
    }).collect();
    if bad.len() > NAMED {
        named.push(format!("and {} more", bad.len() - NAMED));
    }
    let summary = match bad.len() {
        1 => "A game file is missing or incomplete.".to_owned(),
        count => format!("{count} game files are missing or incomplete."),
    };
    Some(Report { summary, files: named })
}

#[cfg(test)]
mod tests {
    use super::*;

    const GAME: &str = "3 hunter/a.sdfdata\n2 hunter/sdf-C-0000-en-US.sdfdata\n2 hunter/sdf-C-0000-de-DE.sdfdata\n2 hunter/sdf-C-0001-de-DE.sdfdata\n";

    fn install(name: &str, files: &[(&str, &str)]) -> std::path::PathBuf {
        let directory = std::env::temp_dir().join(format!("battlecat-files-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&directory);
        fs::create_dir_all(directory.join("hunter")).unwrap();
        for (file, contents) in files {
            fs::write(directory.join("hunter").join(file), contents).unwrap();
        }
        directory
    }

    #[test]
    fn a_left_out_language_is_not_a_problem() {
        let game = install("language", &[("a.sdfdata", "abc"), ("sdf-C-0000-en-US.sdfdata", "ab")]);
        assert_eq!(compare(&game, GAME), None);
    }

    #[test]
    fn cut_off_and_missing_files_are_named() {
        let game = install("cut", &[("a.sdfdata", "a"), ("sdf-C-0000-de-DE.sdfdata", "ab")]);
        let report = compare(&game, GAME).unwrap();
        assert_eq!(report.summary, "3 game files are missing or incomplete.");
        assert_eq!(report.files, [
            "hunter/a.sdfdata has the wrong size: 1 bytes instead of 3",
            "hunter/sdf-C-0000-en-US.sdfdata is missing",
            "hunter/sdf-C-0001-de-DE.sdfdata is missing",
        ]);
    }

    #[test]
    fn a_misplaced_folder_is_said_plainly() {
        let report = compare(&install("empty", &[]), GAME).unwrap();
        assert!(report.summary.contains("hunter folder"));
        assert!(report.files.is_empty());
    }

    #[test]
    fn the_built_in_list_is_complete() {
        assert_eq!(LIST.lines().filter(|line| line.split_once(' ').is_some_and(|(size, _)| size.parse::<u64>().is_ok())).count(), 584);
    }
}
