package app

import (
	"os"
	"path/filepath"
	"regexp"
	"strings"
)

// Apps are listed by the name people call them, without installer noise, and without a
// location line when they are installed where apps belong. Search still matches the full name
// (see plugin.QueryResult.MatchTitles), and an app installed somewhere unusual keeps its path so
// a stray copy can be told apart.

// appTitleNoise is packaging detail that installers append to shortcut names.
var appTitleNoise = regexp.MustCompile(`(?i)\s*(\((64|32)-?bit\)|\(x(64|86)\)|\((user|admin|machine)\)|\s-\sshortcut$|\.(exe|lnk)$)`)

// appTitleVendors are prefixes whose products are known by their own name.
var appTitleVendors = []string{"Microsoft ", "Google ", "Mozilla ", "Adobe "}

// appTitleKeepVendor are products whose bare name would be too vague to recognise.
var appTitleKeepVendor = map[string]bool{"store": true, "news": true, "photos": true, "clock": true, "maps": true, "tips": true, "people": true, "camera": true}

// cleanAppTitle shortens an app's name for display; it never returns an empty name.
func cleanAppTitle(name string) string {
	clean := strings.TrimSpace(appTitleNoise.ReplaceAllString(name, ""))
	for _, vendor := range appTitleVendors {
		rest := strings.TrimSpace(strings.TrimPrefix(clean, vendor))
		if rest != clean && len(rest) >= 3 && !appTitleKeepVendor[strings.ToLower(rest)] {
			clean = rest
			break
		}
	}
	if clean == "" {
		return name
	}
	return clean
}

// appInstalledInPlace reports whether an app lives where installed apps belong, which makes its
// location noise rather than information.
func appInstalledInPlace(info appInfo) bool {
	if info.Type != AppTypeDesktop && info.Type != "" {
		return true
	}
	path := strings.ToLower(filepath.Clean(info.Path))
	for _, root := range appInstallRoots() {
		if root != "" && strings.HasPrefix(path, root) {
			return true
		}
	}
	return false
}

func appInstallRoots() []string {
	roots := []string{}
	add := func(parts ...string) {
		if parts[0] == "" {
			return
		}
		roots = append(roots, strings.ToLower(filepath.Clean(filepath.Join(parts...)))+string(filepath.Separator))
	}
	add(os.Getenv("ProgramFiles"))
	add(os.Getenv("ProgramFiles(x86)"))
	add(os.Getenv("ProgramData"), "Microsoft", "Windows", "Start Menu")
	add(os.Getenv("APPDATA"), "Microsoft", "Windows", "Start Menu")
	add(os.Getenv("LOCALAPPDATA"), "Programs")
	add(os.Getenv("LOCALAPPDATA"), "Microsoft", "WindowsApps")
	add(os.Getenv("WINDIR"))
	return roots
}
