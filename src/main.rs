use std::collections::HashMap;
use std::env;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

use axum::Router;
use axum::extract::DefaultBodyLimit;
use axum::routing::{get, post};
use tower_http::cors::CorsLayer;
use tower_http::trace::TraceLayer;
use tracing_subscriber::EnvFilter;

use deck_service::admin_auth::{self, AdminAuth};
use deck_service::bridge::DeckRecommend;
use deck_service::content_encoding;
use deck_service::handlers;
use deck_service::masterdata::{MasterdataSignature, masterdata_signature};
use deck_service::registry::{self, RegistryClient, RegistryConfig};
use deck_service::state::{
    AppState, DebugConfig, EnginePool, UserdataCache, UserdataInvalidation, invalidate_userdata,
};

#[tokio::main]
async fn main() {
    tracing_subscriber::fmt()
        .with_env_filter(
            EnvFilter::from_default_env().add_directive("deck_service=info".parse().unwrap()),
        )
        .init();

    // Initialize static data path (defaults to _cpp_src/data relative to the executable)
    let data_dir = env::var("DECK_DATA_DIR").unwrap_or_else(|_| {
        let exe = env::current_exe().expect("cannot determine executable path");
        let base = exe.parent().unwrap().parent().unwrap().parent().unwrap();
        base.join("_cpp_src/data").to_string_lossy().into_owned()
    });

    tracing::info!("Initializing data path: {data_dir}");
    DeckRecommend::init_data_path(&data_dir).expect("Failed to init data path");
    log_rl_seed_cache_status();
    if deck_service::ffi::assertions_enabled() {
        tracing::warn!(
            "C++ engine built without NDEBUG: a failed engine assertion aborts the process"
        );
    }

    let lock_warn_threshold = env_duration_ms("DECK_LOCK_WARN_MS", 1_000);
    let lock_timeout = env_duration_ms("DECK_LOCK_TIMEOUT_MS", 30_000);
    let engine_warn_threshold = env_duration_ms("DECK_ENGINE_WARN_MS", 10_000);
    let default_recommend_timeout_ms = env_optional_i32("DECK_RECOMMEND_TIMEOUT_MS");
    let engine_pool_size =
        env_usize_at_least_one("DECK_ENGINE_POOL_SIZE").unwrap_or_else(default_engine_pool_size);
    let available_parallelism = std::thread::available_parallelism()
        .map(|value| value.get())
        .unwrap_or(1);
    let engine_thread_count = effective_engine_thread_count(
        env::var("DECK_ENGINE_THREADS").ok().as_deref(),
        available_parallelism,
    );

    if engine_pool_size.saturating_mul(engine_thread_count) > available_parallelism {
        tracing::warn!(
            engine_pool_size,
            engine_thread_count,
            available_parallelism,
            "Configured engine pool and C++ thread counts may oversubscribe the CPU"
        );
    }

    let registry_cfg = RegistryConfig::from_env();
    let registry_client = registry_cfg.as_ref().map(|cfg| {
        Arc::new(RegistryClient::new(cfg).expect("Failed to build the registry client"))
    });
    let registry_regions: Vec<String> = registry_cfg
        .as_ref()
        .map(|cfg| cfg.regions.clone())
        .unwrap_or_default();

    let engines = EnginePool::new(engine_pool_size).expect("Failed to create DeckRecommend pool");
    let state = Arc::new(AppState {
        engines,
        next_op_id: std::sync::atomic::AtomicU64::new(0),
        debug: DebugConfig {
            lock_warn_threshold,
            lock_timeout,
            engine_warn_threshold,
            default_recommend_timeout_ms,
            engine_thread_count,
        },
        userdata_cache: UserdataCache::new(
            env_usize_at_least_one("DECK_USERDATA_CACHE_MAX_BYTES")
                .unwrap_or(deck_service::userdata_cache::DEFAULT_MAX_BYTES),
            env_usize_at_least_one("DECK_USERDATA_CACHE_MAX_ENTRIES")
                .unwrap_or(deck_service::userdata_cache::DEFAULT_MAX_ENTRIES),
            Duration::from_secs(
                env_usize_at_least_one("DECK_USERDATA_CACHE_TTL_SECONDS").unwrap_or(1800) as u64,
            ),
        ),
        registry: registry_client,
        masterdata_state: parking_lot::Mutex::new(HashMap::new()),
        music_metas_pushed: parking_lot::Mutex::new(HashMap::new()),
        trusted_data_roots: deck_service::masterdata::trusted_data_roots_from_env(),
    });

    let cache_state = Arc::clone(&state);
    tokio::spawn(async move {
        let mut timer = tokio::time::interval(Duration::from_secs(60));
        loop {
            timer.tick().await;
            cache_state.userdata_cache.expire();
        }
    });

    // Regions served by the registry skip the directory path entirely;
    // anything else keeps today's mounted-directory behaviour.
    if let Some(cfg) = &registry_cfg {
        tracing::info!(
            registry_url = %cfg.url,
            regions = %cfg.regions.join(","),
            "Deck-service masterdata source: registry"
        );
        registry::preload(&state, cfg).await;
    }
    preload_masterdata(state.as_ref(), &registry_regions);
    preload_musicmetas(state.as_ref(), &registry_regions);
    start_masterdata_refresh(Arc::clone(&state), &registry_regions);
    if let Some(cfg) = registry_cfg {
        registry::spawn_refresh_loop(Arc::clone(&state), cfg);
    }

    tracing::info!(
        lock_warn_ms = lock_warn_threshold.as_millis() as u64,
        lock_timeout_ms = lock_timeout.as_millis() as u64,
        engine_warn_ms = engine_warn_threshold.as_millis() as u64,
        engine_pool_size = state.engines.size(),
        engine_thread_count,
        available_parallelism,
        default_recommend_timeout_ms = default_recommend_timeout_ms.unwrap_or_default(),
        userdata_cache_max_entries = state.userdata_cache.stats().max_entries,
        "Initialized deck-service debug thresholds"
    );

    let admin_auth = Arc::new(AdminAuth::from_env());
    if admin_auth.is_enabled() {
        tracing::info!("Admin routes (/update/*) require a bearer token from DECK_ADMIN_TOKEN");
    } else {
        tracing::warn!(
            "DECK_ADMIN_TOKEN is unset: admin routes (/update/*) accept unauthenticated requests"
        );
    }

    // Only the master data push carries whole snapshots; every other route,
    // including the user-facing ones, gets the smaller request limit.
    let masterdata_push = Router::new()
        .route(
            "/update/masterdata/json",
            post(handlers::update_masterdata_from_json),
        )
        .layer(DefaultBodyLimit::max(content_encoding::MAX_BODY_BYTES));
    let app = Router::new()
        .route("/health", get(handlers::health))
        .route("/cache/stats", get(handlers::userdata_cache_stats))
        .route("/cache_userdata", post(handlers::cache_userdata))
        .route("/recommend", post(handlers::recommend))
        .route("/calculate", post(handlers::calculate))
        .route(
            "/world_bloom/support_cards",
            post(handlers::world_bloom_support_cards),
        )
        .route("/update/masterdata", post(handlers::update_masterdata))
        .route(
            "/update/masterdata/registry",
            post(handlers::update_masterdata_from_registry),
        )
        .route("/state/masterdata", get(handlers::masterdata_state))
        .route("/update/musicmetas", post(handlers::update_musicmetas))
        .route(
            "/update/musicmetas/string",
            post(handlers::update_musicmetas_from_string),
        )
        .layer(DefaultBodyLimit::max(
            content_encoding::MAX_REQUEST_BODY_BYTES,
        ))
        .merge(masterdata_push)
        .layer(axum::middleware::from_fn(
            content_encoding::zstd_content_encoding,
        ))
        // Outermost after tracing: admin auth runs before body limits and zstd decoding.
        .layer(axum::middleware::from_fn_with_state(
            Arc::clone(&admin_auth),
            admin_auth::require_admin,
        ))
        .layer(TraceLayer::new_for_http())
        .layer(CorsLayer::permissive())
        .with_state(state);

    let bind = env::var("BIND_ADDR").unwrap_or_else(|_| "0.0.0.0:3000".into());
    tracing::info!("Listening on {bind}");
    let listener = tokio::net::TcpListener::bind(&bind)
        .await
        .expect("Failed to bind");
    axum::serve(listener, app).await.unwrap();
}

