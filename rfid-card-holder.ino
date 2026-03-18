/**
 * ESP32 RFID 거치대 메인 펌웨어
 * 

 * 기능:
 * - 리드 스위치 인터럽트 기반 카드 감지
 * - 카드 상태에 따라 RGB LED와 부저로 상태 표시
 * - 카드 상태를 Firebase Realtime Database에 전송
 * - Firebase `/3_Manage/0_open` 값을 실시간 감시하여 원격 제어
 * - NTP 시간 동기화 후 요일/시간대에 따라 딥슬립 주기 조정
 * - 카드 미감지 시 주기적 알림과 딥슬립으로 전력 절약
 */

#include <WiFi.h>
#include <Firebase_ESP_Client.h>
#include <time.h>  // NTP 시간 동기화용
#include "config.h"

// Provide the token generation process info.
#include <addons/TokenHelper.h>

// Provide the RTDB payload printing info and other helper functions.
#include <addons/RTDBHelper.h>

// 전역 변수
FirebaseData fbdo;                // Firebase 데이터 전송 객체
FirebaseAuth auth;                // Firebase 인증 객체
FirebaseConfig config;            // Firebase 설정 객체
bool cardPresent = false;         // 현재 카드 존재 여부 (true: 있음, false: 없음)
unsigned long cardRemovedTime = 0; // 카드 제거 시간 (타이머 알림용)
bool isAlertMode = false;         // 알림 반복 모드 (카드 없을 때 10초마다 알림)

// RTC 메모리에 저장되는 변수 (딥슬립 후에도 유지됨)
RTC_DATA_ATTR bool isShortCycle = false;  // 짧은 주기 모드 (10분) 여부
RTC_DATA_ATTR int wakeupCount = 0;        // 딥슬립에서 깨어난 횟수
RTC_DATA_ATTR bool isMonday = false;      // 월요일 여부 (딥슬립 후에도 유지)

// Wi-Fi 자격 증명 묶음
// 개발용/실사용을 한 곳에서 선택해서 setupWiFi()를 단순하게 유지한다.
struct WiFiCredentials {
  const char* ssid;
  const char* password;
  const char* label;
};

// 리드 스위치 인터럽트 플래그
volatile bool reedSwitchInterrupt = false;
unsigned long lastReedSwitchHandledTime = 0;  // 마지막 리드 스위치 처리 시간 (바운스 방지용)

// 스트림 리스너 관련 변수
bool streamStarted = false;  // 스트림 시작 여부
unsigned long lastStreamCheck = 0;  // 마지막 스트림 확인 시간

// Firebase 연결 최적화 관련 변수
unsigned long lastFirebaseReconnectTime = 0;  // 마지막 Firebase 재연결/초기화 시간 (SSL 안정화 대기 최적화용)

// 함수 선언
void setupWiFi();
void setupFirebase(bool forceReinit = false);
void setupPins();
void setLED(int red, int green, int blue);
void updateLED(bool cardPresent);
bool checkReedSwitch();
void sendStatusToFirebase(bool status);
WiFiCredentials getActiveWiFiCredentials();
void playCardReturnWithLED();
void playThankYou();
void playReadySound();  // 시스템 레디 상태 부저음
void sweep(int f1, int f2, int duration);
bool checkOpenStatus();  // 3_Manage/0_open/ 값 확인
void startOpenStatusStream();  // 스트림 리스너 시작
void handleOpenStatusStream();  // 스트림 데이터 처리
void enterDeepSleepForCheck();  // 딥슬립 진입 (시간 기반 주기)
bool syncNTPTime();  // NTP 시간 동기화
bool shouldUseShortCycle();  // 10분 주기 사용 여부 확인 (월요일이 아니고 10시 00분 이후)
bool handleTimerWakeup();  // 타이머로 깨어난 경우 처리 (반환값: true=정상 작동 모드 진입, false=딥슬립 진입)

// 인터럽트 핸들러 선언
void IRAM_ATTR reedSwitchISR();
bool handleReedSwitchInterrupt();

/**
 * 현재 실행 모드에 맞는 Wi-Fi 정보를 반환한다.
 * - 개발 모드: 디버그용 네트워크
 * - 운영 모드: 실제 배포용 네트워크
 */
WiFiCredentials getActiveWiFiCredentials() {
  if (IS_DEVELOP_MODE) {
    return {WIFI_SSID_Dev, WIFI_PASSWORD_Dev, "개발용"};
  }

  return {WIFI_SSID, WIFI_PASSWORD, "실사용"};
}

/**
 * setup() 함수
 * 
 * [동작 흐름]
 * 1. CPU 주파수 최대화 (처리 속도 향상)
 * 2. 핀 설정 (리드 스위치, LED, 부저)
 * 3. WiFi 연결 (필요 시에만)
 * 4. Firebase 초기화
 * 5. 깨어난 이유 확인 (인터럽트/타이머/리셋)
 * 6. 상태 처리 후 딥슬립 진입
 * 
 * [전력 최적화]
 * - Serial은 디버그 모드일 때만 초기화 (전력 절약)
 * - WiFi는 상태 변경 시에만 연결 (평상시 OFF)
 * - 처리 완료 후 즉시 딥슬립 진입
 */
