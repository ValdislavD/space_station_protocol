cmake_minimum_required(VERSION 4.2)
project(space_station C)

set(CMAKE_C_STANDARD 11)

# Указываем библиотеку сокетов для всего проекта
link_libraries(ws2_32)

# 1. Создаем отдельный файл для сервера (Станция)
add_executable(space_server server.c)

# 2. Создаем отдельный файл для клиента (ЦУП)
add_executable(space_client client.c)