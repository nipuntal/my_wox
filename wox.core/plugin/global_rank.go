package plugin

import (
	"strings"
	"unicode"

	"wox/common"
)

// Global search ranking.
//
// Every plugin scores its own results on its own scale (fuzzy-match points, list positions,
// fixed constants), so ordering mixed global results by those raw numbers makes the list feel
// random: a loosely matching command can outrank the app whose name was typed exactly. Global
// results are instead ranked by how the query matches what the user reads, the title:
//
//	instant answer > exact > prefix > word prefix > initials > substring > fuzzy > web fallback
//
// Within one tier, applications come before Wox commands, which come before other plugins;
// usage history reorders results inside a tier and only heavy use lifts a result past one tier;
// the plugin's own score breaks the remaining ties. Files live in their own group below.

// globalMatchTier is how the query matches a title; higher is better.
type globalMatchTier int64

const (
	globalMatchWebFallback globalMatchTier = iota
	globalMatchFuzzy
	globalMatchSubstring
	globalMatchInitials
	globalMatchWordPrefix
	globalMatchPrefix
	globalMatchExact
	globalMatchInstantAnswer
)

// globalSourceRank orders sources within a tier; higher is better.
type globalSourceRank int64

const (
	globalSourceOther globalSourceRank = iota
	globalSourceCommand
	globalSourceApp
)

const (
	globalTierWeight   = 1_000_000
	globalSourceWeight = 200_000
	globalUsageWeight  = 1_000
	// A usage score of this much (well over a week of daily launches) is worth one tier.
	globalUsageCap  = 1_500
	globalPluginCap = 999
)

// instantAnswerPlugins only answer queries they fully understand (2+2, 10 km in mi, a URL, a
// colour), so their single result is the answer and belongs on top.
var instantAnswerPlugins = map[string]bool{
	common.CalculatorPluginID: true,
	common.ConverterPluginID:  true,
	common.URLPluginID:        true,
	common.ColorPluginID:      true,
}

var commandPlugins = map[string]bool{
	common.SysPluginID:           true,
	common.IndicatorPluginID:     true,
	common.WindowManagerPluginID: true,
	common.ThemePluginID:         true,
}

// globalResultRankScore is the display score of a global result.
func globalResultRankScore(pluginID, search, title string, pluginScore, usageScore int64, alsoMatches ...string) int64 {
	tier := globalMatchTierFor(search, title)
	for _, other := range alsoMatches {
		tier = max(tier, globalMatchTierFor(search, other))
	}
	sentence := IsNaturalLanguageQuery(search)
	switch {
	case instantAnswerPlugins[pluginID]:
		tier = globalMatchInstantAnswer
	case sentence && pluginID == common.AIChatPluginID:
		// A question goes to the assistant first and to the web second.
		tier = globalMatchInstantAnswer
	case sentence && pluginID == common.WebSearchPluginID:
		tier = globalMatchExact
	case pluginID == common.WebSearchPluginID:
		tier = globalMatchWebFallback
	}
	source := globalSourceOther
	switch {
	case pluginID == common.AppPluginID:
		source = globalSourceApp
	case commandPlugins[pluginID]:
		source = globalSourceCommand
	}
	usage := max(0, min(usageScore, globalUsageCap))
	plugin := max(0, min(pluginScore, globalPluginCap))
	score := int64(tier)*globalTierWeight + int64(source)*globalSourceWeight + usage*globalUsageWeight + plugin
	if tier == globalMatchInstantAnswer {
		// No amount of history may push an app above the answer to what was typed.
		score += 2 * globalTierWeight
	}
	return score
}

// globalMatchTierFor classifies how search matches title, ignoring case.
func globalMatchTierFor(search, title string) globalMatchTier {
	words := titleWords(strings.TrimSpace(title))
	search = strings.ToLower(strings.TrimSpace(search))
	title = strings.ToLower(strings.TrimSpace(title))
	if search == "" || title == "" {
		return globalMatchFuzzy
	}
	if title == search {
		return globalMatchExact
	}
	if strings.HasPrefix(title, search) {
		return globalMatchPrefix
	}
	// Each query word starts a title word, in order; from the first word it reads as a prefix.
	parts := strings.Fields(search)
	inOrder := len(parts) > 1 && wordsPrefixInOrder(words, parts)
	if inOrder && strings.HasPrefix(words[0], parts[0]) {
		return globalMatchPrefix
	}
	for _, word := range words[min(1, len(words)):] {
		if strings.HasPrefix(word, search) {
			return globalMatchWordPrefix
		}
	}
	if inOrder {
		return globalMatchWordPrefix
	}
	var initials strings.Builder
	for _, word := range words {
		initials.WriteRune([]rune(word)[0])
	}
	if len(words) > 1 && strings.HasPrefix(initials.String(), strings.ReplaceAll(search, " ", "")) {
		return globalMatchInitials
	}
	if strings.Contains(title, search) {
		return globalMatchSubstring
	}
	return globalMatchFuzzy
}

// titleWords splits a title into lower-case words at spaces, punctuation and camel-case humps
// ("OneDrive" is "one", "drive").
func titleWords(title string) []string {
	var words []string
	var word []rune
	flush := func() {
		if len(word) > 0 {
			words = append(words, strings.ToLower(string(word)))
			word = word[:0]
		}
	}
	previousLower := false
	for _, r := range title {
		if !unicode.IsLetter(r) && !unicode.IsDigit(r) {
			flush()
			previousLower = false
			continue
		}
		if unicode.IsUpper(r) && previousLower {
			flush()
		}
		word = append(word, r)
		previousLower = unicode.IsLower(r)
	}
	flush()
	if len(words) == 0 {
		return []string{strings.ToLower(title)}
	}
	return words
}

func wordsPrefixInOrder(words, parts []string) bool {
	next := 0
	for _, word := range words {
		if next < len(parts) && strings.HasPrefix(word, parts[next]) {
			next++
		}
	}
	return next == len(parts)
}

// questionWords open requests that are meant for an assistant rather than a launcher.
var questionWords = map[string]bool{
	"what": true, "whats": true, "what's": true, "why": true, "how": true, "who": true, "when": true, "where": true, "which": true,
	"can": true, "could": true, "should": true, "would": true, "is": true, "are": true, "do": true, "does": true, "did": true,
	"explain": true, "write": true, "tell": true, "summarize": true, "summarise": true, "translate": true, "define": true, "help": true,
}

// IsNaturalLanguageQuery reports whether a global query reads as a sentence or question, which
// Wox answers with AI first and a web search second instead of looking for things to open.
func IsNaturalLanguageQuery(search string) bool {
	search = strings.TrimSpace(search)
	if search == "" || strings.Contains(search, "://") || strings.ContainsAny(search[:1], `/\~.=`) {
		return false
	}
	words := strings.Fields(search)
	letters := 0
	for _, r := range search {
		if unicode.IsLetter(r) {
			letters++
		}
	}
	// Mostly digits and operators is a calculation, not a sentence.
	if letters*2 < len([]rune(search)) {
		return false
	}
	switch {
	case strings.HasSuffix(search, "?") && len(words) >= 2:
		return true
	case len(words) >= 4:
		return true
	case len(words) >= 3 && questionWords[strings.ToLower(words[0])]:
		return true
	}
	return false
}

// IsStrongTitleMatch reports whether search matches title well enough to show in global search
// from a source that otherwise floods it, such as file search: anything better than a fuzzy hit.
func IsStrongTitleMatch(search, title string) bool {
	return globalMatchTierFor(search, title) >= globalMatchSubstring
}
