package fuzzymatch

import "testing"

func TestTypoMatch(t *testing.T) {
	for _, c := range []struct {
		text, query string
		want        bool
	}{
		{"Google Chrome", "chorme", true},
		{"Spotify", "spotfy", true},
		{"Discord", "discrod", true},
		{"Visual Studio Code", "visaul", true},
		{"Microsoft Teams", "temas", true},
		{"Google Chrome", "chr", false},    // too short to guess at
		{"Notepad", "zebra", false},        // unrelated
		{"Calculator", "calcualtor", true}, // two slips in a long word
	} {
		if got, _ := TypoMatch(c.text, c.query); got != c.want {
			t.Errorf("TypoMatch(%q, %q) = %t, want %t", c.text, c.query, got, c.want)
		}
	}
}
