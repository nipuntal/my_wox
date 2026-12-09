package plugin

import (
	"sort"
	"testing"

	"wox/common"
)

func TestGlobalMatchTierFor(t *testing.T) {
	cases := []struct {
		search, title string
		want          globalMatchTier
	}{
		{"chrome", "Chrome", globalMatchExact},
		{"chr", "Google Chrome", globalMatchWordPrefix},
		{"goo", "Google Chrome", globalMatchPrefix},
		{"vis code", "Visual Studio Code", globalMatchPrefix},
		{"stu code", "Visual Studio Code", globalMatchWordPrefix},
		{"vsc", "Visual Studio Code", globalMatchInitials},
		{"drive", "OneDrive", globalMatchWordPrefix},
		{"rom", "Google Chrome", globalMatchSubstring},
		{"gce", "Google Chrome", globalMatchFuzzy},
	}
	for _, c := range cases {
		if got := globalMatchTierFor(c.search, c.title); got != c.want {
			t.Errorf("%q in %q: tier %d, want %d", c.search, c.title, got, c.want)
		}
	}
}

// TestGlobalRankPutsTheTypedAppFirst ranks a typical mixed result set for "note".
func TestGlobalRankPutsTheTypedAppFirst(t *testing.T) {
	type row struct {
		plugin, title string
		pluginScore   int64
		usage         int64
	}
	rows := []row{
		{common.WebSearchPluginID, "Search Google for note", 200, 0},
		{common.SysPluginID, "Open notification settings", 200, 0},
		{common.AppPluginID, "Sticky Notes", 120, 0},
		{common.AppPluginID, "Notepad", 90, 0},
		{common.EmojiPluginID, "notebook", 150, 0},
		{common.AppPluginID, "Notion", 60, 40},
	}
	sort.SliceStable(rows, func(i, j int) bool {
		a, b := rows[i], rows[j]
		return globalResultRankScore(a.plugin, "note", a.title, a.pluginScore, a.usage) > globalResultRankScore(b.plugin, "note", b.title, b.pluginScore, b.usage)
	})
	want := []string{"Notepad", "notebook", "Sticky Notes", "Notion", "Open notification settings", "Search Google for note"}
	for i, title := range want {
		if rows[i].title != title {
			got := make([]string, len(rows))
			for k, r := range rows {
				got[k] = r.title
			}
			t.Fatalf("order %v, want %v", got, want)
		}
	}
	// A calculator answer always leads.
	if globalResultRankScore(common.CalculatorPluginID, "2+2", "4", 0, 0) <= globalResultRankScore(common.AppPluginID, "2+2", "2+2", 999, 1500) {
		t.Fatal("instant answers must lead")
	}
}

func TestIsNaturalLanguageQuery(t *testing.T) {
	for _, c := range []struct {
		query string
		want  bool
	}{
		{"why is my memory usage so high", true},
		{"how do I reset dns", true},
		{"capital of france?", true},
		{"what is rust", true},
		{"chrome", false},
		{"visual studio code", false},
		{"2 + 2 * 3 / 4", false},
		{`C:\Users\me\notes.txt`, false},
		{"https://example.com/a b c d", false},
	} {
		if got := IsNaturalLanguageQuery(c.query); got != c.want {
			t.Errorf("IsNaturalLanguageQuery(%q) = %t, want %t", c.query, got, c.want)
		}
	}
	question := "why is my memory usage so high"
	claude := globalResultRankScore(common.AIChatPluginID, question, "Ask Claude: "+question, 0, 0)
	google := globalResultRankScore(common.WebSearchPluginID, question, "Search Google for "+question, 0, 0)
	app := globalResultRankScore(common.AppPluginID, question, "Memory Diagnostic", 999, 1500)
	if !(claude > google && google > app) {
		t.Fatalf("sentence ranking claude=%d google=%d app=%d", claude, google, app)
	}
}

// TestGlobalRankMatchesShortenedNames keeps an app found by its full name after its title is cleaned.
func TestGlobalRankMatchesShortenedNames(t *testing.T) {
	short := globalResultRankScore(common.AppPluginID, "google", "Chrome", 0, 0)
	full := globalResultRankScore(common.AppPluginID, "google", "Chrome", 0, 0, "Google Chrome")
	if full <= short || globalMatchTierFor("google", "Google Chrome") != globalMatchPrefix {
		t.Fatal("the full name must still rank a cleaned title as a prefix match")
	}
}
