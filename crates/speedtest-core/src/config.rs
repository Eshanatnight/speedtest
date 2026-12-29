//! Validated configuration newtypes and builder for speed test runs.

use std::fmt;
use std::str::FromStr;
use std::time::Duration;

use crate::{ErrorKind, SpeedTestError, default_endpoint, validate_endpoint};

/// Minimum allowed number of latency probes.
pub const MIN_PINGS: usize = 1;
/// Maximum allowed number of latency probes.
pub const MAX_PINGS: usize = 50;
/// Default number of latency probes.
pub const DEFAULT_PINGS: usize = 10;

/// Minimum allowed number of parallel transfer streams.
pub const MIN_STREAMS: usize = 1;
/// Maximum allowed number of parallel transfer streams.
pub const MAX_STREAMS: usize = 8;
/// Default number of parallel transfer streams.
pub const DEFAULT_STREAMS: usize = 4;

/// Minimum allowed duration per transfer phase (seconds).
pub const MIN_DURATION_S: u64 = 1;
/// Maximum allowed duration per transfer phase (seconds).
pub const MAX_DURATION_S: u64 = 60;
/// Default duration per transfer phase (seconds).
pub const DEFAULT_DURATION_S: u64 = 8;

/// Default connection timeout (seconds).
pub const DEFAULT_CONNECT_TIMEOUT_S: u64 = 10;

/// Validated latency probe count (`1..=50`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[cfg_attr(feature = "serde", serde(try_from = "usize", into = "usize"))]
pub struct PingCount(usize);

impl PingCount {
    /// Constructs a validated [`PingCount`].
    ///
    /// # Errors
    /// Returns [`ErrorKind::InvalidArgument`] if `value` is outside `1..=50`.
    pub fn try_new(value: usize) -> Result<Self, SpeedTestError> {
        if (MIN_PINGS..=MAX_PINGS).contains(&value) {
            Ok(Self(value))
        } else {
            Err(SpeedTestError::invalid_argument(format!(
                "ping count {value} is out of range [{MIN_PINGS}, {MAX_PINGS}]"
            )))
        }
    }

    /// Returns the inner probe count.
    #[must_use]
    pub const fn get(self) -> usize {
        self.0
    }
}

impl Default for PingCount {
    fn default() -> Self {
        Self(DEFAULT_PINGS)
    }
}

impl TryFrom<usize> for PingCount {
    type Error = SpeedTestError;

    fn try_from(value: usize) -> Result<Self, Self::Error> {
        Self::try_new(value)
    }
}

impl From<PingCount> for usize {
    fn from(value: PingCount) -> Self {
        value.0
    }
}

impl fmt::Display for PingCount {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.0)
    }
}

/// Validated parallel transfer stream count (`1..=8`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[cfg_attr(feature = "serde", serde(try_from = "usize", into = "usize"))]
pub struct StreamCount(usize);

impl StreamCount {
    /// Constructs a validated [`StreamCount`].
    ///
    /// # Errors
    /// Returns [`ErrorKind::InvalidArgument`] if `value` is outside `1..=8`.
    pub fn try_new(value: usize) -> Result<Self, SpeedTestError> {
        if (MIN_STREAMS..=MAX_STREAMS).contains(&value) {
            Ok(Self(value))
        } else {
            Err(SpeedTestError::invalid_argument(format!(
                "stream count {value} is out of range [{MIN_STREAMS}, {MAX_STREAMS}]"
            )))
        }
    }

    /// Returns the inner stream count.
    #[must_use]
    pub const fn get(self) -> usize {
        self.0
    }
}

impl Default for StreamCount {
    fn default() -> Self {
        Self(DEFAULT_STREAMS)
    }
}

impl TryFrom<usize> for StreamCount {
    type Error = SpeedTestError;

    fn try_from(value: usize) -> Result<Self, Self::Error> {
        Self::try_new(value)
    }
}

impl From<StreamCount> for usize {
    fn from(value: StreamCount) -> Self {
        value.0
    }
}

impl fmt::Display for StreamCount {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.0)
    }
}

/// Validated per-phase transfer duration (`1s..=60s`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[cfg_attr(feature = "serde", serde(try_from = "u64", into = "u64"))]
pub struct PhaseDuration(Duration);

impl PhaseDuration {
    /// Constructs a validated [`PhaseDuration`] from whole seconds.
    ///
    /// # Errors
    /// Returns [`ErrorKind::InvalidArgument`] if `secs` is outside `1..=60`.
    pub fn try_from_secs(secs: u64) -> Result<Self, SpeedTestError> {
        if (MIN_DURATION_S..=MAX_DURATION_S).contains(&secs) {
            Ok(Self(Duration::from_secs(secs)))
        } else {
            Err(SpeedTestError::invalid_argument(format!(
                "phase duration {secs}s is out of range [{MIN_DURATION_S}, {MAX_DURATION_S}]"
            )))
        }
    }

