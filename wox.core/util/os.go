package util

import (
	"os"
	"runtime"
	"strings"
)

type Platform = string

const (
	PlatformWindows Platform = "windows"
	PlatformMacOS   Platform = "darwin"
	PlatformLinux   Platform = "linux"
)

func IsWindows() bool {
	return strings.ToLower(runtime.GOOS) == PlatformWindows
}

func IsMacOS() bool {
	return strings.ToLower(runtime.GOOS) == PlatformMacOS
}

func IsArm64() bool {
	return strings.ToLower(runtime.GOARCH) == "arm64"
}

func IsAmd64() bool {
	return strings.ToLower(runtime.GOARCH) == "amd64"
}

func GetCurrentPlatform() string {
	return strings.ToLower(runtime.GOOS)
}

func IsSupportedPlatform(platform string) bool {
	switch strings.ToLower(strings.TrimSpace(platform)) {
	case PlatformWindows, PlatformMacOS, PlatformLinux:
		return true
	default:
		return false
	}
}

func currentDesktopSessionContains(values ...string) bool {
	for _, envName := range []string{"XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "DESKTOP_SESSION", "GDMSESSION"} {
		if desktopSessionContains(os.Getenv(envName), values...) {
			return true
		}
	}
	return false
}

func desktopSessionContains(session string, values ...string) bool {
	parts := strings.FieldsFunc(strings.ToLower(session), func(r rune) bool {
		return r == ':' || r == ';' || r == ',' || r == ' '
	})
	for _, part := range parts {
		for _, value := range values {
			if part == value {
				return true
			}
		}
	}

	return false
}
