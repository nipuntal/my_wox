package app

import "testing"

func TestIsNotAnApp(t *testing.T) {
	for _, c := range []struct {
		name, path string
		want       bool
	}{
		{"Uninstall Discord", `C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Discord\Uninstall Discord.lnk`, true},
		{"Uninstall", `C:\Program Files\Foo\Uninstall.lnk`, true},
		{"unins000", `C:\Program Files\Foo\unins000.exe`, true},
		{"Notepad++ Uninstaller", `C:\x\Notepad++ Uninstaller.lnk`, true},
		{"Read Me", `C:\x\Read Me.lnk`, true},
		{"Release Notes", `C:\x\Release Notes.lnk`, true},
		{"Foo Website", `C:\x\Foo Website.lnk`, true},
		{"Help", `C:\x\Help.lnk`, true},
		{"Setup", `C:\x\Setup.lnk`, true},
		{"Discord", `C:\x\Discord.lnk`, false},
		{"Visual Studio Code", `C:\x\Visual Studio Code.lnk`, false},
		{"Spotify", `C:\x\Spotify.lnk`, false},
		{"HelpNDoc", `C:\x\HelpNDoc.lnk`, false},
		{"Manual Focus Pro", `C:\x\Manual Focus Pro.lnk`, false},
		{"Manual", `C:\x\Manual.lnk`, true},
		{"Licensing Tool", `C:\x\Licensing Tool.lnk`, false},
		{"Remove.bg", `C:\x\Remove.bg.lnk`, false},
	} {
		if got := isNotAnApp(appInfo{Name: c.name, Path: c.path, Type: AppTypeDesktop}, c.name); got != c.want {
			t.Errorf("isNotAnApp(%q) = %t, want %t", c.name, got, c.want)
		}
	}
	if isNotAnApp(appInfo{Name: "Uninstall", Type: AppTypeUWP}, "Uninstall") {
		t.Error("registered Store apps are never filtered")
	}
	if !shortcutTargetIsDocument(`C:\Program Files\Foo\readme.TXT`) || shortcutTargetIsDocument(`C:\Program Files\Foo\foo.exe`) {
		t.Error("document targets")
	}
}
