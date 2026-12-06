#!/bin/sh
exec clang-16 -isysroot /var/jb/usr/share/SDKs/iPhoneOS.sdk -arch arm64 "$@"
