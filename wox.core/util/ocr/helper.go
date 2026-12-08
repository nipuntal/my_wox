package ocr

const macOSVisionOCRHelperEnv = "WOX_MACOS_VISION_OCR_HELPER"

type macOSVisionOCRHelperResponse struct {
	Result      Result `json:"result"`
	Error       string `json:"error,omitempty"`
	Unavailable bool   `json:"unavailable,omitempty"`
}
