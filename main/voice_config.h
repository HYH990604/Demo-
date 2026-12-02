#ifndef __VOICE_CONFIG_H__
#define __VOICE_CONFIG_H__

// ============================================================================
//  Baidu AI Cloud speech keys.
//  Console: https://console.bce.baidu.com/ai/
//  Create an application with "短语音识别" and "语音合成" enabled, then put
//  its API Key / Secret Key here.
// ============================================================================
#define BAIDU_API_KEY      "your-baidu-api-key"
#define BAIDU_SECRET_KEY   "your-baidu-secret-key"

// 1537 = Mandarin (simple), 1737 = English, 1637 = Cantonese
#define BAIDU_DEV_PID      1537

// TTS voice: 0 female, 1 male, 3 emotionally expressive, 4度逍遥, 5度小娇...
#define BAIDU_TTS_PER      0
#define BAIDU_TTS_SPD      5
#define BAIDU_TTS_PIT      5
#define BAIDU_TTS_VOL      5

#endif

