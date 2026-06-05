#include <stdio.h>
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>

// Принудительное связывание с системной библиотекой Windows для работы с сокетами
#pragma comment(lib, "ws2_32.lib")

#define PORT 8080
#define PAYLOAD_SIZE 32
#define FRAME_SIZE (PAYLOAD_SIZE * 2) // Кадр расширен в 2 раза из-за избыточного кодирования

// Монолитная структура космического кадра данных
typedef struct {
    uint32_t sync_word;                 // 4 байта: Маркер синхронизации ASM (0x1ACFFC1D)
    uint8_t mode;                       // 1 байт: Флаг режима (1 - Хэмминг, 2 - Инверсный)
    uint8_t encoded_stream[FRAME_SIZE]; // 64 байта: Закодированный физический поток данных
} SpaceFrame;

// Транспонированная проверочная матрица H для систематического кода Хэмминга (7,4).
// Каждая строка — это битовая маска, соответствующая столбцам классической матрицы H.
// Индексы 0..6 соответствуют позициям битов в кодовом слове: [p1, p2, d1, p3, d2, d3, d4]
const uint8_t H_transposed[7] = {
    0b001, // Строка 1: Проверка бита паритета p1
    0b010, // Строка 2: Проверка бита паритета p2
    0b011, // Строка 3: Проверка бита данных d1 (входит в уравнения для p1 и p2)
    0b100, // Строка 4: Проверка бита паритета p3
    0b101, // Строка 5: Проверка бита данных d2 (входит в уравнения для p1 и p3)
    0b110, // Строка 6: Проверка бита данных d3 (входит в уравнения для p2 и p3)
    0b111  // Строка 7: Проверка бита данных d4 (входит во все уравнения паритета)
};

/**
 * Математический декодер Хэмминга (8,4) с поддержкой логики SECDED
 * @param received_byte Принятый из сети физический байт (кодовое слово)
 * @param fixed_flag Указатель на флаг успешного исправления одиночной ошибки
 * @param double_error_flag Указатель на флаг детекции критической двойной ошибки
 * @return Восстановленный информационный полубайт (4 бита)
 */
uint8_t decode_hamming_8_4(uint8_t received_byte, int *fixed_flag, int *double_error_flag) {
    // Выделяем первые 7 бит (базовый код Хэмминга), обнуляя старший бит маской 0x7F
    uint8_t code7 = received_byte & 0x7F;
    // Извлекаем 8-й бит (старший бит байта), который хранит значение общего паритета
    uint8_t p_global = (received_byte >> 7) & 1;

    // Шаг 1: Расчет математического паритета полученного 7-битного слова (XOR всех бит)
    uint8_t calc_p_global = 0;
    for (int i = 0; i < 7; i++) {
        calc_p_global ^= (code7 >> i) & 1; // Поразрядно складываем по модулю 2
    }

    // Шаг 2: Вычисление 3-битного вектора синдрома S = R * H^T
    // Если синдром равен 0 — ошибок в 7-битном слове нет.
    uint8_t syndrome = 0;
    for (int i = 0; i < 7; i++) {
        // Если i-й бит кодового слова равен 1, то добавляем через XOR соответствующую строку матрицы H
        if ((code7 >> i) & 1) {
            syndrome ^= H_transposed[i];
        }
    }

    // Шаг 3: Математический анализ синдрома и общего паритета (Логика SECDED)
    if (syndrome == 0 && p_global == calc_p_global) {
        // Случай А: Синдром 0, паритет совпал. Ошибок нет, данные идеальны.
        *fixed_flag = 0;
        *double_error_flag = 0;
    }
    else if (syndrome != 0 && p_global != calc_p_global) {
        // Случай Б: Синдром указывает на ошибку, и паритет нарушен. Одиночный сбой (SEU).
        // Значение синдрома (1-7) напрямую указывает на порядковый номер бита, который перевернулся.
        int error_pos = syndrome - 1; // Переводим в индекс массива (0-6)
        if (error_pos >= 0 && error_pos < 7) {
            code7 ^= (1 << error_pos); // Инвертируем поврежденный бит обратно с помощью маски сдвига
            *fixed_flag = 1;           // Фиксируем успешное восстановление (FEC)
        }
        *double_error_flag = 0;
    }
    else if (syndrome != 0 && p_global == calc_p_global) {
        // Случай В: Синдром есть, но общий паритет говорит, что всё ок.
        // Это математическое доказательство двойной инверсии. Код Хэмминга бессилен.
        *double_error_flag = 1;
        *fixed_flag = 0;
    }

    // Шаг 4: Декодирование (извлечение чистых данных из проверочной геометрии)
    // Достаем информационные биты из жестко заданных позиций: d1(2), d2(4), d3(5), d4(6)
    uint8_t d1 = (code7 >> 2) & 1;
    uint8_t d2 = (code7 >> 4) & 1;
    uint8_t d3 = (code7 >> 5) & 1;
    uint8_t d4 = (code7 >> 6) & 1;

    // Собираем 4 бита обратно в один полубайт (ниббл) с помощью битовых сдвигов и ИЛИ
    return (d4 << 3) | (d3 << 2) | (d2 << 1) | d1;
}

