package app

import (
	"encoding/json"
	"os"
	"sort"
	"testing"
)

// TestIsNotAnAppAgainstCache lists what the filter would hide from a real app index cache
// (WOX_APP_CACHE). A development aid for checking the rules against an actual Start Menu.
func TestIsNotAnAppAgainstCache(t *testing.T) {
	path := os.Getenv("WOX_APP_CACHE")
	if path == "" {
		t.Skip("set WOX_APP_CACHE to an app cache file")
	}
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var cache struct {
		Apps []appInfo `json:"apps"`
	}
	if err := json.Unmarshal(data, &cache); err != nil {
		t.Fatal(err)
	}
	var hidden []string
	for _, info := range cache.Apps {
		if isNotAnApp(info, info.Name) {
			hidden = append(hidden, info.Name+"  ←  "+info.Path)
		}
	}
	sort.Strings(hidden)
	for _, line := range hidden {
		t.Log(line)
	}
	t.Logf("%d of %d entries hidden", len(hidden), len(cache.Apps))
}