void setup() {
  // 속도 최적화: CPU 주파수 최대 (240MHz)
  // → 빠른 처리로 활성 시간 단축 → 전력 소비 감소
  setCpuFrequencyMhz(240);
  
  if (DEBUG_MODE) {
    Serial.begin(SERIAL_BAUD);
    delay(100);  // 최소 초기화 시간 (빠른 시작)
    Serial.println("=== RFID 거치대 시작 ===");
    Serial.print("테이블 번호: ");
    Serial.println(TABLE_NUMBER);
  }
  
  // 깨어난 이유 확인
  esp_sleep_wakeup_cause_t wakeup_reason = esp_sleep_get_wakeup_cause();
  
  if (DEBUG_MODE) {
    switch(wakeup_reason) {
      case ESP_SLEEP_WAKEUP_EXT0:
        Serial.println("[깨어남] 리드 스위치 인터럽트");
        break;
      case ESP_SLEEP_WAKEUP_TIMER:
        Serial.println("[깨어남] 타이머 (1시간 경과)");
        break;
      default:
        Serial.println("[깨어남] 첫 시작 또는 리셋");
        break;
    }
  }
  
  // 타이머로 깨어난 경우: 웨이크업 처리 함수 호출
  if (wakeup_reason == ESP_SLEEP_WAKEUP_TIMER) {
    // 웨이크업 처리 (반환값: true=정상 작동 모드 진입, false=딥슬립 진입)
    if (!handleTimerWakeup()) {
      // false 반환 시 딥슬립 진입 (함수 내부에서 이미 딥슬립 처리됨)
      return;
    }
    // true 반환 시 정상 작동 모드로 계속 진행
  } else {
    // 첫 시작 또는 리드 스위치 인터럽트로 깨어난 경우
    // count 리셋 및 isMonday 초기화 (정상 작동 모드로 진입)
    wakeupCount = 0;
    isMonday = false;
    
    // WiFi/Firebase 연결하여 3_Manage/0_open/ 값 확인
    setupWiFi();
    setupFirebase();
    
    bool isOpen = checkOpenStatus();
    
    if (!isOpen) {
      // 값이 false면 딥슬립
      if (DEBUG_MODE) {
        Serial.println("[딥슬립] 0_open 값이 false - 딥슬립 진입");
      }
      enterDeepSleepForCheck();
      return;  // setup() 종료, loop() 실행 안 됨
    }

    // 핀 설정 (리드 스위치, LED, 부저)
    setupPins();
  }
  
  // 현재 코드 실행 (0_open 값이 true인 경우)
  // count 리셋 및 isMonday 초기화 (정상 작동 모드로 진입)
  wakeupCount = 0;
  isMonday = false;
  
  // 첫 시작 시 초기 상태 처리
  // → 리드 스위치 현재 상태 확인
  bool initialCardState = digitalRead(REED_SWITCH_PIN) == LOW;
  cardPresent = initialCardState;
  
  // LED 상태 설정 (항시 켜져있어야 함)
  updateLED(cardPresent);  // 카드 있음: 그린, 카드 없음: 레드
  
  // 최초 실행 시 Firebase에 상태 업데이트
  if (DEBUG_MODE) {
    Serial.println("최초 실행 - Firebase에 상태 업데이트");
  }
  sendStatusToFirebase(cardPresent);
  
  // 스트림 리스너 시작 (3_Manage/0_open/ 값 실시간 감시)
  startOpenStatusStream();
  
  // 카드 제거 시간 초기화
  if (!cardPresent) {
    cardRemovedTime = millis();
  }
  
  // 시스템 레디 상태 부저음 재생
  // → 부팅이 모두 끝나고 시스템이 정상 작동할 준비가 되었을 때
  if (DEBUG_MODE) {
    Serial.println("시스템 시작 완료 - LED 항시 켜짐");
    Serial.println("시스템 레디 상태 - 부저음 재생");
  }
  playReadySound();
  
  if (DEBUG_MODE) {
    Serial.println("시스템 레디 완료");
  }
}

/**
 * loop() 함수
 * 
 * [동작 흐름]
 * 1. 리드 스위치 인터럽트 확인
 * 2. 리드 스위치 상태 확인 및 변경 처리
 * 3. 타이머 알림 처리 (카드 없을 때)
 * 4. 짧은 대기 후 반복
 */
void IRAM_ATTR reedSwitchISR() {
  reedSwitchInterrupt = true;
}

/**
 * 인터럽트로 발생한 리드 스위치 변경을 처리한다.
 * - 바운스 구간은 무시하고
 * - 실제 상태 변경일 때만 checkReedSwitch()를 실행한다.
 */
bool handleReedSwitchInterrupt() {
  if (!reedSwitchInterrupt) {
    return false;
  }

  reedSwitchInterrupt = false;

  unsigned long now = millis();
  if (now - lastReedSwitchHandledTime < REED_SWITCH_DEBOUNCE_MS) {
    if (DEBUG_MODE) {
      Serial.println("[인터럽트] 리드 스위치 바운스 무시");
    }
    return false;
  }

  lastReedSwitchHandledTime = now;

  if (DEBUG_MODE) {
    Serial.println("[인터럽트] 리드 스위치 상태 변경 감지");
  }

  return checkReedSwitch();
}

void loop() {
  // Firebase 준비 상태 확인
  if (Firebase.ready()) {
    // 스트림 리스너 처리 (3_Manage/0_open/ 값 변경 감지)
    handleOpenStatusStream();
  }
  
  // 리드 스위치 인터럽트가 있을 때만 상태 변경을 처리한다.
  bool stateChanged = handleReedSwitchInterrupt();
  
  // 상태 변경이 없으면 LED를 업데이트하지 않음 (깜빡임 방지)
  
  // 타이머 알림 처리 (카드 없을 때)
  // → 상태 변경이 없을 때만 처리 (LED 깜빡임 방지)
  if (!stateChanged && !cardPresent && !isAlertMode) {
    unsigned long elapsedTime = millis() - cardRemovedTime;
    if (elapsedTime >= DEEP_SLEEP_TIMEOUT_MS) {
      // 5분 경과 → 알림 재생
      if (DEBUG_MODE) {
        Serial.println("5분 경과 - 알림 재생");
        Serial.flush();  // Serial 출력 버퍼 비우기 (부저 소리 재생 전)
      }
      playCardReturnWithLED();
      // 알림 후 LED 상태 복원 (카드 없음: 레드)
      updateLED(false);
      isAlertMode = true;
      cardRemovedTime = millis();  // 알림 시간 리셋
    }
  }
  
  // 알림 반복 처리 (10초마다)
  // → 상태 변경이 없을 때만 처리 (LED 깜빡임 방지)
  if (!stateChanged && !cardPresent && isAlertMode) {
    unsigned long elapsedTime = millis() - cardRemovedTime;
    if (elapsedTime >= ALERT_REPEAT_INTERVAL_MS) {
      // 10초 경과 → 알림 재생
      if (DEBUG_MODE) {
        Serial.println("10초 경과 - 알림 재생");
        Serial.flush();  // Serial 출력 버퍼 비우기 (부저 소리 재생 전)
      }
      playCardReturnWithLED();
      // 알림 후 LED 상태 복원 (카드 없음: 레드)
      updateLED(false);
      cardRemovedTime = millis();  // 알림 시간 리셋
    }
  }
  
  // 짧은 대기 (CPU 부하 감소)
  // → WiFi Light Sleep 모드 활성화되어 있어 실제 전력 소비 감소 (약 15-20mA)
  // → WiFi는 자동으로 AP 비콘 수신 시만 깨어남
  delay(20);
}

