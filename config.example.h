/**
 * ESP32 RFID 거치대 설정 파일 예시
 *
 * 실제 사용 전 이 파일을 config.h로 복사한 뒤,
 * Wi-Fi / Firebase / 테이블 번호 값을 환경에 맞게 수정하세요.
 */

#ifndef CONFIG_H
#define CONFIG_H

// WiFi 설정
#define WIFI_SSID_Dev "YOUR_DEV_WIFI_SSID"
#define WIFI_PASSWORD_Dev "YOUR_DEV_WIFI_PASSWORD"
#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

// 개발 모드일 때만 디버그 로그를 활성화한다.
constexpr bool IS_DEVELOP_MODE = true;

// Firebase 설정
#define FIREBASE_HOST "YOUR_FIREBASE_HOST"
#define FIREBASE_AUTH "YOUR_FIREBASE_AUTH"
#define FIREBASE_DATABASE_URL "YOUR_FIREBASE_DATABASE_URL"

// 테이블 번호 (1~9)
#define TABLE_NUMBER 1

// ============================================
// 핀 정의 (ESP32-DevKitC V4 보드 기준)
// ============================================
// 
// [핀 배치도 참고]
// 왼쪽 핀 헤더 (위에서 아래):
//   - 3V3, 5V0, GND
//   - EN, PU
//   - GPIO36, GPIO39, GPIO34, GPIO35
//   - GPIO32, GPIO33
//   - GPIO25, GPIO26, GPIO27  ← LED 핀
//   - GPIO14, GPIO12, GPIO13
//   - GPIO9, GPIO10, GPIO11
// 
// 오른쪽 핀 헤더 (위에서 아래):
//   - GND
//   - GPIO23, GPIO22, GPIO1, GPIO3
//   - GPIO21, GPIO19
//   - GPIO18  ← 부저 핀
//   - GPIO5, GPIO17, GPIO16
//   - GPIO4, GPIO0
//   - GPIO2  ← 리드 스위치 핀
//   - GPIO15, GPIO8, GPIO7, GPIO6
// ============================================

// 리드 스위치 핀
#define REED_SWITCH_PIN 2

// RGB LED 핀 (공통 캐소드)
#define LED_RED_PIN 25
#define LED_GREEN_PIN 26
#define LED_BLUE_PIN 27

// 부저 핀 (PWM)
#define BUZZER_PIN 18

// 테스트용 (빠른 확인)
#define DEEP_SLEEP_TIMEOUT_MS (30 * 1000)
#define ALERT_REPEAT_INTERVAL_MS (5 * 1000)
constexpr unsigned long REED_SWITCH_DEBOUNCE_MS = 50;

// 딥슬립 설정
//#define DEEP_SLEEP_TIMEOUT_MS (5 * 60 * 1000)
//#define ALERT_REPEAT_INTERVAL_MS (10 * 1000)

// LED 밝기 (0-255)
#define LED_BRIGHTNESS 200

// 부저 설정
#define BUZZER_FREQUENCY 2000

// 디버그 모드
constexpr bool DEBUG_MODE = IS_DEVELOP_MODE;
#define SERIAL_BAUD 115200

#endif // CONFIG_H
