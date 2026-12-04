.PHONY: test ios-fixture

SOURCES = HelixExtensionHost.m Tests/ExtensionHostTests.m
WARNINGS = -Wall -Wextra -Werror
IOS_FLAGS = -arch arm64 -miphoneos-version-min=15.0

test:
	mkdir -p build/macos
	xcrun --sdk macosx clang $(WARNINGS) -fobjc-arc -framework Foundation $(SOURCES) -o build/macos/extension-host-tests
	xcrun --sdk macosx clang $(WARNINGS) -dynamiclib Tests/FixtureExtension.c -o build/macos/FixtureExtension.dylib
	build/macos/extension-host-tests "$(CURDIR)/build/macos/FixtureExtension.dylib"

ios-fixture:
	mkdir -p build/ios
	xcrun --sdk iphoneos clang $(WARNINGS) $(IOS_FLAGS) -fobjc-arc -framework Foundation $(SOURCES) -o build/ios/extension-host-tests
	xcrun --sdk iphoneos clang $(WARNINGS) $(IOS_FLAGS) -dynamiclib Tests/FixtureExtension.c -o build/ios/FixtureExtension.dylib
	ldid -S build/ios/extension-host-tests
	ldid -S build/ios/FixtureExtension.dylib