fn env_duration_ms(name: &str, default_ms: u64) -> Duration {
    match env::var(name) {
        Ok(raw) => match raw.trim().parse::<u64>() {
            Ok(ms) => Duration::from_millis(ms),
            Err(err) => {
                tracing::warn!(
                    env_var = name,
                    value = %raw,
                    error = %err,
                    fallback_ms = default_ms,
                    "Invalid duration env var, using default"
                );
                Duration::from_millis(default_ms)
            }
        },
        Err(_) => Duration::from_millis(default_ms),
    }
}

fn env_optional_i32(name: &str) -> Option<i32> {
    match env::var(name) {
        Ok(raw) => match raw.trim().parse::<i32>() {
            Ok(value) if value > 0 => Some(value),
            Ok(_) => {
                tracing::warn!(
                    env_var = name,
                    value = %raw,
                    "Ignoring non-positive timeout env var"
                );
                None
            }
            Err(err) => {
                tracing::warn!(
                    env_var = name,
                    value = %raw,
                    error = %err,
                    "Ignoring invalid timeout env var"
                );
                None
            }
        },
        Err(_) => None,
    }
}

fn env_usize_at_least_one(name: &str) -> Option<usize> {
    match env::var(name) {
        Ok(raw) => match raw.trim().parse::<usize>() {
            Ok(value) if value > 0 => Some(value),
            Ok(_) => {
                tracing::warn!(
                    env_var = name,
                    value = %raw,
                    "Ignoring non-positive value"
                );
                None
            }
            Err(err) => {
                tracing::warn!(
                    env_var = name,
                    value = %raw,
                    error = %err,
                    "Ignoring invalid value"
                );
                None
            }
        },
        Err(_) => None,
    }
}

