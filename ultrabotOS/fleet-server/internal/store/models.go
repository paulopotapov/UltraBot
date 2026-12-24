package store

import (
	"encoding/json"
	"time"
)

type User struct {
	Username     string    `json:"username"`
	PasswordHash string    `json:"-"`
	Role         string    `json:"role"`
	Disabled     bool      `json:"disabled"`
	CreatedAt    time.Time `json:"created_at"`
}

type Group struct {
	Name      string    `json:"name"`
	Devices   int       `json:"devices"`
	CreatedBy string    `json:"created_by"`
	CreatedAt time.Time `json:"created_at"`
}

type Device struct {
	ID                string          `json:"id"`
	DisplayName       string          `json:"display_name"`
	GroupName         *string         `json:"group"`
	Profile           string          `json:"profile"`
	Virtual           bool            `json:"virtual"`
	ReportedVirtual   bool            `json:"-"`
	Status            string          `json:"status"`
	Health            string          `json:"health"`
	CurrentVersion    string          `json:"current_version"`
	PreviousVersion   string          `json:"previous_version"`
	InstalledVersions []string        `json:"installed_versions"`
	AgentVersion      string          `json:"agent_version"`
	OS                string          `json:"os"`
	Kernel            string          `json:"kernel"`
	Arch              string          `json:"arch"`
	BootID            string          `json:"-"`
	BootStartedMs     int64           `json:"-"`
	LastSeq           int64           `json:"-"`
	EnrolledAt        *time.Time      `json:"enrolled_at"`
	LastSeenAt        *time.Time      `json:"last_seen_at"`
	RevokedAt         *time.Time      `json:"revoked_at"`
	CertSerial        string          `json:"-"`
	CertNotAfter      *time.Time      `json:"cert_not_after"`
	ReservedReason    string          `json:"reserved_reason"`
	ReservedBy        string          `json:"reserved_by"`
	ReservedAt        *time.Time      `json:"reserved_at"`
	RttMs             *float64        `json:"rtt_ms"`
	Telemetry         json.RawMessage `json:"telemetry"`
	Services          []Service       `json:"services"`
	Simulated         []Reading       `json:"simulated"`
}

type Service struct {
	Name           string    `json:"name"`
	State          string    `json:"state"`
	Critical       bool      `json:"critical"`
	PID            int32     `json:"pid"`
	Restarts       uint32    `json:"restarts"`
	Since          time.Time `json:"since"`
	LastExitCode   int32     `json:"last_exit_code"`
	LastExitSignal int32     `json:"last_exit_signal"`
	Detail         string    `json:"detail"`
	CPUPercent     *float64  `json:"cpu_percent"`
	RSSBytes       int64     `json:"rss_bytes"`
}

type Reading struct {
	Name  string  `json:"name"`
	Value float64 `json:"value"`
	Unit  string  `json:"unit"`
}

// Sample is the latest telemetry kept on the device. A pointer is nil when the value was not measured.
type Sample struct {
	At             time.Time `json:"at"`
	CPUPercent     *float64  `json:"cpu_percent"`
	MemUsedBytes   int64     `json:"mem_used_bytes"`
	MemLimitBytes  int64     `json:"mem_limit_bytes"`
	DiskUsedBytes  int64     `json:"disk_used_bytes"`
	DiskTotalBytes int64     `json:"disk_total_bytes"`
	RxBytes        int64     `json:"rx_bytes"`
	TxBytes        int64     `json:"tx_bytes"`
	RxBps          *float64  `json:"rx_bps"`
	TxBps          *float64  `json:"tx_bps"`
	Load1          float64   `json:"load1"`
	ProcessCount   uint32    `json:"process_count"`
}

type Point struct {
	At             time.Time `json:"at"`
	CPUPercent     *float64  `json:"cpu_percent" db:"cpu_percent"`
	MemUsedBytes   int64     `json:"mem_used_bytes"`
	MemLimitBytes  int64     `json:"mem_limit_bytes"`
	DiskUsedBytes  int64     `json:"disk_used_bytes"`
	DiskTotalBytes int64     `json:"disk_total_bytes"`
	RxBps          *float64  `json:"rx_bps"`
	TxBps          *float64  `json:"tx_bps"`
	RttMs          *float64  `json:"rtt_ms"`
}

type Event struct {
	Seq          int64             `json:"-"`
	ID           string            `json:"id"`
	DeviceID     *string           `json:"device_id"`
	At           time.Time         `json:"at"`
	ReceivedAt   time.Time         `json:"received_at"`
	Kind         string            `json:"kind"`
	Severity     string            `json:"severity"`
	Service      string            `json:"service"`
	ExperimentID string            `json:"experiment_id"`
	Message      string            `json:"message"`
	Attrs        map[string]string `json:"attrs"`
	Source       string            `json:"source"`
}

type Command struct {
	ID           string          `json:"id"`
	DeviceID     string          `json:"device_id"`
	Kind         string          `json:"kind"`
	Params       json.RawMessage `json:"params"`
	Payload      []byte          `json:"-"`
	State        string          `json:"state"`
	Message      string          `json:"message"`
	LogLines     []string        `json:"log_lines"`
	CreatedBy    string          `json:"created_by"`
	CreatedAt    time.Time       `json:"created_at"`
	ExpiresAt    time.Time       `json:"expires_at"`
	SentAt       *time.Time      `json:"sent_at"`
	LastSentAt   *time.Time      `json:"-"`
	AcceptedAt   *time.Time      `json:"accepted_at"`
	FinishedAt   *time.Time      `json:"finished_at"`
	Attempts     int             `json:"attempts"`
	DeploymentID *string         `json:"deployment_id"`
	ExperimentID *string         `json:"experiment_id"`
}

