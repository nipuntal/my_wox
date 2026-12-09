package app

import "testing"

func TestCleanAppTitle(t *testing.T) {
	for name, want := range map[string]string{
		"Google Chrome":                    "Chrome",
		"Mozilla Firefox":                  "Firefox",
		"Microsoft Teams (work or school)": "Teams (work or school)",
		"Microsoft Store":                  "Microsoft Store",
		"Python 3.12 (64-bit)":             "Python 3.12",
		"Notepad++ (x64)":                  "Notepad++",
		"Discord - Shortcut":               "Discord",
		"Spotify":                          "Spotify",
		"Visual Studio Code (User)":        "Visual Studio Code",
	} {
		if got := cleanAppTitle(name); got != want {
			t.Errorf("cleanAppTitle(%q) = %q, want %q", name, got, want)
		}
	}
}
