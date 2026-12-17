//! Bearer-token authentication for the admin routes (`/update/*`).
//!
//! `DECK_ADMIN_TOKEN` holds one or more comma-separated tokens (several at once
//! allow rotation without downtime). When it is unset or empty the admin routes
//! stay open, as before, and startup logs a warning; set it on every node once
//! all callers (Haruki Cloud) send `Authorization: Bearer <token>`.
//!
//! The check runs as the outermost middleware, before body-size limits and zstd
//! decoding, so an unauthenticated caller cannot make the service read or
//! decompress a large body.

use std::sync::Arc;

use axum::extract::{Request, State};
use axum::http::header::{AUTHORIZATION, WWW_AUTHENTICATE};
use axum::http::{HeaderValue, StatusCode};
use axum::middleware::Next;
use axum::response::{IntoResponse, Response};
use sonic_rs::json;

pub const ADMIN_TOKEN_ENV: &str = "DECK_ADMIN_TOKEN";
/// Tokens shorter than this are refused at startup: they are guessable.
pub const MIN_TOKEN_LEN: usize = 16;

#[derive(Debug, Default)]
pub struct AdminAuth {
    tokens: Vec<Vec<u8>>,
}

impl AdminAuth {
    /// Reads `DECK_ADMIN_TOKEN`. Panics on a token shorter than
    /// [`MIN_TOKEN_LEN`] so a typo cannot silently weaken the check.
    pub fn from_env() -> Self {
        let raw = std::env::var(ADMIN_TOKEN_ENV).unwrap_or_default();
        Self::from_setting(&raw).unwrap_or_else(|err| panic!("{ADMIN_TOKEN_ENV}: {err}"))
    }

    /// Parses the `DECK_ADMIN_TOKEN` value. Empty or whitespace disables auth;
    /// a non-empty value that yields no token (for example `","`) is an error,
    /// so a broken setting cannot silently leave the admin routes open.
    pub fn from_setting(raw: &str) -> Result<Self, String> {
        let auth = Self::from_tokens(raw.split(','))?;
        if !raw.trim().is_empty() && !auth.is_enabled() {
            return Err("the value is set but contains no token".to_owned());
        }
        Ok(auth)
    }

    pub fn from_tokens<'a>(tokens: impl IntoIterator<Item = &'a str>) -> Result<Self, String> {
        let mut out = Vec::new();
        for token in tokens.into_iter().map(str::trim).filter(|t| !t.is_empty()) {
            if token.len() < MIN_TOKEN_LEN {
                return Err(format!(
                    "every admin token must have at least {MIN_TOKEN_LEN} characters"
                ));
            }
            out.push(token.as_bytes().to_vec());
        }
        Ok(Self { tokens: out })
    }

    pub fn is_enabled(&self) -> bool {
        !self.tokens.is_empty()
    }

    /// True when auth is disabled or the header carries one of the tokens.
    pub fn authorize(&self, header: Option<&HeaderValue>) -> bool {
        if !self.is_enabled() {
            return true;
        }
        let Some(presented) = header
            .and_then(|value| value.to_str().ok())
            .and_then(|value| {
                let (scheme, rest) = value.split_once(' ')?;
                scheme.eq_ignore_ascii_case("bearer").then(|| rest.trim())
            })
        else {
            return false;
        };
        // Compare against every token so the time taken does not reveal which one matched.
        self.tokens.iter().fold(false, |found, token| {
            found | constant_time_eq(token, presented.as_bytes())
        })
    }
}

/// Whether `path` is an admin route.
pub fn is_admin_path(path: &str) -> bool {
    path.starts_with("/update/")
}

fn constant_time_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

pub async fn require_admin(
    State(auth): State<Arc<AdminAuth>>,
    request: Request,
    next: Next,
) -> Response {
    if is_admin_path(request.uri().path()) && !auth.authorize(request.headers().get(AUTHORIZATION))
    {
        let mut response = (
            StatusCode::UNAUTHORIZED,
            axum::Json(json!({ "error": "admin endpoint requires a valid bearer token" })),
        )
            .into_response();
        response
            .headers_mut()
            .insert(WWW_AUTHENTICATE, HeaderValue::from_static("Bearer"));
        return response;
    }
    next.run(request).await
}

#[cfg(test)]
mod tests {
    use super::*;
    use axum::Router;
    use axum::body::Body;
    use axum::routing::{get, post};
    use tower::ServiceExt;

    const TOKEN: &str = "0123456789abcdef-token";
    const OTHER: &str = "fedcba9876543210-other";

