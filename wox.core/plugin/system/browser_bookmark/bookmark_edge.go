package browserbookmark

import (
	"context"
	"wox/util/browser"
)

var edgeBookmarkProfiles = []string{"Default", "Profile 1", "Profile 2", "Profile 3"}

func init() {
	registerBrowserBookmarkLoader(browser.BrowserIDEdge, func(c *bookmarkScan, ctx context.Context) []Bookmark {
		var bookmarks []Bookmark
		for _, profile := range edgeBookmarkProfiles {
			bookmarks = append(bookmarks, c.loadEdgeBookmark(ctx, profile)...)
		}
		return bookmarks
	})
}

func (c *bookmarkScan) loadEdgeBookmark(ctx context.Context, profile string) []Bookmark {
	return c.loadEdgeBookmarkInWindows(ctx, profile)
}

func (c *bookmarkScan) loadEdgeBookmarkInWindows(ctx context.Context, profile string) []Bookmark {
	// Use a different approach to avoid fmt.Sprintf converting %% to %
	profileDir := "%%LOCALAPPDATA%%\\Microsoft\\Edge\\User Data\\" + profile
	return c.loadChromiumBookmarkFiles(ctx, profileDir, "\\")
}