void setupPins() {
  // 리드 스위치 (풀업 저항 사용)
  // → 카드 없을 때: HIGH (열림), 카드 있을 때: LOW (닫힘)
  // → 인터럽트 가능한 핀 (EXT0)
  pinMode(REED_SWITCH_PIN, INPUT_PULLUP);
  
  // 리드 스위치 인터럽트 설정 (상태 변경 시 즉시 반응)
  // → CHANGE: 상태가 변경될 때마다 인터럽트 발생
  attachInterrupt(digitalPinToInterrupt(REED_SWITCH_PIN), reedSwitchISR, CHANGE);
  
  // LED 핀 설정 (PWM) - led_test.ino 방식
  // → ESP32-DevKitC V4: GPIO25, GPIO26, GPIO27 (왼쪽 핀 헤더)
  // → led_test.ino처럼 단순하게 analogWrite()만 사용
  pinMode(LED_RED_PIN, OUTPUT);
  pinMode(LED_GREEN_PIN, OUTPUT);
  pinMode(LED_BLUE_PIN, OUTPUT);
  
  // 초기 LED 끄기 (공통 캐소드: 0 = 꺼짐)
  analogWrite(LED_RED_PIN, 0);
  analogWrite(LED_GREEN_PIN, 0);
  analogWrite(LED_BLUE_PIN, 0);
  
  if (DEBUG_MODE) {
    Serial.println("[LED 초기화] 완료");
  }
  
  // 부저 핀 (PWM 제어)
  // → ledcAttach: ESP32 Arduino Core 2.x 방식
  // → 주파수: 2000Hz, 해상도: 8비트
  // → ESP32-DevKitC V4: GPIO18 (오른쪽 핀 헤더, PWM 가능)
  pinMode(BUZZER_PIN, OUTPUT);
  ledcAttach(BUZZER_PIN, 2000, 8);  // 부저 PWM 설정
}

/**
 * setupWiFi() 함수
 * 
 * [전력 최적화 전략]
 * - 상태 변경 시에만 WiFi 연결 (평상시 OFF)
 * - 빠른 연결을 위해 짧은 대기 시간 사용 (100ms)
 * - 연결 중: WiFi.setSleep(false) - 빠른 연결 (속도 우선)
 * - 연결 후: WiFi.setSleep(true) - WiFi Light Sleep 모드 (전력 절약)
 * 
 * [소비 전력]
 * - WiFi 연결 중: 약 150mA (WiFi.setSleep(false))
 * - WiFi 연결 후: 약 15-20mA (WiFi.setSleep(true) - Light Sleep 모드)
 * - 연결 시간: 약 1초 (최적화)
 * - 소비량: 약 0.042mAh/연결 (연결 중), 0.004-0.006mAh/초 (연결 후)
 */
void setupWiFi() {
  const WiFiCredentials wifi = getActiveWiFiCredentials();

  // 이미 WiFi가 연결되어 있으면 재연결하지 않음
  if (WiFi.getMode() == WIFI_STA && WiFi.status() == WL_CONNECTED) {
    // 이미 연결된 경우에도 WiFi Light Sleep 모드 확인 및 설정
    // (ESP32는 기본적으로 활성화되어 있을 수 있지만 명시적으로 설정)
    WiFi.setSleep(true);  // WiFi Light Sleep 모드 활성화 (전력 절약)
    
    if (DEBUG_MODE) {
      Serial.println("[WiFi] 이미 연결되어 있음 (Light Sleep 모드 확인)");
    }
    return;
  }
  
  if (DEBUG_MODE) {
    Serial.print("WiFi 연결 중: ");
    Serial.println(wifi.ssid);
    Serial.print("WiFi 모드: ");
    Serial.println(wifi.label);
  }
  
  // WiFi 모드 설정 (WIFI_OFF에서 WIFI_STA로 변경)
  // → WiFi.mode(WIFI_OFF) 후 다시 연결할 때 필요
  WiFi.mode(WIFI_STA);
  
  // WiFi 속도 최적화
  // → WiFi.setSleep(false): WiFi 전력 절약 모드 비활성화
  // → 속도 우선 (빠른 연결로 활성 시간 단축)
  WiFi.setSleep(false);  // WiFi 전력 절약 모드 비활성화 (속도 우선)
  WiFi.setAutoReconnect(true);  // 자동 재연결 활성화 (안정성 향상)
  
  WiFi.begin(wifi.ssid, wifi.password);
  
  // 빠른 연결을 위해 짧은 대기 시간 사용
  // → 100ms 간격으로 체크 (기본 500ms보다 빠름)
  // → 최대 2초 대기 (20회 × 100ms)
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(100);  // 100ms로 단축 (빠른 체크)
    if (DEBUG_MODE) Serial.print(".");
    attempts++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    // WiFi 연결 후 안정화 대기 (SSL 연결 준비)
    delay(200);
    
    // WiFi Light Sleep 모드 활성화 (전력 절약)
    // → WiFi 연결 유지하면서 전력 절약
    // → WiFi는 자동으로 AP 비콘 수신 시만 깨어남
    // → 전력 소비: 약 15-20mA (기존 80-100mA 대비 약 80% 절약)
    WiFi.setSleep(true);  // WiFi Light Sleep 모드 활성화
    
    if (DEBUG_MODE) {
      Serial.println("\nWiFi 연결 성공!");
      Serial.println("WiFi Light Sleep 모드 활성화 (전력 절약)");
      Serial.print("IP 주소: ");
      Serial.println(WiFi.localIP());
      Serial.print("신호 강도: ");
      Serial.print(WiFi.RSSI());
      Serial.println(" dBm");
    }
  } else {
    if (DEBUG_MODE) {
      Serial.println("\nWiFi 연결 실패!");
    }
    // 연결 실패 시에도 계속 진행 (다음 깨어남 시 재시도)
  }
}

/**
 * setupFirebase() 함수
 * 
 * [전력 최적화 전략]
 * - 버퍼 크기 증가로 전송 속도 향상 (활성 시간 단축)
 * - WiFi 재연결 자동 처리 (안정성 향상)
 * 
 * [소비 전력]
 * - Firebase 전송 중: 약 120mA
 * - 전송 시간: 약 0.3초 (최적화)
 * - 소비량: 약 0.010mAh/전송
 */
void setupFirebase(bool forceReinit) {
  // Firebase가 이미 초기화되어 있고 준비되어 있으면 재초기화하지 않음
  // 단, forceReinit=true인 경우 강제 재초기화
  if (!forceReinit && Firebase.ready()) {
    if (DEBUG_MODE) {
      Serial.println("[Firebase] 이미 초기화되어 있음 - 재초기화 건너뜀");
    }
    return;
  }
  
  // 강제 재초기화인 경우 기존 설정 리셋
  if (forceReinit) {
    if (DEBUG_MODE) {
      Serial.println("[Firebase] 강제 재초기화 시작");
    }
    // Firebase 연결을 리셋하기 위해 config 초기화
    config.database_url = "";
    config.signer.tokens.legacy_token = "";
    delay(100);  // 리셋 대기
  }
  
  // WiFi 연결 상태 확인
  if (WiFi.status() != WL_CONNECTED) {
    if (DEBUG_MODE) {
      Serial.println("[Firebase 초기화 실패] WiFi 연결되지 않음");
    }
    return;
  }
  
  // Firebase 설정 (레거시 토큰 방식)
  config.database_url = FIREBASE_DATABASE_URL;
  config.signer.tokens.legacy_token = FIREBASE_AUTH;
  
  // Firebase 속도 최적화
  // → 버퍼 크기 증가로 전송 속도 향상
  // → 활성 시간 단축 → 전력 소비 감소
  fbdo.setBSSLBufferSize(2048, 2048);  // 버퍼 크기 증가 (속도 향상)
  fbdo.setResponseSize(2048);  // 응답 크기 증가
  
  // WiFi 재연결 자동 처리
  Firebase.reconnectNetwork(true);
  
  // Firebase 초기화
  Firebase.begin(&config, &auth);
  
  // Firebase 준비 상태 대기 (인증 토큰 생성 완료)
  // → 최대 5초 대기
  unsigned long startTime = millis();
  while (!Firebase.ready() && (millis() - startTime < 5000)) {
    delay(100);
    // WiFi 연결 상태 재확인
    if (WiFi.status() != WL_CONNECTED) {
      if (DEBUG_MODE) {
        Serial.println("[Firebase 준비 실패] WiFi 연결 끊김");
      }
      return;
    }
  }
  
  if (Firebase.ready()) {
    // Firebase 재연결/초기화 시간 업데이트 (SSL 안정화 대기 최적화용)
    lastFirebaseReconnectTime = millis();
    
    if (DEBUG_MODE) {
      Serial.println("Firebase 초기화 및 준비 완료");
    }
  } else {
    if (DEBUG_MODE) {
      Serial.println("Firebase 초기화 완료 (토큰 생성 대기 중)");
    }
  }
}