fn default_engine_pool_size() -> usize {
    std::thread::available_parallelism()
        .map(|value| value.get().min(4))
        .unwrap_or(1)
}

fn effective_engine_thread_count(raw: Option<&str>, available_parallelism: usize) -> usize {
    let requested = raw
        .and_then(|value| value.trim().parse::<isize>().ok())
        .unwrap_or(1)
        .max(1) as usize;
    requested.min(available_parallelism.max(1))
}

fn preload_masterdata(state: &AppState, registry_regions: &[String]) {
    let requested_base_dir = env::var("DECK_MASTERDATA_DIR")
        .or_else(|_| env::var("DECK_MASTERDATA_BASE_DIR"))
        .unwrap_or_default();
    let regions = directory_regions("DECK_MASTERDATA_REGIONS", registry_regions);

    for region in regions {
        update_masterdata_region(state, &requested_base_dir, &region, "preload");
    }
}

/// Regions the directory path still owns: the configured list minus the
/// ones the registry serves.
fn directory_regions(env_name: &str, registry_regions: &[String]) -> Vec<String> {
    env_csv(env_name, &["jp", "en", "cn", "tw", "kr"])
        .into_iter()
        .filter(|region| !registry_regions.contains(region))
        .collect()
}

fn start_masterdata_refresh(state: Arc<AppState>, registry_regions: &[String]) {
    let interval = env_duration_ms("DECK_MASTERDATA_REFRESH_MS", 300_000);
    if interval.is_zero() {
        tracing::info!("Deck-service masterdata refresh loop disabled");
        return;
    }

    let requested_base_dir = env::var("DECK_MASTERDATA_DIR")
        .or_else(|_| env::var("DECK_MASTERDATA_BASE_DIR"))
        .unwrap_or_default();
    let regions = directory_regions("DECK_MASTERDATA_REGIONS", registry_regions);
    if regions.is_empty() {
        tracing::info!(
            "Deck-service directory masterdata refresh loop idle: every region comes from the registry"
        );
        return;
    }
    let mut known = HashMap::new();
    for region in &regions {
        if let Ok(Some(signature)) = masterdata_signature(&requested_base_dir, region) {
            known.insert(region.clone(), signature);
        }
    }

    tracing::info!(
        refresh_ms = interval.as_millis() as u64,
        regions = %regions.join(","),
        "Deck-service masterdata refresh loop started"
    );

    std::thread::spawn(move || {
        loop {
            std::thread::sleep(interval);
            refresh_masterdata_regions(state.as_ref(), &requested_base_dir, &regions, &mut known);
        }
    });
}

