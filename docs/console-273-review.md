# Aspia+ Console: review fixes

This update changes Console only. It uses the current Host and Router protocol;
no Host, Router, Client, clipboard or website changes are included.

## Computer lists and state

Computer presence icons use the same 16 px presentation before the friendly name
in all tools. Monitoring does not enlarge rows. Name sorting stays active during
refresh; batch updates preserve the selected sort, selected computer and selection.
A lock timer shows time since an observed lock/unlock, not time since Windows login.
Unknown transition time is shown as a dash. Unknown input is distinct from inactivity.

## Statistics

Statistics has its own adjustable 1–3600 second poll interval (initially 30).
Stop/Start controls its timer, pending work and active history requests. Closing or
hiding the Statistics tab stops its polling. Computers live polling is independent.
Late replies and delayed retries cannot revive a stopped history request. Host-local
history recording remains independent of whether Console is polling.

HTML and UTF-8 CSV reports export the selected group for the full Day/Week/Month
period, with totals and local-calendar daily rows. They include observation gaps,
traffic coverage and data status. Overlapping samples are counted once; missing
observations do not become idle time. Daily byte allocation sums to the total.

Network tracks use a shared linear scale. Visual thresholds remove small background
traffic without changing collected data or report totals. The detailed graph can
show all traffic or use the selected threshold. Zero and missing samples are distinct;
graphs do not interpolate through gaps. Enlarging the lower pane gives space to
the graph while the numeric summary remains compact. Speed and time graduations
adapt to the available graph size.

## Network resources

Closing selected file handles preserves unaffected rows and refreshes only affected
servers. Ctrl/Shift selection is supported. One confirmation precedes the batch;
timeouts are reported as unconfirmed, and destructive requests are not retried.

The account matrix has one row per computer and one column per selected file server.
It includes Aspia name/ID, Windows name, local IP and observed account names.
Missing, failed and partial observations remain distinguishable. This is an observed
configuration report, not an effective-permissions audit. Exports contain no passwords.

## Delivery and verification

The dedicated Console workflow builds x86/x64, runs model/report/scheduler/visual
checks, and validates localized MSI extraction, executable version and hashes.
Artifacts expire after two days. It does not update releases or production feeds.
Interactive acceptance on the user's Windows 7/10/11 computers remains required.