// handleReedSwitch() 함수는 Light Sleep 모드에서 사용하지 않음
// → loop()에서 직접 상태 확인 및 처리

/**
 * checkReedSwitch() 함수
 * 
 * [기능]
 * - 리드 스위치 상태 확인 및 변경 처리
 * - 상태 변경 시에만 LED 업데이트 및 Firebase 전송
 * 
 * [반환값]
 * - true: 상태 변경 감지됨
 * - false: 상태 변경 없음
 */
bool checkReedSwitch() {
  // 리드 스위치 상태 읽기
  bool currentState = digitalRead(REED_SWITCH_PIN) == LOW;
  
  // 상태 변경 확인
  if (currentState != cardPresent) {
    // 상태 변경 감지
    cardPresent = currentState;
    
    if (DEBUG_MODE) {
      Serial.print("카드 상태 변경: ");
      Serial.println(cardPresent ? "있음" : "없음");
    }
    
    // LED 업데이트 (상태 변경 시에만)
    updateLED(cardPresent);
    
    // WiFi 연결 (상태 변경 시에만)
    // → WiFi가 이미 연결되어 있으면 재연결하지 않음
    setupWiFi();
    
    // Firebase 설정 (상태 변경 시에만)
    // → Firebase가 이미 준비되어 있으면 재초기화하지 않음
    if (!Firebase.ready()) {
      setupFirebase();
    } else if (DEBUG_MODE) {
      Serial.println("[Firebase] 이미 준비되어 있음 - 재초기화 건너뜀");
    }
    
    // Firebase에 상태 전송
    sendStatusToFirebase(cardPresent);
    
    // 카드가 올려진 경우 감사 인사
    if (cardPresent) {
      // 부저 소리 재생 중: 블루 LED (led_test.ino 방식)
      setLED(0, 0, LED_BRIGHTNESS);  // 블루색 (R=0, G=0, B=LED_BRIGHTNESS)
      
      playThankYou();
      
      // 소리 재생 후 그린 LED로 복귀 (상태 변경 시에만 업데이트)
      updateLED(true);
      isAlertMode = false;
    } else {
      // 카드가 제거된 경우
      cardRemovedTime = millis();
      isAlertMode = false;
      if (DEBUG_MODE) {
        Serial.println("5분 타이머 시작");
      }
    }
    
    return true;  // 상태 변경 감지됨
  }
  
  return false;  // 상태 변경 없음
}

/**
 * setLED() 함수
 * 
 * [기능]
 * - RGB LED 색상 직접 설정
 * - led_test.ino 방식 사용
 */
void setLED(int red, int green, int blue) {
  analogWrite(LED_RED_PIN, red);
  analogWrite(LED_GREEN_PIN, green);
  analogWrite(LED_BLUE_PIN, blue);
}

/**
 * updateLED() 함수
 * 
 * [기능]
 * - 카드 상태에 따라 LED 색상 변경
 * 
 * [LED 색상]
 * - 카드 있음: 그린색 (정상 상태) - 항시 켜짐
 * - 카드 없음: 레드색 (주의 상태) - 항시 켜짐
 */
void updateLED(bool cardPresent) {
  // led_test.ino 방식으로 LED 제어
  if (cardPresent) {
    // 카드 있음 → 그린색 (정상 상태)
    setLED(0, LED_BRIGHTNESS, 0);  // 그린색 (R=0, G=LED_BRIGHTNESS, B=0)
  } else {
    // 카드 없음 → 레드색 (주의 상태)
    setLED(LED_BRIGHTNESS, 0, 0);  // 레드색 (R=LED_BRIGHTNESS, G=0, B=0)
  }
  
  if (DEBUG_MODE) {
    Serial.print("[LED 업데이트] 카드 상태: ");
    Serial.print(cardPresent ? "있음" : "없음");
    Serial.print(", LED 밝기: ");
    Serial.print(LED_BRIGHTNESS);
    Serial.print(", RED: ");
    Serial.print(cardPresent ? 0 : LED_BRIGHTNESS);
    Serial.print(", GREEN: ");
    Serial.print(cardPresent ? LED_BRIGHTNESS : 0);
    Serial.print(", BLUE: 0");
    Serial.println();
  }
}

/**
 * sendStatusToFirebase() 함수
 * 
 * [기능]
 * - Firebase Realtime Database에 카드 상태 전송
 * - 경로: 1_TABLE_ORDERED/2_ORDER_STATE/t{테이블번호}/50_rfid_status
 * - 값: true (카드 있음) 또는 false (카드 없음)
 * 
 * [전력 최적화]
 * - 조건부 SSL 안정화 대기: 재연결 직후만 충분한 대기 (200ms), 안정적인 연결은 최소 대기 (50ms)
 * - 대기 시간 단축: 기존 300ms → 조건부 200ms/50ms (약 67-83% 단축)
 * - 전송 시간: 약 0.15-0.25초 (재연결 직후), 약 0.1-0.2초 (안정적인 연결)
 * - 전송 전류: 약 120mA
 * - 소비량: 약 0.005-0.008mAh/전송 (안정적인 연결), 약 0.008-0.010mAh/전송 (재연결 직후)
 */
