package component

import (
	"strings"
)

// FormatHotkeyLabels applies platform labels while keeping each physical key separate.
func FormatHotkeyLabels(hotkey string) []string {
	hotkey = strings.TrimSpace(hotkey)
	hotkey = strings.TrimPrefix(hotkey, "hold:")
	parts := strings.Split(strings.TrimSpace(hotkey), "+")
	labels := make([]string, 0, len(parts))
	for _, part := range parts {
		part = strings.TrimSpace(part)
		switch strings.ToLower(part) {
		case "cmd", "command", "meta", "super", "win", "window":
			part = "Win"
		case "ctrl", "control":
			part = "Ctrl"
		case "alt", "option":
			part = "Alt"
		case "shift":
			part = "Shift"
		case "capslock", "caps_lock", "caps lock":
			part = "Caps Lock"
		case "left_ctrl":
			part = "Left Ctrl"
		case "right_ctrl":
			part = "Right Ctrl"
		case "left_shift":
			part = "Left Shift"
		case "right_shift":
			part = "Right Shift"
		case "left_alt":
			part = "Left Alt"
		case "right_alt":
			part = "Right Alt"
		case "left_cmd", "left_win":
			part = "Left Win"
		case "right_cmd", "right_win":
			part = "Right Win"
		case "enter", "return":
			part = "Enter"
		case "space":
			part = "Space"
		case "escape", "esc":
			part = "Esc"
		case "backspace":
			part = "Backspace"
		case "delete", "del":
			part = "Delete"
		case "tab":
			part = "Tab"
		case "backquote", "tilde":
			part = "~"
		case "arrowup", "up":
			part = "Up"
		case "arrowdown", "down":
			part = "Down"
		case "arrowleft", "left":
			part = "Left"
		case "arrowright", "right":
			part = "Right"
		case "pageup":
			part = "PageUp"
		case "pagedown":
			part = "PageDown"
		case "home":
			part = "Home"
		case "end":
			part = "End"
		case "insert":
			part = "Insert"
		case "numlock":
			part = "NumLock"
		case "scrolllock":
			part = "ScrollLock"
		case "pause":
			part = "Pause"
		case "printscreen":
			part = "PrintScreen"
		case "numpad0", "numpad1", "numpad2", "numpad3", "numpad4", "numpad5", "numpad6", "numpad7", "numpad8", "numpad9":
			part = "Numpad " + part[len("numpad"):]
		default:
			if len([]rune(part)) == 1 {
				part = strings.ToUpper(part)
			}
		}
		if part != "" {
			labels = append(labels, part)
		}
	}
	return labels
}
