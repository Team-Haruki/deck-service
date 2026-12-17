use std::collections::hash_map::DefaultHasher;
use std::fs;
use std::hash::{Hash, Hasher};
use std::path::{Path, PathBuf};
use std::time::UNIX_EPOCH;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MasterdataSignature {
    pub base_dir: String,
    pub hash: u64,
    pub file_count: usize,
}

pub fn resolve_masterdata_base_dir(base_dir: &str, region: &str) -> String {
    let trimmed_region = region.trim();
    for candidate in candidate_masterdata_dirs(base_dir, trimmed_region) {
        if has_masterdata_marker(&candidate) {
            return candidate.to_string_lossy().into_owned();
        }
    }
    base_dir.to_string()
}

fn candidate_masterdata_dirs(base_dir: &str, region: &str) -> Vec<PathBuf> {
    let mut candidates = Vec::new();
    let trimmed_base_dir = base_dir.trim();
    if !trimmed_base_dir.is_empty() {
        let base = PathBuf::from(trimmed_base_dir);
        push_candidate(&mut candidates, base.clone());
        push_candidate(&mut candidates, base.join("master"));
        if !region.is_empty() {
            let base_name_matches_region = base
                .file_name()
                .and_then(|value| value.to_str())
                .map(|value| value.eq_ignore_ascii_case(region))
                .unwrap_or(false);
            if !base_name_matches_region {
                push_candidate(&mut candidates, base.join(region));
                push_candidate(&mut candidates, base.join(region).join("master"));
            }
            for repo_dir in region_masterdata_repo_dirs(region) {
                push_candidate(&mut candidates, base.join(repo_dir));
                push_candidate(&mut candidates, base.join(repo_dir).join("master"));
            }
        }
    }

    if !region.is_empty() {
        push_candidate(&mut candidates, PathBuf::from("/data").join(region));
        push_candidate(&mut candidates, PathBuf::from("/masterdata").join(region));
        push_candidate(
            &mut candidates,
            PathBuf::from("/data").join(region).join("master"),
        );
        push_candidate(
            &mut candidates,
            PathBuf::from("/masterdata").join(region).join("master"),
        );
        for repo_dir in region_masterdata_repo_dirs(region) {
            push_candidate(&mut candidates, PathBuf::from("/data").join(repo_dir));
            push_candidate(&mut candidates, PathBuf::from("/masterdata").join(repo_dir));
            push_candidate(
                &mut candidates,
                PathBuf::from("/data").join(repo_dir).join("master"),
            );
            push_candidate(
                &mut candidates,
                PathBuf::from("/masterdata").join(repo_dir).join("master"),
            );
        }
    }

    candidates
}

fn region_masterdata_repo_dirs(region: &str) -> &'static [&'static str] {
    match region {
        "jp" => &["haruki-sekai-master"],
        "en" => &["haruki-sekai-en-master"],
        "kr" => &["haruki-sekai-kr-master"],
        "cn" => &["haruki-sekai-sc-master"],
        "tw" => &["haruki-sekai-tc-master"],
        _ => &[],
    }
}

fn push_candidate(candidates: &mut Vec<PathBuf>, candidate: PathBuf) {
    if candidate.as_os_str().is_empty() || candidates.iter().any(|existing| existing == &candidate)
    {
        return;
    }
    candidates.push(candidate);
}

fn has_masterdata_marker(path: &Path) -> bool {
    path.join("areaItemLevels.json").is_file()
}

pub fn masterdata_signature(
    base_dir: &str,
    region: &str,
) -> std::io::Result<Option<MasterdataSignature>> {
    let resolved_base_dir = resolve_masterdata_base_dir(base_dir, region);
    let resolved_path = PathBuf::from(resolved_base_dir.trim());
    if resolved_path.as_os_str().is_empty() || !has_masterdata_marker(&resolved_path) {
        return Ok(None);
    }

    let mut entries = Vec::new();
    collect_json_file_signatures(&resolved_path, &resolved_path, &mut entries)?;
    if entries.is_empty() {
        return Ok(None);
    }
    entries.sort();

    let mut hasher = DefaultHasher::new();
    entries.hash(&mut hasher);
    Ok(Some(MasterdataSignature {
        base_dir: resolved_path.to_string_lossy().into_owned(),
        hash: hasher.finish(),
        file_count: entries.len(),
    }))
}

fn collect_json_file_signatures(
    root: &Path,
    dir: &Path,
    entries: &mut Vec<(String, u64, u128)>,
) -> std::io::Result<()> {
    let mut children = fs::read_dir(dir)?.collect::<Result<Vec<_>, _>>()?;
    children.sort_by_key(|entry| entry.path());

    for child in children {
        let path = child.path();
        let file_type = child.file_type()?;
        if file_type.is_dir() {
            if child.file_name().to_string_lossy() == ".git" {
                continue;
            }
            collect_json_file_signatures(root, &path, entries)?;
            continue;
        }
        if !file_type.is_file() || path.extension().and_then(|value| value.to_str()) != Some("json")
        {
            continue;
        }

        let metadata = child.metadata()?;
        let modified = metadata
            .modified()
            .ok()
            .and_then(|time| time.duration_since(UNIX_EPOCH).ok())
            .map(|duration| duration.as_nanos())
            .unwrap_or_default();
        let relative = path
            .strip_prefix(root)
            .unwrap_or(path.as_path())
            .to_string_lossy()
            .replace('\\', "/");
        entries.push((relative, metadata.len(), modified));
    }

    Ok(())
}

