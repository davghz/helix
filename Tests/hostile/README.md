# Hostile-tweak suite

Adversarial tests that attack Helix's tweak-input handling with malformed and
malicious tweaks. A "tweak" is a partner Mach-O dylib plus a filter plist,
discovered in a package root; this suite attacks all three surfaces:

| Module | Driver / fuzzer | Attack |
| --- | --- | --- |
| `HXValidate` | `validate_driver.c`, `fuzz_validate.c` | malformed Mach-O: truncation at every boundary, fat-table overflow, overlapping/duplicate slices, load-command bounds, dylib-name offsets, UUID commands, plus byte-level mutation fuzzing of valid seeds |
| `HXFilter` | `filter_driver.c`, `fuzz_filter.c` | malformed filter plists: non-dict roots, bad `Mode`/`CoreFoundationVersion`, unknown keys, non-string/empty/embedded-NUL entries, binary + XML + OpenStep, plus mutation fuzzing |
| `HXDiscover` | `discover_driver.c` | symlink escape out of the root, group/other-writable (untrusted) files, stem conflicts, dedup of symlinked roots, orphan/extensionless partners |

Everything builds against the real `../../Sources` with **AddressSanitizer +
UBSan**, on any host with no jailbreak (the modules are written to be unit-tested
in a host process). A clean exit means every malformed input was rejected with a
reason and nothing faulted; the structured cases also assert that the known-valid
inputs are still accepted and the known-malicious ones rejected.

## Run

```sh
Tests/hostile/run.sh                 # structured cases + 100k/20k mutation fuzz
VITERS=1000000 FITERS=200000 Tests/hostile/run.sh   # longer campaign
```

Exit 0 = all defenses held. Any ASAN/UBSan abort, or an unexpected accept/reject,
fails the suite and prints the offending input.

## Provenance

Built during a dedicated break-it campaign (2026-12-07). Over 300k validator and
250k filter mutations plus the structured cases produced **zero** sanitizer
faults, no memory-safety defect, and no trust bypass (symlink escape and
untrusted-file loading are both refused). The filter's AND-across-keys /
`Mode=Any`-OR semantics were confirmed against the MobileSubstrate standard. The
suite is committed so these guarantees are re-checkable against future changes.
