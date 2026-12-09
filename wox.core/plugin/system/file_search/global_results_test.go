package system

import (
	"testing"

	"wox/util/filesearch"
)

func TestGlobalFileSearchResultsKeepOnlyClearMatches(t *testing.T) {
	results := []filesearch.SearchResult{
		{Name: "chrome.exe"},
		{Name: "Google Chrome.lnk"},
		{Name: "chrome-notes.md"},
		{Name: "my chrome setup.txt"},
		{Name: "chrome_debug.dll"},
		{Name: "crashreport.log"}, // fuzzy only
		{Name: "chrome", IsDir: true},
	}
	got := []string{}
	for _, item := range globalFileSearchResults("chrome", results) {
		got = append(got, item.Name)
	}
	want := []string{"chrome-notes.md", "my chrome setup.txt", "chrome"}
	if len(got) != len(want) {
		t.Fatalf("kept %v, want %v", got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("kept %v, want %v", got, want)
		}
	}
	if kept := globalFileSearchResults(`ext:md chrm`, results); len(kept) != 4 {
		t.Fatalf("explicit file syntax keeps every non-plumbing hit, got %d", len(kept))
	}
}
