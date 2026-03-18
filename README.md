# RFID Card Holder

ESP32 기반 RFID 거치대 펌웨어입니다.

## 설정

1. `config.example.h`를 `config.h`로 복사합니다.
2. Wi-Fi, Firebase, 테이블 번호 값을 환경에 맞게 수정합니다.
3. Arduino IDE에서 ESP32 Dev Module 보드를 선택합니다.

## 동작

- 리드 스위치 인터럽트 기반 카드 감지
- 카드 상태에 따른 LED / 부저 알림
- Firebase Realtime Database 상태 전송
- `/3_Manage/0_open` 값 실시간 감시
- NTP 시간 동기화 기반 딥슬립 주기 제어

## 주의

`config.h`에는 Wi-Fi 비밀번호와 Firebase 토큰이 들어가므로 GitHub에 올리지 않도록 `.gitignore`에 포함했습니다.
