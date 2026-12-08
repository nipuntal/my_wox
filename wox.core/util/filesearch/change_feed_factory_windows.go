package filesearch

func newPlatformChangeFeed() ChangeFeed {
	return NewWindowsChangeFeed()
}