fn refresh_masterdata_regions(
    state: &AppState,
    requested_base_dir: &str,
    regions: &[String],
    known: &mut HashMap<String, MasterdataSignature>,
) {
    for region in regions {
        let signature = match masterdata_signature(requested_base_dir, region) {
            Ok(Some(signature)) => signature,
            Ok(None) => {
                tracing::warn!(
                    region = %region,
                    requested_base_dir = %requested_base_dir,
                    "Skipping masterdata refresh because no directory was resolved"
                );
                continue;
            }
            Err(err) => {
                tracing::warn!(
                    region = %region,
                    requested_base_dir = %requested_base_dir,
                    error = %err,
                    "Failed to check masterdata refresh signature"
                );
                continue;
            }
        };

        if known
            .get(region)
            .is_some_and(|previous| previous.hash == signature.hash)
        {
            continue;
        }

        tracing::info!(
            region = %region,
            resolved_base_dir = %signature.base_dir,
            file_count = signature.file_count,
            "Detected deck-service masterdata update"
        );
        if let Some(applied) =
            update_masterdata_region(state, requested_base_dir, region, "refresh")
        {
            known.insert(region.clone(), applied);
        }
    }
}

fn update_masterdata_region(
    state: &AppState,
    requested_base_dir: &str,
    region: &str,
    reason: &'static str,
) -> Option<MasterdataSignature> {
    let signature = match masterdata_signature(requested_base_dir, region) {
        Ok(Some(signature)) => signature,
        Ok(None) => {
            tracing::warn!(
                region = %region,
                requested_base_dir = %requested_base_dir,
                reason,
                "Skipping masterdata update because no directory was resolved"
            );
            return None;
        }
        Err(err) => {
            tracing::warn!(
                region = %region,
                requested_base_dir = %requested_base_dir,
                reason,
                error = %err,
                "Skipping masterdata update because signature check failed"
            );
            return None;
        }
    };

    tracing::info!(
        region = %region,
        requested_base_dir = %requested_base_dir,
        resolved_base_dir = %signature.base_dir,
        reason,
        "Updating deck-service masterdata"
    );

    let mut engines = match state.engines.checkout_all(state.debug.lock_timeout) {
        Ok(engines) => engines,
        Err(err) => {
            tracing::error!(
                region = %region,
                requested_base_dir = %requested_base_dir,
                resolved_base_dir = %signature.base_dir,
                reason,
                error = %err.timeout_message(),
                "Failed to lock engine pool for masterdata update"
            );
            return None;
        }
    };

    let Some(engine) = engines.iter().next() else {
        tracing::error!(
            region = %region,
            reason,
            "Engine pool is empty; cannot update masterdata"
        );
        return None;
    };
    if let Err(err) = engine.update_masterdata(&signature.base_dir, region) {
        tracing::error!(
            region = %region,
            resolved_base_dir = %signature.base_dir,
            reason,
            error = %err,
            "Failed to update deck-service masterdata"
        );
        return None;
    }

    let evicted = invalidate_userdata(
        &state.userdata_cache,
        &mut engines,
        UserdataInvalidation::Region(region),
    );
    tracing::info!(
        region = %region,
        resolved_base_dir = %signature.base_dir,
        engine_count = engines.len(),
        evicted_userdata = evicted,
        file_count = signature.file_count,
        reason,
        "Updated deck-service masterdata"
    );
    Some(signature)
}