    /// Constructs a validated [`PhaseDuration`], validating its whole-second component.
    ///
    /// # Errors
    /// Returns [`ErrorKind::InvalidArgument`] if `duration.as_secs()` is outside `1..=60`.
    pub fn try_new(duration: Duration) -> Result<Self, SpeedTestError> {
        Self::try_from_secs(duration.as_secs())
    }

    /// Returns the duration in whole seconds.
    #[must_use]
    pub const fn as_secs(self) -> u64 {
        self.0.as_secs()
    }

    /// Returns the underlying [`Duration`].
    #[must_use]
    pub const fn as_duration(self) -> Duration {
        self.0
    }
}

impl Default for PhaseDuration {
    fn default() -> Self {
        Self(Duration::from_secs(DEFAULT_DURATION_S))
    }
}

impl TryFrom<u64> for PhaseDuration {
    type Error = SpeedTestError;

    fn try_from(secs: u64) -> Result<Self, Self::Error> {
        Self::try_from_secs(secs)
    }
}

impl From<PhaseDuration> for u64 {
    fn from(value: PhaseDuration) -> Self {
        value.as_secs()
    }
}

impl TryFrom<Duration> for PhaseDuration {
    type Error = SpeedTestError;

    fn try_from(value: Duration) -> Result<Self, Self::Error> {
        Self::try_new(value)
    }
}

impl From<PhaseDuration> for Duration {
    fn from(value: PhaseDuration) -> Self {
        value.0
    }
}

impl fmt::Display for PhaseDuration {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}s", self.as_secs())
    }
}

/// Validated and normalized `http://` or `https://` endpoint URL.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[cfg_attr(feature = "serde", serde(try_from = "String", into = "String"))]
pub struct EndpointUrl(String);

impl EndpointUrl {
    /// Validates and normalizes `raw` using the core URL parser.
    ///
    /// # Errors
    /// Returns [`ErrorKind::InvalidArgument`] if `raw` is not a valid `http://` or `https://` URL.
    pub fn try_new(raw: impl AsRef<str>) -> Result<Self, SpeedTestError> {
        let normalized = validate_endpoint(raw.as_ref())?;
        Ok(Self(normalized))
    }

    /// Returns the normalized URL string slice.
    #[must_use]
    pub fn as_str(&self) -> &str {
        &self.0
    }

    /// Consumes `self` and returns the owned normalized URL.
    #[must_use]
    pub fn into_string(self) -> String {
        self.0
    }
}

impl Default for EndpointUrl {
    fn default() -> Self {
        Self(default_endpoint().to_owned())
    }
}

impl AsRef<str> for EndpointUrl {
    fn as_ref(&self) -> &str {
        &self.0
    }
}

impl FromStr for EndpointUrl {
    type Err = SpeedTestError;

    fn from_str(s: &str) -> Result<Self, Self::Err> {
        Self::try_new(s)
    }
}

impl TryFrom<String> for EndpointUrl {
    type Error = SpeedTestError;

    fn try_from(value: String) -> Result<Self, Self::Error> {
        Self::try_new(value)
    }
}

impl TryFrom<&str> for EndpointUrl {
    type Error = SpeedTestError;

    fn try_from(value: &str) -> Result<Self, Self::Error> {
        Self::try_new(value)
    }
}

impl From<EndpointUrl> for String {
    fn from(value: EndpointUrl) -> Self {
        value.0
    }
}

impl fmt::Display for EndpointUrl {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

/// IP address family selection for network requests.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub enum IpVersion {
    #[default]
    Auto,
    V4,
    V6,
}

/// Server endpoint protocol adapter.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub enum BackendKind {
    #[default]
    Cloudflare,
    LibreSpeed,
    Generic,
}

/// Builder for constructing validated [`crate::Config`] values.
#[derive(Debug, Clone)]
pub struct ConfigBuilder {
    endpoint: String,
    ping_count: usize,
    stream_count: usize,
    phase_duration_s: u64,
    connect_timeout: Duration,
    ip_version: IpVersion,
    backend: BackendKind,
    run_latency: bool,
    run_download: bool,
    run_upload: bool,
    proxy: Option<String>,
    interface_name: Option<String>,
    headers: Vec<String>,
}

