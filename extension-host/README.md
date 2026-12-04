# Helix opt-in extension host

`HXExtensionHost` loads one approved extension into the calling process. The
caller owns the directory and supplies its own bundle identifier. The directory
must be trusted and mutable only by the host or its administrator. The host is
responsible for approving the extension binary and its dependencies. A
`Filter.Bundles` match establishes compatibility with the host.

Given `Example.plist` and `Example.dylib` in that directory, initialize the host
with the directory and bundle ID, then call `loadExtensionNamed:@"Example"`.
The loader requires regular files and an exact ID match. It retains successful
loads for the lifetime of the process and surfaces native errors to the caller.
An extension's code stays subject to the operating system's normal runtime rules.

## Tests

`make test` runs the macOS fixture. `make ios-fixture` builds and ad hoc signs the
arm64 fixture for iOS 15.0. Run `extension-host-tests /absolute/path/to/FixtureExtension.dylib`
from a writable, private test directory on the device. That executable contains
the host and uses only the companion fixture dylib as input. The same 12 checks
passed on macOS and Stella (iPhone X, iOS 15.6.1 build 19G82).

This is an API for an application or test process that explicitly opts in. Live
SpringBoard loading remains blocked on Stella. Helix 0.1.0 does not install the
system tweak loader entry.