/// Built-in directories the masterdata/music metas resolvers already search.
const BUILT_IN_DATA_ROOTS: &[&str] = &["/data", "/masterdata", "/app/data"];

/// Environment variables naming directories (or, for the per-region music
/// metas variables, single files) this process is configured to read.
const DATA_ROOT_ENV_VARS: &[&str] = &[
    "DECK_MASTERDATA_DIR",
    "DECK_MASTERDATA_BASE_DIR",
    "DECK_MUSICMETAS_DIR",
    "DECK_MUSICMETAS_BASE_DIR",
];

/// Paths a request to the directory/file admin endpoints may point into: the
/// configured data locations plus the built-in fallbacks. Everything else on
/// the filesystem is out of reach of network input.
pub fn trusted_data_roots_from_env() -> Vec<PathBuf> {
    let mut candidates: Vec<String> = DATA_ROOT_ENV_VARS
        .iter()
        .filter_map(|name| std::env::var(name).ok())
        .collect();
    candidates.extend(
        std::env::vars()
            .filter(|(name, _)| name.starts_with("DECK_MUSICMETAS_FILE_"))
            .map(|(_, value)| value),
    );
    candidates.extend(BUILT_IN_DATA_ROOTS.iter().map(|root| (*root).to_owned()));
    canonical_roots(candidates.iter().map(String::as_str))
}

/// Canonicalise roots, dropping ones that do not exist.
pub fn canonical_roots<'a>(roots: impl IntoIterator<Item = &'a str>) -> Vec<PathBuf> {
    let mut canonical = Vec::new();
    for root in roots {
        let root = root.trim();
        if root.is_empty() {
            continue;
        }
        let Ok(path) = fs::canonicalize(root) else {
            continue;
        };
        if !canonical.contains(&path) {
            canonical.push(path);
        }
    }
    canonical
}

/// Resolve `path` (symlinks and `..` included) and accept it only inside one
/// of `roots`. A missing path and a path outside the roots get the same error
/// so the endpoint does not reveal what exists elsewhere.
pub fn confine_to_roots(path: &str, roots: &[PathBuf]) -> Result<PathBuf, String> {
    const REFUSED: &str = "path is not inside a data directory configured for this service (DECK_MASTERDATA_DIR, DECK_MUSICMETAS_DIR, ...)";
    let trimmed = path.trim();
    if trimmed.is_empty() {
        return Err(REFUSED.to_owned());
    }
    let canonical = fs::canonicalize(trimmed).map_err(|_| REFUSED.to_owned())?;
    if roots.iter().any(|root| canonical.starts_with(root)) {
        Ok(canonical)
    } else {
        Err(REFUSED.to_owned())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn confine_to_roots_accepts_only_paths_inside_roots() {
        let base = std::env::temp_dir().join(format!("deck-roots-{}", std::process::id()));
        let allowed = base.join("allowed");
        let outside = base.join("outside");
        fs::create_dir_all(allowed.join("jp")).unwrap();
        fs::create_dir_all(&outside).unwrap();
        fs::write(allowed.join("jp/music_metas.json"), "[]").unwrap();
        fs::write(outside.join("secret.json"), "{}").unwrap();

        let roots = canonical_roots([allowed.to_str().unwrap(), "/definitely/missing/root"]);
        assert_eq!(roots.len(), 1, "missing roots are dropped");

        let inside = confine_to_roots(
            allowed.join("jp/music_metas.json").to_str().unwrap(),
            &roots,
        )
        .unwrap();
        assert!(inside.ends_with("jp/music_metas.json"));
        assert!(confine_to_roots(allowed.to_str().unwrap(), &roots).is_ok());

        let traversal = allowed.join("../outside/secret.json");
        for refused in [
            outside.join("secret.json").to_str().unwrap().to_owned(),
            traversal.to_str().unwrap().to_owned(),
            "/etc/passwd".to_owned(),
            "/dev/zero".to_owned(),
            allowed.join("missing.json").to_str().unwrap().to_owned(),
            String::new(),
        ] {
            let err = confine_to_roots(&refused, &roots).unwrap_err();
            assert!(
                err.contains("not inside a data directory"),
                "{refused}: {err}"
            );
        }

        #[cfg(unix)]
        {
            let link = allowed.join("escape");
            let _ = fs::remove_file(&link);
            std::os::unix::fs::symlink(&outside, &link).unwrap();
            assert!(
                confine_to_roots(link.join("secret.json").to_str().unwrap(), &roots).is_err(),
                "a symlink out of the root is resolved before the check"
            );
        }

        // A root that is a single file admits that file only.
        let file_root = canonical_roots([allowed.join("jp/music_metas.json").to_str().unwrap()]);
        assert!(
            confine_to_roots(
                allowed.join("jp/music_metas.json").to_str().unwrap(),
                &file_root
            )
            .is_ok()
        );
        assert!(confine_to_roots(allowed.join("jp").to_str().unwrap(), &file_root).is_err());

        let _ = fs::remove_dir_all(&base);
    }
}
