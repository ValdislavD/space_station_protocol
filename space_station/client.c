#include <stdio.h>
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include <time.h>

#pragma comment(lib, "ws2_32.lib")

#define PORT 8080
#define PAYLOAD_SIZE 32
#define FRAME_SIZE (PAYLOAD_SIZE * 2)

typedef struct {
    uint32_t sync_word;
    uint8_t mode;
    uint8_t encoded_stream[FRAME_SIZE];
} SpaceFrame;

/**
 * Систематический кодер Хэмминга (8,4)
 * @param nibble Исходные 4 бита информации (значения от 0 до 15)
 * @return Сформированный помехоустойчивый байт с кодовой геометрией SECDED
 */
uint8_t encode_hamming_8_4(uint8_t nibble) {
    // Извлекаем каждый из 4-х информационных бит отдельно с помощью маски сдвига
    uint8_t d1 = (nibble >> 0) & 1;
    uint8_t d2 = (nibble >> 1) & 1;
    uint8_t d3 = (nibble >> 2) & 1;
    uint8_t d4 = (nibble >> 3) & 1;

    // Расчет проверочных избыточных бит четности (линейные уравнения кодового базиса)
    // Используем оператор XOR (сложение по модулю 2)
    uint8_t p1 = d1 ^ d2 ^ d4;
    uint8_t p2 = d1 ^ d3 ^ d4;
    uint8_t p3 = d2 ^ d3 ^ d4;

    // Компонуем контрольные и информационные биты в единую 7-битную структуру:
    // Позиции: бит 0=p1, 1=p2, 2=d1, 3=p3, 4=d2, 5=d3, 6=d4
    uint8_t code7 = (p1 << 0) | (p2 << 1) | (d1 << 2) | (p3 << 3) | (d2 << 4) | (d3 << 5) | (d4 << 6);

    // Расчет 8-го бита — общего паритета слова (необходим для обеспечения разделения одиночных/двойных сбоев)
    uint8_t p_global = 0;
    for (int i = 0; i < 7; i++) {
        p_global ^= (code7 >> i) & 1;
    }

    // Записываем общий паритет в самый старший (7-й) бит результирующего байта и возвращаем его
    return code7 | (p_global << 7);
}

int main() {
    SetConsoleOutputCP(65001);
    // Инициализация датчика случайных чисел для симулятора космической радиации
    srand((unsigned int)time(NULL));

    WSADATA wsa; SOCKET sock; struct sockaddr_in server_addr; SpaceFrame frame;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    // Установка эталонного маркера ASM стандарта CCSDS для прохождения синхронизации
    frame.sync_word = 0x1ACFFC1D;

    // ==================================================================
    // УПРАВЛЯЮЩИЙ СЕЛЕКТОР ИССЛЕДОВАНИЯ:
    // 1 — Запуск кодирования по Хэммингу, 2 — Запуск Инверсного кодирования
    // ==================================================================
    frame.mode = 1;

    // Критическая команда прикладного уровня для передачи на борт станции
    uint8_t command[PAYLOAD_SIZE] = "CMD_EXEC_OPEN_SOLAR_BATTERY_v3";
    printf("[ЦУП] Активирован режим защиты физического уровня: %s\n", frame.mode == 1 ? "Хэмминг (8,4) SECDED" : "Инверсное дублирование");

    // Цикл посимвольного кодирования строки
    for (int i = 0; i < PAYLOAD_SIZE; i++) {
        if (frame.mode == 1) {
            // Режим Хэмминга: Рвем байт символа на два ниббла (старший и младший) и кодируем каждый отдельно
            frame.encoded_stream[i * 2] = encode_hamming_8_4((command[i] >> 4) & 0x0F); // Старшие 4 бита
            frame.encoded_stream[i * 2 + 1] = encode_hamming_8_4(command[i] & 0x0F);    // Младшие 4 бита
        } else {
            // Инверсный режим: Записываем байт «как есть», а следом кладем его полную побитовую инверсию (XOR 0xFF)
            frame.encoded_stream[i * 2] = command[i];
            frame.encoded_stream[i * 2 + 1] = command[i] ^ 0xFF;
        }
    }

    // ==================================================================
    // СИМУЛЯТОР ФИЗИЧЕСКОГО КАНАЛА СВЯЗИ (Ионизирующее излучение и тяжелые частицы)
    // Генерируем ровно 4 независимых радиационных сбоя памяти (эффекты SEU)
    // ==================================================================
    printf("[КАНАЛ СВЯЗИ] Наведение радиационных помех (Имитация 4 битовых инверсий Бернулли)...\n");
    for (int i = 0; i < 4; i++) {
        int target_byte = rand() % FRAME_SIZE; // Случайный выбор байта в кадре (0..63)
        int target_bit = rand() % 8;           // Случайный выбор бита в этом байте (0..7)

        // Инвертируем выбранный бит с помощью оператора XOR и сдвига битовой маски
        frame.encoded_stream[target_byte] ^= (1 << target_bit);
        printf(" -> Радиационный всплеск: искажен бит #%d в физическом байте потока #%d\n", target_bit, target_byte);
    }

    // Создание сетевого сокета и инициализация TCP-соединения с сервером
    sock = socket(AF_INET, SOCK_STREAM, 0);
    server_addr.sin_addr.s_addr = inet_addr("127.0.0.1"); // Локальный сетевой адрес (Loopback)
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(PORT);

    if (connect(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) == 0) {
        // Отправка всего монолитного кадра SpaceFrame в сеть за один системный вызов
        send(sock, (char*)&frame, sizeof(SpaceFrame), 0);
        printf("[ЦУП] Радиограмма успешно отправлена на орбитальный объект.\n");
    } else {
        printf("[ОШИБКА] Орбитальный сегмент недоступен. Сеанс связи сорван.\n");
    }

    closesocket(sock);
    WSACleanup();
    return 0;
}