impl Default for ConfigBuilder {
    fn default() -> Self {
        Self {
            endpoint: default_endpoint().to_owned(),
            ping_count: DEFAULT_PINGS,
            stream_count: DEFAULT_STREAMS,
            phase_duration_s: DEFAULT_DURATION_S,
            connect_timeout: Duration::from_secs(DEFAULT_CONNECT_TIMEOUT_S),
            ip_version: IpVersion::Auto,
            backend: BackendKind::Cloudflare,
            run_latency: true,
            run_download: true,
            run_upload: true,
            proxy: None,
            interface_name: None,
            headers: Vec::new(),
        }
    }
}

impl ConfigBuilder {
    /// Creates a builder initialized with default speed test settings.
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    /// Sets the target server URL (validated on [`Self::build`]).
    pub fn endpoint(&mut self, url: impl Into<String>) -> &mut Self {
        self.endpoint = url.into();
        self
    }

    /// Sets the number of latency probes (validated on [`Self::build`]).
    pub fn ping_count(&mut self, count: usize) -> &mut Self {
        self.ping_count = count;
        self
    }

    /// Sets the number of parallel transfer streams (validated on [`Self::build`]).
    pub fn stream_count(&mut self, count: usize) -> &mut Self {
        self.stream_count = count;
        self
    }

    /// Sets the duration per transfer phase in seconds (validated on [`Self::build`]).
    pub fn phase_duration_secs(&mut self, secs: u64) -> &mut Self {
        self.phase_duration_s = secs;
        self
    }

    /// Sets the connection timeout.
    pub fn connect_timeout(&mut self, timeout: Duration) -> &mut Self {
        self.connect_timeout = timeout;
        self
    }

    /// Selects the IP address family (`Auto`, `V4`, or `V6`).
    pub fn ip_version(&mut self, version: IpVersion) -> &mut Self {
        self.ip_version = version;
        self
    }

    /// Selects the server endpoint backend adapter.
    pub fn backend(&mut self, backend: BackendKind) -> &mut Self {
        self.backend = backend;
        self
    }

    /// Enables or disables the latency probe phase.
    pub fn run_latency(&mut self, enabled: bool) -> &mut Self {
        self.run_latency = enabled;
        self
    }

    /// Enables or disables the download throughput phase.
    pub fn run_download(&mut self, enabled: bool) -> &mut Self {
        self.run_download = enabled;
        self
    }

    /// Enables or disables the upload throughput phase.
    pub fn run_upload(&mut self, enabled: bool) -> &mut Self {
        self.run_upload = enabled;
        self
    }

    /// Sets an optional HTTP/SOCKS proxy URL.
    pub fn proxy(&mut self, proxy: Option<String>) -> &mut Self {
        self.proxy = proxy;
        self
    }

    /// Sets an optional network interface or source IP to bind to.
    pub fn interface_name(&mut self, interface: Option<String>) -> &mut Self {
        self.interface_name = interface;
        self
    }

    /// Sets extra HTTP headers (`Name: Value`) sent with requests.
    pub fn headers(&mut self, headers: Vec<String>) -> &mut Self {
        self.headers = headers;
        self
    }

    /// Validates all fields and builds a [`crate::Config`].
    ///
    /// # Errors
    /// Returns [`ErrorKind::InvalidArgument`] if any field is out of range, the URL is invalid,
    /// or all test phases are disabled.
    pub fn build(&self) -> Result<crate::Config, SpeedTestError> {
        let endpoint = EndpointUrl::try_new(&self.endpoint)?;
        let ping_count = PingCount::try_new(self.ping_count)?;
        let stream_count = StreamCount::try_new(self.stream_count)?;
        let phase_duration = PhaseDuration::try_from_secs(self.phase_duration_s)?;
        if self.connect_timeout.is_zero() {
            return Err(SpeedTestError {
                kind: ErrorKind::InvalidArgument,
                message: "connect timeout must be at least 1 second".to_owned(),
            });
        }
        if !self.run_latency && !self.run_download && !self.run_upload {
            return Err(SpeedTestError::invalid_argument(
                "at least one test phase must be enabled",
            ));
        }
        Ok(crate::Config {
            endpoint: endpoint.into_string(),
            ping_count: ping_count.get(),
            stream_count: stream_count.get(),
            phase_duration: phase_duration.as_duration(),
            connect_timeout: self.connect_timeout,
            ip_version: self.ip_version,
            backend: self.backend,
            run_latency: self.run_latency,
            run_download: self.run_download,
            run_upload: self.run_upload,
            proxy: self.proxy.clone(),
            interface_name: self.interface_name.clone(),
            headers: self.headers.clone(),
        })
    }
}
