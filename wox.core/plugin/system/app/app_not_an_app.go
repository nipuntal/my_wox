package app

import (
	"path/filepath"
	"regexp"
	"strings"
)

// Start Menu folders hold more than apps: every installer drops an uninstaller next to the app,
// and many add a readme, release notes, a manual or a website link. They are not things anyone
// launches from a launcher, and an "Uninstall Foo" shortcut matching "foo" as well as Foo itself
// pushes the app down. They are left out of the index.

// notAnAppName matches names of uninstallers, installers and documentation shortcuts.
var notAnAppName = regexp.MustCompile(`(?i)(^|[^a-z])(uninstall\w*|uninst|deinstall\w*|unins\d*|read ?me|release notes|change ?log|what'?s new|documentation|user (guide|manual)|licen[cs]e( agreement)?|eula|web ?site|home ?page|online help|faq)([^a-z]|$)`)

// notAnAppExact are names that are only ever installer plumbing or help.
var notAnAppExact = map[string]bool{"setup": true, "install": true, "installer": true, "help": true, "manual": true, "repair": true, "update": true, "updater": true}

// notAnAppTargets are shortcut targets that are documents, not programs.
var notAnAppTargets = map[string]bool{".txt": true, ".pdf": true, ".chm": true, ".hlp": true, ".htm": true, ".html": true, ".rtf": true, ".md": true, ".doc": true, ".docx": true, ".log": true, ".ini": true, ".xml": true}

// isNotAnApp reports whether an indexed entry is an uninstaller, installer or document rather
// than an app, from its display name and its file name.
func isNotAnApp(info appInfo, displayName string) bool {
	if info.Type != AppTypeDesktop && info.Type != "" {
		return false // Store and shell apps are registered apps by definition
	}
	file := strings.TrimSuffix(filepath.Base(info.Path), filepath.Ext(info.Path))
	for _, name := range []string{displayName, file} {
		name = strings.TrimSpace(name)
		if name == "" {
			continue
		}
		if notAnAppExact[strings.ToLower(name)] || notAnAppName.MatchString(name) {
			return true
		}
	}
	return false
}

// shortcutTargetIsDocument reports a shortcut that opens a document rather than a program.
func shortcutTargetIsDocument(target string) bool {
	return notAnAppTargets[strings.ToLower(filepath.Ext(strings.TrimSpace(target)))]
}