void sendStatusToFirebase(bool status) {
  // WiFi 연결 상태 확인
  if (WiFi.status() != WL_CONNECTED) {
    if (DEBUG_MODE) {
      Serial.println("[Firebase 전송 실패] WiFi 연결되지 않음");
    }
    return;
  }
  
  // Firebase 준비 상태 확인 (인증 토큰 생성 완료 대기)
  // → Firebase.ready()가 false면 전송 실패
  if (!Firebase.ready()) {
    if (DEBUG_MODE) {
      Serial.println("Firebase 준비되지 않음 - 재시도 대기 중...");
    }
    // Firebase 준비 대기 (최대 5초)
    unsigned long startTime = millis();
    while (!Firebase.ready() && (millis() - startTime < 5000)) {
      delay(200);
      // WiFi 연결 상태 재확인
      if (WiFi.status() != WL_CONNECTED) {
        if (DEBUG_MODE) {
          Serial.println("[Firebase 준비 실패] WiFi 연결 끊김");
        }
        return;
      }
    }
    
    // 여전히 준비되지 않으면 전송 실패
    if (!Firebase.ready()) {
      if (DEBUG_MODE) {
        Serial.println("Firebase 준비 실패 - 전송 취소");
      }
      return;
    }
  }
  
  // Firebase 준비 완료 후 SSL 연결 안정화 대기 (조건부 최적화)
  // → Firebase가 방금 재연결/초기화되었으면 충분한 대기 시간 (SSL 안정화)
  // → 이미 안정적인 연결이면 최소 대기 시간으로 전송 속도 향상
  unsigned long timeSinceReconnect = millis() - lastFirebaseReconnectTime;
  if (timeSinceReconnect < 2000) {
    // 최근 2초 이내 재연결/초기화 → SSL 안정화를 위한 대기 시간 필요
    delay(200);  // 재연결 직후: 200ms 대기 (기존 300ms 대비 33% 단축)
  } else {
    // 이미 안정적인 연결 → 최소 대기 시간으로 전송 속도 향상
    delay(50);   // 안정적인 연결: 50ms 대기 (기존 300ms 대비 83% 단축)
  }
  
  // WiFi 연결 상태 재확인 (SSL 연결 준비)
  if (WiFi.status() != WL_CONNECTED) {
    if (DEBUG_MODE) {
      Serial.println("[Firebase 전송 실패] WiFi 연결 끊김 (SSL 준비 중)");
    }
    return;
  }
  
  // Firebase 경로 구성
  // → /1_TABLE_ORDERED/2_ORDER_STATE/t{테이블번호}/50_rfid_status
  String path = "/1_TABLE_ORDERED/2_ORDER_STATE/t" + String(TABLE_NUMBER) + "/50_rfid_status";
  
  // 상태 값: boolean (true: 카드 있음, false: 카드 없음)
  // → String 변환 불필요, 타입 안정성 향상
  
  if (DEBUG_MODE) {
    Serial.print("[Firebase 전송 시도] 경로: ");
    Serial.print(path);
    Serial.print(", 값: ");
    Serial.println(status ? "true" : "false");
  }
  
  // Firebase에 데이터 전송 (재시도 로직 포함)
  int retryCount = 0;
  bool success = false;
  
  while (retryCount < 3 && !success) {
    // WiFi 연결 상태 재확인
    if (WiFi.status() != WL_CONNECTED) {
      if (DEBUG_MODE) {
        Serial.println("[Firebase 전송 실패] WiFi 연결 끊김");
      }
      break;
    }
    
    // Firebase 연결 상태 확인 (재시도 시)
    if (retryCount > 0 && !Firebase.ready()) {
      if (DEBUG_MODE) {
        Serial.println("[Firebase 전송 재시도] Firebase 재준비 중...");
      }
      // Firebase 재준비 대기
      unsigned long startTime = millis();
      while (!Firebase.ready() && (millis() - startTime < 2000)) {
        delay(200);
      }
      if (!Firebase.ready()) {
        if (DEBUG_MODE) {
          Serial.println("[Firebase 전송 재시도] Firebase 재준비 실패");
        }
        break;
      }
      // Firebase 재준비 후 SSL 연결 안정화 대기 (조건부 최적화)
      unsigned long timeSinceReconnectRetry = millis() - lastFirebaseReconnectTime;
      if (timeSinceReconnectRetry < 2000) {
        delay(200);  // 재연결 직후: 200ms 대기 (기존 300ms 대비 33% 단축)
      } else {
        delay(50);   // 안정적인 연결: 50ms 대기 (기존 300ms 대비 83% 단축)
      }
    }
    
    // Firebase 전송 시도 (boolean 값 전송)
    success = Firebase.RTDB.setBool(&fbdo, path.c_str(), status);
    
    if (!success) {
      retryCount++;
      if (DEBUG_MODE) {
        Serial.print("[Firebase 전송 재시도] ");
        Serial.print(retryCount);
        Serial.print("/3, 에러: ");
        Serial.println(fbdo.errorReason().c_str());
      }
      
      if (retryCount < 3) {
        delay(500);  // 재시도 전 대기
        // Firebase 재초기화 시도
        if (fbdo.errorReason().indexOf("SSL") >= 0 || 
            fbdo.errorReason().indexOf("connection") >= 0 ||
            fbdo.errorReason().indexOf("write error") >= 0 ||
            fbdo.errorReason().indexOf("refused") >= 0) {
          // SSL 또는 연결 에러인 경우 Firebase 강제 재초기화
          if (DEBUG_MODE) {
            Serial.println("[Firebase 재초기화] SSL/연결 에러 감지 - 강제 재초기화");
          }
          setupFirebase(true);  // 강제 재초기화
          
          // Firebase 재준비 대기
          unsigned long startTime = millis();
          while (!Firebase.ready() && (millis() - startTime < 3000)) {
            delay(200);
            if (WiFi.status() != WL_CONNECTED) {
              if (DEBUG_MODE) {
                Serial.println("[Firebase 재초기화 실패] WiFi 연결 끊김");
              }
              break;
            }
          }
          
          // Firebase 강제 재초기화 후 재연결 시간 업데이트
          if (Firebase.ready()) {
            lastFirebaseReconnectTime = millis();
          }
          
          // Firebase 강제 재초기화 후 SSL 연결 안정화 대기 (조건부 최적화)
          unsigned long timeSinceForceReconnect = millis() - lastFirebaseReconnectTime;
          if (timeSinceForceReconnect < 2000) {
            delay(200);  // 재초기화 직후: 200ms 대기 (기존 300ms 대비 33% 단축)
          } else {
            delay(50);   // 안정적인 연결: 50ms 대기 (기존 300ms 대비 83% 단축)
          }
        }
      }
    }
  }
  
  if (success) {
    if (DEBUG_MODE) {
      Serial.print("[Firebase 전송 성공] ");
      Serial.print(path);
      Serial.print(" = ");
      Serial.println(status ? "true" : "false");
    }
  } else {
    // 전송 실패 시 에러 메시지 출력
    // → 다음 깨어남 시 재시도 가능
    if (DEBUG_MODE) {
      Serial.print("[Firebase 전송 실패] 경로: ");
      Serial.print(path);
      Serial.print(", 값: ");
      Serial.print(status ? "true" : "false");
      Serial.print(", 에러: ");
      Serial.println(fbdo.errorReason().c_str());
    }
  }
}