func (c *Command) Finished() bool {
	return c.State == "succeeded" || c.State == "failed" || c.State == "rejected" || c.State == "expired"
}

type Release struct {
	Version          string          `json:"version"`
	Name             string          `json:"name"`
	Notes            string          `json:"notes"`
	Status           string          `json:"status"`
	QuarantineReason string          `json:"quarantine_reason"`
	Manifest         json.RawMessage `json:"manifest"`
	Signature        []byte          `json:"-"`
	KeyID            string          `json:"key_id"`
	SignatureValid   bool            `json:"signature_valid"`
	VerifiedAt       time.Time       `json:"verified_at"`
	SHA256           string          `json:"sha256" db:"sha256"`
	Size             int64           `json:"size"`
	UploadedBy       string          `json:"uploaded_by"`
	UploadedAt       time.Time       `json:"uploaded_at"`
}

type DeployConfig struct {
	CanaryCount     int   `json:"canary_count"`
	Concurrency     int   `json:"concurrency"`
	MaxFailures     int   `json:"max_failures"`
	HealthTimeoutMS int64 `json:"health_timeout_ms"`
	SoakMS          int64 `json:"soak_ms"`
	MaxRetries      int   `json:"max_retries"`
	OfflineWaitMS   int64 `json:"offline_wait_ms"`
	Force           bool  `json:"force"`
}

type Deployment struct {
	ID              string       `json:"id"`
	Version         string       `json:"version"`
	Strategy        string       `json:"strategy"`
	State           string       `json:"state"`
	StateReason     string       `json:"state_reason"`
	Config          DeployConfig `json:"config"`
	CreatedBy       string       `json:"created_by"`
	CreatedAt       time.Time    `json:"created_at"`
	ScheduledAt     *time.Time   `json:"scheduled_at"`
	StartedAt       *time.Time   `json:"started_at"`
	FinishedAt      *time.Time   `json:"finished_at"`
	CancelRequested bool         `json:"-"`
	AutoRollback    bool         `json:"-"`
	Withdrawn       bool         `json:"-"` // its devices are to return to their previous version
	ExperimentID    *string      `json:"experiment_id"`
	Targets         []Target     `json:"targets" db:"-"`
}

func (d *Deployment) Finished() bool {
	switch d.State {
	case "scheduled", "running", "paused", "rolling_back":
		return false
	}
	return true
}

type Target struct {
	DeploymentID      string     `json:"-"`
	DeviceID          string     `json:"device_id"`
	State             string     `json:"state"`
	Wave              int        `json:"wave"`
	FromVersion       string     `json:"from_version"`
	Attempts          int        `json:"attempts"`
	AttemptBase       int        `json:"-"`
	Message           string     `json:"message"`
	BytesDone         int64      `json:"bytes_done"`
	BytesTotal        int64      `json:"bytes_total"`
	CommandID         *string    `json:"-"`
	RollbackCommandID *string    `json:"-"`
	LastUpdateMs      int64      `json:"-"`
	WaitingSince      *time.Time `json:"-"`
	HealthySince      *time.Time `json:"-"`
	UnhealthySince    *time.Time `json:"-"`
	DeadlineAt        *time.Time `json:"-"`
	StartedAt         *time.Time `json:"started_at"`
	FinishedAt        *time.Time `json:"finished_at"`
	Active            bool       `json:"-"`
}

type Baseline struct {
	Version       string   `json:"version,omitempty"`
	Critical      []string `json:"critical,omitempty"`
	Value         float64  `json:"value,omitempty"`     // measured before the fault
	Threshold     float64  `json:"threshold,omitempty"` // a measurement at or above it is evidence
	OnlineDevices []string `json:"online_devices,omitempty"`
	Release       string   `json:"release,omitempty"` // deployed by the experiment
}

type Experiment struct {
	ID              string     `json:"id"`
	Kind            string     `json:"kind"`
	DeviceID        *string    `json:"device_id"`
	Service         string     `json:"service"`
	DurationMs      int64      `json:"duration_ms"`
	Magnitude       int        `json:"magnitude"`
	State           string     `json:"state"`
	Expected        string     `json:"expected"`
	Baseline        Baseline   `json:"baseline"`
	CreatedBy       string     `json:"created_by"`
	StartedAt       time.Time  `json:"started_at"`
	DeadlineAt      time.Time  `json:"deadline_at"`
	InjectedAt      *time.Time `json:"injected_at"`
	DetectedAt      *time.Time `json:"detected_at"`
	ClearedAt       *time.Time `json:"cleared_at"`
	RecoveredAt     *time.Time `json:"recovered_at"`
	FinishedAt      *time.Time `json:"finished_at"`
	DetectionMs     *int64     `json:"detection_ms"`
	RecoveryMs      *int64     `json:"recovery_ms"`
	AvailabilityPct *float64   `json:"availability_pct"`
	Outcome         string     `json:"outcome"`
	Evidence        []string   `json:"evidence"`
	CommandID       *string    `json:"command_id"`
	DeploymentID    *string    `json:"deployment_id"`
}

func (x *Experiment) Device() string {
	if x.DeviceID == nil {
		return ""
	}
	return *x.DeviceID
}

type Audit struct {
	ID       int64     `json:"id"`
	At       time.Time `json:"at"`
	Actor    string    `json:"actor"`
	Role     string    `json:"role"`
	Action   string    `json:"action"`
	Target   string    `json:"target"`
	Outcome  string    `json:"outcome"`
	RemoteIP string    `json:"remote_ip"`
	Detail   string    `json:"detail"`
}

type HealthEntry struct {
	DeviceID string
	Subject  string
	At       time.Time
	Up       *bool
}

func init() {
	// The API promises UTC timestamps, and pgx returns times in the local zone.
	time.Local = time.UTC
}