    fn app(auth: AdminAuth) -> Router {
        Router::new()
            .route("/update/musicmetas/string", post(|| async { "updated" }))
            .route("/recommend", post(|| async { "recommended" }))
            .route("/state/masterdata", get(|| async { "state" }))
            .layer(axum::middleware::from_fn_with_state(
                Arc::new(auth),
                require_admin,
            ))
    }

    async fn status(app: Router, method: &str, path: &str, auth: Option<&str>) -> StatusCode {
        let mut request = Request::builder().method(method).uri(path);
        if let Some(value) = auth {
            request = request.header(AUTHORIZATION, value);
        }
        app.oneshot(request.body(Body::empty()).unwrap())
            .await
            .unwrap()
            .status()
    }

    #[tokio::test]
    async fn disabled_auth_keeps_admin_routes_open() {
        let auth = AdminAuth::from_tokens(["", " "]).unwrap();
        assert!(!auth.is_enabled());
        assert_eq!(
            status(app(auth), "POST", "/update/musicmetas/string", None).await,
            StatusCode::OK
        );
    }

    #[tokio::test]
    async fn enabled_auth_requires_a_listed_bearer_token() {
        let make = || AdminAuth::from_tokens([TOKEN, OTHER]).unwrap();
        let path = "/update/musicmetas/string";
        assert_eq!(
            status(app(make()), "POST", path, None).await,
            StatusCode::UNAUTHORIZED
        );
        assert_eq!(
            status(
                app(make()),
                "POST",
                path,
                Some("Bearer wrong-token-of-length")
            )
            .await,
            StatusCode::UNAUTHORIZED
        );
        assert_eq!(
            status(app(make()), "POST", path, Some(TOKEN)).await,
            StatusCode::UNAUTHORIZED,
            "the scheme is required"
        );
        assert_eq!(
            status(app(make()), "POST", path, Some(&format!("Basic {TOKEN}"))).await,
            StatusCode::UNAUTHORIZED
        );
        assert_eq!(
            status(app(make()), "POST", path, Some(&format!("Bearer {TOKEN}"))).await,
            StatusCode::OK
        );
        assert_eq!(
            status(app(make()), "POST", path, Some(&format!("bearer {OTHER}"))).await,
            StatusCode::OK,
            "every listed token is accepted, scheme case-insensitively"
        );
    }

    #[tokio::test]
    async fn user_routes_never_need_the_token() {
        let make = || AdminAuth::from_tokens([TOKEN]).unwrap();
        assert_eq!(
            status(app(make()), "POST", "/recommend", None).await,
            StatusCode::OK
        );
        assert_eq!(
            status(app(make()), "GET", "/state/masterdata", None).await,
            StatusCode::OK
        );
    }

    #[test]
    fn setting_without_any_token_is_refused() {
        assert!(!AdminAuth::from_setting("").unwrap().is_enabled());
        assert!(!AdminAuth::from_setting("  ").unwrap().is_enabled());
        assert!(AdminAuth::from_setting(",").is_err());
        assert!(AdminAuth::from_setting(" , ,").is_err());
        assert!(
            AdminAuth::from_setting(&format!("{TOKEN},"))
                .unwrap()
                .is_enabled()
        );
        assert!(
            AdminAuth::from_setting(&format!("{TOKEN},{OTHER}"))
                .unwrap()
                .is_enabled()
        );
    }

    #[test]
    fn short_tokens_are_refused() {
        assert!(AdminAuth::from_tokens(["short"]).is_err());
        assert!(AdminAuth::from_tokens([TOKEN, "short"]).is_err());
    }

    #[tokio::test]
    async fn unauthorized_response_carries_the_challenge() {
        let response = app(AdminAuth::from_tokens([TOKEN]).unwrap())
            .oneshot(
                Request::builder()
                    .method("POST")
                    .uri("/update/musicmetas/string")
                    .body(Body::empty())
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::UNAUTHORIZED);
        assert_eq!(response.headers().get(WWW_AUTHENTICATE).unwrap(), "Bearer");
    }

    #[test]
    fn authorize_trims_the_token_and_rejects_an_empty_one() {
        let auth = AdminAuth::from_tokens([TOKEN]).unwrap();
        assert!(!auth.authorize(None));
        assert!(!auth.authorize(Some(&HeaderValue::from_static("Bearer "))));
        assert!(auth.authorize(Some(
            &HeaderValue::from_str(&format!("Bearer  {TOKEN} ")).unwrap()
        )));
    }
}