void playCardReturnWithLED() {
  // 부저 소리 재생 중에는 Serial 출력 최소화 (간섭 방지)
  int repeats = random(2, 5);
  
  for (int i = 0; i < repeats; i++) {
    // 부저 소리 재생 중: 블루 LED
    setLED(0, 0, LED_BRIGHTNESS);
    
    // 첫 번째 톤 (높은 음)
    int freq = random(1800, 2800);
    if (freq < 1000) freq = 1000;
    if (freq > 3000) freq = 3000;
    
    ledcWriteTone(BUZZER_PIN, freq);
    delay(100);
    
    // 두 번째 톤 (낮은 음, 하향)
    int freq2 = freq - 600;
    if (freq2 < 1000) freq2 = 1000;
    
    ledcWriteTone(BUZZER_PIN, freq2);
    delay(120);
    
    // 소리 끄기
    ledcWriteTone(BUZZER_PIN, 0);
    
    // 소리 없을 때: 레드 LED (카드 없음 상태)
    setLED(LED_BRIGHTNESS, 0, 0);
    delay(40);
  }
  
  // 알림 종료 후 레드 LED 유지
  updateLED(false);
}

void playThankYou() {
  // 위로 올라가는 휘파람 소리 (상향 톤)
  // → 1500Hz에서 3000Hz로 부드럽게 상승
  sweep(1500, 3000, 150);  // 150ms 동안
  delay(30);  // 30ms 간격
  
  // 기분 좋은 짧은 지저귐 3~5번
  // → 밝고 긍정적인 소리
  int chirps = random(3, 6);
  for (int i = 0; i < chirps; i++) {
    int freq = random(2000, 3000);
    if (freq > 3000) freq = 3000;  // 최대 주파수 제한
    ledcWriteTone(BUZZER_PIN, freq);
    delay(random(30, 80));  // 30~80ms 랜덤 재생
    ledcWriteTone(BUZZER_PIN, 0);
    delay(15);  // 15ms 간격
  }
}

void playReadySound() {
  // 1. 상향 스위프 톤 (낮은 음에서 높은 음으로)
  // → 부팅 완료를 알리는 밝은 소리
  sweep(1500, 2500, 120);  // 120ms 동안
  delay(50);  // 50ms 간격
  
  // 2. 짧은 멜로디 패턴 (도-미-솔)
  // → 간단하지만 멜로디가 있는 소리
  // 도 (C) - 약 1318Hz (C5)
  ledcWriteTone(BUZZER_PIN, 1318);
  delay(60);
  ledcWriteTone(BUZZER_PIN, 0);
  delay(20);
  
  // 미 (E) - 약 1648Hz (E5)
  ledcWriteTone(BUZZER_PIN, 1648);
  delay(60);
  ledcWriteTone(BUZZER_PIN, 0);
  delay(20);
  
  // 솔 (G) - 약 1975Hz (G5)
  ledcWriteTone(BUZZER_PIN, 1975);
  delay(80);  // 마지막 음은 조금 길게
  ledcWriteTone(BUZZER_PIN, 0);
}

/**
 * sweep() 함수
 * 
 * [기능]
 * - 주파수를 부드럽게 이어주는 함수 (스위프 톤)
 * - f1에서 f2로 점진적으로 주파수 변경
 * 
 * [동작 방식]
 * - 15단계로 나누어 부드럽게 전환
 * - 각 단계마다 주파수 제한 적용 (1000~3000Hz)
 * 
 * [사용 예시]
 * - playThankYou(): 1500Hz → 3000Hz (상향 톤)
 */
void sweep(int f1, int f2, int duration) {
  // 15단계로 나누어 부드럽게 전환
  int steps = 15;
  int stepSize = (f2 - f1) / steps;  // 단계당 주파수 변화량
  
  // 각 단계마다 주파수 변경
  for (int i = 0; i <= steps; i++) {
    int freq = f1 + (stepSize * i);  // 현재 주파수 계산
    // 주파수 제한 (부저 특성상 1000~3000Hz 범위)
    if (freq < 1000) freq = 1000;
    if (freq > 3000) freq = 3000;
    ledcWriteTone(BUZZER_PIN, freq);
    delay(duration / steps);  // 각 단계 지속 시간
  }
  // 소리 끄기
  ledcWriteTone(BUZZER_PIN, 0);
}

/**
 * checkOpenStatus() 함수
 * 
 * [기능]
 * - Firebase에서 3_Manage/0_open/ 값 읽기
 * - 딥슬립에서 깨어났을 때 값 확인용
 * 
 * [반환값]
 * - true: 0_open 값이 true (운영 중)
 * - false: 0_open 값이 false (대기 중)
 */
bool checkOpenStatus() {
  if (WiFi.status() != WL_CONNECTED) {
    if (DEBUG_MODE) {
      Serial.println("[checkOpenStatus] WiFi 연결되지 않음");
    }
    return false;
  }
  
  if (!Firebase.ready()) {
    if (DEBUG_MODE) {
      Serial.println("[checkOpenStatus] Firebase 준비되지 않음");
    }
    return false;
  }
  
  String path = "/3_Manage/0_open";
  bool value = false;
  
  if (Firebase.RTDB.getBool(&fbdo, path.c_str())) {
    if (fbdo.dataType() == "boolean") {
      value = fbdo.boolData();
      if (DEBUG_MODE) {
        Serial.print("[checkOpenStatus] ");
        Serial.print(path);
        Serial.print(" = ");
        Serial.println(value ? "true" : "false");
      }
      return value;
    }
  } else {
    if (DEBUG_MODE) {
      Serial.print("[checkOpenStatus] 읽기 실패: ");
      Serial.println(fbdo.errorReason().c_str());
    }
  }
  
  // 기본값: false (에러 시 안전하게 딥슬립)
  return false;
}

/**
 * startOpenStatusStream() 함수
 * 
 * [기능]
 * - Firebase 스트림 리스너 시작
 * - 3_Manage/0_open/ 값 변경을 실시간으로 감지
 * 
 * [동작]
 * - 값이 false로 변경되면 즉시 딥슬립 진입
 */
void startOpenStatusStream() {
  if (!Firebase.ready()) {
    if (DEBUG_MODE) {
      Serial.println("[스트림] Firebase 준비되지 않음");
    }
    return;
  }
  
  String path = "/3_Manage/0_open";
  
  // TCP KeepAlive 설정 (ESP32)
  #if defined(ESP32)
    fbdo.keepAlive(5, 5, 1);
  #endif
  
  // 스트림 시작
  if (Firebase.RTDB.beginStream(&fbdo, path.c_str())) {
    streamStarted = true;
    if (DEBUG_MODE) {
      Serial.print("[스트림] 시작됨: ");
      Serial.println(path);
    }
  } else {
    if (DEBUG_MODE) {
      Serial.print("[스트림] 시작 실패: ");
      Serial.println(fbdo.errorReason().c_str());
    }
  }
}

