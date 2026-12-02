#ifndef __AI_CONFIG_H__
#define __AI_CONFIG_H__

// ============================================================================
//  DeepSeek cloud service configuration.
//
//  The API key below is a placeholder. Replace it with your own key before building.
//  Never commit a real key to a public repository.
// ============================================================================

#define AI_API_KEY          "sk-REPLACE_WITH_YOUR_DEEPSEEK_API_KEY"

#define AI_BASE_URL         "https://api.deepseek.com"
#define AI_CHAT_URL         AI_BASE_URL "/chat/completions"
#define AI_ASR_URL          AI_BASE_URL "/v1/tools/asr"
#define AI_TTS_URL          AI_BASE_URL "/v1/tools/tts"
#define AI_OCR_URL          AI_BASE_URL "/v1/tools/ocr"

#define AI_MODEL            "deepseek-flash"
#define AI_TTS_VOICE        "stella"

// Network timeouts (milliseconds).
#define AI_HTTP_TIMEOUT_MS  60000
#define AI_HTTP_CONNECT_MS  15000

// Upper bounds used while assembling requests / responses.
#define AI_MAX_QUESTION     1024
#define AI_MAX_ANSWER       4096
#define AI_MAX_HISTORY      6

#endif
