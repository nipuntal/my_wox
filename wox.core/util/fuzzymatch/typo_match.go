package fuzzymatch

import (
	"strings"
	"unicode"
)

// TypoMatch tolerates slips the subsequence matcher cannot: swapped neighbours ("chorme"), a
// missing, extra or wrong letter ("spotfy", "discrod"). The query is compared, as typed, against
// the start of each word of text (and of text without spaces), allowing one edit for queries of
// up to six letters and two beyond. Short queries are left to the ordinary matcher: with three
// letters a single edit matches almost anything.
//
// The score is small and only orders typo matches among themselves; exact and fuzzy matches
// always rank above them.
func TypoMatch(text, query string) (bool, int64) {
	pattern := []rune(strings.ToLower(strings.Join(strings.Fields(query), "")))
	if len(pattern) < 4 {
		return false, 0
	}
	allowed := 1
	if len(pattern) > 6 {
		allowed = 2
	}
	best := allowed + 1
	consider := func(candidate []rune) {
		// The query may be one letter short of or past the word boundary it was aiming for.
		for length := len(pattern) - 1; length <= len(pattern)+1; length++ {
			if length <= 0 || length > len(candidate) {
				continue
			}
			best = min(best, restrictedEditDistance(pattern, candidate[:length], best))
		}
	}
	lower := strings.ToLower(text)
	for _, word := range strings.FieldsFunc(lower, func(r rune) bool { return !unicode.IsLetter(r) && !unicode.IsDigit(r) }) {
		consider([]rune(word))
	}
	consider([]rune(strings.Join(strings.Fields(lower), "")))
	if best > allowed {
		return false, 0
	}
	return true, int64(3 - best)
}

// restrictedEditDistance is the optimal-string-alignment distance (insert, delete, substitute,
// swap adjacent), giving up once every path exceeds limit.
func restrictedEditDistance(a, b []rune, limit int) int {
	previous2 := make([]int, len(b)+1)
	previous := make([]int, len(b)+1)
	current := make([]int, len(b)+1)
	for j := range previous {
		previous[j] = j
	}
	for i := 1; i <= len(a); i++ {
		current[0] = i
		rowBest := current[0]
		for j := 1; j <= len(b); j++ {
			cost := 1
			if a[i-1] == b[j-1] {
				cost = 0
			}
			value := min(previous[j]+1, current[j-1]+1, previous[j-1]+cost)
			if i > 1 && j > 1 && a[i-1] == b[j-2] && a[i-2] == b[j-1] {
				value = min(value, previous2[j-2]+1)
			}
			current[j] = value
			rowBest = min(rowBest, value)
		}
		if rowBest > limit {
			return limit + 1
		}
		previous2, previous, current = previous, current, previous2
	}
	return previous[len(b)]
}

// TypoMatchPrepared is TypoMatch for text already prepared for fuzzy matching.
func TypoMatchPrepared(text *PreparedText, query string) (bool, int64) {
	if text == nil {
		return false, 0
	}
	return TypoMatch(text.raw, query)
}
