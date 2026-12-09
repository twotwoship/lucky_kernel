# TCP 수집 서버

Qt CONFIG의 `sample_rate_hz`는 **10 / 20 / 25 / 50 / 100 MHz**에 해당하는 Hz 정수값을 허용합니다. `channel_mask`는 `0xFF`, 프레임은 1MiB로 유지합니다.

서버는 선택한 주파수를 변경하지 않고 `LA_IOC_CONFIG`의 `la_config.sample_rate_hz`에 전달합니다. CONFIG payload 8바이트, ioctl 구조체 크기와 명령 번호는 기존과 같습니다.

## 공유 버퍼와 결과 큐

- 공유 프레임 버퍼: **1 MiB × 16개**, 총 16 MiB. 장치 워커가 채우고 네트워크 스레드가 송신을 마친 뒤 반환합니다.
- 결과 큐: **20개**. DATA 버퍼 번호 최대 16개와 제어 결과 최대 4개를 담습니다. 프레임 데이터 자체를 결과 큐에 복사하지 않습니다.
- 용량 설정은 `queues.h`의 `BUFFER_COUNT`, `CONTROL_RESULT_COUNT`에 두며, `RESULT_COUNT`는 두 값의 합으로 계산합니다. 명령 큐는 기존 4개입니다.

100 MHz·8채널의 100 MB/s를 기준으로, 비어 있는 16 MiB 전체는 약 168 ms 분량입니다. 실제 지연 여유는 이미 사용 중인 버퍼만큼 줄어듭니다. 순간적인 송신 지연을 흡수하기 위한 용량이며, 지속적인 처리량 부족이나 FPGA·DMA 전송 지연에 따른 오버런 해소를 보장하지 않습니다.

드라이버 DDR 슬롯 수는 서버 공유 버퍼와 별도이며 드라이버 적재 시 설정합니다. 서버 소스 변경 후에는 다시 빌드하고 새 실행 파일로 서버를 재시작해야 적용됩니다.

## 드라이버 연동

드라이버는 다섯 주파수를 허용하고, 100MHz 기준 분주값을 각각 **10 / 5 / 4 / 2 / 1**로 설정해야 합니다. 현재 저장소의 `driver/logiccap_fops.c`, `driver/logiccap_hw.c`, `include/logiccap_uapi.h`에 해당 변경을 반영했습니다. FPGA RTL 변경은 필요하지 않습니다.

실보드에서 별도 DMA 개선 드라이버를 사용 중이면 주파수 변경분을 그 최신 소스에 병합한 뒤 빌드·재적재해야 합니다. 오래된 드라이버 전체로 교체하지 않습니다. 정상 주파수 시험에서는 강제 분주용 `test_div`가 0이어야 합니다.

드라이버가 CONFIG를 거부하면 서버는 CONFIG_ACK에 오류를 반환합니다. 예를 들어 `EINVAL`은 `-1`이며 Qt는 수집을 시작하지 않습니다. 요청 주파수를 다른 값으로 대체하여 실행하지 않습니다.

`tcp_server/include/logiccap_uapi.h`의 `LA_SAMPLE_HZ`는 기본값입니다. 서버의 허용 주파수를 하나로 제한하지 않으며, 커널 측의 지원 여부를 보장하지 않습니다. 실제 드라이버와 UAPI 구조체·ioctl 번호는 일치해야 합니다.

## 빌드·실행

KR260 또는 WSL Ubuntu 등 Linux에서 실행합니다.

```sh
cmake -S tcp_server -B build-tcp-server -DCMAKE_BUILD_TYPE=Release
cmake --build build-tcp-server --parallel
./build-tcp-server/tcp_server --device --bind 0.0.0.0 --port 5000
```

100MHz·8채널의 원시 데이터는 초당 100MB입니다. 보드에서 PC까지의 전송과 Qt 디코딩이 이 처리량을 유지하는지는 실제 환경에서 확인해야 합니다.