fn preload_musicmetas(state: &AppState, registry_regions: &[String]) {
    let requested_base_dir = env::var("DECK_MUSICMETAS_DIR")
        .or_else(|_| env::var("DECK_MUSICMETAS_BASE_DIR"))
        .or_else(|_| env::var("DECK_MASTERDATA_DIR"))
        .or_else(|_| env::var("DECK_MASTERDATA_BASE_DIR"))
        .unwrap_or_else(|_| "/app/data".into());
    let regions = directory_regions("DECK_MUSICMETAS_REGIONS", registry_regions);

    for region in regions {
        let env_file_name = format!("DECK_MUSICMETAS_FILE_{}", region.to_ascii_uppercase());
        let resolved_file_path = env::var(&env_file_name)
            .unwrap_or_else(|_| resolve_musicmetas_file_path(&requested_base_dir, &region));
        if resolved_file_path.trim().is_empty() {
            tracing::warn!(
                region = %region,
                requested_base_dir = %requested_base_dir,
                "Skipping music metas preload because no file was resolved"
            );
            continue;
        }

        if !Path::new(&resolved_file_path).is_file() {
            tracing::warn!(
                region = %region,
                requested_base_dir = %requested_base_dir,
                resolved_file_path = %resolved_file_path,
                "Skipping music metas preload because the file does not exist"
            );
            continue;
        }

        tracing::info!(
            region = %region,
            requested_base_dir = %requested_base_dir,
            resolved_file_path = %resolved_file_path,
            "Preloading deck-service music metas"
        );

        let engines = match state.engines.checkout_all(state.debug.lock_timeout) {
            Ok(engines) => engines,
            Err(err) => {
                tracing::error!(
                    region = %region,
                    requested_base_dir = %requested_base_dir,
                    resolved_file_path = %resolved_file_path,
                    error = %err.timeout_message(),
                    "Failed to lock engine pool for music metas preload"
                );
                continue;
            }
        };

        let Some(engine) = engines.iter().next() else {
            tracing::error!(
                region = %region,
                "Engine pool is empty; cannot preload music metas"
            );
            continue;
        };
        if let Err(err) = engine.update_musicmetas(&resolved_file_path, &region) {
            tracing::error!(
                region = %region,
                resolved_file_path = %resolved_file_path,
                error = %err,
                "Failed to preload deck-service music metas"
            );
            continue;
        }

        tracing::info!(
            region = %region,
            resolved_file_path = %resolved_file_path,
            engine_count = engines.len(),
            "Preloaded deck-service music metas"
        );
    }
}

fn resolve_musicmetas_file_path(base_dir: &str, region: &str) -> String {
    let trimmed = base_dir.trim();
    if trimmed.is_empty() {
        return String::new();
    }

    let base_path = Path::new(trimmed);
    if base_path.is_file() {
        return trimmed.to_string();
    }

    let filename = musicmetas_filename(region);
    let candidates = [
        base_path.join(filename),
        base_path.join("data").join(filename),
    ];
    for candidate in &candidates {
        if candidate.is_file() {
            return candidate.to_string_lossy().into_owned();
        }
    }

    candidates[0].to_string_lossy().into_owned()
}

fn musicmetas_filename(region: &str) -> &'static str {
    match region {
        "cn" => "music_metas-cn.json",
        "tw" => "music_metas-tc.json",
        "en" => "music_metas-en.json",
        "kr" => "music_metas-kr.json",
        _ => "music_metas.json",
    }
}

fn env_csv(name: &str, default: &[&str]) -> Vec<String> {
    match env::var(name) {
        Ok(raw) => {
            let values = raw
                .split(',')
                .map(str::trim)
                .filter(|item| !item.is_empty())
                .map(|item| item.to_ascii_lowercase())
                .collect::<Vec<_>>();
            if values.is_empty() {
                default.iter().map(|item| (*item).to_string()).collect()
            } else {
                values
            }
        }
        Err(_) => default.iter().map(|item| (*item).to_string()).collect(),
    }
}

/// Mirrors the engine's RL seed cache path selection (base-deck-recommend.cpp): only the
/// literal `"1"` disables, no trimming. `None` = the engine will not persist RL seeds.
fn resolve_rl_seed_cache_path(
    disable: Option<&str>,
    file: Option<&str>,
    data_dir: Option<&str>,
) -> Option<PathBuf> {
    if disable == Some("1") {
        return None;
    }
    if let Some(file) = file.filter(|f| !f.is_empty()) {
        return Some(PathBuf::from(file));
    }
    data_dir
        .filter(|d| !d.is_empty())
        .map(|d| Path::new(d).join("rl_seed_cache.tsv"))
}

