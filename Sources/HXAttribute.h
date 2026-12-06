// Crash attribution from the v3 launch journals (GUI spool and non-GUI launch
// directories) into pair quarantine. Run by hx_attrib as mobile.
//
// A launch whose process died while a BEGIN window was open (the loader's
// thread was inside dlopen of exactly one tweak, and no RETURNED/FAILED/PARTIAL
// followed) is an attributed death of (process image, tweak stem). Each one
// counts as a crash in the genome; RETURNED for a pair with a crash streak
// resets that streak. hxGenomeOutcome quarantines a pair when its streak
// reaches the active threshold (CrashThreshold, default 3), and the loader
// then skips that pair in that process until `hx_state unquarantine`.
//
// Every launch is applied at most once: decided launch UUIDs are kept in
// attrib.seen while the launch is still retained, and consumed mobile-owned
// launch directories are removed. Launches from another boot, from an older
// policy epoch (hx_state reset) or before an unquarantine are not counted.
#ifndef HX_ATTRIBUTE_H
#define HX_ATTRIBUTE_H

#define HX_ATTRIB_SEEN_NAME "attrib.seen"

// Returns 0 when every readable journal was considered, -1 with errno set.
int hxAttributeJournals(const char *stateDir);

#endif