/**
 * handleOpenStatusStream() 함수
 * 
 * [기능]
 * - 스트림 데이터 읽기 및 처리
 * - 3_Manage/0_open/ 값이 false로 변경되면 딥슬립 진입
 */
void handleOpenStatusStream() {
  if (!streamStarted) {
    return;
  }
  
  // 스트림 읽기
  if (!Firebase.RTDB.readStream(&fbdo)) {
    if (fbdo.streamTimeout()) {
      if (DEBUG_MODE) {
        Serial.println("[스트림] 타임아웃 - 재연결 시도");
      }
      
      if (!fbdo.httpConnected()) {
        if (DEBUG_MODE) {
          Serial.printf("[스트림] 연결 끊김 - 에러 코드: %d, 이유: %s\n", 
                        fbdo.httpCode(), fbdo.errorReason().c_str());
        }
        // 스트림 재시작
        startOpenStatusStream();
      }
    } else {
      if (DEBUG_MODE) {
        Serial.print("[스트림] 읽기 에러: ");
        Serial.println(fbdo.errorReason().c_str());
      }
    }
    return;
  }
  
  // 스트림 데이터 확인
  if (fbdo.streamAvailable()) {
    if (fbdo.dataType() == "boolean") {
      bool isOpen = fbdo.boolData();
      
      if (DEBUG_MODE) {
        Serial.print("[스트림] 값 변경 감지: ");
        Serial.print(fbdo.dataPath().c_str());
        Serial.print(" = ");
        Serial.println(isOpen ? "true" : "false");
      }
      
      if (!isOpen) {
        // 값이 false로 변경됨 → 딥슬립 진입
        if (DEBUG_MODE) {
          Serial.println("[스트림] 0_open 값이 false로 변경됨 - 딥슬립 진입");
        }
        enterDeepSleepForCheck();
      }
    }
  }
}

/**
 * enterDeepSleepForCheck() 함수
 * 
 * [기능]
 * - 딥슬립 모드 진입 (1시간 타이머)
 * - 1시간 후 깨어나서 3_Manage/0_open/ 값 확인
 * 
 * [전력 소비]
 * - 딥슬립 모드: 약 0.00005mA
 * - 1시간마다 깨어남: 약 2-3초 (WiFi/Firebase 연결 및 값 확인)
 */
void enterDeepSleepForCheck() {
  // 딥슬립 주기 결정 (시간 기반)
  // → isShortCycle이 true: 10분 주기 (운영 시간대)
  // → isShortCycle이 false: 1시간 주기 (전력 절약)
  uint64_t sleepTimeUs;
  if (isShortCycle) {
    //todo: 10분 주기 주석 해제
    // 10분 주기 (운영 시간대: 월요일이 아니고 10시 이후후)
    // sleepTimeUs = 600ULL * 1000000ULL;  // 10분 (마이크로초) - 원래 코드
    sleepTimeUs = 10ULL * 1000000ULL;  // 10초 (마이크로초) - 테스트용
  } else {
    //todo: 1분 주기 주석 해제
    // 1시간 주기 (전력 절약)
    // sleepTimeUs = 3600ULL * 1000000ULL;  // 1시간 (마이크로초) - 원래 코드
    sleepTimeUs = 60ULL * 1000000ULL;  // 1분 (마이크로초) - 테스트용
  }
  
  if (DEBUG_MODE) {
    Serial.print("[딥슬립] 딥슬립 모드 진입 (주기: ");
    Serial.print(sleepTimeUs / 1000000ULL);
    Serial.print("초, 모드: ");
    Serial.print(isShortCycle ? "10분 주기" : "1시간 주기");
    Serial.println(")");
  }
  
  // 부저 끄기
  ledcWriteTone(BUZZER_PIN, 0);
  
  // LED 끄기 (전력 절약)
  setLED(0, 0, 0);
  
  // WiFi 연결 해제 (전력 절약)
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  
  // 딥슬립 모드에서는 리드 스위치 인터럽트 무시
  // → 타이머로만 깨어남
  // → 리드 스위치 상태 변경은 무시됨
  
  // 딥슬립 타이머 설정
  esp_sleep_enable_timer_wakeup(sleepTimeUs);
  
  if (DEBUG_MODE) {
    Serial.print("[딥슬립] ");
    Serial.print(sleepTimeUs / 1000000ULL);
    Serial.println("초 후 깨어남 설정 완료");
    delay(100);  // Serial 출력 완료 대기
  }
  
  // 딥슬립 진입
  esp_deep_sleep_start();
  
  // 여기 도달하지 않음 (딥슬립 후 리셋)
}

/**
 * syncNTPTime() 함수
 * 
 * [기능]
 * - NTP 서버를 통해 현재 시간 동기화
 * - ESP32의 내부 RTC 시간 설정
 * 
 * [반환값]
 * - true: 시간 동기화 성공
 * - false: 시간 동기화 실패
 */
bool syncNTPTime() {
  // WiFi 연결 확인
  if (WiFi.status() != WL_CONNECTED) {
    if (DEBUG_MODE) {
      Serial.println("[NTP] WiFi 연결되지 않음");
    }
    return false;
  }
  
  // NTP 서버 설정 (한국 표준시: UTC+9)
  configTime(9 * 3600, 0, "pool.ntp.org", "time.nist.gov", "time.google.com");
  
  // 시간 동기화 대기 (최대 5초)
  struct tm timeinfo;
  unsigned long startTime = millis();
  while (!getLocalTime(&timeinfo) && (millis() - startTime < 5000)) {
    delay(100);
  }
  
  if (getLocalTime(&timeinfo)) {
    if (DEBUG_MODE) {
      Serial.print("[NTP] 시간 동기화 성공: ");
      Serial.print(&timeinfo, "%Y-%m-%d %H:%M:%S");
      Serial.print(" (요일: ");
      Serial.print(timeinfo.tm_wday == 0 ? 7 : timeinfo.tm_wday);  // 일요일=7, 월요일=1
      Serial.println(")");
    }
    return true;
  } else {
    if (DEBUG_MODE) {
      Serial.println("[NTP] 시간 동기화 실패");
    }
    return false;
  }
}

/**
 * handleTimerWakeup() 함수
 * 
 * [기능]
 * - 타이머로 깨어난 경우 처리
 * - count 증가 및 조건에 따라 딥슬립 또는 정상 작동 모드 진입
 * 
 * [동작 흐름]
 * 1. count 증가
 * 2. count ≤ 18: 시간 체크 없이 바로 딥슬립
 * 3. count > 18: WiFi/NTP 동기화 후 요일/시간 체크
 *    - 월요일: count 리셋 후 1시간 주기로 딥슬립
 *    - 월요일 아님: 정상 시간 체크 로직 수행
 *      - 10분 주기: Firebase 체크 후 결정
 *      - 1시간 주기: 바로 딥슬립
 * 
 * [반환값]
 * - true: 정상 작동 모드로 진입 (0_open = true)
 * - false: 딥슬립 진입 (함수 내부에서 이미 딥슬립 처리됨)
 */
