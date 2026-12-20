"""Constants for the WT Running Board integration."""

from datetime import timedelta

DOMAIN = "wt_running_board"

CONF_KEY = "key"
CONF_SERIAL = "serial"

POLL_INTERVAL = timedelta(seconds=30)
# Drop the BLE link this long after the last operation: the module accepts one central, so the
# phone app (or the CLI) can connect between polls.
IDLE_DISCONNECT_S = 10.0
CONNECT_TIMEOUT_S = 30.0
# Event-log records kept for diagnostics (read incrementally on each poll)
LOG_KEEP = 32

SERVICE_OTA = "ota"
ATTR_BUNDLE_PATH = "bundle_path"

MODES = ["auto", "manual", "observe", "disabled"]