int main() {
    // Включение поддержки шрифтов UTF-8 в консоли Windows, чтобы не было "кракозябр"
    SetConsoleOutputCP(65001);

    WSADATA wsa;
    SOCKET listen_sock, client_sock;
    struct sockaddr_in server_addr, client_addr;
    int addr_len = sizeof(client_addr);
    SpaceFrame frame;

    // Инициализация подсистемы сокетов WinSock2 (версия 2.2)
    WSAStartup(MAKEWORD(2, 2), &wsa);

    // Создание потокового сокета для протокола TCP (AF_INET - IPv4, SOCK_STREAM - TCP)
    listen_sock = socket(AF_INET, SOCK_STREAM, 0);

    // Настройка адреса структуры сервера для локального прослушивания ports
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY; // Слушать все доступные сетевые интерфейсы
    server_addr.sin_port = htons(PORT);       // Перевод номера порта в сетевой порядок байт (Big-Endian)

    // Привязка сокета к адресу и порту
    bind(listen_sock, (struct sockaddr *)&server_addr, sizeof(server_addr));
    // Перевод сокета в режим ожидания подключений (очередь запросов - 3)
    listen(listen_sock, 3);

    printf("[ОБОРУДОВАНИЕ СТАНЦИИ] Мультипротокольный приемник запущен на порту: %d\n", PORT);

    // Бесконечный цикл ожидания кадров телеметрии из космоса (от клиента)
    while ((client_sock = accept(listen_sock, (struct sockaddr *)&client_addr, &addr_len)) != INVALID_SOCKET) {
        // Блокирующее чтение структуры кадра данных напрямую из TCP-потока
        recv(client_sock, (char*)&frame, sizeof(SpaceFrame), 0);

        printf("\n==================================================================\n");
        // Проверка маркера кадровой синхронизации (ASM). Защита от ложных пакетов шума в эфире
        if (frame.sync_word != 0x1ACFFC1D) {
            printf("[СИНХРОНИЗАЦИЯ] Сбой ASM маркера! Кадр признан космическим мусором и уничтожен.\n");
            closesocket(client_sock);
            continue;
        }

        // Выделение памяти под финальный текстовый буфер (+1 байт для терминирующего нуля '\0')
        uint8_t decoded_output[PAYLOAD_SIZE + 1];
        memset(decoded_output, 0, sizeof(decoded_output));
        int total_fixed = 0, total_critical = 0;

        // ВЕТВЛЕНИЕ: Выбор математического аппарата декодирования на основе флага в кадре
        if (frame.mode == 1) {
            printf("[РЕЖИМ] Анализ потока математическим методом кодов Хэмминга SECDED (8,4)\n");
            // Итерируемся по массиву полезной нагрузки. Каждые два байта физического потока — это один байт данных.
            for (int i = 0; i < PAYLOAD_SIZE; i++) {
                int fix_h = 0, fix_l = 0, crit_h = 0, crit_l = 0;

                // Декодируем старший полубайт (индекс i * 2) и младший полубайт (индекс i * 2 + 1)
                uint8_t high = decode_hamming_8_4(frame.encoded_stream[i * 2], &fix_h, &crit_h);
                uint8_t low = decode_hamming_8_4(frame.encoded_stream[i * 2 + 1], &fix_l, &crit_l);

                // Склеиваем два полубайта обратно в полноценный 8-битный символ текста
                decoded_output[i] = (high << 4) | low;

                // Суммируем статистику сбоев для отчета НИР
                total_fixed += (fix_h + fix_l);
                total_critical += (crit_h + crit_l);
            }
            printf(" -> FEC ИНДИКАТОР: Автономно восстановлено инверсий в памяти: %d\n", total_fixed);
            if (total_critical > 0) {
                printf(" -> [КРИТ] Зафиксировано неисправимых двойных искажений: %d пакетов!\n", total_critical);
            }
            printf("[ПРИКЛАДНОЙ УРОВЕНЬ] Успешно расшифрованная команда ЦУП: %s\n", decoded_output);
        }
        else if (frame.mode == 2) {
            printf("[РЕЖИМ] Анализ потока инверсным кодом с избыточным дублированием\n");
            int packet_corrupted = 0;
            // Попарно сравниваем прямой байт с его инвертированной копией
            for (int i = 0; i < PAYLOAD_SIZE; i++) {
                uint8_t direct_byte = frame.encoded_stream[i * 2];
                uint8_t inverse_byte = frame.encoded_stream[i * 2 + 1];

                // Математическая проверка: прямой байт должен быть строго равен инверсному, если к инверсному применить XOR 0xFF
                if (direct_byte != (inverse_byte ^ 0xFF)) {
                    packet_corrupted++;
                    decoded_output[i] = '*'; // Подставляем маркер «битого» символа для визуализации в отчете
                } else {
                    decoded_output[i] = direct_byte; // Данные целы
                }
            }
            if (packet_corrupted > 0) {
                printf(" -> [ДЕТЕКТОР] Нарушена логика инверсии паритета в %d байтах потока!\n", packet_corrupted);
                printf(" -> [ФАТАЛ] Инверсный протокол не имеет математического базиса FEC. Восстановление невозможно.\n");
                printf("[ПРИКЛАДНОЙ УРОВЕНЬ] Разрушенный буфер данных: %s\n", decoded_output);
            } else {
                printf(" -> [ДЕТЕКТОР] Искажений инверсии не обнаружено. Поток чист.\n");
                printf("[ПРИКЛАДНОЙ УРОВЕНЬ] Принятая команда ЦУП: %s\n", decoded_output);
            }
        }
        printf("==================================================================\n");
        closesocket(client_sock); // Закрываем сессию с текущим клиентом
    }

    closesocket(listen_sock);
    WSACleanup(); // Выгружаем библиотеку WinSock из оперативной памяти
    return 0;
}