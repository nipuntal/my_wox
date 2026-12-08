package permission

func microphonePermissionStatus() OSPermissionStatus {
	return OSPermissionUnsupported
}

func requestMicrophonePermission(_ *OSPermissionPrompt) OSPermissionStatus {
	return OSPermissionUnsupported
}
