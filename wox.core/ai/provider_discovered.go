package ai

import (
	"context"
	"sync"
	"time"

	"wox/common"
	"wox/setting"
)

// An installed, signed-in Claude Code needs no API key: Wox talks to it through its CLI. When the
// user has not configured it, Wox still offers it as if they had, so AI chat works out of the box
// on a machine where `claude` is set up. Nothing is written to settings; configuring the provider
// explicitly (for example with a custom executable path) takes precedence.

const claudeCodeProvider common.ProviderName = "claude-cli"

// discoveredClaudeModel is the model a discovered Claude Code starts conversations with: the
// CLI resolves "opus" to the newest Opus model.
const discoveredClaudeModel = "opus"

var discoveredClaude struct {
	sync.Mutex
	checkedAt time.Time
	installed bool
}

// claudeCodeInstalled looks for the `claude` executable, at most once a minute.
func claudeCodeInstalled() bool {
	discoveredClaude.Lock()
	defer discoveredClaude.Unlock()
	if time.Since(discoveredClaude.checkedAt) < time.Minute {
		return discoveredClaude.installed
	}
	probe := &CLIBaseProvider{config: setting.AIProvider{Name: claudeCodeProvider}}
	_, _, err := probe.executable()
	discoveredClaude.installed, discoveredClaude.checkedAt = err == nil, time.Now()
	return discoveredClaude.installed
}

// EffectiveProviders is the configured provider list plus Claude Code when it is installed and
// not already configured.
func EffectiveProviders(configured []setting.AIProvider) []setting.AIProvider {
	for _, provider := range configured {
		if provider.Name == claudeCodeProvider {
			return configured
		}
	}
	if !claudeCodeInstalled() {
		return configured
	}
	return append(append([]setting.AIProvider(nil), configured...), setting.AIProvider{Name: claudeCodeProvider})
}

// EffectiveProvidersFor reads the configured providers from settings.
func EffectiveProvidersFor(ctx context.Context) []setting.AIProvider {
	return EffectiveProviders(setting.GetSettingManager().GetWoxSetting(ctx).AIProviders.Get())
}

// DiscoveredDefaultModel is the model to use when nothing else has been chosen: Claude Code's,
// when it is installed.
func DiscoveredDefaultModel() (common.Model, bool) {
	if !claudeCodeInstalled() {
		return common.Model{}, false
	}
	return common.Model{Name: discoveredClaudeModel, Provider: claudeCodeProvider}, true
}