/// Opens `<path>.tmp` (the engine's own temp name) for append/create, then removes it.
/// Parent directories are not created, matching the engine.
fn probe_rl_seed_cache(path: &Path) -> std::io::Result<()> {
    let mut tmp = path.as_os_str().to_owned();
    tmp.push(".tmp");
    let tmp = PathBuf::from(tmp);
    std::fs::OpenOptions::new()
        .append(true)
        .create(true)
        .open(&tmp)?;
    std::fs::remove_file(&tmp)
}

fn log_rl_seed_cache_status() {
    // The engine reads the raw env vars, so the probe does too (not the resolved data dir).
    let disable = env::var("DECK_RL_SEED_CACHE_DISABLE").ok();
    let file = env::var("DECK_RL_SEED_CACHE_FILE").ok();
    let data_dir = env::var("DECK_DATA_DIR").ok();
    match resolve_rl_seed_cache_path(disable.as_deref(), file.as_deref(), data_dir.as_deref()) {
        None => {
            tracing::info!("RL seed cache disabled (DECK_RL_SEED_CACHE_DISABLE=1 or no path)")
        }
        Some(path) => match probe_rl_seed_cache(&path) {
            Ok(()) => tracing::info!(path = %path.display(), "RL seed cache enabled"),
            Err(err) => tracing::warn!(
                path = %path.display(),
                error = %err,
                "RL seed cache path is not writable; RL warm start will persist nothing"
            ),
        },
    }
}

#[cfg(test)]
mod tests {
    use std::path::PathBuf;

    use super::{effective_engine_thread_count, probe_rl_seed_cache, resolve_rl_seed_cache_path};

    #[test]
    fn rl_seed_cache_path_mirrors_engine_precedence() {
        assert_eq!(
            resolve_rl_seed_cache_path(Some("1"), Some("/x"), Some("/d")),
            None
        );
        assert_eq!(
            resolve_rl_seed_cache_path(Some("true"), Some("/x"), Some("/d")),
            Some(PathBuf::from("/x"))
        );
        assert_eq!(
            resolve_rl_seed_cache_path(Some(" 1"), None, Some("/d")),
            Some(PathBuf::from("/d/rl_seed_cache.tsv"))
        );
        assert_eq!(
            resolve_rl_seed_cache_path(None, Some(""), Some("/d")),
            Some(PathBuf::from("/d/rl_seed_cache.tsv"))
        );
        assert_eq!(resolve_rl_seed_cache_path(None, None, Some("")), None);
        assert_eq!(resolve_rl_seed_cache_path(None, None, None), None);
    }

    #[test]
    fn rl_seed_cache_probe_reports_writability() {
        let dir = std::env::temp_dir().join(format!("deck-rl-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("rl_seed_cache.tsv");
        assert!(probe_rl_seed_cache(&path).is_ok());
        assert!(!dir.join("rl_seed_cache.tsv.tmp").exists());
        assert!(!path.exists());
        std::fs::remove_dir_all(&dir).unwrap();

        let missing = dir.join("missing").join("rl_seed_cache.tsv");
        assert!(probe_rl_seed_cache(&missing).is_err());
    }

    #[test]
    fn engine_threads_default_to_serial() {
        assert_eq!(effective_engine_thread_count(None, 8), 1);
        assert_eq!(effective_engine_thread_count(Some("invalid"), 8), 1);
        assert_eq!(effective_engine_thread_count(Some("0"), 8), 1);
    }

    #[test]
    fn engine_threads_are_clamped_to_available_parallelism() {
        assert_eq!(effective_engine_thread_count(Some("4"), 8), 4);
        assert_eq!(effective_engine_thread_count(Some("16"), 8), 8);
        assert_eq!(effective_engine_thread_count(Some("4"), 0), 1);
    }
}