bool handleTimerWakeup() {
  // 깨어난 횟수 증가
  wakeupCount++;
  
  if (DEBUG_MODE) {
    Serial.print("[딥슬립] 타이머로 깨어남 (깨어난 횟수: ");
    Serial.print(wakeupCount);
    Serial.println(")");
  }
  
  // isMonday에 따라 조건 분기
  // - isMonday가 true: wakeupCount > 24 조건 사용
  // - isMonday가 false: wakeupCount > 18 조건 사용
  int thresholdCount = isMonday ? 24 : 18;
  
  if (wakeupCount > thresholdCount) {
    if (DEBUG_MODE) {
      Serial.print("[딥슬립] count ");
      Serial.print(thresholdCount);
      Serial.println(" 초과 - 시간 확인 시작");
    }

    // 10분 주기 웨이크업 실행 시 isMonday를 false로 설정
    if(isMonday){
      isMonday = false;  
    }

    // WiFi 연결하여 NTP 시간 동기화
    setupWiFi();
    
    // NTP 시간 동기화
    if (!syncNTPTime()) {
      if (DEBUG_MODE) {
        Serial.println("[딥슬립] NTP 시간 동기화 실패 - 10분 주기로 딥슬립");
      }
      isShortCycle = true;  // 시간 확인 실패 시 10분 주기로 재시도
      enterDeepSleepForCheck();
      return false;  // 딥슬립 진입
    }
    
    // 요일 확인 (월요일 특별 처리용) - 전역변수 업데이트
    struct tm timeinfo;
    if (getLocalTime(&timeinfo)) {
      int dayOfWeek = timeinfo.tm_wday == 0 ? 7 : timeinfo.tm_wday;  // 일요일=7, 월요일=1
      isMonday = (dayOfWeek == 1);
      
      if (DEBUG_MODE) {
        Serial.print("[딥슬립] 요일 확인: ");
        Serial.print(dayOfWeek == 1 ? "월요일" : "월요일 아님");
        Serial.print(", count: ");
        Serial.print(wakeupCount);
        Serial.print(", threshold: ");
        Serial.println(thresholdCount);
      }
    }
    
    // 월요일인 경우: count 리셋 후 1시간 주기
    if (isMonday) {
      if (DEBUG_MODE) {
        Serial.println("[딥슬립] 월요일 - count 리셋 후 1시간 주기");
      }
      wakeupCount = 0;  // count 리셋
      isShortCycle = false;  // 1시간 주기
      enterDeepSleepForCheck();
      return false;  // 딥슬립 진입
    }
    
    // 월요일이 아닌 경우: 정상 시간 체크 로직 수행
    bool useShortCycle = shouldUseShortCycle();
    if (DEBUG_MODE) {
      Serial.print("[딥슬립] 월요일 아님 - 정상 시간 체크 결과: ");
      Serial.println(useShortCycle ? "10분 주기" : "1시간 주기");
    }
    
    isShortCycle = useShortCycle;
    
    if (useShortCycle) {
      // 10분 주기: Firebase 연결하여 0_open 값 확인
      if (DEBUG_MODE) {
        Serial.println("[딥슬립] 10분 주기 모드 - Firebase 연결하여 0_open 값 확인");
      }
      
      setupFirebase();
      bool isOpen = checkOpenStatus();
      
      if (!isOpen) {
        // 값이 false면 다시 딥슬립 (10분 주기 유지)
        if (DEBUG_MODE) {
          Serial.println("[딥슬립] 0_open 값이 false - 10분 주기로 다시 딥슬립");
        }
        enterDeepSleepForCheck();
        return false;  // 딥슬립 진입
      } else {
        // 값이 true면 현재 코드 실행 계속 (10분 주기 웨이크업 실행)
        if (DEBUG_MODE) {
          Serial.println("[딥슬립] 0_open 값이 true 웨이크업 실행");
        }
        isShortCycle = false;  // 정상 작동 모드로 전환
        wakeupCount = 0;  // count 리셋
        return true;  // 정상 작동 모드 진입
      }
    } else {
      // 1시간 주기: Firebase 연결 없이 바로 딥슬립
      if (DEBUG_MODE) {
        Serial.println("[딥슬립] 1시간 주기 모드 - Firebase 연결 없이 바로 딥슬립");
      }
      enterDeepSleepForCheck();
      return false;  // 딥슬립 진입
    }
  } else {
    // count가 threshold 이하: 시간 체크 없이 바로 딥슬립
    if (DEBUG_MODE) {
      Serial.print("[딥슬립] count ");
      Serial.print(thresholdCount);
      Serial.print(" 이하 (");
      Serial.print(wakeupCount);
      Serial.println(") - 시간 체크 없이 바로 딥슬립");
    }
    enterDeepSleepForCheck();
    return false;  // 딥슬립 진입
  }
}

/**
 * shouldUseShortCycle() 함수
 * 
 * [기능]
 * - 10분 주기 사용 여부 확인
 * - 조건: 월요일이 아니고, 10시 00분 이후
 * 
 * [반환값]
 * - true: 10분 주기 사용 (운영 시간대)
 * - false: 1시간 주기 사용 (전력 절약)
 */
bool shouldUseShortCycle() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    if (DEBUG_MODE) {
      Serial.println("[시간 확인] 현재 시간을 가져올 수 없음");
    }
    return false;
  }
  
  // 현재 시간 확인 (시:분)
  int currentHour = timeinfo.tm_hour;
  int currentMinute = timeinfo.tm_min;
  int currentTimeMinutes = currentHour * 60 + currentMinute;
  
  // 10시 00분을 분 단위로 변환
  int targetTimeMinutes = 10 * 60;  // 10:00 = 600분
  
  // 조건: 10시 00분 이후
  bool isInShortCycle = false;
  
  if (currentTimeMinutes >= targetTimeMinutes) {
    // 10시 00분 이후
    isInShortCycle = true;
    if (DEBUG_MODE) {
      Serial.print("[시간 확인] 현재 시간: ");
      Serial.print(currentHour);
      Serial.print(":");
      if (currentMinute < 10) Serial.print("0");
      Serial.print(currentMinute);
      Serial.println(" (10시 00분 이후) - 10분 주기 사용");
    }
  } else {
    // 10시 00분 이전
    if (DEBUG_MODE) {
      Serial.print("[시간 확인] 현재 시간: ");
      Serial.print(currentHour);
      Serial.print(":");
      if (currentMinute < 10) Serial.print("0");
      Serial.print(currentMinute);
      Serial.println(" (10시 00분 이전) - 1시간 주기 사용");
    }
  }
  
  return isInShortCycle;
}
